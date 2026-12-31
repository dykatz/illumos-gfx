/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GFX_GFX_EXPORT_H
#define	_SYS_GFX_GFX_EXPORT_H

#include <sys/types.h>
#include <sys/ioccom.h>

#define	GFX_EXPORT_VERSION	2

#define	GFX_EXPORT_TYPE_BO	1U
#define	GFX_EXPORT_TYPE_FENCE	2U
#define	GFX_EXPORT_TYPE_LEASE	3U
#define	GFX_EXPORT_TYPE_DELEGATION	4U

#define	GFX_EXPORT_RIGHT_READ	0x00000001U
#define	GFX_EXPORT_RIGHT_WRITE	0x00000002U
#define	GFX_EXPORT_RIGHT_MAP	0x00000004U
#define	GFX_EXPORT_RIGHT_EXPORT	0x00000008U
#define	GFX_EXPORT_RIGHT_IMPORT	0x00000010U
#define	GFX_EXPORT_RIGHT_WAIT	0x00000020U
#define	GFX_EXPORT_RIGHT_SIGNAL	0x00000040U
#define	GFX_EXPORT_RIGHT_LEASE	0x00000080U
#define	GFX_EXPORT_RIGHT_DELEGATE	0x00000100U

#define	GFX_EXPORT_BO_RIGHTS	\
	(GFX_EXPORT_RIGHT_READ | GFX_EXPORT_RIGHT_WRITE | \
	GFX_EXPORT_RIGHT_MAP | GFX_EXPORT_RIGHT_EXPORT | \
	GFX_EXPORT_RIGHT_IMPORT)
#define	GFX_EXPORT_FENCE_RIGHTS	\
	(GFX_EXPORT_RIGHT_WAIT | GFX_EXPORT_RIGHT_SIGNAL | \
	GFX_EXPORT_RIGHT_EXPORT | GFX_EXPORT_RIGHT_IMPORT)
#define	GFX_EXPORT_LEASE_RIGHTS	\
	(GFX_EXPORT_RIGHT_LEASE | GFX_EXPORT_RIGHT_EXPORT | \
	GFX_EXPORT_RIGHT_IMPORT)
#define	GFX_EXPORT_DELEGATION_RIGHTS	\
	(GFX_EXPORT_RIGHT_DELEGATE | GFX_EXPORT_RIGHT_EXPORT | \
	GFX_EXPORT_RIGHT_IMPORT)

typedef struct gfx_ioc_export {
	uint32_t gie_size;
	uint32_t gie_version;
	uint32_t gie_type;
	uint32_t gie_rights;
	uint32_t gie_object_id;
	int32_t gie_fd;
	uint32_t gie_handle;
} gfx_ioc_export_t;

typedef struct gfx_ioc_import {
	uint32_t gii_size;
	uint32_t gii_version;
	uint32_t gii_type;
	uint32_t gii_rights;
	uint32_t gii_object_id;
	int32_t gii_fd;
	uint32_t gii_handle;
} gfx_ioc_import_t;

#define	GFX_IOC_EXPORT	_IOWR('G', 0x10, gfx_ioc_export_t)
#define	GFX_IOC_IMPORT	_IOWR('G', 0x11, gfx_ioc_import_t)

#endif /* _SYS_GFX_GFX_EXPORT_H */
