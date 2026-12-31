/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GFX_GFX_H
#define	_SYS_GFX_GFX_H

#include <sys/types.h>
#include <sys/ioccom.h>

#define	GFX_UAPI_VERSION	4
#define	GFX_CAP_DISPLAY		0x00000001U
#define	GFX_CAP_RENDER		0x00000002U
#define	GFX_CAP_ALL		(GFX_CAP_DISPLAY | GFX_CAP_RENDER)

#define	GFX_NODE_NONE		0U
#define	GFX_NODE_DISPLAY	1U
#define	GFX_NODE_RENDER		2U

#define	GFX_PROVIDER_NAME_MAX	32

typedef struct gfx_ioc_query {
	uint32_t giq_size;
	uint32_t giq_version;
	uint32_t giq_capabilities;
	uint32_t giq_node_type;
	uint32_t giq_node_capabilities;
	uint32_t giq_instance;
	uint32_t giq_memory_domains;
	uint32_t giq_reserved;
	char giq_provider[GFX_PROVIDER_NAME_MAX];
} gfx_ioc_query_t;

#define	GFX_IOC_QUERY		_IOR('G', 0x00, gfx_ioc_query_t)
#define	GFX_IOC_DISPLAY_QUERY	_IOR('G', 0x01, gfx_ioc_query_t)
#define	GFX_IOC_ACCEL_QUERY	_IOR('G', 0x02, gfx_ioc_query_t)

#endif /* _SYS_GFX_GFX_H */
