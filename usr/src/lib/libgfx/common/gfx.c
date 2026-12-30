/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <sys/types.h>
#include <sys/gfx/gfx.h>
#include <sys/gfx/gfx_export.h>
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

int
gfx_export_object(int fd, uint32_t type, uint32_t rights,
    uint32_t *object_id, int *out_fd)
{
	gfx_ioc_export_t ent;

	if (object_id == NULL || out_fd == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gie_size = sizeof (ent);
	ent.gie_version = GFX_EXPORT_VERSION;
	ent.gie_type = type;
	ent.gie_rights = rights;
	if (ioctl(fd, GFX_IOC_EXPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gie_object_id;
	*out_fd = ent.gie_fd;
	return (0);
}

int
gfx_import_object(int fd, uint32_t type, uint32_t rights, int in_fd,
    uint32_t *object_id, uint32_t *out_rights)
{
	gfx_ioc_import_t ent;

	if (object_id == NULL || out_rights == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gii_size = sizeof (ent);
	ent.gii_version = GFX_EXPORT_VERSION;
	ent.gii_type = type;
	ent.gii_rights = rights;
	ent.gii_fd = in_fd;
	if (ioctl(fd, GFX_IOC_IMPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gii_object_id;
	*out_rights = ent.gii_rights;
	return (0);
}
