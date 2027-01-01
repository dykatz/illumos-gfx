/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_SYNC_H
#define	_SYS_GDI_GDI_SYNC_H

#include <sys/types.h>
#include <sys/ioccom.h>
#include <sys/gdi/gdi_export.h>

#define	GDI_SYNC_VERSION	1

/*
 * Synchronization object kinds.  Fences are one-shot completion objects with
 * immutable terminal status; only the core (on behalf of a provider) may
 * signal them.  Binary sync objects are mutable and may be signaled and reset
 * by their owner.  Timelines carry monotonically increasing points.
 */
#define	GDI_SYNC_KIND_FENCE		1U
#define	GDI_SYNC_KIND_BINARY		2U
#define	GDI_SYNC_KIND_TIMELINE		3U

#define	GDI_SYNC_STATUS_UNSIGNALED	0U
#define	GDI_SYNC_STATUS_SIGNALED	1U
#define	GDI_SYNC_STATUS_ERROR		2U

/*
 * Gate D controlled test completion source.  A fence created with the
 * TEST_DELAYED flag is completed by the core after the requested delay.  This
 * stands in for provider-certified completion until real submission exists
 * and must never be presented as hardware execution evidence.
 */
#define	GDI_SYNC_FLAG_NONE		0U
#define	GDI_SYNC_FLAG_TEST_DELAYED	0x00000001U
#define	GDI_SYNC_FLAG_TEST_MASK		GDI_SYNC_FLAG_TEST_DELAYED

#define	GDI_SYNC_DELAY_MAX_NS	(60ULL * 1000ULL * 1000ULL * 1000ULL)

#define	GDI_SYNC_MAX_PER_CLIENT	128U
#define	GDI_SYNC_MAX_GLOBAL	512U

#define	GDI_SYNC_WAIT_ANY	0x00000001U
#define	GDI_SYNC_WAIT_ALL	0x00000002U
#define	GDI_SYNC_WAIT_FLAGS_MASK (GDI_SYNC_WAIT_ANY | GDI_SYNC_WAIT_ALL)
#define	GDI_SYNC_WAIT_MAX	8U
#define	GDI_SYNC_WAIT_INFINITE	((uint64_t)-1)

typedef struct gdi_ioc_sync_create {
	uint32_t gsc_size;
	uint32_t gsc_version;
	uint32_t gsc_kind;
	uint32_t gsc_flags;
	uint32_t gsc_rights;
	uint32_t gsc_handle;
	uint32_t gsc_object_id;
	uint32_t gsc_reserved0;
	uint64_t gsc_signal_delay_ns;
	uint64_t gsc_reserved1;
} gdi_ioc_sync_create_t;

/*
 * Shared by the signal, reset and error ioctls.  The point field is only
 * meaningful for timeline signal; reset and error require it to be zero.
 */
typedef struct gdi_ioc_sync_signal {
	uint32_t gss_size;
	uint32_t gss_version;
	uint32_t gss_handle;
	uint32_t gss_flags;
	uint64_t gss_point;
	uint64_t gss_reserved;
} gdi_ioc_sync_signal_t;

typedef struct gdi_ioc_sync_query {
	uint32_t gsq_size;
	uint32_t gsq_version;
	uint32_t gsq_handle;
	uint32_t gsq_kind;
	uint32_t gsq_status;
	uint32_t gsq_reserved0;
	uint64_t gsq_point;
	uint64_t gsq_pending;
	uint64_t gsq_reserved1;
} gdi_ioc_sync_query_t;

typedef struct gdi_ioc_sync_destroy {
	uint32_t gsd_size;
	uint32_t gsd_version;
	uint32_t gsd_handle;
	uint32_t gsd_reserved;
} gdi_ioc_sync_destroy_t;

typedef struct gdi_ioc_sync_wait_ent {
	uint32_t gswe_handle;
	uint32_t gswe_reserved;
	uint64_t gswe_point;
} gdi_ioc_sync_wait_ent_t;

typedef struct gdi_ioc_sync_wait {
	uint32_t gsw_size;
	uint32_t gsw_version;
	uint32_t gsw_flags;
	uint32_t gsw_count;
	uint64_t gsw_timeout_ns;
	uint32_t gsw_index;
	uint32_t gsw_reserved0;
	gdi_ioc_sync_wait_ent_t gsw_entries[GDI_SYNC_WAIT_MAX];
	uint64_t gsw_reserved1;
} gdi_ioc_sync_wait_t;

#define	GDI_IOC_SYNC_CREATE	_IOWR('G', 0x30, gdi_ioc_sync_create_t)
#define	GDI_IOC_SYNC_SIGNAL	_IOW('G', 0x31, gdi_ioc_sync_signal_t)
#define	GDI_IOC_SYNC_RESET	_IOW('G', 0x32, gdi_ioc_sync_signal_t)
#define	GDI_IOC_SYNC_ERROR	_IOW('G', 0x33, gdi_ioc_sync_signal_t)
#define	GDI_IOC_SYNC_QUERY	_IOWR('G', 0x34, gdi_ioc_sync_query_t)
#define	GDI_IOC_SYNC_WAIT	_IOWR('G', 0x35, gdi_ioc_sync_wait_t)
#define	GDI_IOC_SYNC_DESTROY	_IOW('G', 0x36, gdi_ioc_sync_destroy_t)

#endif /* _SYS_GDI_GDI_SYNC_H */
