/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <sys/types.h>
#include <sys/gfx/gfx.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <string.h>
#include "libgfx.h"

static int
gfx_query_common(int fd, unsigned long request, gfx_device_info_t *info,
    uint32_t expected_node_type)
{
	gfx_ioc_query_t query;

	if (info == NULL) {
		errno = EINVAL;
		return (-1);
	}
	if (ioctl(fd, request, &query) != 0)
		return (-1);
	if (expected_node_type != GFX_NODE_NONE &&
	    query.giq_node_type != expected_node_type) {
		errno = ENOTTY;
		return (-1);
	}
	info->gdi_version = query.giq_version;
	info->gdi_capabilities = query.giq_capabilities;
	info->gdi_node_type = query.giq_node_type;
	info->gdi_node_capabilities = query.giq_node_capabilities;
	info->gdi_instance = query.giq_instance;
	info->gdi_memory_domains = query.giq_memory_domains;
	(void) strlcpy(info->gdi_provider, query.giq_provider,
	    sizeof (info->gdi_provider));
	return (0);
}

int
gfx_device_query(int fd, gfx_device_info_t *info)
{
	return (gfx_query_common(fd, GFX_IOC_QUERY, info, GFX_NODE_NONE));
}

int
gfx_display_query(int fd, gfx_device_info_t *info)
{
	return (gfx_query_common(fd, GFX_IOC_DISPLAY_QUERY, info,
	    GFX_NODE_DISPLAY));
}

int
gfx_accel_query(int fd, gfx_device_info_t *info)
{
	return (gfx_query_common(fd, GFX_IOC_ACCEL_QUERY, info,
	    GFX_NODE_RENDER));
}
