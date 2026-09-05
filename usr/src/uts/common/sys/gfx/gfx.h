/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Oxide Computer Company */

#ifndef _SYS_GFX_GFX_H
#define	_SYS_GFX_GFX_H

#include <sys/types.h>
#include <sys/ioccom.h>

#define	GFX_UAPI_VERSION	1
#define	GFX_CAP_RENDER		0x00000001U
#define	GFX_CAP_DISPLAY		0x00000002U

typedef struct gfx_ioc_query {
	uint32_t giq_size;
	uint32_t giq_version;
	uint32_t giq_capabilities;
	uint32_t giq_reserved;
} gfx_ioc_query_t;

#define	GFX_IOC_QUERY	_IOR('G', 0x00, gfx_ioc_query_t)

#endif /* _SYS_GFX_GFX_H */
