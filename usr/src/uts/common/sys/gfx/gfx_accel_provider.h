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
#include <sys/gfx/gfx_accel.h>

#define	GFX_ACCEL_PROVIDER_VERSION	2
#define	GFX_ACCEL_MAX_ENGINES		4
#define	GFX_ENGINE_DESC_VERSION		1

typedef struct gfx_engine_desc {
	uint32_t ged_size;
	uint32_t ged_version;
	uint32_t ged_id;
	uint32_t ged_capabilities;
	uint32_t ged_priorities;
	uint32_t ged_max_queue_depth;
	uint32_t ged_max_active;
	uint32_t ged_reserved;
	char ged_name[GFX_ENGINE_NAME_MAX];
} gfx_engine_desc_t;

typedef struct gfx_accel_provider {
	uint32_t gac_size;
	uint32_t gac_version;
	uint32_t gac_capabilities;
	uint32_t gac_engine_count;
	const char *gac_name;
	const gfx_engine_desc_t *gac_engines;
} gfx_accel_provider_t;

#ifdef _KERNEL
extern int gfx_accel_provider_register(const gfx_accel_provider_t *);
extern int gfx_accel_provider_unregister(const gfx_accel_provider_t *);
#endif

#endif /* _SYS_GFX_GFX_ACCEL_PROVIDER_H */
