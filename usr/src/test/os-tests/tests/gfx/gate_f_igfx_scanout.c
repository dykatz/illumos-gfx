/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx HDMIB/DDI B/transcoder A scanout: validate-only mode
 * discovery, negative layout rejection, real scanout commit completion,
 * replacement scanout release, disable release and reset release.
 *
 * Requires the igfx driver attached with bringup_display=1 on hardware with
 * an active HDMIB/DDI B/transcoder A path.  This is restricted scanout
 * evidence; explicit EDID mode switching is covered by gate_f_igfx_modeset.
 * Visual console/panel observation remains a separate manual check.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

#define	IGFX_SCANOUT_TIMEOUT_NS	(5ULL * 1000000000ULL)

typedef struct igfx_mode {
	uint32_t width;
	uint32_t height;
} igfx_mode_t;

static const igfx_mode_t igfx_modes[] = {
	{ 1920, 1080 },
	{ 1280, 720 },
	{ 1024, 768 },
	{ 800, 600 },
	{ 640, 480 }
};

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
		(void) fprintf(stderr, "open %s: %s\n", path,
		    strerror(errno));
	return (fd);
}

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static void
set_plane(gdi_ioc_display_commit_t *c, uint32_t plane_id,
    uint32_t head_id, uint32_t bo_handle, uint32_t width, uint32_t height,
    uint64_t stride, uint64_t offset, uint32_t format)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c->gdc_plane_count = 1;
	c->gdc_planes[0].gdps_plane_id = plane_id;
	c->gdc_planes[0].gdps_head_id = head_id;
	c->gdc_planes[0].gdps_format = format;
	c->gdc_planes[0].gdps_bo_handle = bo_handle;
	c->gdc_planes[0].gdps_width = width;
	c->gdc_planes[0].gdps_height = height;
	c->gdc_planes[0].gdps_stride = stride;
	c->gdc_planes[0].gdps_offset = offset;
	c->gdc_head_count = 1;
	c->gdc_heads[0].gdhs_head_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_connector_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_mode_id = c->gdc_planes[0].gdps_mode_id;
	c->gdc_heads[0].gdhs_bpc = 8;
	c->gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c->gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;

}

static int
query_fence(int fd, uint32_t fence_handle, uint32_t expect,
    const char *what)
{
	gdi_ioc_sync_query_t sq;

	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gdi_sync_query(fd, fence_handle, &sq), what) != 0)
		return (-1);
	if (sq.gsq_status != expect) {
		(void) fprintf(stderr, "%s: status %u, expected %u\n",
		    what, sq.gsq_status, expect);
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
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_bo_create_t bo;
	volatile uint32_t *map = NULL;
	uint32_t selected = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	uint64_t stride = 0;
	uint64_t max_bytes = 0;
	uint32_t commit1 = 0, cfence1 = 0, rfence1 = 0;
	uint32_t commit2 = 0, cfence2 = 0, rfence2 = 0;
	uint32_t commit3 = 0, cfence3 = 0, rfence3 = 0;
	uint32_t reset_before = 0;
	uint32_t i;
	int have_selected = 0;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));

	display = open_node(display_path);
	if (display < 0)
		goto out;
	if (expect_ok(gdi_display_topology(display, &topo),
	    "display topology") != 0)
		goto out;
	for (i = 0; i < topo.gdt_connector_count; i++) {
		if (topo.gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			selected = topo.gdt_connectors[i].gdcd_id;
			have_selected = 1;
			break;
		}
	}
	if (!have_selected) {
		(void) fprintf(stderr, "no connected display connector\n");
		goto out;
	}
	if (expect_ok(gdi_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "owner acquire") != 0)
		goto out;

	for (i = 0; i < sizeof (igfx_modes) / sizeof (igfx_modes[0]); i++) {
		uint64_t bytes = mode_stride(igfx_modes[i].width) *
		    igfx_modes[i].height;

		if (bytes > max_bytes)
			max_bytes = bytes;
	}
	max_bytes = ((max_bytes + 4095ULL) & ~4095ULL) + 4096ULL;
	if (expect_ok(gdi_bo_create(display, max_bytes, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "display BO create") != 0)
		goto out;
	map = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, display,
	    (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		map = NULL;
		(void) fprintf(stderr, "display BO mmap: %s\n",
		    strerror(errno));
		goto out;
	}
	for (i = 0; i < bo.gbc_alloc_size / sizeof (uint32_t); i++)
		map[i] = 0x00112233U;

	for (i = 0; i < sizeof (igfx_modes) / sizeof (igfx_modes[0]); i++) {
		uint32_t w = igfx_modes[i].width;
		uint32_t h = igfx_modes[i].height;
		uint64_t s = mode_stride(w);

		set_plane(&c, selected, selected, bo.gbc_handle, w, h, s,
		    0, GDI_FORMAT_XRGB8888);
		c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
		if (gdi_display_commit(display, &c) == 0) {
			width = w;
			height = h;
			stride = s;
			break;
		}
	}
	if (width == 0) {
		(void) fprintf(stderr,
		    "no supported active HDMIB scanout mode found\n");
		goto out;
	}

	set_plane(&c, selected, selected, bo.gbc_handle, width, height,
	    stride, 0, GDI_FORMAT_XRGB16161616);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(display, &c), ENOTSUP,
	    "unsupported format") != 0)
		goto out;
	set_plane(&c, selected, selected, bo.gbc_handle, width, height,
	    stride + 4, 0, GDI_FORMAT_XRGB8888);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(display, &c), ENOSPC,
	    "unaligned stride") != 0)
		goto out;
	set_plane(&c, selected, selected, bo.gbc_handle, width - 1, height,
	    stride, 0, GDI_FORMAT_XRGB8888);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(display, &c), ENOSPC,
	    "mode mismatch") != 0)
		goto out;
	set_plane(&c, selected, selected, bo.gbc_handle, width, height,
	    stride, 4, GDI_FORMAT_XRGB8888);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(display, &c), EINVAL,
	    "unaligned offset") != 0)
		goto out;
	if (topo.gdt_connector_count > 1) {
		uint32_t other = (selected + 1) % topo.gdt_connector_count;

		set_plane(&c, other, other, bo.gbc_handle, width, height,
		    stride, 0, GDI_FORMAT_XRGB8888);
		c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
		if (expect_errno(gdi_display_commit(display, &c), ENXIO,
		    "unsupported plane") != 0)
			goto out;
	}
	set_plane(&c, selected, selected, bo.gbc_handle, width, height,
	    stride, 0, GDI_FORMAT_XRGB8888);
	if (expect_ok(gdi_display_commit(display, &c), "scanout commit") != 0)
		goto out;
	commit1 = c.gdc_handle;
	cfence1 = c.gdc_completion_fence_handle;
	rfence1 = c.gdc_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(display, cfence1, 0,
	    IGFX_SCANOUT_TIMEOUT_NS), "scanout completion") != 0)
		goto out;
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gdi_display_commit_query(display, commit1, &cq),
	    "commit query") != 0 || cq.gdcq_state !=
	    GDI_DISPLAY_STATE_COMPLETED ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 1 ||
	    query_fence(display, rfence1, GDI_SYNC_STATUS_UNSIGNALED,
	    "first release fence") != 0) {
		(void) fprintf(stderr, "first scanout state mismatch\n");
		goto out;
	}

	set_plane(&c, selected, selected, bo.gbc_handle, width, height,
	    stride, 0, GDI_FORMAT_XRGB8888);
	if (expect_ok(gdi_display_commit(display, &c),
	    "replacement scanout commit") != 0)
		goto out;
	commit2 = c.gdc_handle;
	cfence2 = c.gdc_completion_fence_handle;
	rfence2 = c.gdc_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(display, cfence2, 0,
	    IGFX_SCANOUT_TIMEOUT_NS), "replacement completion") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 1 ||
	    query_fence(display, rfence1, GDI_SYNC_STATUS_SIGNALED,
	    "replaced release fence") != 0 ||
	    query_fence(display, rfence2, GDI_SYNC_STATUS_UNSIGNALED,
	    "replacement release fence") != 0) {
		(void) fprintf(stderr, "replacement scanout mismatch\n");
		goto out;
	}

	if (expect_ok(gdi_display_disable(display), "display disable") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 0 ||
	    query_fence(display, rfence2, GDI_SYNC_STATUS_SIGNALED,
	    "disabled release fence") != 0) {
		(void) fprintf(stderr, "disable scanout mismatch\n");
		goto out;
	}

	set_plane(&c, selected, selected, bo.gbc_handle, width, height,
	    stride, 0, GDI_FORMAT_XRGB8888);
	if (expect_ok(gdi_display_commit(display, &c),
	    "reset base commit") != 0)
		goto out;
	commit3 = c.gdc_handle;
	cfence3 = c.gdc_completion_fence_handle;
	rfence3 = c.gdc_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(display, cfence3, 0,
	    IGFX_SCANOUT_TIMEOUT_NS), "reset base completion") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner query") != 0) {
		(void) fprintf(stderr, "reset base query mismatch\n");
		goto out;
	}
	reset_before = owner.gdo_reset_count;
	if (expect_ok(gdi_display_reset(display,
	    GDI_DISPLAY_RESET_FLAG_NONE), "display reset") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner query") != 0 ||
	    owner.gdo_reset_count != reset_before + 1 ||
	    owner.gdo_active_scanouts != 0 ||
	    query_fence(display, rfence3, GDI_SYNC_STATUS_SIGNALED,
	    "reset release fence") != 0) {
		(void) fprintf(stderr, "reset scanout mismatch\n");
		goto out;
	}

	(void) printf("gate-f-igfx-scanout: ok mode=%ux%u\n", width, height);
	rc = EXIT_SUCCESS;
out:
	if (commit1 != 0)
		(void) gdi_display_commit_destroy(display, commit1);
	if (commit2 != 0)
		(void) gdi_display_commit_destroy(display, commit2);
	if (commit3 != 0)
		(void) gdi_display_commit_destroy(display, commit3);
	if (cfence1 != 0)
		(void) gdi_sync_destroy(display, cfence1);
	if (rfence1 != 0)
		(void) gdi_sync_destroy(display, rfence1);
	if (cfence2 != 0)
		(void) gdi_sync_destroy(display, cfence2);
	if (rfence2 != 0)
		(void) gdi_sync_destroy(display, rfence2);
	if (cfence3 != 0)
		(void) gdi_sync_destroy(display, cfence3);
	if (rfence3 != 0)
		(void) gdi_sync_destroy(display, rfence3);
	if (map != NULL)
		(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(display, bo.gbc_handle);
	if (display >= 0) {
		(void) gdi_display_owner_release(display, &owner);
		(void) close(display);
	}
	return (rc);
}
