/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_PROVIDER_H
#define	_SYS_GDI_GDI_PROVIDER_H

#include <sys/gdi/gdi.h>

#define	GDI_PROVIDER_VERSION	1

typedef enum gdi_provider_role {
	GDI_PROVIDER_ROLE_NONE = 0,
	GDI_PROVIDER_ROLE_DISPLAY = 1,
	GDI_PROVIDER_ROLE_ACCEL = 2
} gdi_provider_role_t;

#define	GDI_PROVIDER_EVENT_VERSION	1
#define	GDI_PROVIDER_EVENT_FLAG_NONE		0U
#define	GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY	0x00000001U
#define	GDI_PROVIDER_EVENT_FLAGS_MASK		\
	GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY

#define	GDI_PROVIDER_EVENT_STATE		1U
#define	GDI_PROVIDER_EVENT_RESET		2U
#define	GDI_PROVIDER_EVENT_WEDGED		3U
#define	GDI_PROVIDER_EVENT_RECOVERED		4U
#define	GDI_PROVIDER_EVENT_FAULT		5U
#define	GDI_PROVIDER_EVENT_CONSOLE_RESTORE_FAILED	6U
#define	GDI_PROVIDER_EVENT_FIRMWARE_DEGRADED	7U
#define	GDI_PROVIDER_EVENT_FIRMWARE_RECOVERED	8U

/*
 * Provider health event.  Providers report role state changes and reset,
 * fault and recovery events through gdi_accel_provider_event() or
 * gdi_display_provider_event() without holding any provider locks.  The core
 * validates role identity, transition legality and generation; gpe_generation
 * may be zero or the currently observed core generation.  No pointers,
 * client data or register contents belong in this structure.
 */
typedef struct gdi_provider_event {
	uint32_t gpe_size;
	uint32_t gpe_version;
	uint32_t gpe_type;
	uint32_t gpe_role;
	uint32_t gpe_state;
	uint32_t gpe_reason;
	uint32_t gpe_engine;
	uint32_t gpe_flags;
	uint64_t gpe_generation;
	uint64_t gpe_object_id;
	uint64_t gpe_reserved[2];
} gdi_provider_event_t;

#endif /* _SYS_GDI_GDI_PROVIDER_H */
