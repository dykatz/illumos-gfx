/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D accelerator limits, allocation-failure and stale-handle hardening:
 * per-client sync/VM/queue/job admission limits, provider submit failure
 * terminalization, invalid flag combinations, and stale handle rejection
 * after destroy.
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
test_sync_limit(int fd)
{
	uint32_t handles[GDI_SYNC_MAX_PER_CLIENT];
	gdi_ioc_sync_create_t sc;
	gdi_ioc_sync_query_t sq;
	uint32_t i;
	int rc = -1;

	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(&sq, 0, sizeof (sq));
	for (i = 0; i < GDI_SYNC_MAX_PER_CLIENT; i++) {
		if (expect_ok(gdi_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0,
		    0, &sc), "sync create") != 0) {
			while (i > 0)
				(void) gdi_sync_destroy(fd, handles[--i]);
			return (-1);
		}
		handles[i] = sc.gsc_handle;
	}
	if (expect_errno(gdi_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), ENOSPC, "sync limit") != 0)
		goto out;
	if (expect_ok(gdi_sync_destroy(fd, handles[0]),
	    "destroy sync") != 0 ||
	    expect_errno(gdi_sync_query(fd, handles[0], &sq), EBADF,
	    "stale sync handle") != 0 ||
	    expect_ok(gdi_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "sync create after destroy") != 0)
		goto out;
	handles[0] = sc.gsc_handle;
	rc = 0;
out:
	for (i = 0; i < GDI_SYNC_MAX_PER_CLIENT; i++)
		(void) gdi_sync_destroy(fd, handles[i]);
	return (rc);
}

static int
test_vm_limit(int fd)
{
	uint32_t vms[GDI_VM_MAX_PER_CLIENT];
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
	uint32_t i;
	int rc = -1;

	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&vmq, 0, sizeof (vmq));
	for (i = 0; i < GDI_VM_MAX_PER_CLIENT; i++) {
		if (expect_ok(gdi_vm_create(fd, (uint64_t)page_size * 16,
		    &vmc), "VM create") != 0) {
			while (i > 0)
				(void) gdi_vm_destroy(fd, vms[--i]);
			return (-1);
		}
		vms[i] = vmc.gvc_handle;
	}
	if (expect_errno(gdi_vm_create(fd, (uint64_t)page_size * 16, &vmc),
	    ENOSPC, "VM limit") != 0)
		goto out;
	if (expect_ok(gdi_vm_destroy(fd, vms[0]), "VM destroy") != 0 ||
	    expect_errno(gdi_vm_query(fd, vms[0], &vmq), EBADF,
	    "stale VM handle") != 0 ||
	    expect_ok(gdi_vm_create(fd, (uint64_t)page_size * 16, &vmc),
	    "VM create after destroy") != 0)
		goto out;
	vms[0] = vmc.gvc_handle;
	rc = 0;
out:
	for (i = 0; i < GDI_VM_MAX_PER_CLIENT; i++)
		(void) gdi_vm_destroy(fd, vms[i]);
	return (rc);
}

static int
test_queue_limit(int fd)
{
	uint32_t queues[GDI_QUEUE_MAX_PER_CLIENT];
	gdi_ioc_queue_create_t qc;
	gdi_ioc_queue_query_t qq;
	uint32_t i;
	int rc = -1;

	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&qq, 0, sizeof (qq));
	for (i = 0; i < GDI_QUEUE_MAX_PER_CLIENT; i++) {
		if (expect_ok(gdi_queue_create(fd, 0, 0, 1, &qc),
		    "queue create") != 0) {
			while (i > 0)
				(void) gdi_queue_destroy(fd, queues[--i]);
			return (-1);
		}
		queues[i] = qc.gqc_handle;
	}
	if (expect_errno(gdi_queue_create(fd, 0, 0, 1, &qc), ENOSPC,
	    "queue limit") != 0)
		goto out;
	if (expect_ok(gdi_queue_destroy(fd, queues[0]), "queue destroy") != 0 ||
	    expect_errno(gdi_queue_query(fd, queues[0], &qq), EBADF,
	    "stale queue handle") != 0 ||
	    expect_ok(gdi_queue_create(fd, 0, 0, 1, &qc),
	    "queue create after destroy") != 0)
		goto out;
	queues[0] = qc.gqc_handle;
	rc = 0;
out:
	for (i = 0; i < GDI_QUEUE_MAX_PER_CLIENT; i++)
		(void) gdi_queue_destroy(fd, queues[i]);
	return (rc);
}

static int
test_job_limit(int fd)
{
	gdi_ioc_job_submit_t jobs[GDI_JOB_MAX_PER_CLIENT];
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	uint32_t i;
	int rc = -1;

	(void) memset(jobs, 0, sizeof (jobs));
	for (i = 0; i < GDI_JOB_MAX_PER_CLIENT; i++) {
		(void) memset(&js, 0, sizeof (js));
		js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
		js.gjs_token = 0x1000 + i + 1;
		if (expect_ok(gdi_job_submit(fd, &js),
		    "stuck job submit") != 0 ||
		    js.gjs_state != GDI_JOB_STATE_ACTIVE) {
			while (i > 0) {
				i--;
				(void) gdi_job_destroy(fd,
				    jobs[i].gjs_job_handle);
				(void) gdi_sync_destroy(fd,
				    jobs[i].gjs_fence_handle);
			}
			return (-1);
		}
		jobs[i] = js;
	}
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js.gjs_token = 0x2000;
	if (expect_errno(gdi_job_submit(fd, &js), ENOSPC, "job limit") != 0)
		goto out;
	if (expect_ok(gdi_job_cancel(fd, jobs[0].gjs_job_handle),
	    "cancel job at limit") != 0 ||
	    expect_ok(gdi_job_destroy(fd, jobs[0].gjs_job_handle),
	    "destroy job handle") != 0 ||
	    expect_errno(gdi_job_query(fd, jobs[0].gjs_job_handle, &jq),
	    EBADF, "stale job handle") != 0 ||
	    expect_ok(gdi_sync_destroy(fd, jobs[0].gjs_fence_handle),
	    "destroy job fence") != 0 ||
	    expect_ok(gdi_job_submit(fd, &js),
	    "job submit after destroy") != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ACTIVE)
		goto out;
	jobs[0] = js;
	rc = 0;
out:
	for (i = 0; i < GDI_JOB_MAX_PER_CLIENT; i++) {
		if (jobs[i].gjs_job_handle != 0) {
			(void) gdi_job_cancel(fd, jobs[i].gjs_job_handle);
			(void) gdi_job_destroy(fd, jobs[i].gjs_job_handle);
		}
		if (jobs[i].gjs_fence_handle != 0)
			(void) gdi_sync_destroy(fd,
			    jobs[i].gjs_fence_handle);
	}
	return (rc);
}

static int
test_submit_failure(int fd)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_SUBMIT_FAIL;
	js.gjs_token = 0x3001;
	if (expect_ok(gdi_job_submit(fd, &js), "submit-fail job") != 0)
		return (-1);
	if (js.gjs_state != GDI_JOB_STATE_ERROR ||
	    expect_ok(gdi_job_query(fd, js.gjs_job_handle, &jq),
	    "query submit-fail job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "submit-fail state=%u\n",
		    js.gjs_state);
		goto out;
	}
	if (expect_errno(gdi_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(100)), EIO, "submit-fail fence") != 0)
		goto out;
	if (expect_ok(gdi_job_destroy(fd, js.gjs_job_handle),
	    "destroy submit-fail job") != 0 ||
	    expect_ok(gdi_sync_destroy(fd, js.gjs_fence_handle),
	    "destroy submit-fail fence") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_SUBMIT_FAIL | GDI_JOB_FLAG_TEST_FAULT;
	js.gjs_token = 0x3002;
	if (expect_errno(gdi_job_submit(fd, &js), EINVAL,
	    "invalid submit-fail combo") != 0)
		goto out;
	rc = 0;
out:
	if (js.gjs_job_handle != 0)
		(void) gdi_job_destroy(fd, js.gjs_job_handle);
	if (js.gjs_fence_handle != 0)
		(void) gdi_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}
int
main(int argc, char *argv[])
{
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	int render = -1;
	int rc = EXIT_FAILURE;

	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (test_sync_limit(render) != 0 ||
	    test_vm_limit(render) != 0 ||
	    test_queue_limit(render) != 0 ||
	    test_job_limit(render) != 0 ||
	    test_submit_failure(render) != 0)
		goto out;
	(void) printf("gate-d-limits: ok sync vm queue job submitfail stale\n");
	rc = EXIT_SUCCESS;
out:
	if (render >= 0)
		(void) close(render);
	return (rc);
}
