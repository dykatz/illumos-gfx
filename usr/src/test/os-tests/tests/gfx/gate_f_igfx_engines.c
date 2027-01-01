/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx fixed-engine coverage: verifies both exposed engines (blitter
 * BCS and render RCS), per-engine queue creation/admission, GGTT and PPGTT
 * job execution on each engine, engine-1 cancel/timeout/fault recovery, and
 * normal execution on both engines after an RCS fault reset.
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

#define	ENG_BO_BYTES	8192ULL
#define	ENG_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	ENG_VA		0x00200000ULL
#define	ENG_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	ENG_SHORT_NS	(50ULL * 1000000ULL)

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
submit_job(int fd, uint32_t queue, uint32_t vm, uint32_t bo, uint32_t flags,
    uint64_t token, uint64_t timeout_ns, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_queue_handle = queue;
	js->gjs_vm_handle = vm;
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	js->gjs_timeout_ns = timeout_ns;
	return (gfx_job_submit(fd, js));
}

static int
wait_job(int fd, gdi_ioc_job_submit_t *js, uint32_t expect_state)
{
	gdi_ioc_job_query_t jq;

	if (expect_state == GDI_JOB_STATE_COMPLETED) {
		if (expect_ok(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
		    ENG_TIMEOUT_NS), "job fence") != 0)
			return (-1);
	} else if (expect_errno(gfx_sync_wait_one(fd, js->gjs_fence_handle,
	    0, ENG_TIMEOUT_NS), EIO, "error job fence") != 0) {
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
test_engines_and_queues(int fd)
{
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_queue_query_t qq;
	uint32_t q1 = 0;
	int rc = -1;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&qq, 0, sizeof (qq));
	if (expect_ok(gfx_engine_query(fd, &eq), "engine query") != 0)
		return (-1);
	if (eq.geq_count != 2 ||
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
	    strcmp(eq.geq_engines[1].gei_name, "igfx-rcs0") != 0) {
		(void) fprintf(stderr, "unexpected engine descriptors\n");
		return (-1);
	}
	if (expect_errno(gfx_queue_create(fd, 2, 0, 4, &qc), ENOENT,
	    "unknown engine") != 0 ||
	    expect_ok(gfx_queue_create(fd, 1, 0, 4, &qc),
	    "engine 1 queue") != 0)
		return (-1);
	q1 = qc.gqc_handle;
	if (expect_ok(gfx_queue_query(fd, q1, &qq), "engine 1 queue query") !=
	    0 || qq.gqq_engine != 1 || qq.gqq_priority != 0 ||
	    qq.gqq_depth != 4 || qq.gqq_pending != 0) {
		(void) fprintf(stderr, "unexpected engine 1 queue query\n");
		goto out;
	}
	if (expect_ok(gfx_queue_destroy(fd, q1), "destroy engine 1 queue") !=
	    0)
		goto out;
	q1 = 0;
	rc = 0;
out:
	if (q1 != 0)
		(void) gfx_queue_destroy(fd, q1);
	return (rc);
}

static int
test_engine_jobs(int fd)
{
	gdi_ioc_queue_create_t qc0;
	gdi_ioc_queue_create_t qc1;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	volatile uint32_t *words = NULL;
	uint32_t q0 = 0;
	uint32_t q1 = 0;
	uint32_t vm = 0;
	uint32_t map = 0;
	int rc = -1;

	(void) memset(&qc0, 0, sizeof (qc0));
	(void) memset(&qc1, 0, sizeof (qc1));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&js, 0, sizeof (js));
	if (expect_ok(gfx_queue_create(fd, 0, 0, 4, &qc0),
	    "engine 0 queue") != 0 ||
	    expect_ok(gfx_queue_create(fd, 1, 0, 4, &qc1),
	    "engine 1 queue") != 0)
		goto out;
	q0 = qc0.gqc_handle;
	q1 = qc1.gqc_handle;
	if (expect_ok(gfx_bo_create(fd, ENG_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}

	/* GGTT path on both engines. */
	words[0] = 0x1111a1a1U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_job(fd, q1, 0, bo.gbc_handle, 0, 0xb001,
	    0, &js), "engine 1 GGTT submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x1111a1a1U) {
		(void) fprintf(stderr, "engine 1 GGTT readback 0x%x\n",
		    words[1]);
		goto out;
	}
	finish_job(fd, &js);
	words[0] = 0x2222b2b2U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_job(fd, q0, 0, bo.gbc_handle, 0, 0xb002,
	    0, &js), "engine 0 GGTT submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x2222b2b2U) {
		(void) fprintf(stderr, "engine 0 GGTT readback 0x%x\n",
		    words[1]);
		goto out;
	}
	finish_job(fd, &js);

	/* PPGTT path on both engines using the same VM mapping. */
	if (expect_ok(gfx_vm_create(fd, ENG_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(fd, vm, bo.gbc_handle, ENG_VA,
	    ENG_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "VM bind") != 0)
		goto out;
	words[0] = 0x3333c3c3U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_job(fd, q1, vm, bo.gbc_handle, 0, 0xb003,
	    0, &js), "engine 1 PPGTT submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x3333c3c3U) {
		(void) fprintf(stderr, "engine 1 PPGTT readback 0x%x\n",
		    words[1]);
		goto out;
	}
	finish_job(fd, &js);
	words[0] = 0x4444d4d4U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_job(fd, q0, vm, bo.gbc_handle, 0, 0xb004,
	    0, &js), "engine 0 PPGTT submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x4444d4d4U) {
		(void) fprintf(stderr, "engine 0 PPGTT readback 0x%x\n",
		    words[1]);
		goto out;
	}
	finish_job(fd, &js);
	rc = 0;
out:
	finish_job(fd, &js);
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(fd, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, bo.gbc_handle);
	if (q1 != 0)
		(void) gfx_queue_destroy(fd, q1);
	if (q0 != 0)
		(void) gfx_queue_destroy(fd, q0);
	return (rc);
}

static int
test_engine_faults(int fd)
{
	gdi_ioc_queue_create_t qc0;
	gdi_ioc_queue_create_t qc1;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_job_submit_t js;
	volatile uint32_t *words = NULL;
	uint32_t q0 = 0;
	uint32_t q1 = 0;
	int rc = -1;

	(void) memset(&qc0, 0, sizeof (qc0));
	(void) memset(&qc1, 0, sizeof (qc1));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&js, 0, sizeof (js));
	if (expect_ok(gfx_queue_create(fd, 0, 0, 4, &qc0),
	    "fault engine 0 queue") != 0 ||
	    expect_ok(gfx_queue_create(fd, 1, 0, 4, &qc1),
	    "fault engine 1 queue") != 0)
		goto out;
	q0 = qc0.gqc_handle;
	q1 = qc1.gqc_handle;
	if (expect_ok(gfx_bo_create(fd, ENG_BO_BYTES, NULL, 0, &bo),
	    "fault BO create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}

	/* Cancel on engine 1. */
	words[0] = 0x5555e5e5U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_job(fd, q1, 0, bo.gbc_handle,
	    GDI_JOB_FLAG_TEST_STUCK, 0xc001, 0, &js),
	    "engine 1 stuck submit") != 0 ||
	    expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
	    "engine 1 cancel") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_CANCELED) != 0)
		goto out;
	finish_job(fd, &js);

	/* Timeout on engine 1. */
	if (expect_ok(submit_job(fd, q1, 0, bo.gbc_handle,
	    GDI_JOB_FLAG_TEST_STUCK, 0xc002, ENG_SHORT_NS, &js),
	    "engine 1 timeout submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0)
		goto out;
	finish_job(fd, &js);

	/* Controlled engine fault on engine 1 must reset and recover. */
	if (expect_ok(submit_job(fd, q1, 0, bo.gbc_handle,
	    GDI_JOB_FLAG_TEST_FAULT, 0xc003, 0, &js),
	    "engine 1 fault submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0)
		goto out;
	finish_job(fd, &js);

	/* Both engines must execute normally after the RCS reset. */
	words[0] = 0x6666f6f6U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_job(fd, q1, 0, bo.gbc_handle, 0, 0xc004,
	    0, &js), "engine 1 post-fault submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x6666f6f6U) {
		(void) fprintf(stderr, "engine 1 post-fault readback 0x%x\n",
		    words[1]);
		goto out;
	}
	finish_job(fd, &js);
	words[0] = 0x7777a7a7U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_job(fd, q0, 0, bo.gbc_handle, 0, 0xc005,
	    0, &js), "engine 0 post-fault submit") != 0 ||
	    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != 0x7777a7a7U) {
		(void) fprintf(stderr, "engine 0 post-fault readback 0x%x\n",
		    words[1]);
		goto out;
	}
	finish_job(fd, &js);
	rc = 0;
out:
	finish_job(fd, &js);
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, bo.gbc_handle);
	if (q1 != 0)
		(void) gfx_queue_destroy(fd, q1);
	if (q0 != 0)
		(void) gfx_queue_destroy(fd, q0);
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
	if (test_engines_and_queues(render) != 0 ||
	    test_engine_jobs(render) != 0 ||
	    test_engine_faults(render) != 0)
		goto out;
	(void) printf("gate-f-igfx-engines: ok bcs rcs queue ggtt ppgtt "
	    "cancel timeout fault reset\n");
	rc = EXIT_SUCCESS;
out:
	if (render >= 0)
		(void) close(render);
	return (rc);
}
