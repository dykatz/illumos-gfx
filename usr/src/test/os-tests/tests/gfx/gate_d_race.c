/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D reset and concurrency races with provider-certified completion:
 * late provider completion after reset is ignored without unsafe reclamation,
 * concurrent job submission and reset always terminalizes accepted jobs,
 * VM bind/unbind races with reset safely, and queue destruction races with
 * submission without hanging or leaking storage.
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
submit_stress(int fd, uint32_t queue, uint64_t token_base)
{
	gdi_ioc_job_submit_t js;
	uint32_t i;
	int tries;

	for (i = 0; i < 40; i++) {
		(void) memset(&js, 0, sizeof (js));
		js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
		js.gjs_signal_delay_ns = (uint64_t)((i % 5) + 1) * ms(1);
		js.gjs_queue_handle = queue;
		js.gjs_token = token_base + i + 1;
		for (tries = 0; tries < 1000; tries++) {
			if (gfx_job_submit(fd, &js) == 0)
				break;
			if (errno != ENOSPC)
				return (-1);
			(void) usleep(1000);
		}
		if (tries == 1000)
			return (-1);
		if (gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
		    ms(3000)) != 0 && errno != EIO)
			return (-1);
		if (gfx_job_destroy(fd, js.gjs_job_handle) != 0 ||
		    gfx_sync_destroy(fd, js.gjs_fence_handle) != 0)
			return (-1);
	}
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	gdi_ioc_sync_query_t sq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_delegation_t del;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
	uint32_t queue = 0;
	uint32_t vm = 0;
	uint64_t base = 0;
	uint64_t global_base = 0;
	uint64_t cur = 0;
	uint64_t global_cur = 0;
	int render = -1;
	int pid;
	int pids[3];
	int status;
	int i;
	int rc = EXIT_FAILURE;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&qc, 0, sizeof (qc));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_ALL, &del), "delegation") != 0)
		goto out;
	if (accounting(render, &base, &global_base) != 0)
		goto out;

	/* 1. Late provider completion after reset must be ignored. */
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(300);
	js.gjs_token = 1;
	if (expect_ok(gfx_job_submit(render, &js), "submit delayed job") != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ACTIVE ||
	    expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "reset active job") != 0 ||
	    expect_ok(gfx_job_query(render, js.gjs_job_handle, &jq),
	    "query reset job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR ||
	    expect_errno(gfx_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(1000)), EIO, "wait reset job fence") != 0)
		goto out;
	(void) usleep(500 * 1000);
	if (expect_ok(gfx_job_query(render, js.gjs_job_handle, &jq),
	    "query late completion job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR ||
	    expect_ok(gfx_sync_query(render, js.gjs_fence_handle, &sq),
	    "query late completion fence") != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_ERROR) {
		(void) fprintf(stderr,
		    "late provider completion altered reset state\n");
		goto out;
	}
	if (expect_ok(gfx_job_destroy(render, js.gjs_job_handle),
	    "destroy job") != 0 ||
	    expect_ok(gfx_sync_destroy(render, js.gjs_fence_handle),
	    "destroy fence") != 0)
		goto out;

	/* 2. Concurrent job submission and reset. */
	if (expect_ok(gfx_queue_create(render, 0, 0, 16, &qc),
	    "create stress queue") != 0)
		goto out;
	queue = qc.gqc_handle;
	pid = fork();
	if (pid == 0)
		_exit(submit_stress(render, 0, 1000) == 0 ? 0 : 1);
	pids[0] = pid;
	pid = fork();
	if (pid == 0)
		_exit(submit_stress(render, queue, 2000) == 0 ? 0 : 1);
	pids[1] = pid;
	pid = fork();
	if (pid == 0) {
		for (i = 0; i < 80; i++) {
			if (gfx_accel_reset(render, GDI_RESET_FLAG_NONE) != 0)
				_exit(1);
			(void) usleep(3000);
		}
		_exit(0);
	}
	pids[2] = pid;
	for (i = 0; i < 3; i++) {
		if (waitpid(pids[i], &status, 0) < 0 ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			(void) fprintf(stderr,
			    "submit/reset stress child %d failed\n", i);
			goto out;
		}
	}
	(void) usleep(200 * 1000);
	if (expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "final stress reset") != 0 ||
	    expect_ok(gfx_queue_destroy(render, queue),
	    "destroy stress queue") != 0)
		goto out;
	queue = 0;

	/* 3. Concurrent VM bind/unbind and reset. */
	if (expect_ok(gfx_bo_create(render, page_size, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &bo), "create BO") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 64, &vmc),
	    "create VM") != 0)
		goto out;
	vm = vmc.gvc_handle;
	pid = fork();
	if (pid == 0) {
		uint32_t iter;
		uint32_t m;

		for (iter = 0; iter < 200; iter++) {
			if (gfx_vm_bind(render, vm, bo.gbc_handle, 0,
			    page_size, GDI_VM_PROT_READ, 0, &m) != 0 ||
			    gfx_vm_unbind(render, vm, 0, page_size) != 0)
				_exit(1);
		}
		_exit(0);
	}
	for (i = 0; i < 20; i++) {
		if (gfx_accel_reset(render, GDI_RESET_FLAG_NONE) != 0) {
			(void) fprintf(stderr, "VM race reset failed\n");
			goto out;
		}
		(void) usleep(1000);
	}
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "VM bind/unbind race child failed\n");
		goto out;
	}
	if (expect_ok(gfx_vm_query(render, vm, &vmq), "query VM") != 0 ||
	    vmq.gvq_mappings != 0) {
		(void) fprintf(stderr, "VM race left mappings behind\n");
		goto out;
	}
	if (expect_ok(gfx_vm_destroy(render, vm), "destroy VM") != 0)
		goto out;
	vm = 0;
	if (expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
	    "destroy BO") != 0)
		goto out;
	bo.gbc_handle = 0;

	/* 4. Queue destruction racing with submission. */
	if (expect_ok(gfx_queue_create(render, 0, 0, 8, &qc),
	    "create race queue") != 0)
		goto out;
	queue = qc.gqc_handle;
	pid = fork();
	if (pid == 0) {
		uint32_t iter;
		gdi_ioc_job_submit_t cj;

		for (iter = 0; iter < 30; iter++) {
			(void) memset(&cj, 0, sizeof (cj));
			cj.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
			cj.gjs_signal_delay_ns = ms(5);
			cj.gjs_queue_handle = queue;
			cj.gjs_token = 500 + iter;
			if (gfx_job_submit(render, &cj) != 0) {
				if (errno == EBADF)
					break;
				_exit(1);
			}
			if (gfx_sync_wait_one(render, cj.gjs_fence_handle, 0,
			    ms(3000)) != 0 && errno != EIO)
				_exit(1);
			if (gfx_job_destroy(render, cj.gjs_job_handle) != 0 ||
			    gfx_sync_destroy(render, cj.gjs_fence_handle) != 0)
				_exit(1);
		}
		_exit(0);
	}
	(void) usleep(30 * 1000);
	if (expect_ok(gfx_queue_destroy(render, queue),
	    "destroy racing queue") != 0)
		goto out;
	queue = 0;
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "queue destroy race child failed\n");
		goto out;
	}
	if (expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "final queue race reset") != 0)
		goto out;

	/* Drain late provider completions and verify accounting baseline. */
	(void) usleep(200 * 1000);
	if (accounting(render, &cur, &global_cur) != 0 ||
	    cur != base || global_cur != global_base) {
		(void) fprintf(stderr,
		    "race test leaked storage: client %llu/%llu global "
		    "%llu/%llu\n", (unsigned long long)cur,
		    (unsigned long long)base, (unsigned long long)global_cur,
		    (unsigned long long)global_base);
		goto out;
	}

	(void) printf("gate-d-race: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (queue != 0)
		(void) gfx_queue_destroy(render, queue);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
