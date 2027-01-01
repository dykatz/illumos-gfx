/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx real modeset: select two explicit EDID modes, validate mode
 * identity/layout rejection, commit the preferred mode, switch to the
 * alternate mode and back, then disable and verify scanout release fences.
 *
 * Requires igfx attached with bringup_display=1 on the Kaby Lake HDMIB/DDI B
 * path.  This is hardware modeset evidence only when run on that target;
 * visual panel/console observation remains a separate manual check.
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

#define	IGFX_MODESET_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	IGFX_MODESET_COMMITS	3U

typedef struct modeset_handles {
	uint32_t commit;
	uint32_t cfence;
	uint32_t rfence;
} modeset_handles_t;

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
	if (expect_ok(gdi_sync_query(fd, fence, &sq), what) != 0)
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
    const gdi_display_mode_desc_t *mode, modeset_handles_t *h)
{
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_owner_t owner;

	set_plane(&c, selected, bo_handle, mode);
	if (expect_ok(gdi_display_commit(display, &c), "modeset commit") != 0)
		return (-1);
	h->commit = c.gdc_handle;
	h->cfence = c.gdc_completion_fence_handle;
	h->rfence = c.gdc_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(display, h->cfence, 0,
	    IGFX_MODESET_TIMEOUT_NS), "modeset completion") != 0)
		return (-1);
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gdi_display_commit_query(display, h->commit, &cq),
	    "modeset commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED) {
		(void) fprintf(stderr, "modeset commit state mismatch\n");
		return (-1);
	}
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gdi_display_owner_query(display, &owner),
	    "modeset owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "modeset active scanout mismatch\n");
		return (-1);
	}
	return (query_fence(display, h->rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "active modeset release fence"));
}

static void
cleanup_handles(int display, modeset_handles_t *h, uint32_t count)
{
	uint32_t i;

	for (i = 0; i < count; i++) {
		if (h[i].commit != 0)
			(void) gdi_display_commit_destroy(display, h[i].commit);
		if (h[i].cfence != 0)
			(void) gdi_sync_destroy(display, h[i].cfence);
		if (h[i].rfence != 0)
			(void) gdi_sync_destroy(display, h[i].rfence);
	}
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	unsigned long hold_s = argc > 2 ? strtoul(argv[2], NULL, 10) : 0;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_commit_t c;
	gdi_ioc_bo_create_t bo;
	modeset_handles_t h[IGFX_MODESET_COMMITS];
	const gdi_display_mode_desc_t *first;
	const gdi_display_mode_desc_t *second;
	volatile uint32_t *map = NULL;
	uint64_t max_bytes = 0;
	uint32_t selected = 0;
	uint32_t count = 0;
	uint32_t i;
	int display = -1;
	int have_selected = 0;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(h, 0, sizeof (h));

	display = open(display_path, O_RDWR);
	if (display < 0) {
		(void) fprintf(stderr, "open %s: %s\n", display_path,
		    strerror(errno));
		goto out;
	}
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
	if (expect_ok(gdi_display_modes(display, selected, &modes),
	    "display modes") != 0)
		goto out;
	if (modes.gdm_count < 2) {
		(void) fprintf(stderr,
		    "real modeset test needs two EDID modes, got %u\n",
		    modes.gdm_count);
		goto out;
	}
	first = &modes.gdm_modes[0];
	second = &modes.gdm_modes[1];
	for (i = 0; i < modes.gdm_count; i++) {
		uint64_t bytes = mode_stride(modes.gdm_modes[i].gdmd_width) *
		    modes.gdm_modes[i].gdmd_height;

		if (bytes > max_bytes)
			max_bytes = bytes;
		if ((modes.gdm_modes[i].gdmd_flags &
		    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0)
			first = &modes.gdm_modes[i];
	}
	if (second == first)
		second = &modes.gdm_modes[first->gdmd_id == 0 ? 1 : 0];
	max_bytes = ((max_bytes + 4095ULL) & ~4095ULL) + 4096ULL;
	if (expect_ok(gdi_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "owner acquire") != 0)
		goto out;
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

	set_plane(&c, selected, bo.gbc_handle, first);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit(display, &c),
	    "preferred mode validate") != 0)
		goto out;
	set_plane(&c, selected, bo.gbc_handle, second);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit(display, &c),
	    "alternate mode validate") != 0)
		goto out;
	set_plane(&c, selected, bo.gbc_handle, first);
	c.gdc_planes[0].gdps_mode_id = modes.gdm_count;
	c.gdc_heads[0].gdhs_mode_id = modes.gdm_count;
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(display, &c), ENOSPC,
	    "invalid mode id") != 0)
		goto out;
	set_plane(&c, selected, bo.gbc_handle, first);
	c.gdc_planes[0].gdps_mode_id = second->gdmd_id;
	c.gdc_heads[0].gdhs_mode_id = second->gdmd_id;
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(display, &c), ENOSPC,
	    "mode id/timing mismatch") != 0)
		goto out;

	count = 1;
	if (commit_mode(display, selected, bo.gbc_handle, first, &h[0]) != 0)
		goto out;
	count = 2;
	if (commit_mode(display, selected, bo.gbc_handle, second, &h[1]) != 0)
		goto out;
	if (query_fence(display, h[0].rfence, GDI_SYNC_STATUS_SIGNALED,
	    "preferred mode release") != 0)
		goto out;
	count = 3;
	if (commit_mode(display, selected, bo.gbc_handle, first, &h[2]) != 0)
		goto out;
	if (query_fence(display, h[1].rfence, GDI_SYNC_STATUS_SIGNALED,
	    "alternate mode release") != 0)
		goto out;
	if (hold_s > 3600) {
		(void) fprintf(stderr, "invalid hold seconds\n");
		goto out;
	}
	if (hold_s != 0) {
		(void) fprintf(stderr,
		    "holding preferred mode for %lu seconds\n", hold_s);
		(void) sleep((unsigned)hold_s);
	}
	if (expect_ok(gdi_display_disable(display), "modeset disable") != 0)
		goto out;
	if (query_fence(display, h[2].rfence, GDI_SYNC_STATUS_SIGNALED,
	    "final mode release") != 0)
		goto out;

	(void) printf("gate-f-igfx-modeset: ok modes=%u first=%ux%u "
	    "second=%ux%u\n", modes.gdm_count, first->gdmd_width,
	    first->gdmd_height, second->gdmd_width, second->gdmd_height);
	rc = EXIT_SUCCESS;

out:
	if (display >= 0)
		(void) gdi_display_disable(display);
	cleanup_handles(display, h, count);
	if (map != NULL)
		(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(display, bo.gbc_handle);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
