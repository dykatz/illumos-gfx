/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate E full display contract v2: capability-driven topology, batched mode
 * queries, atomic multi-plane/multi-head commits, scaling/rotation/alpha/
 * z-order, extended formats, HDR/VRR properties, validation negative cases
 * and release-fence semantics.  Uses the synthetic vgfx provider.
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

#define	V2_TIMEOUT_NS	(2ULL * 1000000000ULL)
#define	V2_BO_BYTES	(10ULL * 1024ULL * 1024ULL)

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

static void
init_commit(gdi_ioc_display_commit_v2_t *c, uint32_t heads, uint32_t planes)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc2_size = sizeof (*c);
	c->gdc2_version = GDI_DISPLAY_V2_VERSION;
	c->gdc2_head_count = heads;
	c->gdc2_plane_count = planes;
}

static void
set_head(gdi_ioc_display_commit_v2_t *c, uint32_t i, uint32_t head_id,
    uint32_t connector_id, uint32_t mode_id, uint32_t flags,
    uint32_t color_space, uint32_t colorimetry, uint32_t transfer,
    uint32_t bpc, uint32_t vrr_min, uint32_t vrr_max)
{
	gdi_display_head_v2_state_t *h = &c->gdc2_heads[i];

	h->gdhs2_head_id = head_id;
	h->gdhs2_connector_id = connector_id;
	h->gdhs2_mode_id = mode_id;
	h->gdhs2_flags = flags;
	h->gdhs2_color_space = color_space;
	h->gdhs2_colorimetry = colorimetry;
	h->gdhs2_transfer = transfer;
	h->gdhs2_bpc = bpc;
	h->gdhs2_vrr_min_hz = vrr_min;
	h->gdhs2_vrr_max_hz = vrr_max;
}

static void
set_hdr(gdi_display_head_v2_state_t *h)
{
	h->gdhs2_hdr.gdhm_flags = GDI_DISPLAY_HDR_FLAG_STATIC;
	h->gdhs2_hdr.gdhm_eotf = GDI_TRANSFER_PQ;
	h->gdhs2_hdr.gdhm_colorimetry = GDI_COLORIMETRY_BT2020;
	h->gdhs2_hdr.gdhm_max_cll = 1000;
	h->gdhs2_hdr.gdhm_max_fall = 400;
	h->gdhs2_hdr.gdhm_mastering_max_luminance = 10000000;
	h->gdhs2_hdr.gdhm_mastering_min_luminance = 50;
	h->gdhs2_hdr.gdhm_primaries_x[0] = 34000;
	h->gdhs2_hdr.gdhm_primaries_y[0] = 16000;
	h->gdhs2_hdr.gdhm_primaries_x[1] = 13250;
	h->gdhs2_hdr.gdhm_primaries_y[1] = 34500;
	h->gdhs2_hdr.gdhm_primaries_x[2] = 7500;
	h->gdhs2_hdr.gdhm_primaries_y[2] = 3000;
	h->gdhs2_hdr.gdhm_white_x = 15635;
	h->gdhs2_hdr.gdhm_white_y = 16450;
}

static void
set_plane(gdi_ioc_display_commit_v2_t *c, uint32_t i, uint32_t plane_id,
    uint32_t head_id, uint32_t format, uint32_t bo_handle,
    uint32_t mode_id, uint32_t src_w, uint32_t src_h, uint32_t dst_w,
    uint32_t dst_h, uint64_t stride, uint32_t flags, uint32_t alpha,
    uint32_t zorder, uint32_t rotation, uint32_t bpc,
    uint32_t color_space, uint32_t colorimetry, uint32_t transfer)
{
	gdi_display_plane_v2_state_t *p = &c->gdc2_planes[i];

	p->gdps2_plane_id = plane_id;
	p->gdps2_head_id = head_id;
	p->gdps2_format = format;
	p->gdps2_flags = flags;
	p->gdps2_bo_handle = bo_handle;
	p->gdps2_mode_id = mode_id;
	p->gdps2_src_width = src_w;
	p->gdps2_src_height = src_h;
	p->gdps2_dst_width = dst_w;
	p->gdps2_dst_height = dst_h;
	p->gdps2_stride = stride;
	p->gdps2_offset = 0;
	p->gdps2_alpha = alpha;
	p->gdps2_zorder = zorder;
	p->gdps2_rotation = rotation;
	p->gdps2_bpc = bpc;
	p->gdps2_color_space = color_space;
	p->gdps2_colorimetry = colorimetry;
	p->gdps2_transfer = transfer;
}

typedef struct v2_handles {
	uint32_t commit;
	uint32_t cfence;
	uint32_t rfence;
} v2_handles_t;

static void
destroy_handles(int fd, v2_handles_t *h)
{
	if (h->commit != 0)
		(void) gdi_display_commit_destroy(fd, h->commit);
	if (h->cfence != 0)
		(void) gdi_sync_destroy(fd, h->cfence);
	if (h->rfence != 0)
		(void) gdi_sync_destroy(fd, h->rfence);
	(void) memset(h, 0, sizeof (*h));
}

static int
commit_and_wait(int fd, gdi_ioc_display_commit_v2_t *c, v2_handles_t *h,
    const char *what)
{
	gdi_ioc_display_commit_query_v2_t q;

	(void) memset(h, 0, sizeof (*h));
	if (expect_ok(gdi_display_commit_v2(fd, c), what) != 0)
		return (-1);
	h->commit = c->gdc2_handle;
	h->cfence = c->gdc2_completion_fence_handle;
	h->rfence = c->gdc2_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(fd, h->cfence, 0, V2_TIMEOUT_NS),
	    "v2 completion") != 0)
		return (-1);
	(void) memset(&q, 0, sizeof (q));
	if (expect_ok(gdi_display_commit_query_v2(fd, h->commit, &q),
	    "v2 query") != 0 || q.gdcq2_state != GDI_DISPLAY_STATE_COMPLETED)
		return (-1);
	return (query_fence(fd, h->rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "v2 active release fence"));
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_display_topology_v2_t topo;
	gdi_ioc_display_modes_v2_t modes;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_v2_t c;
	gdi_ioc_display_commit_query_v2_t q;
	gdi_ioc_bo_create_t bo;
	v2_handles_t a, b, hc, hd;
	uint32_t i;
	uint32_t m;
	int d = -1, r = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&a, 0, sizeof (a));
	(void) memset(&b, 0, sizeof (b));
	(void) memset(&hc, 0, sizeof (hc));
	(void) memset(&hd, 0, sizeof (hd));

	d = open_node(display_path);
	r = open_node(render_path);
	if (d < 0 || r < 0)
		goto out;

	/* Wrong-node rejection and malformed header validation. */
	init_commit(&c, 1, 1);
	if (expect_errno(gdi_display_topology_v2(r, &topo), ENOTTY,
	    "render topology v2") != 0 ||
	    expect_errno(gdi_display_modes_v2(r, 0, 0, 1, &modes), ENOTTY,
	    "render modes v2") != 0 ||
	    expect_errno(gdi_display_commit_v2(r, &c), ENOTTY,
	    "render commit v2") != 0 ||
	    expect_errno(gdi_display_commit_query_v2(r, 1, &q), ENOTTY,
	    "render commit query v2") != 0)
		goto out;
	(void) memset(&topo, 0, sizeof (topo));
	topo.gdt2_size = sizeof (topo);
	topo.gdt2_version = GDI_DISPLAY_V2_VERSION;
	topo.gdt2_reserved0 = 1;
	if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_TOPOLOGY_V2, &topo),
	    EINVAL, "topology v2 reserved") != 0)
		goto out;
	(void) memset(&modes, 0, sizeof (modes));
	modes.gdm2_size = sizeof (modes);
	modes.gdm2_version = 0;
	modes.gdm2_count = 1;
	if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_MODES_V2, &modes),
	    EINVAL, "modes v2 version") != 0)
		goto out;

	if (expect_ok(gdi_display_topology_v2(d, &topo),
	    "display topology v2") != 0)
		goto out;
	if (topo.gdt2_connector_count != 2 ||
	    topo.gdt2_encoder_count != 2 || topo.gdt2_head_count != 2 ||
	    topo.gdt2_plane_count != 3 || topo.gdt2_generation == 0 ||
	    topo.gdt2_powered != 1 ||
	    (topo.gdt2_flags & GDI_DISPLAY_CAP_COMPLEX_TOPOLOGY) == 0 ||
	    (topo.gdt2_flags & GDI_DISPLAY_CAP_MULTI_PLANE) == 0 ||
	    (topo.gdt2_flags & GDI_DISPLAY_CAP_SCALING) == 0 ||
	    (topo.gdt2_flags & GDI_DISPLAY_CAP_HDR_STATIC) == 0 ||
	    (topo.gdt2_flags & GDI_DISPLAY_CAP_VRR) == 0) {
		(void) fprintf(stderr, "v2 topology mismatch\n");
		goto out;
	}
	for (i = 0; i < topo.gdt2_connector_count; i++) {
		const gdi_display_connector_v2_desc_t *cd =
		    &topo.gdt2_connectors[i];
		const gdi_display_head_v2_desc_t *hd =
		    &topo.gdt2_heads[i];
		const gdi_display_plane_v2_desc_t *pd =
		    &topo.gdt2_planes[i];

		if (cd->gdcd2_id != i ||
		    cd->gdcd2_status != GDI_DISPLAY_CONNECTOR_CONNECTED ||
		    hd->gdhd2_id != i || hd->gdhd2_connector_id != i ||
		    hd->gdhd2_max_planes == 0 ||
		    pd->gdpd2_id != i || pd->gdpd2_format_count == 0 ||
		    (pd->gdpd2_capabilities & GDI_PLANE_CAP_PRIMARY) == 0) {
			(void) fprintf(stderr, "v2 descriptor mismatch %u\n",
			    i);
			goto out;
		}
	}

	/* Batched mode query: total 3, batch 2 + 1. */
	if (expect_errno(gdi_display_modes_v2(d, 99, 0, 1, &modes),
	    ENOENT, "modes v2 invalid connector") != 0 ||
	    expect_ok(gdi_display_modes_v2(d, 0, 0, 2, &modes),
	    "modes v2 batch 0") != 0 ||
	    modes.gdm2_count != 2 || modes.gdm2_total_count != 3 ||
	    modes.gdm2_modes[0].gdmd2_width != 1920 ||
	    modes.gdm2_modes[0].gdmd2_height != 1080 ||
	    modes.gdm2_modes[1].gdmd2_width != 1366 ||
	    expect_ok(gdi_display_modes_v2(d, 0, 2, 2, &modes),
	    "modes v2 batch 2") != 0 ||
	    modes.gdm2_count != 1 || modes.gdm2_total_count != 3 ||
	    modes.gdm2_modes[0].gdmd2_id != 2 ||
	    modes.gdm2_modes[0].gdmd2_refresh_hz != 120 ||
	    modes.gdm2_modes[0].gdmd2_bpc != 10 ||
	    (modes.gdm2_modes[0].gdmd2_flags &
	    GDI_DISPLAY_MODE_V2_FLAG_HDR_STATIC) == 0 ||
	    (modes.gdm2_modes[0].gdmd2_flags &
	    GDI_DISPLAY_MODE_V2_FLAG_VRR) == 0)
		goto out;

	if (expect_ok(gdi_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "v2 owner acquire") != 0 ||
	    expect_ok(gdi_bo_create(d, V2_BO_BYTES, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "v2 BO create") != 0)
		goto out;
	m = bo.gbc_handle;

	/* Negative validation cases. */
	init_commit(&c, 1, 2);
	set_head(&c, 0, 0, 0, 0, 0, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR, 8, 0, 0);
	set_plane(&c, 0, 0, 0, GDI_FORMAT_XRGB8888, m, 0, 1920, 1080,
	    1920, 1080, 7680, GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0,
	    GDI_ROTATION_NONE, 8, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 1, 1, 0, GDI_FORMAT_ARGB8888, m, 0, 64, 64, 1024,
	    1024, 256, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), ENOSPC,
	    "v2 scaling limit") != 0)
		goto out;
	set_plane(&c, 1, 1, 0, GDI_FORMAT_ARGB8888, m, 0, 64, 64, 128,
	    128, 256, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_90, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit_v2(d, &c),
	    "v2 multi-plane validate") != 0)
		goto out;
	set_plane(&c, 1, 1, 0, GDI_FORMAT_XRGB16161616, m, 0, 64, 64,
	    128, 128, 256, GDI_DISPLAY_PLANE_FLAG_OVERLAY, 128, 1,
	    GDI_ROTATION_NONE, 8, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), ENOTSUP,
	    "v2 unsupported plane format") != 0)
		goto out;
	set_plane(&c, 1, 1, 0, GDI_FORMAT_ARGB8888, m, 0, 64, 64, 128,
	    128, 256, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	c.gdc2_planes[1].gdps2_rotation = 0x20;
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), EINVAL,
	    "v2 invalid rotation") != 0)
		goto out;
	c.gdc2_planes[1].gdps2_rotation = GDI_ROTATION_NONE;
	c.gdc2_planes[1].gdps2_bo_handle = 0xffffU;
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), EBADF,
	    "v2 invalid BO") != 0)
		goto out;
	c.gdc2_planes[1].gdps2_bo_handle = m;
	c.gdc2_planes[1].gdps2_plane_id = 0;
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), EINVAL,
	    "v2 duplicate plane") != 0)
		goto out;

	/* Plane 2 is restricted to head 1 by its head mask. */
	init_commit(&c, 1, 1);
	set_head(&c, 0, 0, 0, 0, 0, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR, 8, 0, 0);
	set_plane(&c, 0, 2, 0, GDI_FORMAT_ARGB8888, m, 0, 64, 64, 64, 64,
	    256, GDI_DISPLAY_PLANE_FLAG_CURSOR, 255, 0, GDI_ROTATION_NONE,
	    8, GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709,
	    GDI_TRANSFER_SDR);
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), ENOTSUP,
	    "v2 plane head mask") != 0)
		goto out;

	/* VRR range outside head/connector capability. */
	init_commit(&c, 1, 1);
	set_head(&c, 0, 0, 0, 2, GDI_DISPLAY_HEAD_FLAG_VRR |
	    GDI_DISPLAY_HEAD_FLAG_HDR, GDI_COLOR_SPACE_YCBCR420,
	    GDI_COLORIMETRY_BT2020, GDI_TRANSFER_PQ, 10, 48, 200);
	set_hdr(&c.gdc2_heads[0]);
	set_plane(&c, 0, 1, 0, GDI_FORMAT_YUV420_10, m, 2, 1920, 1080,
	    1920, 1080, 7680, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 10,
	    GDI_COLOR_SPACE_YCBCR420, GDI_COLORIMETRY_BT2020,
	    GDI_TRANSFER_PQ);
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), ENOTSUP,
	    "v2 VRR range") != 0)
		goto out;

	/* Commit A: multi-plane with scaling, rotation, alpha and z-order. */
	init_commit(&c, 1, 2);
	set_head(&c, 0, 0, 0, 0, 0, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR, 8, 0, 0);
	set_plane(&c, 0, 0, 0, GDI_FORMAT_XRGB8888, m, 0, 1920, 1080,
	    1920, 1080, 7680, GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0,
	    GDI_ROTATION_NONE, 8, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 1, 1, 0, GDI_FORMAT_ARGB8888, m, 0, 64, 64, 128,
	    128, 256, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_90, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	if (commit_and_wait(d, &c, &a, "v2 commit A") != 0)
		goto out;
	if (expect_ok(gdi_display_owner_query(d, &owner),
	    "v2 owner A") != 0 || owner.gdo_active_scanouts != 2)
		goto out;

	/* Commit B: replace both planes and mode; A release must signal. */
	init_commit(&c, 1, 2);
	set_head(&c, 0, 0, 0, 1, 0, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR, 8, 0, 0);
	set_plane(&c, 0, 0, 0, GDI_FORMAT_XRGB8888, m, 1, 1366, 768,
	    1366, 768, 5504, GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0,
	    GDI_ROTATION_NONE, 8, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 1, 1, 0, GDI_FORMAT_ARGB8888, m, 1, 64, 64, 128,
	    128, 256, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	if (commit_and_wait(d, &c, &b, "v2 commit B") != 0)
		goto out;
	if (query_fence(d, a.rfence, GDI_SYNC_STATUS_SIGNALED,
	    "v2 A release") != 0)
		goto out;

	/* Commit C: multi-head with overlay, primary and cursor planes. */
	init_commit(&c, 2, 3);
	set_head(&c, 0, 0, 0, 0, 0, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR, 8, 0, 0);
	set_head(&c, 1, 1, 1, 1, 0, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR, 8, 0, 0);
	set_plane(&c, 0, 1, 0, GDI_FORMAT_ARGB8888, m, 0, 64, 64, 128,
	    128, 256, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 1, 0, 1, GDI_FORMAT_XRGB8888, m, 1, 1366, 768,
	    1366, 768, 5504, GDI_DISPLAY_PLANE_FLAG_PRIMARY, 255, 0,
	    GDI_ROTATION_NONE, 8, GDI_COLOR_SPACE_RGB,
	    GDI_COLORIMETRY_BT709, GDI_TRANSFER_SDR);
	set_plane(&c, 2, 2, 1, GDI_FORMAT_ARGB8888, m, 1, 64, 64, 64, 64,
	    256, GDI_DISPLAY_PLANE_FLAG_CURSOR |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 200, 2, GDI_ROTATION_NONE, 8,
	    GDI_COLOR_SPACE_RGB, GDI_COLORIMETRY_BT709,
	    GDI_TRANSFER_SDR);
	if (commit_and_wait(d, &c, &hc, "v2 commit C") != 0)
		goto out;
	if (expect_ok(gdi_display_owner_query(d, &owner),
	    "v2 owner C") != 0 || owner.gdo_active_scanouts != 3 ||
	    query_fence(d, b.rfence, GDI_SYNC_STATUS_SIGNALED,
	    "v2 B release") != 0)
		goto out;

	/* Commit D: HDR + VRR + 10-bit YCbCr 4:2:0 mode on head 0. */
	init_commit(&c, 1, 1);
	set_head(&c, 0, 0, 0, 2, GDI_DISPLAY_HEAD_FLAG_VRR |
	    GDI_DISPLAY_HEAD_FLAG_HDR, GDI_COLOR_SPACE_YCBCR420,
	    GDI_COLORIMETRY_BT2020, GDI_TRANSFER_PQ, 10, 48, 120);
	set_hdr(&c.gdc2_heads[0]);
	set_plane(&c, 0, 1, 0, GDI_FORMAT_YUV420_10, m, 2, 1920, 1080,
	    1920, 1080, 7680, GDI_DISPLAY_PLANE_FLAG_OVERLAY |
	    GDI_DISPLAY_PLANE_FLAG_ALPHA, 128, 1, GDI_ROTATION_NONE, 10,
	    GDI_COLOR_SPACE_YCBCR420, GDI_COLORIMETRY_BT2020,
	    GDI_TRANSFER_PQ);
	if (commit_and_wait(d, &c, &hd, "v2 commit D") != 0)
		goto out;
	if (expect_ok(gdi_display_owner_query(d, &owner),
	    "v2 owner D") != 0 || owner.gdo_active_scanouts != 3 ||
	    query_fence(d, hc.rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "v2 C release still pinned") != 0)
		goto out;
	if (expect_ok(gdi_display_disable(d), "v2 disable") != 0 ||
	    expect_ok(gdi_display_owner_query(d, &owner),
	    "v2 owner disabled") != 0 || owner.gdo_active_scanouts != 0 ||
	    query_fence(d, hc.rfence, GDI_SYNC_STATUS_SIGNALED,
	    "v2 C release") != 0 ||
	    query_fence(d, hd.rfence, GDI_SYNC_STATUS_SIGNALED,
	    "v2 D release") != 0)
		goto out;

	(void) printf("gate-e-display-v2: ok connectors=%u heads=%u "
	    "planes=%u modes=%u commits=4\n", topo.gdt2_connector_count,
	    topo.gdt2_head_count, topo.gdt2_plane_count, 3);
	rc = EXIT_SUCCESS;

out:
	if (d >= 0) {
		(void) gdi_display_disable(d);
		(void) gdi_display_owner_release(d, &owner);
	}
	destroy_handles(d, &a);
	destroy_handles(d, &b);
	destroy_handles(d, &hc);
	destroy_handles(d, &hd);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(d, bo.gbc_handle);
	if (d >= 0)
		(void) close(d);
	if (r >= 0)
		(void) close(r);
	return (rc);
}
