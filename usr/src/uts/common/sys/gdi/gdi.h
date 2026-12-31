/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_H
#define	_SYS_GDI_GDI_H

#include <sys/types.h>
#include <sys/ioccom.h>

#define	GDI_UAPI_VERSION	4
#define	GDI_CAP_DISPLAY		0x00000001U
#define	GDI_CAP_RENDER		0x00000002U
#define	GDI_CAP_ALL		(GDI_CAP_DISPLAY | GDI_CAP_RENDER)

#define	GDI_NODE_NONE		0U
#define	GDI_NODE_DISPLAY	1U
#define	GDI_NODE_RENDER		2U

#define	GDI_PROVIDER_NAME_MAX	32

typedef struct gdi_ioc_query {
	uint32_t giq_size;
	uint32_t giq_version;
	uint32_t giq_capabilities;
	uint32_t giq_node_type;
	uint32_t giq_node_capabilities;
	uint32_t giq_instance;
	uint32_t giq_memory_domains;
	uint32_t giq_reserved;
	char giq_provider[GDI_PROVIDER_NAME_MAX];
} gdi_ioc_query_t;

#define	GDI_IOC_QUERY		_IOR('G', 0x00, gdi_ioc_query_t)
#define	GDI_IOC_DISPLAY_QUERY	_IOR('G', 0x01, gdi_ioc_query_t)
#define	GDI_IOC_ACCEL_QUERY	_IOR('G', 0x02, gdi_ioc_query_t)

#endif /* _SYS_GDI_GDI_H */
