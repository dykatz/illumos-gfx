/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_BO_H
#define	_SYS_GDI_GDI_BO_H

#include <sys/types.h>
#include <sys/ioccom.h>
#include <sys/gdi/gdi_memory_provider.h>

#define	GDI_BO_VERSION		1

/* Prototype accounting limits; final limits will be policy controlled. */
#define	GDI_BO_MAX_BYTES		(256ULL * 1024ULL * 1024ULL)
#define	GDI_BO_CLIENT_MAX_BYTES		(64ULL * 1024ULL * 1024ULL)

/*
 * mmap(2) on a display/render node uses the high 32 bits of the offset for
 * the per-open BO handle and the low 32 bits for a page-aligned BO offset.
 * The handle, rather than the canonical object ID, is required so mapping
 * authority is checked against the caller's open file description.
 */
#define	GDI_BO_MMAP_SHIFT		32
#define	GDI_BO_HANDLE_MAX		0x7fffffffU
#define	GDI_BO_MMAP_OFFSET(handle)	((uint64_t)(handle) << \
	GDI_BO_MMAP_SHIFT)
#define	GDI_BO_MMAP_HANDLE(off)		((uint32_t)((uint64_t)(off) >> \
	GDI_BO_MMAP_SHIFT))
#define	GDI_BO_MMAP_BO_OFFSET(off)	((uint32_t)((uint64_t)(off) & \
	0xffffffffU))

#define	GDI_BO_FLAG_NONE		0U

/*
 * Gate C synthetic reference flags.  These stand in for display scanout and
 * accelerator job references until those first-class objects exist; they pin
 * the BO, memory domain and provider role exactly like real attachments.
 */
#define	GDI_BO_ATTACH_SYNTHETIC_SCANOUT	0x00000001U
#define	GDI_BO_ATTACH_SYNTHETIC_JOB	0x00000002U
#define	GDI_BO_ATTACH_SYNTHETIC_MASK	\
	(GDI_BO_ATTACH_SYNTHETIC_SCANOUT | GDI_BO_ATTACH_SYNTHETIC_JOB)

typedef struct gdi_ioc_bo_create {
	uint32_t gbc_size;
	uint32_t gbc_version;
	uint32_t gbc_rights;
	uint32_t gbc_flags;
	uint64_t gbc_bytes;
	uint64_t gbc_alloc_size;
	uint64_t gbc_mmap_offset;
	uint32_t gbc_handle;
	uint32_t gbc_object_id;
	char gbc_domain[GDI_MEMORY_DOMAIN_NAME_MAX];
	uint32_t gbc_reserved[2];
} gdi_ioc_bo_create_t;

typedef struct gdi_ioc_bo_query {
	uint32_t gbq_size;
	uint32_t gbq_version;
	uint32_t gbq_handle;
	uint32_t gbq_object_id;
	uint32_t gbq_rights;
	uint32_t gbq_flags;
	uint32_t gbq_attachments;
	uint32_t gbq_mappings;
	uint64_t gbq_bytes;
	uint64_t gbq_alloc_size;
	uint64_t gbq_mmap_offset;
	char gbq_domain[GDI_MEMORY_DOMAIN_NAME_MAX];
	uint32_t gbq_reserved[2];
} gdi_ioc_bo_query_t;

typedef struct gdi_ioc_bo_destroy {
	uint32_t gbd_size;
	uint32_t gbd_version;
	uint32_t gbd_handle;
	uint32_t gbd_reserved;
} gdi_ioc_bo_destroy_t;

typedef struct gdi_ioc_bo_attach {
	uint32_t gba_size;
	uint32_t gba_version;
	uint32_t gba_handle;
	uint32_t gba_flags;
	uint32_t gba_attachment_id;
	uint32_t gba_object_id;
	char gba_domain[GDI_MEMORY_DOMAIN_NAME_MAX];
	uint64_t gba_reserved;
} gdi_ioc_bo_attach_t;

typedef struct gdi_ioc_bo_detach {
	uint32_t gbx_size;
	uint32_t gbx_version;
	uint32_t gbx_attachment_id;
	uint32_t gbx_reserved;
} gdi_ioc_bo_detach_t;

typedef struct gdi_ioc_bo_accounting {
	uint32_t gbz_size;
	uint32_t gbz_version;
	char gbz_domain[GDI_MEMORY_DOMAIN_NAME_MAX];
	uint64_t gbz_client_bytes;
	uint64_t gbz_domain_bytes;
	uint64_t gbz_global_bytes;
	uint32_t gbz_client_handles;
	uint32_t gbz_client_attachments;
	uint32_t gbz_domain_bos;
	uint32_t gbz_domain_attachments;
	uint32_t gbz_domain_mappings;
	uint32_t gbz_global_bos;
	uint64_t gbz_zone_bytes;
	uint32_t gbz_zone_bos;
	uint32_t gbz_reserved;
} gdi_ioc_bo_accounting_t;

#define	GDI_IOC_BO_CREATE	_IOWR('G', 0x20, gdi_ioc_bo_create_t)
#define	GDI_IOC_BO_QUERY	_IOWR('G', 0x21, gdi_ioc_bo_query_t)
#define	GDI_IOC_BO_DESTROY	_IOW('G', 0x22, gdi_ioc_bo_destroy_t)
#define	GDI_IOC_BO_ATTACH	_IOWR('G', 0x23, gdi_ioc_bo_attach_t)
#define	GDI_IOC_BO_DETACH	_IOW('G', 0x24, gdi_ioc_bo_detach_t)
#define	GDI_IOC_BO_ACCOUNTING	_IOWR('G', 0x25, gdi_ioc_bo_accounting_t)

/*
 * Role-aware zone accounting and quota query.  The query is restricted to
 * the caller's zone; gza_zoneid is an output field on entry and must be zero
 * or the caller's zone ID.  Display and accelerator BO charges are tracked
 * separately and are not released by export/import or provider withdrawal;
 * they are released only when the final BO reference drops.
 */
#define	GDI_ZONE_ACCOUNTING_VERSION	1
#define	GDI_ZONE_ACCOUNTING_FLAG_NONE	0U

typedef struct gdi_ioc_zone_accounting {
	uint32_t gza_size;
	uint32_t gza_version;
	uint32_t gza_zoneid;
	uint32_t gza_flags;
	uint64_t gza_bo_bytes;
	uint64_t gza_bo_limit_bytes;
	uint64_t gza_display_bo_bytes;
	uint64_t gza_display_bo_limit_bytes;
	uint64_t gza_accel_bo_bytes;
	uint64_t gza_accel_bo_limit_bytes;
	uint32_t gza_bo_count;
	uint32_t gza_bo_limit_count;
	uint32_t gza_display_bo_count;
	uint32_t gza_display_bo_limit_count;
	uint32_t gza_accel_bo_count;
	uint32_t gza_accel_bo_limit_count;
	uint32_t gza_delegation_count;
	uint32_t gza_delegation_limit_count;
	uint64_t gza_denied_bo;
	uint64_t gza_denied_delegation;
	uint64_t gza_reserved[2];
} gdi_ioc_zone_accounting_t;

#define	GDI_IOC_ZONE_ACCOUNTING	_IOWR('G', 0x26, gdi_ioc_zone_accounting_t)

#endif /* _SYS_GDI_GDI_BO_H */
