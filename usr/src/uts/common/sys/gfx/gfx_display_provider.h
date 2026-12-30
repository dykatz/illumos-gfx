/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GFX_GFX_DISPLAY_PROVIDER_H
#define	_SYS_GFX_GFX_DISPLAY_PROVIDER_H

#include <sys/gfx/gfx_provider.h>

#define	GFX_DISPLAY_PROVIDER_VERSION	1

typedef struct gfx_display_provider {
	uint32_t gdp_size;
	uint32_t gdp_version;
	const char *gdp_name;
	uint32_t gdp_capabilities;
} gfx_display_provider_t;

#ifdef _KERNEL
extern int gfx_display_provider_register(
    const gfx_display_provider_t *);
extern int gfx_display_provider_unregister(
    const gfx_display_provider_t *);
#endif

#endif /* _SYS_GFX_GFX_DISPLAY_PROVIDER_H */
