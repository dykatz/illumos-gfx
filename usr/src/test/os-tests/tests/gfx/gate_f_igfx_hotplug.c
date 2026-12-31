/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx hotplug: verify connector topology/mode query and display event
 * framing.  With "--wait [seconds]" wait for an operator to disconnect and
 * reconnect the selected connector, requiring CONNECTOR_CHANGED events and
 * restored modes.  The default non-disruptive mode is run by the harness.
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

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	boolean_t wait_mode = B_FALSE;
	unsigned long timeout_s = 60;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_event_read_t er;
	uint32_t selected = 0;
	uint32_t i;
	unsigned long iter;
	int display = -1;
	int saw_disconnect = 0;
	int saw_connect = 0;
	int rc = EXIT_FAILURE;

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

	for (iter = 0; iter < timeout_s * 10; iter++) {
		if (expect_ok(gdi_display_event_read(display, &er),
		    "display event read") != 0)
			goto out;
		for (i = 0; i < er.ger_count; i++) {
			gdi_display_event_t *ev = &er.ger_events[i];

			if (ev->gde_type !=
			    GDI_DISPLAY_EVENT_CONNECTOR_CHANGED ||
			    ev->gde_object_id != selected)
				continue;
			if (ev->gde_data0 ==
			    GDI_DISPLAY_CONNECTOR_DISCONNECTED)
				saw_disconnect = 1;
			if (ev->gde_data0 == GDI_DISPLAY_CONNECTOR_CONNECTED &&
			    saw_disconnect)
				saw_connect = 1;
		}
		if (saw_connect)
			break;
		(void) usleep(100000);
	}
	if (!saw_disconnect || !saw_connect) {
		(void) fprintf(stderr, "hotplug events not observed\n");
		goto out;
	}
	if (find_selected(display, &topo, &selected) != 0)
		goto out;
	if (expect_ok(gdi_display_modes(display, selected, &modes),
	    "reconnected display modes") != 0 || modes.gdm_count == 0) {
		(void) fprintf(stderr, "modes not restored after reconnect\n");
		goto out;
	}
	(void) printf("gate-f-igfx-hotplug: ok disconnect reconnect "
	    "modes=%u\n", modes.gdm_count);
	rc = EXIT_SUCCESS;

out:
	if (display >= 0)
		(void) close(display);
	return (rc);
}
