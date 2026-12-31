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
	gdi_device_info_t info;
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
	if (gdi_device_query(fd, &info) != 0) {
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
	(void) close(fd);
	return (0);
}
