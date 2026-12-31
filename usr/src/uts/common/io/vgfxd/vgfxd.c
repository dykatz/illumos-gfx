/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Display-only synthetic provider built from the shared vgfx implementation.
 */
#define	VGFX_PROVIDER_PREFIX	"vgfxd"
#define	VGFX_ROLE_MASK		GDI_CAP_DISPLAY
#define	VGFX_DESCRIPTION	"synthetic gfx display provider"
#include "../vgfx/vgfx.c"
