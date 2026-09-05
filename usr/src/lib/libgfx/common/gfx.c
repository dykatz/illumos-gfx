/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Oxide Computer Company */

#include <sys/types.h>
#include <sys/gfx/gfx.h>
#include <sys/ioctl.h>
#include <errno.h>
#include "libgfx.h"

int
gfx_device_query(int fd, gfx_device_info_t *info)
{
	gfx_ioc_query_t query;

	if (info == NULL) {
		errno = EINVAL;
		return (-1);
	}
	if (ioctl(fd, GFX_IOC_QUERY, &query) != 0)
		return (-1);
	info->gdi_version = query.giq_version;
	info->gdi_capabilities = query.giq_capabilities;
	return (0);
}
