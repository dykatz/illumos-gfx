/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx full display feature test: multi-plane topology, overlay and
 * cursor planes, scaling, rotation, alpha/z-order, extended formats, HDR/VRR
 * capability gating and rollback-safe commit/disable semantics.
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

#define	IGFX_FEAT_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	IGFX_FEAT_BO_BYTES	(16ULL * 1024ULL * 1024ULL)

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
init_commit(gdi_ioc_display_commit_t *c, uint32_t heads, uint32_t planes)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_VERSION;
	c->gdc_head_count = heads;
	c->gdc_plane_count = planes;
}

static void
set_head(gdi_ioc_display_commit_t *c, uint32_t head, uint32_t connector,
    uint32_t mode_id, uint32_t flags, uint32_t bpc, uint32_t color_space,
    uint32_t colorimetry, uint32_t transfer)
{
	gdi_display_head_state_t *h = &c->gdc_heads[0];

	h->gdhs_head_id = head;
	h->gdhs_connector_id = connector;
	h->gdhs_mode_id = mode_id;
	h->gdhs_flags = flags;
	h->gdhs_bpc = bpc;
	h->gdhs_color_space = color_space;
	h->gdhs_colorimetry = colorimetry;
	h->gdhs_transfer = transfer;
}

static void
set_plane(gdi_ioc_display_commit_t *c, uint32_t idx, uint32_t plane_id,
    uint32_t head_id, uint32_t format, uint32_t bo, uint32_t mode_id,
    uint32_t src_w, uint32_t src_h, uint32_t dst_x, uint32_t dst_y,
    uint32_t dst_w, uint32_t dst_h, uint64_t stride, uint64_t offset,
    uint32_t flags, uint32_t alpha, uint32_t zorder, uint32_t rotation,
    uint32_t bpc, uint32_t color_space, uint32_t colorimetry,
    uint32_t transfer)
{
	gdi_display_plane_state_t *p = &c->gdc_planes[idx];

	p->gdps_plane_id = plane_id;
	p->gdps_head_id = head_id;
	p->gdps_format = format;
	p->gdps_flags = flags;
	p->gdps_bo_handle = bo;
	p->gdps_mode_id = mode_id;
	p->gdps_width = src_w;
	p->gdps_height = src_h;
	p->gdps_dst_x = dst_x;
	p->gdps_dst_y = dst_y;
	p->gdps_dst_width = dst_w;
	p->gdps_dst_height = dst_h;
	p->gdps_stride = stride;
	p->gdps_offset = offset;
	p->gdps_alpha = alpha;
	p->gdps_zorder = zorder;
	p->gdps_rotation = rotation;
	p->gdps_bpc = bpc;
	p->gdps_color_space = color_space;
	p->gdps_colorimetry = colorimetry;
	p->gdps_transfer = transfer;
}

static int
query_fence(int fd, uint32_t fence, uint32_t expect, const char *what)
{
	gdi_ioc_sync_query_t sq;

	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gdi_sync_query(fd, fence, &sq), what) != 0)
		return (-1);
	if (sq.gsq_status != expect) {
		(void) fprintf(stderr, "%s: status %u expected %u\n", what,
		    sq.gsq_status, expect);
		return (-1);
	}
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t q;
	gdi_ioc_bo_create_t bo;
	uint32_t connector = 0;
	uint32_t primary = 0;
	uint32_t overlay = 0;
	uint32_t cursor = 0;
	uint32_t commit = 0, cfence = 0, rfence = 0;
	uint32_t i;
	int have = 0;
	int d = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));

	d = open(display_path, O_RDWR);
	if (d < 0) {
		(void) fprintf(stderr, "open %s: %s\n", display_path,
		    strerror(errno));
		goto out;
	}
	if (expect_ok(gdi_display_topology(d, &topo),
	    "igfx features topology") != 0)
		goto out;
	if (topo.gdt_connector_count == 0 ||
	    topo.gdt_plane_count != 3U * topo.gdt_connector_count ||
	    topo.gdt_head_count != topo.gdt_connector_count ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_SCALING) == 0 ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_ROTATION) == 0 ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_MULTI_PLANE) == 0 ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_CURSOR) == 0 ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_ALPHA_BLEND) == 0 ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_ZORDER) == 0 ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_10BIT) == 0 ||
	    (topo.gdt_flags & GDI_DISPLAY_CAP_COMPLEX_TOPOLOGY) == 0) {
		(void) fprintf(stderr, "igfx features topology mismatch\n");
		goto out;
	}
	for (i = 0; i < topo.gdt_connector_count; i++) {
		const gdi_display_connector_desc_t *cd =
		    &topo.gdt_connectors[i];
		const gdi_display_plane_desc_t *pd =
		    &topo.gdt_planes[i];

		if (cd->gdcd_status == GDI_DISPLAY_CONNECTOR_CONNECTED &&
		    cd->gdcd_type == GDI_DISPLAY_CONNECTOR_HDMI &&
		    !have) {
			connector = cd->gdcd_id;
			primary = pd->gdpd_id;
			have = 1;
		}
	}
	if (!have) {
		(void) fprintf(stderr, "no connected HDMI connector\n");
		goto out;
	}
	overlay = topo.gdt_connector_count + connector;
	cursor = 2U * topo.gdt_connector_count + connector;
	if (expect_ok(gdi_display_modes(d, connector, &modes),
	    "igfx features modes") != 0 || modes.gdm_count == 0)
		goto out;
	if (expect_ok(gdi_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "igfx features owner") != 0 ||
	    expect_ok(gdi_bo_create(d, IGFX_FEAT_BO_BYTES, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "igfx features BO") != 0)
		goto out;

	/* Unsupported format and invalid geometry must fail closed. */
	init_commit(&c, 1, 1);
	set_head(&c, connector, connector, modes.gdm_modes[0].gdmd_id, 0, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 0, primary, connector, GDI_FORMAT_XRGB16161616,
	    bo.gbc_handle, modes.gdm_modes[0].gdmd_id,
	    modes.gdm_modes[0].gdmd_width, modes.gdm_modes[0].gdmd_height,
	    0, 0, modes.gdm_modes[0].gdmd_width,
	    modes.gdm_modes[0].gdmd_height,
	    mode_stride(modes.gdm_modes[0].gdmd_width), 0,
	    GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(d, &c), ENOTSUP,
	    "igfx features unsupported format") != 0)
		goto out;

	init_commit(&c, 1, 2);
	set_head(&c, connector, connector, modes.gdm_modes[0].gdmd_id, 0, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 0, primary, connector, GDI_FORMAT_XRGB8888,
	    bo.gbc_handle, modes.gdm_modes[0].gdmd_id,
	    modes.gdm_modes[0].gdmd_width, modes.gdm_modes[0].gdmd_height,
	    0, 0, modes.gdm_modes[0].gdmd_width,
	    modes.gdm_modes[0].gdmd_height,
	    mode_stride(modes.gdm_modes[0].gdmd_width), 0,
	    GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 1, overlay, connector, GDI_FORMAT_ARGB8888,
	    bo.gbc_handle, modes.gdm_modes[0].gdmd_id, 16, 16, 0, 0, 512,
	    512, 64, 0x900000ULL, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(d, &c), ENOSPC,
	    "igfx features scaling limit") != 0)
		goto out;

	/* Validate extended format/color capability gating. */
	init_commit(&c, 1, 1);
	set_head(&c, connector, connector, modes.gdm_modes[0].gdmd_id, 0, 10,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 0, primary, connector, GDI_FORMAT_XRGB2101010,
	    bo.gbc_handle, modes.gdm_modes[0].gdmd_id,
	    modes.gdm_modes[0].gdmd_width, modes.gdm_modes[0].gdmd_height,
	    0, 0, modes.gdm_modes[0].gdmd_width,
	    modes.gdm_modes[0].gdmd_height,
	    mode_stride(modes.gdm_modes[0].gdmd_width), 0,
	    GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0, GDI_ROTATION_NONE, 10,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit(d, &c),
	    "igfx features 10-bit validate") != 0)
		goto out;

	if ((topo.gdt_flags & GDI_DISPLAY_CAP_VRR) == 0) {
		init_commit(&c, 1, 1);
		set_head(&c, connector, connector, modes.gdm_modes[0].gdmd_id,
		    GDI_DISPLAY_HEAD_FLAG_VRR, 8, GDI_COLOR_SPACE_RGB,
		    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
		c.gdc_heads[0].gdhs_vrr_min_hz = 48;
		c.gdc_heads[0].gdhs_vrr_max_hz = 120;
		set_plane(&c, 0, primary, connector, GDI_FORMAT_XRGB8888,
		    bo.gbc_handle, modes.gdm_modes[0].gdmd_id,
		    modes.gdm_modes[0].gdmd_width,
		    modes.gdm_modes[0].gdmd_height, 0, 0,
		    modes.gdm_modes[0].gdmd_width,
		    modes.gdm_modes[0].gdmd_height,
		    mode_stride(modes.gdm_modes[0].gdmd_width), 0,
		    GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0,
		    GDI_ROTATION_NONE, 8, GDI_COLOR_SPACE_RGB,
		    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
		c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
		if (expect_errno(gdi_display_commit(d, &c), ENOTSUP,
		    "igfx features VRR unsupported") != 0)
			goto out;
	}
	if ((topo.gdt_flags & GDI_DISPLAY_CAP_HDR_STATIC) == 0) {
		init_commit(&c, 1, 1);
		set_head(&c, connector, connector, modes.gdm_modes[0].gdmd_id,
		    GDI_DISPLAY_HEAD_FLAG_HDR, 10, GDI_COLOR_SPACE_RGB,
		    GDI_COLORIMETRY_BT2020, GDI_TRANSFER_PQ);
		c.gdc_heads[0].gdhs_hdr.gdhm_flags =
		    GDI_DISPLAY_HDR_FLAG_STATIC;
		c.gdc_heads[0].gdhs_hdr.gdhm_eotf = GDI_TRANSFER_PQ;
		c.gdc_heads[0].gdhs_hdr.gdhm_colorimetry =
		    GDI_COLORIMETRY_BT2020;
		set_plane(&c, 0, primary, connector,
		    GDI_FORMAT_XRGB2101010, bo.gbc_handle,
		    modes.gdm_modes[0].gdmd_id,
		    modes.gdm_modes[0].gdmd_width,
		    modes.gdm_modes[0].gdmd_height, 0, 0,
		    modes.gdm_modes[0].gdmd_width,
		    modes.gdm_modes[0].gdmd_height,
		    mode_stride(modes.gdm_modes[0].gdmd_width), 0,
		    GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0,
		    GDI_ROTATION_NONE, 10, GDI_COLOR_SPACE_RGB,
		    GDI_COLORIMETRY_BT2020, GDI_TRANSFER_PQ);
		c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
		if (expect_errno(gdi_display_commit(d, &c), ENOTSUP,
		    "igfx features HDR unsupported") != 0)
			goto out;
	}

	/* Multi-plane commit: primary + scaled/alpha overlay + cursor. */
	init_commit(&c, 1, 3);
	set_head(&c, connector, connector, modes.gdm_modes[0].gdmd_id, 0, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 0, primary, connector, GDI_FORMAT_XRGB8888,
	    bo.gbc_handle, modes.gdm_modes[0].gdmd_id,
	    modes.gdm_modes[0].gdmd_width, modes.gdm_modes[0].gdmd_height,
	    0, 0, modes.gdm_modes[0].gdmd_width,
	    modes.gdm_modes[0].gdmd_height,
	    mode_stride(modes.gdm_modes[0].gdmd_width), 0,
	    GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 1, overlay, connector, GDI_FORMAT_ARGB8888,
	    bo.gbc_handle, modes.gdm_modes[0].gdmd_id, 128, 128, 32, 32,
	    256, 256, 512, 0x900000ULL, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 2, cursor, connector, GDI_FORMAT_ARGB8888,
	    bo.gbc_handle, modes.gdm_modes[0].gdmd_id, 64, 64, 100, 100,
	    64, 64, 256, 0x910000ULL, GDI_DISPLAY_PLANE_FLAG_CURSOR,
	    255, 2, GDI_ROTATION_NONE, 8, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	if (expect_ok(gdi_display_commit(d, &c),
	    "igfx features multi-plane commit") != 0)
		goto out;
	commit = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(d, cfence, 0,
	    IGFX_FEAT_TIMEOUT_NS), "igfx features completion") != 0 ||
	    expect_ok(gdi_display_commit_query(d, commit, &q),
	    "igfx features query") != 0 ||
	    q.gdcq_state != GDI_DISPLAY_STATE_COMPLETED ||
	    q.gdcq_plane_count != 3 || q.gdcq_head_count != 1 ||
	    expect_ok(gdi_display_owner_query(d, &owner),
	    "igfx features owner query") != 0 ||
	    owner.gdo_active_scanouts != 3 ||
	    query_fence(d, rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "igfx features active release") != 0 ||
	    expect_ok(gdi_display_disable(d), "igfx features disable") != 0 ||
	    query_fence(d, rfence, GDI_SYNC_STATUS_SIGNALED,
	    "igfx features disabled release") != 0)
		goto out;

	(void) printf("gate-f-igfx-display-features: ok planes=%u "
	    "commit=%ux%u\n", topo.gdt_plane_count,
	    modes.gdm_modes[0].gdmd_width, modes.gdm_modes[0].gdmd_height);
	rc = EXIT_SUCCESS;

out:
	if (d >= 0) {
		(void) gdi_display_disable(d);
		if (owner.gdo_caller_owner)
			(void) gdi_display_owner_release(d, &owner);
	}
	if (commit != 0)
		(void) gdi_display_commit_destroy(d, commit);
	if (cfence != 0)
		(void) gdi_sync_destroy(d, cfence);
	if (rfence != 0)
		(void) gdi_sync_destroy(d, rfence);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(d, bo.gbc_handle);
	if (d >= 0)
		(void) close(d);
	return (rc);
}
