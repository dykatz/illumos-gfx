/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Private gdi core object layouts shared by the kernel implementation and the
 * read-only gdi mdb/kmdb walkers.  This header is not part of the UAPI.
 */

#ifndef _GDI_IMPL_H
#define	_GDI_IMPL_H

#include <sys/types.h>
#include <sys/stddef.h>
#include <sys/list.h>
#include <sys/kstat.h>
#include <sys/poll.h>
#include <sys/vnode.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/gdi/gdi.h>
#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_display.h>
#include <sys/gdi/gdi_display_provider.h>
#include <sys/gdi/gdi_audio.h>
#include <sys/gdi/gdi_accel_provider.h>
#include <sys/gdi/gdi_memory_provider.h>
#include <sys/gdi/gdi_export.h>
#include <sys/gdi/gdi_bo.h>
#include <sys/gdi/gdi_sync.h>
#include <sys/gdi/gdi_accel.h>

#define	GDI_NODE_NAME_MAX	16
#define	GDI_ZONE_ACCOUNTING_MAX	64U
#define	GDI_DENY_BO		1U
#define	GDI_DENY_SYNC		2U
#define	GDI_DENY_VM		3U
#define	GDI_DENY_QUEUE		4U
#define	GDI_DENY_JOB		5U
#define	GDI_DENY_LEASE		6U
#define	GDI_DENY_DELEGATION	7U
#define	GDI_DENY_DISPLAY_COMMIT	8U
#define	GDI_DENY_MAX		8U

typedef struct gdi_open gdi_open_t;

struct gdi_bo;
struct gdi_sync;
struct gdi_display_lease;
struct gdi_accel_delegation;

typedef struct gdi_scanout {
	struct gdi_bo *gs_bo;
	struct gdi_sync *gs_release_fence;
	uint32_t gs_plane_id;
	uint32_t gs_head_id;
	uint32_t gs_commit_id;
	boolean_t gs_active;
} gdi_scanout_t;

typedef struct gdi_provider_inst {
	list_node_t gpi_link;
	const void *gpi_desc;
	gdi_provider_role_t gpi_role;
	char gpi_name[GDI_PROVIDER_NAME_MAX];
	char gpi_node_name[GDI_NODE_NAME_MAX];
	uint32_t gpi_capabilities;
	uint32_t gpi_accel_flags;
	uint32_t gpi_instance;
	minor_t gpi_minor;
	uint32_t gpi_open_count;
	uint32_t gpi_export_count;
	uint32_t gpi_bo_count;
	uint32_t gpi_attachment_count;
	uint32_t gpi_sync_count;
	uint32_t gpi_engine_count;
	gdi_engine_desc_t gpi_engines[GDI_ACCEL_MAX_ENGINES];
	boolean_t gpi_has_ops;
	gdi_accel_ops_t gpi_ops;
	void *gpi_priv;
	uint32_t gpi_connector_count;
	uint32_t gpi_encoder_count;
	uint32_t gpi_head_count;
	uint32_t gpi_plane_count;
	uint32_t gpi_display_flags;
	gdi_display_connector_desc_t
	    gpi_connectors[GDI_DISPLAY_MAX_CONNECTORS];
	gdi_display_encoder_desc_t
	    gpi_encoders[GDI_DISPLAY_MAX_ENCODERS];
	gdi_display_head_desc_t gpi_heads[GDI_DISPLAY_MAX_HEADS];
	gdi_display_plane_desc_t gpi_planes[GDI_DISPLAY_MAX_PLANES];
	boolean_t gpi_has_display_ops;
	gdi_display_ops_t gpi_display_ops;
	void *gpi_display_priv;
	gdi_open_t *gpi_display_owner;
	uint64_t gpi_display_owner_gen;
	boolean_t gpi_display_powered;
	uint32_t gpi_display_reset_count;
	uint32_t gpi_display_event_peak;
	uint32_t gpi_scanout_count;
	uint64_t gpi_display_commits_created;
	uint64_t gpi_display_commits_completed;
	uint64_t gpi_display_commits_failed;
	uint64_t gpi_display_power_off_count;
	uint64_t gpi_display_leases_revoked;
	uint64_t gpi_display_events_dropped;
	struct gdi_scanout gpi_scanouts[GDI_DISPLAY_MAX_PLANES];
	struct gdi_display_lease *gpi_display_owner_lease;
	uint32_t gpi_refcount;
	boolean_t gpi_published;
	boolean_t gpi_withdrawn;
	uint32_t gpi_role_state;
	uint32_t gpi_role_reason;
	uint32_t gpi_role_engine;
	uint32_t gpi_role_reserved;
	uint64_t gpi_role_generation;
	uint64_t gpi_role_reset_count;
	uint64_t gpi_role_fault_count;
	uint64_t gpi_role_wedged_count;
	uint64_t gpi_role_recovered_count;
	uint64_t gpi_role_quarantined_bytes;
	hrtime_t gpi_role_state_ns;
	kstat_t	*gpi_kstat;
} gdi_provider_inst_t;

typedef struct gdi_open {
	list_node_t go_link;
	gdi_provider_inst_t *go_provider;
	minor_t go_node_minor;
	uint32_t go_clone_id;
	uint32_t go_refcount;
	uint64_t go_bo_bytes;
	zoneid_t go_zoneid;
	int go_flags;
	boolean_t go_closed;
	list_t go_bo_handles;
	list_t go_attachments;
	list_t go_sync_handles;
	list_t go_vm_handles;
	list_t go_job_handles;
	list_t go_queue_handles;
	list_t go_display_handles;
	list_t go_display_lease_handles;
	list_t go_delegation_handles;
	gdi_display_event_t go_display_events[GDI_DISPLAY_EVENT_QUEUE_MAX];
	uint32_t go_event_head;
	uint32_t go_event_tail;
	uint32_t go_event_count;
	uint32_t go_event_dropped;
	uint64_t go_event_seq;
	pollhead_t go_event_pollhead;
} gdi_open_t;

typedef struct gdi_export_obj {
	list_node_t geo_link;
	vnode_t *geo_vnode;
	gdi_provider_inst_t *geo_provider;
	struct gdi_bo *geo_bo;
	struct gdi_sync *geo_sync;
	struct gdi_display_lease *geo_lease;
	struct gdi_accel_delegation *geo_delegation;
	zoneid_t geo_zoneid;
	uint32_t geo_type;
	uint32_t geo_rights;
	uint32_t geo_id;
	uint32_t geo_refcount;	/* core object refs; FD is one ref */
	boolean_t geo_withdrawn;
} gdi_export_obj_t;

typedef struct gdi_memory_domain_entry {
	list_node_t gmde_link;
	const gdi_memory_domain_t *gmde_desc;
	char gmde_name[GDI_MEMORY_DOMAIN_NAME_MAX];
	char gmde_provider[GDI_PROVIDER_NAME_MAX];
	uint32_t gmde_owner;
	uint32_t gmde_capabilities;
	uint32_t gmde_import_capabilities;
	uint32_t gmde_alignment;
	uint64_t gmde_max_bytes;
	uint64_t gmde_max_address;
	uint64_t gmde_segment_limit;
	uint32_t gmde_iommu_capabilities;
	uint32_t gmde_iommu_requirements;
	uint32_t gmde_failure_flags;
	uint64_t gmde_bytes;
	uint32_t gmde_bo_count;
	uint32_t gmde_attachment_count;
	boolean_t gmde_withdrawn;
	uint32_t gmde_ref;
	uint32_t gmde_id;
	kstat_t	*gmde_kstat;
} gdi_memory_domain_entry_t;

typedef struct gdi_bo {
	list_node_t gbo_link;
	uint32_t gbo_id;
	uint64_t gbo_requested;
	uint64_t gbo_size;
	uint32_t gbo_flags;
	uint32_t gbo_refcount;
	uint32_t gbo_handle_count;
	uint32_t gbo_export_count;
	uint32_t gbo_mapping_count;
	uint32_t gbo_attachment_count;
	uint32_t gbo_scanout_count;
	gdi_memory_domain_entry_t *gbo_domain;
	gdi_provider_inst_t *gbo_provider;
	gdi_open_t *gbo_client;
	zoneid_t gbo_zoneid;
	uint32_t gbo_role;
	ddi_umem_cookie_t gbo_cookie;
	void *gbo_kvaddr;
} gdi_bo_t;

typedef struct gdi_bo_handle {
	list_node_t gbh_link;
	gdi_bo_t *gbh_bo;
	gdi_open_t *gbh_open;
	uint32_t gbh_handle;
	uint32_t gbh_rights;
} gdi_bo_handle_t;

typedef struct gdi_bo_attachment {
	list_node_t gba_link;
	gdi_bo_t *gba_bo;
	gdi_open_t *gba_open;
	gdi_provider_inst_t *gba_provider;
	gdi_memory_domain_entry_t *gba_domain;
	uint32_t gba_flags;
	uint32_t gba_id;
} gdi_bo_attachment_t;

typedef struct gdi_bo_mapping {
	gdi_bo_t *gbm_bo;
	devmap_cookie_t gbm_dhp;
	offset_t gbm_off;
	size_t gbm_len;
	offset_t gbm_bo_off;
} gdi_bo_mapping_t;

typedef struct gdi_sync {
	list_node_t gsy_link;
	uint32_t gsy_id;
	uint32_t gsy_kind;
	uint32_t gsy_flags;
	uint32_t gsy_refcount;
	uint32_t gsy_handle_count;
	uint32_t gsy_export_count;
	boolean_t gsy_signaled;
	boolean_t gsy_error;
	boolean_t gsy_timer_pending;
	uint64_t gsy_last_signaled;
	uint64_t gsy_pending;
	uint64_t gsy_delay_ns;
	timeout_id_t gsy_timer_id;
	pollhead_t gsy_pollhead;
	gdi_provider_inst_t *gsy_provider;
} gdi_sync_t;

typedef struct gdi_sync_handle {
	list_node_t gsh_link;
	gdi_sync_t *gsh_sync;
	gdi_open_t *gsh_open;
	uint32_t gsh_handle;
	uint32_t gsh_rights;
} gdi_sync_handle_t;

typedef struct gdi_vm {
	list_node_t gvm_link;
	uint32_t gvm_id;
	uint32_t gvm_refcount;
	uint32_t gvm_handle_count;
	uint32_t gvm_mapping_count;
	uint64_t gvm_va_size;
	uint64_t gvm_bound_bytes;
	gdi_provider_inst_t *gvm_provider;
	boolean_t gvm_provider_destroyed;
	list_t gvm_mappings;
} gdi_vm_t;

typedef struct gdi_vm_mapping {
	list_node_t gvmm_link;
	gdi_vm_t *gvmm_vm;
	gdi_bo_t *gvmm_bo;
	uint32_t gvmm_id;
	uint32_t gvmm_prot;
	uint64_t gvmm_va;
	uint64_t gvmm_length;
} gdi_vm_mapping_t;

typedef struct gdi_vm_handle {
	list_node_t gvh_link;
	gdi_vm_t *gvh_vm;
	gdi_open_t *gvh_open;
	uint32_t gvh_handle;
} gdi_vm_handle_t;

typedef struct gdi_queue {
	list_node_t gqu_link;
	uint32_t gqu_id;
	uint32_t gqu_refcount;
	uint32_t gqu_handle_count;
	uint32_t gqu_engine;
	uint32_t gqu_priority;
	uint32_t gqu_depth;
	uint64_t gqu_skips;
	uint64_t gqu_last_dispatch;
	boolean_t gqu_detached;
	gdi_provider_inst_t *gqu_provider;
} gdi_queue_t;

typedef struct gdi_queue_handle {
	list_node_t gqh_link;
	gdi_queue_t *gqh_queue;
	gdi_open_t *gqh_open;
	uint32_t gqh_handle;
} gdi_queue_handle_t;

typedef struct gdi_job {
	list_node_t gjb_link;
	uint32_t gjb_id;
	uint32_t gjb_state;
	uint32_t gjb_flags;
	uint32_t gjb_refcount;
	uint32_t gjb_handle_count;
	uint64_t gjb_token;
	uint64_t gjb_delay_ns;
	uint64_t gjb_timeout_ns;
	uint64_t gjb_seq;
	boolean_t gjb_timer_pending;
	boolean_t gjb_timeout_pending;
	boolean_t gjb_provider_active;
	timeout_id_t gjb_timer_id;
	timeout_id_t gjb_timeout_id;
	gdi_sync_t *gjb_fence;
	gdi_vm_t *gjb_vm;
	gdi_bo_t *gjb_bo;
	uint64_t gjb_vm_mapping_id;
	uint64_t gjb_vm_va;
	uint64_t gjb_vm_length;
	uint32_t gjb_vm_prot;
	gdi_bo_t *gjb_cmd_bo;
	uint64_t gjb_cmd_mapping_id;
	uint64_t gjb_cmd_mapping_va;
	uint64_t gjb_cmd_va;
	uint64_t gjb_cmd_length;
	uint32_t gjb_cmd_prot;
	uint32_t gjb_cmd_flags;
	gdi_queue_t *gjb_queue;
	uint32_t gjb_dep_count;
	gdi_sync_t *gjb_deps[GDI_JOB_MAX_DEPS];
	uint64_t gjb_dep_points[GDI_JOB_MAX_DEPS];
	gdi_provider_inst_t *gjb_provider;
} gdi_job_t;

typedef struct gdi_job_handle {
	list_node_t gjh_link;
	gdi_job_t *gjh_job;
	gdi_open_t *gjh_open;
	uint32_t gjh_handle;
} gdi_job_handle_t;

typedef struct gdi_display_commit {
	list_node_t gdc_link;
	uint32_t gdc_id;
	uint32_t gdc_state;
	uint32_t gdc_flags;
	uint32_t gdc_refcount;
	uint32_t gdc_handle_count;
	uint32_t gdc_plane_count;
	uint32_t gdc_dep_count;
	uint64_t gdc_delay_ns;
	uint64_t gdc_owner_gen;
	boolean_t gdc_provider_active;
	uint32_t gdc_head_count;
	gdi_display_state_t gdc_state_snapshot;
	gdi_bo_t *gdc_bos[GDI_DISPLAY_MAX_PLANES];
	gdi_sync_t *gdc_deps[GDI_DISPLAY_MAX_DEPS];
	uint64_t gdc_dep_points[GDI_DISPLAY_MAX_DEPS];
	gdi_sync_t *gdc_completion_fence;
	gdi_sync_t *gdc_release_fence;
	gdi_provider_inst_t *gdc_provider;
} gdi_display_commit_t;

typedef struct gdi_display_handle {
	list_node_t gdh_link;
	gdi_display_commit_t *gdh_commit;
	gdi_open_t *gdh_open;
	uint32_t gdh_handle;
} gdi_display_handle_t;

typedef struct gdi_display_lease {
	list_node_t gdl_link;
	uint32_t gdl_id;
	uint32_t gdl_state;
	uint32_t gdl_flags;
	uint32_t gdl_refcount;
	uint32_t gdl_handle_count;
	uint32_t gdl_export_count;
	uint64_t gdl_generation;
	gdi_provider_inst_t *gdl_provider;
	gdi_open_t *gdl_creator;
} gdi_display_lease_t;

typedef struct gdi_display_lease_handle {
	list_node_t gdlh_link;
	gdi_display_lease_t *gdlh_lease;
	gdi_open_t *gdlh_open;
	uint32_t gdlh_handle;
	uint32_t gdlh_rights;
} gdi_display_lease_handle_t;

typedef struct gdi_accel_delegation {
	list_node_t gdlg_link;
	uint32_t gdlg_id;
	uint32_t gdlg_state;
	uint32_t gdlg_caps;
	uint32_t gdlg_refcount;
	uint32_t gdlg_handle_count;
	uint32_t gdlg_export_count;
	uint64_t gdlg_generation;
	zoneid_t gdlg_zoneid;
	gdi_provider_inst_t *gdlg_provider;
	gdi_open_t *gdlg_creator;
} gdi_accel_delegation_t;

typedef struct gdi_delegation_handle {
	list_node_t gdlgh_link;
	gdi_accel_delegation_t *gdlgh_delegation;
	gdi_open_t *gdlgh_open;
	uint32_t gdlgh_handle;
	uint32_t gdlgh_rights;
} gdi_delegation_handle_t;

typedef struct gdi_audio_consumer_inst gdi_audio_consumer_inst_t;
typedef struct gdi_audio_endpoint_inst gdi_audio_endpoint_inst_t;

struct gdi_audio_consumer_inst {
	list_node_t gaci_link;
	const gdi_audio_consumer_t *gaci_desc;
	char gaci_name[GDI_AUDIO_CONSUMER_NAME_MAX];
};

struct gdi_audio_endpoint_inst {
	list_node_t gaei_link;
	uint64_t gaei_id;
	gdi_provider_inst_t *gaei_provider;
	uint32_t gaei_connector_id;
	gdi_display_audio_desc_t gaei_desc;
	gdi_audio_consumer_inst_t *gaei_consumer;
	boolean_t gaei_enabled;
	gdi_audio_config_t gaei_config;
};

typedef struct gdi_zone_accounting {
	zoneid_t	gza_zoneid;
	uint64_t	gza_bo_bytes;
	uint64_t	gza_display_bo_bytes;
	uint64_t	gza_accel_bo_bytes;
	uint32_t	gza_bo_count;
	uint32_t	gza_display_bo_count;
	uint32_t	gza_accel_bo_count;
	uint32_t	gza_delegation_count;
	uint64_t	gza_denied_bo;
	uint64_t	gza_denied_delegation;
	boolean_t	gza_used;
} gdi_zone_accounting_t;

#endif /* _GDI_IMPL_H */
