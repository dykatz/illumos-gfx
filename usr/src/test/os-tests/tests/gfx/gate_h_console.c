/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H console recovery positive check: scanout commit, disable and reset
 * restore the captured console state and leave the display role ONLINE.
 * The harness additionally verifies display restore success logs and the
 * absence of restore failures/mismatches.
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

#define	IGFX_CONSOLE_TIMEOUT_NS	(5ULL * 1000000000ULL)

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
display_online(int fd, const char *what)
{
	gdi_ioc_provider_status_t st;

	(void) memset(&st, 0, sizeof (st));
	if (expect_ok(gfx_provider_status(fd, &st), what) != 0)
		return (-1);
	if (st.gps_size != sizeof (st) ||
	    st.gps_version != GDI_PROVIDER_STATUS_VERSION ||
	    st.gps_node_type != GDI_NODE_DISPLAY ||
	    st.gps_state != GDI_ROLE_STATE_ONLINE ||
	    st.gps_reason != GDI_ROLE_REASON_NONE) {
		(void) fprintf(stderr, "%s: state=%u reason=%u\n", what,
		    st.gps_state, st.gps_reason);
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
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_commit_t cm;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_bo_create_t bo;
	volatile uint32_t *map = NULL;
	const gdi_display_mode_desc_t *mode = NULL;
	uint32_t selected = 0;
	uint32_t commit = 0, cfence = 0, rfence = 0;
	uint32_t reset_before = 0;
	uint64_t max_bytes = 0;
	uint32_t i;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&bo, 0, sizeof (bo));

	display = open(display_path, O_RDWR);
	if (display < 0) {
		(void) fprintf(stderr, "open %s: %s\n", display_path,
		    strerror(errno));
		goto out;
	}
	if (display_online(display, "initial display status") != 0 ||
	    expect_ok(gfx_display_topology(display, &topo),
	    "console topology") != 0)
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
	if (expect_ok(gfx_display_modes(display, selected, &modes),
	    "console modes") != 0 || modes.gdm_count == 0)
		goto out;
	for (i = 0; i < modes.gdm_count; i++) {
		uint64_t bytes = mode_stride(modes.gdm_modes[i].gdmd_width) *
		    modes.gdm_modes[i].gdmd_height;

		if (bytes > max_bytes)
			max_bytes = bytes;
		if ((modes.gdm_modes[i].gdmd_flags &
		    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0)
			mode = &modes.gdm_modes[i];
	}
	if (mode == NULL)
		mode = &modes.gdm_modes[0];
	max_bytes = ((max_bytes + 4095ULL) & ~4095ULL) + 4096ULL;
	if (expect_ok(gfx_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "console owner") != 0 ||
	    expect_ok(gfx_bo_create(display, max_bytes, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "console BO create") != 0)
		goto out;
	map = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, display,
	    (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		map = NULL;
		(void) fprintf(stderr, "console BO mmap: %s\n",
		    strerror(errno));
		goto out;
	}
	for (i = 0; i < bo.gbc_alloc_size / sizeof (uint32_t); i++)
		map[i] = 0x00112233U;

	set_plane(&cm, selected, bo.gbc_handle, mode);
	if (expect_ok(gfx_display_commit(display, &cm),
	    "console commit") != 0)
		goto out;
	commit = cm.gdc_handle;
	cfence = cm.gdc_completion_fence_handle;
	rfence = cm.gdc_release_fence_handle;
	if (expect_ok(gfx_sync_wait_one(display, cfence, 0,
	    IGFX_CONSOLE_TIMEOUT_NS), "console commit wait") != 0 ||
	    expect_ok(gfx_display_commit_query(display, commit, &cq),
	    "console commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED ||
	    expect_ok(gfx_display_disable(display),
	    "console disable") != 0 ||
	    expect_ok(gfx_sync_wait_one(display, rfence, 0,
	    IGFX_CONSOLE_TIMEOUT_NS), "console disable release") != 0 ||
	    display_online(display, "display after disable") != 0)
		goto out;
	(void) gfx_display_commit_destroy(display, commit);
	(void) gfx_sync_destroy(display, cfence);
	(void) gfx_sync_destroy(display, rfence);
	commit = cfence = rfence = 0;

	if (expect_ok(gfx_display_owner_query(display, &owner),
	    "console owner query") != 0)
		goto out;
	reset_before = owner.gdo_reset_count;
	set_plane(&cm, selected, bo.gbc_handle, mode);
	if (expect_ok(gfx_display_commit(display, &cm),
	    "console reset commit") != 0)
		goto out;
	commit = cm.gdc_handle;
	cfence = cm.gdc_completion_fence_handle;
	rfence = cm.gdc_release_fence_handle;
	if (expect_ok(gfx_sync_wait_one(display, cfence, 0,
	    IGFX_CONSOLE_TIMEOUT_NS), "console reset wait") != 0 ||
	    expect_ok(gfx_display_reset(display,
	    GDI_DISPLAY_RESET_FLAG_NONE), "console reset") != 0 ||
	    expect_ok(gfx_sync_wait_one(display, rfence, 0,
	    IGFX_CONSOLE_TIMEOUT_NS), "console reset release") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "console reset owner query") != 0 ||
	    owner.gdo_active_scanouts != 0 ||
	    owner.gdo_reset_count != reset_before + 1 ||
	    display_online(display, "display after reset") != 0)
		goto out;
	(void) printf("gate-h-console: ok commit disable reset restore\n");
	rc = EXIT_SUCCESS;
out:
	if (commit != 0 && display >= 0)
		(void) gfx_display_commit_destroy(display, commit);
	if (cfence != 0 && display >= 0)
		(void) gfx_sync_destroy(display, cfence);
	if (rfence != 0 && display >= 0)
		(void) gfx_sync_destroy(display, rfence);
	if (map != NULL)
		(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0 && display >= 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	if (owner.gdo_present != 0 && display >= 0)
		(void) gfx_display_owner_release(display, &owner);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
