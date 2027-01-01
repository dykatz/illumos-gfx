/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx accelerator cancellation, timeout and wedged-role hardening:
 * explicit cancel of active stuck jobs, timeout terminalization, failed
 * reset wedging, wedged-role submission rejection, successful reset
 * recovery and post-recovery normal job execution.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

#define	IGFX_CANCEL_BO_BYTES	8192ULL
#define	IGFX_CANCEL_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	IGFX_CANCEL_TIMEOUT_NS	(10ULL * 1000000000ULL)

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
	if (rv != -1 || errno != err) {
		(void) fprintf(stderr, "%s: expected %s, got %s\n", what,
		    strerror(err), rv == 0 ? "success" : strerror(errno));
		return (-1);
	}
	return (0);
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
submit_job(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    uint64_t timeout_ns, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_vm_handle = vm;
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	js->gjs_timeout_ns = timeout_ns;
	if (gfx_job_submit(fd, js) != 0) {
		(void) fprintf(stderr, "job submit token %llu: %s\n",
		    (unsigned long long)token, strerror(errno));
		return (-1);
	}
	return (0);
}

static int
job_state(int fd, uint32_t handle, uint32_t *state)
{
	gdi_ioc_job_query_t jq;

	if (gfx_job_query(fd, handle, &jq) != 0) {
		(void) fprintf(stderr, "job query: %s\n", strerror(errno));
		return (-1);
	}
	*state = jq.gjq_state;
	return (0);
}

static void
finish_job(int fd, gdi_ioc_job_submit_t *js)
{
	if (js->gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, js->gjs_job_handle);
	if (js->gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, js->gjs_fence_handle);
	(void) memset(js, 0, sizeof (*js));
}

static int
run_normal_job(int fd, uint32_t vm, uint32_t bo, uint64_t token,
    volatile uint32_t *words, uint32_t pattern)
{
	gdi_ioc_job_submit_t js;
	int rc = -1;

	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	if (submit_job(fd, vm, bo, GDI_JOB_FLAG_NONE, token, 0, &js) != 0)
		return (-1);
	if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_CANCEL_TIMEOUT_NS), "normal job fence") != 0 ||
	    words[1] != pattern) {
		(void) fprintf(stderr,
		    "normal job readback 0x%x expected 0x%x\n",
		    words[1], pattern);
		goto out;
	}
	rc = 0;
out:
	finish_job(fd, &js);
	return (rc);
}

static int
test_cancel_active(int fd, uint32_t vm, uint32_t bo)
{
	gdi_ioc_job_submit_t js;
	uint32_t state = 0;
	int rc = -1;

	if (submit_job(fd, vm, bo, GDI_JOB_FLAG_TEST_STUCK, 0x201, 0,
	    &js) != 0 || js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "stuck job setup failed\n");
		goto out;
	}
	if (expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
	    "cancel stuck job") != 0 ||
	    expect_ok(job_state(fd, js.gjs_job_handle, &state),
	    "query canceled job") != 0 ||
	    state != GDI_JOB_STATE_CANCELED ||
	    expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(100)), EIO, "canceled fence") != 0) {
		(void) fprintf(stderr, "cancel state=%u\n", state);
		goto out;
	}
	if (expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
	    "double cancel") != 0)
		goto out;
	rc = 0;
out:
	finish_job(fd, &js);
	return (rc);
}

static int
test_timeout_active(int fd, uint32_t vm, uint32_t bo)
{
	gdi_ioc_job_submit_t js;
	uint32_t state = 0;
	int rc = -1;

	if (submit_job(fd, vm, bo, GDI_JOB_FLAG_TEST_STUCK, 0x202,
	    ms(100), &js) != 0 || js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "timeout job setup failed\n");
		goto out;
	}
	if (expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_CANCEL_TIMEOUT_NS), EIO, "timeout fence") != 0 ||
	    expect_ok(job_state(fd, js.gjs_job_handle, &state),
	    "query timed out job") != 0 ||
	    state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "timeout state=%u\n", state);
		goto out;
	}
	rc = 0;
out:
	finish_job(fd, &js);
	return (rc);
}

static int
test_wedged_reset(int fd, uint32_t vm, uint32_t bo, volatile uint32_t *words)
{
	gdi_ioc_delegation_t dlg;
	gdi_ioc_job_submit_t stuck;
	gdi_ioc_job_submit_t rejected;
	uint32_t state = 0;
	int rc = -1;

	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&stuck, 0, sizeof (stuck));
	(void) memset(&rejected, 0, sizeof (rejected));
	if (expect_ok(gfx_accel_delegation_create(fd,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0)
		return (-1);
	if (submit_job(fd, vm, bo, GDI_JOB_FLAG_TEST_STUCK, 0x203, 0,
	    &stuck) != 0 || stuck.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "wedged test stuck setup failed\n");
		goto out;
	}
	if (expect_errno(gfx_accel_reset(fd, GDI_RESET_FLAG_TEST_FAIL), EIO,
	    "failed reset") != 0 ||
	    expect_ok(job_state(fd, stuck.gjs_job_handle, &state),
	    "query after failed reset") != 0 ||
	    state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "failed reset job state=%u\n", state);
		goto out_stuck;
	}
	if (submit_job(fd, vm, bo, GDI_JOB_FLAG_NONE, 0x204, 0,
	    &rejected) != 0 || rejected.gjs_state != GDI_JOB_STATE_ERROR ||
	    expect_errno(gfx_sync_wait_one(fd, rejected.gjs_fence_handle, 0,
	    ms(100)), EIO, "wedged rejected fence") != 0) {
		(void) fprintf(stderr, "wedged rejection state=%u\n",
		    rejected.gjs_state);
		goto out_rejected;
	}
	finish_job(fd, &rejected);
	if (expect_ok(gfx_accel_reset(fd, GDI_RESET_FLAG_NONE),
	    "reset recovery") != 0 ||
	    expect_ok(job_state(fd, stuck.gjs_job_handle, &state),
	    "query after reset") != 0 ||
	    state != GDI_JOB_STATE_ERROR ||
	    expect_errno(gfx_sync_wait_one(fd, stuck.gjs_fence_handle, 0,
	    ms(100)), EIO, "reset terminalized fence") != 0) {
		(void) fprintf(stderr, "reset recovery state=%u\n", state);
		goto out_stuck;
	}
	finish_job(fd, &stuck);
	if (run_normal_job(fd, vm, bo, 0x205, words, 0x11223344U) != 0)
		goto out;
	rc = 0;
	goto out;
out_rejected:
	finish_job(fd, &rejected);
out_stuck:
	finish_job(fd, &stuck);
out:
	if (dlg.gdlg_handle != 0)
		(void) gfx_accel_delegation_destroy(fd, dlg.gdlg_handle);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	volatile uint32_t *words = NULL;
	uint32_t vm = 0;
	uint32_t map = 0;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_bo_create(render, IGFX_CANCEL_BO_BYTES, NULL, 0,
	    &bo), "bo create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		(void) fprintf(stderr, "mmap: %s\n", strerror(errno));
		goto out;
	}
	if (expect_ok(gfx_vm_create(render, IGFX_CANCEL_VM_BYTES, &vmc),
	    "vm create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, 0,
	    IGFX_CANCEL_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &map), "vm bind") != 0)
		goto out;
	if (run_normal_job(render, vm, bo.gbc_handle, 0x200, words,
	    0xa5a55a5aU) != 0 ||
	    test_cancel_active(render, vm, bo.gbc_handle) != 0 ||
	    run_normal_job(render, vm, bo.gbc_handle, 0x206, words,
	    0x5a5aa5a5U) != 0 ||
	    test_timeout_active(render, vm, bo.gbc_handle) != 0 ||
	    run_normal_job(render, vm, bo.gbc_handle, 0x207, words,
	    0x13579bdfU) != 0 ||
	    test_wedged_reset(render, vm, bo.gbc_handle, words) != 0) {
		(void) fprintf(stderr, "gate-f-igfx-cancel subtest failed\n");
		goto out;
	}
	(void) printf("gate-f-igfx-cancel: ok cancel timeout wedged reset\n");
	rc = EXIT_SUCCESS;
out:
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
