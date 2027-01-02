/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H role-state contract: independent display and accelerator role
 * states, status query validation, admission failure while wedged, reset
 * success/failure transitions, and recovery.  Synthetic providers only;
 * hardware FMA/wedged reporting is a separate Gate F/Gate H validation step.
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
get_status(int fd, gdi_ioc_provider_status_t *st, const char *what)
{
	(void) memset(st, 0, sizeof (*st));
	if (expect_ok(gfx_provider_status(fd, st), what) != 0)
		return (-1);
	if (st->gps_size != sizeof (*st) ||
	    st->gps_version != GDI_PROVIDER_STATUS_VERSION ||
	    st->gps_generation == 0 ||
	    st->gps_quarantined_bytes != 0 ||
	    st->gps_reserved0 != 0 || st->gps_reserved64[0] != 0 ||
	    st->gps_reserved64[1] != 0 || st->gps_reserved64[2] != 0 ||
	    st->gps_reserved64[3] != 0 || st->gps_reserved64[4] != 0) {
		(void) fprintf(stderr, "%s: malformed status\n", what);
		return (-1);
	}
	return (0);
}

static int
check_status_delta(int fd, uint32_t node_type, uint32_t state,
    uint32_t reason, uint64_t reset_delta, uint64_t wedged_delta,
    uint64_t recovered_delta, const gdi_ioc_provider_status_t *base,
    const char *what)
{
	gdi_ioc_provider_status_t st;

	if (get_status(fd, &st, what) != 0)
		return (-1);
	if (st.gps_node_type != node_type ||
	    st.gps_state != state || st.gps_reason != reason ||
	    st.gps_engine != GDI_ROLE_ENGINE_NONE ||
	    st.gps_reset_count != base->gps_reset_count + reset_delta ||
	    st.gps_fault_count != base->gps_fault_count ||
	    st.gps_wedged_count != base->gps_wedged_count + wedged_delta ||
	    st.gps_recovered_count !=
	    base->gps_recovered_count + recovered_delta) {
		(void) fprintf(stderr,
		    "%s: status mismatch node=%u state=%u reason=%u "
		    "engine=0x%x reset=%llu/%llu wedged=%llu/%llu "
		    "rec=%llu/%llu\n",
		    what, st.gps_node_type, st.gps_state, st.gps_reason,
		    st.gps_engine,
		    (u_longlong_t)st.gps_reset_count,
		    (u_longlong_t)base->gps_reset_count,
		    (u_longlong_t)st.gps_wedged_count,
		    (u_longlong_t)base->gps_wedged_count,
		    (u_longlong_t)st.gps_recovered_count,
		    (u_longlong_t)base->gps_recovered_count);
		return (-1);
	}
	return (0);
}

static int
normal_job(int fd, uint32_t token, const char *what)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(10);
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), what) != 0)
		return (-1);
	if (js.gjs_state != GDI_JOB_STATE_PENDING &&
	    js.gjs_state != GDI_JOB_STATE_ACTIVE &&
	    js.gjs_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "%s: initial state %u\n", what,
		    js.gjs_state);
		return (-1);
	}
	if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(2000)), what) != 0 ||
	    expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq), what) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "%s: job did not complete\n", what);
		return (-1);
	}
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (0);
}

static int
rejected_job(int fd, uint32_t token, const char *what)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(10);
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), what) != 0)
		return (-1);
	if (js.gjs_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "%s: expected ERROR state, got %u\n",
		    what, js.gjs_state);
		return (-1);
	}
	if (expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(1000)), EIO, what) != 0 ||
	    expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq), what) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "%s: rejected job state %u\n", what,
		    jq.gjq_state);
		return (-1);
	}
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (0);
}

static void
set_plane(gdi_ioc_display_commit_t *c, uint32_t handle)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c->gdc_plane_count = 1;
	c->gdc_planes[0].gdps_plane_id = 0;
	c->gdc_planes[0].gdps_head_id = 0;
	c->gdc_planes[0].gdps_format = GDI_FORMAT_XRGB8888;
	c->gdc_planes[0].gdps_bo_handle = handle;
	c->gdc_planes[0].gdps_width = 64;
	c->gdc_planes[0].gdps_height = 64;
	c->gdc_planes[0].gdps_stride = 256;
	c->gdc_planes[0].gdps_offset = 0;
	c->gdc_head_count = 1;
	c->gdc_heads[0].gdhs_head_id = 0;
	c->gdc_heads[0].gdhs_connector_id = 0;
	c->gdc_heads[0].gdhs_mode_id = 0;
	c->gdc_heads[0].gdhs_bpc = 8;
	c->gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c->gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;
}

int
main(int argc, char *argv[])
{
	const char *disp0_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *rend0_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	const char *disp1_path = argc > 3 ? argv[3] : "/dev/gfx/display1";
	const char *rend1_path = argc > 4 ? argv[4] : "/dev/gfx/render1";
	gdi_ioc_provider_status_t bad;
	gdi_ioc_provider_status_t bd0, br0, bd1, br1;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	uint32_t commit = 0;
	uint32_t cfence = 0;
	uint32_t rfence = 0;
	int d0 = -1, r0 = -1, d1 = -1, r1 = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&bad, 0, sizeof (bad));
	(void) memset(&bd0, 0, sizeof (bd0));
	(void) memset(&br0, 0, sizeof (br0));
	(void) memset(&bd1, 0, sizeof (bd1));
	(void) memset(&br1, 0, sizeof (br1));

	if (sizeof (gdi_ioc_provider_status_t) != 128) {
		(void) fprintf(stderr, "provider status size %u\n",
		    (unsigned)sizeof (gdi_ioc_provider_status_t));
		return (EXIT_FAILURE);
	}

	d0 = open_node(disp0_path);
	r0 = open_node(rend0_path);
	d1 = open_node(disp1_path);
	r1 = open_node(rend1_path);
	if (d0 < 0 || r0 < 0 || d1 < 0 || r1 < 0)
		goto out;

	if (get_status(d0, &bd0, "initial display0") != 0 ||
	    get_status(r0, &br0, "initial render0") != 0 ||
	    get_status(d1, &bd1, "initial display1") != 0 ||
	    get_status(r1, &br1, "initial render1") != 0 ||
	    bd0.gps_node_type != GDI_NODE_DISPLAY ||
	    br0.gps_node_type != GDI_NODE_RENDER ||
	    bd1.gps_node_type != GDI_NODE_DISPLAY ||
	    br1.gps_node_type != GDI_NODE_RENDER ||
	    bd0.gps_state != GDI_ROLE_STATE_ONLINE ||
	    br0.gps_state != GDI_ROLE_STATE_ONLINE ||
	    bd1.gps_state != GDI_ROLE_STATE_ONLINE ||
	    br1.gps_state != GDI_ROLE_STATE_ONLINE ||
	    bd0.gps_reason != GDI_ROLE_REASON_NONE ||
	    br0.gps_reason != GDI_ROLE_REASON_NONE ||
	    bd1.gps_reason != GDI_ROLE_REASON_NONE ||
	    br1.gps_reason != GDI_ROLE_REASON_NONE ||
	    bd0.gps_engine != GDI_ROLE_ENGINE_NONE ||
	    br0.gps_engine != GDI_ROLE_ENGINE_NONE ||
	    bd1.gps_engine != GDI_ROLE_ENGINE_NONE ||
	    br1.gps_engine != GDI_ROLE_ENGINE_NONE)
		goto out;

	/* Status ioctl argument validation. */
	bad.gps_size = 0;
	bad.gps_version = GDI_PROVIDER_STATUS_VERSION;
	if (expect_errno(ioctl(d0, GDI_IOC_PROVIDER_STATUS, &bad), EINVAL,
	    "status bad size") != 0)
		goto out;
	bad.gps_size = sizeof (bad);
	bad.gps_version = 0;
	if (expect_errno(ioctl(d0, GDI_IOC_PROVIDER_STATUS, &bad), EINVAL,
	    "status bad version") != 0)
		goto out;
	bad.gps_version = GDI_PROVIDER_STATUS_VERSION;
	bad.gps_reserved0 = 1;
	if (expect_errno(ioctl(d0, GDI_IOC_PROVIDER_STATUS, &bad), EINVAL,
	    "status bad reserved") != 0)
		goto out;

	if (expect_ok(gfx_accel_delegation_create(r0,
	    GDI_DELEGATION_CAP_ALL, &dlg), "render0 delegation") != 0)
		goto out;

	/* Failed accelerator reset wedges only the accelerator role. */
	if (expect_errno(gfx_accel_reset(r0, GDI_RESET_FLAG_TEST_FAIL), EIO,
	    "render0 failed reset") != 0 ||
	    check_status_delta(r0, GDI_NODE_RENDER, GDI_ROLE_STATE_WEDGED,
	    GDI_ROLE_REASON_RESET_FAILED, 1, 1, 0, &br0,
	    "render0 wedged") != 0 ||
	    check_status_delta(d0, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 0, 0, 0, &bd0,
	    "display0 after accel wedge") != 0 ||
	    rejected_job(r0, 0x1001, "wedged render0 job") != 0)
		goto out;

	if (expect_ok(gfx_accel_reset(r0, GDI_RESET_FLAG_NONE),
	    "render0 recovery reset") != 0 ||
	    check_status_delta(r0, GDI_NODE_RENDER, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 2, 1, 1, &br0,
	    "render0 recovered") != 0 ||
	    normal_job(r0, 0x1002, "render0 post-recovery job") != 0)
		goto out;

	/* Failed display reset wedges only the display role. */
	if (expect_ok(gfx_display_owner_acquire(d0, 0, &owner),
	    "display0 owner acquire") != 0 ||
	    expect_errno(gfx_display_reset(d0,
	    GDI_DISPLAY_RESET_FLAG_TEST_FAIL), EIO,
	    "display0 failed reset") != 0 ||
	    check_status_delta(d0, GDI_NODE_DISPLAY, GDI_ROLE_STATE_WEDGED,
	    GDI_ROLE_REASON_RESET_FAILED, 1, 1, 0, &bd0,
	    "display0 wedged") != 0 ||
	    check_status_delta(r0, GDI_NODE_RENDER, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 2, 1, 1, &br0,
	    "render0 after display wedge") != 0)
		goto out;

	/* A commit submitted while the display role is wedged fails closed. */
	if (expect_ok(gfx_bo_create(d0, 64ULL * 64ULL * 4ULL, NULL, 0, &bo),
	    "display0 BO create") != 0)
		goto out;
	set_plane(&c, bo.gbc_handle);
	if (expect_ok(gfx_display_commit(d0, &c),
	    "display0 wedged commit") != 0) {
		if (errno != EIO)
			goto out;
	} else {
		commit = c.gdc_handle;
		cfence = c.gdc_completion_fence_handle;
		rfence = c.gdc_release_fence_handle;
		if (c.gdc_state != GDI_DISPLAY_STATE_ERROR ||
		    expect_errno(gfx_sync_wait_one(d0, cfence, 0, ms(1000)),
		    EIO, "display0 wedged commit fence") != 0 ||
		    expect_ok(gfx_display_commit_query(d0, commit, &cq),
		    "display0 wedged commit query") != 0 ||
		    cq.gdcq_state != GDI_DISPLAY_STATE_ERROR) {
			(void) fprintf(stderr,
			    "wedged display commit did not fail closed\n");
			goto out;
		}
		(void) gfx_display_commit_destroy(d0, commit);
		(void) gfx_sync_destroy(d0, cfence);
		(void) gfx_sync_destroy(d0, rfence);
		commit = cfence = rfence = 0;
	}
	(void) gfx_bo_destroy(d0, bo.gbc_handle);
	bo.gbc_handle = 0;

	if (expect_ok(gfx_display_reset(d0,
	    GDI_DISPLAY_RESET_FLAG_NONE), "display0 recovery reset") != 0 ||
	    check_status_delta(d0, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 2, 1, 1, &bd0,
	    "display0 recovered") != 0)
		goto out;

	/* Split-provider independence: vgfxa wedge leaves vgfxd online. */
	if (expect_ok(gfx_accel_delegation_destroy(r0, dlg.gdlg_handle),
	    "render0 delegation destroy") != 0)
		goto out;
	(void) memset(&dlg, 0, sizeof (dlg));
	if (expect_ok(gfx_accel_delegation_create(r1,
	    GDI_DELEGATION_CAP_ALL, &dlg), "render1 delegation") != 0)
		goto out;
	if (expect_errno(gfx_accel_reset(r1, GDI_RESET_FLAG_TEST_FAIL), EIO,
	    "render1 failed reset") != 0 ||
	    check_status_delta(r1, GDI_NODE_RENDER, GDI_ROLE_STATE_WEDGED,
	    GDI_ROLE_REASON_RESET_FAILED, 1, 1, 0, &br1,
	    "render1 wedged") != 0 ||
	    check_status_delta(d1, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 0, 0, 0, &bd1,
	    "display1 after split accel wedge") != 0 ||
	    expect_ok(gfx_accel_reset(r1, GDI_RESET_FLAG_NONE),
	    "render1 recovery reset") != 0 ||
	    check_status_delta(r1, GDI_NODE_RENDER, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 2, 1, 1, &br1,
	    "render1 recovered") != 0)
		goto out;

	(void) printf("gate-h-role-state: ok online wedged reset recovered "
	    "admission split\n");
	rc = EXIT_SUCCESS;

out:
	if (commit != 0 && d0 >= 0)
		(void) gfx_display_commit_destroy(d0, commit);
	if (cfence != 0 && d0 >= 0)
		(void) gfx_sync_destroy(d0, cfence);
	if (rfence != 0 && d0 >= 0)
		(void) gfx_sync_destroy(d0, rfence);
	if (bo.gbc_handle != 0 && d0 >= 0)
		(void) gfx_bo_destroy(d0, bo.gbc_handle);
	if (dlg.gdlg_handle != 0 && r1 >= 0)
		(void) gfx_accel_delegation_destroy(r1, dlg.gdlg_handle);
	if (owner.gdo_present != 0 && d0 >= 0)
		(void) gfx_display_owner_release(d0, &owner);
	if (r1 >= 0)
		(void) close(r1);
	if (d1 >= 0)
		(void) close(d1);
	if (r0 >= 0)
		(void) close(r0);
	if (d0 >= 0)
		(void) close(d0);
	return (rc);
}
