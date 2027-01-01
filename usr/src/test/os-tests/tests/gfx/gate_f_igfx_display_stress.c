/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx display lifecycle stress: repeated modeset/disable cycles,
 * power-off/on and reset transitions, lease-mediated ownership handoff with
 * active scanout, owner close with active scanout, event queue overflow and
 * recovery, and display statistics/observability counters.
 *
 * Requires igfx attached with bringup_display=1 on the Kaby Lake HDMIB/DDI B
 * path.  Visual panel/console observation remains a separate manual check.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

#define	IGFX_STRESS_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	IGFX_STRESS_CYCLES	4U
#define	IGFX_STRESS_EVENT_LOOPS	20U

typedef struct stress_handles {
	uint32_t commit;
	uint32_t cfence;
	uint32_t rfence;
} stress_handles_t;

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

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static void
set_plane(gdi_ioc_display_commit_t *c, uint32_t selected,
    uint32_t bo_handle, const gdi_display_mode_desc_t *mode)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c->gdc_plane_count = 1;
	c->gdc_planes[0].gdps_plane_id = selected;
	c->gdc_planes[0].gdps_head_id = selected;
	c->gdc_planes[0].gdps_format = GDI_FORMAT_XRGB8888;
	c->gdc_planes[0].gdps_bo_handle = bo_handle;
	c->gdc_planes[0].gdps_width = mode->gdmd_width;
	c->gdc_planes[0].gdps_height = mode->gdmd_height;
	c->gdc_planes[0].gdps_mode_id = mode->gdmd_id;
	c->gdc_planes[0].gdps_stride = mode_stride(mode->gdmd_width);
	c->gdc_planes[0].gdps_offset = 0;
	c->gdc_head_count = 1;
	c->gdc_heads[0].gdhs_head_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_connector_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_mode_id = c->gdc_planes[0].gdps_mode_id;
	c->gdc_heads[0].gdhs_bpc = 8;
	c->gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c->gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;

}

static int
query_fence(int fd, uint32_t fence, uint32_t expect, const char *what)
{
	gdi_ioc_sync_query_t sq;

	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gfx_sync_query(fd, fence, &sq), what) != 0)
		return (-1);
	if (sq.gsq_status != expect) {
		(void) fprintf(stderr, "%s: status %u, expected %u\n",
		    what, sq.gsq_status, expect);
		return (-1);
	}
	return (0);
}

static int
commit_mode(int display, uint32_t selected, uint32_t bo_handle,
    const gdi_display_mode_desc_t *mode, stress_handles_t *h)
{
	gdi_ioc_display_commit_t cm;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_owner_t owner;

	set_plane(&cm, selected, bo_handle, mode);
	if (expect_ok(gfx_display_commit(display, &cm),
	    "stress commit") != 0)
		return (-1);
	h->commit = cm.gdc_handle;
	h->cfence = cm.gdc_completion_fence_handle;
	h->rfence = cm.gdc_release_fence_handle;
	if (expect_ok(gfx_sync_wait_one(display, h->cfence, 0,
	    IGFX_STRESS_TIMEOUT_NS), "stress completion") != 0)
		return (-1);
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gfx_display_commit_query(display, h->commit, &cq),
	    "stress commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED) {
		(void) fprintf(stderr, "stress commit state mismatch\n");
		return (-1);
	}
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gfx_display_owner_query(display, &owner),
	    "stress owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "stress active scanout mismatch\n");
		return (-1);
	}
	return (query_fence(display, h->rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "stress active release fence"));
}

static void
destroy_handles(int display, stress_handles_t *h)
{
	if (h->commit != 0)
		(void) gfx_display_commit_destroy(display, h->commit);
	if (h->cfence != 0)
		(void) gfx_sync_destroy(display, h->cfence);
	if (h->rfence != 0)
		(void) gfx_sync_destroy(display, h->rfence);
	(void) memset(h, 0, sizeof (*h));
}

static int
import_bo(int dst, int src, uint32_t src_handle, uint32_t *dst_handle)
{
	uint32_t oid, rights;
	int fd;

	if (gfx_bo_export(src, src_handle, GDI_EXPORT_BO_RIGHTS, &oid,
	    &fd) != 0)
		return (-1);
	if (gfx_bo_import(dst, 0, fd, &oid, &rights, dst_handle) != 0) {
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	return (0);
}

static int
event_read_all(int fd, uint32_t *total, uint32_t *dropped, uint64_t *last_seq)
{
	gdi_ioc_display_event_read_t er;
	uint32_t i;

	*total = 0;
	*dropped = 0;
	*last_seq = 0;
	for (;;) {
		if (gfx_display_event_read(fd, &er) != 0)
			return (-1);
		if (er.ger_count == 0) {
			*dropped += er.ger_dropped;
			break;
		}
		*dropped += er.ger_dropped;
		for (i = 0; i < er.ger_count; i++) {
			if (er.ger_events[i].gde_size !=
			    sizeof (gdi_display_event_t) ||
			    er.ger_events[i].gde_version !=
			    GDI_DISPLAY_EVENT_VERSION) {
				(void) fprintf(stderr, "malformed event\n");
				return (-1);
			}
			if (er.ger_events[i].gde_sequence <= *last_seq) {
				(void) fprintf(stderr,
				    "non-monotonic event sequence\n");
				return (-1);
			}
			*last_seq = er.ger_events[i].gde_sequence;
			(*total)++;
		}
	}
	return (0);
}

static int
run_modeset_cycle(int display, uint32_t selected, uint32_t bo_handle,
    const gdi_display_mode_desc_t *mode)
{
	stress_handles_t h;

	(void) memset(&h, 0, sizeof (h));
	if (commit_mode(display, selected, bo_handle, mode, &h) != 0) {
		destroy_handles(display, &h);
		return (-1);
	}
	if (expect_ok(gfx_display_disable(display), "stress disable") != 0 ||
	    query_fence(display, h.rfence, GDI_SYNC_STATUS_SIGNALED,
	    "stress disable release") != 0) {
		destroy_handles(display, &h);
		return (-1);
	}
	destroy_handles(display, &h);
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_commit_t cm;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_stats_t st;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_display_lease_t lease;
	gdi_ioc_display_lease_t lq;
	const gdi_display_mode_desc_t *first;
	const gdi_display_mode_desc_t *second;
	stress_handles_t h;
	uint32_t lease_b = 0;
	uint32_t bo_b = 0, bo_c = 0, bo_c2 = 0;
	uint32_t lease_handle = 0;
	uint32_t total, dropped;
	uint64_t last_seq, base_seq;
	uint64_t max_bytes = 0;
	uint32_t selected = 0;
	uint32_t i;
	int d = -1, b = -1, c = -1, c2 = -1;
	int lease_fd = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&lease, 0, sizeof (lease));
	(void) memset(&lq, 0, sizeof (lq));
	(void) memset(&h, 0, sizeof (h));

	d = open(display_path, O_RDWR);
	b = open(display_path, O_RDWR);
	if (d < 0 || b < 0) {
		(void) fprintf(stderr, "open %s: %s\n", display_path,
		    strerror(errno));
		goto out;
	}
	if (expect_ok(gfx_display_topology(d, &topo),
	    "stress topology") != 0)
		goto out;
	for (i = 0; i < topo.gdt_connector_count; i++) {
		if (topo.gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			selected = topo.gdt_connectors[i].gdcd_id;
			break;
		}
	}
	if (i == topo.gdt_connector_count) {
		(void) fprintf(stderr, "no connected display connector\n");
		goto out;
	}
	if (expect_ok(gfx_display_modes(d, selected, &modes),
	    "stress modes") != 0)
		goto out;
	if (modes.gdm_count == 0) {
		(void) fprintf(stderr, "no display modes\n");
		goto out;
	}
	first = &modes.gdm_modes[0];
	second = first;
	for (i = 0; i < modes.gdm_count; i++) {
		uint64_t bytes = mode_stride(modes.gdm_modes[i].gdmd_width) *
		    modes.gdm_modes[i].gdmd_height;

		if (bytes > max_bytes)
			max_bytes = bytes;
		if ((modes.gdm_modes[i].gdmd_flags &
		    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0)
			first = &modes.gdm_modes[i];
	}
	if (modes.gdm_count > 1)
		second = &modes.gdm_modes[first->gdmd_id == 0 ? 1 : 0];
	max_bytes = ((max_bytes + 4095ULL) & ~4095ULL) + 4096ULL;
	if (expect_ok(gfx_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "stress owner acquire") !=
	    0 ||
	    expect_ok(gfx_bo_create(d, max_bytes, "", GDI_EXPORT_BO_RIGHTS,
	    &bo), "stress BO create") != 0)
		goto out;

	/*
	 * Restricted-scope rejection: unsupported formats, scaling/timing
	 * mismatches and non-selected connectors must fail closed.
	 */
	set_plane(&cm, selected, bo.gbc_handle, first);
	cm.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	cm.gdc_planes[0].gdps_format = GDI_FORMAT_XRGB16161616;
	if (expect_errno(gfx_display_commit(d, &cm), ENOTSUP,
	    "stress unsupported format") != 0)
		goto out;
	set_plane(&cm, selected, bo.gbc_handle, first);
	cm.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	cm.gdc_planes[0].gdps_width = first->gdmd_width - 1;
	if (expect_errno(gfx_display_commit(d, &cm), ENOSPC,
	    "stress scaling/mode mismatch") != 0)
		goto out;
	if (topo.gdt_connector_count > 1) {
		set_plane(&cm, (selected + 1) % topo.gdt_connector_count,
		    bo.gbc_handle, first);
		cm.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
		if (expect_errno(gfx_display_commit(d, &cm), ENXIO,
		    "stress non-selected connector") != 0)
			goto out;
	}

	/* Controlled commit failure increments the failed counter. */
	set_plane(&cm, selected, bo.gbc_handle, first);
	cm.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL;
	if (expect_ok(gfx_display_commit(d, &cm), "stress fail commit") != 0)
		goto out;
	h.commit = cm.gdc_handle;
	h.cfence = cm.gdc_completion_fence_handle;
	h.rfence = cm.gdc_release_fence_handle;
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_errno(gfx_sync_wait_one(d, h.cfence, 0,
	    IGFX_STRESS_TIMEOUT_NS), EIO, "stress fail completion") != 0 ||
	    expect_ok(gfx_display_commit_query(d, h.commit, &cq),
	    "stress fail query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_ERROR) {
		destroy_handles(d, &h);
		goto out;
	}
	destroy_handles(d, &h);

	/* Repeated modeset/disable, power and reset cycles. */
	for (i = 0; i < IGFX_STRESS_CYCLES; i++) {
		const gdi_display_mode_desc_t *m =
		    (i & 1) != 0 ? second : first;

		if (run_modeset_cycle(d, selected, bo.gbc_handle, m) != 0)
			goto out;
		if (expect_ok(gfx_display_set_power(d,
		    GDI_DISPLAY_POWER_OFF), "stress power off") != 0 ||
		    expect_ok(gfx_display_set_power(d,
		    GDI_DISPLAY_POWER_ON), "stress power on") != 0)
			goto out;
		set_plane(&cm, selected, bo.gbc_handle, m);
		if (expect_ok(gfx_display_commit(d, &cm),
		    "stress power-on commit") != 0)
			goto out;
		h.commit = cm.gdc_handle;
		h.cfence = cm.gdc_completion_fence_handle;
		h.rfence = cm.gdc_release_fence_handle;
		if (expect_ok(gfx_sync_wait_one(d, h.cfence, 0,
		    IGFX_STRESS_TIMEOUT_NS), "stress power-on wait") != 0 ||
		    expect_ok(gfx_display_reset(d,
		    GDI_DISPLAY_RESET_FLAG_NONE), "stress reset") != 0 ||
		    query_fence(d, h.rfence, GDI_SYNC_STATUS_SIGNALED,
		    "stress reset release") != 0 ||
		    gfx_display_owner_query(d, &owner) != 0 ||
		    owner.gdo_active_scanouts != 0) {
			destroy_handles(d, &h);
			goto out;
		}
		destroy_handles(d, &h);
	}

	/* Lease handoff with active scanout, then creator revocation. */
	if (import_bo(b, d, bo.gbc_handle, &bo_b) != 0 ||
	    expect_ok(gfx_display_lease_create(d, 0, &lease),
	    "stress lease create") != 0 ||
	    expect_ok(gfx_display_lease_export(d, lease.gdl_handle,
	    GDI_EXPORT_LEASE_RIGHTS, &lq.gdl_object_id, &lease_fd),
	    "stress lease export") != 0 ||
	    expect_ok(gfx_display_lease_import(b, GDI_EXPORT_LEASE_RIGHTS,
	    lease_fd, &lq.gdl_object_id, &lq.gdl_reserved0, &lease_b),
	    "stress lease import") != 0)
		goto out;
	lease_handle = lease.gdl_handle;
	(void) close(lease_fd);
	lease_fd = -1;
	if (expect_ok(gfx_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease_b, &owner),
	    "stress lease owner") != 0 ||
	    commit_mode(b, selected, bo_b, first, &h) != 0 ||
	    expect_ok(gfx_display_lease_revoke(d, lease.gdl_handle, &lq),
	    "stress lease revoke") != 0 ||
	    query_fence(b, h.rfence, GDI_SYNC_STATUS_SIGNALED,
	    "stress lease release") != 0 ||
	    gfx_display_owner_query(b, &owner) != 0 ||
	    owner.gdo_present != 0 || owner.gdo_active_scanouts != 0) {
		destroy_handles(b, &h);
		goto out;
	}
	destroy_handles(b, &h);
	if (expect_ok(gfx_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner),
	    "stress reacquire after lease") != 0)
		goto out;

	/* Owner close with active scanout releases ownership and scanout. */
	c = open(display_path, O_RDWR);
	if (c < 0 || import_bo(c, d, bo.gbc_handle, &bo_c) != 0 ||
	    expect_ok(gfx_display_owner_acquire(c,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner),
	    "stress close owner acquire") != 0 ||
	    commit_mode(c, selected, bo_c, first, &h) != 0)
		goto out;
	(void) close(c);
	c = -1;
	bo_c = 0;
	c2 = open(display_path, O_RDWR);
	if (c2 < 0 || import_bo(c2, d, bo.gbc_handle, &bo_c2) != 0 ||
	    expect_ok(gfx_display_owner_acquire(c2,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner),
	    "stress close reacquire") != 0 ||
	    gfx_display_owner_query(c2, &owner) != 0 ||
	    owner.gdo_active_scanouts != 0 ||
	    commit_mode(c2, selected, bo_c2, first, &h) != 0 ||
	    expect_ok(gfx_display_disable(c2), "stress close disable") != 0 ||
	    query_fence(c2, h.rfence, GDI_SYNC_STATUS_SIGNALED,
	    "stress close release") != 0) {
		destroy_handles(c2 >= 0 ? c2 : c, &h);
		goto out;
	}
	destroy_handles(c2, &h);
	if (expect_ok(gfx_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner),
	    "stress owner return") != 0)
		goto out;

	/* Event queue overflow and recovery. */
	if (event_read_all(d, &total, &dropped, &last_seq) != 0)
		goto out;
	base_seq = last_seq;
	for (i = 0; i < IGFX_STRESS_EVENT_LOOPS; i++) {
		if (expect_ok(gfx_display_owner_release(d, &owner),
		    "stress event release") != 0 ||
		    expect_ok(gfx_display_owner_acquire(d,
		    GDI_DISPLAY_OWNER_FLAG_NONE, &owner),
		    "stress event acquire") != 0)
			goto out;
	}
	if (event_read_all(b, &total, &dropped, &last_seq) != 0 ||
	    total != GDI_DISPLAY_EVENT_QUEUE_MAX || dropped == 0 ||
	    last_seq == 0) {
		(void) fprintf(stderr,
		    "stress event overflow mismatch total=%u dropped=%u\n",
		    total, dropped);
		goto out;
	}
	if (event_read_all(d, &total, &dropped, &last_seq) != 0)
		goto out;
	base_seq = last_seq;
	if (run_modeset_cycle(d, selected, bo.gbc_handle, first) != 0 ||
	    event_read_all(d, &total, &dropped, &last_seq) != 0 ||
	    total == 0 || last_seq <= base_seq) {
		(void) fprintf(stderr, "stress event recovery failed\n");
		goto out;
	}

	/* Display statistics and observability counters. */
	if (expect_ok(gfx_display_stats(d, &st), "stress stats") != 0 ||
	    st.gdst_size != sizeof (st) ||
	    st.gdst_version != GDI_DISPLAY_STATS_VERSION ||
	    st.gdst_topology_generation == 0 ||
	    st.gdst_owner_present != 1 || st.gdst_powered != 1 ||
	    st.gdst_active_scanouts != 0 || st.gdst_commits_pending != 0 ||
	    st.gdst_commits_active != 0 || st.gdst_reset_count < 1 ||
	    st.gdst_power_off_count < IGFX_STRESS_CYCLES ||
	    st.gdst_commits_created < IGFX_STRESS_CYCLES * 3 ||
	    st.gdst_commits_completed < IGFX_STRESS_CYCLES * 2 ||
	    st.gdst_commits_failed < 1 ||
	    st.gdst_leases_revoked < 1 ||
	    st.gdst_events_dropped == 0 ||
	    st.gdst_event_queue_peak != GDI_DISPLAY_EVENT_QUEUE_MAX) {
		(void) fprintf(stderr,
		    "stress stats mismatch owner=%u powered=%u active=%u "
		    "created=%llu completed=%llu failed=%llu resets=%u "
		    "poweroffs=%llu leases=%llu dropped=%llu peak=%u\n",
		    st.gdst_owner_present, st.gdst_powered,
		    st.gdst_active_scanouts,
		    (unsigned long long)st.gdst_commits_created,
		    (unsigned long long)st.gdst_commits_completed,
		    (unsigned long long)st.gdst_commits_failed,
		    st.gdst_reset_count,
		    (unsigned long long)st.gdst_power_off_count,
		    (unsigned long long)st.gdst_leases_revoked,
		    (unsigned long long)st.gdst_events_dropped,
		    st.gdst_event_queue_peak);
		goto out;
	}

	(void) printf("gate-f-igfx-display-stress: ok cycles=%u "
	    "commits=%llu resets=%u events_dropped=%llu\n",
	    IGFX_STRESS_CYCLES,
	    (unsigned long long)st.gdst_commits_created,
	    st.gdst_reset_count,
	    (unsigned long long)st.gdst_events_dropped);
	rc = EXIT_SUCCESS;

out:
	if (lease_fd >= 0)
		(void) close(lease_fd);
	if (d >= 0)
		(void) gfx_display_disable(d);
	if (b >= 0)
		(void) gfx_display_disable(b);
	if (c2 >= 0)
		(void) gfx_display_disable(c2);
	if (c >= 0)
		(void) gfx_display_disable(c);
	if (bo_c2 != 0 && c2 >= 0)
		(void) gfx_bo_destroy(c2, bo_c2);
	if (bo_c != 0 && c >= 0)
		(void) gfx_bo_destroy(c, bo_c);
	if (bo_b != 0 && b >= 0)
		(void) gfx_bo_destroy(b, bo_b);
	if (bo.gbc_handle != 0 && d >= 0)
		(void) gfx_bo_destroy(d, bo.gbc_handle);
	if (lease_handle != 0 && d >= 0)
		(void) gfx_display_lease_destroy(d, lease_handle);
	if (lease_b != 0 && b >= 0)
		(void) gfx_display_lease_destroy(b, lease_b);
	if (d >= 0)
		(void) close(d);
	if (b >= 0)
		(void) close(b);
	if (c >= 0)
		(void) close(c);
	if (c2 >= 0)
		(void) close(c2);
	return (rc);
}
