/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/gdi/gdi.h>
#include <libgfx.h>

static const char *
node_type_name(uint32_t node_type)
{
	switch (node_type) {
	case GDI_NODE_DISPLAY:
		return ("display");
	case GDI_NODE_RENDER:
		return ("render");
	default:
		return ("unknown");
	}
}

int
main(int argc, char *argv[])
{
	gfx_device_info_t info;
	gdi_ioc_provider_status_t status;
	int fd;

	if (argc != 2) {
		(void) fprintf(stderr,
		    "usage: %s /dev/gfx/{display,render}N\n", argv[0]);
		return (2);
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror(argv[1]);
		return (1);
	}
	if (gfx_device_query(fd, &info) != 0) {
		perror("GDI_IOC_QUERY");
		(void) close(fd);
		return (1);
	}
	(void) printf("provider %s\n", info.gdi_provider);
	(void) printf("experimental UAPI %u capabilities 0x%08x\n",
	    info.gdi_version, info.gdi_capabilities);
	(void) printf("node %s%u capabilities 0x%08x memory domains %u\n",
	    node_type_name(info.gdi_node_type), info.gdi_instance,
	    info.gdi_node_capabilities, info.gdi_memory_domains);
	if (gfx_provider_status(fd, &status) == 0) {
		(void) printf("role state %u reason %u engine 0x%x "
		    "generation %llu resets %llu faults %llu wedged %llu "
		    "recovered %llu quarantined %llu state_age_ns %llu\n",
		    status.gps_state, status.gps_reason, status.gps_engine,
		    (u_longlong_t)status.gps_generation,
		    (u_longlong_t)status.gps_reset_count,
		    (u_longlong_t)status.gps_fault_count,
		    (u_longlong_t)status.gps_wedged_count,
		    (u_longlong_t)status.gps_recovered_count,
		    (u_longlong_t)status.gps_quarantined_bytes,
		    (u_longlong_t)status.gps_state_age_ns);
	} else {
		perror("GDI_IOC_PROVIDER_STATUS");
		(void) close(fd);
		return (1);
	}
	(void) close(fd);
	return (0);
}
