/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Oxide Computer Company */

#ifndef _LIBGFX_H
#define	_LIBGFX_H

#include <stdint.h>

typedef struct gfx_device_info {
	uint32_t gdi_version;
	uint32_t gdi_capabilities;
} gfx_device_info_t;

extern int gfx_device_query(int, gfx_device_info_t *);

#endif /* _LIBGFX_H */
