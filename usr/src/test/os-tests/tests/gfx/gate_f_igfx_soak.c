/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx accelerator soak: repeated normal jobs mixed with controlled
 * engine faults, stuck-job timeouts, cancels, explicit resets and VM mapping
 * churn.  Intended as longer-run I01 conformance evidence on hardware.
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

#define	SOAK_DEFAULT_CYCLES	24U
#define	SOAK_MAX_CYCLES		200U
#define	SOAK_BO_BYTES		8192ULL
#define	SOAK_VM_BYTES		(4ULL * 1024ULL * 1024ULL)
#define	SOAK_VA			0x00200000ULL
#define	SOAK_VA2		0x00300000ULL
#define	SOAK_TIMEOUT_NS		(10ULL * 1000000000ULL)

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
wait_vm_idle(int fd, uint32_t vm, uint32_t bo, uint32_t *mapp)
{
	uint32_t i;
	int rv;

	for (i = 0; i < 200; i++) {
		rv = gdi_vm_bind(fd, vm, bo, SOAK_VA, SOAK_BO_BYTES,
		    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE,
		    GDI_VM_BIND_REPLACE, mapp);
		if (rv == 0)
			return (0);
		if (errno != EBUSY) {
			(void) fprintf(stderr, "wait_vm_idle bind: %s\n",
			    strerror(errno));
			return (-1);
		}
		(void) usleep(5000);
	}
	(void) fprintf(stderr, "wait_vm_idle timed out\n");
	return (-1);
}

static int
run_job(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    uint64_t timeout_ns, uint32_t expect_state, volatile uint32_t *words,
    uint32_t pattern)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_flags = flags;
	js.gjs_token = token;
	js.gjs_timeout_ns = timeout_ns;
	if (expect_ok(gdi_job_submit(fd, &js), "job submit") != 0)
		return (-1);
	if (expect_state == GDI_JOB_STATE_COMPLETED) {
		if (expect_ok(gdi_sync_wait_one(fd, js.gjs_fence_handle, 0,
		    SOAK_TIMEOUT_NS), "job fence") != 0)
			goto out;
	} else if (expect_errno(gdi_sync_wait_one(fd, js.gjs_fence_handle,
	    0, SOAK_TIMEOUT_NS), EIO, "error job fence") != 0) {
		goto out;
	}
	if (expect_ok(gdi_job_query(fd, js.gjs_job_handle, &jq),
	    "job query") != 0 || jq.gjq_state != expect_state) {
		(void) fprintf(stderr, "soak job state=%u expected=%u\n",
		    jq.gjq_state, expect_state);
		goto out;
	}
	if (expect_state == GDI_JOB_STATE_COMPLETED &&
	    words[1] != pattern) {
		(void) fprintf(stderr, "soak readback=0x%x expected=0x%x\n",
		    words[1], pattern);
		goto out;
	}
	rc = 0;
out:
	(void) gdi_job_destroy(fd, js.gjs_job_handle);
	(void) gdi_sync_destroy(fd, js.gjs_fence_handle);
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
	uint32_t map2 = 0;
	uint32_t cycles = SOAK_DEFAULT_CYCLES;
	uint32_t jobs = 0;
	uint32_t faults = 0;
	uint32_t timeouts = 0;
	uint32_t cancels = 0;
	uint32_t resets = 0;
	uint32_t binds = 0;
	uint32_t i;
	unsigned long parsed;
	char *endp = NULL;
	int render = -1;
	int rc = EXIT_FAILURE;

	if (argc > 2) {
		parsed = strtoul(argv[2], &endp, 10);
		if (endp == argv[2] || *endp != '\0' || parsed == 0 ||
		    parsed > SOAK_MAX_CYCLES) {
			(void) fprintf(stderr, "invalid soak cycles: %s\n",
			    argv[2]);
			return (EXIT_FAILURE);
		}
		cycles = (uint32_t)parsed;
	}
	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&stuck, 0, sizeof (stuck));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gdi_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0 ||
	    expect_ok(gdi_bo_create(render, SOAK_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0 ||
	    expect_ok(gdi_vm_create(render, SOAK_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}
	vm = vmc.gvc_handle;
	if (expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle, SOAK_VA,
	    SOAK_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "VM bind") != 0)
		goto out;

	for (i = 0; i < cycles; i++) {
		uint64_t token = 0xb000 + (uint64_t)i * 8 + 1;

		if (run_job(render, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE,
		    token, 0, GDI_JOB_STATE_COMPLETED, words,
		    0x40000000U + i) != 0)
			goto out;
		jobs++;
		if ((i % 5) == 4) {
			if (run_job(render, vm, bo.gbc_handle,
			    GDI_JOB_FLAG_TEST_FAULT, token + 1, 0,
			    GDI_JOB_STATE_ERROR, words, 0xdead0000U + i) != 0)
				goto out;
			faults++;
		}
		if ((i % 7) == 6) {
			if (run_job(render, vm, bo.gbc_handle,
			    GDI_JOB_FLAG_TEST_STUCK, token + 2, ms(50),
			    GDI_JOB_STATE_ERROR, words, 0) != 0)
				goto out;
			timeouts++;
			if (wait_vm_idle(render, vm, bo.gbc_handle,
			    &map) != 0)
				goto out;
		}
		if ((i % 9) == 8) {
			(void) memset(&stuck, 0, sizeof (stuck));
			stuck.gjs_vm_handle = vm;
			stuck.gjs_bo_handle = bo.gbc_handle;
			stuck.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
			stuck.gjs_token = token + 3;
			if (expect_ok(gdi_job_submit(render, &stuck),
			    "cancel job submit") != 0 ||
			    expect_ok(gdi_job_cancel(render,
			    stuck.gjs_job_handle), "cancel job") != 0 ||
			    expect_errno(gdi_sync_wait_one(render,
			    stuck.gjs_fence_handle, 0, SOAK_TIMEOUT_NS), EIO,
			    "cancel fence") != 0 ||
			    expect_ok(gdi_job_query(render,
			    stuck.gjs_job_handle, &jq), "cancel query") != 0 ||
			    jq.gjq_state != GDI_JOB_STATE_CANCELED) {
				if (stuck.gjs_job_handle != 0)
					(void) gdi_job_destroy(render,
					    stuck.gjs_job_handle);
				if (stuck.gjs_fence_handle != 0)
					(void) gdi_sync_destroy(render,
					    stuck.gjs_fence_handle);
				goto out;
			}
			(void) gdi_job_destroy(render, stuck.gjs_job_handle);
			(void) gdi_sync_destroy(render,
			    stuck.gjs_fence_handle);
			(void) memset(&stuck, 0, sizeof (stuck));
			cancels++;
			if (wait_vm_idle(render, vm, bo.gbc_handle,
			    &map) != 0)
				goto out;
		}
		if ((i % 8) == 7) {
			if (expect_ok(gdi_accel_reset(render,
			    GDI_RESET_FLAG_NONE), "explicit reset") != 0)
				goto out;
			resets++;
		}
		if ((i % 4) == 3 || (i % 11) == 10) {
			if (expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle,
			    SOAK_VA2, SOAK_BO_BYTES,
			    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map2),
			    "extra bind") != 0 ||
			    expect_ok(gdi_vm_unbind(render, vm, SOAK_VA2,
			    SOAK_BO_BYTES), "extra unbind") != 0)
				goto out;
			binds++;
		}
	}
	if (expect_ok(gdi_vm_destroy(render, vm), "VM destroy") != 0)
		goto out;
	vm = 0;
	if (expect_ok(gdi_bo_destroy(render, bo.gbc_handle),
	    "BO destroy") != 0)
		goto out;
	bo.gbc_handle = 0;
	(void) printf("gate-f-igfx-soak: ok cycles=%u jobs=%u faults=%u "
	    "timeouts=%u cancels=%u resets=%u binds=%u\n", cycles, jobs,
	    faults, timeouts, cancels, resets, binds);
	rc = EXIT_SUCCESS;
out:
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (vm != 0)
		(void) gdi_vm_destroy(render, vm);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(render, bo.gbc_handle);
	if (dlg.gdlg_handle != 0)
		(void) gdi_accel_delegation_destroy(render, dlg.gdlg_handle);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
