/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D accelerator job cancellation, timeout and mapping-limit hardening:
 * explicit job cancel for pending/active/stuck jobs, idempotent cancel,
 * terminal-job rejection, timeout terminalization for pending and active
 * jobs, late completion suppression, invalid timeout validation, role gating
 * and mapping replacement at the per-VM mapping limit.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

static long page_size;

static int
expect_ok(int rv, const char *what)
{
	if (rv != 0) {
		(void) fprintf(stderr, "%s: %s\n", what, strerror(errno));
		return (-1);
	}
	return (0);
}

static int
expect_errno(int rv, int err, const char *what)
{
	if (rv != 0 && errno == err)
		return (0);
	(void) fprintf(stderr, "%s: expected %s, got %s\n", what,
	    strerror(err), rv == 0 ? "success" : strerror(errno));
	return (-1);
}

static int
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
}

static uint64_t
ms(uint64_t millis)
{
	return (millis * 1000000ULL);
}

static int
submit_job(int fd, uint32_t flags, uint32_t vm, uint32_t bo, uint64_t token,
    uint64_t delay_ns, uint64_t timeout_ns, gdi_ioc_job_submit_t *out)
{
	gdi_ioc_job_submit_t js;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = flags;
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_token = token;
	js.gjs_signal_delay_ns = delay_ns;
	js.gjs_timeout_ns = timeout_ns;
	if (gfx_job_submit(fd, &js) != 0) {
		(void) fprintf(stderr, "job submit token %llu: %s\n",
		    (unsigned long long)token, strerror(errno));
		return (-1);
	}
	*out = js;
	return (0);
}

static int
query_state(int fd, uint32_t handle, uint32_t *state)
{
	gdi_ioc_job_query_t jq;

	if (gfx_job_query(fd, handle, &jq) != 0) {
		(void) fprintf(stderr, "job query: %s\n", strerror(errno));
		return (-1);
	}
	*state = jq.gjq_state;
	return (0);
}

static int
destroy_job(int fd, gdi_ioc_job_submit_t *js)
{
	int rc = 0;

	if (js->gjs_job_handle != 0 &&
	    gfx_job_destroy(fd, js->gjs_job_handle) != 0)
		rc = -1;
	if (js->gjs_fence_handle != 0 &&
	    gfx_sync_destroy(fd, js->gjs_fence_handle) != 0)
		rc = -1;
	(void) memset(js, 0, sizeof (*js));
	return (rc);
}

static int
test_cancel_pending(int fd, uint32_t vm, uint32_t bo)
{
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_submit_t js;
	uint32_t dep = 0;
	uint32_t state;
	int rc = -1;

	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(&js, 0, sizeof (js));
	if (expect_ok(gfx_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "pending dep create") != 0)
		return (-1);
	dep = sc.gsc_handle;
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_token = 0x101;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = dep;
	if (expect_ok(gfx_job_submit(fd, &js), "pending job submit") != 0)
		goto out;
	if (js.gjs_state != GDI_JOB_STATE_PENDING ||
	    expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
	    "cancel pending job") != 0 ||
	    expect_ok(query_state(fd, js.gjs_job_handle, &state),
	    "query canceled pending") != 0 ||
	    state != GDI_JOB_STATE_CANCELED) {
		(void) fprintf(stderr, "pending cancel state=%u\n", state);
		goto out_job;
	}
	if (expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
	    "double cancel") != 0 ||
	    expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(100)), EIO, "pending cancel fence") != 0 ||
	    expect_ok(gfx_sync_signal(fd, dep, 0),
	    "signal canceled dep") != 0 ||
	    expect_ok(query_state(fd, js.gjs_job_handle, &state),
	    "query after dep signal") != 0 ||
	    state != GDI_JOB_STATE_CANCELED) {
		(void) fprintf(stderr, "pending cancel late dep state=%u\n",
		    state);
		goto out_job;
	}
	rc = 0;
out_job:
	if (destroy_job(fd, &js) != 0)
		rc = -1;
out:
	if (dep != 0)
		(void) gfx_sync_destroy(fd, dep);
	return (rc);
}

static int
test_cancel_active(int fd, uint32_t vm, uint32_t bo)
{
	gdi_ioc_job_submit_t js;
	uint32_t state;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	if (submit_job(fd, GDI_JOB_FLAG_TEST_DELAYED, vm, bo, 0x102,
	    ms(500), 0, &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "active delayed job setup failed\n");
		goto out;
	}
	if (expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
	    "cancel active delayed") != 0 ||
	    expect_ok(query_state(fd, js.gjs_job_handle, &state),
	    "query canceled active") != 0 ||
	    state != GDI_JOB_STATE_CANCELED ||
	    expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(100)), EIO, "active cancel fence") != 0) {
		(void) fprintf(stderr, "active cancel state=%u\n", state);
		goto out;
	}
	(void) usleep(600000);
	if (expect_ok(query_state(fd, js.gjs_job_handle, &state),
	    "query canceled after delay") != 0 ||
	    state != GDI_JOB_STATE_CANCELED) {
		(void) fprintf(stderr, "late completion changed state=%u\n",
		    state);
		goto out;
	}
	rc = 0;
out:
	if (destroy_job(fd, &js) != 0)
		rc = -1;
	return (rc);
}

static int
test_cancel_stuck(int fd, uint32_t vm, uint32_t bo)
{
	gdi_ioc_job_submit_t js;
	uint32_t state;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	if (submit_job(fd, GDI_JOB_FLAG_TEST_STUCK, vm, bo, 0x103,
	    0, 0, &js) != 0 || js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "stuck job setup failed\n");
		goto out;
	}
	if (expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
	    "cancel stuck") != 0 ||
	    expect_ok(query_state(fd, js.gjs_job_handle, &state),
	    "query canceled stuck") != 0 ||
	    state != GDI_JOB_STATE_CANCELED ||
	    expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(100)), EIO, "stuck cancel fence") != 0) {
		(void) fprintf(stderr, "stuck cancel state=%u\n", state);
		goto out;
	}
	rc = 0;
out:
	if (destroy_job(fd, &js) != 0)
		rc = -1;
	return (rc);
}

static int
test_timeouts(int fd, uint32_t vm, uint32_t bo)
{
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_submit_t jp;
	uint32_t dep = 0;
	uint32_t state;
	int rc = -1;

	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&jp, 0, sizeof (jp));
	js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_token = 0x104;
	js.gjs_timeout_ns = GDI_JOB_TIMEOUT_MAX_NS + 1;
	if (expect_errno(gfx_job_submit(fd, &js), EINVAL,
	    "oversized timeout") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	if (submit_job(fd, GDI_JOB_FLAG_TEST_STUCK, vm, bo, 0x105,
	    0, ms(100), &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "timeout stuck setup failed\n");
		goto out;
	}
	if (expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(1000)), EIO, "timeout active fence") != 0 ||
	    expect_ok(query_state(fd, js.gjs_job_handle, &state),
	    "query timed out active") != 0 ||
	    state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "active timeout state=%u\n", state);
		goto out_job;
	}
	if (destroy_job(fd, &js) != 0)
		goto out;

	if (expect_ok(gfx_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "timeout dep create") != 0)
		goto out;
	dep = sc.gsc_handle;
	jp.gjs_vm_handle = vm;
	jp.gjs_bo_handle = bo;
	jp.gjs_token = 0x106;
	jp.gjs_timeout_ns = ms(100);
	jp.gjs_dep_count = 1;
	jp.gjs_dep_handles[0] = dep;
	if (expect_ok(gfx_job_submit(fd, &jp), "pending timeout submit") != 0 ||
	    jp.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "pending timeout setup failed\n");
		goto out_job;
	}
	if (expect_errno(gfx_sync_wait_one(fd, jp.gjs_fence_handle, 0,
	    ms(1000)), EIO, "timeout pending fence") != 0 ||
	    expect_ok(query_state(fd, jp.gjs_job_handle, &state),
	    "query timed out pending") != 0 ||
	    state != GDI_JOB_STATE_ERROR ||
	    expect_ok(gfx_sync_signal(fd, dep, 0),
	    "signal timed out dep") != 0) {
		(void) fprintf(stderr, "pending timeout state=%u\n", state);
		goto out_job;
	}
	rc = 0;
out_job:
	if (destroy_job(fd, &js) != 0)
		rc = -1;
	if (destroy_job(fd, &jp) != 0)
		rc = -1;
out:
	if (dep != 0)
		(void) gfx_sync_destroy(fd, dep);
	return (rc);
}

static int
test_terminal_and_invalid(int fd, uint32_t vm, uint32_t bo)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_cancel_t jc;
	uint32_t state;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	if (submit_job(fd, GDI_JOB_FLAG_NONE, vm, bo, 0x107,
	    0, 0, &js) != 0 ||
	    expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(1000)), "completed job fence") != 0 ||
	    expect_ok(query_state(fd, js.gjs_job_handle, &state),
	    "query completed") != 0 ||
	    state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "completed job setup failed\n");
		goto out_job;
	}
	if (expect_errno(gfx_job_cancel(fd, js.gjs_job_handle), EALREADY,
	    "cancel completed") != 0 ||
	    expect_errno(gfx_job_cancel(fd, js.gjs_job_handle + 100), EBADF,
	    "cancel bad handle") != 0)
		goto out_job;
	(void) memset(&jc, 0, sizeof (jc));
	jc.gjc_size = sizeof (jc);
	jc.gjc_version = GDI_JOB_VERSION;
	jc.gjc_reserved = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_CANCEL, &jc), EINVAL,
	    "cancel reserved") != 0)
		goto out_job;
	rc = 0;
out_job:
	if (destroy_job(fd, &js) != 0)
		rc = -1;
	return (rc);
}

static int
test_mapping_replace_limit(int fd, uint32_t bo)
{
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
	gdi_ioc_bo_create_t alt;
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t i;
	int rc = -1;

	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&alt, 0, sizeof (alt));
	if (expect_ok(gfx_vm_create(fd, (uint64_t)page_size * 256, &vmc),
	    "limit vm create") != 0)
		return (-1);
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_bo_create(fd, page_size, NULL, 0, &alt),
	    "limit alt bo") != 0)
		goto out;
	for (i = 0; i < GDI_VM_MAX_MAPPINGS; i++) {
		if (expect_ok(gfx_vm_bind(fd, vm, bo,
		    (uint64_t)i * page_size, page_size, GDI_VM_PROT_READ,
		    0, &map), "fill mapping") != 0)
			goto out;
	}
	if (expect_ok(gfx_vm_bind(fd, vm, alt.gbc_handle, 0, page_size,
	    GDI_VM_PROT_READ, GDI_VM_BIND_REPLACE, &map),
	    "replace at limit") != 0 ||
	    expect_ok(gfx_vm_query(fd, vm, &vmq), "query replaced") != 0 ||
	    vmq.gvq_mappings != GDI_VM_MAX_MAPPINGS) {
		(void) fprintf(stderr, "replace at mapping limit failed\n");
		goto out;
	}
	if (expect_errno(gfx_vm_bind(fd, vm, alt.gbc_handle,
	    (uint64_t)GDI_VM_MAX_MAPPINGS * page_size, page_size,
	    GDI_VM_PROT_READ, 0, &map), ENOSPC, "mapping over limit") != 0)
		goto out;
	rc = 0;
out:
	if (alt.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, alt.gbc_handle);
	if (vm != 0)
		(void) gfx_vm_destroy(fd, vm);
	return (rc);
}

static int
test_timeout_timer_release(int fd)
{
	gdi_ioc_bo_create_t tbo;
	gdi_ioc_job_submit_t js;
	gdi_ioc_bo_accounting_t base;
	gdi_ioc_bo_accounting_t acct;
	int rc = -1;

	(void) memset(&tbo, 0, sizeof (tbo));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&base, 0, sizeof (base));
	(void) memset(&acct, 0, sizeof (acct));
	if (expect_ok(gfx_bo_accounting(fd, "", &base),
	    "timer accounting baseline") != 0)
		return (-1);
	if (expect_ok(gfx_bo_create(fd, (uint64_t)page_size * 2, NULL, 0,
	    &tbo), "timer bo create") != 0)
		return (-1);
	if (submit_job(fd, GDI_JOB_FLAG_NONE, 0, tbo.gbc_handle, 0x120,
	    0, ms(10000), &js) != 0 ||
	    expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(1000)), "timer job fence") != 0)
		goto out_job;
	if (destroy_job(fd, &js) != 0)
		goto out_bo;
	if (expect_ok(gfx_bo_destroy(fd, tbo.gbc_handle),
	    "timer bo destroy") != 0)
		goto out_bo;
	tbo.gbc_handle = 0;
	if (expect_ok(gfx_bo_accounting(fd, "", &acct),
	    "timer accounting final") != 0 ||
	    acct.gbz_client_bytes != base.gbz_client_bytes ||
	    acct.gbz_client_handles != base.gbz_client_handles ||
	    acct.gbz_domain_bytes != base.gbz_domain_bytes ||
	    acct.gbz_global_bytes != base.gbz_global_bytes) {
		(void) fprintf(stderr,
		    "timeout timer retained BO accounting client=%llu "
		    "global=%llu/%llu\n",
		    (unsigned long long)acct.gbz_client_bytes,
		    (unsigned long long)acct.gbz_global_bytes,
		    (unsigned long long)base.gbz_global_bytes);
		goto out_bo;
	}
	rc = 0;
out_job:
	if (destroy_job(fd, &js) != 0)
		rc = -1;
out_bo:
	if (tbo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, tbo.gbc_handle);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_job_cancel_t jc;
	uint32_t vm = 0;
	uint32_t map = 0;
	int display = -1;
	int render = -1;
	int rc = EXIT_FAILURE;

	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&jc, 0, sizeof (jc));
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	jc.gjc_size = sizeof (jc);
	jc.gjc_version = GDI_JOB_VERSION;
	if (expect_errno(ioctl(display, GDI_IOC_JOB_CANCEL, &jc), ENOTTY,
	    "display job cancel") != 0)
		goto out;
	if (expect_ok(gfx_bo_create(render, (uint64_t)page_size * 4, NULL, 0,
	    &bo), "bo create") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 16, &vmc),
	    "vm create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, 0,
	    (uint64_t)page_size * 4, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE,
	    0, &map), "vm bind") != 0)
		goto out;
	if (test_cancel_pending(render, vm, bo.gbc_handle) != 0 ||
	    test_cancel_active(render, vm, bo.gbc_handle) != 0 ||
	    test_cancel_stuck(render, vm, bo.gbc_handle) != 0 ||
	    test_timeouts(render, vm, bo.gbc_handle) != 0 ||
	    test_terminal_and_invalid(render, vm, bo.gbc_handle) != 0 ||
	    test_mapping_replace_limit(render, bo.gbc_handle) != 0 ||
	    test_timeout_timer_release(render) != 0) {
		(void) fprintf(stderr, "gate-d-job-cancel subtest failed\n");
		goto out;
	}
	(void) printf("gate-d-job-cancel: ok cancel timeout replace\n");
	rc = EXIT_SUCCESS;
out:
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
