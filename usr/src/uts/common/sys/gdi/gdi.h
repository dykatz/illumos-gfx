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

/*
 * Provider role state and reason codes.  Display and accelerator roles are
 * independent even when a single provider backs both roles.  A role must be
 * ONLINE for new work; WEDGED and WITHDRAWN fail closed.
 */
#define	GDI_ROLE_STATE_NONE		0U
#define	GDI_ROLE_STATE_INITIALIZING	1U
#define	GDI_ROLE_STATE_ONLINE		2U
#define	GDI_ROLE_STATE_SUSPENDED	3U
#define	GDI_ROLE_STATE_RESETTING	4U
#define	GDI_ROLE_STATE_WEDGED		5U
#define	GDI_ROLE_STATE_WITHDRAWN	6U
#define	GDI_ROLE_STATE_DEAD		7U
#define	GDI_ROLE_STATE_RESUMING		8U

#define	GDI_ROLE_REASON_NONE			0U
#define	GDI_ROLE_REASON_RESET_FAILED		1U
#define	GDI_ROLE_REASON_ENGINE_STOP_FAILED	2U
#define	GDI_ROLE_REASON_TIMEOUT			3U
#define	GDI_ROLE_REASON_TEST_FAULT		4U
#define	GDI_ROLE_REASON_FIRMWARE_DEGRADED	5U
#define	GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED	6U
#define	GDI_ROLE_REASON_WITHDRAW		7U
#define	GDI_ROLE_REASON_SUSPEND			8U
#define	GDI_ROLE_REASON_RESUME			9U
#define	GDI_ROLE_REASON_RECOVERED		10U
#define	GDI_ROLE_REASON_OPERATOR		11U
#define	GDI_ROLE_REASON_REPEATED_RESET		12U
#define	GDI_ROLE_REASON_SUSPEND_FAILED		13U
#define	GDI_ROLE_REASON_RESUME_FAILED		14U

#define	GDI_ROLE_ENGINE_NONE		0xffffffffU

#define	GDI_PROVIDER_STATUS_VERSION	1

typedef struct gdi_ioc_provider_status {
	uint32_t gps_size;
	uint32_t gps_version;
	uint32_t gps_node_type;
	uint32_t gps_state;
	uint32_t gps_reason;
	uint32_t gps_instance;
	uint32_t gps_engine;
	uint32_t gps_reserved0;
	uint64_t gps_generation;
	uint64_t gps_reset_count;
	uint64_t gps_fault_count;
	uint64_t gps_wedged_count;
	uint64_t gps_recovered_count;
	uint64_t gps_quarantined_bytes;
	uint64_t gps_state_age_ns;
	uint64_t gps_reserved64[5];
} gdi_ioc_provider_status_t;

#define	GDI_IOC_PROVIDER_STATUS	_IOWR('G', 0x03, gdi_ioc_provider_status_t)

/*
 * Role-scoped suspend/resume control.  The ioctl applies to the role of the
 * node opened (display or accelerator).  Providers may supply optional
 * suspend/resume callbacks; unsupported shared-power combinations fail with
 * ENOTSUP while leaving the role ONLINE.  A successful suspend quiesces core
 * objects bound to the role and rejects new work until resume completes.
 */
#define	GDI_ROLE_POWER_VERSION		1
#define	GDI_ROLE_POWER_FLAG_NONE	0U
#define	GDI_ROLE_POWER_FLAGS_MASK	0U

typedef struct gdi_ioc_role_power {
	uint32_t grp_size;
	uint32_t grp_version;
	uint32_t grp_flags;
	uint32_t grp_reserved0;
	uint64_t grp_reserved1;
} gdi_ioc_role_power_t;

#define	GDI_IOC_ROLE_SUSPEND	_IOW('G', 0x04, gdi_ioc_role_power_t)
#define	GDI_IOC_ROLE_RESUME	_IOW('G', 0x05, gdi_ioc_role_power_t)

#endif /* _SYS_GDI_GDI_H */
