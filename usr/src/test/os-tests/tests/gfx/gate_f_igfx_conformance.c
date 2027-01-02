/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx command/path conformance: engine descriptor and queue
 * validation/admission, in-order queue depth, GGTT and PPGTT job paths,
 * idempotent token retry, malformed descriptor rejection, missing-BO and
 * unmapped-VM failure semantics, and stale handle rejection after destroy.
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
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

#define	CONF_BO_BYTES	8192ULL
#define	CONF_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	CONF_VA		0x00200000ULL
#define	CONF_TIMEOUT_NS	(10ULL * 1000000000ULL)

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
wait_job(int fd, gdi_ioc_job_submit_t *js, uint32_t expect_state)
{
	gdi_ioc_job_query_t jq;

	if (expect_state == GDI_JOB_STATE_COMPLETED) {
		if (expect_ok(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
		    CONF_TIMEOUT_NS), "job fence") != 0)
			return (-1);
	} else if (expect_errno(gfx_sync_wait_one(fd, js->gjs_fence_handle,
	    0, CONF_TIMEOUT_NS), EIO, "error job fence") != 0) {
		return (-1);
	}
	if (expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq),
	    "job query") != 0 || jq.gjq_state != expect_state) {
		(void) fprintf(stderr, "job state=%u expected=%u\n",
		    jq.gjq_state, expect_state);
		return (-1);
	}
	return (0);
}

static int
test_engine_queue(int fd)
{
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_queue_query_t qq;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js[3];
	uint32_t queue = 0;
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t i;
	int rc = -1;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&qq, 0, sizeof (qq));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(js, 0, sizeof (js));
	if (expect_ok(gfx_engine_query(fd, &eq), "engine query") != 0)
		return (-1);
	if (eq.geq_count != 4 ||
	    eq.geq_engines[0].gei_id != 0 ||
	    eq.geq_engines[0].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    eq.geq_engines[0].gei_priorities != 1 ||
	    eq.geq_engines[0].gei_max_queue_depth != 16 ||
	    eq.geq_engines[0].gei_max_active != 1 ||
	    strcmp(eq.geq_engines[0].gei_name, "igfx-bcs0") != 0 ||
	    eq.geq_engines[1].gei_id != 1 ||
	    eq.geq_engines[1].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    eq.geq_engines[1].gei_priorities != 1 ||
	    eq.geq_engines[1].gei_max_queue_depth != 16 ||
	    eq.geq_engines[1].gei_max_active != 1 ||
	    strcmp(eq.geq_engines[1].gei_name, "igfx-rcs0") != 0 ||
	    eq.geq_engines[2].gei_id != 2 ||
	    eq.geq_engines[2].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    eq.geq_engines[2].gei_priorities != 1 ||
	    eq.geq_engines[2].gei_max_queue_depth != 16 ||
	    eq.geq_engines[2].gei_max_active != 1 ||
	    strcmp(eq.geq_engines[2].gei_name, "igfx-vcs0") != 0 ||
	    eq.geq_engines[3].gei_id != 3 ||
	    eq.geq_engines[3].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    eq.geq_engines[3].gei_priorities != 1 ||
	    eq.geq_engines[3].gei_max_queue_depth != 16 ||
	    eq.geq_engines[3].gei_max_active != 1 ||
	    strcmp(eq.geq_engines[3].gei_name, "igfx-vecs0") != 0) {
		(void) fprintf(stderr, "unexpected engine descriptor\n");
		return (-1);
	}
	if (expect_errno(gfx_queue_create(fd, 99, 0, 1, &qc), ENOENT,
	    "unknown engine") != 0 ||
	    expect_errno(gfx_queue_create(fd, 0, 1, 1, &qc), EINVAL,
	    "priority out of range") != 0 ||
	    expect_errno(gfx_queue_create(fd, 0, 0, 17, &qc), EINVAL,
	    "queue depth range") != 0 ||
	    expect_ok(gfx_queue_create(fd, 0, 0, 0, &qc),
	    "default depth queue") != 0 ||
	    qc.gqc_depth != 16 ||
	    expect_ok(gfx_queue_destroy(fd, qc.gqc_handle),
	    "destroy default queue") != 0 ||
	    expect_ok(gfx_queue_create(fd, 0, 0, 2, &qc),
	    "depth 2 queue") != 0)
		return (-1);
	queue = qc.gqc_handle;
	if (expect_ok(gfx_queue_query(fd, queue, &qq), "queue query") != 0 ||
	    qq.gqq_engine != 0 || qq.gqq_priority != 0 ||
	    qq.gqq_depth != 2 || qq.gqq_pending != 0 ||
	    expect_ok(gfx_bo_create(fd, CONF_BO_BYTES, NULL, 0, &bo),
	    "queue BO create") != 0 ||
	    expect_ok(gfx_vm_create(fd, CONF_VM_BYTES, &vmc),
	    "queue VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(fd, vm, bo.gbc_handle, CONF_VA,
	    CONF_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "queue VM bind") != 0)
		goto out;

	/* Queue depth includes pending and active work. */
	for (i = 0; i < 2; i++) {
		(void) memset(&js[i], 0, sizeof (js[i]));
		js[i].gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
		js[i].gjs_queue_handle = queue;
		js[i].gjs_vm_handle = vm;
		js[i].gjs_bo_handle = bo.gbc_handle;
		js[i].gjs_token = 0x900 + i;
		if (expect_ok(gfx_job_submit(fd, &js[i]),
		    "queued stuck job") != 0)
			goto out;
	}
	(void) memset(&js[2], 0, sizeof (js[2]));
	js[2].gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js[2].gjs_queue_handle = queue;
	js[2].gjs_vm_handle = vm;
	js[2].gjs_bo_handle = bo.gbc_handle;
	js[2].gjs_token = 0x902;
	if (expect_errno(gfx_job_submit(fd, &js[2]), ENOSPC,
	    "queue depth limit") != 0)
		goto out;
	for (i = 0; i < 2; i++) {
		if (expect_ok(gfx_job_cancel(fd, js[i].gjs_job_handle),
		    "cancel queued job") != 0 ||
		    wait_job(fd, &js[i], GDI_JOB_STATE_CANCELED) != 0)
			goto out;
		finish_job(fd, &js[i]);
	}
	if (expect_ok(gfx_queue_destroy(fd, queue), "destroy queue") != 0)
		goto out;
	queue = 0;
	rc = 0;
out:
	for (i = 0; i < 2; i++)
		finish_job(fd, &js[i]);
	if (queue != 0)
		(void) gfx_queue_destroy(fd, queue);
	if (vm != 0)
		(void) gfx_vm_destroy(fd, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, bo.gbc_handle);
	return (rc);
}

static int
test_job_paths(int fd)
{
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_submit_t dup;
	gdi_ioc_job_submit_t empty;
	gdi_ioc_job_submit_t unmapped;
	gdi_ioc_vm_query_t vmq;
	volatile uint32_t *words = NULL;
	uint32_t vm = 0;
	uint32_t map = 0;
	int rc = -1;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&dup, 0, sizeof (dup));
	(void) memset(&empty, 0, sizeof (empty));
	(void) memset(&unmapped, 0, sizeof (unmapped));
	if (expect_ok(gfx_bo_create(fd, CONF_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0)
		return (-1);
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}

	/* GGTT path (no VM). */
	words[0] = 0x11112222U;
	words[1] = 0;
	__sync_synchronize();
	js.gjs_bo_handle = bo.gbc_handle;
	js.gjs_token = 0xa01;
	if (expect_ok(gfx_job_submit(fd, &js), "GGTT job submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x11112222U) {
		(void) fprintf(stderr, "GGTT readback 0x%x\n", words[1]);
		goto out;
	}
	finish_job(fd, &js);

	/* PPGTT path with VM mapping. */
	if (expect_ok(gfx_vm_create(fd, CONF_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(fd, vm, bo.gbc_handle, CONF_VA,
	    CONF_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "VM bind") != 0)
		goto out;
	words[0] = 0x33334444U;
	words[1] = 0;
	__sync_synchronize();
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo.gbc_handle;
	js.gjs_token = 0xa02;
	if (expect_ok(gfx_job_submit(fd, &js), "PPGTT job submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x33334444U) {
		(void) fprintf(stderr, "PPGTT readback 0x%x\n", words[1]);
		goto out;
	}

	/* Idempotent token retry returns the existing job. */
	dup = js;
	dup.gjs_job_handle = 0;
	dup.gjs_job_id = 0;
	dup.gjs_fence_handle = 0;
	dup.gjs_fence_id = 0;
	if (expect_ok(gfx_job_submit(fd, &dup), "token retry") != 0 ||
	    dup.gjs_job_handle != js.gjs_job_handle ||
	    dup.gjs_job_id != js.gjs_job_id ||
	    dup.gjs_fence_handle != js.gjs_fence_handle) {
		(void) fprintf(stderr, "token retry did not return same job\n");
		goto out;
	}
	if (expect_errno(gfx_job_cancel(fd, js.gjs_job_handle), EALREADY,
	    "cancel terminal job") != 0)
		goto out;
	finish_job(fd, &js);

	/* Missing BO fails closed at provider submission. */
	empty.gjs_token = 0xa03;
	if (expect_ok(gfx_job_submit(fd, &empty), "missing BO submit") != 0 ||
	    empty.gjs_state != GDI_JOB_STATE_ERROR ||
	    wait_job(fd, &empty, GDI_JOB_STATE_ERROR) != 0)
		goto out;
	finish_job(fd, &empty);

	/* VM with unmapped BO fails at core admission. */
	unmapped.gjs_vm_handle = vm;
	unmapped.gjs_bo_handle = bo.gbc_handle;
	unmapped.gjs_token = 0xa04;
	{
		gdi_ioc_vm_create_t vmc2;
		uint32_t vm2 = 0;

		(void) memset(&vmc2, 0, sizeof (vmc2));
		if (expect_ok(gfx_vm_create(fd, CONF_VM_BYTES, &vmc2),
		    "unmapped VM create") != 0)
			goto out;
		vm2 = vmc2.gvc_handle;
		unmapped.gjs_vm_handle = vm2;
		if (expect_errno(gfx_job_submit(fd, &unmapped), ENOENT,
		    "unmapped VM job") != 0) {
			(void) gfx_vm_destroy(fd, vm2);
			goto out;
		}
		(void) gfx_vm_destroy(fd, vm2);
	}

	/* Malformed job descriptor validation. */
	(void) memset(&js, 0, sizeof (js));
	js.gjs_size = sizeof (js) - 1;
	js.gjs_version = GDI_JOB_VERSION;
	js.gjs_token = 0xa05;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "bad job size") != 0)
		goto out;
	js.gjs_size = sizeof (js);
	js.gjs_version = GDI_JOB_VERSION + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "bad job version") != 0)
		goto out;
	js.gjs_version = GDI_JOB_VERSION;
	js.gjs_token = 0;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "zero token") != 0)
		goto out;
	js.gjs_token = 0xa05;
	js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK | GDI_JOB_FLAG_TEST_FAULT;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "stuck fault combo") != 0)
		goto out;
	js.gjs_flags = GDI_JOB_FLAG_TEST_SUBMIT_FAIL |
	    GDI_JOB_FLAG_TEST_FAULT;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "submit fail combo") != 0)
		goto out;
	js.gjs_flags = 0;
	js.gjs_timeout_ns = GDI_JOB_TIMEOUT_MAX_NS + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "oversized timeout") != 0)
		goto out;
	js.gjs_timeout_ns = 0;
	js.gjs_reserved1 = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "job reserved") != 0)
		goto out;

	/* Stale handles after destroy. */
	finish_job(fd, &js);
	if (expect_ok(gfx_vm_destroy(fd, vm), "VM destroy") != 0)
		goto out;
	vm = 0;
	if (expect_errno(gfx_vm_query(fd, vmc.gvc_handle, &vmq),
	    EBADF, "stale VM") != 0)
		goto out;
	if (expect_ok(gfx_bo_destroy(fd, bo.gbc_handle), "BO destroy") != 0)
		goto out;
	bo.gbc_handle = 0;
	rc = 0;
out:
	finish_job(fd, &js);
	finish_job(fd, &dup);
	finish_job(fd, &empty);
	finish_job(fd, &unmapped);
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(fd, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, bo.gbc_handle);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	int render = -1;
	int rc = EXIT_FAILURE;

	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (test_engine_queue(render) != 0 ||
	    test_job_paths(render) != 0)
		goto out;
	(void) printf("gate-f-igfx-conformance: ok engine queue ggtt ppgtt "
	    "token invalid stale\n");
	rc = EXIT_SUCCESS;
out:
	if (render >= 0)
		(void) close(render);
	return (rc);
}
