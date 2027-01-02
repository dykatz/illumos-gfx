/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H dedicated negative console-recovery check.  Requires igfx attached
 * with bringup_display=1 and bringup_fault_inject=1.  A magic scanout BO
 * injects a one-shot restore readback failure; disable must fail, the display
 * role must become WEDGED with CONSOLE_RESTORE_FAILED, further commits must
 * fail closed, and an explicit reset must restore the console and recover.
 *
 * This test is run only by the approved --igfx-console-fault mode with
 * console/SSH recovery access and visual observation.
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

#define	IGFX_CONSOLE_FAULT_TIMEOUT_NS	(5ULL * 1000000000ULL)
#define	IGFX_DISPLAY_RESTORE_FAIL_MAGIC	0x1f2e3d52U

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
get_status(int fd, gdi_ioc_provider_status_t *st, const char *what)
{
	(void) memset(st, 0, sizeof (*st));
	if (expect_ok(gfx_provider_status(fd, st), what) != 0)
		return (-1);
	if (st->gps_size != sizeof (*st) ||
	    st->gps_version != GDI_PROVIDER_STATUS_VERSION) {
		(void) fprintf(stderr, "%s: malformed status\n", what);
		return (-1);
	}
	return (0);
}

static int
wait_status(int fd, uint32_t state, uint32_t reason,
    uint64_t reset_delta, uint64_t wedged_delta,
    uint64_t recovered_delta, const gdi_ioc_provider_status_t *base,
    const char *what)
{
	gdi_ioc_provider_status_t st;
	int i;

	for (i = 0; i < 100; i++) {
		if (get_status(fd, &st, what) != 0)
			return (-1);
		if (st.gps_state == state && st.gps_reason == reason &&
		    st.gps_reset_count == base->gps_reset_count +
		    reset_delta &&
		    st.gps_wedged_count == base->gps_wedged_count +
		    wedged_delta &&
		    st.gps_recovered_count == base->gps_recovered_count +
		    recovered_delta)
			return (0);
		(void) usleep(20000);
	}
	(void) fprintf(stderr, "%s: timeout state=%u reason=%u reset=%llu "
	    "wedged=%llu rec=%llu\n", what, st.gps_state, st.gps_reason,
	    (u_longlong_t)st.gps_reset_count,
	    (u_longlong_t)st.gps_wedged_count,
	    (u_longlong_t)st.gps_recovered_count);
	return (-1);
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
	gdi_ioc_provider_status_t base, st;
	gdi_ioc_bo_create_t bo;
	volatile uint32_t *map = NULL;
	const gdi_display_mode_desc_t *mode = NULL;
	uint32_t selected = 0;
	uint32_t commit = 0, cfence = 0, rfence = 0;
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
	if (get_status(display, &base, "fault baseline status") != 0 ||
	    base.gps_state != GDI_ROLE_STATE_ONLINE ||
	    expect_ok(gfx_display_topology(display, &topo),
	    "fault topology") != 0)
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
	    "fault modes") != 0 || modes.gdm_count == 0)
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
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "fault owner") != 0 ||
	    expect_ok(gfx_bo_create(display, max_bytes, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "fault BO create") != 0)
		goto out;
	map = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, display,
	    (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		map = NULL;
		(void) fprintf(stderr, "fault BO mmap: %s\n",
		    strerror(errno));
		goto out;
	}
	for (i = 0; i < bo.gbc_alloc_size / sizeof (uint32_t); i++)
		map[i] = 0x00112233U;
	map[0] = IGFX_DISPLAY_RESTORE_FAIL_MAGIC;

	set_plane(&cm, selected, bo.gbc_handle, mode);
	if (expect_ok(gfx_display_commit(display, &cm),
	    "fault commit") != 0)
		goto out;
	commit = cm.gdc_handle;
	cfence = cm.gdc_completion_fence_handle;
	rfence = cm.gdc_release_fence_handle;
	if (expect_ok(gfx_sync_wait_one(display, cfence, 0,
	    IGFX_CONSOLE_FAULT_TIMEOUT_NS), "fault commit wait") != 0 ||
	    expect_ok(gfx_display_commit_query(display, commit, &cq),
	    "fault commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED)
		goto out;

	/* Restore failure is injected one-shot and must fail closed. */
	if (expect_errno(gfx_display_disable(display), EIO,
	    "fault disable restore") != 0 ||
	    wait_status(display, GDI_ROLE_STATE_WEDGED,
	    GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED, 0, 1, 0, &base,
	    "fault wedged status") != 0)
		goto out;

	/* A new commit submitted while wedged must not complete. */
	set_plane(&cm, selected, bo.gbc_handle, mode);
	map[0] = 0x00112233U;
	if (expect_ok(gfx_display_commit(display, &cm),
	    "fault wedged commit") != 0) {
		if (errno != EIO)
			goto out;
	} else {
		uint32_t wcommit = cm.gdc_handle;
		uint32_t wcfence = cm.gdc_completion_fence_handle;
		uint32_t wrfence = cm.gdc_release_fence_handle;

		if (cm.gdc_state != GDI_DISPLAY_STATE_ERROR ||
		    expect_errno(gfx_sync_wait_one(display, wcfence, 0,
		    IGFX_CONSOLE_FAULT_TIMEOUT_NS), EIO,
		    "fault wedged completion") != 0 ||
		    expect_ok(gfx_display_commit_query(display, wcommit,
		    &cq), "fault wedged query") != 0 ||
		    cq.gdcq_state != GDI_DISPLAY_STATE_ERROR) {
			(void) fprintf(stderr,
			    "wedged console commit did not fail closed\n");
			goto out;
		}
		(void) gfx_display_commit_destroy(display, wcommit);
		(void) gfx_sync_destroy(display, wcfence);
		(void) gfx_sync_destroy(display, wrfence);
	}

	/* Explicit reset restores the console and returns the role ONLINE. */
	if (expect_ok(gfx_display_reset(display,
	    GDI_DISPLAY_RESET_FLAG_NONE), "fault recovery reset") != 0 ||
	    wait_status(display, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 1, 1, 1, &base,
	    "fault recovered status") != 0 ||
	    get_status(display, &st, "fault final status") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "fault owner query") != 0 ||
	    owner.gdo_active_scanouts != 0)
		goto out;
	(void) printf("gate-h-console-fault: ok wedged fail-closed "
	    "recovered\n");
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
