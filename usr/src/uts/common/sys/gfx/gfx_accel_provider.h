/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GFX_GFX_ACCEL_PROVIDER_H
#define	_SYS_GFX_GFX_ACCEL_PROVIDER_H

#include <sys/gfx/gfx_provider.h>

#define	GFX_ACCEL_PROVIDER_VERSION	1

typedef struct gfx_accel_provider {
	uint32_t gac_size;
	uint32_t gac_version;
	const char *gac_name;
	uint32_t gac_capabilities;
} gfx_accel_provider_t;

#ifdef _KERNEL
extern int gfx_accel_provider_register(const gfx_accel_provider_t *);
extern int gfx_accel_provider_unregister(const gfx_accel_provider_t *);
#endif

#endif /* _SYS_GFX_GFX_ACCEL_PROVIDER_H */
