/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_DISPLAY_H
#define	_SYS_GDI_GDI_DISPLAY_H

#include <sys/types.h>
#include <sys/ioccom.h>
#include <sys/gdi/gdi_sync.h>

/*
 * Display-controller objects and transactions.  Display nodes own topology
 * discovery, display ownership, atomic plane commits, scanout release and
 * display events; they never require an accelerator VM or render queue.
 */
#define	GDI_DISPLAY_VERSION		1
#define	GDI_DISPLAY_MAX_CONNECTORS	4
#define	GDI_DISPLAY_MAX_HEADS		4
#define	GDI_DISPLAY_MAX_PLANES		4
#define	GDI_DISPLAY_MAX_MODES		16U
#define	GDI_DISPLAY_NAME_MAX		16
#define	GDI_DISPLAY_MAX_DEPS		4
#define	GDI_DISPLAY_MAX_COMMITS_PER_CLIENT	16U
#define	GDI_DISPLAY_MAX_COMMITS_GLOBAL	64U
#define	GDI_DISPLAY_DELAY_MAX_NS	GDI_SYNC_DELAY_MAX_NS

#define	GDI_DISPLAY_CONNECTOR_VIRTUAL	1U
#define	GDI_DISPLAY_CONNECTOR_VGA	2U
#define	GDI_DISPLAY_CONNECTOR_HDMI	3U
#define	GDI_DISPLAY_CONNECTOR_DISPLAYPORT	4U
#define	GDI_DISPLAY_CONNECTOR_DSI	5U

#define	GDI_DISPLAY_CONNECTOR_DISCONNECTED	0U
#define	GDI_DISPLAY_CONNECTOR_CONNECTED		1U
#define	GDI_DISPLAY_CONNECTOR_UNKNOWN		2U

#define	GDI_FORMAT_XRGB8888	0x00000001U
#define	GDI_FORMAT_ARGB8888	0x00000002U
#define	GDI_FORMAT_XBGR8888	0x00000004U
#define	GDI_FORMAT_MASK		\
	(GDI_FORMAT_XRGB8888 | GDI_FORMAT_ARGB8888 | GDI_FORMAT_XBGR8888)

/*
 * Extended full-display formats.  These are valid in the v2 display
 * contract and in provider plane capability descriptors; the v1 contract
 * keeps its original three-format mask for compatibility.
 */
#define	GDI_FORMAT_XRGB2101010		0x00000008U
#define	GDI_FORMAT_ARGB2101010		0x00000010U
#define	GDI_FORMAT_XBGR2101010		0x00000020U
#define	GDI_FORMAT_YUV444_8		0x00000040U
#define	GDI_FORMAT_YUV444_10		0x00000080U
#define	GDI_FORMAT_YUV422_8		0x00000100U
#define	GDI_FORMAT_YUV420_8		0x00000200U
#define	GDI_FORMAT_YUV420_10		0x00000400U
#define	GDI_FORMAT_XRGB16161616		0x00000800U
#define	GDI_FORMAT_EXT_MASK		\
	(GDI_FORMAT_XRGB2101010 | GDI_FORMAT_ARGB2101010 | \
	GDI_FORMAT_XBGR2101010 | GDI_FORMAT_YUV444_8 | \
	GDI_FORMAT_YUV444_10 | GDI_FORMAT_YUV422_8 | \
	GDI_FORMAT_YUV420_8 | GDI_FORMAT_YUV420_10 | \
	GDI_FORMAT_XRGB16161616)
#define	GDI_FORMAT_ALL_MASK		(GDI_FORMAT_MASK | GDI_FORMAT_EXT_MASK)

#define	GDI_COLOR_SPACE_RGB		0U
#define	GDI_COLOR_SPACE_YCBCR444	1U
#define	GDI_COLOR_SPACE_YCBCR422	2U
#define	GDI_COLOR_SPACE_YCBCR420	3U
#define	GDI_COLOR_SPACE_MASK		0x3U

#define	GDI_COLORIMETRY_BT601		0U
#define	GDI_COLORIMETRY_BT709		1U
#define	GDI_COLORIMETRY_BT2020		2U
#define	GDI_COLORIMETRY_MASK		0x3U

#define	GDI_TRANSFER_SDR		0U
#define	GDI_TRANSFER_PQ			1U
#define	GDI_TRANSFER_HLG		2U
#define	GDI_TRANSFER_MASK		0x3U

#define	GDI_ROTATION_NONE		0U
#define	GDI_ROTATION_90			1U
#define	GDI_ROTATION_180		2U
#define	GDI_ROTATION_270		3U
#define	GDI_ROTATION_FLIP_H		4U
#define	GDI_ROTATION_FLIP_V		8U
#define	GDI_ROTATION_MASK		0xfU

#define	GDI_DISPLAY_PLANE_FLAG_NONE	0U
#define	GDI_DISPLAY_PLANE_FLAG_PRIMARY	0x00000001U
#define	GDI_DISPLAY_PLANE_FLAG_CURSOR	0x00000002U
#define	GDI_DISPLAY_PLANE_FLAG_OVERLAY	0x00000004U
#define	GDI_DISPLAY_PLANE_FLAG_ALPHA	0x00000008U
#define	GDI_DISPLAY_PLANE_FLAG_PREMULT	0x00000010U
#define	GDI_DISPLAY_PLANE_FLAGS_MASK	0x0000001fU

#define	GDI_DISPLAY_HEAD_FLAG_NONE	0U
#define	GDI_DISPLAY_HEAD_FLAG_VRR	0x00000001U
#define	GDI_DISPLAY_HEAD_FLAG_HDR	0x00000002U
#define	GDI_DISPLAY_HEAD_FLAGS_MASK	0x00000003U

#define	GDI_DISPLAY_HDR_FLAG_NONE	0U
#define	GDI_DISPLAY_HDR_FLAG_STATIC	0x00000001U
#define	GDI_DISPLAY_HDR_FLAG_DYNAMIC	0x00000002U
#define	GDI_DISPLAY_HDR_FLAGS_MASK	0x00000003U

/*
 * Display mode descriptors reported by a provider for a connector.  Timing
 * fields are explicit (not an opaque mode index) so userspace and the core
 * can validate a commit against the provider's actual timing model.  The
 * pixel clock is in kHz; refresh is the nominal progressive frame rate in Hz.
 */
#define	GDI_DISPLAY_MODES_VERSION	1
#define	GDI_DISPLAY_MODE_FLAG_INTERLACED	0x00000001U
#define	GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE	0x00000002U
#define	GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE	0x00000004U
#define	GDI_DISPLAY_MODE_FLAG_PREFERRED		0x00000008U
#define	GDI_DISPLAY_MODE_FLAGS_MASK		\
	(GDI_DISPLAY_MODE_FLAG_INTERLACED | \
	GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE | \
	GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE | \
	GDI_DISPLAY_MODE_FLAG_PREFERRED)

typedef struct gdi_display_mode_desc {
	uint32_t gdmd_id;
	uint32_t gdmd_connector_id;
	uint32_t gdmd_flags;
	uint32_t gdmd_width;
	uint32_t gdmd_height;
	uint32_t gdmd_refresh_hz;
	uint32_t gdmd_pixel_clock_khz;
	uint32_t gdmd_htotal;
	uint32_t gdmd_hblank;
	uint32_t gdmd_hsync_start;
	uint32_t gdmd_hsync_end;
	uint32_t gdmd_vtotal;
	uint32_t gdmd_vblank;
	uint32_t gdmd_vsync_start;
	uint32_t gdmd_vsync_end;
	uint32_t gdmd_reserved0;
	uint32_t gdmd_reserved1;
} gdi_display_mode_desc_t;

typedef struct gdi_ioc_display_modes {
	uint32_t gdm_size;
	uint32_t gdm_version;
	uint32_t gdm_connector_id;
	uint32_t gdm_count;
	uint32_t gdm_reserved0[4];
	gdi_display_mode_desc_t gdm_modes[GDI_DISPLAY_MAX_MODES];
} gdi_ioc_display_modes_t;

/*
 * Display audio endpoint capability query.  The provider reports connector
 * audio support as an ELD (EDID-Like Data) blob plus parsed summary fields.
 * This is display-side state only; connecting an audio driver is a separate
 * consumer contract.  The raw ELD is capped at the HDA ELD buffer maximum.
 */
#define	GDI_DISPLAY_AUDIO_VERSION	1
#define	GDI_DISPLAY_AUDIO_ELD_MAX	96U
#define	GDI_DISPLAY_AUDIO_FLAG_PRESENT		0x00000001U
#define	GDI_DISPLAY_AUDIO_FLAG_ELD_VALID	0x00000002U
#define	GDI_DISPLAY_AUDIO_FLAGS_MASK		\
	(GDI_DISPLAY_AUDIO_FLAG_PRESENT | \
	GDI_DISPLAY_AUDIO_FLAG_ELD_VALID)

#define	GDI_DISPLAY_AUDIO_RATE_32K	(1U << 0)
#define	GDI_DISPLAY_AUDIO_RATE_44K1	(1U << 1)
#define	GDI_DISPLAY_AUDIO_RATE_48K	(1U << 2)
#define	GDI_DISPLAY_AUDIO_RATE_88K2	(1U << 3)
#define	GDI_DISPLAY_AUDIO_RATE_96K	(1U << 4)
#define	GDI_DISPLAY_AUDIO_RATE_176K4	(1U << 5)
#define	GDI_DISPLAY_AUDIO_RATE_192K	(1U << 6)
#define	GDI_DISPLAY_AUDIO_RATE_MASK	0x7fU

/*
 * CEA-861 audio format codes are represented as a bitmask with bit N set
 * for format code N (1 = LPCM, 2 = AC-3, ...).  Format code 0 is reserved.
 */
#define	GDI_DISPLAY_AUDIO_FORMAT_LPCM	(1U << 1)
#define	GDI_DISPLAY_AUDIO_FORMATS_MASK	0x0000fffeU
#define	GDI_DISPLAY_AUDIO_SPEAKER_MASK	0x7fU
#define	GDI_DISPLAY_AUDIO_MAX_CHANNELS	32U

typedef struct gdi_display_audio_desc {
	uint32_t gdad_flags;
	uint32_t gdad_eld_size;
	uint32_t gdad_sad_count;
	uint32_t gdad_speaker_mask;
	uint32_t gdad_max_channels;
	uint32_t gdad_sample_rates;
	uint32_t gdad_formats;
	uint32_t gdad_reserved0;
	uint8_t gdad_eld[GDI_DISPLAY_AUDIO_ELD_MAX];
} gdi_display_audio_desc_t;

typedef struct gdi_ioc_display_audio {
	uint32_t gda_size;
	uint32_t gda_version;
	uint32_t gda_connector_id;
	uint32_t gda_flags;
	uint32_t gda_eld_size;
	uint32_t gda_sad_count;
	uint32_t gda_speaker_mask;
	uint32_t gda_max_channels;
	uint32_t gda_sample_rates;
	uint32_t gda_formats;
	uint32_t gda_reserved0;
	uint32_t gda_reserved1;
	uint32_t gda_reserved2;
	uint8_t gda_eld[GDI_DISPLAY_AUDIO_ELD_MAX];
} gdi_ioc_display_audio_t;

/*
 * Display role counters for operational observability.  Counters are
 * per-provider-instance and monotonic except for instantaneous fields
 * (pending/active commits and active scanouts).  No kernel pointers or
 * client-identifying data are exposed.
 */
#define	GDI_DISPLAY_STATS_VERSION	1

typedef struct gdi_ioc_display_stats {
	uint32_t gdst_size;
	uint32_t gdst_version;
	uint32_t gdst_reserved0;
	uint32_t gdst_reserved1;
	uint32_t gdst_topology_generation;
	uint32_t gdst_owner_present;
	uint32_t gdst_powered;
	uint32_t gdst_active_scanouts;
	uint32_t gdst_reset_count;
	uint32_t gdst_commits_pending;
	uint32_t gdst_commits_active;
	uint32_t gdst_event_queue_peak;
	uint64_t gdst_commits_created;
	uint64_t gdst_commits_completed;
	uint64_t gdst_commits_failed;
	uint64_t gdst_power_off_count;
	uint64_t gdst_leases_revoked;
	uint64_t gdst_events_dropped;
	uint64_t gdst_reserved64[2];
} gdi_ioc_display_stats_t;

typedef struct gdi_display_connector_desc {
	uint32_t gdcd_id;
	uint32_t gdcd_type;
	uint32_t gdcd_status;
	uint32_t gdcd_reserved;
	char gdcd_name[GDI_DISPLAY_NAME_MAX];
} gdi_display_connector_desc_t;

typedef struct gdi_display_head_desc {
	uint32_t gdhd_id;
	uint32_t gdhd_connector_id;
	uint32_t gdhd_max_width;
	uint32_t gdhd_max_height;
	uint32_t gdhd_capabilities;
	uint32_t gdhd_reserved[3];
} gdi_display_head_desc_t;

typedef struct gdi_display_plane_desc {
	uint32_t gdpd_id;
	uint32_t gdpd_head_id;
	uint32_t gdpd_formats;
	uint32_t gdpd_max_width;
	uint32_t gdpd_max_height;
	uint32_t gdpd_stride_align;
	uint32_t gdpd_reserved[2];
} gdi_display_plane_desc_t;

/*
 * Topology snapshot.  gdt_generation changes whenever display topology or
 * provider membership changes, allowing callers to detect stale snapshots.
 */
typedef struct gdi_ioc_display_topology {
	uint32_t gdt_size;
	uint32_t gdt_version;
	uint32_t gdt_generation;
	uint32_t gdt_connector_count;
	uint32_t gdt_head_count;
	uint32_t gdt_plane_count;
	uint32_t gdt_powered;
	uint32_t gdt_reserved0;
	gdi_display_connector_desc_t
	    gdt_connectors[GDI_DISPLAY_MAX_CONNECTORS];
	gdi_display_head_desc_t gdt_heads[GDI_DISPLAY_MAX_HEADS];
	gdi_display_plane_desc_t gdt_planes[GDI_DISPLAY_MAX_PLANES];
	uint64_t gdt_reserved1[4];
} gdi_ioc_display_topology_t;

/*
 * Display ownership is exclusive per display provider.  It is associated with
 * the open file description and is released automatically when the owning
 * open closes.  REVOKE performs an explicit handoff/revocation of the current
 * owner; ownership generation increases on every ownership change.
 */
#define	GDI_DISPLAY_OWNER_VERSION	2
#define	GDI_DISPLAY_OWNER_FLAG_NONE	0U
#define	GDI_DISPLAY_OWNER_FLAG_REVOKE	0x00000001U
#define	GDI_DISPLAY_OWNER_FLAG_LEASE	0x00000002U
#define	GDI_DISPLAY_OWNER_FLAGS_MASK	\
	(GDI_DISPLAY_OWNER_FLAG_REVOKE | GDI_DISPLAY_OWNER_FLAG_LEASE)

typedef struct gdi_ioc_display_owner {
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
} gdi_ioc_display_owner_t;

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
 * transaction.  gdps_mode_id selects the connector's provider-reported mode
 * descriptor (zero selects mode 0); providers validate that the plane timing
 * and layout match that descriptor.  TEST_* flags are controlled synthetic
 * failure sources and are not hardware evidence.
 */
#define	GDI_DISPLAY_COMMIT_VERSION	1
#define	GDI_DISPLAY_COMMIT_FLAG_NONE		0U
#define	GDI_DISPLAY_COMMIT_FLAG_VALIDATE	0x00000001U
#define	GDI_DISPLAY_COMMIT_FLAG_BLOCKING	0x00000002U
#define	GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED	0x00000004U
#define	GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL	0x00000008U
#define	GDI_DISPLAY_COMMIT_FLAG_TEST_STUCK	0x00000010U
#define	GDI_DISPLAY_COMMIT_FLAG_TEST_MASK	\
	(GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED | \
	GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL | \
	GDI_DISPLAY_COMMIT_FLAG_TEST_STUCK)
#define	GDI_DISPLAY_COMMIT_FLAGS_MASK	\
	(GDI_DISPLAY_COMMIT_FLAG_VALIDATE | \
	GDI_DISPLAY_COMMIT_FLAG_BLOCKING | \
	GDI_DISPLAY_COMMIT_FLAG_TEST_MASK)

#define	GDI_DISPLAY_STATE_PENDING	1U
#define	GDI_DISPLAY_STATE_ACTIVE	2U
#define	GDI_DISPLAY_STATE_COMPLETED	3U
#define	GDI_DISPLAY_STATE_ERROR		4U

typedef struct gdi_display_plane_state {
	uint32_t gdps_plane_id;
	uint32_t gdps_head_id;
	uint32_t gdps_format;
	uint32_t gdps_flags;
	uint32_t gdps_bo_handle;
	uint32_t gdps_width;
	uint32_t gdps_height;
	uint32_t gdps_mode_id;
	uint64_t gdps_stride;
	uint64_t gdps_offset;
} gdi_display_plane_state_t;

typedef struct gdi_ioc_display_commit {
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
	uint64_t gdc_dep_points[GDI_DISPLAY_MAX_DEPS];
	uint32_t gdc_dep_handles[GDI_DISPLAY_MAX_DEPS];
	gdi_display_plane_state_t gdc_planes[GDI_DISPLAY_MAX_PLANES];
	uint32_t gdc_reserved0;
	uint32_t gdc_reserved2;
	uint64_t gdc_reserved1[4];
} gdi_ioc_display_commit_t;

typedef struct gdi_ioc_display_commit_query {
	uint32_t gdcq_size;
	uint32_t gdcq_version;
	uint32_t gdcq_handle;
	uint32_t gdcq_commit_id;
	uint32_t gdcq_state;
	uint32_t gdcq_flags;
	uint32_t gdcq_plane_count;
	uint32_t gdcq_reserved0;
	uint64_t gdcq_reserved1;
} gdi_ioc_display_commit_query_t;

typedef struct gdi_ioc_display_commit_destroy {
	uint32_t gcd_size;
	uint32_t gcd_version;
	uint32_t gcd_handle;
	uint32_t gcd_reserved;
} gdi_ioc_display_commit_destroy_t;

#define	GDI_DISPLAY_POWER_OFF	0U
#define	GDI_DISPLAY_POWER_ON	1U

typedef struct gdi_ioc_display_power {
	uint32_t gdw_size;
	uint32_t gdw_version;
	uint32_t gdw_on;
	uint32_t gdw_reserved;
} gdi_ioc_display_power_t;

#define	GDI_DISPLAY_RESET_VERSION	1
#define	GDI_DISPLAY_RESET_FLAG_NONE	0U
#define	GDI_DISPLAY_RESET_FLAG_TEST_FAIL	0x00000001U
#define	GDI_DISPLAY_RESET_FLAGS_MASK	GDI_DISPLAY_RESET_FLAG_TEST_FAIL

typedef struct gdi_ioc_display_reset {
	uint32_t gdr_size;
	uint32_t gdr_version;
	uint32_t gdr_flags;
	uint32_t gdr_reserved;
} gdi_ioc_display_reset_t;

typedef struct gdi_ioc_display_disable {
	uint32_t gdd_size;
	uint32_t gdd_version;
	uint32_t gdd_reserved0;
	uint32_t gdd_reserved1;
} gdi_ioc_display_disable_t;

/*
 * Display leases delegate the right to acquire display ownership to another
 * display open (possibly in another process) through an exported lease FD.
 * A lease is bound to one display provider, never grants accelerator access,
 * and can be revoked by its creator or the current display owner.  Revocation
 * terminalizes pending/active commits and releases scanout if the lease holder
 * currently owns the display.
 */
#define	GDI_DISPLAY_LEASE_VERSION	1
#define	GDI_DISPLAY_LEASE_MAX_PER_CLIENT	16U
#define	GDI_DISPLAY_LEASE_MAX_GLOBAL	64U
#define	GDI_DISPLAY_LEASE_FLAG_NONE	0U
#define	GDI_DISPLAY_LEASE_FLAGS_MASK	0U
#define	GDI_DISPLAY_LEASE_STATE_ACTIVE	1U
#define	GDI_DISPLAY_LEASE_STATE_REVOKED	2U

typedef struct gdi_ioc_display_lease {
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
} gdi_ioc_display_lease_t;

/*
 * Event framing: every record carries size, version, type, per-open sequence
 * number and a CLOCK_MONOTONIC-equivalent nanosecond timestamp (gethrtime).
 * Queues are bounded; when full, new events are dropped, the dropped counter
 * increases and sequence numbers show the gap.  Reads are nonblocking and
 * return the events currently queued plus the dropped count since the last
 * read.  The display node is pollable: POLLIN while events are queued and
 * POLLERR after provider withdrawal.
 */
#define	GDI_DISPLAY_EVENT_VERSION	1
#define	GDI_DISPLAY_EVENT_QUEUE_MAX	32U
#define	GDI_DISPLAY_EVENT_READ_MAX	16U

#define	GDI_DISPLAY_EVENT_OWNER_CHANGED	1U
#define	GDI_DISPLAY_EVENT_COMMIT_COMPLETE	2U
#define	GDI_DISPLAY_EVENT_SCANOUT_RELEASE	3U
#define	GDI_DISPLAY_EVENT_POWER		4U
#define	GDI_DISPLAY_EVENT_RESET		5U
#define	GDI_DISPLAY_EVENT_DISPLAY_LOST	6U
/* gde_object_id is the connector id; gde_data0 is the new status. */
#define	GDI_DISPLAY_EVENT_CONNECTOR_CHANGED	7U
#define	GDI_DISPLAY_EVENT_LINK_CHANGED		8U
#define	GDI_DISPLAY_EVENT_MODE_CHANGED		9U
#define	GDI_DISPLAY_EVENT_TOPOLOGY_CHANGED	10U

typedef struct gdi_display_event {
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
} gdi_display_event_t;

typedef struct gdi_ioc_display_event_read {
	uint32_t ger_size;
	uint32_t ger_version;
	uint32_t ger_count;
	uint32_t ger_dropped;
	uint32_t ger_reserved0;
	uint32_t ger_reserved1;
	uint32_t ger_reserved2;
	uint32_t ger_reserved3;
	gdi_display_event_t ger_events[GDI_DISPLAY_EVENT_READ_MAX];
} gdi_ioc_display_event_read_t;

/*
 * Full display contract v2.  The v1 structures above remain a compatibility
 * subset for existing restricted-path tests; v2 exposes a capability-driven
 * topology graph, extended modes and atomic multi-plane/multi-head commits.
 */
#define	GDI_DISPLAY_V2_VERSION		2U
#define	GDI_DISPLAY_V2_MAX_CONNECTORS	8U
#define	GDI_DISPLAY_V2_MAX_ENCODERS	8U
#define	GDI_DISPLAY_V2_MAX_HEADS	8U
#define	GDI_DISPLAY_V2_MAX_PLANES	16U
#define	GDI_DISPLAY_V2_MAX_MODES	256U
#define	GDI_DISPLAY_V2_MAX_FORMATS	32U
#define	GDI_DISPLAY_V2_MODE_BATCH	32U

#define	GDI_DISPLAY_CAP_HOTPLUG		0x00000001U
#define	GDI_DISPLAY_CAP_HDR_STATIC	0x00000002U
#define	GDI_DISPLAY_CAP_HDR_DYNAMIC	0x00000004U
#define	GDI_DISPLAY_CAP_VRR		0x00000008U
#define	GDI_DISPLAY_CAP_MST		0x00000010U
#define	GDI_DISPLAY_CAP_DSC		0x00000020U
#define	GDI_DISPLAY_CAP_SCALING		0x00000040U
#define	GDI_DISPLAY_CAP_ROTATION	0x00000080U
#define	GDI_DISPLAY_CAP_MULTI_PLANE	0x00000100U
#define	GDI_DISPLAY_CAP_ALPHA_BLEND	0x00000200U
#define	GDI_DISPLAY_CAP_ZORDER		0x00000400U
#define	GDI_DISPLAY_CAP_CURSOR		0x00000800U
#define	GDI_DISPLAY_CAP_YCBCR		0x00001000U
#define	GDI_DISPLAY_CAP_10BIT		0x00002000U
#define	GDI_DISPLAY_CAP_12BIT		0x00004000U
#define	GDI_DISPLAY_CAP_COLOR_MGMT	0x00008000U
#define	GDI_DISPLAY_CAP_COMPLEX_TOPOLOGY	0x00010000U
#define	GDI_DISPLAY_CAP_MASK		0x0001ffffU

#define	GDI_CONNECTOR_CAP_HOTPLUG	0x00000001U
#define	GDI_CONNECTOR_CAP_HDR_STATIC	0x00000002U
#define	GDI_CONNECTOR_CAP_HDR_DYNAMIC	0x00000004U
#define	GDI_CONNECTOR_CAP_VRR		0x00000008U
#define	GDI_CONNECTOR_CAP_MST		0x00000010U
#define	GDI_CONNECTOR_CAP_DSC		0x00000020U
#define	GDI_CONNECTOR_CAP_AUDIO		0x00000040U
#define	GDI_CONNECTOR_CAP_SCDC		0x00000080U
#define	GDI_CONNECTOR_CAP_HDMI20	0x00000100U
#define	GDI_CONNECTOR_CAP_DP		0x00000200U
#define	GDI_CONNECTOR_CAP_EDP		0x00000400U
#define	GDI_CONNECTOR_CAP_YCBCR420	0x00000800U
#define	GDI_CONNECTOR_CAP_MASK		0x00000fffU

#define	GDI_HEAD_CAP_HDR		0x00000001U
#define	GDI_HEAD_CAP_VRR		0x00000002U
#define	GDI_HEAD_CAP_MULTI_PLANE	0x00000004U
#define	GDI_HEAD_CAP_SCALING		0x00000008U
#define	GDI_HEAD_CAP_ROTATION		0x00000010U
#define	GDI_HEAD_CAP_COLOR_MGMT		0x00000020U
#define	GDI_HEAD_CAP_MASK		0x0000003fU

#define	GDI_PLANE_CAP_PRIMARY		0x00000001U
#define	GDI_PLANE_CAP_CURSOR		0x00000002U
#define	GDI_PLANE_CAP_OVERLAY		0x00000004U
#define	GDI_PLANE_CAP_SCALING		0x00000008U
#define	GDI_PLANE_CAP_ROTATION		0x00000010U
#define	GDI_PLANE_CAP_ALPHA		0x00000020U
#define	GDI_PLANE_CAP_ZORDER		0x00000040U
#define	GDI_PLANE_CAP_HDR		0x00000080U
#define	GDI_PLANE_CAP_COLOR_MGMT	0x00000100U
#define	GDI_PLANE_CAP_TILING		0x00000200U
#define	GDI_PLANE_CAP_MASK		0x000003ffU

#define	GDI_ENCODER_TYPE_HDMI		1U
#define	GDI_ENCODER_TYPE_DP		2U
#define	GDI_ENCODER_TYPE_EDP		3U
#define	GDI_ENCODER_TYPE_VGA		4U
#define	GDI_ENCODER_TYPE_VIRTUAL	5U
#define	GDI_ENCODER_TYPE_MASK		0x7U

#define	GDI_DISPLAY_MODE_V2_FLAG_INTERLACED	0x00000001U
#define	GDI_DISPLAY_MODE_V2_FLAG_HSYNC_POSITIVE	0x00000002U
#define	GDI_DISPLAY_MODE_V2_FLAG_VSYNC_POSITIVE	0x00000004U
#define	GDI_DISPLAY_MODE_V2_FLAG_PREFERRED	0x00000008U
#define	GDI_DISPLAY_MODE_V2_FLAG_REDUCED_BLANKING	0x00000010U
#define	GDI_DISPLAY_MODE_V2_FLAG_YCBCR444	0x00000020U
#define	GDI_DISPLAY_MODE_V2_FLAG_YCBCR422	0x00000040U
#define	GDI_DISPLAY_MODE_V2_FLAG_YCBCR420	0x00000080U
#define	GDI_DISPLAY_MODE_V2_FLAG_HDR_STATIC	0x00000100U
#define	GDI_DISPLAY_MODE_V2_FLAG_HDR_HLG		0x00000200U
#define	GDI_DISPLAY_MODE_V2_FLAG_VRR		0x00000400U
#define	GDI_DISPLAY_MODE_V2_FLAG_CEA		0x00000800U
#define	GDI_DISPLAY_MODE_V2_FLAG_DISPLAYID	0x00001000U
#define	GDI_DISPLAY_MODE_V2_FLAGS_MASK		0x00001fffU

typedef struct gdi_display_hdr_metadata {
	uint32_t gdhm_flags;
	uint32_t gdhm_eotf;
	uint32_t gdhm_colorimetry;
	uint32_t gdhm_max_cll;
	uint32_t gdhm_max_fall;
	uint32_t gdhm_mastering_max_luminance;
	uint32_t gdhm_mastering_min_luminance;
	uint32_t gdhm_reserved0;
	uint32_t gdhm_primaries_x[3];
	uint32_t gdhm_primaries_y[3];
	uint32_t gdhm_white_x;
	uint32_t gdhm_white_y;
	uint32_t gdhm_reserved[2];
} gdi_display_hdr_metadata_t;

typedef struct gdi_display_connector_v2_desc {
	uint32_t gdcd2_id;
	uint32_t gdcd2_type;
	uint32_t gdcd2_status;
	uint32_t gdcd2_capabilities;
	uint32_t gdcd2_max_lanes;
	uint32_t gdcd2_max_link_rate_khz;
	uint32_t gdcd2_vrr_min_hz;
	uint32_t gdcd2_vrr_max_hz;
	uint32_t gdcd2_reserved[4];
	char gdcd2_name[GDI_DISPLAY_NAME_MAX];
} gdi_display_connector_v2_desc_t;

typedef struct gdi_display_encoder_v2_desc {
	uint32_t gdde2_id;
	uint32_t gdde2_type;
	uint32_t gdde2_connector_id;
	uint32_t gdde2_capabilities;
	uint32_t gdde2_reserved[4];
} gdi_display_encoder_v2_desc_t;

typedef struct gdi_display_head_v2_desc {
	uint32_t gdhd2_id;
	uint32_t gdhd2_connector_id;
	uint32_t gdhd2_encoder_id;
	uint32_t gdhd2_capabilities;
	uint32_t gdhd2_max_width;
	uint32_t gdhd2_max_height;
	uint32_t gdhd2_max_pixel_clock_khz;
	uint32_t gdhd2_max_planes;
	uint32_t gdhd2_vrr_min_hz;
	uint32_t gdhd2_vrr_max_hz;
	uint32_t gdhd2_reserved[4];
} gdi_display_head_v2_desc_t;

typedef struct gdi_display_plane_v2_desc {
	uint32_t gdpd2_id;
	uint32_t gdpd2_head_id;
	uint32_t gdpd2_head_mask;
	uint32_t gdpd2_flags;
	uint32_t gdpd2_capabilities;
	uint32_t gdpd2_formats[GDI_DISPLAY_V2_MAX_FORMATS];
	uint32_t gdpd2_format_count;
	uint32_t gdpd2_max_width;
	uint32_t gdpd2_max_height;
	uint32_t gdpd2_stride_align;
	uint32_t gdpd2_scale_max_num;
	uint32_t gdpd2_scale_max_den;
	uint32_t gdpd2_rotation_mask;
	uint32_t gdpd2_max_zorder;
	uint32_t gdpd2_reserved[4];
} gdi_display_plane_v2_desc_t;

typedef struct gdi_ioc_display_topology_v2 {
	uint32_t gdt2_size;
	uint32_t gdt2_version;
	uint32_t gdt2_generation;
	uint32_t gdt2_powered;
	uint32_t gdt2_flags;
	uint32_t gdt2_connector_count;
	uint32_t gdt2_encoder_count;
	uint32_t gdt2_head_count;
	uint32_t gdt2_plane_count;
	uint32_t gdt2_reserved0;
	gdi_display_connector_v2_desc_t
	    gdt2_connectors[GDI_DISPLAY_V2_MAX_CONNECTORS];
	gdi_display_encoder_v2_desc_t
	    gdt2_encoders[GDI_DISPLAY_V2_MAX_ENCODERS];
	gdi_display_head_v2_desc_t gdt2_heads[GDI_DISPLAY_V2_MAX_HEADS];
	gdi_display_plane_v2_desc_t gdt2_planes[GDI_DISPLAY_V2_MAX_PLANES];
	uint64_t gdt2_reserved1[4];
} gdi_ioc_display_topology_v2_t;

typedef struct gdi_display_mode_v2_desc {
	uint32_t gdmd2_id;
	uint32_t gdmd2_connector_id;
	uint32_t gdmd2_flags;
	uint32_t gdmd2_width;
	uint32_t gdmd2_height;
	uint32_t gdmd2_refresh_hz;
	uint32_t gdmd2_pixel_clock_khz;
	uint32_t gdmd2_htotal;
	uint32_t gdmd2_hblank;
	uint32_t gdmd2_hsync_start;
	uint32_t gdmd2_hsync_end;
	uint32_t gdmd2_vtotal;
	uint32_t gdmd2_vblank;
	uint32_t gdmd2_vsync_start;
	uint32_t gdmd2_vsync_end;
	uint32_t gdmd2_vic;
	uint32_t gdmd2_bpc;
	uint32_t gdmd2_color_space;
	uint32_t gdmd2_colorimetry;
	uint32_t gdmd2_vrr_min_hz;
	uint32_t gdmd2_vrr_max_hz;
	uint32_t gdmd2_link_rate_khz;
	uint32_t gdmd2_reserved[4];
} gdi_display_mode_v2_desc_t;

typedef struct gdi_ioc_display_modes_v2 {
	uint32_t gdm2_size;
	uint32_t gdm2_version;
	uint32_t gdm2_connector_id;
	uint32_t gdm2_offset;
	uint32_t gdm2_count;
	uint32_t gdm2_total_count;
	uint32_t gdm2_reserved0[2];
	gdi_display_mode_v2_desc_t
	    gdm2_modes[GDI_DISPLAY_V2_MODE_BATCH];
} gdi_ioc_display_modes_v2_t;

typedef struct gdi_display_head_v2_state {
	uint32_t gdhs2_head_id;
	uint32_t gdhs2_connector_id;
	uint32_t gdhs2_mode_id;
	uint32_t gdhs2_flags;
	uint32_t gdhs2_color_space;
	uint32_t gdhs2_colorimetry;
	uint32_t gdhs2_transfer;
	uint32_t gdhs2_bpc;
	uint32_t gdhs2_vrr_min_hz;
	uint32_t gdhs2_vrr_max_hz;
	gdi_display_hdr_metadata_t gdhs2_hdr;
	uint32_t gdhs2_reserved[4];
} gdi_display_head_v2_state_t;

typedef struct gdi_display_plane_v2_state {
	uint32_t gdps2_plane_id;
	uint32_t gdps2_head_id;
	uint32_t gdps2_format;
	uint32_t gdps2_flags;
	uint32_t gdps2_bo_handle;
	uint32_t gdps2_mode_id;
	uint32_t gdps2_src_x;
	uint32_t gdps2_src_y;
	uint32_t gdps2_src_width;
	uint32_t gdps2_src_height;
	uint32_t gdps2_dst_x;
	uint32_t gdps2_dst_y;
	uint32_t gdps2_dst_width;
	uint32_t gdps2_dst_height;
	uint32_t gdps2_rotation;
	uint32_t gdps2_alpha;
	uint32_t gdps2_zorder;
	uint32_t gdps2_color_space;
	uint32_t gdps2_colorimetry;
	uint32_t gdps2_transfer;
	uint32_t gdps2_bpc;
	uint32_t gdps2_reserved_align;
	uint64_t gdps2_stride;
	uint64_t gdps2_offset;
	uint64_t gdps2_modifier;
	uint32_t gdps2_reserved[4];
} gdi_display_plane_v2_state_t;

typedef struct gdi_ioc_display_commit_v2 {
	uint32_t gdc2_size;
	uint32_t gdc2_version;
	uint32_t gdc2_flags;
	uint32_t gdc2_plane_count;
	uint32_t gdc2_head_count;
	uint32_t gdc2_dep_count;
	uint32_t gdc2_handle;
	uint32_t gdc2_commit_id;
	uint32_t gdc2_state;
	uint32_t gdc2_completion_fence_handle;
	uint32_t gdc2_completion_fence_id;
	uint32_t gdc2_release_fence_handle;
	uint32_t gdc2_release_fence_id;
	uint32_t gdc2_reserved_align;
	uint64_t gdc2_delay_ns;
	uint64_t gdc2_timeout_ns;
	uint64_t gdc2_dep_points[GDI_DISPLAY_MAX_DEPS];
	uint32_t gdc2_dep_handles[GDI_DISPLAY_MAX_DEPS];
	gdi_display_head_v2_state_t
	    gdc2_heads[GDI_DISPLAY_V2_MAX_HEADS];
	gdi_display_plane_v2_state_t
	    gdc2_planes[GDI_DISPLAY_V2_MAX_PLANES];
	uint32_t gdc2_reserved0;
	uint32_t gdc2_reserved2;
	uint64_t gdc2_reserved1[4];
} gdi_ioc_display_commit_v2_t;

typedef struct gdi_ioc_display_commit_query_v2 {
	uint32_t gdcq2_size;
	uint32_t gdcq2_version;
	uint32_t gdcq2_handle;
	uint32_t gdcq2_commit_id;
	uint32_t gdcq2_state;
	uint32_t gdcq2_flags;
	uint32_t gdcq2_plane_count;
	uint32_t gdcq2_head_count;
	uint64_t gdcq2_reserved[4];
} gdi_ioc_display_commit_query_v2_t;

#define	GDI_IOC_DISPLAY_TOPOLOGY_V2	_IOWR('G', 0x61, \
	    gdi_ioc_display_topology_v2_t)
#define	GDI_IOC_DISPLAY_MODES_V2	_IOWR('G', 0x62, \
	    gdi_ioc_display_modes_v2_t)
#define	GDI_IOC_DISPLAY_COMMIT_V2	_IOWR('G', 0x63, \
	    gdi_ioc_display_commit_v2_t)
#define	GDI_IOC_DISPLAY_COMMIT_QUERY_V2	_IOWR('G', 0x65, \
	    gdi_ioc_display_commit_query_v2_t)

#define	GDI_IOC_DISPLAY_TOPOLOGY	_IOWR('G', 0x50, \
	    gdi_ioc_display_topology_t)
#define	GDI_IOC_DISPLAY_OWNER_ACQUIRE	_IOWR('G', 0x51, \
	    gdi_ioc_display_owner_t)
#define	GDI_IOC_DISPLAY_OWNER_RELEASE	_IOWR('G', 0x52, \
	    gdi_ioc_display_owner_t)
#define	GDI_IOC_DISPLAY_OWNER_QUERY	_IOWR('G', 0x53, \
	    gdi_ioc_display_owner_t)
#define	GDI_IOC_DISPLAY_COMMIT	_IOWR('G', 0x54, \
	    gdi_ioc_display_commit_t)
#define	GDI_IOC_DISPLAY_COMMIT_QUERY	_IOWR('G', 0x55, \
	    gdi_ioc_display_commit_query_t)
#define	GDI_IOC_DISPLAY_COMMIT_DESTROY	_IOW('G', 0x56, \
	    gdi_ioc_display_commit_destroy_t)
#define	GDI_IOC_DISPLAY_SET_POWER	_IOW('G', 0x57, gdi_ioc_display_power_t)
#define	GDI_IOC_DISPLAY_RESET	_IOW('G', 0x58, gdi_ioc_display_reset_t)
#define	GDI_IOC_DISPLAY_DISABLE	_IOW('G', 0x59, gdi_ioc_display_disable_t)
#define	GDI_IOC_DISPLAY_EVENT_READ	_IOWR('G', 0x5a, \
	    gdi_ioc_display_event_read_t)
#define	GDI_IOC_DISPLAY_LEASE_CREATE	_IOWR('G', 0x5b, \
	    gdi_ioc_display_lease_t)
#define	GDI_IOC_DISPLAY_LEASE_QUERY	_IOWR('G', 0x5c, \
	    gdi_ioc_display_lease_t)
#define	GDI_IOC_DISPLAY_LEASE_REVOKE	_IOWR('G', 0x5d, \
	    gdi_ioc_display_lease_t)
#define	GDI_IOC_DISPLAY_LEASE_DESTROY	_IOW('G', 0x5e, \
	    gdi_ioc_display_lease_t)
#define	GDI_IOC_DISPLAY_MODES		_IOWR('G', 0x5f, \
	    gdi_ioc_display_modes_t)
#define	GDI_IOC_DISPLAY_AUDIO		_IOWR('G', 0x60, \
	    gdi_ioc_display_audio_t)
#define	GDI_IOC_DISPLAY_STATS		_IOWR('G', 0x64, \
	    gdi_ioc_display_stats_t)

#endif /* _SYS_GDI_GDI_DISPLAY_H */
