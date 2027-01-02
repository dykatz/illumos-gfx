/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H independent role suspend/resume contract.  Exercises the
 * GDI_IOC_ROLE_SUSPEND/RESUME ioctls on combined and split synthetic
 * providers (vgfx/vgfxd/vgfxa) and on the physical igfx provider.  Display
 * suspend must quiesce display work without disturbing an online accelerator
 * role; accelerator suspend must quiesce accelerator jobs without disturbing
 * an online display role.  Shared-power combinations that the provider cannot
 * support must fail closed with ENOTSUP while leaving the role ONLINE.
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

static uint64_t next_token = 0x5000;

typedef struct display_cfg {
	uint32_t	plane_id;
	uint32_t	head_id;
	uint32_t	connector_id;
	uint32_t	mode_id;
	uint32_t	width;
	uint32_t	height;
	uint64_t	stride;
	uint64_t	bo_bytes;
} display_cfg_t;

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
	    st->gps_reserved0 != 0 || st->gps_reserved64[0] != 0 ||
	    st->gps_reserved64[1] != 0 || st->gps_reserved64[2] != 0 ||
	    st->gps_reserved64[3] != 0 || st->gps_reserved64[4] != 0) {
		(void) fprintf(stderr, "%s: malformed status\n", what);
		return (-1);
	}
	return (0);
}

static int
check_state(int fd, uint32_t node_type, uint32_t state, uint32_t reason,
    const gdi_ioc_provider_status_t *base, const char *what)
{
	gdi_ioc_provider_status_t st;

	if (get_status(fd, &st, what) != 0)
		return (-1);
	if (st.gps_node_type != node_type ||
	    st.gps_state != state || st.gps_reason != reason ||
	    st.gps_engine != GDI_ROLE_ENGINE_NONE ||
	    st.gps_reset_count != base->gps_reset_count ||
	    st.gps_fault_count != base->gps_fault_count ||
	    st.gps_wedged_count != base->gps_wedged_count ||
	    st.gps_recovered_count != base->gps_recovered_count) {
		(void) fprintf(stderr,
		    "%s: status mismatch node=%u state=%u reason=%u "
		    "engine=0x%x reset=%llu/%llu fault=%llu/%llu "
		    "wedged=%llu/%llu rec=%llu/%llu\n",
		    what, st.gps_node_type, st.gps_state, st.gps_reason,
		    st.gps_engine,
		    (u_longlong_t)st.gps_reset_count,
		    (u_longlong_t)base->gps_reset_count,
		    (u_longlong_t)st.gps_fault_count,
		    (u_longlong_t)base->gps_fault_count,
		    (u_longlong_t)st.gps_wedged_count,
		    (u_longlong_t)base->gps_wedged_count,
		    (u_longlong_t)st.gps_recovered_count,
		    (u_longlong_t)base->gps_recovered_count);
		return (-1);
	}
	return (0);
}

static int
check_bad_role_power(int fd, const char *what)
{
	gdi_ioc_role_power_t rp;

	(void) memset(&rp, 0, sizeof (rp));
	rp.grp_size = sizeof (rp);
	rp.grp_version = GDI_ROLE_POWER_VERSION;
	rp.grp_size = 0;
	if (expect_errno(ioctl(fd, GDI_IOC_ROLE_SUSPEND, &rp), EINVAL,
	    what) != 0)
		return (-1);
	rp.grp_size = sizeof (rp);
	rp.grp_version = 0;
	if (expect_errno(ioctl(fd, GDI_IOC_ROLE_RESUME, &rp), EINVAL,
	    what) != 0)
		return (-1);
	rp.grp_version = GDI_ROLE_POWER_VERSION;
	rp.grp_flags = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_ROLE_SUSPEND, &rp), EINVAL,
	    what) != 0)
		return (-1);
	rp.grp_flags = GDI_ROLE_POWER_FLAG_NONE;
	rp.grp_reserved0 = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_ROLE_RESUME, &rp), EINVAL,
	    what) != 0)
		return (-1);
	rp.grp_reserved0 = 0;
	rp.grp_reserved1 = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_ROLE_SUSPEND, &rp), EINVAL,
	    what) != 0)
		return (-1);
	return (0);
}

static int
select_display_cfg(int fd, display_cfg_t *cfg, const char *what)
{
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	const gdi_display_mode_desc_t *mode = NULL;
	uint32_t i;
	int connector = -1;
	int head = -1;
	int plane = -1;

	(void) memset(cfg, 0, sizeof (*cfg));
	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	if (expect_ok(gfx_display_topology(fd, &topo), what) != 0)
		return (-1);
	for (i = 0; i < topo.gdt_connector_count; i++) {
		if (topo.gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			connector = (int)topo.gdt_connectors[i].gdcd_id;
			break;
		}
	}
	if (connector < 0) {
		(void) fprintf(stderr, "%s: no connected connector\n", what);
		return (-1);
	}
	for (i = 0; i < topo.gdt_head_count; i++) {
		if (topo.gdt_heads[i].gdhd_connector_id ==
		    (uint32_t)connector) {
			head = (int)topo.gdt_heads[i].gdhd_id;
			break;
		}
	}
	if (head < 0) {
		(void) fprintf(stderr, "%s: no head for connector %d\n",
		    what, connector);
		return (-1);
	}
	for (i = 0; i < topo.gdt_plane_count; i++) {
		if ((topo.gdt_planes[i].gdpd_flags &
		    GDI_DISPLAY_PLANE_FLAG_PRIMARY) != 0 &&
		    (topo.gdt_planes[i].gdpd_head_mask &
		    (1U << head)) != 0) {
			plane = (int)topo.gdt_planes[i].gdpd_id;
			break;
		}
	}
	if (plane < 0) {
		(void) fprintf(stderr, "%s: no primary plane for head %d\n",
		    what, head);
		return (-1);
	}
	if (expect_ok(gfx_display_modes(fd, (uint32_t)connector, &modes),
	    what) != 0)
		return (-1);
	if (modes.gdm_count == 0) {
		(void) fprintf(stderr, "%s: no modes\n", what);
		return (-1);
	}
	for (i = 0; i < modes.gdm_count; i++) {
		if ((modes.gdm_modes[i].gdmd_flags &
		    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0) {
			mode = &modes.gdm_modes[i];
			break;
		}
	}
	if (mode == NULL)
		mode = &modes.gdm_modes[0];
	cfg->plane_id = (uint32_t)plane;
	cfg->head_id = (uint32_t)head;
	cfg->connector_id = (uint32_t)connector;
	cfg->mode_id = mode->gdmd_id;
	cfg->width = mode->gdmd_width;
	cfg->height = mode->gdmd_height;
	cfg->stride = (((uint64_t)cfg->width * 4ULL + 63ULL) & ~63ULL);
	cfg->bo_bytes = cfg->stride * (uint64_t)cfg->height;
	if (cfg->bo_bytes == 0) {
		(void) fprintf(stderr, "%s: invalid mode\n", what);
		return (-1);
	}
	return (0);
}

static void
set_plane(gdi_ioc_display_commit_t *c, const display_cfg_t *cfg,
    uint32_t handle)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c->gdc_plane_count = 1;
	c->gdc_planes[0].gdps_plane_id = cfg->plane_id;
	c->gdc_planes[0].gdps_head_id = cfg->head_id;
	c->gdc_planes[0].gdps_format = GDI_FORMAT_XRGB8888;
	c->gdc_planes[0].gdps_bo_handle = handle;
	c->gdc_planes[0].gdps_width = cfg->width;
	c->gdc_planes[0].gdps_height = cfg->height;
	c->gdc_planes[0].gdps_stride = cfg->stride;
	c->gdc_planes[0].gdps_offset = 0;
	c->gdc_planes[0].gdps_mode_id = cfg->mode_id;
	c->gdc_head_count = 1;
	c->gdc_heads[0].gdhs_head_id = cfg->head_id;
	c->gdc_heads[0].gdhs_connector_id = cfg->connector_id;
	c->gdc_heads[0].gdhs_mode_id = cfg->mode_id;
	c->gdc_heads[0].gdhs_bpc = 8;
	c->gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c->gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;
}

static void
drop_commit(int fd, uint32_t commit, uint32_t cfence, uint32_t rfence)
{
	if (commit != 0)
		(void) gfx_display_commit_destroy(fd, commit);
	if (cfence != 0)
		(void) gfx_sync_destroy(fd, cfence);
	if (rfence != 0)
		(void) gfx_sync_destroy(fd, rfence);
}

static int
commit_ok(int fd, const display_cfg_t *cfg, uint32_t bo_handle,
    uint32_t *commitp, uint32_t *cfencep, uint32_t *rfencep,
    const char *what)
{
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;

	set_plane(&c, cfg, bo_handle);
	if (expect_ok(gfx_display_commit(fd, &c), what) != 0)
		return (-1);
	if (expect_ok(gfx_sync_wait_one(fd, c.gdc_completion_fence_handle, 0,
	    ms(2000)), what) != 0 ||
	    expect_ok(gfx_display_commit_query(fd, c.gdc_handle, &cq),
	    what) != 0 || cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED) {
		drop_commit(fd, c.gdc_handle,
		    c.gdc_completion_fence_handle,
		    c.gdc_release_fence_handle);
		return (-1);
	}
	if (commitp != NULL)
		*commitp = c.gdc_handle;
	else
		(void) gfx_display_commit_destroy(fd, c.gdc_handle);
	if (cfencep != NULL)
		*cfencep = c.gdc_completion_fence_handle;
	else
		(void) gfx_sync_destroy(fd,
		    c.gdc_completion_fence_handle);
	if (rfencep != NULL)
		*rfencep = c.gdc_release_fence_handle;
	else
		(void) gfx_sync_destroy(fd, c.gdc_release_fence_handle);
	return (0);
}

static int
commit_fail_closed(int fd, const display_cfg_t *cfg, uint32_t bo_handle,
    const char *what)
{
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	int rv;

	set_plane(&c, cfg, bo_handle);
	errno = 0;
	rv = gfx_display_commit(fd, &c);
	if (rv != 0) {
		if (errno == EIO || errno == ENXIO)
			return (0);
		(void) fprintf(stderr, "%s: expected EIO, got %s\n", what,
		    strerror(errno));
		return (-1);
	}
	if (c.gdc_state != GDI_DISPLAY_STATE_ERROR) {
		(void) fprintf(stderr, "%s: state %u not ERROR\n", what,
		    c.gdc_state);
		drop_commit(fd, c.gdc_handle,
		    c.gdc_completion_fence_handle,
		    c.gdc_release_fence_handle);
		return (-1);
	}
	if (expect_errno(gfx_sync_wait_one(fd,
	    c.gdc_completion_fence_handle, 0, ms(1000)), EIO,
	    what) != 0 ||
	    expect_ok(gfx_display_commit_query(fd, c.gdc_handle, &cq),
	    what) != 0 || cq.gdcq_state != GDI_DISPLAY_STATE_ERROR) {
		drop_commit(fd, c.gdc_handle,
		    c.gdc_completion_fence_handle,
		    c.gdc_release_fence_handle);
		return (-1);
	}
	drop_commit(fd, c.gdc_handle, c.gdc_completion_fence_handle,
	    c.gdc_release_fence_handle);
	return (0);
}

static int
drain_events(int fd)
{
	gdi_ioc_display_event_read_t er;

	for (;;) {
		if (expect_ok(gfx_display_event_read(fd, &er),
		    "drain events") != 0)
			return (-1);
		if (er.ger_count == 0)
			return (0);
	}
}

static int
drain_events_until(int fd, uint32_t want, const char *what)
{
	gdi_ioc_display_event_read_t er;
	int i;
	uint32_t j;

	for (i = 0; i < 8; i++) {
		if (expect_ok(gfx_display_event_read(fd, &er), what) != 0)
			return (-1);
		for (j = 0; j < er.ger_count; j++) {
			if (er.ger_events[j].gde_type == want)
				return (0);
		}
		if (er.ger_count == 0)
			break;
	}
	(void) fprintf(stderr, "%s: event %u not observed\n", what, want);
	return (-1);
}

static int
job_ok(int fd, uint32_t bo_handle, const char *what)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = ++next_token;
	if (expect_ok(gfx_job_submit(fd, &js), what) != 0)
		return (-1);
	if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(2000)), what) != 0 ||
	    expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq), what) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "%s: job did not complete\n", what);
		goto out;
	}
	rc = 0;
out:
	if (js.gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, js.gjs_job_handle);
	if (js.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}

static int
job_rejected(int fd, uint32_t bo_handle, const char *what)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = ++next_token;
	if (expect_ok(gfx_job_submit(fd, &js), what) != 0)
		return (-1);
	if (js.gjs_state != GDI_JOB_STATE_ERROR ||
	    expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    ms(1000)), EIO, what) != 0 ||
	    expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq), what) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "%s: job not rejected\n", what);
		goto out;
	}
	rc = 0;
out:
	if (js.gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, js.gjs_job_handle);
	if (js.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}

static int
job_start_stuck(int fd, uint32_t bo_handle, gdi_ioc_job_submit_t *js,
    const char *what)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js->gjs_bo_handle = bo_handle;
	js->gjs_token = ++next_token;
	if (expect_ok(gfx_job_submit(fd, js), what) != 0)
		return (-1);
	if (js->gjs_job_handle == 0 || js->gjs_fence_handle == 0) {
		(void) fprintf(stderr, "%s: missing handles\n", what);
		return (-1);
	}
	return (0);
}

static int
job_finish_error(int fd, gdi_ioc_job_submit_t *js, const char *what)
{
	gdi_ioc_job_query_t jq;
	int rc = -1;

	if (expect_errno(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
	    ms(2000)), EIO, what) != 0 ||
	    expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq), what) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr, "%s: job not terminalized\n", what);
		goto out;
	}
	rc = 0;
out:
	if (js->gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, js->gjs_job_handle);
	if (js->gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, js->gjs_fence_handle);
	js->gjs_job_handle = 0;
	js->gjs_fence_handle = 0;
	return (rc);
}

static int
run_pair(const char *label, const char *display_path, const char *render_path,
    boolean_t expect_enotsup)
{
	gdi_ioc_provider_status_t bd, br;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_bo_create_t bo, rbo;
	display_cfg_t cfg;
	gdi_ioc_display_stats_t ds;
	gdi_ioc_job_submit_t stuck;
	uint32_t commit = 0, cfence = 0, rfence = 0;
	int d = -1, r = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&rbo, 0, sizeof (rbo));
	(void) memset(&stuck, 0, sizeof (stuck));
	d = open_node(display_path);
	r = open_node(render_path);
	if (d < 0 || r < 0)
		goto out;
	if (get_status(d, &bd, "display baseline") != 0 ||
	    get_status(r, &br, "render baseline") != 0 ||
	    bd.gps_node_type != GDI_NODE_DISPLAY ||
	    br.gps_node_type != GDI_NODE_RENDER ||
	    bd.gps_state != GDI_ROLE_STATE_ONLINE ||
	    br.gps_state != GDI_ROLE_STATE_ONLINE ||
	    bd.gps_reason != GDI_ROLE_REASON_NONE ||
	    br.gps_reason != GDI_ROLE_REASON_NONE)
		goto out;
	if (check_bad_role_power(d, "bad display role power") != 0 ||
	    check_bad_role_power(r, "bad render role power") != 0 ||
	    select_display_cfg(d, &cfg, "display config") != 0 ||
	    expect_ok(gfx_bo_create(r, 4096ULL, NULL, 0, &rbo),
	    "render BO") != 0)
		goto out;
	if (expect_ok(gfx_display_owner_acquire(d, 0, &owner),
	    "owner acquire") != 0 ||
	    expect_ok(gfx_bo_create(d, cfg.bo_bytes, NULL, 0, &bo),
	    "display BO") != 0)
		goto out;
	if (commit_ok(d, &cfg, bo.gbc_handle, &commit, &cfence, &rfence,
	    "initial display commit") != 0)
		goto out;
	(void) memset(&ds, 0, sizeof (ds));
	if (expect_ok(gfx_display_stats(d, &ds), "display stats") != 0 ||
	    ds.gdst_active_scanouts == 0)
		goto out;
	/* Drain owner/commit events so suspend/resume events are visible. */
	if (drain_events(d) != 0)
		goto out;

	/* Suspend display while render remains online. */
	if (expect_ok(gfx_role_suspend(d, 0), "suspend display") != 0 ||
	    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_SUSPENDED,
	    GDI_ROLE_REASON_SUSPEND, &bd, "display suspended") != 0 ||
	    check_state(r, GDI_NODE_RENDER, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, &br,
	    "render online after display suspend") != 0)
		goto out;
	if (expect_ok(gfx_sync_wait_one(d, rfence, 0, ms(1000)),
	    "scanout release on suspend") != 0)
		goto out;
	drop_commit(d, commit, cfence, rfence);
	commit = cfence = rfence = 0;
	(void) memset(&ds, 0, sizeof (ds));
	if (expect_ok(gfx_display_stats(d, &ds),
	    "display stats suspend") != 0 || ds.gdst_active_scanouts != 0)
		goto out;
	if (drain_events_until(d, GDI_DISPLAY_EVENT_SUSPEND,
	    "display suspend event") != 0 ||
	    commit_fail_closed(d, &cfg, bo.gbc_handle,
	    "display commit while suspended") != 0 ||
	    job_ok(r, rbo.gbc_handle,
	    "render job while display suspended") != 0)
		goto out;
	if (expect_enotsup) {
		if (expect_errno(gfx_role_suspend(r, 0), ENOTSUP,
		    "render suspend while display suspended") != 0 ||
		    check_state(r, GDI_NODE_RENDER, GDI_ROLE_STATE_ONLINE,
		    GDI_ROLE_REASON_NONE, &br,
		    "render stays online on ENOTSUP") != 0)
			goto out;
	}
	if (expect_ok(gfx_role_resume(d, 0), "resume display") != 0 ||
	    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, &bd, "display resumed") != 0 ||
	    drain_events_until(d, GDI_DISPLAY_EVENT_RESUME,
	    "display resume event") != 0 ||
	    commit_ok(d, &cfg, bo.gbc_handle, NULL, NULL, NULL,
	    "display commit after resume") != 0)
		goto out;

	/* Suspend accelerator while display remains online. */
	if (job_start_stuck(r, rbo.gbc_handle, &stuck, "stuck job start") != 0)
		goto out;
	if (expect_ok(gfx_role_suspend(r, 0), "suspend render") != 0 ||
	    check_state(r, GDI_NODE_RENDER, GDI_ROLE_STATE_SUSPENDED,
	    GDI_ROLE_REASON_SUSPEND, &br, "render suspended") != 0 ||
	    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, &bd,
	    "display online after render suspend") != 0)
		goto out;
	if (job_finish_error(r, &stuck, "stuck job on suspend") != 0 ||
	    commit_ok(d, &cfg, bo.gbc_handle, NULL, NULL, NULL,
	    "display commit while render suspended") != 0 ||
	    job_rejected(r, rbo.gbc_handle, "render job while suspended") != 0)
		goto out;
	if (expect_enotsup) {
		if (expect_errno(gfx_role_suspend(d, 0), ENOTSUP,
		    "display suspend while render suspended") != 0 ||
		    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
		    GDI_ROLE_REASON_NONE, &bd,
		    "display stays online on ENOTSUP") != 0)
			goto out;
	}
	if (expect_ok(gfx_role_resume(r, 0), "resume render") != 0 ||
	    check_state(r, GDI_NODE_RENDER, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, &br, "render resumed") != 0 ||
	    job_ok(r, rbo.gbc_handle, "render job after resume") != 0)
		goto out;

	/* Idempotence. */
	if (expect_ok(gfx_role_suspend(d, 0),
	    "suspend display twice") != 0 ||
	    expect_ok(gfx_role_suspend(d, 0),
	    "suspend display idempotent") != 0 ||
	    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_SUSPENDED,
	    GDI_ROLE_REASON_SUSPEND, &bd, "display still suspended") != 0 ||
	    expect_ok(gfx_role_resume(d, 0),
	    "resume display twice") != 0 ||
	    expect_ok(gfx_role_resume(d, 0),
	    "resume display idempotent") != 0 ||
	    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, &bd,
	    "display online after idempotence") != 0)
		goto out;

	if (!expect_enotsup) {
		if (expect_ok(gfx_role_suspend(d, 0),
		    "suspend display both") != 0 ||
		    expect_ok(gfx_role_suspend(r, 0),
		    "suspend render both") != 0 ||
		    check_state(d, GDI_NODE_DISPLAY,
		    GDI_ROLE_STATE_SUSPENDED, GDI_ROLE_REASON_SUSPEND, &bd,
		    "display both suspended") != 0 ||
		    check_state(r, GDI_NODE_RENDER,
		    GDI_ROLE_STATE_SUSPENDED, GDI_ROLE_REASON_SUSPEND, &br,
		    "render both suspended") != 0 ||
		    expect_ok(gfx_role_resume(r, 0),
		    "resume render both") != 0 ||
		    expect_ok(gfx_role_resume(d, 0),
		    "resume display both") != 0 ||
		    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
		    GDI_ROLE_REASON_NONE, &bd, "display both resumed") != 0 ||
		    check_state(r, GDI_NODE_RENDER, GDI_ROLE_STATE_ONLINE,
		    GDI_ROLE_REASON_NONE, &br, "render both resumed") != 0)
			goto out;
	}
	(void) printf("gate-h-suspend: ok %s display accel independent\n",
	    label);
	rc = EXIT_SUCCESS;
out:
	if (stuck.gjs_job_handle != 0 && r >= 0) {
		(void) gfx_job_cancel(r, stuck.gjs_job_handle);
		(void) gfx_job_destroy(r, stuck.gjs_job_handle);
	}
	if (stuck.gjs_fence_handle != 0 && r >= 0)
		(void) gfx_sync_destroy(r, stuck.gjs_fence_handle);
	if (r >= 0) {
		(void) gfx_role_resume(r, 0);
		(void) gfx_role_resume(r, 0);
	}
	if (d >= 0) {
		(void) gfx_role_resume(d, 0);
		(void) gfx_role_resume(d, 0);
	}
	if (commit != 0 || cfence != 0 || rfence != 0)
		drop_commit(d, commit, cfence, rfence);
	if (bo.gbc_handle != 0 && d >= 0)
		(void) gfx_bo_destroy(d, bo.gbc_handle);
	if (rbo.gbc_handle != 0 && r >= 0)
		(void) gfx_bo_destroy(r, rbo.gbc_handle);
	if (owner.gdo_present != 0 && d >= 0)
		(void) gfx_display_owner_release(d, &owner);
	if (r >= 0)
		(void) close(r);
	if (d >= 0)
		(void) close(d);
	return (rc);
}

static int
run_display_only(const char *label, const char *display_path)
{
	gdi_ioc_provider_status_t bd;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_bo_create_t bo;
	display_cfg_t cfg;
	gdi_ioc_display_stats_t ds;
	uint32_t commit = 0, cfence = 0, rfence = 0;
	int d = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	d = open_node(display_path);
	if (d < 0)
		goto out;
	if (get_status(d, &bd, "display-only baseline") != 0 ||
	    bd.gps_node_type != GDI_NODE_DISPLAY ||
	    bd.gps_state != GDI_ROLE_STATE_ONLINE ||
	    bd.gps_reason != GDI_ROLE_REASON_NONE ||
	    check_bad_role_power(d, "bad display-only role power") != 0 ||
	    select_display_cfg(d, &cfg, "display-only config") != 0 ||
	    expect_ok(gfx_display_owner_acquire(d, 0, &owner),
	    "owner acquire") != 0)
		goto out;
	if (expect_ok(gfx_bo_create(d, cfg.bo_bytes, NULL, 0, &bo),
	    "display-only BO") != 0 ||
	    commit_ok(d, &cfg, bo.gbc_handle, &commit, &cfence, &rfence,
	    "display-only initial commit") != 0)
		goto out;
	if (expect_ok(gfx_role_suspend(d, 0), "display-only suspend") != 0 ||
	    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_SUSPENDED,
	    GDI_ROLE_REASON_SUSPEND, &bd, "display-only suspended") != 0 ||
	    expect_ok(gfx_sync_wait_one(d, rfence, 0, ms(1000)),
	    "display-only scanout release") != 0)
		goto out;
	drop_commit(d, commit, cfence, rfence);
	commit = cfence = rfence = 0;
	(void) memset(&ds, 0, sizeof (ds));
	if (expect_ok(gfx_display_stats(d, &ds), "display-only stats") != 0 ||
	    ds.gdst_active_scanouts != 0 ||
	    commit_fail_closed(d, &cfg, bo.gbc_handle,
	    "display-only suspended commit") != 0 ||
	    expect_ok(gfx_role_resume(d, 0), "display-only resume") != 0 ||
	    check_state(d, GDI_NODE_DISPLAY, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, &bd, "display-only resumed") != 0 ||
	    commit_ok(d, &cfg, bo.gbc_handle, NULL, NULL, NULL,
	    "display-only commit after resume") != 0)
		goto out;
	(void) printf("gate-h-suspend: ok %s display independent\n", label);
	rc = EXIT_SUCCESS;
out:
	if (d >= 0)
		(void) gfx_role_resume(d, 0);
	if (commit != 0 || cfence != 0 || rfence != 0)
		drop_commit(d, commit, cfence, rfence);
	if (bo.gbc_handle != 0 && d >= 0)
		(void) gfx_bo_destroy(d, bo.gbc_handle);
	if (owner.gdo_present != 0 && d >= 0)
		(void) gfx_display_owner_release(d, &owner);
	if (d >= 0)
		(void) close(d);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *label;
	int rc = EXIT_FAILURE;

	if (argc < 2) {
		(void) fprintf(stderr,
		    "usage: gate_h_suspend vgfx [d r [d r]] | "
		    "igfx display render | igfx-display display\n");
		return (EXIT_FAILURE);
	}
	label = argv[1];
	if (strcmp(label, "vgfx") == 0) {
		const char *d0 = argc > 2 ? argv[2] : "/dev/gfx/display0";
		const char *r0 = argc > 3 ? argv[3] : "/dev/gfx/render0";

		if (run_pair("vgfx", d0, r0, B_FALSE) != 0)
			return (EXIT_FAILURE);
		if (argc > 5) {
			if (run_pair("vgfx-split", argv[4], argv[5],
			    B_FALSE) != 0)
				return (EXIT_FAILURE);
		}
		rc = EXIT_SUCCESS;
	} else if (strcmp(label, "igfx") == 0) {
		if (argc < 4) {
			(void) fprintf(stderr,
			    "igfx requires display render\n");
			return (EXIT_FAILURE);
		}
		rc = run_pair("igfx", argv[2], argv[3], B_TRUE);
	} else if (strcmp(label, "igfx-display") == 0) {
		if (argc < 3) {
			(void) fprintf(stderr,
			    "igfx-display requires display\n");
			return (EXIT_FAILURE);
		}
		rc = run_display_only("igfx-display", argv[2]);
	} else {
		(void) fprintf(stderr, "unknown label %s\n", label);
	}
	return (rc);
}
