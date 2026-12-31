/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_MEMORY_PROVIDER_H
#define	_SYS_GDI_GDI_MEMORY_PROVIDER_H

#include <sys/gdi/gdi_provider.h>

#define	GDI_MEMORY_DOMAIN_VERSION	4
#define	GDI_MEMORY_DOMAIN_NAME_MAX	32

#define	GDI_MEMORY_OWNER_CORE		0U
#define	GDI_MEMORY_OWNER_DISPLAY	1U
#define	GDI_MEMORY_OWNER_ACCEL		2U

#define	GDI_MEMORY_CAP_SYSTEM		0x00000001U
#define	GDI_MEMORY_CAP_DEVICE_LOCAL	0x00000002U
#define	GDI_MEMORY_CAP_DISPLAY_LOCAL	0x00000004U
#define	GDI_MEMORY_CAP_CPU_MAPPABLE	0x00000008U
#define	GDI_MEMORY_CAP_COHERENT		0x00000010U
#define	GDI_MEMORY_CAP_ALL		\
	(GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DEVICE_LOCAL | \
	GDI_MEMORY_CAP_DISPLAY_LOCAL | GDI_MEMORY_CAP_CPU_MAPPABLE | \
	GDI_MEMORY_CAP_COHERENT)

#define	GDI_MEMORY_IOMMU_NONE		0x00000000U
#define	GDI_MEMORY_IOMMU_IDENTITY	0x00000001U
#define	GDI_MEMORY_IOMMU_SHARED		0x00000002U
#define	GDI_MEMORY_IOMMU_COHERENT	0x00000004U
#define	GDI_MEMORY_IOMMU_ALL		\
	(GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED | \
	GDI_MEMORY_IOMMU_COHERENT)

#define	GDI_MEMORY_FAIL_NONE		0x00000000U
#define	GDI_MEMORY_FAIL_ALLOC		0x00000001U
#define	GDI_MEMORY_FAIL_ATTACH		0x00000002U
#define	GDI_MEMORY_FAIL_MAP		0x00000004U
#define	GDI_MEMORY_FAIL_ALL		\
	(GDI_MEMORY_FAIL_ALLOC | GDI_MEMORY_FAIL_ATTACH | \
	GDI_MEMORY_FAIL_MAP)

typedef struct gdi_memory_domain {
	uint32_t gmd_size;
	uint32_t gmd_version;
	uint32_t gmd_owner;
	uint32_t gmd_capabilities;
	const char *gmd_name;
	const char *gmd_provider;
	uint32_t gmd_import_capabilities;
	uint32_t gmd_alignment;
	uint64_t gmd_max_bytes;
	uint64_t gmd_max_address;
	uint64_t gmd_segment_limit;
	uint32_t gmd_iommu_capabilities;
	uint32_t gmd_iommu_requirements;
	uint32_t gmd_failure_flags;
	uint32_t gmd_reserved;
} gdi_memory_domain_t;

#ifdef _KERNEL
extern int gdi_memory_domain_register(const gdi_memory_domain_t *);
extern int gdi_memory_domain_unregister(const gdi_memory_domain_t *);
#endif

#endif /* _SYS_GDI_GDI_MEMORY_PROVIDER_H */
