/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx accelerator fault-injection matrix: provider submit failure,
 * injected engine-stop failure, lost interrupt timeout, injected reset
 * failure, failed-reset wedging and recovery, and normal job execution
 * after each failure path. Requires bringup_fault_inject=1.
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

#define	FM_BO_BYTES	8192ULL
#define	FM_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	FM_VA		0x00200000ULL
#define	FM_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	FM_STOP_FAIL_MAGIC	0x1f2e3d4dU
#define	FM_IRQ_LOSS_MAGIC	0x1f2e3d4eU
#define	FM_RESET_FAIL_MAGIC	0x1f2e3d4fU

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
submit_job(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_vm_handle = vm;
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, js), "job submit") != 0)
		return (-1);
	return (0);
}

static int
run_job(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    volatile uint32_t *words, uint32_t pattern, int expect_error)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	uint32_t state;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	if (submit_job(fd, vm, bo, flags, token, &js) != 0)
		return (-1);
	if (expect_error) {
		if (expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
		    FM_TIMEOUT_NS), EIO, "error fence") != 0)
			goto out;
	} else if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    FM_TIMEOUT_NS), "normal fence") != 0) {
		goto out;
	}
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "job query") != 0)
		goto out;
	state = jq.gjq_state;
	if (expect_error && state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "error job state=%u\n", state);
		goto out;
	}
	if (!expect_error && state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "normal job state=%u\n", state);
		goto out;
	}
	rc = 0;
out:
	finish_job(fd, &js);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gdi_ioc_delegation_t dlg;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t stuck;
	gdi_ioc_job_query_t jq;
	volatile uint32_t *words = NULL;
	uint32_t vm = 0;
	uint32_t map = 0;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&stuck, 0, sizeof (stuck));
	(void) memset(&jq, 0, sizeof (jq));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_bo_create(render, FM_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		(void) fprintf(stderr, "mmap: %s\n", strerror(errno));
		goto out;
	}
	if (expect_ok(gfx_vm_create(render, FM_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, FM_VA,
	    FM_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "VM bind") != 0)
		goto out;
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0)
		goto out;

	/* Provider submit failure path. */
	if (run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_TEST_SUBMIT_FAIL,
	    0x6001, words, 0x11111111U, 1) != 0 ||
	    run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6002, words, 0x22222222U, 0) != 0)
		goto out;

	/* Injected engine-stop failure wedges until explicit reset. */
	if (run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6003, words, FM_STOP_FAIL_MAGIC, 1) != 0 ||
	    run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6004, words, 0x33333333U, 1) != 0 ||
	    expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "reset after stop failure") != 0 ||
	    run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6005, words, 0x44444444U, 0) != 0)
		goto out;

	/* Lost interrupt forces timeout/reset recovery. */
	if (run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6006, words, FM_IRQ_LOSS_MAGIC, 1) != 0 ||
	    run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6007, words, 0x55555555U, 0) != 0)
		goto out;

	/* Injected engine reset failure wedges until explicit reset. */
	if (run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6008, words, FM_RESET_FAIL_MAGIC, 1) != 0 ||
	    run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x6009, words, 0x66666666U, 1) != 0 ||
	    expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "reset after reset failure") != 0 ||
	    run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x600a, words, 0x77777777U, 0) != 0)
		goto out;

	/* Failed reset retains active job; successful reset terminalizes it. */
	words[0] = 0x88888888U;
	words[1] = 0;
	if (submit_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_TEST_STUCK,
	    0x600b, &stuck) != 0 ||
	    expect_errno(gfx_accel_reset(render, GDI_RESET_FLAG_TEST_FAIL),
	    EIO, "failed reset") != 0)
		goto out;
	if (expect_ok(gfx_job_query(render, stuck.gjs_job_handle, &jq),
	    "query after failed reset") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "failed reset state=%u\n",
		    jq.gjq_state);
		goto out;
	}
	if (expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "reset recovery") != 0 ||
	    expect_ok(gfx_job_query(render, stuck.gjs_job_handle, &jq),
	    "query after reset") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "reset recovery state=%u\n",
		    jq.gjq_state);
		goto out;
	}
	finish_job(render, &stuck);
	if (run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x600c, words, 0x99999999U, 0) != 0)
		goto out;
	(void) printf("gate-f-igfx-fault-matrix: ok submit stop irq reset "
	    "wedged\n");
	rc = EXIT_SUCCESS;
out:
	finish_job(render, &stuck);
	if (dlg.gdlg_handle != 0)
		(void) gfx_accel_delegation_destroy(render, dlg.gdlg_handle);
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
