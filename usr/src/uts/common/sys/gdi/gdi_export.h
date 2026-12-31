/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_EXPORT_H
#define	_SYS_GDI_GDI_EXPORT_H

#include <sys/types.h>
#include <sys/ioccom.h>

#define	GDI_EXPORT_VERSION	2

#define	GDI_EXPORT_TYPE_BO	1U
#define	GDI_EXPORT_TYPE_FENCE	2U
#define	GDI_EXPORT_TYPE_LEASE	3U
#define	GDI_EXPORT_TYPE_DELEGATION	4U

#define	GDI_EXPORT_RIGHT_READ	0x00000001U
#define	GDI_EXPORT_RIGHT_WRITE	0x00000002U
#define	GDI_EXPORT_RIGHT_MAP	0x00000004U
#define	GDI_EXPORT_RIGHT_EXPORT	0x00000008U
#define	GDI_EXPORT_RIGHT_IMPORT	0x00000010U
#define	GDI_EXPORT_RIGHT_WAIT	0x00000020U
#define	GDI_EXPORT_RIGHT_SIGNAL	0x00000040U
#define	GDI_EXPORT_RIGHT_LEASE	0x00000080U
#define	GDI_EXPORT_RIGHT_DELEGATE	0x00000100U

#define	GDI_EXPORT_BO_RIGHTS	\
	(GDI_EXPORT_RIGHT_READ | GDI_EXPORT_RIGHT_WRITE | \
	GDI_EXPORT_RIGHT_MAP | GDI_EXPORT_RIGHT_EXPORT | \
	GDI_EXPORT_RIGHT_IMPORT)
#define	GDI_EXPORT_FENCE_RIGHTS	\
	(GDI_EXPORT_RIGHT_WAIT | GDI_EXPORT_RIGHT_SIGNAL | \
	GDI_EXPORT_RIGHT_EXPORT | GDI_EXPORT_RIGHT_IMPORT)
#define	GDI_EXPORT_LEASE_RIGHTS	\
	(GDI_EXPORT_RIGHT_LEASE | GDI_EXPORT_RIGHT_EXPORT | \
	GDI_EXPORT_RIGHT_IMPORT)
#define	GDI_EXPORT_DELEGATION_RIGHTS	\
	(GDI_EXPORT_RIGHT_DELEGATE | GDI_EXPORT_RIGHT_EXPORT | \
	GDI_EXPORT_RIGHT_IMPORT)

typedef struct gdi_ioc_export {
	uint32_t gie_size;
	uint32_t gie_version;
	uint32_t gie_type;
	uint32_t gie_rights;
	uint32_t gie_object_id;
	int32_t gie_fd;
	uint32_t gie_handle;
} gdi_ioc_export_t;

typedef struct gdi_ioc_import {
	uint32_t gii_size;
	uint32_t gii_version;
	uint32_t gii_type;
	uint32_t gii_rights;
	uint32_t gii_object_id;
	int32_t gii_fd;
	uint32_t gii_handle;
} gdi_ioc_import_t;

#define	GDI_IOC_EXPORT	_IOWR('G', 0x10, gdi_ioc_export_t)
#define	GDI_IOC_IMPORT	_IOWR('G', 0x11, gdi_ioc_import_t)

#endif /* _SYS_GDI_GDI_EXPORT_H */
