/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GFX_GFX_DISPLAY_H
#define	_SYS_GFX_GFX_DISPLAY_H

#include <sys/types.h>
#include <sys/ioccom.h>
#include <sys/gdi/gfx_sync.h>

/*
 * Display-controller objects and transactions.  Display nodes own topology
 * discovery, display ownership, atomic plane commits, scanout release and
 * display events; they never require an accelerator VM or render queue.
 */
#define	GFX_DISPLAY_VERSION		1
#define	GFX_DISPLAY_MAX_CONNECTORS	4
#define	GFX_DISPLAY_MAX_HEADS		4
#define	GFX_DISPLAY_MAX_PLANES		4
#define	GFX_DISPLAY_NAME_MAX		16
#define	GFX_DISPLAY_MAX_DEPS		4
#define	GFX_DISPLAY_MAX_COMMITS_PER_CLIENT	16U
#define	GFX_DISPLAY_MAX_COMMITS_GLOBAL	64U
#define	GFX_DISPLAY_DELAY_MAX_NS	GFX_SYNC_DELAY_MAX_NS

#define	GFX_DISPLAY_CONNECTOR_VIRTUAL	1U
#define	GFX_DISPLAY_CONNECTOR_VGA	2U
#define	GFX_DISPLAY_CONNECTOR_HDMI	3U
#define	GFX_DISPLAY_CONNECTOR_DISPLAYPORT	4U
#define	GFX_DISPLAY_CONNECTOR_DSI	5U

#define	GFX_DISPLAY_CONNECTOR_DISCONNECTED	0U
#define	GFX_DISPLAY_CONNECTOR_CONNECTED		1U
#define	GFX_DISPLAY_CONNECTOR_UNKNOWN		2U

#define	GFX_FORMAT_XRGB8888	0x00000001U
#define	GFX_FORMAT_ARGB8888	0x00000002U
#define	GFX_FORMAT_XBGR8888	0x00000004U
#define	GFX_FORMAT_MASK		\
	(GFX_FORMAT_XRGB8888 | GFX_FORMAT_ARGB8888 | GFX_FORMAT_XBGR8888)

typedef struct gfx_display_connector_desc {
	uint32_t gdcd_id;
	uint32_t gdcd_type;
	uint32_t gdcd_status;
	uint32_t gdcd_reserved;
	char gdcd_name[GFX_DISPLAY_NAME_MAX];
} gfx_display_connector_desc_t;

typedef struct gfx_display_head_desc {
	uint32_t gdhd_id;
	uint32_t gdhd_connector_id;
	uint32_t gdhd_max_width;
	uint32_t gdhd_max_height;
	uint32_t gdhd_capabilities;
	uint32_t gdhd_reserved[3];
} gfx_display_head_desc_t;

typedef struct gfx_display_plane_desc {
	uint32_t gdpd_id;
	uint32_t gdpd_head_id;
	uint32_t gdpd_formats;
	uint32_t gdpd_max_width;
	uint32_t gdpd_max_height;
	uint32_t gdpd_stride_align;
	uint32_t gdpd_reserved[2];
} gfx_display_plane_desc_t;

/*
 * Topology snapshot.  gdt_generation changes whenever display topology or
 * provider membership changes, allowing callers to detect stale snapshots.
 */
typedef struct gfx_ioc_display_topology {
	uint32_t gdt_size;
	uint32_t gdt_version;
	uint32_t gdt_generation;
	uint32_t gdt_connector_count;
	uint32_t gdt_head_count;
	uint32_t gdt_plane_count;
	uint32_t gdt_powered;
	uint32_t gdt_reserved0;
	gfx_display_connector_desc_t
	    gdt_connectors[GFX_DISPLAY_MAX_CONNECTORS];
	gfx_display_head_desc_t gdt_heads[GFX_DISPLAY_MAX_HEADS];
	gfx_display_plane_desc_t gdt_planes[GFX_DISPLAY_MAX_PLANES];
	uint64_t gdt_reserved1[4];
} gfx_ioc_display_topology_t;

/*
 * Display ownership is exclusive per display provider.  It is associated with
 * the open file description and is released automatically when the owning
 * open closes.  REVOKE performs an explicit handoff/revocation of the current
 * owner; ownership generation increases on every ownership change.
 */
#define	GFX_DISPLAY_OWNER_VERSION	2
#define	GFX_DISPLAY_OWNER_FLAG_NONE	0U
#define	GFX_DISPLAY_OWNER_FLAG_REVOKE	0x00000001U
#define	GFX_DISPLAY_OWNER_FLAG_LEASE	0x00000002U
#define	GFX_DISPLAY_OWNER_FLAGS_MASK	\
	(GFX_DISPLAY_OWNER_FLAG_REVOKE | GFX_DISPLAY_OWNER_FLAG_LEASE)

typedef struct gfx_ioc_display_owner {
	uint32_t gdo_size;
	uint32_t gdo_version;
	uint32_t gdo_flags;
	uint32_t gdo_generation;
	uint32_t gdo_present;
	uint32_t gdo_caller_owner;
	uint32_t gdo_powered;
	uint32_t gdo_active_scanouts;
	uint32_t gdo_reset_count;
	uint32_t gdo_lease_handle;
	uint32_t gdo_lease_object_id;
	uint32_t gdo_reserved[4];
} gfx_ioc_display_owner_t;

/*
 * Atomic display commit.  Each plane names a framebuffer view over a BO
 * handle.  A commit may consume input synchronization objects (for example an
 * accelerator render-completion fence) and always returns a core completion
 * fence and a scanout-release fence.  The release fence is signaled when the
 * committed buffer is no longer scanned out (superseded, disabled, reset or
 * provider withdrawal) so storage can be reused safely.
 *
 * VALIDATE_ONLY checks the transaction without creating objects or changing
 * scanout.  BLOCKING waits for input dependencies before accepting the
 * transaction.  TEST_* flags are controlled synthetic failure sources and are
 * not hardware evidence.
 */
#define	GFX_DISPLAY_COMMIT_VERSION	1
#define	GFX_DISPLAY_COMMIT_FLAG_NONE		0U
#define	GFX_DISPLAY_COMMIT_FLAG_VALIDATE	0x00000001U
#define	GFX_DISPLAY_COMMIT_FLAG_BLOCKING	0x00000002U
#define	GFX_DISPLAY_COMMIT_FLAG_TEST_DELAYED	0x00000004U
#define	GFX_DISPLAY_COMMIT_FLAG_TEST_FAIL	0x00000008U
#define	GFX_DISPLAY_COMMIT_FLAG_TEST_STUCK	0x00000010U
#define	GFX_DISPLAY_COMMIT_FLAG_TEST_MASK	\
	(GFX_DISPLAY_COMMIT_FLAG_TEST_DELAYED | \
	GFX_DISPLAY_COMMIT_FLAG_TEST_FAIL | \
	GFX_DISPLAY_COMMIT_FLAG_TEST_STUCK)
#define	GFX_DISPLAY_COMMIT_FLAGS_MASK	\
	(GFX_DISPLAY_COMMIT_FLAG_VALIDATE | \
	GFX_DISPLAY_COMMIT_FLAG_BLOCKING | \
	GFX_DISPLAY_COMMIT_FLAG_TEST_MASK)

#define	GFX_DISPLAY_STATE_PENDING	1U
#define	GFX_DISPLAY_STATE_ACTIVE	2U
#define	GFX_DISPLAY_STATE_COMPLETED	3U
#define	GFX_DISPLAY_STATE_ERROR		4U

typedef struct gfx_display_plane_state {
	uint32_t gdps_plane_id;
	uint32_t gdps_head_id;
	uint32_t gdps_format;
	uint32_t gdps_flags;
	uint32_t gdps_bo_handle;
	uint32_t gdps_width;
	uint32_t gdps_height;
	uint32_t gdps_reserved0;
	uint64_t gdps_stride;
	uint64_t gdps_offset;
} gfx_display_plane_state_t;

typedef struct gfx_ioc_display_commit {
	uint32_t gdc_size;
	uint32_t gdc_version;
	uint32_t gdc_flags;
	uint32_t gdc_plane_count;
	uint32_t gdc_dep_count;
	uint32_t gdc_handle;
	uint32_t gdc_commit_id;
	uint32_t gdc_state;
	uint32_t gdc_completion_fence_handle;
	uint32_t gdc_completion_fence_id;
	uint32_t gdc_release_fence_handle;
	uint32_t gdc_release_fence_id;
	uint64_t gdc_delay_ns;
	uint64_t gdc_timeout_ns;
	uint64_t gdc_dep_points[GFX_DISPLAY_MAX_DEPS];
	uint32_t gdc_dep_handles[GFX_DISPLAY_MAX_DEPS];
	gfx_display_plane_state_t gdc_planes[GFX_DISPLAY_MAX_PLANES];
	uint32_t gdc_reserved0;
	uint32_t gdc_reserved2;
	uint64_t gdc_reserved1[4];
} gfx_ioc_display_commit_t;

typedef struct gfx_ioc_display_commit_query {
	uint32_t gdcq_size;
	uint32_t gdcq_version;
	uint32_t gdcq_handle;
	uint32_t gdcq_commit_id;
	uint32_t gdcq_state;
	uint32_t gdcq_flags;
	uint32_t gdcq_plane_count;
	uint32_t gdcq_reserved0;
	uint64_t gdcq_reserved1;
} gfx_ioc_display_commit_query_t;

typedef struct gfx_ioc_display_commit_destroy {
	uint32_t gcd_size;
	uint32_t gcd_version;
	uint32_t gcd_handle;
	uint32_t gcd_reserved;
} gfx_ioc_display_commit_destroy_t;

#define	GFX_DISPLAY_POWER_OFF	0U
#define	GFX_DISPLAY_POWER_ON	1U

typedef struct gfx_ioc_display_power {
	uint32_t gdw_size;
	uint32_t gdw_version;
	uint32_t gdw_on;
	uint32_t gdw_reserved;
} gfx_ioc_display_power_t;

#define	GFX_DISPLAY_RESET_VERSION	1
#define	GFX_DISPLAY_RESET_FLAG_NONE	0U
#define	GFX_DISPLAY_RESET_FLAG_TEST_FAIL	0x00000001U
#define	GFX_DISPLAY_RESET_FLAGS_MASK	GFX_DISPLAY_RESET_FLAG_TEST_FAIL

typedef struct gfx_ioc_display_reset {
	uint32_t gdr_size;
	uint32_t gdr_version;
	uint32_t gdr_flags;
	uint32_t gdr_reserved;
} gfx_ioc_display_reset_t;

typedef struct gfx_ioc_display_disable {
	uint32_t gdd_size;
	uint32_t gdd_version;
	uint32_t gdd_reserved0;
	uint32_t gdd_reserved1;
} gfx_ioc_display_disable_t;

/*
 * Display leases delegate the right to acquire display ownership to another
 * display open (possibly in another process) through an exported lease FD.
 * A lease is bound to one display provider, never grants accelerator access,
 * and can be revoked by its creator or the current display owner.  Revocation
 * terminalizes pending/active commits and releases scanout if the lease holder
 * currently owns the display.
 */
#define	GFX_DISPLAY_LEASE_VERSION	1
#define	GFX_DISPLAY_LEASE_MAX_PER_CLIENT	16U
#define	GFX_DISPLAY_LEASE_MAX_GLOBAL	64U
#define	GFX_DISPLAY_LEASE_FLAG_NONE	0U
#define	GFX_DISPLAY_LEASE_FLAGS_MASK	0U
#define	GFX_DISPLAY_LEASE_STATE_ACTIVE	1U
#define	GFX_DISPLAY_LEASE_STATE_REVOKED	2U

typedef struct gfx_ioc_display_lease {
	uint32_t gdl_size;
	uint32_t gdl_version;
	uint32_t gdl_flags;
	uint32_t gdl_handle;
	uint32_t gdl_object_id;
	uint32_t gdl_state;
	uint32_t gdl_reserved0;
	uint32_t gdl_reserved1;
	uint64_t gdl_generation;
	uint64_t gdl_reserved2;
} gfx_ioc_display_lease_t;

/*
 * Event framing: every record carries size, version, type, per-open sequence
 * number and a CLOCK_MONOTONIC-equivalent nanosecond timestamp (gethrtime).
 * Queues are bounded; when full, new events are dropped, the dropped counter
 * increases and sequence numbers show the gap.  Reads are nonblocking and
 * return the events currently queued plus the dropped count since the last
 * read.  The display node is pollable: POLLIN while events are queued and
 * POLLERR after provider withdrawal.
 */
#define	GFX_DISPLAY_EVENT_VERSION	1
#define	GFX_DISPLAY_EVENT_QUEUE_MAX	32U
#define	GFX_DISPLAY_EVENT_READ_MAX	16U

#define	GFX_DISPLAY_EVENT_OWNER_CHANGED	1U
#define	GFX_DISPLAY_EVENT_COMMIT_COMPLETE	2U
#define	GFX_DISPLAY_EVENT_SCANOUT_RELEASE	3U
#define	GFX_DISPLAY_EVENT_POWER		4U
#define	GFX_DISPLAY_EVENT_RESET		5U
#define	GFX_DISPLAY_EVENT_DISPLAY_LOST	6U

typedef struct gfx_display_event {
	uint32_t gde_size;
	uint32_t gde_version;
	uint32_t gde_type;
	uint32_t gde_flags;
	uint64_t gde_sequence;
	uint64_t gde_timestamp_ns;
	uint64_t gde_object_id;
	uint64_t gde_data0;
	uint64_t gde_data1;
	uint64_t gde_reserved;
} gfx_display_event_t;

typedef struct gfx_ioc_display_event_read {
	uint32_t ger_size;
	uint32_t ger_version;
	uint32_t ger_count;
	uint32_t ger_dropped;
	uint32_t ger_reserved0;
	uint32_t ger_reserved1;
	uint32_t ger_reserved2;
	uint32_t ger_reserved3;
	gfx_display_event_t ger_events[GFX_DISPLAY_EVENT_READ_MAX];
} gfx_ioc_display_event_read_t;

#define	GFX_IOC_DISPLAY_TOPOLOGY	_IOWR('G', 0x50, \
	    gfx_ioc_display_topology_t)
#define	GFX_IOC_DISPLAY_OWNER_ACQUIRE	_IOWR('G', 0x51, \
	    gfx_ioc_display_owner_t)
#define	GFX_IOC_DISPLAY_OWNER_RELEASE	_IOWR('G', 0x52, \
	    gfx_ioc_display_owner_t)
#define	GFX_IOC_DISPLAY_OWNER_QUERY	_IOWR('G', 0x53, \
	    gfx_ioc_display_owner_t)
#define	GFX_IOC_DISPLAY_COMMIT	_IOWR('G', 0x54, \
	    gfx_ioc_display_commit_t)
#define	GFX_IOC_DISPLAY_COMMIT_QUERY	_IOWR('G', 0x55, \
	    gfx_ioc_display_commit_query_t)
#define	GFX_IOC_DISPLAY_COMMIT_DESTROY	_IOW('G', 0x56, \
	    gfx_ioc_display_commit_destroy_t)
#define	GFX_IOC_DISPLAY_SET_POWER	_IOW('G', 0x57, gfx_ioc_display_power_t)
#define	GFX_IOC_DISPLAY_RESET	_IOW('G', 0x58, gfx_ioc_display_reset_t)
#define	GFX_IOC_DISPLAY_DISABLE	_IOW('G', 0x59, gfx_ioc_display_disable_t)
#define	GFX_IOC_DISPLAY_EVENT_READ	_IOWR('G', 0x5a, \
	    gfx_ioc_display_event_read_t)
#define	GFX_IOC_DISPLAY_LEASE_CREATE	_IOWR('G', 0x5b, \
	    gfx_ioc_display_lease_t)
#define	GFX_IOC_DISPLAY_LEASE_QUERY	_IOWR('G', 0x5c, \
	    gfx_ioc_display_lease_t)
#define	GFX_IOC_DISPLAY_LEASE_REVOKE	_IOWR('G', 0x5d, \
	    gfx_ioc_display_lease_t)
#define	GFX_IOC_DISPLAY_LEASE_DESTROY	_IOW('G', 0x5e, \
	    gfx_ioc_display_lease_t)

#endif /* _SYS_GFX_GFX_DISPLAY_H */
