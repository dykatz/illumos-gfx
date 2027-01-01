/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D synthetic soak: repeated normal jobs, controlled fault/timeout/cancel
 * cycles, VM mapping replacement and extra bind/unbind cycles, and BO
 * accounting cleanup.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

#define	SOAK_CYCLES	64U
#define	SOAK_BO_BYTES	8192ULL
#define	SOAK_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	SOAK_VA		0x00200000ULL
#define	SOAK_VA2	0x00300000ULL
#define	SOAK_TIMEOUT_NS	(2ULL * 1000000000ULL)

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
submit(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    uint64_t delay_ns, uint64_t timeout_ns, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_vm_handle = vm;
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	js->gjs_signal_delay_ns = delay_ns;
	js->gjs_timeout_ns = timeout_ns;
	return (expect_ok(gfx_job_submit(fd, js), "job submit"));
}

static void
finish(int fd, gdi_ioc_job_submit_t *js)
{
	if (js->gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, js->gjs_job_handle);
	if (js->gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, js->gjs_fence_handle);
	(void) memset(js, 0, sizeof (*js));
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	gdi_ioc_bo_accounting_t base;
	gdi_ioc_bo_accounting_t end;
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t map2 = 0;
	uint32_t jobs = 0;
	uint32_t faults = 0;
	uint32_t timeouts = 0;
	uint32_t cancels = 0;
	uint32_t remaps = 0;
	uint32_t i;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&base, 0, sizeof (base));
	(void) memset(&end, 0, sizeof (end));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_bo_accounting(render, "vgfx-core0", &base),
	    "baseline accounting") != 0 ||
	    expect_ok(gfx_bo_create(render, SOAK_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0 ||
	    expect_ok(gfx_vm_create(render, SOAK_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, SOAK_VA,
	    SOAK_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "initial bind") != 0)
		goto out;

	for (i = 0; i < SOAK_CYCLES; i++) {
		uint64_t token = 0x7000 + (uint64_t)i * 8 + 1;

		if (submit(render, vm, bo.gbc_handle,
		    GDI_JOB_FLAG_TEST_DELAYED, token, ms(1), 0, &js) != 0 ||
		    expect_ok(gfx_sync_wait_one(render, js.gjs_fence_handle, 0,
		    SOAK_TIMEOUT_NS), "normal fence") != 0 ||
		    expect_ok(gfx_job_query(render, js.gjs_job_handle, &jq),
		    "normal query") != 0 ||
		    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
			finish(render, &js);
			goto out;
		}
		finish(render, &js);
		jobs++;

		if ((i % 5) == 4) {
			if (submit(render, vm, bo.gbc_handle,
			    GDI_JOB_FLAG_TEST_FAULT, token + 1, 0, 0,
			    &js) != 0 ||
			    expect_errno(gfx_sync_wait_one(render,
			    js.gjs_fence_handle, 0, SOAK_TIMEOUT_NS), EIO,
			    "fault fence") != 0 ||
			    expect_ok(gfx_job_query(render,
			    js.gjs_job_handle, &jq), "fault query") != 0 ||
			    jq.gjq_state != GDI_JOB_STATE_ERROR) {
				finish(render, &js);
				goto out;
			}
			finish(render, &js);
			faults++;
		}
		if ((i % 7) == 6) {
			if (submit(render, vm, bo.gbc_handle,
			    GDI_JOB_FLAG_TEST_STUCK, token + 2, 0, ms(20),
			    &js) != 0 ||
			    expect_errno(gfx_sync_wait_one(render,
			    js.gjs_fence_handle, 0, SOAK_TIMEOUT_NS), EIO,
			    "timeout fence") != 0 ||
			    expect_ok(gfx_job_query(render,
			    js.gjs_job_handle, &jq), "timeout query") != 0 ||
			    jq.gjq_state != GDI_JOB_STATE_ERROR) {
				finish(render, &js);
				goto out;
			}
			finish(render, &js);
			timeouts++;
		}
		if ((i % 9) == 8) {
			if (submit(render, vm, bo.gbc_handle,
			    GDI_JOB_FLAG_TEST_STUCK, token + 3, 0, 0,
			    &js) != 0 ||
			    expect_ok(gfx_job_cancel(render,
			    js.gjs_job_handle), "cancel stuck") != 0 ||
			    expect_ok(gfx_job_query(render,
			    js.gjs_job_handle, &jq), "cancel query") != 0 ||
			    jq.gjq_state != GDI_JOB_STATE_CANCELED) {
				finish(render, &js);
				goto out;
			}
			finish(render, &js);
			cancels++;
		}
		if ((i % 11) == 10) {
			if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle,
			    SOAK_VA2, SOAK_BO_BYTES,
			    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map2),
			    "extra bind") != 0 ||
			    expect_ok(gfx_vm_unbind(render, vm, SOAK_VA2,
			    SOAK_BO_BYTES), "extra unbind") != 0)
				goto out;
			remaps++;
		}
		if ((i % 13) == 12) {
			if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle,
			    SOAK_VA, SOAK_BO_BYTES,
			    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE,
			    GDI_VM_BIND_REPLACE, &map), "replace bind") != 0)
				goto out;
			remaps++;
		}
	}
	if (expect_ok(gfx_vm_query(render, vm, &vmq),
	    "final VM query") != 0 || vmq.gvq_mappings != 1 ||
	    expect_ok(gfx_vm_destroy(render, vm), "VM destroy") != 0)
		goto out;
	vm = 0;
	if (expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
	    "BO destroy") != 0)
		goto out;
	bo.gbc_handle = 0;
	if (expect_ok(gfx_bo_accounting(render, "vgfx-core0", &end),
	    "final accounting") != 0 ||
	    end.gbz_client_bytes != base.gbz_client_bytes ||
	    end.gbz_global_bytes != base.gbz_global_bytes) {
		(void) fprintf(stderr, "soak accounting mismatch\n");
		goto out;
	}
	(void) printf("gate-d-soak: ok cycles=%u jobs=%u faults=%u "
	    "timeouts=%u cancels=%u remaps=%u\n", SOAK_CYCLES, jobs, faults,
	    timeouts, cancels, remaps);
	rc = EXIT_SUCCESS;
out:
	if (vm != 0 && render >= 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0 && render >= 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
