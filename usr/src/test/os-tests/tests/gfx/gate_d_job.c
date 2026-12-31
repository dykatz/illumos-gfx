/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D accelerator jobs: submission acceptance and idempotent retry,
 * completion-fence signaling, delayed and out-of-order completion,
 * dependency waits (binary and timeline, cross-role and error propagation),
 * job storage pinning across handle close/unbind, hardware-still-active after
 * timeout with failed and successful reset, admission limits, and
 * render-job-completion to display-wait flow.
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
client_bytes(int fd, uint64_t *bytes)
{
	gdi_ioc_bo_accounting_t acct;

	if (gdi_bo_accounting(fd, "vgfx-core0", &acct) != 0)
		return (-1);
	*bytes = acct.gbz_client_bytes;
	return (0);
}

static int
submit_job(int fd, uint32_t flags, uint32_t vm, uint32_t bo, uint64_t token,
    uint64_t delay_ns, gdi_ioc_job_submit_t *out)
{
	gdi_ioc_job_submit_t js;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = flags;
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_token = token;
	js.gjs_signal_delay_ns = delay_ns;
	if (gdi_job_submit(fd, &js) != 0) {
		(void) fprintf(stderr, "job submit token %llu: %s\n",
		    (unsigned long long)token, strerror(errno));
		return (-1);
	}
	*out = js;
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_job_submit_t slow;
	gdi_ioc_job_submit_t fast;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_submit_t js2;
	gdi_ioc_job_query_t jq;
	gdi_ioc_sync_query_t sq;
	gdi_ioc_delegation_t del;
	gdi_ioc_sync_create_t sc;
	gdi_ioc_sync_wait_ent_t ents[2];
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_create_t bo_alt;
	gdi_ioc_job_submit_t *ro_page = MAP_FAILED;
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t bin = 0;
	uint32_t imported = 0;
	uint32_t rights = 0;
	uint32_t objid = 0;
	uint32_t index = 0;
	uint32_t i;
	uint64_t base = 0;
	uint64_t cur = 0;
	int display = -1;
	int render = -1;
	int export_fd = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&bo_alt, 0, sizeof (bo_alt));
	(void) memset(&vmc, 0, sizeof (vmc));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (expect_ok(gdi_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_ALL, &del), "delegation") != 0)
		goto out;
	if (client_bytes(render, &base) != 0)
		goto out;

	/* 1. Accelerator-only role gating on display nodes. */
	{
		gdi_ioc_job_query_t q;
		gdi_ioc_job_destroy_t d;
		gdi_ioc_accel_reset_t r;
		gdi_ioc_job_submit_t s;

		(void) memset(&s, 0, sizeof (s));
		s.gjs_size = sizeof (s);
		s.gjs_version = GDI_JOB_VERSION;
		s.gjs_token = 1;
		(void) memset(&q, 0, sizeof (q));
		q.gjq_size = sizeof (q);
		q.gjq_version = GDI_JOB_VERSION;
		(void) memset(&d, 0, sizeof (d));
		d.gjd_size = sizeof (d);
		d.gjd_version = GDI_JOB_VERSION;
		(void) memset(&r, 0, sizeof (r));
		r.gar_size = sizeof (r);
		r.gar_version = GDI_RESET_VERSION;
		if (expect_errno(ioctl(display, GDI_IOC_JOB_SUBMIT, &s),
		    ENOTTY, "display job submit") != 0 ||
		    expect_errno(ioctl(display, GDI_IOC_JOB_QUERY, &q),
		    ENOTTY, "display job query") != 0 ||
		    expect_errno(ioctl(display, GDI_IOC_JOB_DESTROY, &d),
		    ENOTTY, "display job destroy") != 0 ||
		    expect_errno(ioctl(display, GDI_IOC_ACCEL_RESET, &r),
		    ENOTTY, "display accel reset") != 0)
			goto out;
	}

	/* 2. Immediate job completes and signals its completion fence. */
	if (submit_job(render, GDI_JOB_FLAG_NONE, 0, 0, 1, 0, &js) != 0)
		goto out;
	if (expect_ok(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(1000)), "wait job fence") != 0 ||
	    expect_ok(gdi_sync_query(render, js.gjs_fence_handle, &sq),
	    "query job fence") != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED ||
	    expect_ok(gdi_sync_wait_one(render, js.gjs_fence_handle, 0, 0),
	    "rewait job fence") != 0) {
		(void) fprintf(stderr, "immediate job mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_job_destroy(render, js.gjs_job_handle),
	    "destroy job") != 0 ||
	    expect_ok(gdi_sync_destroy(render, js.gjs_fence_handle),
	    "destroy job fence") != 0)
		goto out;

	/* 3. Immediate failure propagates to job state and fence error. */
	if (submit_job(render, GDI_JOB_FLAG_TEST_FAIL, 0, 0, 2, 0, &js) != 0)
		goto out;
	if (expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(1000)), EIO, "wait failed job fence") != 0 ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query failed job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR ||
	    expect_ok(gdi_sync_query(render, js.gjs_fence_handle, &sq),
	    "query failed fence") != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_ERROR) {
		(void) fprintf(stderr, "failed job mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_job_destroy(render, js.gjs_job_handle),
	    "destroy job") != 0 ||
	    expect_ok(gdi_sync_destroy(render, js.gjs_fence_handle),
	    "destroy job fence") != 0)
		goto out;

	/* 4. Delayed job: active, nonblocking probe fails, then completes. */
	if (submit_job(render, GDI_JOB_FLAG_TEST_DELAYED, 0, 0, 3, ms(400),
	    &js) != 0)
		goto out;
	if (js.gjs_state != GDI_JOB_STATE_ACTIVE ||
	    expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0, 0),
	    ETIME, "probe active job") != 0 ||
	    expect_ok(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(3000)), "wait delayed job") != 0 ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "delayed job mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_job_destroy(render, js.gjs_job_handle),
	    "destroy job") != 0 ||
	    expect_ok(gdi_sync_destroy(render, js.gjs_fence_handle),
	    "destroy job fence") != 0)
		goto out;

	/* 5. Out-of-order completion: wait-any reports the faster job. */
	if (submit_job(render, GDI_JOB_FLAG_TEST_DELAYED, 0, 0, 4, ms(1500),
	    &slow) != 0 ||
	    submit_job(render, GDI_JOB_FLAG_TEST_DELAYED, 0, 0, 5, ms(100),
	    &fast) != 0)
		goto out;
	(void) memset(ents, 0, sizeof (ents));
	ents[0].gswe_handle = slow.gjs_fence_handle;
	ents[1].gswe_handle = fast.gjs_fence_handle;
	if (expect_ok(gdi_sync_wait(render, GDI_SYNC_WAIT_ANY, ents, 2,
	    ms(3000), &index), "wait any job") != 0 || index != 1) {
		(void) fprintf(stderr, "wait-any job index %u != 1\n", index);
		goto out;
	}
	if (expect_ok(gdi_sync_wait(render, GDI_SYNC_WAIT_ALL, ents, 2,
	    ms(3000), NULL), "wait all jobs") != 0)
		goto out;
	if (expect_ok(gdi_job_destroy(render, slow.gjs_job_handle),
	    "destroy slow") != 0 ||
	    expect_ok(gdi_job_destroy(render, fast.gjs_job_handle),
	    "destroy fast") != 0 ||
	    expect_ok(gdi_sync_destroy(render, slow.gjs_fence_handle),
	    "destroy slow fence") != 0 ||
	    expect_ok(gdi_sync_destroy(render, fast.gjs_fence_handle),
	    "destroy fast fence") != 0)
		goto out;

	/* 6. Dependency waits and error propagation. */
	/* 6a. Cross-role display-release dependency. */
	if (expect_ok(gdi_sync_create(display, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "create display binary") != 0)
		goto out;
	bin = sc.gsc_handle;
	if (expect_ok(gdi_sync_export(display, bin, GDI_EXPORT_FENCE_RIGHTS,
	    &objid, &export_fd), "export display binary") != 0 ||
	    expect_ok(gdi_sync_import(render, 0, export_fd, &objid, &rights,
	    &imported), "import display binary") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(50);
	js.gjs_token = 6;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = imported;
	if (expect_ok(gdi_job_submit(render, &js), "submit dependent job") !=
	    0 || js.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "job not pending on dependency\n");
		goto out;
	}
	if (expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(100)), ETIME, "probe pending job") != 0 ||
	    expect_ok(gdi_sync_signal(display, bin, 0),
	    "signal display release") != 0 ||
	    expect_ok(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(3000)), "wait dependent job") != 0 ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query dependent job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		goto out;
	}
	(void) gdi_job_destroy(render, js.gjs_job_handle);
	(void) gdi_sync_destroy(render, js.gjs_fence_handle);
	(void) gdi_sync_destroy(render, imported);
	imported = 0;
	(void) close(export_fd);
	export_fd = -1;
	(void) gdi_sync_destroy(display, bin);
	bin = 0;

	/* 6b. Timeline point dependency. */
	if (expect_ok(gdi_sync_create(render, GDI_SYNC_KIND_TIMELINE, 0, 0, 0,
	    &sc), "create timeline") != 0)
		goto out;
	bin = sc.gsc_handle;
	if (expect_ok(gdi_sync_signal(render, bin, 5), "signal point 5") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(50);
	js.gjs_token = 7;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = bin;
	js.gjs_dep_points[0] = 6;
	if (expect_ok(gdi_job_submit(render, &js), "submit timeline job") !=
	    0 || js.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "timeline job not pending\n");
		goto out;
	}
	if (expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(100)), ETIME, "probe timeline job") != 0 ||
	    expect_ok(gdi_sync_signal(render, bin, 6), "signal point 6") != 0 ||
	    expect_ok(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(3000)), "wait timeline job") != 0)
		goto out;
	(void) gdi_job_destroy(render, js.gjs_job_handle);
	(void) gdi_sync_destroy(render, js.gjs_fence_handle);
	(void) gdi_sync_destroy(render, bin);
	bin = 0;

	/* 6c. Dependency error propagates to the job and its fence. */
	if (expect_ok(gdi_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "create error dep") != 0)
		goto out;
	bin = sc.gsc_handle;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(50);
	js.gjs_token = 8;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = bin;
	if (expect_ok(gdi_job_submit(render, &js), "submit error-dep job") !=
	    0 || js.gjs_state != GDI_JOB_STATE_PENDING)
		goto out;
	if (expect_ok(gdi_sync_error(render, bin), "error dependency") != 0 ||
	    expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(3000)), EIO, "wait job with errored dep") != 0 ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query error job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "dependency error did not propagate\n");
		goto out;
	}
	(void) gdi_job_destroy(render, js.gjs_job_handle);
	(void) gdi_sync_destroy(render, js.gjs_fence_handle);
	/* Submitting against an already-errored dep fails immediately. */
	(void) memset(&js, 0, sizeof (js));
	js.gjs_token = 9;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = bin;
	if (expect_ok(gdi_job_submit(render, &js), "submit pre-errored job") !=
	    0 || js.gjs_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "pre-errored dep did not fail job\n");
		goto out;
	}
	(void) gdi_job_destroy(render, js.gjs_job_handle);
	(void) gdi_sync_destroy(render, js.gjs_fence_handle);
	(void) gdi_sync_destroy(render, bin);
	bin = 0;

	/* 7. Render job completion fence waited by display node. */
	if (submit_job(render, GDI_JOB_FLAG_TEST_DELAYED, 0, 0, 10, ms(100),
	    &js) != 0)
		goto out;
	if (expect_ok(gdi_sync_export(render, js.gjs_fence_handle,
	    GDI_EXPORT_FENCE_RIGHTS, &objid, &export_fd), "export job fence") !=
	    0 ||
	    expect_ok(gdi_sync_import(display, 0, export_fd, &objid, &rights,
	    &imported), "import job fence") != 0 ||
	    expect_ok(gdi_sync_wait_one(display, imported, 0, ms(3000)),
	    "display waits for render job") != 0)
		goto out;
	(void) gdi_sync_destroy(display, imported);
	imported = 0;
	(void) close(export_fd);
	export_fd = -1;
	(void) gdi_job_destroy(render, js.gjs_job_handle);
	(void) gdi_sync_destroy(render, js.gjs_fence_handle);

	/* 8. Stuck job retention, timeout, failed and successful reset. */
	if (expect_ok(gdi_bo_create(render, (uint64_t)page_size * 2,
	    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &bo), "create bo") != 0 ||
	    expect_ok(gdi_vm_create(render, (uint64_t)page_size * 16, &vmc),
	    "create VM") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle, 0,
	    (uint64_t)page_size * 2, GDI_VM_PROT_READ, 0, &map), "bind") != 0 ||
	    submit_job(render, GDI_JOB_FLAG_TEST_STUCK, vm, bo.gbc_handle, 11,
	    0, &js) != 0 || js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "stuck job setup failed\n");
		goto out;
	}
	/* Handle destruction, VM unbind and VA reuse must not free backing. */
	if (expect_ok(gdi_bo_destroy(render, bo.gbc_handle),
	    "destroy bo handle") != 0)
		goto out;
	bo.gbc_handle = 0;
	if (expect_ok(gdi_vm_unbind(render, vm, 0,
	    (uint64_t)page_size * 2), "unbind active job range") != 0 ||
	    expect_ok(gdi_bo_create(render, page_size, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &bo_alt), "create alt BO") != 0 ||
	    expect_ok(gdi_vm_bind(render, vm, bo_alt.gbc_handle, 0, page_size,
	    GDI_VM_PROT_READ, 0, &map), "reuse VA while job active") != 0 ||
	    expect_ok(gdi_vm_destroy(render, vm), "destroy VM handle") != 0)
		goto out;
	vm = 0;
	if (expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(100)), ETIME, "job active after timeout") != 0 ||
	    client_bytes(render, &cur) != 0 ||
	    cur != base + (uint64_t)page_size * 3) {
		(void) fprintf(stderr,
		    "active job storage not retained after timeout\n");
		goto out;
	}
	if (expect_errno(gdi_accel_reset(render, GDI_RESET_FLAG_TEST_FAIL),
	    EIO, "failed reset") != 0 ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query job after failed reset") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ACTIVE ||
	    client_bytes(render, &cur) != 0 ||
	    cur != base + (uint64_t)page_size * 3) {
		(void) fprintf(stderr,
		    "failed reset released active job storage\n");
		goto out;
	}
	if (expect_ok(gdi_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "successful reset") != 0 ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query job after reset") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR ||
	    expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(1000)), EIO, "wait reset job fence") != 0) {
		(void) fprintf(stderr, "reset did not terminalize job\n");
		goto out;
	}
	if (expect_ok(gdi_job_destroy(render, js.gjs_job_handle),
	    "destroy job") != 0 ||
	    expect_ok(gdi_sync_destroy(render, js.gjs_fence_handle),
	    "destroy job fence") != 0 ||
	    expect_ok(gdi_bo_destroy(render, bo_alt.gbc_handle),
	    "destroy alt BO") != 0)
		goto out;
	bo_alt.gbc_handle = 0;
	if (client_bytes(render, &cur) != 0 || cur != base) {
		(void) fprintf(stderr,
		    "reset job cleanup did not restore accounting\n");
		goto out;
	}

	/* 9. Admission limits and token reuse after handle destruction. */
	{
		gdi_ioc_job_submit_t jobs[GDI_JOB_MAX_PER_CLIENT];
		gdi_ioc_job_submit_t extra;
		uint64_t first_id;

		for (i = 0; i < GDI_JOB_MAX_PER_CLIENT; i++) {
			if (submit_job(render, GDI_JOB_FLAG_TEST_STUCK, 0, 0,
			    100 + i, 0, &jobs[i]) != 0)
				goto out;
		}
		first_id = jobs[0].gjs_job_id;
		(void) memset(&extra, 0, sizeof (extra));
		extra.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
		extra.gjs_token = 999;
		if (expect_errno(gdi_job_submit(render, &extra), ENOSPC,
		    "job admission limit") != 0)
			goto out;
		/*
		 * Retrying an accepted token while full returns the existing
		 * acceptance instead of a duplicate job.
		 */
		if (submit_job(render, GDI_JOB_FLAG_TEST_STUCK, 0, 0, 100, 0,
		    &extra) != 0 || extra.gjs_job_id != first_id ||
		    extra.gjs_job_handle != jobs[0].gjs_job_handle) {
			(void) fprintf(stderr,
			    "token retry while full did not return job\n");
			goto out;
		}
		if (expect_ok(gdi_job_destroy(render, jobs[0].gjs_job_handle),
		    "destroy first job handle") != 0)
			goto out;
		jobs[0].gjs_job_handle = 0;
		/* Token is released with the handle; a new job may use it. */
		if (submit_job(render, GDI_JOB_FLAG_TEST_STUCK, 0, 0, 100, 0,
		    &extra) != 0 || extra.gjs_job_id == first_id) {
			(void) fprintf(stderr,
			    "token not reusable after handle destroy\n");
			goto out;
		}
		jobs[0] = extra;
		if (expect_ok(gdi_accel_reset(render, GDI_RESET_FLAG_NONE),
		    "reset admission jobs") != 0)
			goto out;
		for (i = 0; i < GDI_JOB_MAX_PER_CLIENT; i++) {
			if (expect_ok(gdi_job_destroy(render,
			    jobs[i].gjs_job_handle), "destroy job") != 0 ||
			    expect_ok(gdi_sync_destroy(render,
			    jobs[i].gjs_fence_handle), "destroy fence") != 0)
				goto out;
		}
	}

	/* 10. Token idempotency and copyout-failure acceptance recovery. */
	if (submit_job(render, GDI_JOB_FLAG_TEST_DELAYED, 0, 0, 200,
	    ms(300), &js) != 0)
		goto out;
	if (submit_job(render, GDI_JOB_FLAG_TEST_DELAYED, 0, 0, 200,
	    ms(300), &js2) != 0 || js2.gjs_job_id != js.gjs_job_id ||
	    js2.gjs_fence_id != js.gjs_fence_id ||
	    js2.gjs_job_handle != js.gjs_job_handle) {
		(void) fprintf(stderr, "idempotent retry mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(3000)), "wait idempotent job") != 0)
		goto out;
	(void) gdi_job_destroy(render, js.gjs_job_handle);
	(void) gdi_sync_destroy(render, js.gjs_fence_handle);

	ro_page = mmap(NULL, page_size, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (ro_page == MAP_FAILED) {
		(void) fprintf(stderr, "mmap: %s\n", strerror(errno));
		goto out;
	}
	(void) memset(ro_page, 0, sizeof (*ro_page));
	ro_page->gjs_size = sizeof (*ro_page);
	ro_page->gjs_version = GDI_JOB_VERSION;
	ro_page->gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	ro_page->gjs_signal_delay_ns = ms(100);
	ro_page->gjs_token = 201;
	if (mprotect(ro_page, page_size, PROT_READ) != 0) {
		(void) fprintf(stderr, "mprotect: %s\n", strerror(errno));
		goto out;
	}
	if (expect_errno(ioctl(render, GDI_IOC_JOB_SUBMIT, ro_page), EFAULT,
	    "job copyout failure") != 0)
		goto out;
	if (submit_job(render, GDI_JOB_FLAG_TEST_DELAYED, 0, 0, 201,
	    ms(100), &js) != 0) {
		(void) fprintf(stderr, "retry after copyout failure failed\n");
		goto out;
	}
	if (expect_ok(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(3000)), "wait recovered job") != 0 ||
	    expect_ok(gdi_job_query(render, js.gjs_job_handle, &jq),
	    "query recovered job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED ||
	    jq.gjq_token != 201) {
		(void) fprintf(stderr, "recovered job mismatch\n");
		goto out;
	}
	(void) gdi_job_destroy(render, js.gjs_job_handle);
	(void) gdi_sync_destroy(render, js.gjs_fence_handle);

	if (client_bytes(render, &cur) != 0 || cur != base) {
		(void) fprintf(stderr,
		    "job accounting did not return to base\n");
		goto out;
	}

	(void) printf("gate-d-job: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (ro_page != MAP_FAILED)
		(void) munmap(ro_page, page_size);
	if (export_fd >= 0)
		(void) close(export_fd);
	if (imported != 0)
		(void) gdi_sync_destroy(render, imported);
	if (bin != 0)
		(void) gdi_sync_destroy(render, bin);
	if (vm != 0)
		(void) gdi_vm_destroy(render, vm);
	if (bo_alt.gbc_handle != 0)
		(void) gdi_bo_destroy(render, bo_alt.gbc_handle);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(render, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
