/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx EDID mode discovery: display-provider mode query contract,
 * connector validation, malformed ioctl rejection and explicit timing
 * validation for the parsed EDID detailed timings.
 *
 * Requires the igfx driver attached with bringup_display=1.  This test is
 * not part of the default synthetic suite because it requires hardware.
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

static int
validate_mode(const gdi_display_mode_desc_t *m, uint32_t connector_id,
    uint32_t index)
{
	if (m->gdmd_id != index ||
	    m->gdmd_connector_id != connector_id ||
	    (m->gdmd_flags & ~GDI_DISPLAY_MODE_FLAGS_MASK) != 0 ||
	    m->gdmd_width == 0 || m->gdmd_height == 0 ||
	    m->gdmd_width > 4096 || m->gdmd_height > 2160 ||
	    m->gdmd_htotal <= m->gdmd_width ||
	    m->gdmd_vtotal <= m->gdmd_height ||
	    m->gdmd_hblank != m->gdmd_htotal - m->gdmd_width ||
	    m->gdmd_vblank != m->gdmd_vtotal - m->gdmd_height ||
	    m->gdmd_hsync_start < m->gdmd_width ||
	    m->gdmd_hsync_end <= m->gdmd_hsync_start ||
	    m->gdmd_hsync_end > m->gdmd_htotal ||
	    m->gdmd_vsync_start < m->gdmd_height ||
	    m->gdmd_vsync_end <= m->gdmd_vsync_start ||
	    m->gdmd_vsync_end > m->gdmd_vtotal ||
	    m->gdmd_pixel_clock_khz == 0 ||
	    m->gdmd_refresh_hz < 10 || m->gdmd_refresh_hz > 300 ||
	    m->gdmd_reserved[0] != 0 || m->gdmd_reserved[1] != 0 ||
	    m->gdmd_reserved[2] != 0 || m->gdmd_reserved[3] != 0) {
		(void) fprintf(stderr,
		    "invalid mode connector=%u id=%u %ux%u@%u "
		    "clock=%u htotal=%u vtotal=%u flags=0x%x\n",
		    connector_id, index, m->gdmd_width, m->gdmd_height,
		    m->gdmd_refresh_hz, m->gdmd_pixel_clock_khz,
		    m->gdmd_htotal, m->gdmd_vtotal, m->gdmd_flags);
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
	gdi_ioc_display_modes_t bad;
	uint32_t i;
	uint32_t j;
	uint32_t total_modes = 0;
	uint32_t pref_width = 0;
	uint32_t pref_height = 0;
	uint32_t pref_refresh = 0;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&bad, 0, sizeof (bad));

	display = open_node(display_path);
	if (display < 0)
		goto out;
	if (expect_ok(gdi_display_topology(display, &topo),
	    "display topology") != 0 || topo.gdt_connector_count == 0)
		goto out;

	for (i = 0; i < topo.gdt_connector_count; i++) {
		uint32_t connector_id = topo.gdt_connectors[i].gdcd_id;

		(void) memset(&modes, 0, sizeof (modes));
		if (expect_ok(gdi_display_modes(display, connector_id,
		    &modes), "display modes") != 0)
			goto out;
		if (modes.gdm_size != sizeof (modes) ||
		    modes.gdm_version != GDI_DISPLAY_MODES_VERSION ||
		    modes.gdm_connector_id != connector_id ||
		    modes.gdm_count > GDI_DISPLAY_MAX_MODES) {
			(void) fprintf(stderr,
			    "mode query header mismatch connector=%u "
			    "size=%u version=%u count=%u\n", connector_id,
			    modes.gdm_size, modes.gdm_version, modes.gdm_count);
			goto out;
		}
		if (topo.gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED &&
		    modes.gdm_count == 0) {
			(void) fprintf(stderr,
			    "connected connector %u has no EDID modes\n",
			    connector_id);
			goto out;
		}
		for (j = 0; j < modes.gdm_count; j++) {
			const gdi_display_mode_desc_t *m = &modes.gdm_modes[j];

			if (validate_mode(m, connector_id, j) != 0)
				goto out;
			total_modes++;
			if ((m->gdmd_flags &
			    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0 &&
			    pref_width == 0) {
				pref_width = m->gdmd_width;
				pref_height = m->gdmd_height;
				pref_refresh = m->gdmd_refresh_hz;
			}
		}
	}
	if (total_modes == 0 || pref_width == 0) {
		(void) fprintf(stderr, "no preferred EDID mode found\n");
		goto out;
	}

	if (expect_errno(gdi_display_modes(display,
	    topo.gdt_connector_count + 100, &modes), ENOENT,
	    "invalid connector modes") != 0)
		goto out;

	(void) memset(&bad, 0, sizeof (bad));
	bad.gdm_size = sizeof (bad);
	bad.gdm_version = GDI_DISPLAY_MODES_VERSION;
	bad.gdm_connector_id = topo.gdt_connectors[0].gdcd_id;
	bad.gdm_reserved0[0] = 1;
	if (expect_errno(ioctl(display, GDI_IOC_DISPLAY_MODES, &bad),
	    EINVAL, "modes reserved field") != 0)
		goto out;
	bad.gdm_reserved0[0] = 0;
	bad.gdm_version = 0;
	if (expect_errno(ioctl(display, GDI_IOC_DISPLAY_MODES, &bad),
	    EINVAL, "modes version") != 0)
		goto out;
	bad.gdm_version = GDI_DISPLAY_MODES_VERSION;
	bad.gdm_size = 0;
	if (expect_errno(ioctl(display, GDI_IOC_DISPLAY_MODES, &bad),
	    EINVAL, "modes size") != 0)
		goto out;

	(void) printf("gate-f-igfx-modes: ok connectors=%u modes=%u "
	    "preferred=%ux%u@%u\n", topo.gdt_connector_count, total_modes,
	    pref_width, pref_height, pref_refresh);
	rc = EXIT_SUCCESS;
out:
	if (display >= 0)
		(void) close(display);
	return (rc);
}
