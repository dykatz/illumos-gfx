/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D accelerator lifecycle hardening: close with active/pending jobs,
 * handle destruction while a job is pending, provider recovery after orphaned
 * jobs, concurrent client open/job/close cycles and accounting cleanup.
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
#include <sys/wait.h>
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
accounting(int fd, uint64_t *client, uint64_t *global)
{
	gdi_ioc_bo_accounting_t acct;

	if (gfx_bo_accounting(fd, "vgfx-core0", &acct) != 0)
		return (-1);
	if (client != NULL)
		*client = acct.gbz_client_bytes;
	if (global != NULL)
		*global = acct.gbz_global_bytes;
	return (0);
}

static int
submit_stuck(int fd, uint32_t vm, uint32_t bo, uint64_t token,
    gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js->gjs_vm_handle = vm;
	js->gjs_bo_handle = bo;
	js->gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, js), "stuck job") != 0)
		return (-1);
	if (js->gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "stuck job state=%u\n",
		    js->gjs_state);
		return (-1);
	}
	return (0);
}

static int
child_lifecycle(const char *path)
{
	int fd = -1;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	uint32_t vm;
	uint32_t map;
	int i;
	int rc = -1;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	fd = open_node(path);
	if (fd < 0)
		return (-1);
	for (i = 0; i < 8; i++) {
		if (expect_ok(gfx_bo_create(fd, (uint64_t)page_size * 2,
		    NULL, 0, &bo), "child BO") != 0 ||
		    expect_ok(gfx_vm_create(fd, (uint64_t)page_size * 64,
		    &vmc), "child VM") != 0)
			goto out;
		vm = vmc.gvc_handle;
		if (expect_ok(gfx_vm_bind(fd, vm, bo.gbc_handle,
		    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
		    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
		    "child bind") != 0 ||
		    submit_stuck(fd, vm, bo.gbc_handle,
		    0x5000 + (uint64_t)i + 1, &js) != 0)
			goto out;
		if (i & 1) {
			if (expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
			    "child cancel") != 0)
				goto out;
		}
		if (expect_ok(gfx_vm_destroy(fd, vm),
		    "child VM destroy") != 0 ||
		    expect_ok(gfx_bo_destroy(fd, bo.gbc_handle),
		    "child BO destroy") != 0)
			goto out;
		if (i & 1) {
			(void) gfx_job_destroy(fd, js.gjs_job_handle);
			(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
		}
	}
	rc = 0;
out:
	if (fd >= 0)
		(void) close(fd);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_delegation_t dlg;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_job_submit_t js[4];
	gdi_ioc_job_submit_t normal;
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_query_t jq;
	uint64_t base = 0;
	uint64_t global_base = 0;
	uint64_t cur = 0;
	uint64_t global_cur = 0;
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t bo_handle = 0;
	uint32_t queue = 0;
	uint32_t dep = 0;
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
	(void) memset(&normal, 0, sizeof (normal));
	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(js, 0, sizeof (js));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (accounting(render, &base, &global_base) != 0)
		goto out;

	/* 1. Close with active jobs, then reset the orphaned provider work. */
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "delegation") != 0 ||
	    expect_ok(gfx_bo_create(render, (uint64_t)page_size * 2,
	    NULL, 0, &bo), "BO create") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 64,
	    &vmc), "VM create") != 0 ||
	    expect_ok(gfx_vm_bind(render, vmc.gvc_handle, bo.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "VM bind") != 0 ||
	    expect_ok(gfx_queue_create(render, 0, 0, 4, &qc),
	    "queue create") != 0)
		goto out;
	bo_handle = bo.gbc_handle;
	vm = vmc.gvc_handle;
	queue = qc.gqc_handle;
	for (i = 0; i < 4; i++) {
		(void) memset(&js[i], 0, sizeof (js[i]));
		js[i].gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
		js[i].gjs_vm_handle = vm;
		js[i].gjs_bo_handle = bo_handle;
		js[i].gjs_queue_handle = queue;
		js[i].gjs_token = 0x4000 + (uint64_t)i + 1;
		if (expect_ok(gfx_job_submit(render, &js[i]),
		    "close-active job") != 0)
			goto out;
	}
	(void) close(render);
	render = -1;
	render2 = open_node(render_path);
	if (render2 < 0)
		goto out;
	if (expect_ok(gfx_accel_delegation_create(render2,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reopen delegation") != 0 ||
	    expect_ok(gfx_accel_reset(render2, GDI_RESET_FLAG_NONE),
	    "reset orphaned jobs") != 0)
		goto out;
	(void) close(render2);
	render2 = -1;

	/* 2. Provider remains usable and accounting returns to baseline. */
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_bo_create(render, (uint64_t)page_size * 2,
	    NULL, 0, &bo), "post-close BO") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 64,
	    &vmc), "post-close VM") != 0)
		goto out;
	(void) memset(&normal, 0, sizeof (normal));
	normal.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	normal.gjs_signal_delay_ns = ms(1);
	normal.gjs_token = 0x4100;
	if (expect_ok(gfx_job_submit(render, &normal), "normal job") != 0 ||
	    expect_ok(gfx_sync_wait_one(render, normal.gjs_fence_handle, 0,
	    ms(1000)), "normal fence") != 0 ||
	    expect_ok(gfx_job_destroy(render, normal.gjs_job_handle),
	    "normal job destroy") != 0 ||
	    expect_ok(gfx_sync_destroy(render, normal.gjs_fence_handle),
	    "normal fence destroy") != 0)
		goto out;
	bo_handle = bo.gbc_handle;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "pending bind") != 0)
		goto out;

	/* 3. Destroy handles while a dependent job remains pending. */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "dep create") != 0)
		goto out;
	dep = sc.gsc_handle;
	(void) memset(&normal, 0, sizeof (normal));
	normal.gjs_vm_handle = vm;
	normal.gjs_bo_handle = bo_handle;
	normal.gjs_dep_count = 1;
	normal.gjs_dep_handles[0] = dep;
	normal.gjs_token = 0x4200;
	if (expect_ok(gfx_job_submit(render, &normal), "pending job") != 0 ||
	    normal.gjs_state != GDI_JOB_STATE_PENDING ||
	    expect_ok(gfx_vm_destroy(render, vm), "destroy VM") != 0 ||
	    expect_ok(gfx_bo_destroy(render, bo_handle), "destroy BO") != 0 ||
	    expect_ok(gfx_sync_destroy(render, dep), "destroy dep") != 0 ||
	    expect_ok(gfx_job_query(render, normal.gjs_job_handle, &jq),
	    "query pending job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_PENDING ||
	    expect_ok(gfx_job_cancel(render, normal.gjs_job_handle),
	    "cancel pending job") != 0 ||
	    expect_errno(gfx_sync_wait_one(render, normal.gjs_fence_handle,
	    0, ms(100)), EIO, "pending cancel fence") != 0 ||
	    expect_ok(gfx_job_destroy(render, normal.gjs_job_handle),
	    "destroy pending job") != 0 ||
	    expect_ok(gfx_sync_destroy(render, normal.gjs_fence_handle),
	    "destroy pending fence") != 0)
		goto out;

	/* 4. Concurrent client open/job/close cycles. */
	for (i = 0; i < 4; i++) {
		pid = fork();
		if (pid == 0)
			_exit(child_lifecycle(render_path) == 0 ? 0 : 1);
		if (pid < 0 ||
		    waitpid(pid, &status, 0) < 0 ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			(void) fprintf(stderr, "lifecycle child %d failed\n",
			    i);
			goto out;
		}
	}
	(void) close(render);
	render = -1;
	render2 = open_node(render_path);
	if (render2 < 0 ||
	    expect_ok(gfx_accel_delegation_create(render2,
	    GDI_DELEGATION_CAP_RESET, &dlg), "post-child delegation") != 0 ||
	    expect_ok(gfx_accel_reset(render2, GDI_RESET_FLAG_NONE),
	    "post-child reset") != 0)
		goto out;
	(void) close(render2);
	render2 = -1;
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (accounting(render, &cur, &global_cur) != 0 ||
	    cur != base || global_cur != global_base) {
		(void) fprintf(stderr, "accounting mismatch client %llu/%llu "
		    "global %llu/%llu\n", (unsigned long long)cur,
		    (unsigned long long)base,
		    (unsigned long long)global_cur,
		    (unsigned long long)global_base);
		goto out;
	}
	(void) printf("gate-d-lifecycle: ok close pending reset clients\n");
	rc = EXIT_SUCCESS;
out:
	if (render >= 0)
		(void) close(render);
	if (render2 >= 0)
		(void) close(render2);
	return (rc);
}
