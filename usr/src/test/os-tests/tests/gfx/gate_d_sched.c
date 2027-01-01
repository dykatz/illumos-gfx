/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D scheduler helpers: engine capability discovery, queue ownership and
 * lifecycle, in-order queue dispatch, priority selection, bounded starvation
 * aging, queue depth admission, display-node rejection and queue limits.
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
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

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
submit_q(int fd, uint32_t flags, uint32_t queue, uint64_t token,
    uint64_t delay_ns, gdi_ioc_job_submit_t *out)
{
	gdi_ioc_job_submit_t js;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = flags;
	js.gjs_queue_handle = queue;
	js.gjs_token = token;
	js.gjs_signal_delay_ns = delay_ns;
	if (gfx_job_submit(fd, &js) != 0)
		return (-1);
	*out = js;
	return (0);
}

static void
drop_job(int fd, const gdi_ioc_job_submit_t *js)
{
	(void) gfx_job_destroy(fd, js->gjs_job_handle);
	(void) gfx_sync_destroy(fd, js->gjs_fence_handle);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_delegation_t del;
	gdi_ioc_queue_query_t qq;
	gdi_ioc_job_submit_t j1;
	gdi_ioc_job_submit_t j2;
	gdi_ioc_job_submit_t slow;
	gdi_ioc_job_submit_t low;
	gdi_ioc_job_submit_t high;
	gdi_ioc_job_submit_t blocker;
	gdi_ioc_job_submit_t hj[8];
	gdi_ioc_job_submit_t lj;
	gdi_ioc_job_submit_t s1;
	gdi_ioc_job_submit_t s2;
	gdi_ioc_job_submit_t s3;
	gdi_ioc_job_submit_t stuck;
	gdi_ioc_job_query_t jq;
	gdi_ioc_sync_wait_ent_t ents[2];
	uint32_t qlong = 0;
	uint32_t qlow = 0;
	uint32_t qhigh = 0;
	uint32_t qh = 0;
	uint32_t ql = 0;
	uint32_t qd = 0;
	uint32_t qx = 0;
	uint32_t qy = 0;
	uint32_t qlist[GDI_QUEUE_MAX_PER_CLIENT];
	uint32_t index = 0;
	uint32_t completed;
	uint32_t i;
	int display = -1;
	int render = -1;
	int render2 = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&j1, 0, sizeof (j1));
	(void) memset(&j2, 0, sizeof (j2));
	(void) memset(&s1, 0, sizeof (s1));
	(void) memset(&s2, 0, sizeof (s2));
	(void) memset(&stuck, 0, sizeof (stuck));

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_ALL, &del), "delegation") != 0)
		goto out;

	/* 1. Engine capability discovery and role gating. */
	if (expect_ok(gfx_engine_query(render, &eq), "engine query") != 0)
		goto out;
	if (eq.geq_count == 0 || eq.geq_count > GDI_ACCEL_MAX_ENGINES ||
	    (eq.geq_engines[0].gei_capabilities &
	    GDI_ENGINE_CAP_SOFTWARE_SCHED) == 0 ||
	    eq.geq_engines[0].gei_priorities < 2 ||
	    eq.geq_engines[0].gei_max_queue_depth < 2 ||
	    eq.geq_engines[0].gei_max_active < 1 ||
	    eq.geq_engines[0].gei_name[0] == '\0') {
		(void) fprintf(stderr, "engine capability mismatch\n");
		goto out;
	}
	if (expect_errno(gfx_engine_query(display, &eq), ENOTTY,
	    "display engine query") != 0 ||
	    expect_errno(gfx_queue_create(display, 0, 0, 2, &qc), ENOTTY,
	    "display queue create") != 0)
		goto out;
	{
		gdi_ioc_queue_query_t dq;
		gdi_ioc_queue_destroy_t dd;

		(void) memset(&dq, 0, sizeof (dq));
		dq.gqq_size = sizeof (dq);
		dq.gqq_version = GDI_QUEUE_VERSION;
		(void) memset(&dd, 0, sizeof (dd));
		dd.gqd_size = sizeof (dd);
		dd.gqd_version = GDI_QUEUE_VERSION;
		if (expect_errno(ioctl(display, GDI_IOC_QUEUE_QUERY, &dq),
		    ENOTTY, "display queue query") != 0 ||
		    expect_errno(ioctl(display, GDI_IOC_QUEUE_DESTROY, &dd),
		    ENOTTY, "display queue destroy") != 0)
			goto out;
	}

	/* 2. Queue create validation and lifecycle. */
	if (expect_errno(gfx_queue_create(render, 99, 0, 2, &qc), ENOENT,
	    "unknown engine") != 0 ||
	    expect_errno(gfx_queue_create(render, 0,
	    eq.geq_engines[0].gei_priorities, 2, &qc), EINVAL,
	    "priority out of range") != 0 ||
	    expect_errno(gfx_queue_create(render, 0, 0,
	    eq.geq_engines[0].gei_max_queue_depth + 1, &qc), EINVAL,
	    "depth out of range") != 0 ||
	    expect_ok(gfx_queue_create(render, 0, 0, 4, &qc),
	    "create queue") != 0)
		goto out;
	if (qc.gqc_handle == 0 || qc.gqc_object_id == 0 ||
	    expect_ok(gfx_queue_query(render, qc.gqc_handle, &qq),
	    "query queue") != 0 ||
	    qq.gqq_engine != 0 || qq.gqq_priority != 0 ||
	    qq.gqq_depth != 4 || qq.gqq_pending != 0) {
		(void) fprintf(stderr, "queue query mismatch\n");
		goto out;
	}
	if (expect_ok(gfx_queue_destroy(render, qc.gqc_handle),
	    "destroy queue") != 0 ||
	    expect_errno(gfx_queue_query(render, qc.gqc_handle, &qq),
	    EBADF, "query destroyed queue") != 0 ||
	    expect_errno(gfx_queue_destroy(render, qc.gqc_handle), EBADF,
	    "destroy destroyed queue") != 0)
		goto out;

	/* 3. In-order queue dispatch. */
	if (expect_ok(gfx_queue_create(render, 0, 0, 4, &qc),
	    "create queue") != 0)
		goto out;
	qd = qc.gqc_handle;
	if (submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, qd, 1, ms(200),
	    &j1) != 0 || j1.gjs_state != GDI_JOB_STATE_ACTIVE ||
	    submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, qd, 2, ms(20),
	    &j2) != 0 || j2.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "in-order queue setup failed\n");
		goto out;
	}
	if (expect_ok(gfx_job_query(render, j2.gjs_job_handle, &jq),
	    "query queued job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "second queue job not pending\n");
		goto out;
	}
	(void) memset(ents, 0, sizeof (ents));
	ents[0].gswe_handle = j2.gjs_fence_handle;
	ents[1].gswe_handle = j1.gjs_fence_handle;
	if (expect_ok(gfx_sync_wait(render, GDI_SYNC_WAIT_ANY, ents, 2,
	    ms(3000), &index), "wait in-order queue") != 0 || index != 1) {
		(void) fprintf(stderr, "queue executed out of order\n");
		goto out;
	}
	if (expect_ok(gfx_sync_wait_one(render, j2.gjs_fence_handle, 0,
	    ms(3000)), "wait second queue job") != 0)
		goto out;
	drop_job(render, &j1);
	drop_job(render, &j2);
	if (expect_ok(gfx_queue_destroy(render, qd), "destroy queue") != 0)
		goto out;
	qd = 0;

	/* 4. Priority selection among runnable queues. */
	if (expect_ok(gfx_queue_create(render, 0, 0, 2, &qc),
	    "create long queue") != 0)
		goto out;
	qlong = qc.gqc_handle;
	if (expect_ok(gfx_queue_create(render, 0, 0, 2, &qc),
	    "create low queue") != 0)
		goto out;
	qlow = qc.gqc_handle;
	if (expect_ok(gfx_queue_create(render, 0,
	    eq.geq_engines[0].gei_priorities - 1, 2, &qc),
	    "create high queue") != 0)
		goto out;
	qhigh = qc.gqc_handle;
	if (submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, qlong, 3, ms(250),
	    &slow) != 0 || slow.gjs_state != GDI_JOB_STATE_ACTIVE ||
	    submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, qlow, 4, ms(60),
	    &low) != 0 || low.gjs_state != GDI_JOB_STATE_PENDING ||
	    submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, qhigh, 5, ms(60),
	    &high) != 0 || high.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "priority queue setup failed\n");
		goto out;
	}
	(void) memset(ents, 0, sizeof (ents));
	ents[0].gswe_handle = low.gjs_fence_handle;
	ents[1].gswe_handle = high.gjs_fence_handle;
	if (expect_ok(gfx_sync_wait(render, GDI_SYNC_WAIT_ANY, ents, 2,
	    ms(3000), &index), "wait priority jobs") != 0 || index != 1) {
		(void) fprintf(stderr,
		    "high priority queue did not run first\n");
		goto out;
	}
	if (expect_ok(gfx_sync_wait_one(render, low.gjs_fence_handle, 0,
	    ms(3000)), "wait low priority job") != 0)
		goto out;
	drop_job(render, &slow);
	drop_job(render, &low);
	drop_job(render, &high);
	if (expect_ok(gfx_queue_destroy(render, qlong), "destroy") != 0 ||
	    expect_ok(gfx_queue_destroy(render, qlow), "destroy") != 0 ||
	    expect_ok(gfx_queue_destroy(render, qhigh), "destroy") != 0)
		goto out;
	qlong = 0;
	qlow = 0;
	qhigh = 0;

	/* 5. Bounded starvation: aging lets a low-priority queue run. */
	if (expect_ok(gfx_queue_create(render, 0,
	    eq.geq_engines[0].gei_priorities - 1, 16, &qc),
	    "create H queue") != 0)
		goto out;
	qh = qc.gqc_handle;
	if (expect_ok(gfx_queue_create(render, 0, 0, 4, &qc),
	    "create L queue") != 0)
		goto out;
	ql = qc.gqc_handle;
	if (submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, qh, 10, ms(100),
	    &blocker) != 0)
		goto out;
	for (i = 0; i < 8; i++) {
		if (submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, qh, 11 + i,
		    ms(40), &hj[i]) != 0)
			goto out;
	}
	if (submit_q(render, GDI_JOB_FLAG_TEST_DELAYED, ql, 19, ms(40),
	    &lj) != 0)
		goto out;
	if (expect_ok(gfx_sync_wait_one(render, lj.gjs_fence_handle, 0,
	    ms(5000)), "wait starved job") != 0)
		goto out;
	completed = 0;
	for (i = 0; i < 8; i++) {
		if (expect_ok(gfx_job_query(render, hj[i].gjs_job_handle, &jq),
		    "query H job") != 0)
			goto out;
		if (jq.gjq_state == GDI_JOB_STATE_COMPLETED)
			completed++;
	}
	if (completed >= 8 || completed == 0) {
		(void) fprintf(stderr,
		    "starvation aging mismatch: %u high jobs done\n",
		    completed);
		goto out;
	}
	for (i = 0; i < 8; i++) {
		if (expect_ok(gfx_sync_wait_one(render, hj[i].gjs_fence_handle,
		    0, ms(5000)), "wait H job") != 0)
			goto out;
		drop_job(render, &hj[i]);
	}
	drop_job(render, &blocker);
	drop_job(render, &lj);
	if (expect_ok(gfx_queue_destroy(render, qh), "destroy") != 0 ||
	    expect_ok(gfx_queue_destroy(render, ql), "destroy") != 0)
		goto out;
	qh = 0;
	ql = 0;

	/* 6. Queue depth admission limit. */
	if (expect_ok(gfx_queue_create(render, 0, 0, 2, &qc),
	    "create depth queue") != 0)
		goto out;
	qd = qc.gqc_handle;
	if (submit_q(render, GDI_JOB_FLAG_TEST_STUCK, qd, 20, 0, &s1) != 0 ||
	    submit_q(render, GDI_JOB_FLAG_TEST_STUCK, qd, 21, 0, &s2) != 0) {
		(void) fprintf(stderr, "depth queue setup failed\n");
		goto out;
	}
	(void) memset(&s3, 0, sizeof (s3));
	s3.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	s3.gjs_queue_handle = qd;
	s3.gjs_token = 22;
	if (expect_errno(gfx_job_submit(render, &s3), ENOSPC,
	    "queue depth limit") != 0 ||
	    expect_ok(gfx_queue_query(render, qd, &qq), "query queue") != 0 ||
	    qq.gqq_pending != 2) {
		(void) fprintf(stderr, "queue depth accounting mismatch\n");
		goto out;
	}
	if (expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "reset depth jobs") != 0)
		goto out;
	drop_job(render, &s1);
	drop_job(render, &s2);
	if (expect_ok(gfx_queue_destroy(render, qd), "destroy queue") != 0)
		goto out;
	qd = 0;

	/* 7. Queue destroy with live jobs and cross-open ownership. */
	if (expect_ok(gfx_queue_create(render, 0, 0, 2, &qc),
	    "create destroy queue") != 0)
		goto out;
	qx = qc.gqc_handle;
	if (submit_q(render, GDI_JOB_FLAG_TEST_STUCK, qx, 23, 0, &stuck) !=
	    0)
		goto out;
	render2 = open_node(render_path);
	if (render2 < 0)
		goto out;
	{
		gdi_ioc_job_submit_t cross;

		(void) memset(&cross, 0, sizeof (cross));
		cross.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
		cross.gjs_signal_delay_ns = ms(10);
		cross.gjs_queue_handle = qx;
		cross.gjs_token = 24;
		if (expect_errno(gfx_job_submit(render2, &cross), EBADF,
		    "cross-open queue handle") != 0)
			goto out;
	}
	(void) close(render2);
	render2 = -1;
	if (expect_ok(gfx_queue_destroy(render, qx), "destroy live queue") !=
	    0)
		goto out;
	qx = 0;
	if (expect_ok(gfx_job_query(render, stuck.gjs_job_handle, &jq),
	    "query job after queue destroy") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "live job lost after queue destroy\n");
		goto out;
	}
	{
		gdi_ioc_job_submit_t gone;

		(void) memset(&gone, 0, sizeof (gone));
		gone.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
		gone.gjs_signal_delay_ns = ms(10);
		gone.gjs_queue_handle = qc.gqc_handle;
		gone.gjs_token = 25;
		if (expect_errno(gfx_job_submit(render, &gone), EBADF,
		    "submit to destroyed queue") != 0)
			goto out;
	}
	if (expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "reset live queue job") != 0)
		goto out;
	drop_job(render, &stuck);

	/* 8. Per-client queue limit. */
	for (i = 0; i < GDI_QUEUE_MAX_PER_CLIENT; i++) {
		if (expect_ok(gfx_queue_create(render, 0, 0, 1, &qc),
		    "create limit queue") != 0)
			goto out;
		qlist[i] = qc.gqc_handle;
	}
	if (expect_errno(gfx_queue_create(render, 0, 0, 1, &qc), ENOSPC,
	    "queue limit") != 0)
		goto out;
	for (i = 0; i < GDI_QUEUE_MAX_PER_CLIENT; i++) {
		if (expect_ok(gfx_queue_destroy(render, qlist[i]),
		    "destroy limit queue") != 0)
			goto out;
	}

	(void) printf("gate-d-sched: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (render2 >= 0)
		(void) close(render2);
	if (qlong != 0)
		(void) gfx_queue_destroy(render, qlong);
	if (qlow != 0)
		(void) gfx_queue_destroy(render, qlow);
	if (qhigh != 0)
		(void) gfx_queue_destroy(render, qhigh);
	if (qh != 0)
		(void) gfx_queue_destroy(render, qh);
	if (ql != 0)
		(void) gfx_queue_destroy(render, ql);
	if (qd != 0)
		(void) gfx_queue_destroy(render, qd);
	if (qx != 0)
		(void) gfx_queue_destroy(render, qx);
	if (qy != 0)
		(void) gfx_queue_destroy(render, qy);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
