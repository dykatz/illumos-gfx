/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx hotplug: verify connector topology/mode query and display event
 * framing.  With "--wait [seconds]" hold an active scanout, wait for an
 * operator to disconnect the selected connector, verify CONNECTOR_CHANGED /
 * SCANOUT_RELEASE / DISPLAY_LOST events, release-fence signaling, owner
 * scanout loss and disconnected validation rejection, then wait for reconnect,
 * verify restored modes and commit a new scanout.
 *
 * The default non-disruptive mode is run by the harness.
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

#define	IGFX_HOTPLUG_TIMEOUT_NS	(10ULL * 1000000000ULL)

typedef struct hotplug_handles {
	uint32_t commit;
	uint32_t cfence;
	uint32_t rfence;
} hotplug_handles_t;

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
find_selected(int fd, gdi_ioc_display_topology_t *topo,
    uint32_t *selectedp)
{
	uint32_t i;

	if (expect_ok(gdi_display_topology(fd, topo),
	    "display topology") != 0)
		return (-1);
	for (i = 0; i < topo->gdt_connector_count; i++) {
		if (topo->gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			*selectedp = topo->gdt_connectors[i].gdcd_id;
			return (0);
		}
	}
	(void) fprintf(stderr, "no connected display connector\n");
	return (-1);
}

static int
connector_status(int fd, uint32_t connector_id, uint32_t *statusp)
{
	gdi_ioc_display_topology_t topo;
	uint32_t i;

	if (expect_ok(gdi_display_topology(fd, &topo),
	    "display topology") != 0)
		return (-1);
	for (i = 0; i < topo.gdt_connector_count; i++) {
		if (topo.gdt_connectors[i].gdcd_id == connector_id) {
			*statusp = topo.gdt_connectors[i].gdcd_status;
			return (0);
		}
	}
	(void) fprintf(stderr, "connector %u missing from topology\n",
	    connector_id);
	return (-1);
}

static int
drain_events(int fd)
{
	gdi_ioc_display_event_read_t er;

	do {
		if (expect_ok(gdi_display_event_read(fd, &er),
		    "display event read") != 0)
			return (-1);
	} while (er.ger_count != 0);
	return (0);
}

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static const gdi_display_mode_desc_t *
preferred_mode(const gdi_ioc_display_modes_t *modes)
{
	const gdi_display_mode_desc_t *first = &modes->gdm_modes[0];
	uint32_t i;

	for (i = 0; i < modes->gdm_count; i++) {
		if ((modes->gdm_modes[i].gdmd_flags &
		    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0)
			return (&modes->gdm_modes[i]);
	}
	return (first);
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
commit_scanout(int display, uint32_t selected, uint32_t bo_handle,
    const gdi_display_mode_desc_t *mode, hotplug_handles_t *h)
{
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_owner_t owner;

	set_plane(&c, selected, bo_handle, mode);
	if (expect_ok(gdi_display_commit(display, &c),
	    "hotplug scanout commit") != 0)
		return (-1);
	h->commit = c.gdc_handle;
	h->cfence = c.gdc_completion_fence_handle;
	h->rfence = c.gdc_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(display, h->cfence, 0,
	    IGFX_HOTPLUG_TIMEOUT_NS), "hotplug scanout completion") != 0)
		return (-1);
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gdi_display_commit_query(display, h->commit, &cq),
	    "hotplug commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED) {
		(void) fprintf(stderr, "hotplug commit state mismatch\n");
		return (-1);
	}
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gdi_display_owner_query(display, &owner),
	    "hotplug owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "hotplug active scanout mismatch\n");
		return (-1);
	}
	return (query_fence(display, h->rfence,
	    GDI_SYNC_STATUS_UNSIGNALED, "hotplug active release fence"));
}

static int
wait_events(int display, uint32_t selected, uint32_t commit_id,
    unsigned long timeout_s, boolean_t want_disconnect)
{
	gdi_ioc_display_event_read_t er;
	uint32_t i;
	unsigned long iter;
	boolean_t saw_disconnect = B_FALSE;
	boolean_t saw_connect = B_FALSE;
	boolean_t saw_lost = B_FALSE;
	boolean_t saw_release = B_FALSE;

	for (iter = 0; iter < timeout_s * 10; iter++) {
		if (expect_ok(gdi_display_event_read(display, &er),
		    "display event read") != 0)
			return (-1);
		for (i = 0; i < er.ger_count; i++) {
			gdi_display_event_t *ev = &er.ger_events[i];

			if (ev->gde_type ==
			    GDI_DISPLAY_EVENT_CONNECTOR_CHANGED &&
			    ev->gde_object_id == selected) {
				if (ev->gde_data0 ==
				    GDI_DISPLAY_CONNECTOR_DISCONNECTED)
					saw_disconnect = B_TRUE;
				if (ev->gde_data0 ==
				    GDI_DISPLAY_CONNECTOR_CONNECTED)
					saw_connect = B_TRUE;
			}
			if (ev->gde_type == GDI_DISPLAY_EVENT_DISPLAY_LOST &&
			    ev->gde_object_id == selected)
				saw_lost = B_TRUE;
			if (ev->gde_type == GDI_DISPLAY_EVENT_SCANOUT_RELEASE &&
			    ev->gde_object_id == commit_id &&
			    ev->gde_data0 == 0)
				saw_release = B_TRUE;
		}
		if (want_disconnect) {
			if (saw_disconnect && saw_lost && saw_release)
				break;
		} else if (saw_connect) {
			break;
		}
		(void) usleep(100000);
	}
	if (want_disconnect) {
		if (!saw_disconnect || !saw_lost || !saw_release) {
			(void) fprintf(stderr,
			    "disconnect events not observed\n");
			return (-1);
		}
	} else if (!saw_connect) {
		(void) fprintf(stderr, "reconnect event not observed\n");
		return (-1);
	}
	return (0);
}

static void
cleanup_handles(int display, hotplug_handles_t *h, uint32_t count)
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
	boolean_t wait_mode = B_FALSE;
	unsigned long timeout_s = 60;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_t c;
	gdi_ioc_bo_create_t bo;
	hotplug_handles_t h[2];
	gdi_display_mode_desc_t saved_mode;
	const gdi_display_mode_desc_t *mode;
	volatile uint32_t *map = NULL;
	uint64_t max_bytes = 0;
	uint32_t selected = 0;
	uint32_t status = 0;
	uint32_t i;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&saved_mode, 0, sizeof (saved_mode));
	(void) memset(h, 0, sizeof (h));

	if (argc > 2) {
		if (strcmp(argv[2], "--wait") != 0) {
			(void) fprintf(stderr, "usage: %s [display-node] "
			    "[--wait [seconds]]\n", argv[0]);
			return (EXIT_FAILURE);
		}
		wait_mode = B_TRUE;
		if (argc > 3)
			timeout_s = strtoul(argv[3], NULL, 10);
		if (timeout_s == 0 || timeout_s > 3600) {
			(void) fprintf(stderr, "invalid timeout\n");
			return (EXIT_FAILURE);
		}
	}

	display = open(display_path, O_RDWR);
	if (display < 0) {
		(void) fprintf(stderr, "open %s: %s\n", display_path,
		    strerror(errno));
		goto out;
	}
	if (find_selected(display, &topo, &selected) != 0)
		goto out;
	if (expect_ok(gdi_display_modes(display, selected, &modes),
	    "display modes") != 0)
		goto out;
	if (modes.gdm_count == 0) {
		(void) fprintf(stderr, "connected connector has no modes\n");
		goto out;
	}
	if (drain_events(display) != 0)
		goto out;
	if (!wait_mode) {
		(void) printf("gate-f-igfx-hotplug: ok connectors=%u "
		    "connected=%u modes=%u\n", topo.gdt_connector_count,
		    selected, modes.gdm_count);
		rc = EXIT_SUCCESS;
		goto out;
	}

	if (expect_ok(gdi_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "owner acquire") != 0)
		goto out;
	for (i = 0; i < modes.gdm_count; i++) {
		uint64_t bytes = mode_stride(modes.gdm_modes[i].gdmd_width) *
		    modes.gdm_modes[i].gdmd_height;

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
	mode = preferred_mode(&modes);
	saved_mode = *mode;
	mode = &saved_mode;
	if (commit_scanout(display, selected, bo.gbc_handle, mode,
	    &h[0]) != 0)
		goto out;

	(void) fprintf(stderr, "gate-f-igfx-hotplug: active scanout; "
	    "disconnect connector now\n");
	(void) fflush(stderr);
	if (wait_events(display, selected, h[0].commit, timeout_s,
	    B_TRUE) != 0)
		goto out;
	if (query_fence(display, h[0].rfence, GDI_SYNC_STATUS_SIGNALED,
	    "disconnect release fence") != 0)
		goto out;
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gdi_display_owner_query(display, &owner),
	    "disconnect owner query") != 0 ||
	    owner.gdo_active_scanouts != 0) {
		(void) fprintf(stderr,
		    "disconnect did not release active scanout\n");
		goto out;
	}
	if (connector_status(display, selected, &status) != 0 ||
	    status != GDI_DISPLAY_CONNECTOR_DISCONNECTED) {
		(void) fprintf(stderr, "topology still connected\n");
		goto out;
	}
	if (expect_ok(gdi_display_modes(display, selected, &modes),
	    "disconnected modes") != 0 || modes.gdm_count != 0) {
		(void) fprintf(stderr, "modes remain while disconnected\n");
		goto out;
	}
	set_plane(&c, selected, bo.gbc_handle, mode);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit(display, &c), ENXIO,
	    "disconnected validate") != 0)
		goto out;

	(void) fprintf(stderr, "gate-f-igfx-hotplug: disconnect observed; "
	    "reconnect connector now\n");
	(void) fflush(stderr);
	if (wait_events(display, selected, 0, timeout_s, B_FALSE) != 0)
		goto out;
	if (connector_status(display, selected, &status) != 0 ||
	    status != GDI_DISPLAY_CONNECTOR_CONNECTED) {
		(void) fprintf(stderr, "topology not reconnected\n");
		goto out;
	}
	(void) memset(&modes, 0, sizeof (modes));
	if (expect_ok(gdi_display_modes(display, selected, &modes),
	    "reconnected modes") != 0 || modes.gdm_count == 0) {
		(void) fprintf(stderr, "modes not restored after reconnect\n");
		goto out;
	}
	mode = preferred_mode(&modes);
	if (commit_scanout(display, selected, bo.gbc_handle, mode,
	    &h[1]) != 0)
		goto out;
	if (expect_ok(gdi_display_disable(display),
	    "reconnected disable") != 0)
		goto out;
	if (query_fence(display, h[1].rfence, GDI_SYNC_STATUS_SIGNALED,
	    "reconnected release fence") != 0)
		goto out;
	(void) printf("gate-f-igfx-hotplug: ok disconnect reconnect "
	    "scanout modes=%u\n", modes.gdm_count);
	rc = EXIT_SUCCESS;

out:
	if (display >= 0)
		(void) gdi_display_disable(display);
	cleanup_handles(display, h, 2);
	if (map != NULL)
		(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(display, bo.gbc_handle);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
