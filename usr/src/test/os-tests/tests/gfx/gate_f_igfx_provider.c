/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx accelerator-provider registration: render-node identity,
 * blitter engine discovery, accelerator-owned system-memory BO accounting,
 * queue lifecycle, and clean failure of core job submission until real
 * BO/VM/job plumbing exists.
 *
 * Requires the igfx driver attached with bringup_provider=1.  This test is
 * not part of the default synthetic suite because it requires hardware.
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
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gfx_device_info_t info;
	gdi_ioc_engine_query_t eq;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_query_t bq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_queue_query_t qq;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	gdi_ioc_bo_accounting_t acct;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&info, 0, sizeof (info));
	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&acct, 0, sizeof (acct));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&js, 0, sizeof (js));

	render = open_node(render_path);
	if (render < 0)
		goto out;

	if (gfx_accel_query(render, &info) != 0) {
		(void) fprintf(stderr, "accel query: %s\n", strerror(errno));
		goto out;
	}
	if (info.gdi_capabilities != GDI_CAP_RENDER ||
	    info.gdi_node_type != GDI_NODE_RENDER ||
	    strncmp(info.gdi_provider, "igfx", 4) != 0) {
		(void) fprintf(stderr,
		    "unexpected render identity caps=0x%x node=%u "
		    "provider=%s\n", info.gdi_capabilities,
		    info.gdi_node_type, info.gdi_provider);
		goto out;
	}

	if (gfx_engine_query(render, &eq) != 0) {
		(void) fprintf(stderr, "engine query: %s\n", strerror(errno));
		goto out;
	}
	if (eq.geq_count != 4 ||
	    eq.geq_engines[0].gei_id != 0 ||
	    eq.geq_engines[0].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    strcmp(eq.geq_engines[0].gei_name, "igfx-bcs0") != 0 ||
	    eq.geq_engines[1].gei_id != 1 ||
	    eq.geq_engines[1].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    strcmp(eq.geq_engines[1].gei_name, "igfx-rcs0") != 0 ||
	    eq.geq_engines[2].gei_id != 2 ||
	    eq.geq_engines[2].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    strcmp(eq.geq_engines[2].gei_name, "igfx-vcs0") != 0 ||
	    eq.geq_engines[3].gei_id != 3 ||
	    eq.geq_engines[3].gei_capabilities !=
	    (GDI_ENGINE_CAP_SOFTWARE_SCHED |
	    GDI_ENGINE_CAP_USER_COMMAND) ||
	    strcmp(eq.geq_engines[3].gei_name, "igfx-vecs0") != 0) {
		(void) fprintf(stderr, "unexpected engine descriptor\n");
		goto out;
	}

	if (expect_ok(gfx_bo_create(render, 4096, NULL, 0, &bo),
	    "bo create") != 0)
		goto out;
	if (expect_ok(gfx_bo_query(render, bo.gbc_handle, &bq),
	    "bo query") != 0)
		goto out;
	if (bq.gbq_bytes != 4096) {
		(void) fprintf(stderr, "unexpected bo size\n");
		goto out;
	}
	if (strcmp(bq.gbq_domain, "igfx0-mem") != 0) {
		(void) fprintf(stderr, "unexpected bo domain %s\n",
		    bq.gbq_domain);
		goto out;
	}
	if (expect_ok(gfx_bo_accounting(render, bq.gbq_domain, &acct),
	    "bo accounting") != 0)
		goto out;
	if (acct.gbz_client_bytes < 4096) {
		(void) fprintf(stderr, "bo bytes not accounted\n");
		goto out;
	}
	if (expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
	    "bo destroy") != 0)
		goto out;
	bo.gbc_handle = 0;
	if (expect_ok(gfx_bo_accounting(render, bq.gbq_domain, &acct),
	    "bo accounting") != 0)
		goto out;
	if (acct.gbz_client_bytes != 0) {
		(void) fprintf(stderr, "bo bytes did not return to baseline\n");
		goto out;
	}

	/* Queue lifecycle works, but core job execution must fail closed. */
	if (expect_ok(gfx_queue_create(render, 0, 0, 2, &qc),
	    "queue create") != 0)
		goto out;
	if (expect_ok(gfx_queue_query(render, qc.gqc_handle, &qq),
	    "queue query") != 0)
		goto out;
	if (qq.gqq_engine != 0 || qq.gqq_depth != 2) {
		(void) fprintf(stderr, "unexpected queue descriptor\n");
		goto out;
	}
	if (expect_ok(gfx_queue_destroy(render, qc.gqc_handle),
	    "queue destroy") != 0)
		goto out;
	qc.gqc_handle = 0;

	js.gjs_token = 1;
	if (expect_ok(gfx_job_submit(render, &js), "job submit") != 0)
		goto out;
	if (expect_ok(gfx_job_query(render, js.gjs_job_handle, &jq),
	    "job query") != 0)
		goto out;
	if (jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "expected rejected job state ERROR, got %u\n",
		    jq.gjq_state);
		goto out;
	}
	if (expect_ok(gfx_job_destroy(render, js.gjs_job_handle),
	    "job destroy") != 0)
		goto out;
	if (expect_ok(gfx_sync_destroy(render, js.gjs_fence_handle),
	    "fence destroy") != 0)
		goto out;

	(void) gfx_bo_destroy(render, bo.gbc_handle);
	rc = EXIT_SUCCESS;
out:
	if (render >= 0)
		(void) close(render);
	return (rc);
}
