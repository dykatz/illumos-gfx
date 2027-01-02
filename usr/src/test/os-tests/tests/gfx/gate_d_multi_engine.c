/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D multi-engine concurrency helpers: verifies the synthetic provider
 * exposes four software-scheduled engines and that the core scheduler can
 * keep one active job on every engine simultaneously.  Also exercises
 * per-engine cancellation isolation, independent completion, queue depth
 * admission on one engine and cross-engine dependencies.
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

#define	ME_ENGINES	4U
#define	ME_TIMEOUT_NS	(10ULL * 1000000000ULL)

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

static int
submit_job(int fd, uint32_t queue, uint32_t flags, uint64_t token,
    uint64_t delay_ns, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_queue_handle = queue;
	js->gjs_flags = flags;
	js->gjs_token = token;
	js->gjs_signal_delay_ns = delay_ns;
	return (gfx_job_submit(fd, js));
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
job_state(int fd, uint32_t handle, uint32_t *state)
{
	gdi_ioc_job_query_t jq;

	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gfx_job_query(fd, handle, &jq), "job query") != 0)
		return (-1);
	*state = jq.gjq_state;
	return (0);
}

static int
wait_completed(int fd, gdi_ioc_job_submit_t *js)
{
	gdi_ioc_job_query_t jq;

	if (expect_ok(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
	    ME_TIMEOUT_NS), "job fence") != 0)
		return (-1);
	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq),
	    "completed query") != 0 || jq.gjq_state !=
	    GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "job state=%u expected COMPLETED\n",
		    jq.gjq_state);
		return (-1);
	}
	return (0);
}

static int
cancel_and_finish(int fd, gdi_ioc_job_submit_t *js)
{
	gdi_ioc_job_query_t jq;

	if (expect_ok(gfx_job_cancel(fd, js->gjs_job_handle),
	    "job cancel") != 0 ||
	    expect_errno(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
	    ME_TIMEOUT_NS), EIO, "canceled fence") != 0)
		return (-1);
	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq),
	    "canceled query") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_CANCELED) {
		(void) fprintf(stderr, "canceled state=%u\n", jq.gjq_state);
		return (-1);
	}
	finish_job(fd, js);
	return (0);
}

static int
test_simultaneous_active(int fd, uint32_t *q)
{
	gdi_ioc_job_submit_t js[ME_ENGINES];
	uint32_t e;
	int rc = -1;

	(void) memset(js, 0, sizeof (js));
	for (e = 0; e < ME_ENGINES; e++) {
		if (expect_ok(submit_job(fd, q[e],
		    GDI_JOB_FLAG_TEST_STUCK, 0x100 + e, 0, &js[e]),
		    "simultaneous stuck submit") != 0 ||
		    js[e].gjs_state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u stuck state=%u expected ACTIVE\n",
			    e, js[e].gjs_state);
			goto out;
		}
	}
	for (e = 0; e < ME_ENGINES; e++) {
		uint32_t state;

		if (job_state(fd, js[e].gjs_job_handle, &state) != 0 ||
		    state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u no longer ACTIVE state=%u\n",
			    e, state);
			goto out;
		}
	}
	for (e = 0; e < ME_ENGINES; e++) {
		if (cancel_and_finish(fd, &js[e]) != 0)
			goto out;
	}
	rc = 0;
out:
	for (e = 0; e < ME_ENGINES; e++)
		finish_job(fd, &js[e]);
	return (rc);
}

static int
test_independent_progress(int fd, uint32_t *q)
{
	gdi_ioc_job_submit_t stuck;
	gdi_ioc_job_submit_t normal;
	uint32_t e;
	uint32_t other;
	uint32_t state;
	int rc = -1;

	(void) memset(&stuck, 0, sizeof (stuck));
	(void) memset(&normal, 0, sizeof (normal));
	for (e = 0; e < ME_ENGINES; e++) {
		other = (e + 1) % ME_ENGINES;
		if (expect_ok(submit_job(fd, q[e],
		    GDI_JOB_FLAG_TEST_STUCK, 0x200 + e, 0, &stuck),
		    "isolated stuck submit") != 0 ||
		    stuck.gjs_state != GDI_JOB_STATE_ACTIVE)
			goto out;
		if (expect_ok(submit_job(fd, q[other], 0,
		    0x210 + e, 0, &normal), "other engine submit") != 0 ||
		    wait_completed(fd, &normal) != 0)
			goto out;
		if (job_state(fd, stuck.gjs_job_handle, &state) != 0 ||
		    state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u stuck changed state=%u\n", e, state);
			goto out;
		}
		finish_job(fd, &normal);
		if (cancel_and_finish(fd, &stuck) != 0)
			goto out;
	}
	rc = 0;
out:
	finish_job(fd, &normal);
	finish_job(fd, &stuck);
	return (rc);
}

static int
test_depth_and_dependency(int fd, uint32_t *q)
{
	gdi_ioc_queue_create_t qc;
	gdi_ioc_job_submit_t j1;
	gdi_ioc_job_submit_t j2;
	gdi_ioc_job_submit_t j3;
	gdi_ioc_job_submit_t dep_job;
	gdi_ioc_job_submit_t other;
	gdi_ioc_sync_create_t sc;
	uint32_t qd = 0;
	uint32_t dep = 0;
	uint32_t state;
	int rc = -1;

	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&j1, 0, sizeof (j1));
	(void) memset(&j2, 0, sizeof (j2));
	(void) memset(&j3, 0, sizeof (j3));
	(void) memset(&dep_job, 0, sizeof (dep_job));
	(void) memset(&other, 0, sizeof (other));
	(void) memset(&sc, 0, sizeof (sc));
	if (expect_ok(gfx_queue_create(fd, 2, 0, 2, &qc),
	    "depth queue create") != 0)
		return (-1);
	qd = qc.gqc_handle;
	if (expect_ok(submit_job(fd, qd, GDI_JOB_FLAG_TEST_STUCK,
	    0x300, 0, &j1), "depth job 1") != 0 ||
	    j1.gjs_state != GDI_JOB_STATE_ACTIVE ||
	    expect_ok(submit_job(fd, qd, GDI_JOB_FLAG_TEST_STUCK,
	    0x301, 0, &j2), "depth job 2") != 0 ||
	    j2.gjs_state != GDI_JOB_STATE_PENDING)
		goto out;
	if (expect_errno(submit_job(fd, qd, GDI_JOB_FLAG_TEST_STUCK,
	    0x302, 0, &j3), ENOSPC, "queue depth admission") != 0)
		goto out;
	if (cancel_and_finish(fd, &j1) != 0 ||
	    cancel_and_finish(fd, &j2) != 0)
		goto out;
	if (expect_ok(gfx_queue_destroy(fd, qd), "depth queue destroy") != 0)
		goto out;
	qd = 0;

	/* Cross-engine dependency: engine 1 completes while engine 0 waits. */
	if (expect_ok(gfx_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "dependency create") != 0)
		goto out;
	dep = sc.gsc_handle;
	(void) memset(&dep_job, 0, sizeof (dep_job));
	dep_job.gjs_queue_handle = q[0];
	dep_job.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	dep_job.gjs_token = 0x310;
	dep_job.gjs_signal_delay_ns = 1000000ULL;
	dep_job.gjs_dep_count = 1;
	dep_job.gjs_dep_handles[0] = dep;
	if (expect_ok(gfx_job_submit(fd, &dep_job), "dependent submit") != 0 ||
	    dep_job.gjs_state != GDI_JOB_STATE_PENDING)
		goto out;
	if (expect_ok(submit_job(fd, q[1], 0, 0x311, 0, &other),
	    "independent submit") != 0 ||
	    wait_completed(fd, &other) != 0)
		goto out;
	finish_job(fd, &other);
	if (job_state(fd, dep_job.gjs_job_handle, &state) != 0 ||
	    state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "dependent state=%u expected PENDING\n",
		    state);
		goto out;
	}
	if (expect_ok(gfx_sync_signal(fd, dep, 0), "dependency signal") != 0 ||
	    wait_completed(fd, &dep_job) != 0)
		goto out;
	finish_job(fd, &dep_job);
	rc = 0;
out:
	finish_job(fd, &j1);
	finish_job(fd, &j2);
	finish_job(fd, &j3);
	finish_job(fd, &dep_job);
	finish_job(fd, &other);
	if (dep != 0)
		(void) gfx_sync_destroy(fd, dep);
	if (qd != 0)
		(void) gfx_queue_destroy(fd, qd);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc;
	uint32_t q[ME_ENGINES];
	uint32_t e;
	int display = -1;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(q, 0, sizeof (q));
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (expect_ok(gfx_engine_query(render, &eq), "engine query") != 0)
		goto out;
	if (eq.geq_count != ME_ENGINES) {
		(void) fprintf(stderr, "engine count=%u expected %u\n",
		    eq.geq_count, ME_ENGINES);
		goto out;
	}
	for (e = 0; e < ME_ENGINES; e++) {
		if (eq.geq_engines[e].gei_id != e ||
		    eq.geq_engines[e].gei_max_active != 1 ||
		    (eq.geq_engines[e].gei_capabilities &
		    GDI_ENGINE_CAP_SOFTWARE_SCHED) == 0) {
			(void) fprintf(stderr,
			    "unexpected engine descriptor %u\n", e);
			goto out;
		}
		(void) memset(&qc, 0, sizeof (qc));
		if (expect_ok(gfx_queue_create(render, e, 0, 4, &qc),
		    "queue create") != 0)
			goto out;
		q[e] = qc.gqc_handle;
	}
	if (test_simultaneous_active(render, q) != 0 ||
	    test_independent_progress(render, q) != 0 ||
	    test_depth_and_dependency(render, q) != 0)
		goto out;
	(void) printf("gate-d-multi-engine: ok engines=%u active cancel "
	    "depth dependency\n", ME_ENGINES);
	rc = EXIT_SUCCESS;
out:
	for (e = 0; e < ME_ENGINES; e++) {
		if (q[e] != 0)
			(void) gfx_queue_destroy(render, q[e]);
	}
	if (display >= 0)
		(void) close(display);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
