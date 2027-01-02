/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx fixed-engine coverage: verifies all exposed engines (blitter
 * BCS, render RCS, video decode VCS and video enhancement VECS), per-engine
 * queue creation/admission, GGTT and PPGTT job execution on each engine, and
 * cancel/timeout/fault reset recovery with normal execution afterwards on
 * every engine.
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
#define	ENG_COUNT	4U

static const char *const eng_names[ENG_COUNT] = {
	"igfx-bcs0",
	"igfx-rcs0",
	"igfx-vcs0",
	"igfx-vecs0"
};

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
	uint32_t e;
	int rc = -1;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&qq, 0, sizeof (qq));
	if (expect_ok(gfx_engine_query(fd, &eq), "engine query") != 0)
		return (-1);
	if (eq.geq_count != ENG_COUNT) {
		(void) fprintf(stderr, "unexpected engine count %u\n",
		    eq.geq_count);
		return (-1);
	}
	for (e = 0; e < ENG_COUNT; e++) {
		if (eq.geq_engines[e].gei_id != e ||
		    eq.geq_engines[e].gei_capabilities !=
		    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
		    GDI_ENGINE_CAP_USER_COMMAND) ||
		    eq.geq_engines[e].gei_priorities != 1 ||
		    eq.geq_engines[e].gei_max_queue_depth != 16 ||
		    eq.geq_engines[e].gei_max_active != 1 ||
		    strcmp(eq.geq_engines[e].gei_name, eng_names[e]) != 0) {
			(void) fprintf(stderr,
			    "unexpected engine descriptor %u\n", e);
			return (-1);
		}
	}
	if (expect_errno(gfx_queue_create(fd, ENG_COUNT, 0, 4, &qc), ENOENT,
	    "unknown engine") != 0)
		return (-1);
	for (e = 0; e < ENG_COUNT; e++) {
		(void) memset(&qc, 0, sizeof (qc));
		(void) memset(&qq, 0, sizeof (qq));
		if (expect_ok(gfx_queue_create(fd, e, 0, 4, &qc),
		    "engine queue") != 0)
			return (-1);
		if (expect_ok(gfx_queue_query(fd, qc.gqc_handle, &qq),
		    "engine queue query") != 0 || qq.gqq_engine != e ||
		    qq.gqq_priority != 0 || qq.gqq_depth != 4 ||
		    qq.gqq_pending != 0) {
			(void) fprintf(stderr,
			    "unexpected engine %u queue query\n", e);
			(void) gfx_queue_destroy(fd, qc.gqc_handle);
			return (-1);
		}
		if (expect_ok(gfx_queue_destroy(fd, qc.gqc_handle),
		    "destroy engine queue") != 0)
			return (-1);
	}
	rc = 0;
	return (rc);
}

static int
test_engine_jobs(int fd)
{
	gdi_ioc_queue_create_t qc;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	volatile uint32_t *words = NULL;
	uint32_t q[ENG_COUNT];
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t e;
	uint32_t pattern;
	int rc = -1;

	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(q, 0, sizeof (q));
	for (e = 0; e < ENG_COUNT; e++) {
		(void) memset(&qc, 0, sizeof (qc));
		if (expect_ok(gfx_queue_create(fd, e, 0, 4, &qc),
		    "engine queue") != 0)
			goto out;
		q[e] = qc.gqc_handle;
	}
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

	/* GGTT path on every engine. */
	for (e = 0; e < ENG_COUNT; e++) {
		pattern = 0x11110000U + e;
		words[0] = pattern;
		words[1] = 0;
		__sync_synchronize();
		if (expect_ok(submit_job(fd, q[e], 0, bo.gbc_handle, 0,
		    0xb000 + e, 0, &js), "GGTT submit") != 0 ||
		    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
		    words[1] != pattern) {
			(void) fprintf(stderr,
			    "engine %u GGTT readback 0x%x expected 0x%x\n",
			    e, words[1], pattern);
			goto out;
		}
		finish_job(fd, &js);
	}

	/* PPGTT path on every engine using the same VM mapping. */
	if (expect_ok(gfx_vm_create(fd, ENG_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(fd, vm, bo.gbc_handle, ENG_VA,
	    ENG_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "VM bind") != 0)
		goto out;
	for (e = 0; e < ENG_COUNT; e++) {
		pattern = 0x22220000U + e;
		words[0] = pattern;
		words[1] = 0;
		__sync_synchronize();
		if (expect_ok(submit_job(fd, q[e], vm, bo.gbc_handle, 0,
		    0xb100 + e, 0, &js), "PPGTT submit") != 0 ||
		    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
		    words[1] != pattern) {
			(void) fprintf(stderr,
			    "engine %u PPGTT readback 0x%x expected 0x%x\n",
			    e, words[1], pattern);
			goto out;
		}
		finish_job(fd, &js);
	}
	rc = 0;
out:
	finish_job(fd, &js);
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(fd, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, bo.gbc_handle);
	for (e = 0; e < ENG_COUNT; e++) {
		if (q[e] != 0)
			(void) gfx_queue_destroy(fd, q[e]);
	}
	return (rc);
}

static int
test_engine_faults(int fd)
{
	gdi_ioc_queue_create_t qc;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_job_submit_t js;
	volatile uint32_t *words = NULL;
	uint32_t q[ENG_COUNT];
	uint32_t e;
	uint32_t pattern;
	int rc = -1;

	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(q, 0, sizeof (q));
	for (e = 0; e < ENG_COUNT; e++) {
		(void) memset(&qc, 0, sizeof (qc));
		if (expect_ok(gfx_queue_create(fd, e, 0, 4, &qc),
		    "fault engine queue") != 0)
			goto out;
		q[e] = qc.gqc_handle;
	}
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

	for (e = 0; e < ENG_COUNT; e++) {
		/* Cancel on engine e. */
		if (expect_ok(submit_job(fd, q[e], 0, bo.gbc_handle,
		    GDI_JOB_FLAG_TEST_STUCK, 0xc000 + (e * 0x10), 0, &js),
		    "stuck submit") != 0 ||
		    expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
		    "cancel") != 0 ||
		    wait_job(fd, &js, GDI_JOB_STATE_CANCELED) != 0)
			goto out;
		finish_job(fd, &js);

		/* Timeout on engine e. */
		if (expect_ok(submit_job(fd, q[e], 0, bo.gbc_handle,
		    GDI_JOB_FLAG_TEST_STUCK, 0xc001 + (e * 0x10),
		    ENG_SHORT_NS, &js), "timeout submit") != 0 ||
		    wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0)
			goto out;
		finish_job(fd, &js);

		/* Controlled fault on engine e must reset and recover. */
		if (expect_ok(submit_job(fd, q[e], 0, bo.gbc_handle,
		    GDI_JOB_FLAG_TEST_FAULT, 0xc002 + (e * 0x10), 0, &js),
		    "fault submit") != 0 ||
		    wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0)
			goto out;
		finish_job(fd, &js);

		/* Engine e must execute normally after its reset. */
		pattern = 0x60000000U + e;
		words[0] = pattern;
		words[1] = 0;
		__sync_synchronize();
		if (expect_ok(submit_job(fd, q[e], 0, bo.gbc_handle, 0,
		    0xc003 + (e * 0x10), 0, &js),
		    "post-fault submit") != 0 ||
		    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
		    words[1] != pattern) {
			(void) fprintf(stderr,
			    "engine %u post-fault readback 0x%x "
			    "expected 0x%x\n", e, words[1], pattern);
			goto out;
		}
		finish_job(fd, &js);
	}
	rc = 0;
out:
	finish_job(fd, &js);
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, bo.gbc_handle);
	for (e = 0; e < ENG_COUNT; e++) {
		if (q[e] != 0)
			(void) gfx_queue_destroy(fd, q[e]);
	}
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
	(void) printf("gate-f-igfx-engines: ok bcs rcs vcs vecs queue ggtt "
	    "ppgtt cancel timeout fault reset\n");
	rc = EXIT_SUCCESS;
out:
	if (render >= 0)
		(void) close(render);
	return (rc);
}
