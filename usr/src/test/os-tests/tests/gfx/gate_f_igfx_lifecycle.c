/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx accelerator lifecycle stress: close with active/queued stuck
 * jobs followed by reset recovery, destroy VM/BO/queue/dependency handles
 * while a job is pending, concurrent client open/job/close cycles and BO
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
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <libgfx.h>

#define	LC_BO_BYTES	8192ULL
#define	LC_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	LC_VA		0x00200000ULL
#define	LC_TIMEOUT_NS	(10ULL * 1000000000ULL)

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
accounting(int fd, gdi_ioc_bo_accounting_t *acct)
{
	return (gfx_bo_accounting(fd, "", acct));
}

static int
run_normal(int fd, uint32_t vm, uint32_t bo, uint64_t token,
    volatile uint32_t *words, uint32_t pattern)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&jq, 0, sizeof (jq));
	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), "normal submit") != 0)
		return (-1);
	if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    LC_TIMEOUT_NS), "normal fence") != 0 ||
	    expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "normal query") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED ||
	    words[1] != pattern) {
		(void) fprintf(stderr, "normal state=%u readback=0x%x\n",
		    jq.gjq_state, words[1]);
		goto out;
	}
	rc = 0;
out:
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}

static int
child_cycle(const char *path)
{
	int fd = -1;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	volatile uint32_t *words = NULL;
	uint32_t vm;
	uint32_t map;
	int i;
	int rc = -1;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	fd = open_node(path);
	if (fd < 0)
		return (-1);
	for (i = 0; i < 4; i++) {
		if (expect_ok(gfx_bo_create(fd, LC_BO_BYTES, NULL, 0, &bo),
		    "child BO") != 0)
			goto out;
		words = mmap(NULL, (size_t)bo.gbc_alloc_size,
		    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		    (off_t)bo.gbc_mmap_offset);
		if (words == MAP_FAILED) {
			words = NULL;
			goto out;
		}
		if (expect_ok(gfx_vm_create(fd, LC_VM_BYTES, &vmc),
		    "child VM") != 0)
			goto out;
		vm = vmc.gvc_handle;
		if (expect_ok(gfx_vm_bind(fd, vm, bo.gbc_handle, LC_VA,
		    LC_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
		    &map), "child bind") != 0 ||
		    run_normal(fd, vm, bo.gbc_handle,
		    0x8000 + (uint64_t)i + 1, words,
		    0x10000000U + i) != 0)
			goto out;
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
		words = NULL;
		if (expect_ok(gfx_vm_destroy(fd, vm),
		    "child VM destroy") != 0 ||
		    expect_ok(gfx_bo_destroy(fd, bo.gbc_handle),
		    "child BO destroy") != 0)
			goto out;
		(void) memset(&bo, 0, sizeof (bo));
		(void) memset(&vmc, 0, sizeof (vmc));
	}
	rc = 0;
out:
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (fd >= 0)
		(void) close(fd);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gdi_ioc_delegation_t dlg;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_submit_t js[4];
	gdi_ioc_job_submit_t pending;
	gdi_ioc_job_query_t jq;
	gdi_ioc_bo_accounting_t base;
	gdi_ioc_bo_accounting_t acct;
	volatile uint32_t *words = NULL;
	uint32_t vm = 0;
	uint32_t queue = 0;
	uint32_t dep = 0;
	uint32_t map = 0;
	int render = -1;
	int render2 = -1;
	int pid;
	int status;
	int i;
	int rc = EXIT_FAILURE;

	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(js, 0, sizeof (js));
	(void) memset(&pending, 0, sizeof (pending));
	(void) memset(&jq, 0, sizeof (jq));
	(void) memset(&base, 0, sizeof (base));
	(void) memset(&acct, 0, sizeof (acct));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (accounting(render, &base) != 0)
		goto out;

	/* 1. Close with active and queued stuck jobs, then reset. */
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "delegation") != 0 ||
	    expect_ok(gfx_bo_create(render, LC_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}
	if (expect_ok(gfx_vm_create(render, LC_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, LC_VA,
	    LC_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "VM bind") != 0 ||
	    expect_ok(gfx_queue_create(render, 0, 0, 4, &qc),
	    "queue create") != 0)
		goto out;
	queue = qc.gqc_handle;
	for (i = 0; i < 4; i++) {
		(void) memset(&js[i], 0, sizeof (js[i]));
		js[i].gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
		js[i].gjs_vm_handle = vm;
		js[i].gjs_bo_handle = bo.gbc_handle;
		js[i].gjs_queue_handle = queue;
		js[i].gjs_token = 0x9000 + (uint64_t)i + 1;
		if (expect_ok(gfx_job_submit(render, &js[i]),
		    "stuck job") != 0)
			goto out;
	}
	(void) close(render);
	render = -1;
	render2 = open_node(render_path);
	if (render2 < 0 ||
	    expect_ok(gfx_accel_delegation_create(render2,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reopen delegation") != 0 ||
	    expect_ok(gfx_accel_reset(render2, GDI_RESET_FLAG_NONE),
	    "reset orphaned jobs") != 0)
		goto out;
	(void) close(render2);
	render2 = -1;
	if (words != NULL) {
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
		words = NULL;
	}

	/* 2. Handle destroy while a dependent job is pending. */
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_bo_create(render, LC_BO_BYTES, NULL, 0, &bo),
	    "pending BO") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}
	if (expect_ok(gfx_vm_create(render, LC_VM_BYTES, &vmc),
	    "pending VM") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, LC_VA,
	    LC_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "pending bind") != 0 ||
	    expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "pending dep") != 0)
		goto out;
	dep = sc.gsc_handle;
	pending.gjs_vm_handle = vm;
	pending.gjs_bo_handle = bo.gbc_handle;
	pending.gjs_dep_count = 1;
	pending.gjs_dep_handles[0] = dep;
	pending.gjs_token = 0x9100;
	if (expect_ok(gfx_job_submit(render, &pending), "pending job") != 0 ||
	    pending.gjs_state != GDI_JOB_STATE_PENDING ||
	    expect_ok(gfx_vm_destroy(render, vm), "destroy VM") != 0 ||
	    expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
	    "destroy BO") != 0 ||
	    expect_ok(gfx_sync_destroy(render, dep), "destroy dep") != 0 ||
	    expect_ok(gfx_job_query(render, pending.gjs_job_handle, &jq),
	    "query pending") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_PENDING ||
	    expect_ok(gfx_job_cancel(render, pending.gjs_job_handle),
	    "cancel pending") != 0 ||
	    expect_errno(gfx_sync_wait_one(render, pending.gjs_fence_handle,
	    0, ms(100)), EIO, "pending fence") != 0 ||
	    expect_ok(gfx_job_destroy(render, pending.gjs_job_handle),
	    "destroy pending job") != 0 ||
	    expect_ok(gfx_sync_destroy(render, pending.gjs_fence_handle),
	    "destroy pending fence") != 0)
		goto out;
	if (words != NULL) {
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
		words = NULL;
	}
	(void) memset(&pending, 0, sizeof (pending));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	vm = 0;

	/* 3. Concurrent client open/job/close cycles. */
	for (i = 0; i < 2; i++) {
		pid = fork();
		if (pid == 0)
			_exit(child_cycle(render_path) == 0 ? 0 : 1);
		if (pid < 0 ||
		    waitpid(pid, &status, 0) < 0 ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			(void) fprintf(stderr,
			    "lifecycle child %d failed\n", i);
			goto out;
		}
	}
	(void) close(render);
	render = -1;
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg),
	    "final delegation") != 0 ||
	    expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "final reset") != 0 ||
	    accounting(render, &acct) != 0 ||
	    acct.gbz_client_bytes != 0 ||
	    acct.gbz_client_handles != 0 ||
	    acct.gbz_global_bytes != base.gbz_global_bytes ||
	    acct.gbz_global_bos != base.gbz_global_bos) {
		(void) fprintf(stderr, "lifecycle accounting mismatch "
		    "client=%llu global=%llu/%llu\n",
		    (unsigned long long)acct.gbz_client_bytes,
		    (unsigned long long)acct.gbz_global_bytes,
		    (unsigned long long)base.gbz_global_bytes);
		goto out;
	}
	(void) printf("gate-f-igfx-lifecycle: ok close pending clients "
	    "accounting\n");
	rc = EXIT_SUCCESS;
out:
	if (pending.gjs_job_handle != 0)
		(void) gfx_job_destroy(render, pending.gjs_job_handle);
	if (pending.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(render, pending.gjs_fence_handle);
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (dlg.gdlg_handle != 0)
		(void) gfx_accel_delegation_destroy(render, dlg.gdlg_handle);
	if (render2 >= 0)
		(void) close(render2);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
