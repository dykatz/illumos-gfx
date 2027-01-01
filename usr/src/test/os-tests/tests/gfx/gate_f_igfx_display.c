/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx display-provider registration: display-node
 * identity, VBT-derived connector/head/plane topology, ownership,
 * power/disable/reset lifecycle, and fail-closed role isolation.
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
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	gdi_device_info_t info;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_owner_t owner;
	uint32_t i;
	int has_digital = 0;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&info, 0, sizeof (info));
	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&owner, 0, sizeof (owner));

	display = open_node(display_path);
	if (display < 0)
		goto out;

	if (expect_ok(gdi_display_query(display, &info),
	    "display query") != 0)
		goto out;
	if (info.gdi_capabilities != GDI_CAP_DISPLAY ||
	    info.gdi_node_type != GDI_NODE_DISPLAY ||
	    strncmp(info.gdi_provider, "igfx", 4) != 0) {
		(void) fprintf(stderr,
		    "unexpected display identity caps=0x%x node=%u "
		    "provider=%s\n", info.gdi_capabilities,
		    info.gdi_node_type, info.gdi_provider);
		goto out;
	}
	if (expect_errno(gdi_accel_query(display, &info), ENOTTY,
	    "accel query on display node") != 0)
		goto out;

	if (expect_ok(gdi_display_topology(display, &topo),
	    "display topology") != 0)
		goto out;
	if (topo.gdt_connector_count == 0 ||
	    topo.gdt_connector_count > GDI_DISPLAY_MAX_CONNECTORS ||
	    topo.gdt_head_count != topo.gdt_connector_count ||
	    topo.gdt_plane_count != 3U * topo.gdt_connector_count ||
	    topo.gdt_generation == 0 || topo.gdt_powered != 1) {
		(void) fprintf(stderr,
		    "unexpected topology counts connectors=%u heads=%u "
		    "planes=%u gen=%u powered=%u\n",
		    topo.gdt_connector_count, topo.gdt_head_count,
		    topo.gdt_plane_count, topo.gdt_generation,
		    topo.gdt_powered);
		goto out;
	}
	for (i = 0; i < topo.gdt_connector_count; i++) {
		const gdi_display_connector_desc_t *c =
		    &topo.gdt_connectors[i];

		if (c->gdcd_id != i ||
		    c->gdcd_type < GDI_DISPLAY_CONNECTOR_VIRTUAL ||
		    c->gdcd_type > GDI_DISPLAY_CONNECTOR_DSI ||
		    c->gdcd_status > GDI_DISPLAY_CONNECTOR_UNKNOWN ||
		    c->gdcd_reserved[0] != 0 ||
		    c->gdcd_reserved[1] != 0 ||
		    c->gdcd_reserved[2] != 0 ||
		    c->gdcd_reserved[3] != 0 ||
		    c->gdcd_name[0] == '\0') {
			(void) fprintf(stderr,
			    "invalid connector %u type=%u status=%u "
			    "name=%s\n", i, c->gdcd_type, c->gdcd_status,
			    c->gdcd_name);
			goto out;
		}
		if (strncmp(c->gdcd_name, "igfx-", 5) != 0) {
			(void) fprintf(stderr, "unexpected connector name %s\n",
			    c->gdcd_name);
			goto out;
		}
		if (c->gdcd_type == GDI_DISPLAY_CONNECTOR_HDMI ||
		    c->gdcd_type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT)
			has_digital = 1;
	}
	if (!has_digital) {
		(void) fprintf(stderr, "no digital VBT connector found\n");
		goto out;
	}
	for (i = 0; i < topo.gdt_head_count; i++) {
		const gdi_display_head_desc_t *h = &topo.gdt_heads[i];

		if (h->gdhd_id != i ||
		    h->gdhd_connector_id >= topo.gdt_connector_count ||
		    h->gdhd_max_width == 0 || h->gdhd_max_height == 0) {
			(void) fprintf(stderr, "invalid head %u\n", i);
			goto out;
		}
	}
	for (i = 0; i < topo.gdt_plane_count; i++) {
		const gdi_display_plane_desc_t *p = &topo.gdt_planes[i];

		if (p->gdpd_id != i ||
		    p->gdpd_head_id >= topo.gdt_head_count ||
		    p->gdpd_format_count == 0 ||
		    p->gdpd_format_count > GDI_DISPLAY_MAX_FORMATS ||
		    p->gdpd_max_width == 0 || p->gdpd_max_height == 0 ||
		    (p->gdpd_stride_align != 64 &&
		    p->gdpd_stride_align != 256)) {
			(void) fprintf(stderr, "invalid plane %u\n", i);
			goto out;
		}
	}

	if (expect_ok(gdi_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "owner acquire") != 0)
		goto out;
	if (owner.gdo_caller_owner != 1) {
		(void) fprintf(stderr, "caller not recorded as owner\n");
		goto out;
	}
	if (expect_ok(gdi_display_set_power(display,
	    GDI_DISPLAY_POWER_OFF), "power off") != 0)
		goto out;
	if (expect_ok(gdi_display_set_power(display,
	    GDI_DISPLAY_POWER_ON), "power on") != 0)
		goto out;
	if (expect_ok(gdi_display_disable(display), "display disable") != 0)
		goto out;
	if (expect_ok(gdi_display_reset(display,
	    GDI_DISPLAY_RESET_FLAG_NONE), "display reset") != 0)
		goto out;
	if (gdi_display_owner_query(display, &owner) != 0 ||
	    owner.gdo_reset_count != 1) {
		(void) fprintf(stderr, "display reset count mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_display_owner_release(display, &owner),
	    "owner release") != 0)
		goto out;

	(void) printf("gate-f-igfx-display: ok connectors=%u\n",
	    topo.gdt_connector_count);
	rc = EXIT_SUCCESS;
out:
	if (display >= 0)
		(void) close(display);
	return (rc);
}
