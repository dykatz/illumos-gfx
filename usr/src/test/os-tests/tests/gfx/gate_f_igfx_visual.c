/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx manual visual/console observation: hold distinct solid-color
 * scanout modes and console-restoration states, advancing only when the
 * operator touches an advance file after observing the physical display.
 *
 * Phases:
 *   preferred    - preferred EDID mode, solid red
 *   alternate    - alternate EDID mode, solid green
 *   disabled     - scanout disabled, observe console restoration
 *   reset-active - preferred mode, solid blue
 *   reset-done   - display reset, observe console restoration
 *   unload       - preferred mode, solid magenta; harness unloads igfx
 *
 * Requires igfx attached with bringup_display=1 on the HDMIB/DDI B path.
 * Visual observation is manual evidence and is not proven by SSH tests.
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

#define	IGFX_VISUAL_TIMEOUT_NS	(300ULL * 1000000000ULL)
#define	IGFX_VISUAL_MAX_COMMITS	8U
#define	IGFX_VISUAL_COLOR_RED	0x00ff0000U
#define	IGFX_VISUAL_COLOR_GREEN	0x0000ff00U
#define	IGFX_VISUAL_COLOR_BLUE	0x000000ffU
#define	IGFX_VISUAL_COLOR_MAGENTA	0x00ff00ffU

typedef struct visual_handles {
	uint32_t vh_commit;
	uint32_t vh_cfence;
	uint32_t vh_rfence;
} visual_handles_t;

static int
expect_ok(int rv, const char *what)
{
	if (rv != 0) {
		(void) fprintf(stderr, "%s: %s\n", what, strerror(errno));
		return (-1);
	}
	return (0);
}

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static int
write_phase(const char *path, const char *phase)
{
	char buf[64];
	int fd;
	int len;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		(void) fprintf(stderr, "open %s: %s\n", path,
		    strerror(errno));
		return (-1);
	}
	len = snprintf(buf, sizeof (buf), "%s\n", phase);
	if (len <= 0 || write(fd, buf, (size_t)len) != len) {
		(void) fprintf(stderr, "write %s: %s\n", path,
		    strerror(errno));
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	return (0);
}

static int
wait_phase(const char *ready_path, const char *advance_path,
    const char *phase)
{
	(void) unlink(advance_path);
	if (write_phase(ready_path, phase) != 0)
		return (-1);
	(void) fprintf(stderr,
	    "gate-f-igfx-visual: phase %s ready; observe display\n", phase);
	(void) fflush(stderr);
	for (;;) {
		if (access(advance_path, F_OK) == 0) {
			(void) unlink(advance_path);
			return (0);
		}
		(void) usleep(100000);
	}
}

static void
fill_bo(volatile uint32_t *map, uint64_t size, uint32_t color)
{
	uint64_t i;

	for (i = 0; i < size / sizeof (uint32_t); i++)
		map[i] = color;
	__sync_synchronize();
}

static int
query_fence(int fd, uint32_t fence, uint32_t expect, const char *what);

static int
commit_mode(int display, uint32_t selected, uint32_t bo_handle,
    const gdi_display_mode_desc_t *mode, visual_handles_t *h)
{
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_sync_query_t sq;

	(void) memset(h, 0, sizeof (*h));
	(void) memset(&c, 0, sizeof (c));
	c.gdc_size = sizeof (c);
	c.gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c.gdc_plane_count = 1;
	c.gdc_planes[0].gdps_plane_id = selected;
	c.gdc_planes[0].gdps_head_id = selected;
	c.gdc_planes[0].gdps_format = GDI_FORMAT_XRGB8888;
	c.gdc_planes[0].gdps_bo_handle = bo_handle;
	c.gdc_planes[0].gdps_width = mode->gdmd_width;
	c.gdc_planes[0].gdps_height = mode->gdmd_height;
	c.gdc_planes[0].gdps_mode_id = mode->gdmd_id;
	c.gdc_planes[0].gdps_stride = mode_stride(mode->gdmd_width);
	c.gdc_planes[0].gdps_offset = 0;
	c.gdc_head_count = 1;
	c.gdc_heads[0].gdhs_head_id = c.gdc_planes[0].gdps_head_id;
	c.gdc_heads[0].gdhs_connector_id = c.gdc_planes[0].gdps_head_id;
	c.gdc_heads[0].gdhs_mode_id = c.gdc_planes[0].gdps_mode_id;
	c.gdc_heads[0].gdhs_bpc = 8;
	c.gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c.gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;

	if (expect_ok(gfx_display_commit(display, &c),
	    "visual commit") != 0)
		return (-1);
	h->vh_commit = c.gdc_handle;
	h->vh_cfence = c.gdc_completion_fence_handle;
	h->vh_rfence = c.gdc_release_fence_handle;
	if (expect_ok(gfx_sync_wait_one(display, h->vh_cfence, 0,
	    IGFX_VISUAL_TIMEOUT_NS), "visual commit completion") != 0)
		return (-1);
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gfx_display_commit_query(display, h->vh_commit, &cq),
	    "visual commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED) {
		(void) fprintf(stderr, "visual commit state mismatch\n");
		return (-1);
	}
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gfx_display_owner_query(display, &owner),
	    "visual owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "visual active scanout mismatch\n");
		return (-1);
	}
	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gfx_sync_query(display, h->vh_rfence, &sq),
	    "visual release query") != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED) {
		(void) fprintf(stderr, "visual release fence not active\n");
		return (-1);
	}
	return (0);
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

static void
cleanup_handles(int display, visual_handles_t *h, uint32_t count)
{
	uint32_t i;

	for (i = 0; i < count; i++) {
		if (h[i].vh_commit != 0)
			(void) gfx_display_commit_destroy(display,
			    h[i].vh_commit);
		if (h[i].vh_cfence != 0)
			(void) gfx_sync_destroy(display, h[i].vh_cfence);
		if (h[i].vh_rfence != 0)
			(void) gfx_sync_destroy(display, h[i].vh_rfence);
	}
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	const char *ready_path = argc > 2 ? argv[2] : NULL;
	const char *advance_path = argc > 3 ? argv[3] : NULL;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_create_t bo_alt;
	visual_handles_t h[IGFX_VISUAL_MAX_COMMITS];
	const gdi_display_mode_desc_t *first;
	const gdi_display_mode_desc_t *second;
	volatile uint32_t *map = NULL;
	volatile uint32_t *map_alt = NULL;
	uint64_t max_bytes = 0;
	uint32_t selected = 0;
	uint32_t count = 0;
	uint32_t reset_before = 0;
	uint32_t i;
	boolean_t have_selected = B_FALSE;
	boolean_t have_owner = B_FALSE;
	int display = -1;
	int rc = EXIT_FAILURE;

	if (ready_path == NULL || advance_path == NULL) {
		(void) fprintf(stderr, "usage: %s display-node ready-file "
		    "advance-file\n", argv[0]);
		return (EXIT_FAILURE);
	}
	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&bo_alt, 0, sizeof (bo_alt));
	(void) memset(h, 0, sizeof (h));

	display = open(display_path, O_RDWR);
	if (display < 0) {
		(void) fprintf(stderr, "open %s: %s\n", display_path,
		    strerror(errno));
		goto out;
	}
	if (expect_ok(gfx_display_topology(display, &topo),
	    "display topology") != 0)
		goto out;
	for (i = 0; i < topo.gdt_connector_count; i++) {
		if (topo.gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			selected = topo.gdt_connectors[i].gdcd_id;
			have_selected = B_TRUE;
			break;
		}
	}
	if (!have_selected) {
		(void) fprintf(stderr, "no connected display connector\n");
		goto out;
	}
	if (expect_ok(gfx_display_modes(display, selected, &modes),
	    "display modes") != 0 || modes.gdm_count < 2) {
		(void) fprintf(stderr, "visual test needs two EDID modes\n");
		goto out;
	}
	for (i = 0; i < modes.gdm_count; i++) {
		const gdi_display_mode_desc_t *dm = &modes.gdm_modes[i];

		(void) fprintf(stderr,
		    "gate-f-igfx-visual: mode %u %ux%u clock=%u htotal=%u "
		    "hblank=%u hsync=%u..%u vtotal=%u vblank=%u "
		    "vsync=%u..%u flags=0x%x\n", dm->gdmd_id,
		    dm->gdmd_width, dm->gdmd_height,
		    dm->gdmd_pixel_clock_khz, dm->gdmd_htotal,
		    dm->gdmd_hblank, dm->gdmd_hsync_start,
		    dm->gdmd_hsync_end, dm->gdmd_vtotal,
		    dm->gdmd_vblank, dm->gdmd_vsync_start,
		    dm->gdmd_vsync_end, dm->gdmd_flags);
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
	if (expect_ok(gfx_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "owner acquire") != 0)
		goto out;
	have_owner = B_TRUE;
	if (expect_ok(gfx_bo_create(display, max_bytes, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "display BO create") != 0 ||
	    expect_ok(gfx_bo_create(display, max_bytes, "",
	    GDI_EXPORT_BO_RIGHTS, &bo_alt), "alternate BO create") != 0)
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
	map_alt = mmap(NULL, (size_t)bo_alt.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, display,
	    (off_t)bo_alt.gbc_mmap_offset);
	if (map_alt == MAP_FAILED) {
		map_alt = NULL;
		(void) fprintf(stderr, "alternate BO mmap: %s\n",
		    strerror(errno));
		goto out;
	}

	fill_bo(map, bo.gbc_alloc_size, IGFX_VISUAL_COLOR_RED);
	fill_bo(map_alt, bo_alt.gbc_alloc_size, IGFX_VISUAL_COLOR_GREEN);
	if (commit_mode(display, selected, bo.gbc_handle, first,
	    &h[count++]) != 0 ||
	    wait_phase(ready_path, advance_path, "preferred") != 0)
		goto out;

	if (commit_mode(display, selected, bo_alt.gbc_handle, second,
	    &h[count++]) != 0 ||
	    query_fence(display, h[0].vh_rfence,
	    GDI_SYNC_STATUS_SIGNALED, "preferred release") != 0 ||
	    wait_phase(ready_path, advance_path, "alternate") != 0)
		goto out;

	if (expect_ok(gfx_display_disable(display),
	    "visual disable") != 0 ||
	    query_fence(display, h[1].vh_rfence,
	    GDI_SYNC_STATUS_SIGNALED, "alternate release") != 0 ||
	    wait_phase(ready_path, advance_path, "disabled") != 0)
		goto out;

	fill_bo(map, bo.gbc_alloc_size, IGFX_VISUAL_COLOR_BLUE);
	if (commit_mode(display, selected, bo.gbc_handle, first,
	    &h[count++]) != 0 ||
	    wait_phase(ready_path, advance_path, "reset-active") != 0)
		goto out;
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gfx_display_owner_query(display, &owner),
	    "pre-reset owner query") != 0)
		goto out;
	reset_before = owner.gdo_reset_count;
	if (expect_ok(gfx_display_reset(display,
	    GDI_DISPLAY_RESET_FLAG_NONE), "visual reset") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "post-reset owner query") != 0 ||
	    owner.gdo_reset_count != reset_before + 1 ||
	    owner.gdo_active_scanouts != 0 ||
	    query_fence(display, h[2].vh_rfence,
	    GDI_SYNC_STATUS_SIGNALED, "reset release") != 0 ||
	    wait_phase(ready_path, advance_path, "reset-done") != 0)
		goto out;

	fill_bo(map, bo.gbc_alloc_size, IGFX_VISUAL_COLOR_MAGENTA);
	if (commit_mode(display, selected, bo.gbc_handle, first,
	    &h[count++]) != 0)
		goto out;
	(void) unlink(advance_path);
	if (write_phase(ready_path, "unload") != 0)
		goto out;
	(void) fprintf(stderr,
	    "gate-f-igfx-visual: phase unload ready; harness unloads igfx\n");
	(void) fflush(stderr);
	if (expect_ok(gfx_sync_wait_one(display, h[count - 1].vh_rfence, 0,
	    IGFX_VISUAL_TIMEOUT_NS), "unload release fence") != 0)
		goto out;
	(void) printf("gate-f-igfx-visual: ok phases preferred alternate "
	    "disabled reset unload\n");
	rc = EXIT_SUCCESS;

out:
	if (display >= 0)
		(void) gfx_display_disable(display);
	cleanup_handles(display, h, count);
	if (map != NULL)
		(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
	if (map_alt != NULL)
		(void) munmap((void *)map_alt, (size_t)bo_alt.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	if (bo_alt.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo_alt.gbc_handle);
	if (display >= 0) {
		if (have_owner)
			(void) gfx_display_owner_release(display, &owner);
		(void) close(display);
	}
	return (rc);
}
