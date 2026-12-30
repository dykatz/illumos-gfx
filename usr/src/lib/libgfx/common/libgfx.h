/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _LIBGFX_H
#define	_LIBGFX_H

#include <stdint.h>
#include <sys/gfx/gfx_export.h>

typedef struct gfx_device_info {
	uint32_t gdi_version;
	uint32_t gdi_capabilities;
	uint32_t gdi_node_type;
	uint32_t gdi_node_capabilities;
	uint32_t gdi_instance;
	uint32_t gdi_memory_domains;
	char gdi_provider[32];
} gfx_device_info_t;

extern int gfx_device_query(int, gfx_device_info_t *);
extern int gfx_display_query(int, gfx_device_info_t *);
extern int gfx_accel_query(int, gfx_device_info_t *);
extern int gfx_export_object(int, uint32_t, uint32_t, uint32_t *, int *);
extern int gfx_import_object(int, uint32_t, uint32_t, int, uint32_t *,
    uint32_t *);

#endif /* _LIBGFX_H */
