/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Oxide Computer Company */

#ifndef _SYS_GFX_GFX_PROVIDER_H
#define	_SYS_GFX_GFX_PROVIDER_H

#include <sys/gfx/gfx.h>

#define	GFX_PROVIDER_VERSION	1

typedef struct gfx_provider {
	uint32_t gp_size;
	uint32_t gp_version;
	uint32_t gp_capabilities;
	const char *gp_name;
} gfx_provider_t;

#ifdef _KERNEL
extern int gfx_provider_register(const gfx_provider_t *);
extern int gfx_provider_unregister(const gfx_provider_t *);
#endif

#endif /* _SYS_GFX_GFX_PROVIDER_H */
