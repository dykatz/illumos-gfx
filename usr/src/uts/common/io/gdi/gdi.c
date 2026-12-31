/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/stat.h>
#include <sys/open.h>
#include <sys/file.h>
#include <sys/cred.h>
#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/systm.h>
#include <sys/cmn_err.h>
#include <sys/kmem.h>
#include <sys/list.h>
#include <sys/condvar.h>
#include <sys/mkdev.h>
#include <sys/stddef.h>
#include <sys/gdi/gfx.h>
#include <sys/gdi/gfx_provider.h>
#include <sys/gdi/gfx_display.h>
#include <sys/gdi/gfx_display_provider.h>
#include <sys/gdi/gfx_accel_provider.h>
#include <sys/gdi/gfx_memory_provider.h>
#include <sys/gdi/gfx_export.h>
#include <sys/gdi/gfx_bo.h>
#include <sys/gdi/gfx_sync.h>
#include <sys/gdi/gfx_accel.h>
#include <sys/vnode.h>
#include <sys/vfs_opreg.h>
#include <sys/fcntl.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/time.h>

/*
 * Node minor layout:
 *
 *   bits 0..6   role instance (displayN or renderN)
 *   bit  7      role (0 = display, 1 = accelerator)
 *   bits 8..    per-open clone identifier, encoded into *devp by open(9E)
 *
 * The clone identifier gives each open file description its own identity.
 * dup(2), fork(2) and descriptor passing retain the same file description
 * and therefore the same identity; independent opens receive distinct
 * identifiers.
 */
#define	GFX_MINOR_NODE_BITS	8
#define	GFX_MINOR_NODE_MASK	((1U << GFX_MINOR_NODE_BITS) - 1U)
#define	GFX_MINOR_ACCEL_BIT	(1U << (GFX_MINOR_NODE_BITS - 1U))
#define	GFX_MINOR_INSTANCE_MASK	(GFX_MINOR_ACCEL_BIT - 1U)
#define	GFX_MAX_INSTANCES	(GFX_MINOR_INSTANCE_MASK + 1U)
#define	GFX_CLONE_SHIFT		GFX_MINOR_NODE_BITS
#define	GFX_CLONE_ID_MAX	\
	((uint32_t)((1ULL << (NBITSMINOR - GFX_CLONE_SHIFT)) - 1ULL))
#define	GFX_INSTANCE_NONE	((uint32_t)-1)

#define	GFX_NODE_NAME_MAX	16

typedef struct gfx_open gfx_open_t;

struct gfx_bo;
struct gfx_sync;
struct gfx_display_lease;
struct gfx_accel_delegation;

typedef struct gfx_scanout {
	struct gfx_bo *gs_bo;
	struct gfx_sync *gs_release_fence;
	uint32_t gs_plane_id;
	uint32_t gs_commit_id;
	boolean_t gs_active;
} gfx_scanout_t;

typedef struct gfx_provider_inst {
	list_node_t gpi_link;
	const void *gpi_desc;
	gfx_provider_role_t gpi_role;
	char gpi_name[GFX_PROVIDER_NAME_MAX];
	char gpi_node_name[GFX_NODE_NAME_MAX];
	uint32_t gpi_capabilities;
	uint32_t gpi_instance;
	minor_t gpi_minor;
	uint32_t gpi_open_count;
	uint32_t gpi_export_count;
	uint32_t gpi_bo_count;
	uint32_t gpi_attachment_count;
	uint32_t gpi_sync_count;
	uint32_t gpi_engine_count;
	gfx_engine_desc_t gpi_engines[GFX_ACCEL_MAX_ENGINES];
	boolean_t gpi_has_ops;
	gfx_accel_ops_t gpi_ops;
	void *gpi_priv;
	uint32_t gpi_connector_count;
	uint32_t gpi_head_count;
	uint32_t gpi_plane_count;
	gfx_display_connector_desc_t
	    gpi_connectors[GFX_DISPLAY_MAX_CONNECTORS];
	gfx_display_head_desc_t gpi_heads[GFX_DISPLAY_MAX_HEADS];
	gfx_display_plane_desc_t gpi_planes[GFX_DISPLAY_MAX_PLANES];
	boolean_t gpi_has_display_ops;
	gfx_display_ops_t gpi_display_ops;
	void *gpi_display_priv;
	gfx_open_t *gpi_display_owner;
	uint64_t gpi_display_owner_gen;
	boolean_t gpi_display_powered;
	uint32_t gpi_display_reset_count;
	uint32_t gpi_scanout_count;
	struct gfx_scanout gpi_scanouts[GFX_DISPLAY_MAX_PLANES];
	struct gfx_display_lease *gpi_display_owner_lease;
	uint32_t gpi_refcount;
	boolean_t gpi_published;
	boolean_t gpi_withdrawn;
} gfx_provider_inst_t;

typedef struct gfx_open {
	list_node_t go_link;
	gfx_provider_inst_t *go_provider;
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
	gfx_display_event_t go_display_events[GFX_DISPLAY_EVENT_QUEUE_MAX];
	uint32_t go_event_head;
	uint32_t go_event_tail;
	uint32_t go_event_count;
	uint32_t go_event_dropped;
	uint64_t go_event_seq;
	pollhead_t go_event_pollhead;
} gfx_open_t;

typedef struct gfx_export_obj {
	list_node_t geo_link;
	vnode_t *geo_vnode;
	gfx_provider_inst_t *geo_provider;
	struct gfx_bo *geo_bo;
	struct gfx_sync *geo_sync;
	struct gfx_display_lease *geo_lease;
	struct gfx_accel_delegation *geo_delegation;
	zoneid_t geo_zoneid;
	uint32_t geo_type;
	uint32_t geo_rights;
	uint32_t geo_id;
	uint32_t geo_refcount;	/* core object refs; FD is one ref */
	boolean_t geo_withdrawn;
} gfx_export_obj_t;

typedef struct gfx_memory_domain_entry {
	list_node_t gmde_link;
	const gfx_memory_domain_t *gmde_desc;
	char gmde_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	char gmde_provider[GFX_PROVIDER_NAME_MAX];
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
} gfx_memory_domain_entry_t;

typedef struct gfx_bo {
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
	gfx_memory_domain_entry_t *gbo_domain;
	gfx_provider_inst_t *gbo_provider;
	gfx_open_t *gbo_client;
	ddi_umem_cookie_t gbo_cookie;
	void *gbo_kvaddr;
} gfx_bo_t;

typedef struct gfx_bo_handle {
	list_node_t gbh_link;
	gfx_bo_t *gbh_bo;
	gfx_open_t *gbh_open;
	uint32_t gbh_handle;
	uint32_t gbh_rights;
} gfx_bo_handle_t;

typedef struct gfx_bo_attachment {
	list_node_t gba_link;
	gfx_bo_t *gba_bo;
	gfx_open_t *gba_open;
	gfx_provider_inst_t *gba_provider;
	gfx_memory_domain_entry_t *gba_domain;
	uint32_t gba_flags;
	uint32_t gba_id;
} gfx_bo_attachment_t;

typedef struct gfx_bo_mapping {
	gfx_bo_t *gbm_bo;
	devmap_cookie_t gbm_dhp;
	offset_t gbm_off;
	size_t gbm_len;
	offset_t gbm_bo_off;
} gfx_bo_mapping_t;

typedef struct gfx_sync {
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
	gfx_provider_inst_t *gsy_provider;
} gfx_sync_t;

typedef struct gfx_sync_handle {
	list_node_t gsh_link;
	gfx_sync_t *gsh_sync;
	gfx_open_t *gsh_open;
	uint32_t gsh_handle;
	uint32_t gsh_rights;
} gfx_sync_handle_t;

typedef struct gfx_vm {
	list_node_t gvm_link;
	uint32_t gvm_id;
	uint32_t gvm_refcount;
	uint32_t gvm_handle_count;
	uint32_t gvm_mapping_count;
	uint64_t gvm_va_size;
	uint64_t gvm_bound_bytes;
	gfx_provider_inst_t *gvm_provider;
	boolean_t gvm_provider_destroyed;
	list_t gvm_mappings;
} gfx_vm_t;

typedef struct gfx_vm_mapping {
	list_node_t gvmm_link;
	gfx_vm_t *gvmm_vm;
	gfx_bo_t *gvmm_bo;
	uint32_t gvmm_id;
	uint32_t gvmm_prot;
	uint64_t gvmm_va;
	uint64_t gvmm_length;
} gfx_vm_mapping_t;

typedef struct gfx_vm_handle {
	list_node_t gvh_link;
	gfx_vm_t *gvh_vm;
	gfx_open_t *gvh_open;
	uint32_t gvh_handle;
} gfx_vm_handle_t;

typedef struct gfx_queue {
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
	gfx_provider_inst_t *gqu_provider;
} gfx_queue_t;

typedef struct gfx_queue_handle {
	list_node_t gqh_link;
	gfx_queue_t *gqh_queue;
	gfx_open_t *gqh_open;
	uint32_t gqh_handle;
} gfx_queue_handle_t;

typedef struct gfx_job {
	list_node_t gjb_link;
	uint32_t gjb_id;
	uint32_t gjb_state;
	uint32_t gjb_flags;
	uint32_t gjb_refcount;
	uint32_t gjb_handle_count;
	uint64_t gjb_token;
	uint64_t gjb_delay_ns;
	uint64_t gjb_seq;
	boolean_t gjb_timer_pending;
	boolean_t gjb_provider_active;
	timeout_id_t gjb_timer_id;
	gfx_sync_t *gjb_fence;
	gfx_vm_t *gjb_vm;
	gfx_bo_t *gjb_bo;
	uint64_t gjb_vm_mapping_id;
	uint64_t gjb_vm_va;
	uint64_t gjb_vm_length;
	uint32_t gjb_vm_prot;
	gfx_queue_t *gjb_queue;
	uint32_t gjb_dep_count;
	gfx_sync_t *gjb_deps[GFX_JOB_MAX_DEPS];
	uint64_t gjb_dep_points[GFX_JOB_MAX_DEPS];
	gfx_provider_inst_t *gjb_provider;
} gfx_job_t;

typedef struct gfx_job_handle {
	list_node_t gjh_link;
	gfx_job_t *gjh_job;
	gfx_open_t *gjh_open;
	uint32_t gjh_handle;
} gfx_job_handle_t;

typedef struct gfx_display_commit {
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
	gfx_display_state_t gdc_state_snapshot;
	gfx_bo_t *gdc_bos[GFX_DISPLAY_MAX_PLANES];
	gfx_sync_t *gdc_deps[GFX_DISPLAY_MAX_DEPS];
	uint64_t gdc_dep_points[GFX_DISPLAY_MAX_DEPS];
	gfx_sync_t *gdc_completion_fence;
	gfx_sync_t *gdc_release_fence;
	gfx_provider_inst_t *gdc_provider;
} gfx_display_commit_t;

typedef struct gfx_display_handle {
	list_node_t gdh_link;
	gfx_display_commit_t *gdh_commit;
	gfx_open_t *gdh_open;
	uint32_t gdh_handle;
} gfx_display_handle_t;

typedef struct gfx_display_lease {
	list_node_t gdl_link;
	uint32_t gdl_id;
	uint32_t gdl_state;
	uint32_t gdl_flags;
	uint32_t gdl_refcount;
	uint32_t gdl_handle_count;
	uint32_t gdl_export_count;
	uint64_t gdl_generation;
	gfx_provider_inst_t *gdl_provider;
	gfx_open_t *gdl_creator;
} gfx_display_lease_t;

typedef struct gfx_display_lease_handle {
	list_node_t gdlh_link;
	gfx_display_lease_t *gdlh_lease;
	gfx_open_t *gdlh_open;
	uint32_t gdlh_handle;
} gfx_display_lease_handle_t;

typedef struct gfx_accel_delegation {
	list_node_t gdlg_link;
	uint32_t gdlg_id;
	uint32_t gdlg_state;
	uint32_t gdlg_caps;
	uint32_t gdlg_refcount;
	uint32_t gdlg_handle_count;
	uint32_t gdlg_export_count;
	uint64_t gdlg_generation;
	gfx_provider_inst_t *gdlg_provider;
	gfx_open_t *gdlg_creator;
} gfx_accel_delegation_t;

typedef struct gfx_delegation_handle {
	list_node_t gdlgh_link;
	gfx_accel_delegation_t *gdlgh_delegation;
	gfx_open_t *gdlgh_open;
	uint32_t gdlgh_handle;
} gfx_delegation_handle_t;

static dev_info_t *gfx_dip;
static kmutex_t gfx_lock;
static list_t gfx_display_providers;
static list_t gfx_accel_providers;
static list_t gfx_memory_domains;
static list_t gfx_export_objects;
static list_t gfx_bos;
static list_t gfx_opens;
static list_t gfx_syncs;
static list_t gfx_vms;
static list_t gfx_jobs;
static list_t gfx_queues;
static list_t gfx_display_commits;
static list_t gfx_display_leases;
static list_t gfx_delegations;
static kcondvar_t gfx_sync_cv;
static uint32_t gfx_next_clone_id = 1;
static uint32_t gfx_next_export_id = 1;
static uint32_t gfx_next_bo_id = 1;
static uint32_t gfx_next_attachment_id = 1;
static uint32_t gfx_next_sync_id = 1;
static uint32_t gfx_next_vm_id = 1;
static uint32_t gfx_next_vm_mapping_id = 1;
static uint32_t gfx_next_job_id = 1;
static uint32_t gfx_next_queue_id = 1;
static uint32_t gfx_next_display_commit_id = 1;
static uint32_t gfx_next_display_lease_id = 1;
static uint32_t gfx_next_delegation_id = 1;
static uint32_t gfx_display_commit_count;
static uint32_t gfx_display_lease_count;
static uint32_t gfx_delegation_count;
static uint64_t gfx_display_topology_gen = 1;
static uint64_t gfx_next_job_seq = 1;
static uint64_t gfx_sched_dispatch_seq;
static boolean_t gfx_scheduler_active;
static boolean_t gfx_scheduler_rerun;
static uint32_t gfx_vm_count;
static uint32_t gfx_job_count;
static uint32_t gfx_queue_count;
static uint64_t gfx_bo_bytes;
static uint32_t gfx_open_count;
static vnodeops_t *gfx_export_vnodeops;

int gfx_core_open(dev_t *, int, int, cred_t *);
int gfx_core_close(dev_t, int, int, cred_t *);
int gfx_core_ioctl(dev_t, int, intptr_t, int, cred_t *, int *);
int gfx_core_devmap(dev_t, devmap_cookie_t, offset_t, size_t, size_t *,
    uint_t);
int gfx_core_attach(dev_info_t *);
int gfx_core_detach(void);
int gfx_core_getinfo(ddi_info_cmd_t, void *, void **);
static int gfx_provider_register_common(gfx_provider_role_t, const void *,
    uint32_t, uint32_t, uint32_t, uint32_t, const char *, uint32_t,
    const gfx_engine_desc_t *, uint32_t, const gfx_accel_ops_t *, void *,
    const gfx_display_provider_t *);
static int gfx_provider_unregister_common(gfx_provider_role_t, const void *);
static int gfx_export_vop_open(vnode_t **, int, cred_t *, caller_context_t *);
static int gfx_export_vop_close(vnode_t *, int, int, offset_t, cred_t *,
    caller_context_t *);
static int gfx_export_vop_inactive(vnode_t *, cred_t *, caller_context_t *);
static int gfx_export_vop_poll(vnode_t *, short, int, short *,
    struct pollhead **, caller_context_t *);
static void gfx_open_release_locked(gfx_open_t *);
static void gfx_open_bo_cleanup_locked(gfx_open_t *);
static void gfx_open_sync_cleanup_locked(gfx_open_t *);
static void gfx_open_vm_cleanup_locked(gfx_open_t *);
static void gfx_open_job_cleanup_locked(gfx_open_t *);
static void gfx_open_queue_cleanup_locked(gfx_open_t *);
static void gfx_bo_hold_locked(gfx_bo_t *);
static void gfx_bo_release_locked(gfx_bo_t *);
static void gfx_sync_hold_locked(gfx_sync_t *);
static void gfx_sync_release_locked(gfx_sync_t *);
static void gfx_sync_notify_locked(gfx_sync_t *);
static void gfx_sync_error_locked(gfx_sync_t *);
static void gfx_sync_handle_remove_locked(gfx_sync_handle_t *);
static gfx_sync_handle_t *gfx_sync_handle_find_locked(gfx_open_t *, uint32_t);
static void gfx_vm_hold_locked(gfx_vm_t *);
static void gfx_vm_release_locked(gfx_vm_t *);
static void gfx_vm_provider_destroy_locked(gfx_vm_t *, boolean_t);
static void gfx_vm_handle_remove_locked(gfx_vm_handle_t *);
static gfx_vm_handle_t *gfx_vm_handle_find_locked(gfx_open_t *, uint32_t);
static void gfx_job_hold_locked(gfx_job_t *);
static void gfx_job_release_locked(gfx_job_t *);
static void gfx_job_terminalize_locked(gfx_job_t *, boolean_t);
static void gfx_job_progress_locked(void);
static void gfx_jobs_terminalize_provider_locked(gfx_provider_inst_t *);
static void gfx_job_handle_remove_locked(gfx_job_handle_t *);
static gfx_job_handle_t *gfx_job_handle_find_locked(gfx_open_t *, uint32_t);
static gfx_job_handle_t *gfx_job_handle_find_token_locked(gfx_open_t *,
    uint64_t);
static void gfx_queue_hold_locked(gfx_queue_t *);
static void gfx_queue_release_locked(gfx_queue_t *);
static void gfx_queue_handle_remove_locked(gfx_queue_handle_t *);
static void gfx_open_display_cleanup_locked(gfx_open_t *);
static void gfx_display_commit_hold_locked(gfx_display_commit_t *);
static void gfx_display_commit_release_locked(gfx_display_commit_t *);
static void gfx_display_commit_terminalize_locked(gfx_display_commit_t *,
    boolean_t);
static void gfx_display_commit_complete_locked(gfx_display_commit_t *,
    boolean_t);
static void gfx_display_progress_locked(void);
static void gfx_display_commits_terminalize_provider_locked(
    gfx_provider_inst_t *);
static void gfx_display_handle_remove_locked(gfx_display_handle_t *);
static gfx_display_handle_t *gfx_display_handle_find_locked(gfx_open_t *,
    uint32_t);
static void gfx_display_event_post_locked(gfx_provider_inst_t *, uint32_t,
    uint64_t, uint64_t, uint64_t);
static void gfx_display_event_pollwake_locked(gfx_provider_inst_t *);
static int gfx_display_scanout_release_locked(gfx_provider_inst_t *,
    boolean_t);
static int gfx_ioc_display_topology(dev_t, intptr_t, int);
static int gfx_ioc_display_owner_acquire(dev_t, intptr_t, int);
static int gfx_ioc_display_owner_release(dev_t, intptr_t, int);
static int gfx_ioc_display_owner_query(dev_t, intptr_t, int);
static int gfx_ioc_display_commit(dev_t, intptr_t, int);
static int gfx_ioc_display_commit_query(dev_t, intptr_t, int);
static int gfx_ioc_display_commit_destroy(dev_t, intptr_t, int);
static int gfx_ioc_display_set_power(dev_t, intptr_t, int);
static int gfx_ioc_display_reset(dev_t, intptr_t, int);
static int gfx_ioc_display_disable(dev_t, intptr_t, int);
static int gfx_ioc_display_event_read(dev_t, intptr_t, int);
static void gfx_display_lease_hold_locked(gfx_display_lease_t *);
static void gfx_display_lease_release_locked(gfx_display_lease_t *);
static void gfx_display_lease_revoke_locked(gfx_display_lease_t *);
static void gfx_display_lease_handle_remove_locked(
    gfx_display_lease_handle_t *);
static gfx_display_lease_handle_t *gfx_display_lease_handle_find_locked(
    gfx_open_t *, uint32_t);
static void gfx_display_leases_revoke_open_locked(gfx_open_t *);
static void gfx_display_leases_revoke_provider_locked(
    gfx_provider_inst_t *);
static int gfx_ioc_display_lease_create(dev_t, intptr_t, int);
static int gfx_ioc_display_lease_query(dev_t, intptr_t, int);
static int gfx_ioc_display_lease_revoke(dev_t, intptr_t, int);
static int gfx_ioc_display_lease_destroy(dev_t, intptr_t, int);
static void gfx_delegation_hold_locked(gfx_accel_delegation_t *);
static void gfx_delegation_release_locked(gfx_accel_delegation_t *);
static void gfx_delegation_revoke_locked(gfx_accel_delegation_t *);
static void gfx_delegation_handle_remove_locked(gfx_delegation_handle_t *);
static gfx_delegation_handle_t *gfx_delegation_handle_find_locked(
    gfx_open_t *, uint32_t);
static uint32_t gfx_delegation_handle_alloc_locked(gfx_open_t *);
static uint32_t gfx_delegation_handle_add_locked(gfx_open_t *,
    gfx_accel_delegation_t *, gfx_delegation_handle_t *);
static boolean_t gfx_open_has_delegation_locked(gfx_open_t *,
    gfx_provider_inst_t *, uint32_t);
static void gfx_delegations_revoke_open_locked(gfx_open_t *);
static void gfx_delegations_revoke_provider_locked(gfx_provider_inst_t *);
static void gfx_open_delegation_cleanup_locked(gfx_open_t *);
static int gfx_ioc_accel_delegation_create(dev_t, intptr_t, int);
static int gfx_ioc_accel_delegation_query(dev_t, intptr_t, int);
static int gfx_ioc_accel_delegation_revoke(dev_t, intptr_t, int);
static int gfx_ioc_accel_delegation_destroy(dev_t, intptr_t, int);
static gfx_queue_handle_t *gfx_queue_handle_find_locked(gfx_open_t *,
    uint32_t);
static gfx_engine_desc_t *gfx_provider_engine_locked(gfx_provider_inst_t *,
    uint32_t);
static void gfx_scheduler_dispatch_locked(void);
static int gfx_ioc_engine_query(dev_t, intptr_t, int);
static int gfx_ioc_queue_create(dev_t, intptr_t, int);
static int gfx_ioc_queue_query(dev_t, intptr_t, int);
static int gfx_ioc_queue_destroy(dev_t, intptr_t, int);
static int gfx_ioc_vm_create(dev_t, intptr_t, int);
static int gfx_ioc_vm_bind(dev_t, intptr_t, int);
static int gfx_ioc_vm_unbind(dev_t, intptr_t, int);
static int gfx_ioc_vm_query(dev_t, intptr_t, int);
static int gfx_ioc_vm_destroy(dev_t, intptr_t, int);
static int gfx_ioc_job_submit(dev_t, intptr_t, int);
static int gfx_ioc_job_query(dev_t, intptr_t, int);
static int gfx_ioc_job_destroy(dev_t, intptr_t, int);
static int gfx_ioc_accel_reset(dev_t, intptr_t, int);
static int gfx_ioc_sync_create(dev_t, intptr_t, int);
static int gfx_ioc_sync_signal(dev_t, intptr_t, int);
static int gfx_ioc_sync_reset(dev_t, intptr_t, int);
static int gfx_ioc_sync_error(dev_t, intptr_t, int);
static int gfx_ioc_sync_query(dev_t, intptr_t, int);
static int gfx_ioc_sync_wait(dev_t, intptr_t, int);
static int gfx_ioc_sync_destroy(dev_t, intptr_t, int);
static int gfx_ioc_bo_create(dev_t, intptr_t, int);
static int gfx_ioc_bo_query(dev_t, intptr_t, int);
static int gfx_ioc_bo_destroy(dev_t, intptr_t, int);
static int gfx_ioc_bo_attach(dev_t, intptr_t, int);
static int gfx_ioc_bo_detach(dev_t, intptr_t, int);
static int gfx_ioc_bo_accounting(dev_t, intptr_t, int);
static gfx_open_t *gfx_open_find_locked(minor_t);
static boolean_t gfx_export_type_rights_valid(uint32_t, uint32_t);

static const fs_operation_def_t gfx_export_vnodeops_table[] = {
	{ VOPNAME_OPEN, (fs_generic_func_p)gfx_export_vop_open },
	{ VOPNAME_CLOSE, (fs_generic_func_p)gfx_export_vop_close },
	{ VOPNAME_INACTIVE, (fs_generic_func_p)gfx_export_vop_inactive },
	{ VOPNAME_POLL, (fs_generic_func_p)gfx_export_vop_poll },
	{ NULL, NULL }
};

static struct modlmisc gfx_modlmisc = {
	&mod_miscops, "experimental gfx core interfaces"
};

static struct modlinkage modlinkage = {
	MODREV_1, { &gfx_modlmisc, NULL }
};

int
_init(void)
{
	int error;

	mutex_init(&gfx_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&gfx_display_providers, sizeof (gfx_provider_inst_t),
	    offsetof(gfx_provider_inst_t, gpi_link));
	list_create(&gfx_accel_providers, sizeof (gfx_provider_inst_t),
	    offsetof(gfx_provider_inst_t, gpi_link));
	list_create(&gfx_memory_domains, sizeof (gfx_memory_domain_entry_t),
	    offsetof(gfx_memory_domain_entry_t, gmde_link));
	list_create(&gfx_export_objects, sizeof (gfx_export_obj_t),
	    offsetof(gfx_export_obj_t, geo_link));
	list_create(&gfx_bos, sizeof (gfx_bo_t), offsetof(gfx_bo_t, gbo_link));
	list_create(&gfx_opens, sizeof (gfx_open_t),
	    offsetof(gfx_open_t, go_link));
	list_create(&gfx_syncs, sizeof (gfx_sync_t),
	    offsetof(gfx_sync_t, gsy_link));
	list_create(&gfx_vms, sizeof (gfx_vm_t), offsetof(gfx_vm_t, gvm_link));
	list_create(&gfx_jobs, sizeof (gfx_job_t),
	    offsetof(gfx_job_t, gjb_link));
	list_create(&gfx_queues, sizeof (gfx_queue_t),
	    offsetof(gfx_queue_t, gqu_link));
	list_create(&gfx_display_commits, sizeof (gfx_display_commit_t),
	    offsetof(gfx_display_commit_t, gdc_link));
	list_create(&gfx_display_leases, sizeof (gfx_display_lease_t),
	    offsetof(gfx_display_lease_t, gdl_link));
	list_create(&gfx_delegations, sizeof (gfx_accel_delegation_t),
	    offsetof(gfx_accel_delegation_t, gdlg_link));
	cv_init(&gfx_sync_cv, NULL, CV_DEFAULT, NULL);

	error = vn_make_ops("gfx_export", gfx_export_vnodeops_table,
	    &gfx_export_vnodeops);
	if (error != 0) {
		cv_destroy(&gfx_sync_cv);
		list_destroy(&gfx_delegations);
		list_destroy(&gfx_display_leases);
		list_destroy(&gfx_display_commits);
		list_destroy(&gfx_queues);
		list_destroy(&gfx_jobs);
		list_destroy(&gfx_vms);
		list_destroy(&gfx_syncs);
		list_destroy(&gfx_opens);
		list_destroy(&gfx_bos);
		list_destroy(&gfx_export_objects);
		list_destroy(&gfx_memory_domains);
		list_destroy(&gfx_accel_providers);
		list_destroy(&gfx_display_providers);
		mutex_destroy(&gfx_lock);
		return (error);
	}

	error = mod_install(&modlinkage);
	if (error != 0) {
		vn_freevnodeops(gfx_export_vnodeops);
		cv_destroy(&gfx_sync_cv);
		list_destroy(&gfx_delegations);
		list_destroy(&gfx_display_leases);
		list_destroy(&gfx_display_commits);
		list_destroy(&gfx_queues);
		list_destroy(&gfx_jobs);
		list_destroy(&gfx_vms);
		list_destroy(&gfx_syncs);
		list_destroy(&gfx_opens);
		list_destroy(&gfx_bos);
		list_destroy(&gfx_export_objects);
		list_destroy(&gfx_memory_domains);
		list_destroy(&gfx_accel_providers);
		list_destroy(&gfx_display_providers);
		mutex_destroy(&gfx_lock);
	}
	return (error);
}

int
_fini(void)
{
	int error;

	mutex_enter(&gfx_lock);
	if (gfx_dip != NULL ||
	    !list_is_empty(&gfx_opens) ||
	    !list_is_empty(&gfx_export_objects) ||
	    !list_is_empty(&gfx_bos) ||
	    !list_is_empty(&gfx_syncs) ||
	    !list_is_empty(&gfx_vms) ||
	    !list_is_empty(&gfx_jobs) ||
	    !list_is_empty(&gfx_queues) ||
	    !list_is_empty(&gfx_display_commits) ||
	    !list_is_empty(&gfx_display_leases) ||
	    !list_is_empty(&gfx_delegations) ||
	    !list_is_empty(&gfx_memory_domains) ||
	    !list_is_empty(&gfx_display_providers) ||
	    !list_is_empty(&gfx_accel_providers)) {
		mutex_exit(&gfx_lock);
		return (EBUSY);
	}
	mutex_exit(&gfx_lock);

	error = mod_remove(&modlinkage);
	if (error == 0) {
		vn_freevnodeops(gfx_export_vnodeops);
		cv_destroy(&gfx_sync_cv);
		list_destroy(&gfx_delegations);
		list_destroy(&gfx_display_leases);
		list_destroy(&gfx_display_commits);
		list_destroy(&gfx_queues);
		list_destroy(&gfx_jobs);
		list_destroy(&gfx_vms);
		list_destroy(&gfx_syncs);
		list_destroy(&gfx_opens);
		list_destroy(&gfx_bos);
		list_destroy(&gfx_export_objects);
		list_destroy(&gfx_memory_domains);
		list_destroy(&gfx_accel_providers);
		list_destroy(&gfx_display_providers);
		mutex_destroy(&gfx_lock);
	}
	return (error);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}

static list_t *
gfx_role_list(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (&gfx_display_providers);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (&gfx_accel_providers);
	return (NULL);
}

static uint32_t
gfx_role_capability(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (GFX_CAP_DISPLAY);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (GFX_CAP_RENDER);
	return (0);
}

static uint32_t
gfx_role_node_type(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (GFX_NODE_DISPLAY);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (GFX_NODE_RENDER);
	return (GFX_NODE_NONE);
}

static uint32_t
gfx_role_memory_owner(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (GFX_MEMORY_OWNER_DISPLAY);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (GFX_MEMORY_OWNER_ACCEL);
	return (GFX_MEMORY_OWNER_CORE);
}

static const char *
gfx_role_node_prefix(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return ("display");
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return ("render");
	return ("unknown");
}

static minor_t
gfx_role_minor(gfx_provider_role_t role, uint32_t instance)
{
	minor_t minor = (minor_t)(instance & GFX_MINOR_INSTANCE_MASK);

	if (role == GFX_PROVIDER_ROLE_ACCEL)
		minor |= (minor_t)GFX_MINOR_ACCEL_BIT;
	return (minor);
}

static gfx_provider_role_t
gfx_minor_role(minor_t node_minor)
{
	if ((node_minor & GFX_MINOR_ACCEL_BIT) != 0)
		return (GFX_PROVIDER_ROLE_ACCEL);
	return (GFX_PROVIDER_ROLE_DISPLAY);
}

static gfx_provider_inst_t *
gfx_find_provider_by_minor_locked(minor_t node_minor)
{
	gfx_provider_role_t role = gfx_minor_role(node_minor);
	list_t *list = gfx_role_list(role);
	gfx_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (p->gpi_minor == node_minor && !p->gpi_withdrawn)
			return (p);
	}
	return (NULL);
}

static gfx_provider_inst_t *
gfx_find_provider_by_desc_locked(gfx_provider_role_t role, const void *desc)
{
	list_t *list = gfx_role_list(role);
	gfx_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (p->gpi_desc == desc)
			return (p);
	}
	return (NULL);
}

static gfx_provider_inst_t *
gfx_find_provider_by_name_locked(gfx_provider_role_t role, const char *name)
{
	list_t *list = gfx_role_list(role);
	gfx_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (strcmp(p->gpi_name, name) == 0)
			return (p);
	}
	return (NULL);
}

static uint32_t
gfx_alloc_instance_locked(gfx_provider_role_t role)
{
	uint32_t instance;

	for (instance = 0; instance < GFX_MAX_INSTANCES; instance++) {
		if (gfx_find_provider_by_minor_locked(
		    gfx_role_minor(role, instance)) == NULL)
			return (instance);
	}
	return (GFX_INSTANCE_NONE);
}

static void
gfx_provider_hold_locked(gfx_provider_inst_t *p)
{
	p->gpi_refcount++;
}

static void
gfx_provider_release_locked(gfx_provider_inst_t *p)
{
	if (--p->gpi_refcount != 0)
		return;
	kmem_free(p, sizeof (*p));
}

static int
gfx_provider_validate(gfx_provider_role_t role, const void *desc,
    uint32_t size, uint32_t version, uint32_t expected_size,
    uint32_t expected_version, const char *name, uint32_t capabilities)
{
	uint32_t role_cap = gfx_role_capability(role);

	if (role_cap == 0 || desc == NULL || size != expected_size ||
	    version != expected_version || name == NULL || name[0] == '\0' ||
	    strnlen(name, GFX_PROVIDER_NAME_MAX) >= GFX_PROVIDER_NAME_MAX)
		return (EINVAL);
	if ((capabilities & role_cap) == 0 ||
	    (capabilities & ~role_cap) != 0)
		return (EINVAL);
	return (0);
}

static int
gfx_accel_engines_validate(const gfx_engine_desc_t *engines, uint32_t count)
{
	uint32_t i;
	uint32_t j;

	if (engines == NULL || count == 0 ||
	    count > GFX_ACCEL_MAX_ENGINES)
		return (EINVAL);
	for (i = 0; i < count; i++) {
		const gfx_engine_desc_t *e = &engines[i];

		if (e->ged_size != sizeof (*e) ||
		    e->ged_version != GFX_ENGINE_DESC_VERSION ||
		    e->ged_capabilities == 0 ||
		    (e->ged_capabilities & ~GFX_ENGINE_CAP_MASK) != 0 ||
		    e->ged_priorities == 0 ||
		    e->ged_priorities > GFX_ENGINE_MAX_PRIORITIES ||
		    e->ged_max_queue_depth == 0 ||
		    e->ged_max_queue_depth > GFX_ENGINE_MAX_QUEUE_DEPTH ||
		    e->ged_max_active == 0 ||
		    e->ged_max_active > GFX_ENGINE_MAX_ACTIVE ||
		    e->ged_reserved != 0 || e->ged_name[0] == '\0' ||
		    strnlen(e->ged_name, GFX_ENGINE_NAME_MAX) >=
		    GFX_ENGINE_NAME_MAX)
			return (EINVAL);
		for (j = 0; j < i; j++) {
			if (engines[j].ged_id == e->ged_id)
				return (EINVAL);
		}
	}
	return (0);
}

static int
gfx_accel_ops_validate(const gfx_accel_ops_t *ops, void *priv)
{
	boolean_t any_vm;
	boolean_t all_vm;

	if (ops == NULL)
		return (EINVAL);
	if (ops->gao_size != sizeof (*ops) ||
	    ops->gao_version != GFX_ACCEL_OPS_VERSION ||
	    (ops->gao_submit == NULL && ops->gao_submit_job == NULL))
		return (EINVAL);
	any_vm = (ops->gao_vm_create != NULL ||
	    ops->gao_vm_destroy != NULL || ops->gao_vm_bind != NULL ||
	    ops->gao_vm_unbind != NULL);
	all_vm = (ops->gao_vm_create != NULL &&
	    ops->gao_vm_destroy != NULL && ops->gao_vm_bind != NULL &&
	    ops->gao_vm_unbind != NULL);
	if (any_vm && !all_vm)
		return (EINVAL);
	return (0);
}

static int
gfx_display_descs_validate(const gfx_display_provider_t *dprov)
{
	const gfx_display_connector_desc_t *c;
	const gfx_display_head_desc_t *h;
	const gfx_display_plane_desc_t *pl;
	uint32_t i;
	uint32_t j;

	if (dprov == NULL || dprov->gdp_connector_count == 0 ||
	    dprov->gdp_connector_count > GFX_DISPLAY_MAX_CONNECTORS ||
	    dprov->gdp_head_count == 0 ||
	    dprov->gdp_head_count > GFX_DISPLAY_MAX_HEADS ||
	    dprov->gdp_plane_count == 0 ||
	    dprov->gdp_plane_count > GFX_DISPLAY_MAX_PLANES ||
	    dprov->gdp_connectors == NULL || dprov->gdp_heads == NULL ||
	    dprov->gdp_planes == NULL)
		return (EINVAL);
	for (i = 0; i < dprov->gdp_connector_count; i++) {
		c = &dprov->gdp_connectors[i];
		if (c->gdcd_type < GFX_DISPLAY_CONNECTOR_VIRTUAL ||
		    c->gdcd_type > GFX_DISPLAY_CONNECTOR_DSI ||
		    c->gdcd_status > GFX_DISPLAY_CONNECTOR_UNKNOWN ||
		    c->gdcd_reserved != 0 || c->gdcd_name[0] == '\0' ||
		    strnlen(c->gdcd_name, GFX_DISPLAY_NAME_MAX) >=
		    GFX_DISPLAY_NAME_MAX)
			return (EINVAL);
		for (j = 0; j < i; j++) {
			if (dprov->gdp_connectors[j].gdcd_id == c->gdcd_id)
				return (EINVAL);
		}
	}
	for (i = 0; i < dprov->gdp_head_count; i++) {
		h = &dprov->gdp_heads[i];
		if (h->gdhd_max_width == 0 || h->gdhd_max_height == 0 ||
		    h->gdhd_reserved[0] != 0 || h->gdhd_reserved[1] != 0 ||
		    h->gdhd_reserved[2] != 0)
			return (EINVAL);
		for (j = 0; j < i; j++) {
			if (dprov->gdp_heads[j].gdhd_id == h->gdhd_id)
				return (EINVAL);
		}
		for (j = 0; j < dprov->gdp_connector_count; j++) {
			if (dprov->gdp_connectors[j].gdcd_id ==
			    h->gdhd_connector_id)
				break;
		}
		if (j == dprov->gdp_connector_count)
			return (EINVAL);
	}
	for (i = 0; i < dprov->gdp_plane_count; i++) {
		pl = &dprov->gdp_planes[i];
		if ((pl->gdpd_formats & GFX_FORMAT_MASK) == 0 ||
		    (pl->gdpd_formats & ~GFX_FORMAT_MASK) != 0 ||
		    pl->gdpd_max_width == 0 || pl->gdpd_max_height == 0 ||
		    (pl->gdpd_stride_align != 0 &&
		    (pl->gdpd_stride_align & (pl->gdpd_stride_align - 1)) !=
		    0) || pl->gdpd_reserved[0] != 0 ||
		    pl->gdpd_reserved[1] != 0)
			return (EINVAL);
		for (j = 0; j < i; j++) {
			if (dprov->gdp_planes[j].gdpd_id == pl->gdpd_id)
				return (EINVAL);
		}
		for (j = 0; j < dprov->gdp_head_count; j++) {
			if (dprov->gdp_heads[j].gdhd_id == pl->gdpd_head_id)
				break;
		}
		if (j == dprov->gdp_head_count)
			return (EINVAL);
	}
	return (0);
}

static int
gfx_display_ops_validate(const gfx_display_ops_t *ops, void *priv)
{
	if (ops == NULL)
		return (EINVAL);
	if (ops->gdo_size != sizeof (*ops) ||
	    ops->gdo_version != GFX_DISPLAY_OPS_VERSION ||
	    ops->gdo_commit == NULL)
		return (EINVAL);
	return (0);
}

static int
gfx_provider_register_common(gfx_provider_role_t role, const void *desc,
    uint32_t size, uint32_t version, uint32_t expected_size,
    uint32_t expected_version, const char *name, uint32_t capabilities,
    const gfx_engine_desc_t *engines, uint32_t engine_count,
    const gfx_accel_ops_t *ops, void *priv,
    const gfx_display_provider_t *dprov)
{
	gfx_provider_inst_t *p;
	list_t *list;
	dev_info_t *dip;
	uint32_t instance;
	minor_t minor;
	char node_name[GFX_NODE_NAME_MAX];
	int error;

	error = gfx_provider_validate(role, desc, size, version,
	    expected_size, expected_version, name, capabilities);
	if (error != 0)
		return (error);
	if (role == GFX_PROVIDER_ROLE_ACCEL) {
		error = gfx_accel_engines_validate(engines, engine_count);
		if (error == 0)
			error = gfx_accel_ops_validate(ops, priv);
		if (dprov != NULL)
			error = EINVAL;
	} else if (engines != NULL || engine_count != 0 ||
	    ops != NULL || priv != NULL) {
		error = EINVAL;
	} else {
		error = gfx_display_descs_validate(dprov);
		if (error == 0)
			error = gfx_display_ops_validate(dprov->gdp_ops,
			    dprov->gdp_priv);
	}
	if (error != 0)
		return (error);

	p = kmem_zalloc(sizeof (*p), KM_SLEEP);
	if (p == NULL)
		return (ENOMEM);
	list_link_init(&p->gpi_link);

	mutex_enter(&gfx_lock);
	if (gfx_dip == NULL) {
		error = EBUSY;
		goto fail;
	}
	list = gfx_role_list(role);
	if (gfx_find_provider_by_desc_locked(role, desc) != NULL ||
	    gfx_find_provider_by_name_locked(role, name) != NULL) {
		error = EEXIST;
		goto fail;
	}
	instance = gfx_alloc_instance_locked(role);
	if (instance == GFX_INSTANCE_NONE) {
		error = ENOSPC;
		goto fail;
	}
	minor = gfx_role_minor(role, instance);
	(void) snprintf(node_name, sizeof (node_name), "%s%u",
	    gfx_role_node_prefix(role), instance);
	p->gpi_desc = desc;
	p->gpi_role = role;
	p->gpi_capabilities = capabilities;
	p->gpi_instance = instance;
	p->gpi_minor = minor;
	p->gpi_open_count = 0;
	p->gpi_export_count = 0;
	p->gpi_bo_count = 0;
	p->gpi_attachment_count = 0;
	p->gpi_engine_count = engine_count;
	if (engine_count != 0)
		(void) memcpy(p->gpi_engines, engines,
		    engine_count * sizeof (gfx_engine_desc_t));
	if (ops != NULL) {
		p->gpi_has_ops = B_TRUE;
		p->gpi_ops = *ops;
		p->gpi_priv = priv;
	}
	if (dprov != NULL) {
		p->gpi_connector_count = dprov->gdp_connector_count;
		p->gpi_head_count = dprov->gdp_head_count;
		p->gpi_plane_count = dprov->gdp_plane_count;
		(void) memcpy(p->gpi_connectors, dprov->gdp_connectors,
		    dprov->gdp_connector_count *
		    sizeof (gfx_display_connector_desc_t));
		(void) memcpy(p->gpi_heads, dprov->gdp_heads,
		    dprov->gdp_head_count * sizeof (gfx_display_head_desc_t));
		(void) memcpy(p->gpi_planes, dprov->gdp_planes,
		    dprov->gdp_plane_count * sizeof (gfx_display_plane_desc_t));
		if (dprov->gdp_ops != NULL) {
			p->gpi_has_display_ops = B_TRUE;
			p->gpi_display_ops = *dprov->gdp_ops;
			p->gpi_display_priv = dprov->gdp_priv;
		}
		p->gpi_display_powered = B_TRUE;
	}
	p->gpi_refcount = 1;
	p->gpi_published = B_FALSE;
	p->gpi_withdrawn = B_FALSE;
	(void) strlcpy(p->gpi_name, name, sizeof (p->gpi_name));
	(void) strlcpy(p->gpi_node_name, node_name,
	    sizeof (p->gpi_node_name));
	list_insert_tail(list, p);
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		gfx_display_topology_gen++;
	dip = gfx_dip;
	mutex_exit(&gfx_lock);

	if (ddi_create_minor_node(dip, node_name, S_IFCHR, minor,
	    DDI_PSEUDO, 0) != DDI_SUCCESS) {
		mutex_enter(&gfx_lock);
		list_remove(list, p);
		mutex_exit(&gfx_lock);
		kmem_free(p, sizeof (*p));
		return (ENXIO);
	}

	mutex_enter(&gfx_lock);
	p->gpi_published = B_TRUE;
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(p, sizeof (*p));
	return (error);
}

static int
gfx_provider_unregister_common(gfx_provider_role_t role, const void *desc)
{
	gfx_provider_inst_t *p;
	gfx_sync_t *s;
	list_t *list = gfx_role_list(role);
	dev_info_t *dip;
	int error = 0;

	if (list == NULL || desc == NULL)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	p = gfx_find_provider_by_desc_locked(role, desc);
	if (p == NULL || !p->gpi_published) {
		error = EINVAL;
	} else {
		/*
		 * Withdrawal removes the active role and node immediately, but
		 * existing opens, exports, BOs and attachments keep the
		 * provider record pinned until their references drain.  The
		 * registry reference is transferred through minor-node removal
		 * and then released; the last reference frees the record.
		 *
		 * Synchronization objects created on the withdrawn role are
		 * core-owned but provider-bound: terminalize them with an error
		 * so waiters cannot hang on completion that can never arrive.
		 */
		p->gpi_withdrawn = B_TRUE;
		p->gpi_published = B_FALSE;
		if (role == GFX_PROVIDER_ROLE_DISPLAY) {
			/*
			 * Display provider withdrawal must quiesce scanout
			 * before unregistering.  Revoke leases, terminalize
			 * commits, release active scanout references, clear
			 * ownership and tell observers the display is gone.
			 */
			gfx_display_leases_revoke_provider_locked(p);
			gfx_display_commits_terminalize_provider_locked(p);
			gfx_display_scanout_release_locked(p, B_TRUE);
			if (p->gpi_display_owner_lease != NULL) {
				gfx_display_lease_release_locked(
				    p->gpi_display_owner_lease);
				p->gpi_display_owner_lease = NULL;
			}
			if (p->gpi_display_owner != NULL) {
				gfx_open_t *owner = p->gpi_display_owner;

				p->gpi_display_owner = NULL;
				p->gpi_display_owner_gen++;
				gfx_open_release_locked(owner);
			}
			gfx_display_event_post_locked(p,
			    GFX_DISPLAY_EVENT_OWNER_CHANGED,
			    p->gpi_display_owner_gen, 0, 0);
			gfx_display_event_post_locked(p,
			    GFX_DISPLAY_EVENT_DISPLAY_LOST, 0, 0, 0);
			gfx_display_event_pollwake_locked(p);
			gfx_display_topology_gen++;
		}
		if (role == GFX_PROVIDER_ROLE_ACCEL)
			gfx_delegations_revoke_provider_locked(p);
		for (s = list_head(&gfx_syncs); s != NULL;
		    s = list_next(&gfx_syncs, s)) {
			if (s->gsy_provider == p)
				gfx_sync_error_locked(s);
		}
		if (role == GFX_PROVIDER_ROLE_ACCEL) {
			gfx_vm_t *vm;

			for (vm = list_head(&gfx_vms); vm != NULL;
			    vm = list_next(&gfx_vms, vm)) {
				if (vm->gvm_provider == p)
					gfx_vm_provider_destroy_locked(vm,
					    B_TRUE);
			}
		}
		gfx_jobs_terminalize_provider_locked(p);
		list_remove(list, p);
		dip = gfx_dip;
		mutex_exit(&gfx_lock);
		if (dip != NULL)
			ddi_remove_minor_node(dip, p->gpi_node_name);
		mutex_enter(&gfx_lock);
		gfx_provider_release_locked(p);
		mutex_exit(&gfx_lock);
		return (0);
	}
	mutex_exit(&gfx_lock);
	return (error);
}

int
gfx_display_provider_register(const gfx_display_provider_t *provider)
{
	if (provider == NULL)
		return (EINVAL);
	return (gfx_provider_register_common(GFX_PROVIDER_ROLE_DISPLAY,
	    provider, provider->gdp_size, provider->gdp_version,
	    sizeof (gfx_display_provider_t), GFX_DISPLAY_PROVIDER_VERSION,
	    provider->gdp_name, provider->gdp_capabilities, NULL, 0, NULL,
	    NULL, provider));
}

int
gfx_display_provider_unregister(const gfx_display_provider_t *provider)
{
	return (gfx_provider_unregister_common(GFX_PROVIDER_ROLE_DISPLAY,
	    provider));
}

int
gfx_display_commit_complete(const gfx_display_provider_t *provider,
    uint64_t commit_id, uint32_t status)
{
	gfx_provider_inst_t *p;
	gfx_display_commit_t *commit;

	if (provider == NULL ||
	    (status != GFX_DISPLAY_COMPLETE_OK &&
	    status != GFX_DISPLAY_COMPLETE_ERROR))
		return (EINVAL);

	mutex_enter(&gfx_lock);
	p = gfx_find_provider_by_desc_locked(GFX_PROVIDER_ROLE_DISPLAY,
	    provider);
	if (p == NULL) {
		/* Withdrawn provider: late completion is safely ignored. */
		mutex_exit(&gfx_lock);
		return (0);
	}
	for (commit = list_head(&gfx_display_commits); commit != NULL;
	    commit = list_next(&gfx_display_commits, commit)) {
		if (commit->gdc_provider != p ||
		    (uint64_t)commit->gdc_id != commit_id)
			continue;
		if (commit->gdc_state == GFX_DISPLAY_STATE_ACTIVE &&
		    commit->gdc_provider_active) {
			gfx_display_commit_hold_locked(commit);
			gfx_display_commit_complete_locked(commit,
			    status == GFX_DISPLAY_COMPLETE_OK);
			gfx_display_commit_release_locked(commit);
		}
		break;
	}
	mutex_exit(&gfx_lock);
	return (0);
}

int
gfx_accel_provider_register(const gfx_accel_provider_t *provider)
{
	if (provider == NULL)
		return (EINVAL);
	return (gfx_provider_register_common(GFX_PROVIDER_ROLE_ACCEL,
	    provider, provider->gac_size, provider->gac_version,
	    sizeof (gfx_accel_provider_t), GFX_ACCEL_PROVIDER_VERSION,
	    provider->gac_name, provider->gac_capabilities,
	    provider->gac_engines, provider->gac_engine_count,
	    provider->gac_ops, provider->gac_priv, NULL));
}

int
gfx_accel_provider_unregister(const gfx_accel_provider_t *provider)
{
	return (gfx_provider_unregister_common(GFX_PROVIDER_ROLE_ACCEL,
	    provider));
}

int
gfx_accel_job_complete(const gfx_accel_provider_t *provider,
    uint64_t job_id, uint32_t status)
{
	gfx_provider_inst_t *p;
	gfx_job_t *job;

	if (provider == NULL ||
	    (status != GFX_ACCEL_COMPLETE_OK &&
	    status != GFX_ACCEL_COMPLETE_ERROR))
		return (EINVAL);

	mutex_enter(&gfx_lock);
	p = gfx_find_provider_by_desc_locked(GFX_PROVIDER_ROLE_ACCEL,
	    provider);
	if (p == NULL) {
		/* Withdrawn provider: late completion is safely ignored. */
		mutex_exit(&gfx_lock);
		return (0);
	}
	for (job = list_head(&gfx_jobs); job != NULL;
	    job = list_next(&gfx_jobs, job)) {
		if (job->gjb_provider != p ||
		    (uint64_t)job->gjb_id != job_id)
			continue;
		if (job->gjb_state == GFX_JOB_STATE_ACTIVE &&
		    job->gjb_provider_active) {
			job->gjb_provider_active = B_FALSE;
			gfx_job_hold_locked(job);
			gfx_job_terminalize_locked(job,
			    status != GFX_ACCEL_COMPLETE_OK);
			gfx_job_release_locked(job);
		}
		break;
	}
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_memory_domain_validate(const gfx_memory_domain_t *domain)
{
	if (domain == NULL || domain->gmd_size != sizeof (*domain) ||
	    domain->gmd_version != GFX_MEMORY_DOMAIN_VERSION ||
	    domain->gmd_name == NULL || domain->gmd_name[0] == '\0' ||
	    strnlen(domain->gmd_name, GFX_MEMORY_DOMAIN_NAME_MAX) >=
	    GFX_MEMORY_DOMAIN_NAME_MAX)
		return (EINVAL);
	if (domain->gmd_provider != NULL &&
	    (domain->gmd_provider[0] == '\0' ||
	    strnlen(domain->gmd_provider, GFX_PROVIDER_NAME_MAX) >=
	    GFX_PROVIDER_NAME_MAX))
		return (EINVAL);
	if (domain->gmd_owner != GFX_MEMORY_OWNER_CORE &&
	    domain->gmd_owner != GFX_MEMORY_OWNER_DISPLAY &&
	    domain->gmd_owner != GFX_MEMORY_OWNER_ACCEL)
		return (EINVAL);
	if (domain->gmd_capabilities == 0 ||
	    (domain->gmd_capabilities & ~GFX_MEMORY_CAP_ALL) != 0)
		return (EINVAL);
	if ((domain->gmd_import_capabilities & ~GFX_MEMORY_CAP_ALL) != 0 ||
	    domain->gmd_max_bytes == 0 || domain->gmd_max_address == 0 ||
	    domain->gmd_segment_limit == 0 ||
	    (domain->gmd_segment_limit & (PAGESIZE - 1)) != 0 ||
	    domain->gmd_reserved != 0)
		return (EINVAL);
	if ((domain->gmd_iommu_capabilities & ~GFX_MEMORY_IOMMU_ALL) != 0 ||
	    (domain->gmd_iommu_requirements & ~GFX_MEMORY_IOMMU_ALL) != 0 ||
	    (domain->gmd_failure_flags & ~GFX_MEMORY_FAIL_ALL) != 0)
		return (EINVAL);
	if (domain->gmd_alignment != 0 &&
	    (domain->gmd_alignment & (domain->gmd_alignment - 1)) != 0)
		return (EINVAL);
	return (0);
}

static gfx_memory_domain_entry_t *
gfx_find_memory_domain_locked(const gfx_memory_domain_t *domain)
{
	gfx_memory_domain_entry_t *mde;

	for (mde = list_head(&gfx_memory_domains); mde != NULL;
	    mde = list_next(&gfx_memory_domains, mde)) {
		if (mde->gmde_desc == domain)
			return (mde);
	}
	return (NULL);
}

static gfx_memory_domain_entry_t *
gfx_find_memory_domain_by_name_locked(const char *name)
{
	gfx_memory_domain_entry_t *mde;

	for (mde = list_head(&gfx_memory_domains); mde != NULL;
	    mde = list_next(&gfx_memory_domains, mde)) {
		if (strcmp(mde->gmde_name, name) == 0)
			return (mde);
	}
	return (NULL);
}

int
gfx_memory_domain_register(const gfx_memory_domain_t *domain)
{
	gfx_memory_domain_entry_t *mde;
	int error;

	error = gfx_memory_domain_validate(domain);
	if (error != 0)
		return (error);

	mde = kmem_zalloc(sizeof (*mde), KM_SLEEP);
	if (mde == NULL)
		return (ENOMEM);
	list_link_init(&mde->gmde_link);

	mutex_enter(&gfx_lock);
	if (gfx_dip == NULL) {
		error = EBUSY;
		goto fail;
	}
	if (gfx_find_memory_domain_locked(domain) != NULL ||
	    gfx_find_memory_domain_by_name_locked(domain->gmd_name) != NULL) {
		error = EEXIST;
		goto fail;
	}
	mde->gmde_desc = domain;
	mde->gmde_owner = domain->gmd_owner;
	mde->gmde_capabilities = domain->gmd_capabilities;
	mde->gmde_import_capabilities = domain->gmd_import_capabilities;
	mde->gmde_alignment = domain->gmd_alignment;
	mde->gmde_max_bytes = domain->gmd_max_bytes;
	mde->gmde_max_address = domain->gmd_max_address;
	mde->gmde_segment_limit = domain->gmd_segment_limit;
	mde->gmde_iommu_capabilities = domain->gmd_iommu_capabilities;
	mde->gmde_iommu_requirements = domain->gmd_iommu_requirements;
	mde->gmde_failure_flags = domain->gmd_failure_flags;
	mde->gmde_bytes = 0;
	mde->gmde_bo_count = 0;
	mde->gmde_attachment_count = 0;
	mde->gmde_withdrawn = B_FALSE;
	(void) strlcpy(mde->gmde_name, domain->gmd_name,
	    sizeof (mde->gmde_name));
	if (domain->gmd_provider != NULL) {
		(void) strlcpy(mde->gmde_provider, domain->gmd_provider,
		    sizeof (mde->gmde_provider));
	}
	list_insert_tail(&gfx_memory_domains, mde);
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(mde, sizeof (*mde));
	return (error);
}

static void
gfx_memory_domain_maybe_free_locked(gfx_memory_domain_entry_t *mde)
{
	if (mde->gmde_withdrawn && mde->gmde_bo_count == 0 &&
	    mde->gmde_attachment_count == 0 && mde->gmde_bytes == 0)
		kmem_free(mde, sizeof (*mde));
}

int
gfx_memory_domain_unregister(const gfx_memory_domain_t *domain)
{
	gfx_memory_domain_entry_t *mde;
	int error = 0;

	if (domain == NULL)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	mde = gfx_find_memory_domain_locked(domain);
	if (mde == NULL) {
		error = EINVAL;
	} else {
		/*
		 * Withdraw the domain from active lookup immediately.  BOs and
		 * attachments already using it keep the entry and its copied
		 * constraint metadata pinned until their references drain, so
		 * the owning provider module can unload safely.
		 */
		mde->gmde_withdrawn = B_TRUE;
		list_remove(&gfx_memory_domains, mde);
		gfx_memory_domain_maybe_free_locked(mde);
		mutex_exit(&gfx_lock);
		return (0);
	}
	mutex_exit(&gfx_lock);
	return (error);
}

static uint32_t
gfx_memory_domain_count_locked(uint32_t owner)
{
	gfx_memory_domain_entry_t *mde;
	uint32_t count = 0;

	for (mde = list_head(&gfx_memory_domains); mde != NULL;
	    mde = list_next(&gfx_memory_domains, mde)) {
		if (mde->gmde_owner == owner)
			count++;
	}
	return (count);
}

static void
gfx_open_hold_locked(gfx_open_t *op)
{
	op->go_refcount++;
}

static void
gfx_open_release_locked(gfx_open_t *op)
{
	if (--op->go_refcount != 0)
		return;
	list_destroy(&op->go_bo_handles);
	list_destroy(&op->go_attachments);
	list_destroy(&op->go_sync_handles);
	list_destroy(&op->go_vm_handles);
	list_destroy(&op->go_job_handles);
	list_destroy(&op->go_queue_handles);
	list_destroy(&op->go_display_handles);
	list_destroy(&op->go_display_lease_handles);
	list_destroy(&op->go_delegation_handles);
	kmem_free(op, sizeof (*op));
}

static void
gfx_bo_hold_locked(gfx_bo_t *bo)
{
	bo->gbo_refcount++;
}

static void
gfx_bo_release_locked(gfx_bo_t *bo)
{
	gfx_memory_domain_entry_t *domain;
	gfx_provider_inst_t *provider;
	gfx_open_t *client;

	if (--bo->gbo_refcount != 0)
		return;

	list_remove(&gfx_bos, bo);
	domain = bo->gbo_domain;
	provider = bo->gbo_provider;
	client = bo->gbo_client;
	if (domain->gmde_bo_count > 0)
		domain->gmde_bo_count--;
	domain->gmde_bytes -= bo->gbo_size;
	if (provider != NULL) {
		if (provider->gpi_bo_count > 0)
			provider->gpi_bo_count--;
		gfx_provider_release_locked(provider);
	}
	client->go_bo_bytes -= bo->gbo_size;
	gfx_bo_bytes -= bo->gbo_size;
	gfx_open_release_locked(client);
	ddi_umem_free(bo->gbo_cookie);
	gfx_memory_domain_maybe_free_locked(domain);
	kmem_free(bo, sizeof (*bo));
}

static gfx_bo_handle_t *
gfx_bo_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_bo_handle_t *gbh;

	for (gbh = list_head(&op->go_bo_handles); gbh != NULL;
	    gbh = list_next(&op->go_bo_handles, gbh)) {
		if (gbh->gbh_handle == handle)
			return (gbh);
	}
	return (NULL);
}

static uint32_t
gfx_bo_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_bo_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gfx_bo_handle_add_locked(gfx_open_t *op, gfx_bo_t *bo, uint32_t rights,
    gfx_bo_handle_t *gbh)
{
	uint32_t handle = gfx_bo_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	gbh->gbh_bo = bo;
	gbh->gbh_open = op;
	gbh->gbh_handle = handle;
	gbh->gbh_rights = rights;
	list_insert_tail(&op->go_bo_handles, gbh);
	bo->gbo_handle_count++;
	gfx_bo_hold_locked(bo);
	return (handle);
}

static void
gfx_bo_handle_remove_locked(gfx_bo_handle_t *gbh)
{
	gfx_bo_t *bo = gbh->gbh_bo;

	list_remove(&gbh->gbh_open->go_bo_handles, gbh);
	if (bo->gbo_handle_count > 0)
		bo->gbo_handle_count--;
	gfx_bo_release_locked(bo);
	kmem_free(gbh, sizeof (*gbh));
}

static gfx_bo_attachment_t *
gfx_bo_attachment_find_locked(gfx_open_t *op, uint32_t id)
{
	gfx_bo_attachment_t *gba;

	for (gba = list_head(&op->go_attachments); gba != NULL;
	    gba = list_next(&op->go_attachments, gba)) {
		if (gba->gba_id == id)
			return (gba);
	}
	return (NULL);
}

static void
gfx_bo_attachment_remove_locked(gfx_bo_attachment_t *gba)
{
	gfx_bo_t *bo = gba->gba_bo;
	gfx_provider_inst_t *provider = gba->gba_provider;
	gfx_memory_domain_entry_t *domain = gba->gba_domain;

	list_remove(&gba->gba_open->go_attachments, gba);
	if (bo->gbo_attachment_count > 0)
		bo->gbo_attachment_count--;
	if (provider->gpi_attachment_count > 0)
		provider->gpi_attachment_count--;
	gfx_provider_release_locked(provider);
	if (domain->gmde_attachment_count > 0)
		domain->gmde_attachment_count--;
	gfx_memory_domain_maybe_free_locked(domain);
	gfx_bo_release_locked(bo);
	kmem_free(gba, sizeof (*gba));
}

static void
gfx_open_bo_cleanup_locked(gfx_open_t *op)
{
	gfx_bo_attachment_t *gba;
	gfx_bo_handle_t *gbh;

	while ((gba = list_head(&op->go_attachments)) != NULL)
		gfx_bo_attachment_remove_locked(gba);
	while ((gbh = list_head(&op->go_bo_handles)) != NULL)
		gfx_bo_handle_remove_locked(gbh);
}

static void
gfx_open_sync_cleanup_locked(gfx_open_t *op)
{
	gfx_sync_handle_t *gsh;

	while ((gsh = list_head(&op->go_sync_handles)) != NULL)
		gfx_sync_handle_remove_locked(gsh);
}

static void
gfx_open_vm_cleanup_locked(gfx_open_t *op)
{
	gfx_vm_handle_t *gvh;

	while ((gvh = list_head(&op->go_vm_handles)) != NULL)
		gfx_vm_handle_remove_locked(gvh);
}

static void
gfx_open_job_cleanup_locked(gfx_open_t *op)
{
	gfx_job_handle_t *gjh;

	while ((gjh = list_head(&op->go_job_handles)) != NULL)
		gfx_job_handle_remove_locked(gjh);
}

static void
gfx_open_queue_cleanup_locked(gfx_open_t *op)
{
	gfx_queue_handle_t *gqh;

	while ((gqh = list_head(&op->go_queue_handles)) != NULL)
		gfx_queue_handle_remove_locked(gqh);
}

static gfx_memory_domain_entry_t *
gfx_default_memory_domain_locked(gfx_provider_inst_t *provider)
{
	gfx_memory_domain_entry_t *mde;
	gfx_memory_domain_entry_t *core = NULL;
	gfx_memory_domain_entry_t *generic = NULL;
	uint32_t owner = gfx_role_memory_owner(provider->gpi_role);

	for (mde = list_head(&gfx_memory_domains); mde != NULL;
	    mde = list_next(&gfx_memory_domains, mde)) {
		if (mde->gmde_owner == owner &&
		    mde->gmde_provider[0] != '\0' &&
		    strcmp(mde->gmde_provider, provider->gpi_name) == 0)
			return (mde);
		if (mde->gmde_owner == owner &&
		    mde->gmde_provider[0] == '\0' && generic == NULL)
			generic = mde;
		if (mde->gmde_owner == GFX_MEMORY_OWNER_CORE && core == NULL)
			core = mde;
	}
	if (generic != NULL)
		return (generic);
	return (core);
}

static boolean_t
gfx_bo_domain_role_allowed(gfx_memory_domain_entry_t *domain,
    gfx_provider_role_t role)
{
	return (domain->gmde_owner == GFX_MEMORY_OWNER_CORE ||
	    domain->gmde_owner == gfx_role_memory_owner(role));
}

static boolean_t
gfx_bo_domains_compatible(gfx_memory_domain_entry_t *source,
    gfx_memory_domain_entry_t *target)
{
	if (source == target)
		return (B_TRUE);
	if ((target->gmde_import_capabilities &
	    source->gmde_capabilities) == 0)
		return (B_FALSE);
	return ((source->gmde_iommu_capabilities &
	    target->gmde_iommu_requirements) ==
	    target->gmde_iommu_requirements);
}

static void
gfx_bo_uncharge_locked(gfx_open_t *op, gfx_memory_domain_entry_t *domain,
    uint64_t size)
{
	op->go_bo_bytes -= size;
	domain->gmde_bytes -= size;
	gfx_bo_bytes -= size;
	gfx_open_release_locked(op);
}

static int
gfx_ioc_bo_create(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_bo_create_t ent;
	gfx_open_t *op;
	gfx_memory_domain_entry_t *domain;
	gfx_bo_t *bo;
	gfx_bo_handle_t *gbh;
	uint64_t align;
	uint64_t alloc_size;
	uint32_t handle;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbc_size != sizeof (ent) ||
	    ent.gbc_version != GFX_BO_VERSION ||
	    ent.gbc_flags != GFX_BO_FLAG_NONE || ent.gbc_reserved[0] != 0 ||
	    ent.gbc_reserved[1] != 0 || ent.gbc_bytes == 0 ||
	    ent.gbc_bytes > GFX_BO_MAX_BYTES ||
	    strnlen(ent.gbc_domain, sizeof (ent.gbc_domain)) >=
	    sizeof (ent.gbc_domain))
		return (EINVAL);
	if (ent.gbc_rights == 0)
		ent.gbc_rights = GFX_EXPORT_BO_RIGHTS;
	if (!gfx_export_type_rights_valid(GFX_EXPORT_TYPE_BO,
	    ent.gbc_rights))
		return (EINVAL);

	bo = kmem_zalloc(sizeof (*bo), KM_SLEEP);
	gbh = kmem_zalloc(sizeof (*gbh), KM_SLEEP);
	if (bo == NULL || gbh == NULL) {
		if (bo != NULL)
			kmem_free(bo, sizeof (*bo));
		if (gbh != NULL)
			kmem_free(gbh, sizeof (*gbh));
		return (ENOMEM);
	}
	list_link_init(&bo->gbo_link);
	list_link_init(&gbh->gbh_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		error = ENXIO;
		goto fail;
	}
	if (ent.gbc_domain[0] == '\0')
		domain = gfx_default_memory_domain_locked(op->go_provider);
	else
		domain = gfx_find_memory_domain_by_name_locked(ent.gbc_domain);
	if (domain == NULL) {
		mutex_exit(&gfx_lock);
		error = ENOENT;
		goto fail;
	}
	if (!gfx_bo_domain_role_allowed(domain, op->go_provider->gpi_role)) {
		mutex_exit(&gfx_lock);
		error = EACCES;
		goto fail;
	}

	align = domain->gmde_alignment != 0 ? domain->gmde_alignment : PAGESIZE;
	if (align < PAGESIZE)
		align = PAGESIZE;
	if (align > GFX_BO_MAX_BYTES) {
		mutex_exit(&gfx_lock);
		error = EINVAL;
		goto fail;
	}
	alloc_size = (ent.gbc_bytes + align - 1) & ~(align - 1);
	if (alloc_size > GFX_BO_MAX_BYTES ||
	    alloc_size > domain->gmde_max_address ||
	    op->go_bo_bytes + alloc_size > GFX_BO_CLIENT_MAX_BYTES ||
	    gfx_bo_bytes + alloc_size > GFX_BO_MAX_BYTES ||
	    domain->gmde_bytes + alloc_size > domain->gmde_max_bytes) {
		mutex_exit(&gfx_lock);
		error = ENOSPC;
		goto fail;
	}

	op->go_bo_bytes += alloc_size;
	domain->gmde_bytes += alloc_size;
	gfx_bo_bytes += alloc_size;
	gfx_open_hold_locked(op);
	if ((domain->gmde_failure_flags & GFX_MEMORY_FAIL_ALLOC) != 0) {
		gfx_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gfx_lock);
		error = ENOMEM;
		goto fail;
	}
	mutex_exit(&gfx_lock);

	bo->gbo_kvaddr = ddi_umem_alloc(alloc_size, DDI_UMEM_SLEEP,
	    &bo->gbo_cookie);
	if (bo->gbo_kvaddr == NULL) {
		mutex_enter(&gfx_lock);
		gfx_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gfx_lock);
		error = ENOMEM;
		goto fail;
	}
	bzero(bo->gbo_kvaddr, alloc_size);

	mutex_enter(&gfx_lock);
	if (op->go_closed || op->go_provider->gpi_withdrawn) {
		gfx_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gfx_lock);
		ddi_umem_free(bo->gbo_cookie);
		error = ENXIO;
		goto fail;
	}
	handle = gfx_bo_handle_alloc_locked(op);
	if (handle == 0) {
		gfx_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gfx_lock);
		ddi_umem_free(bo->gbo_cookie);
		error = EMFILE;
		goto fail;
	}

	bo->gbo_id = gfx_next_bo_id++;
	if (gfx_next_bo_id == 0)
		gfx_next_bo_id = 1;
	bo->gbo_requested = ent.gbc_bytes;
	bo->gbo_size = alloc_size;
	bo->gbo_flags = ent.gbc_flags;
	bo->gbo_domain = domain;
	bo->gbo_client = op;
	if (domain->gmde_owner != GFX_MEMORY_OWNER_CORE) {
		bo->gbo_provider = op->go_provider;
		bo->gbo_provider->gpi_bo_count++;
		gfx_provider_hold_locked(bo->gbo_provider);
	}
	list_insert_tail(&gfx_bos, bo);
	domain->gmde_bo_count++;

	gbh->gbh_bo = bo;
	gbh->gbh_open = op;
	gbh->gbh_handle = handle;
	gbh->gbh_rights = ent.gbc_rights;
	list_insert_tail(&op->go_bo_handles, gbh);
	bo->gbo_handle_count = 1;
	bo->gbo_refcount = 1;
	ent.gbc_alloc_size = alloc_size;
	ent.gbc_mmap_offset = GFX_BO_MMAP_OFFSET(handle);
	ent.gbc_handle = handle;
	ent.gbc_object_id = bo->gbo_id;
	(void) strlcpy(ent.gbc_domain, domain->gmde_name,
	    sizeof (ent.gbc_domain));
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gfx_lock);
		gbh = gfx_bo_handle_find_locked(op, handle);
		if (gbh != NULL)
			gfx_bo_handle_remove_locked(gbh);
		gfx_open_release_locked(op);
		mutex_exit(&gfx_lock);
		return (EFAULT);
	}
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (0);

fail:
	kmem_free(bo, sizeof (*bo));
	kmem_free(gbh, sizeof (*gbh));
	return (error);
}

static int
gfx_ioc_bo_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_bo_query_t ent;
	gfx_open_t *op;
	gfx_bo_handle_t *gbh;
	gfx_bo_t *bo;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbq_size != sizeof (ent) ||
	    ent.gbq_version != GFX_BO_VERSION || ent.gbq_reserved[0] != 0 ||
	    ent.gbq_reserved[1] != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	gbh = gfx_bo_handle_find_locked(op, ent.gbq_handle);
	if (gbh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	bo = gbh->gbh_bo;
	ent.gbq_object_id = bo->gbo_id;
	ent.gbq_rights = gbh->gbh_rights;
	ent.gbq_flags = bo->gbo_flags;
	ent.gbq_attachments = bo->gbo_attachment_count;
	ent.gbq_mappings = bo->gbo_mapping_count;
	ent.gbq_bytes = bo->gbo_requested;
	ent.gbq_alloc_size = bo->gbo_size;
	ent.gbq_mmap_offset = GFX_BO_MMAP_OFFSET(gbh->gbh_handle);
	(void) strlcpy(ent.gbq_domain, bo->gbo_domain->gmde_name,
	    sizeof (ent.gbq_domain));
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_bo_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_bo_destroy_t ent;
	gfx_open_t *op;
	gfx_bo_handle_t *gbh;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbd_size != sizeof (ent) ||
	    ent.gbd_version != GFX_BO_VERSION || ent.gbd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	gbh = gfx_bo_handle_find_locked(op, ent.gbd_handle);
	if (gbh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_bo_handle_remove_locked(gbh);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_bo_attach(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_bo_attach_t ent;
	gfx_open_t *op;
	gfx_bo_handle_t *gbh;
	gfx_bo_t *bo;
	gfx_memory_domain_entry_t *domain;
	gfx_bo_attachment_t *gba;
	uint32_t id;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gba_size != sizeof (ent) ||
	    ent.gba_version != GFX_BO_VERSION ||
	    (ent.gba_flags & ~GFX_BO_ATTACH_SYNTHETIC_MASK) != 0 ||
	    ent.gba_reserved != 0 ||
	    strnlen(ent.gba_domain, sizeof (ent.gba_domain)) >=
	    sizeof (ent.gba_domain))
		return (EINVAL);

	gba = kmem_zalloc(sizeof (*gba), KM_SLEEP);
	if (gba == NULL)
		return (ENOMEM);
	list_link_init(&gba->gba_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENXIO);
	}
	if (((ent.gba_flags & GFX_BO_ATTACH_SYNTHETIC_SCANOUT) != 0 &&
	    op->go_provider->gpi_role != GFX_PROVIDER_ROLE_DISPLAY) ||
	    ((ent.gba_flags & GFX_BO_ATTACH_SYNTHETIC_JOB) != 0 &&
	    op->go_provider->gpi_role != GFX_PROVIDER_ROLE_ACCEL)) {
		mutex_exit(&gfx_lock);
		kmem_free(gba, sizeof (*gba));
		return (EINVAL);
	}
	gbh = gfx_bo_handle_find_locked(op, ent.gba_handle);
	if (gbh == NULL) {
		mutex_exit(&gfx_lock);
		kmem_free(gba, sizeof (*gba));
		return (EBADF);
	}
	bo = gbh->gbh_bo;
	if (ent.gba_domain[0] == '\0')
		domain = gfx_default_memory_domain_locked(op->go_provider);
	else
		domain = gfx_find_memory_domain_by_name_locked(ent.gba_domain);
	if (domain == NULL) {
		mutex_exit(&gfx_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENOENT);
	}
	if (!gfx_bo_domain_role_allowed(domain, op->go_provider->gpi_role)) {
		mutex_exit(&gfx_lock);
		kmem_free(gba, sizeof (*gba));
		return (EACCES);
	}
	if (!gfx_bo_domains_compatible(bo->gbo_domain, domain)) {
		mutex_exit(&gfx_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENOTSUP);
	}
	if ((domain->gmde_failure_flags & GFX_MEMORY_FAIL_ATTACH) != 0) {
		mutex_exit(&gfx_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENOMEM);
	}

	id = gfx_next_attachment_id++;
	if (gfx_next_attachment_id == 0)
		gfx_next_attachment_id = 1;
	gba->gba_bo = bo;
	gba->gba_open = op;
	gba->gba_provider = op->go_provider;
	gba->gba_domain = domain;
	gba->gba_flags = ent.gba_flags;
	gba->gba_id = id;
	list_insert_tail(&op->go_attachments, gba);
	bo->gbo_attachment_count++;
	op->go_provider->gpi_attachment_count++;
	gfx_provider_hold_locked(op->go_provider);
	domain->gmde_attachment_count++;
	gfx_bo_hold_locked(bo);
	ent.gba_attachment_id = id;
	ent.gba_object_id = bo->gbo_id;
	(void) strlcpy(ent.gba_domain, domain->gmde_name,
	    sizeof (ent.gba_domain));
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gfx_lock);
		gba = gfx_bo_attachment_find_locked(op, id);
		if (gba != NULL)
			gfx_bo_attachment_remove_locked(gba);
		gfx_open_release_locked(op);
		mutex_exit(&gfx_lock);
		return (EFAULT);
	}
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_bo_detach(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_bo_detach_t ent;
	gfx_open_t *op;
	gfx_bo_attachment_t *gba;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbx_size != sizeof (ent) ||
	    ent.gbx_version != GFX_BO_VERSION || ent.gbx_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	gba = gfx_bo_attachment_find_locked(op, ent.gbx_attachment_id);
	if (gba == NULL) {
		mutex_exit(&gfx_lock);
		return (ENOENT);
	}
	gfx_bo_attachment_remove_locked(gba);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_bo_accounting(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_bo_accounting_t ent;
	gfx_open_t *op;
	gfx_memory_domain_entry_t *domain;
	gfx_provider_role_t role;
	gfx_bo_handle_t *gbh;
	gfx_bo_attachment_t *gba;
	gfx_bo_t *bo;
	uint32_t count;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbz_size != sizeof (ent) ||
	    ent.gbz_version != GFX_BO_VERSION || ent.gbz_reserved[0] != 0 ||
	    ent.gbz_reserved[1] != 0 || ent.gbz_reserved[2] != 0 ||
	    ent.gbz_reserved[3] != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	role = op->go_provider->gpi_role;
	if (ent.gbz_domain[0] == '\0')
		domain = gfx_default_memory_domain_locked(op->go_provider);
	else
		domain = gfx_find_memory_domain_by_name_locked(ent.gbz_domain);
	if (domain == NULL) {
		mutex_exit(&gfx_lock);
		return (ENOENT);
	}
	if (!gfx_bo_domain_role_allowed(domain, role)) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}

	count = 0;
	for (gbh = list_head(&op->go_bo_handles); gbh != NULL;
	    gbh = list_next(&op->go_bo_handles, gbh)) {
		count++;
	}
	ent.gbz_client_handles = count;

	count = 0;
	for (gba = list_head(&op->go_attachments); gba != NULL;
	    gba = list_next(&op->go_attachments, gba)) {
		count++;
	}
	ent.gbz_client_attachments = count;

	count = 0;
	ent.gbz_domain_mappings = 0;
	for (bo = list_head(&gfx_bos); bo != NULL;
	    bo = list_next(&gfx_bos, bo)) {
		count++;
		if (bo->gbo_domain != domain)
			continue;
		ent.gbz_domain_mappings += bo->gbo_mapping_count;
	}

	ent.gbz_client_bytes = op->go_bo_bytes;
	ent.gbz_domain_bytes = domain->gmde_bytes;
	ent.gbz_domain_bos = domain->gmde_bo_count;
	ent.gbz_domain_attachments = domain->gmde_attachment_count;
	ent.gbz_global_bytes = gfx_bo_bytes;
	ent.gbz_global_bos = count;
	(void) strlcpy(ent.gbz_domain, domain->gmde_name,
	    sizeof (ent.gbz_domain));
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static void
gfx_sync_hold_locked(gfx_sync_t *s)
{
	s->gsy_refcount++;
}

static void
gfx_sync_free_locked(gfx_sync_t *s)
{
	gfx_provider_inst_t *provider = s->gsy_provider;

	ASSERT(!s->gsy_timer_pending);
	list_remove(&gfx_syncs, s);
	if (provider != NULL) {
		if (provider->gpi_sync_count > 0)
			provider->gpi_sync_count--;
		gfx_provider_release_locked(provider);
	}
	kmem_free(s, sizeof (*s));
}

static void
gfx_sync_release_locked(gfx_sync_t *s)
{
	ASSERT(s->gsy_refcount > 0);
	if (--s->gsy_refcount == 0)
		gfx_sync_free_locked(s);
}

static void
gfx_sync_notify_locked(gfx_sync_t *s)
{
	cv_broadcast(&gfx_sync_cv);
	pollwakeup(&s->gsy_pollhead, POLLIN);
}

static void
gfx_sync_error_locked(gfx_sync_t *s)
{
	if (s->gsy_error)
		return;
	if (s->gsy_kind == GFX_SYNC_KIND_FENCE && s->gsy_signaled)
		return;
	s->gsy_error = B_TRUE;
	gfx_sync_notify_locked(s);
}

static void
gfx_sync_timer(void *arg)
{
	gfx_sync_t *s = arg;

	mutex_enter(&gfx_lock);
	if (s->gsy_timer_pending) {
		s->gsy_timer_pending = B_FALSE;
		if (!s->gsy_error && !s->gsy_signaled) {
			s->gsy_signaled = B_TRUE;
			gfx_sync_notify_locked(s);
		}
		gfx_job_progress_locked();
		gfx_display_progress_locked();
		gfx_sync_release_locked(s);
	}
	mutex_exit(&gfx_lock);
}

static gfx_sync_handle_t *
gfx_sync_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_sync_handle_t *gsh;

	for (gsh = list_head(&op->go_sync_handles); gsh != NULL;
	    gsh = list_next(&op->go_sync_handles, gsh)) {
		if (gsh->gsh_handle == handle)
			return (gsh);
	}
	return (NULL);
}

static uint32_t
gfx_sync_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_sync_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gfx_sync_handle_add_locked(gfx_open_t *op, gfx_sync_t *s, uint32_t rights,
    gfx_sync_handle_t *gsh)
{
	uint32_t handle = gfx_sync_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	gsh->gsh_sync = s;
	gsh->gsh_open = op;
	gsh->gsh_handle = handle;
	gsh->gsh_rights = rights;
	list_insert_tail(&op->go_sync_handles, gsh);
	s->gsy_handle_count++;
	gfx_sync_hold_locked(s);
	return (handle);
}

static void
gfx_sync_handle_remove_locked(gfx_sync_handle_t *gsh)
{
	gfx_sync_t *s = gsh->gsh_sync;

	list_remove(&gsh->gsh_open->go_sync_handles, gsh);
	if (s->gsy_handle_count > 0)
		s->gsy_handle_count--;
	gfx_sync_release_locked(s);
	kmem_free(gsh, sizeof (*gsh));
}

static uint32_t
gfx_sync_status_locked(gfx_sync_t *s)
{
	if (s->gsy_error)
		return (GFX_SYNC_STATUS_ERROR);
	if (s->gsy_kind == GFX_SYNC_KIND_TIMELINE)
		return (s->gsy_last_signaled > 0 ?
		    GFX_SYNC_STATUS_SIGNALED : GFX_SYNC_STATUS_UNSIGNALED);
	return (s->gsy_signaled ?
	    GFX_SYNC_STATUS_SIGNALED : GFX_SYNC_STATUS_UNSIGNALED);
}

static boolean_t
gfx_sync_terminal_locked(gfx_sync_t *s)
{
	if (s->gsy_kind == GFX_SYNC_KIND_TIMELINE)
		return (s->gsy_last_signaled > 0);
	return (s->gsy_signaled);
}

static boolean_t
gfx_sync_entry_satisfied_locked(gfx_sync_t *s, uint64_t point)
{
	if (s->gsy_kind == GFX_SYNC_KIND_TIMELINE)
		return (s->gsy_last_signaled >= point);
	return (s->gsy_signaled);
}

static int
gfx_ioc_sync_create(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_sync_create_t ent;
	gfx_open_t *op;
	gfx_sync_t *s;
	gfx_sync_handle_t *gsh;
	uint32_t handle;
	uint64_t us;
	clock_t ticks;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gsc_size != sizeof (ent) ||
	    ent.gsc_version != GFX_SYNC_VERSION ||
	    (ent.gsc_kind != GFX_SYNC_KIND_FENCE &&
	    ent.gsc_kind != GFX_SYNC_KIND_BINARY &&
	    ent.gsc_kind != GFX_SYNC_KIND_TIMELINE) ||
	    (ent.gsc_flags & ~GFX_SYNC_FLAG_TEST_MASK) != 0 ||
	    ent.gsc_reserved0 != 0 || ent.gsc_reserved1 != 0)
		return (EINVAL);
	if (ent.gsc_rights == 0)
		ent.gsc_rights = GFX_EXPORT_FENCE_RIGHTS;
	if (!gfx_export_type_rights_valid(GFX_EXPORT_TYPE_FENCE,
	    ent.gsc_rights))
		return (EINVAL);
	if ((ent.gsc_flags & GFX_SYNC_FLAG_TEST_DELAYED) != 0) {
		if (ent.gsc_kind != GFX_SYNC_KIND_FENCE ||
		    ent.gsc_signal_delay_ns == 0 ||
		    ent.gsc_signal_delay_ns > GFX_SYNC_DELAY_MAX_NS)
			return (EINVAL);
	} else if (ent.gsc_signal_delay_ns != 0) {
		return (EINVAL);
	}

	s = kmem_zalloc(sizeof (*s), KM_SLEEP);
	gsh = kmem_zalloc(sizeof (*gsh), KM_SLEEP);
	if (s == NULL || gsh == NULL) {
		if (s != NULL)
			kmem_free(s, sizeof (*s));
		if (gsh != NULL)
			kmem_free(gsh, sizeof (*gsh));
		return (ENOMEM);
	}
	list_link_init(&s->gsy_link);
	list_link_init(&gsh->gsh_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		error = ENXIO;
		goto fail;
	}
	handle = gfx_sync_handle_alloc_locked(op);
	if (handle == 0) {
		mutex_exit(&gfx_lock);
		error = EMFILE;
		goto fail;
	}

	s->gsy_id = gfx_next_sync_id++;
	if (gfx_next_sync_id == 0)
		gfx_next_sync_id = 1;
	s->gsy_kind = ent.gsc_kind;
	s->gsy_flags = ent.gsc_flags;
	s->gsy_delay_ns = ent.gsc_signal_delay_ns;
	s->gsy_provider = op->go_provider;
	s->gsy_provider->gpi_sync_count++;
	gfx_provider_hold_locked(s->gsy_provider);
	list_insert_tail(&gfx_syncs, s);

	gsh->gsh_sync = s;
	gsh->gsh_open = op;
	gsh->gsh_handle = handle;
	gsh->gsh_rights = ent.gsc_rights;
	list_insert_tail(&op->go_sync_handles, gsh);
	s->gsy_handle_count = 1;
	gfx_sync_hold_locked(s);

	if ((ent.gsc_flags & GFX_SYNC_FLAG_TEST_DELAYED) != 0) {
		/*
		 * The pending timer owns an explicit reference; the object
		 * cannot be freed until the callback drains it.
		 */
		us = (ent.gsc_signal_delay_ns + 999ULL) / 1000ULL;
		if (us == 0)
			us = 1;
		ticks = drv_usectohz((clock_t)us);
		if (ticks <= 0)
			ticks = 1;
		s->gsy_timer_pending = B_TRUE;
		gfx_sync_hold_locked(s);
		s->gsy_timer_id = timeout(gfx_sync_timer, s, ticks);
	}

	ent.gsc_handle = handle;
	ent.gsc_object_id = s->gsy_id;
	ent.gsc_signal_delay_ns = s->gsy_delay_ns;
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gfx_lock);
		gsh = gfx_sync_handle_find_locked(op, handle);
		if (gsh != NULL)
			gfx_sync_handle_remove_locked(gsh);
		gfx_open_release_locked(op);
		mutex_exit(&gfx_lock);
		return (EFAULT);
	}
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (0);

fail:
	kmem_free(s, sizeof (*s));
	kmem_free(gsh, sizeof (*gsh));
	return (error);
}

static int
gfx_ioc_sync_signal(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_sync_signal_t ent;
	gfx_open_t *op;
	gfx_sync_handle_t *gsh;
	gfx_sync_t *s;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gss_size != sizeof (ent) ||
	    ent.gss_version != GFX_SYNC_VERSION || ent.gss_flags != 0 ||
	    ent.gss_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto out;
	}
	gsh = gfx_sync_handle_find_locked(op, ent.gss_handle);
	if (gsh == NULL) {
		error = EBADF;
		goto out;
	}
	if ((gsh->gsh_rights & GFX_EXPORT_RIGHT_SIGNAL) == 0) {
		error = EACCES;
		goto out;
	}
	s = gsh->gsh_sync;
	switch (s->gsy_kind) {
	case GFX_SYNC_KIND_FENCE:
		/* Kernel-certified; never user-signalled. */
		error = EACCES;
		break;
	case GFX_SYNC_KIND_BINARY:
		if (ent.gss_point != 0) {
			error = EINVAL;
		} else if (s->gsy_error) {
			error = EIO;
		} else if (!s->gsy_signaled) {
			s->gsy_signaled = B_TRUE;
			gfx_sync_notify_locked(s);
			gfx_job_progress_locked();
			gfx_display_progress_locked();
		}
		break;
	case GFX_SYNC_KIND_TIMELINE:
		if (ent.gss_point == 0 ||
		    ent.gss_point <= s->gsy_last_signaled) {
			error = EINVAL;
		} else if (s->gsy_error) {
			error = EIO;
		} else {
			s->gsy_last_signaled = ent.gss_point;
			if (ent.gss_point > s->gsy_pending)
				s->gsy_pending = ent.gss_point;
			gfx_sync_notify_locked(s);
			gfx_job_progress_locked();
			gfx_display_progress_locked();
		}
		break;
	default:
		error = EINVAL;
		break;
	}

out:
	mutex_exit(&gfx_lock);
	return (error);
}

static int
gfx_ioc_sync_reset(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_sync_signal_t ent;
	gfx_open_t *op;
	gfx_sync_handle_t *gsh;
	gfx_sync_t *s;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gss_size != sizeof (ent) ||
	    ent.gss_version != GFX_SYNC_VERSION || ent.gss_flags != 0 ||
	    ent.gss_point != 0 || ent.gss_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto out;
	}
	gsh = gfx_sync_handle_find_locked(op, ent.gss_handle);
	if (gsh == NULL) {
		error = EBADF;
		goto out;
	}
	if ((gsh->gsh_rights & GFX_EXPORT_RIGHT_SIGNAL) == 0) {
		error = EACCES;
		goto out;
	}
	s = gsh->gsh_sync;
	if (s->gsy_kind != GFX_SYNC_KIND_BINARY) {
		error = EINVAL;
	} else if (s->gsy_error) {
		error = EIO;
	} else if (s->gsy_signaled) {
		s->gsy_signaled = B_FALSE;
		gfx_sync_notify_locked(s);
	}

out:
	mutex_exit(&gfx_lock);
	return (error);
}

static int
gfx_ioc_sync_error(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_sync_signal_t ent;
	gfx_open_t *op;
	gfx_sync_handle_t *gsh;
	gfx_sync_t *s;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gss_size != sizeof (ent) ||
	    ent.gss_version != GFX_SYNC_VERSION || ent.gss_flags != 0 ||
	    ent.gss_point != 0 || ent.gss_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto out;
	}
	gsh = gfx_sync_handle_find_locked(op, ent.gss_handle);
	if (gsh == NULL) {
		error = EBADF;
		goto out;
	}
	if ((gsh->gsh_rights & GFX_EXPORT_RIGHT_SIGNAL) == 0) {
		error = EACCES;
		goto out;
	}
	s = gsh->gsh_sync;
	if (s->gsy_kind == GFX_SYNC_KIND_FENCE) {
		error = EACCES;
	} else {
		gfx_sync_error_locked(s);
		gfx_job_progress_locked();
		gfx_display_progress_locked();
	}

out:
	mutex_exit(&gfx_lock);
	return (error);
}

static int
gfx_ioc_sync_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_sync_query_t ent;
	gfx_open_t *op;
	gfx_sync_handle_t *gsh;
	gfx_sync_t *s;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gsq_size != sizeof (ent) ||
	    ent.gsq_version != GFX_SYNC_VERSION ||
	    ent.gsq_reserved0 != 0 || ent.gsq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	gsh = gfx_sync_handle_find_locked(op, ent.gsq_handle);
	if (gsh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	s = gsh->gsh_sync;
	ent.gsq_kind = s->gsy_kind;
	ent.gsq_status = gfx_sync_status_locked(s);
	ent.gsq_point = s->gsy_last_signaled;
	ent.gsq_pending = s->gsy_pending;
	if (s->gsy_kind != GFX_SYNC_KIND_TIMELINE && s->gsy_signaled)
		ent.gsq_point = 1;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_sync_wait(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_sync_wait_t ent;
	gfx_open_t *op;
	gfx_sync_handle_t *gsh;
	gfx_sync_t *syncs[GFX_SYNC_WAIT_MAX];
	uint32_t i;
	uint32_t first_sat = 0;
	uint64_t us;
	clock_t deadline = 0;
	boolean_t infinite;
	boolean_t any_sat;
	boolean_t all_sat;
	boolean_t any_err;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gsw_size != sizeof (ent) ||
	    ent.gsw_version != GFX_SYNC_VERSION ||
	    (ent.gsw_flags != GFX_SYNC_WAIT_ANY &&
	    ent.gsw_flags != GFX_SYNC_WAIT_ALL) ||
	    ent.gsw_count == 0 || ent.gsw_count > GFX_SYNC_WAIT_MAX ||
	    ent.gsw_reserved0 != 0 || ent.gsw_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	for (i = 0; i < ent.gsw_count; i++) {
		if (ent.gsw_entries[i].gswe_reserved != 0) {
			error = EINVAL;
			break;
		}
		gsh = gfx_sync_handle_find_locked(op,
		    ent.gsw_entries[i].gswe_handle);
		if (gsh == NULL) {
			error = EBADF;
			break;
		}
		if ((gsh->gsh_rights & GFX_EXPORT_RIGHT_WAIT) == 0) {
			error = EACCES;
			break;
		}
		if (gsh->gsh_sync->gsy_kind != GFX_SYNC_KIND_TIMELINE &&
		    ent.gsw_entries[i].gswe_point != 0) {
			error = EINVAL;
			break;
		}
		syncs[i] = gsh->gsh_sync;
	}
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	for (i = 0; i < ent.gsw_count; i++)
		gfx_sync_hold_locked(syncs[i]);

	infinite = (ent.gsw_timeout_ns == GFX_SYNC_WAIT_INFINITE);
	if (!infinite && ent.gsw_timeout_ns != 0) {
		us = (ent.gsw_timeout_ns + 999ULL) / 1000ULL;
		if (us == 0)
			us = 1;
		if (us > (uint64_t)0x7fffffffULL)
			infinite = B_TRUE;
		else
			deadline = ddi_get_lbolt64() +
			    drv_usectohz((clock_t)us);
	}

	for (;;) {
		any_sat = B_FALSE;
		all_sat = B_TRUE;
		any_err = B_FALSE;
		first_sat = 0;
		for (i = 0; i < ent.gsw_count; i++) {
			if (syncs[i]->gsy_error)
				any_err = B_TRUE;
			if (gfx_sync_entry_satisfied_locked(syncs[i],
			    ent.gsw_entries[i].gswe_point)) {
				if (!any_sat)
					first_sat = i;
				any_sat = B_TRUE;
			} else {
				all_sat = B_FALSE;
			}
		}
		if (ent.gsw_flags == GFX_SYNC_WAIT_ANY) {
			if (any_sat) {
				ent.gsw_index = first_sat;
				break;
			}
			if (any_err) {
				error = EIO;
				break;
			}
		} else {
			if (any_err) {
				error = EIO;
				break;
			}
			if (all_sat) {
				ent.gsw_index = ent.gsw_count - 1;
				break;
			}
		}
		if (ent.gsw_timeout_ns == 0) {
			error = ETIME;
			break;
		}
		if (infinite) {
			if (cv_wait_sig(&gfx_sync_cv, &gfx_lock) == 0) {
				error = EINTR;
				break;
			}
		} else {
			clock_t rv = cv_timedwait_sig(&gfx_sync_cv, &gfx_lock,
			    deadline);
			if (rv == 0) {
				error = EINTR;
				break;
			}
			if (rv == -1) {
				error = ETIME;
				break;
			}
		}
	}

	for (i = 0; i < ent.gsw_count; i++)
		gfx_sync_release_locked(syncs[i]);
	mutex_exit(&gfx_lock);

	if (error != 0)
		return (error);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_sync_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_sync_destroy_t ent;
	gfx_open_t *op;
	gfx_sync_handle_t *gsh;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gsd_size != sizeof (ent) ||
	    ent.gsd_version != GFX_SYNC_VERSION || ent.gsd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	gsh = gfx_sync_handle_find_locked(op, ent.gsd_handle);
	if (gsh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_sync_handle_remove_locked(gsh);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_open_accel_role_locked(gfx_open_t *op)
{
	if (op == NULL || op->go_closed || op->go_provider == NULL)
		return (ENXIO);
	if (op->go_provider->gpi_role != GFX_PROVIDER_ROLE_ACCEL)
		return (ENOTTY);
	return (0);
}

static void
gfx_vm_hold_locked(gfx_vm_t *vm)
{
	vm->gvm_refcount++;
}

static void
gfx_vm_provider_destroy_locked(gfx_vm_t *vm, boolean_t force)
{
	gfx_provider_inst_t *provider = vm->gvm_provider;

	if (vm->gvm_provider_destroyed)
		return;
	vm->gvm_provider_destroyed = B_TRUE;
	if (provider == NULL || !provider->gpi_has_ops ||
	    provider->gpi_ops.gao_vm_destroy == NULL)
		return;
	if (!force && provider->gpi_withdrawn)
		return;
	provider->gpi_ops.gao_vm_destroy(provider->gpi_priv,
	    (uint64_t)vm->gvm_id);
}

static void
gfx_vm_free_locked(gfx_vm_t *vm)
{
	gfx_vm_mapping_t *m;
	gfx_provider_inst_t *provider = vm->gvm_provider;

	gfx_vm_provider_destroy_locked(vm, B_FALSE);
	while ((m = list_head(&vm->gvm_mappings)) != NULL) {
		list_remove(&vm->gvm_mappings, m);
		if (vm->gvm_mapping_count > 0)
			vm->gvm_mapping_count--;
		vm->gvm_bound_bytes -= m->gvmm_length;
		gfx_bo_release_locked(m->gvmm_bo);
		kmem_free(m, sizeof (*m));
	}
	list_destroy(&vm->gvm_mappings);
	list_remove(&gfx_vms, vm);
	if (provider != NULL)
		gfx_provider_release_locked(provider);
	if (gfx_vm_count > 0)
		gfx_vm_count--;
	kmem_free(vm, sizeof (*vm));
}

static void
gfx_vm_release_locked(gfx_vm_t *vm)
{
	ASSERT(vm->gvm_refcount > 0);
	if (--vm->gvm_refcount == 0)
		gfx_vm_free_locked(vm);
}

static gfx_vm_handle_t *
gfx_vm_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_vm_handle_t *gvh;

	for (gvh = list_head(&op->go_vm_handles); gvh != NULL;
	    gvh = list_next(&op->go_vm_handles, gvh)) {
		if (gvh->gvh_handle == handle)
			return (gvh);
	}
	return (NULL);
}

static uint32_t
gfx_vm_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_vm_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static void
gfx_vm_handle_remove_locked(gfx_vm_handle_t *gvh)
{
	gfx_vm_t *vm = gvh->gvh_vm;

	list_remove(&gvh->gvh_open->go_vm_handles, gvh);
	if (vm->gvm_handle_count > 0)
		vm->gvm_handle_count--;
	gfx_vm_release_locked(vm);
	kmem_free(gvh, sizeof (*gvh));
}

static uint32_t
gfx_vm_handle_count_locked(gfx_open_t *op)
{
	gfx_vm_handle_t *gvh;
	uint32_t count = 0;

	for (gvh = list_head(&op->go_vm_handles); gvh != NULL;
	    gvh = list_next(&op->go_vm_handles, gvh)) {
		count++;
	}
	return (count);
}

static int
gfx_ioc_vm_create(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_vm_create_t ent;
	gfx_open_t *op;
	gfx_vm_t *vm;
	gfx_vm_handle_t *gvh;
	uint32_t handle;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvc_size != sizeof (ent) ||
	    ent.gvc_version != GFX_VM_VERSION || ent.gvc_flags != 0 ||
	    ent.gvc_reserved0 != 0 || ent.gvc_reserved1 != 0 ||
	    ent.gvc_va_size == 0 ||
	    ent.gvc_va_size > GFX_VM_MAX_VA_SIZE ||
	    (ent.gvc_va_size & (PAGESIZE - 1)) != 0)
		return (EINVAL);

	vm = kmem_zalloc(sizeof (*vm), KM_SLEEP);
	gvh = kmem_zalloc(sizeof (*gvh), KM_SLEEP);
	if (vm == NULL || gvh == NULL) {
		if (vm != NULL)
			kmem_free(vm, sizeof (*vm));
		if (gvh != NULL)
			kmem_free(gvh, sizeof (*gvh));
		return (ENOMEM);
	}
	list_link_init(&vm->gvm_link);
	list_link_init(&gvh->gvh_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}
	if (gfx_vm_handle_count_locked(op) >= GFX_VM_MAX_PER_CLIENT ||
	    gfx_vm_count >= GFX_VM_MAX_GLOBAL) {
		error = ENOSPC;
		goto fail;
	}
	handle = gfx_vm_handle_alloc_locked(op);
	if (handle == 0) {
		error = EMFILE;
		goto fail;
	}

	list_create(&vm->gvm_mappings, sizeof (gfx_vm_mapping_t),
	    offsetof(gfx_vm_mapping_t, gvmm_link));
	vm->gvm_id = gfx_next_vm_id++;
	if (gfx_next_vm_id == 0)
		gfx_next_vm_id = 1;
	vm->gvm_va_size = ent.gvc_va_size;
	vm->gvm_provider = op->go_provider;
	gfx_provider_hold_locked(vm->gvm_provider);
	if (vm->gvm_provider->gpi_has_ops &&
	    vm->gvm_provider->gpi_ops.gao_vm_create != NULL) {
		error = vm->gvm_provider->gpi_ops.gao_vm_create(
		    vm->gvm_provider->gpi_priv, (uint64_t)vm->gvm_id,
		    vm->gvm_va_size);
		if (error != 0) {
			gfx_provider_release_locked(vm->gvm_provider);
			vm->gvm_provider = NULL;
			list_destroy(&vm->gvm_mappings);
			goto fail;
		}
	}
	vm->gvm_refcount = 1;
	list_insert_tail(&gfx_vms, vm);
	gfx_vm_count++;

	gvh->gvh_vm = vm;
	gvh->gvh_open = op;
	gvh->gvh_handle = handle;
	list_insert_tail(&op->go_vm_handles, gvh);
	vm->gvm_handle_count = 1;

	ent.gvc_handle = handle;
	ent.gvc_object_id = vm->gvm_id;
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gfx_lock);
		gvh = gfx_vm_handle_find_locked(op, handle);
		if (gvh != NULL)
			gfx_vm_handle_remove_locked(gvh);
		gfx_open_release_locked(op);
		mutex_exit(&gfx_lock);
		return (EFAULT);
	}
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(vm, sizeof (*vm));
	kmem_free(gvh, sizeof (*gvh));
	return (error);
}

static int
gfx_ioc_vm_bind(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_vm_bind_t ent;
	gfx_open_t *op;
	gfx_vm_handle_t *gvh;
	gfx_vm_t *vm;
	gfx_bo_handle_t *gbh;
	gfx_bo_t *bo;
	gfx_vm_mapping_t *map;
	gfx_vm_mapping_t *m;
	gfx_vm_mapping_t *next;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvb_size != sizeof (ent) ||
	    ent.gvb_version != GFX_VM_VERSION ||
	    (ent.gvb_prot & ~GFX_VM_PROT_MASK) != 0 ||
	    ent.gvb_prot == GFX_VM_PROT_NONE ||
	    (ent.gvb_flags & ~GFX_VM_BIND_FLAGS_MASK) != 0 ||
	    ent.gvb_reserved0 != 0 || ent.gvb_reserved1 != 0 ||
	    ent.gvb_length == 0 ||
	    (ent.gvb_va & (PAGESIZE - 1)) != 0 ||
	    (ent.gvb_length & (PAGESIZE - 1)) != 0)
		return (EINVAL);

	map = kmem_zalloc(sizeof (*map), KM_SLEEP);
	if (map == NULL)
		return (ENOMEM);
	list_link_init(&map->gvmm_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}
	gvh = gfx_vm_handle_find_locked(op, ent.gvb_vm_handle);
	if (gvh == NULL) {
		error = EBADF;
		goto fail;
	}
	gbh = gfx_bo_handle_find_locked(op, ent.gvb_bo_handle);
	if (gbh == NULL) {
		error = EBADF;
		goto fail;
	}
	if (((ent.gvb_prot & GFX_VM_PROT_READ) != 0 &&
	    (gbh->gbh_rights & GFX_EXPORT_RIGHT_READ) == 0) ||
	    ((ent.gvb_prot & GFX_VM_PROT_WRITE) != 0 &&
	    (gbh->gbh_rights & GFX_EXPORT_RIGHT_WRITE) == 0)) {
		error = EACCES;
		goto fail;
	}
	vm = gvh->gvh_vm;
	bo = gbh->gbh_bo;
	if (ent.gvb_va >= vm->gvm_va_size ||
	    ent.gvb_length > vm->gvm_va_size - ent.gvb_va ||
	    ent.gvb_length > bo->gbo_size) {
		error = EINVAL;
		goto fail;
	}
	if (vm->gvm_mapping_count >= GFX_VM_MAX_MAPPINGS) {
		error = ENOSPC;
		goto fail;
	}

	for (m = list_head(&vm->gvm_mappings); m != NULL; m = next) {
		next = list_next(&vm->gvm_mappings, m);
		if (ent.gvb_va >= m->gvmm_va + m->gvmm_length ||
		    m->gvmm_va >= ent.gvb_va + ent.gvb_length)
			continue;
		if ((ent.gvb_flags & GFX_VM_BIND_REPLACE) == 0) {
			error = EEXIST;
			goto fail;
		}
	}

	map->gvmm_id = gfx_next_vm_mapping_id++;
	if (gfx_next_vm_mapping_id == 0)
		gfx_next_vm_mapping_id = 1;
	map->gvmm_vm = vm;
	map->gvmm_bo = bo;
	map->gvmm_prot = ent.gvb_prot;
	map->gvmm_va = ent.gvb_va;
	map->gvmm_length = ent.gvb_length;
	if (vm->gvm_provider->gpi_has_ops &&
	    vm->gvm_provider->gpi_ops.gao_vm_bind != NULL &&
	    !vm->gvm_provider_destroyed &&
	    !vm->gvm_provider->gpi_withdrawn) {
		error = vm->gvm_provider->gpi_ops.gao_vm_bind(
		    vm->gvm_provider->gpi_priv, (uint64_t)vm->gvm_id,
		    (uint64_t)map->gvmm_id, (uint64_t)bo->gbo_id,
		    bo->gbo_size, bo->gbo_kvaddr, ent.gvb_va,
		    ent.gvb_length, ent.gvb_prot, ent.gvb_flags);
		if (error != 0)
			goto fail;
	}
	for (m = list_head(&vm->gvm_mappings); m != NULL; m = next) {
		next = list_next(&vm->gvm_mappings, m);
		if (ent.gvb_va >= m->gvmm_va + m->gvmm_length ||
		    m->gvmm_va >= ent.gvb_va + ent.gvb_length)
			continue;
		list_remove(&vm->gvm_mappings, m);
		if (vm->gvm_mapping_count > 0)
			vm->gvm_mapping_count--;
		vm->gvm_bound_bytes -= m->gvmm_length;
		gfx_bo_release_locked(m->gvmm_bo);
		kmem_free(m, sizeof (*m));
	}
	list_insert_tail(&vm->gvm_mappings, map);
	vm->gvm_mapping_count++;
	vm->gvm_bound_bytes += ent.gvb_length;
	gfx_bo_hold_locked(bo);
	ent.gvb_mapping_id = map->gvmm_id;
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(map, sizeof (*map));
	return (error);
}

static int
gfx_ioc_vm_unbind(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_vm_unbind_t ent;
	gfx_open_t *op;
	gfx_vm_handle_t *gvh;
	gfx_vm_t *vm;
	gfx_vm_mapping_t *m;
	gfx_vm_mapping_t *next;
	uint32_t removed = 0;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvu_size != sizeof (ent) ||
	    ent.gvu_version != GFX_VM_VERSION || ent.gvu_reserved0 != 0 ||
	    ent.gvu_length == 0 ||
	    (ent.gvu_va & (PAGESIZE - 1)) != 0 ||
	    (ent.gvu_length & (PAGESIZE - 1)) != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gvh = gfx_vm_handle_find_locked(op, ent.gvu_vm_handle);
	if (gvh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	vm = gvh->gvh_vm;
	if (ent.gvu_va >= vm->gvm_va_size ||
	    ent.gvu_length > vm->gvm_va_size - ent.gvu_va) {
		mutex_exit(&gfx_lock);
		return (EINVAL);
	}
	for (m = list_head(&vm->gvm_mappings); m != NULL; m = next) {
		next = list_next(&vm->gvm_mappings, m);
		if (m->gvmm_va < ent.gvu_va ||
		    m->gvmm_va + m->gvmm_length >
		    ent.gvu_va + ent.gvu_length)
			continue;
		removed++;
	}
	if (removed == 0) {
		mutex_exit(&gfx_lock);
		return (ENOENT);
	}
	if (vm->gvm_provider->gpi_has_ops &&
	    vm->gvm_provider->gpi_ops.gao_vm_unbind != NULL &&
	    !vm->gvm_provider_destroyed &&
	    !vm->gvm_provider->gpi_withdrawn) {
		error = vm->gvm_provider->gpi_ops.gao_vm_unbind(
		    vm->gvm_provider->gpi_priv, (uint64_t)vm->gvm_id,
		    ent.gvu_va, ent.gvu_length);
		if (error != 0) {
			mutex_exit(&gfx_lock);
			return (error);
		}
	}
	for (m = list_head(&vm->gvm_mappings); m != NULL; m = next) {
		next = list_next(&vm->gvm_mappings, m);
		if (m->gvmm_va < ent.gvu_va ||
		    m->gvmm_va + m->gvmm_length >
		    ent.gvu_va + ent.gvu_length)
			continue;
		list_remove(&vm->gvm_mappings, m);
		if (vm->gvm_mapping_count > 0)
			vm->gvm_mapping_count--;
		vm->gvm_bound_bytes -= m->gvmm_length;
		gfx_bo_release_locked(m->gvmm_bo);
		kmem_free(m, sizeof (*m));
	}
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_vm_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_vm_query_t ent;
	gfx_open_t *op;
	gfx_vm_handle_t *gvh;
	gfx_vm_t *vm;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvq_size != sizeof (ent) ||
	    ent.gvq_version != GFX_VM_VERSION || ent.gvq_reserved0 != 0 ||
	    ent.gvq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gvh = gfx_vm_handle_find_locked(op, ent.gvq_handle);
	if (gvh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	vm = gvh->gvh_vm;
	ent.gvq_object_id = vm->gvm_id;
	ent.gvq_va_size = vm->gvm_va_size;
	ent.gvq_mappings = vm->gvm_mapping_count;
	ent.gvq_bound_bytes = vm->gvm_bound_bytes;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_vm_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_vm_destroy_t ent;
	gfx_open_t *op;
	gfx_vm_handle_t *gvh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvd_size != sizeof (ent) ||
	    ent.gvd_version != GFX_VM_VERSION || ent.gvd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gvh = gfx_vm_handle_find_locked(op, ent.gvd_handle);
	if (gvh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_vm_handle_remove_locked(gvh);
	mutex_exit(&gfx_lock);
	return (0);
}

static void
gfx_queue_hold_locked(gfx_queue_t *q)
{
	q->gqu_refcount++;
}

static void
gfx_queue_free_locked(gfx_queue_t *q)
{
	gfx_provider_inst_t *provider = q->gqu_provider;

	list_remove(&gfx_queues, q);
	if (provider != NULL)
		gfx_provider_release_locked(provider);
	if (gfx_queue_count > 0)
		gfx_queue_count--;
	kmem_free(q, sizeof (*q));
}

static void
gfx_queue_release_locked(gfx_queue_t *q)
{
	ASSERT(q->gqu_refcount > 0);
	if (--q->gqu_refcount == 0)
		gfx_queue_free_locked(q);
}

static gfx_queue_handle_t *
gfx_queue_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_queue_handle_t *gqh;

	for (gqh = list_head(&op->go_queue_handles); gqh != NULL;
	    gqh = list_next(&op->go_queue_handles, gqh)) {
		if (gqh->gqh_handle == handle)
			return (gqh);
	}
	return (NULL);
}

static uint32_t
gfx_queue_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_queue_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gfx_queue_handle_count_locked(gfx_open_t *op)
{
	gfx_queue_handle_t *gqh;
	uint32_t count = 0;

	for (gqh = list_head(&op->go_queue_handles); gqh != NULL;
	    gqh = list_next(&op->go_queue_handles, gqh)) {
		count++;
	}
	return (count);
}

static void
gfx_queue_handle_remove_locked(gfx_queue_handle_t *gqh)
{
	gfx_queue_t *q = gqh->gqh_queue;

	list_remove(&gqh->gqh_open->go_queue_handles, gqh);
	if (q->gqu_handle_count > 0)
		q->gqu_handle_count--;
	if (q->gqu_handle_count == 0)
		q->gqu_detached = B_TRUE;
	gfx_queue_release_locked(q);
	kmem_free(gqh, sizeof (*gqh));
}

static uint32_t
gfx_queue_pending_locked(gfx_queue_t *q)
{
	gfx_job_t *job;
	uint32_t count = 0;

	for (job = list_head(&gfx_jobs); job != NULL;
	    job = list_next(&gfx_jobs, job)) {
		if (job->gjb_queue != q)
			continue;
		if (job->gjb_state == GFX_JOB_STATE_PENDING ||
		    job->gjb_state == GFX_JOB_STATE_ACTIVE)
			count++;
	}
	return (count);
}

static gfx_engine_desc_t *
gfx_provider_engine_locked(gfx_provider_inst_t *provider, uint32_t engine_id)
{
	uint32_t i;

	if (provider == NULL)
		return (NULL);
	for (i = 0; i < provider->gpi_engine_count; i++) {
		if (provider->gpi_engines[i].ged_id == engine_id)
			return (&provider->gpi_engines[i]);
	}
	return (NULL);
}

static int
gfx_ioc_engine_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_engine_query_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	uint32_t i;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.geq_size != sizeof (ent) ||
	    ent.geq_version != GFX_QUEUE_VERSION || ent.geq_reserved0 != 0 ||
	    ent.geq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	ent.geq_count = p->gpi_engine_count;
	for (i = 0; i < p->gpi_engine_count; i++) {
		ent.geq_engines[i].gei_id = p->gpi_engines[i].ged_id;
		ent.geq_engines[i].gei_capabilities =
		    p->gpi_engines[i].ged_capabilities;
		ent.geq_engines[i].gei_priorities =
		    p->gpi_engines[i].ged_priorities;
		ent.geq_engines[i].gei_max_queue_depth =
		    p->gpi_engines[i].ged_max_queue_depth;
		ent.geq_engines[i].gei_max_active =
		    p->gpi_engines[i].ged_max_active;
		ent.geq_engines[i].gei_reserved0 = 0;
		(void) strlcpy(ent.geq_engines[i].gei_name,
		    p->gpi_engines[i].ged_name,
		    sizeof (ent.geq_engines[i].gei_name));
	}
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_queue_create(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_queue_create_t ent;
	gfx_open_t *op;
	gfx_queue_t *q;
	gfx_queue_handle_t *gqh;
	gfx_engine_desc_t *engine;
	uint32_t handle;
	uint32_t depth;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gqc_size != sizeof (ent) ||
	    ent.gqc_version != GFX_QUEUE_VERSION ||
	    (ent.gqc_flags & ~GFX_QUEUE_FLAGS_MASK) != 0 ||
	    ent.gqc_reserved[0] != 0 || ent.gqc_reserved[1] != 0)
		return (EINVAL);

	q = kmem_zalloc(sizeof (*q), KM_SLEEP);
	gqh = kmem_zalloc(sizeof (*gqh), KM_SLEEP);
	if (q == NULL || gqh == NULL) {
		if (q != NULL)
			kmem_free(q, sizeof (*q));
		if (gqh != NULL)
			kmem_free(gqh, sizeof (*gqh));
		return (ENOMEM);
	}
	list_link_init(&q->gqu_link);
	list_link_init(&gqh->gqh_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}
	engine = gfx_provider_engine_locked(op->go_provider, ent.gqc_engine);
	if (engine == NULL) {
		error = ENOENT;
		goto fail;
	}
	if (ent.gqc_priority >= engine->ged_priorities) {
		error = EINVAL;
		goto fail;
	}
	if (ent.gqc_priority != 0 &&
	    !gfx_open_has_delegation_locked(op, op->go_provider,
	    GFX_DELEGATION_CAP_HIGH_PRIORITY)) {
		error = EACCES;
		goto fail;
	}
	depth = ent.gqc_depth != 0 ? ent.gqc_depth :
	    engine->ged_max_queue_depth;
	if (depth == 0 || depth > engine->ged_max_queue_depth) {
		error = EINVAL;
		goto fail;
	}
	if (gfx_queue_handle_count_locked(op) >= GFX_QUEUE_MAX_PER_CLIENT ||
	    gfx_queue_count >= GFX_QUEUE_MAX_GLOBAL) {
		error = ENOSPC;
		goto fail;
	}
	handle = gfx_queue_handle_alloc_locked(op);
	if (handle == 0) {
		error = EMFILE;
		goto fail;
	}

	q->gqu_id = gfx_next_queue_id++;
	if (gfx_next_queue_id == 0)
		gfx_next_queue_id = 1;
	q->gqu_engine = ent.gqc_engine;
	q->gqu_priority = ent.gqc_priority;
	q->gqu_depth = depth;
	q->gqu_provider = op->go_provider;
	gfx_provider_hold_locked(q->gqu_provider);
	q->gqu_refcount = 1;
	q->gqu_detached = B_FALSE;
	list_insert_tail(&gfx_queues, q);
	gfx_queue_count++;

	gqh->gqh_queue = q;
	gqh->gqh_open = op;
	gqh->gqh_handle = handle;
	list_insert_tail(&op->go_queue_handles, gqh);
	q->gqu_handle_count = 1;

	ent.gqc_handle = handle;
	ent.gqc_object_id = q->gqu_id;
	ent.gqc_depth = depth;
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gfx_lock);
		gqh = gfx_queue_handle_find_locked(op, handle);
		if (gqh != NULL)
			gfx_queue_handle_remove_locked(gqh);
		gfx_open_release_locked(op);
		mutex_exit(&gfx_lock);
		return (EFAULT);
	}
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(q, sizeof (*q));
	kmem_free(gqh, sizeof (*gqh));
	return (error);
}

static int
gfx_ioc_queue_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_queue_query_t ent;
	gfx_open_t *op;
	gfx_queue_handle_t *gqh;
	gfx_queue_t *q;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gqq_size != sizeof (ent) ||
	    ent.gqq_version != GFX_QUEUE_VERSION ||
	    ent.gqq_reserved[0] != 0 || ent.gqq_reserved[1] != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gqh = gfx_queue_handle_find_locked(op, ent.gqq_handle);
	if (gqh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	q = gqh->gqh_queue;
	ent.gqq_object_id = q->gqu_id;
	ent.gqq_engine = q->gqu_engine;
	ent.gqq_priority = q->gqu_priority;
	ent.gqq_depth = q->gqu_depth;
	ent.gqq_pending = gfx_queue_pending_locked(q);
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_queue_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_queue_destroy_t ent;
	gfx_open_t *op;
	gfx_queue_handle_t *gqh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gqd_size != sizeof (ent) ||
	    ent.gqd_version != GFX_QUEUE_VERSION || ent.gqd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gqh = gfx_queue_handle_find_locked(op, ent.gqd_handle);
	if (gqh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_queue_handle_remove_locked(gqh);
	mutex_exit(&gfx_lock);
	return (0);
}

static void
gfx_job_hold_locked(gfx_job_t *job)
{
	job->gjb_refcount++;
}

static void
gfx_job_free_locked(gfx_job_t *job)
{
	uint32_t i;
	gfx_provider_inst_t *provider = job->gjb_provider;

	list_remove(&gfx_jobs, job);
	for (i = 0; i < job->gjb_dep_count; i++)
		gfx_sync_release_locked(job->gjb_deps[i]);
	if (job->gjb_fence != NULL)
		gfx_sync_release_locked(job->gjb_fence);
	if (job->gjb_bo != NULL)
		gfx_bo_release_locked(job->gjb_bo);
	if (job->gjb_vm != NULL)
		gfx_vm_release_locked(job->gjb_vm);
	if (job->gjb_queue != NULL)
		gfx_queue_release_locked(job->gjb_queue);
	if (provider != NULL)
		gfx_provider_release_locked(provider);
	if (gfx_job_count > 0)
		gfx_job_count--;
	kmem_free(job, sizeof (*job));
}

static void
gfx_job_release_locked(gfx_job_t *job)
{
	ASSERT(job->gjb_refcount > 0);
	if (--job->gjb_refcount == 0)
		gfx_job_free_locked(job);
}

static void
gfx_job_terminalize_locked(gfx_job_t *job, boolean_t error)
{
	if (job->gjb_state == GFX_JOB_STATE_COMPLETED ||
	    job->gjb_state == GFX_JOB_STATE_ERROR)
		return;
	if (job->gjb_provider_active) {
		job->gjb_provider_active = B_FALSE;
		if (job->gjb_provider->gpi_has_ops &&
		    job->gjb_provider->gpi_ops.gao_cancel != NULL)
			job->gjb_provider->gpi_ops.gao_cancel(
			    job->gjb_provider->gpi_priv,
			    (uint64_t)job->gjb_id);
	}
	job->gjb_state = error ? GFX_JOB_STATE_ERROR :
	    GFX_JOB_STATE_COMPLETED;
	if (job->gjb_fence != NULL) {
		if (error) {
			gfx_sync_error_locked(job->gjb_fence);
		} else if (!job->gjb_fence->gsy_error &&
		    !job->gjb_fence->gsy_signaled) {
			job->gjb_fence->gsy_signaled = B_TRUE;
			gfx_sync_notify_locked(job->gjb_fence);
		}
	}
	gfx_job_release_locked(job);
	gfx_scheduler_dispatch_locked();
	gfx_display_progress_locked();
}

static void
gfx_job_timer(void *arg)
{
	gfx_job_t *job = arg;

	mutex_enter(&gfx_lock);
	if (job->gjb_timer_pending) {
		job->gjb_timer_pending = B_FALSE;
		if (job->gjb_state == GFX_JOB_STATE_ACTIVE) {
			gfx_job_terminalize_locked(job,
			    (job->gjb_flags & GFX_JOB_FLAG_TEST_FAIL) != 0);
		}
		gfx_job_release_locked(job);
	}
	mutex_exit(&gfx_lock);
}

static void
gfx_job_activate_locked(gfx_job_t *job)
{
	uint64_t us;
	clock_t ticks;
	uint32_t engine_id;
	int error;

	job->gjb_state = GFX_JOB_STATE_ACTIVE;
	if (job->gjb_provider->gpi_has_ops) {
		if (job->gjb_queue != NULL)
			engine_id = job->gjb_queue->gqu_engine;
		else
			engine_id =
			    job->gjb_provider->gpi_engines[0].ged_id;
		job->gjb_provider_active = B_TRUE;
		if (job->gjb_provider->gpi_ops.gao_submit_job != NULL) {
			gfx_accel_job_desc_t desc;

			(void) memset(&desc, 0, sizeof (desc));
			desc.gajd_size = sizeof (desc);
			desc.gajd_version = GFX_ACCEL_JOB_DESC_VERSION;
			desc.gajd_job_id = (uint64_t)job->gjb_id;
			desc.gajd_engine = engine_id;
			desc.gajd_flags = job->gjb_flags;
			desc.gajd_delay_ns = job->gjb_delay_ns;
			if (job->gjb_bo != NULL) {
				desc.gajd_bo_id = job->gjb_bo->gbo_id;
				desc.gajd_bo_size = job->gjb_bo->gbo_size;
				desc.gajd_bo_kvaddr =
				    job->gjb_bo->gbo_kvaddr;
			}
			if (job->gjb_vm != NULL) {
				desc.gajd_vm_id = job->gjb_vm->gvm_id;
				desc.gajd_vm_mapping_id =
				    job->gjb_vm_mapping_id;
				desc.gajd_vm_va = job->gjb_vm_va;
				desc.gajd_vm_length = job->gjb_vm_length;
				desc.gajd_vm_prot = job->gjb_vm_prot;
			}
			error = job->gjb_provider->gpi_ops.gao_submit_job(
			    job->gjb_provider->gpi_priv, &desc);
		} else {
			error = job->gjb_provider->gpi_ops.gao_submit(
			    job->gjb_provider->gpi_priv,
			    (uint64_t)job->gjb_id, engine_id,
			    job->gjb_flags, job->gjb_delay_ns);
		}
		if (error == 0)
			return;
		job->gjb_provider_active = B_FALSE;
		gfx_job_terminalize_locked(job, B_TRUE);
		return;
	}
	if ((job->gjb_flags & GFX_JOB_FLAG_TEST_STUCK) != 0)
		return;
	if ((job->gjb_flags & GFX_JOB_FLAG_TEST_DELAYED) != 0) {
		us = (job->gjb_delay_ns + 999ULL) / 1000ULL;
		if (us == 0)
			us = 1;
		ticks = drv_usectohz((clock_t)us);
		if (ticks <= 0)
			ticks = 1;
		job->gjb_timer_pending = B_TRUE;
		gfx_job_hold_locked(job);
		job->gjb_timer_id = timeout(gfx_job_timer, job, ticks);
		return;
	}
	gfx_job_terminalize_locked(job,
	    (job->gjb_flags & GFX_JOB_FLAG_TEST_FAIL) != 0);
}

static boolean_t
gfx_job_deps_satisfied_locked(gfx_job_t *job)
{
	uint32_t i;

	for (i = 0; i < job->gjb_dep_count; i++) {
		if (job->gjb_deps[i]->gsy_error)
			return (B_FALSE);
		if (!gfx_sync_entry_satisfied_locked(job->gjb_deps[i],
		    job->gjb_dep_points[i]))
			return (B_FALSE);
	}
	return (B_TRUE);
}

static boolean_t
gfx_queue_software_scheduled_locked(gfx_queue_t *q)
{
	gfx_engine_desc_t *engine;

	engine = gfx_provider_engine_locked(q->gqu_provider, q->gqu_engine);
	if (engine == NULL)
		return (B_FALSE);
	return ((engine->ged_capabilities &
	    GFX_ENGINE_CAP_SOFTWARE_SCHED) != 0);
}

static uint32_t
gfx_engine_active_locked(gfx_provider_inst_t *provider, uint32_t engine_id)
{
	gfx_job_t *job;
	uint32_t count = 0;

	for (job = list_head(&gfx_jobs); job != NULL;
	    job = list_next(&gfx_jobs, job)) {
		if (job->gjb_state != GFX_JOB_STATE_ACTIVE ||
		    job->gjb_queue == NULL)
			continue;
		if (job->gjb_queue->gqu_provider != provider ||
		    job->gjb_queue->gqu_engine != engine_id)
			continue;
		count++;
	}
	return (count);
}

static gfx_job_t *
gfx_queue_head_locked(gfx_queue_t *q)
{
	gfx_job_t *job;
	gfx_job_t *head = NULL;

	for (job = list_head(&gfx_jobs); job != NULL;
	    job = list_next(&gfx_jobs, job)) {
		if (job->gjb_queue != q)
			continue;
		if (job->gjb_state != GFX_JOB_STATE_PENDING &&
		    job->gjb_state != GFX_JOB_STATE_ACTIVE)
			continue;
		if (head == NULL || job->gjb_seq < head->gjb_seq)
			head = job;
	}
	return (head);
}

static boolean_t
gfx_queue_runnable_locked(gfx_queue_t *q, gfx_job_t **jobp)
{
	gfx_engine_desc_t *engine;
	gfx_job_t *head;

	head = gfx_queue_head_locked(q);
	if (head == NULL || head->gjb_state != GFX_JOB_STATE_PENDING)
		return (B_FALSE);
	engine = gfx_provider_engine_locked(q->gqu_provider, q->gqu_engine);
	if (engine == NULL ||
	    (engine->ged_capabilities & GFX_ENGINE_CAP_SOFTWARE_SCHED) == 0)
		return (B_FALSE);
	if (gfx_engine_active_locked(q->gqu_provider, q->gqu_engine) >=
	    engine->ged_max_active)
		return (B_FALSE);
	if (!gfx_job_deps_satisfied_locked(head))
		return (B_FALSE);
	*jobp = head;
	return (B_TRUE);
}

static boolean_t
gfx_scheduler_dispatch_once_locked(void)
{
	gfx_queue_t *q;
	gfx_queue_t *best = NULL;
	gfx_job_t *job;
	gfx_job_t *best_job = NULL;
	gfx_engine_desc_t *engine;
	uint32_t eff;
	uint32_t best_eff = 0;
	uint64_t best_last = 0;

	for (q = list_head(&gfx_queues); q != NULL;
	    q = list_next(&gfx_queues, q)) {
		job = NULL;
		if (!gfx_queue_runnable_locked(q, &job))
			continue;
		engine = gfx_provider_engine_locked(q->gqu_provider,
		    q->gqu_engine);
		eff = q->gqu_priority +
		    (uint32_t)(q->gqu_skips / GFX_SCHED_AGING_SKIPS);
		if (eff >= engine->ged_priorities)
			eff = engine->ged_priorities - 1;
		if (best == NULL || eff > best_eff ||
		    (eff == best_eff &&
		    q->gqu_last_dispatch < best_last)) {
			best = q;
			best_job = job;
			best_eff = eff;
			best_last = q->gqu_last_dispatch;
		}
	}
	if (best == NULL)
		return (B_FALSE);

	/* Age other runnable queues on the same engine that were skipped. */
	for (q = list_head(&gfx_queues); q != NULL;
	    q = list_next(&gfx_queues, q)) {
		if (q == best || q->gqu_provider != best->gqu_provider ||
		    q->gqu_engine != best->gqu_engine)
			continue;
		job = NULL;
		if (gfx_queue_runnable_locked(q, &job))
			q->gqu_skips++;
	}
	best->gqu_skips = 0;
	best->gqu_last_dispatch = ++gfx_sched_dispatch_seq;
	gfx_job_hold_locked(best_job);
	gfx_job_activate_locked(best_job);
	gfx_job_release_locked(best_job);
	return (B_TRUE);
}

static void
gfx_scheduler_dispatch_locked(void)
{
	if (gfx_scheduler_active) {
		gfx_scheduler_rerun = B_TRUE;
		return;
	}
	gfx_scheduler_active = B_TRUE;
	for (;;) {
		gfx_scheduler_rerun = B_FALSE;
		if (!gfx_scheduler_dispatch_once_locked() &&
		    !gfx_scheduler_rerun)
			break;
	}
	gfx_scheduler_active = B_FALSE;
}

static void
gfx_job_progress_locked(void)
{
	gfx_job_t *job;
	uint32_t i;
	boolean_t progressed;
	boolean_t all_sat;
	boolean_t any_err;

	do {
		progressed = B_FALSE;
		for (job = list_head(&gfx_jobs); job != NULL;
		    job = list_next(&gfx_jobs, job)) {
			if (job->gjb_state != GFX_JOB_STATE_PENDING)
				continue;
			all_sat = B_TRUE;
			any_err = B_FALSE;
			for (i = 0; i < job->gjb_dep_count; i++) {
				if (job->gjb_deps[i]->gsy_error)
					any_err = B_TRUE;
				if (!gfx_sync_entry_satisfied_locked(
				    job->gjb_deps[i],
				    job->gjb_dep_points[i]))
					all_sat = B_FALSE;
			}
			if (!any_err && !all_sat)
				continue;
			if (!any_err && job->gjb_queue != NULL &&
			    gfx_queue_software_scheduled_locked(
			    job->gjb_queue))
				continue;
			gfx_job_hold_locked(job);
			if (any_err)
				gfx_job_terminalize_locked(job, B_TRUE);
			else
				gfx_job_activate_locked(job);
			gfx_job_release_locked(job);
			progressed = B_TRUE;
			break;
		}
	} while (progressed);
	gfx_scheduler_dispatch_locked();
}

static void
gfx_jobs_terminalize_provider_locked(gfx_provider_inst_t *provider)
{
	gfx_job_t *job;
	boolean_t found;

	do {
		found = B_FALSE;
		for (job = list_head(&gfx_jobs); job != NULL;
		    job = list_next(&gfx_jobs, job)) {
			if (job->gjb_provider != provider)
				continue;
			if (job->gjb_state != GFX_JOB_STATE_PENDING &&
			    job->gjb_state != GFX_JOB_STATE_ACTIVE)
				continue;
			gfx_job_hold_locked(job);
			gfx_job_terminalize_locked(job, B_TRUE);
			gfx_job_release_locked(job);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static gfx_job_handle_t *
gfx_job_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_job_handle_t *gjh;

	for (gjh = list_head(&op->go_job_handles); gjh != NULL;
	    gjh = list_next(&op->go_job_handles, gjh)) {
		if (gjh->gjh_handle == handle)
			return (gjh);
	}
	return (NULL);
}

static gfx_job_handle_t *
gfx_job_handle_find_token_locked(gfx_open_t *op, uint64_t token)
{
	gfx_job_handle_t *gjh;

	for (gjh = list_head(&op->go_job_handles); gjh != NULL;
	    gjh = list_next(&op->go_job_handles, gjh)) {
		if (gjh->gjh_job->gjb_token == token)
			return (gjh);
	}
	return (NULL);
}

static uint32_t
gfx_job_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_job_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gfx_job_handle_count_locked(gfx_open_t *op)
{
	gfx_job_handle_t *gjh;
	uint32_t count = 0;

	for (gjh = list_head(&op->go_job_handles); gjh != NULL;
	    gjh = list_next(&op->go_job_handles, gjh)) {
		count++;
	}
	return (count);
}

static uint32_t
gfx_sync_handle_for_sync_locked(gfx_open_t *op, gfx_sync_t *s)
{
	gfx_sync_handle_t *gsh;

	for (gsh = list_head(&op->go_sync_handles); gsh != NULL;
	    gsh = list_next(&op->go_sync_handles, gsh)) {
		if (gsh->gsh_sync == s)
			return (gsh->gsh_handle);
	}
	return (0);
}

static void
gfx_job_handle_remove_locked(gfx_job_handle_t *gjh)
{
	gfx_job_t *job = gjh->gjh_job;

	list_remove(&gjh->gjh_open->go_job_handles, gjh);
	if (job->gjb_handle_count > 0)
		job->gjb_handle_count--;
	gfx_job_release_locked(job);
	kmem_free(gjh, sizeof (*gjh));
}

static int
gfx_ioc_job_submit(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_job_submit_t ent;
	gfx_open_t *op;
	gfx_job_t *job;
	gfx_sync_t *fence;
	gfx_sync_handle_t *fsh;
	gfx_job_handle_t *gjh;
	gfx_job_handle_t *existing;
	gfx_vm_handle_t *gvh = NULL;
	gfx_bo_handle_t *gbh = NULL;
	gfx_vm_mapping_t *jmap = NULL;
	gfx_vm_mapping_t *vm_map;
	gfx_queue_handle_t *gqh = NULL;
	gfx_queue_t *queue = NULL;
	gfx_sync_handle_t *dsh;
	uint32_t handle;
	uint32_t fence_handle;
	uint32_t i;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gjs_size != sizeof (ent) ||
	    ent.gjs_version != GFX_JOB_VERSION ||
	    (ent.gjs_flags & ~GFX_JOB_FLAG_TEST_MASK) != 0 ||
	    ent.gjs_dep_count > GFX_JOB_MAX_DEPS ||
	    ent.gjs_reserved1 != 0 || ent.gjs_token == 0)
		return (EINVAL);
	if ((ent.gjs_flags & GFX_JOB_FLAG_TEST_STUCK) != 0 &&
	    (ent.gjs_flags & (GFX_JOB_FLAG_TEST_DELAYED |
	    GFX_JOB_FLAG_TEST_FAIL)) != 0)
		return (EINVAL);
	if ((ent.gjs_flags & GFX_JOB_FLAG_TEST_DELAYED) != 0) {
		if (ent.gjs_signal_delay_ns == 0 ||
		    ent.gjs_signal_delay_ns > GFX_JOB_DELAY_MAX_NS)
			return (EINVAL);
	} else if (ent.gjs_signal_delay_ns != 0) {
		return (EINVAL);
	}

	job = kmem_zalloc(sizeof (*job), KM_SLEEP);
	fence = kmem_zalloc(sizeof (*fence), KM_SLEEP);
	fsh = kmem_zalloc(sizeof (*fsh), KM_SLEEP);
	gjh = kmem_zalloc(sizeof (*gjh), KM_SLEEP);
	if (job == NULL || fence == NULL || fsh == NULL || gjh == NULL) {
		if (job != NULL)
			kmem_free(job, sizeof (*job));
		if (fence != NULL)
			kmem_free(fence, sizeof (*fence));
		if (fsh != NULL)
			kmem_free(fsh, sizeof (*fsh));
		if (gjh != NULL)
			kmem_free(gjh, sizeof (*gjh));
		return (ENOMEM);
	}
	list_link_init(&job->gjb_link);
	list_link_init(&fence->gsy_link);
	list_link_init(&fsh->gsh_link);
	list_link_init(&gjh->gjh_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}

	/*
	 * Idempotent retry: a live job handle for the same token means the
	 * job was already accepted (for example, result copyout failed).
	 * Return the existing acceptance instead of submitting duplicate work.
	 */
	existing = gfx_job_handle_find_token_locked(op, ent.gjs_token);
	if (existing != NULL) {
		job = existing->gjh_job;
		ent.gjs_job_handle = existing->gjh_handle;
		ent.gjs_job_id = job->gjb_id;
		ent.gjs_fence_handle = gfx_sync_handle_for_sync_locked(op,
		    job->gjb_fence);
		ent.gjs_fence_id = job->gjb_fence->gsy_id;
		ent.gjs_state = job->gjb_state;
		mutex_exit(&gfx_lock);
		kmem_free(fence, sizeof (*fence));
		kmem_free(fsh, sizeof (*fsh));
		kmem_free(gjh, sizeof (*gjh));
		if (ddi_copyout(&ent, (void *)arg, sizeof (ent),
		    mode) != 0)
			return (EFAULT);
		return (0);
	}

	if (gfx_job_handle_count_locked(op) >= GFX_JOB_MAX_PER_CLIENT ||
	    gfx_job_count >= GFX_JOB_MAX_GLOBAL) {
		error = ENOSPC;
		goto fail;
	}
	if (ent.gjs_vm_handle != 0) {
		gvh = gfx_vm_handle_find_locked(op, ent.gjs_vm_handle);
		if (gvh == NULL) {
			error = EBADF;
			goto fail;
		}
	}
	if (ent.gjs_bo_handle != 0) {
		gbh = gfx_bo_handle_find_locked(op, ent.gjs_bo_handle);
		if (gbh == NULL) {
			error = EBADF;
			goto fail;
		}
	}
	if (gvh != NULL && gbh != NULL) {
		for (vm_map = list_head(&gvh->gvh_vm->gvm_mappings);
		    vm_map != NULL;
		    vm_map = list_next(&gvh->gvh_vm->gvm_mappings,
		    vm_map)) {
			if (vm_map->gvmm_bo == gbh->gbh_bo) {
				jmap = vm_map;
				break;
			}
		}
		if (jmap == NULL) {
			error = ENOENT;
			goto fail;
		}
	}
	if (ent.gjs_queue_handle != 0) {
		gqh = gfx_queue_handle_find_locked(op,
		    ent.gjs_queue_handle);
		if (gqh == NULL || gqh->gqh_queue->gqu_detached) {
			error = EBADF;
			goto fail;
		}
		queue = gqh->gqh_queue;
		if (gfx_queue_pending_locked(queue) >= queue->gqu_depth) {
			error = ENOSPC;
			goto fail;
		}
	}
	for (i = 0; i < ent.gjs_dep_count; i++) {
		dsh = gfx_sync_handle_find_locked(op,
		    ent.gjs_dep_handles[i]);
		if (dsh == NULL) {
			error = EBADF;
			goto fail_deps;
		}
		if ((dsh->gsh_rights & GFX_EXPORT_RIGHT_WAIT) == 0) {
			error = EACCES;
			goto fail_deps;
		}
		if (dsh->gsh_sync->gsy_kind != GFX_SYNC_KIND_TIMELINE &&
		    ent.gjs_dep_points[i] != 0) {
			error = EINVAL;
			goto fail_deps;
		}
		job->gjb_deps[i] = dsh->gsh_sync;
		job->gjb_dep_points[i] = ent.gjs_dep_points[i];
		job->gjb_dep_count++;
		gfx_sync_hold_locked(dsh->gsh_sync);
	}

	/*
	 * Reserve both handle numbers before linking any object so no
	 * allocation can fail after acceptance state exists.
	 */
	if (gfx_job_handle_alloc_locked(op) == 0 ||
	    gfx_sync_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail_deps;
	}

	/* Internal completion fence, provider-bound like any other fence. */
	fence->gsy_id = gfx_next_sync_id++;
	if (gfx_next_sync_id == 0)
		gfx_next_sync_id = 1;
	fence->gsy_kind = GFX_SYNC_KIND_FENCE;
	fence->gsy_flags = 0;
	fence->gsy_provider = op->go_provider;
	fence->gsy_provider->gpi_sync_count++;
	gfx_provider_hold_locked(fence->gsy_provider);
	fence->gsy_refcount = 1;
	list_insert_tail(&gfx_syncs, fence);

	fence_handle = gfx_sync_handle_add_locked(op, fence,
	    GFX_EXPORT_FENCE_RIGHTS, fsh);
	handle = gfx_job_handle_alloc_locked(op);
	ASSERT(fence_handle != 0 && handle != 0);

	job->gjb_id = gfx_next_job_id++;
	if (gfx_next_job_id == 0)
		gfx_next_job_id = 1;
	job->gjb_flags = ent.gjs_flags;
	job->gjb_token = ent.gjs_token;
	job->gjb_delay_ns = ent.gjs_signal_delay_ns;
	job->gjb_seq = gfx_next_job_seq++;
	job->gjb_fence = fence;
	job->gjb_provider = op->go_provider;
	gfx_provider_hold_locked(job->gjb_provider);
	if (gvh != NULL) {
		job->gjb_vm = gvh->gvh_vm;
		gfx_vm_hold_locked(job->gjb_vm);
	}
	if (gbh != NULL) {
		job->gjb_bo = gbh->gbh_bo;
		gfx_bo_hold_locked(job->gjb_bo);
	}
	if (jmap != NULL) {
		job->gjb_vm_mapping_id = jmap->gvmm_id;
		job->gjb_vm_va = jmap->gvmm_va;
		job->gjb_vm_length = jmap->gvmm_length;
		job->gjb_vm_prot = jmap->gvmm_prot;
	}
	if (queue != NULL) {
		job->gjb_queue = queue;
		gfx_queue_hold_locked(queue);
	}
	job->gjb_state = GFX_JOB_STATE_PENDING;
	job->gjb_refcount = 1;	/* active execution reference */
	list_insert_tail(&gfx_jobs, job);
	gfx_job_count++;

	gjh->gjh_job = job;
	gjh->gjh_open = op;
	gjh->gjh_handle = handle;
	list_insert_tail(&op->go_job_handles, gjh);
	job->gjb_handle_count = 1;
	gfx_job_hold_locked(job);

	if (job->gjb_queue == NULL && job->gjb_dep_count == 0)
		gfx_job_activate_locked(job);
	else
		gfx_job_progress_locked();

	ent.gjs_job_handle = handle;
	ent.gjs_job_id = job->gjb_id;
	ent.gjs_fence_handle = fence_handle;
	ent.gjs_fence_id = fence->gsy_id;
	ent.gjs_state = job->gjb_state;
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);

	/*
	 * Acceptance is final once the job is linked.  A copyout failure leaves
	 * the job and its handles in place so a retry with the same token
	 * resolves the ambiguous acceptance without duplicate execution.
	 */
	error = ddi_copyout(&ent, (void *)arg, sizeof (ent), mode);
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (error == 0 ? 0 : EFAULT);

fail_deps:
	while (job->gjb_dep_count > 0) {
		job->gjb_dep_count--;
		gfx_sync_release_locked(job->gjb_deps[job->gjb_dep_count]);
	}
fail:
	mutex_exit(&gfx_lock);
	kmem_free(job, sizeof (*job));
	kmem_free(fence, sizeof (*fence));
	kmem_free(fsh, sizeof (*fsh));
	kmem_free(gjh, sizeof (*gjh));
	return (error);
}

static int
gfx_ioc_job_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_job_query_t ent;
	gfx_open_t *op;
	gfx_job_handle_t *gjh;
	gfx_job_t *job;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gjq_size != sizeof (ent) ||
	    ent.gjq_version != GFX_JOB_VERSION || ent.gjq_reserved0 != 0 ||
	    ent.gjq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gjh = gfx_job_handle_find_locked(op, ent.gjq_handle);
	if (gjh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	job = gjh->gjh_job;
	ent.gjq_job_id = job->gjb_id;
	ent.gjq_state = job->gjb_state;
	ent.gjq_token = job->gjb_token;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_job_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_job_destroy_t ent;
	gfx_open_t *op;
	gfx_job_handle_t *gjh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gjd_size != sizeof (ent) ||
	    ent.gjd_version != GFX_JOB_VERSION || ent.gjd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gjh = gfx_job_handle_find_locked(op, ent.gjd_handle);
	if (gjh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_job_handle_remove_locked(gjh);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_accel_reset(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_accel_reset_t ent;
	gfx_open_t *op;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gar_size != sizeof (ent) ||
	    ent.gar_version != GFX_RESET_VERSION ||
	    (ent.gar_flags & ~GFX_RESET_FLAGS_MASK) != 0 ||
	    ent.gar_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	if (op->go_provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	if (!gfx_open_has_delegation_locked(op, op->go_provider,
	    GFX_DELEGATION_CAP_RESET)) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}
	/*
	 * A failed reset must not report quiescence: jobs and their storage
	 * stay active so userspace cannot mistake failure for reclamation.
	 * Providers with a reset callback own hardware quiescence and must
	 * return nonzero without claiming success when reset fails.
	 */
	if (op->go_provider->gpi_has_ops &&
	    op->go_provider->gpi_ops.gao_reset != NULL) {
		error = op->go_provider->gpi_ops.gao_reset(
		    op->go_provider->gpi_priv, ent.gar_flags);
		if (error != 0) {
			mutex_exit(&gfx_lock);
			return (error);
		}
	} else if ((ent.gar_flags & GFX_RESET_FLAG_TEST_FAIL) != 0) {
		mutex_exit(&gfx_lock);
		return (EIO);
	}
	gfx_jobs_terminalize_provider_locked(op->go_provider);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_accel_delegation_create(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_delegation_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	gfx_accel_delegation_t *d;
	gfx_delegation_handle_t *h;
	uint32_t handle;
	uint32_t count;
	gfx_delegation_handle_t *it;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GFX_DELEGATION_VERSION ||
	    ent.gdlg_caps == 0 ||
	    (ent.gdlg_caps & ~GFX_DELEGATION_CAP_ALL) != 0 ||
	    ent.gdlg_reserved0 != 0 || ent.gdlg_reserved1 != 0 ||
	    ent.gdlg_reserved2 != 0)
		return (EINVAL);

	d = kmem_zalloc(sizeof (*d), KM_SLEEP);
	h = kmem_zalloc(sizeof (*h), KM_SLEEP);
	if (d == NULL || h == NULL) {
		if (d != NULL)
			kmem_free(d, sizeof (*d));
		if (h != NULL)
			kmem_free(h, sizeof (*h));
		return (ENOMEM);
	}
	list_link_init(&d->gdlg_link);
	list_link_init(&h->gdlgh_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0)
		goto fail;
	p = op->go_provider;
	count = 0;
	for (it = list_head(&op->go_delegation_handles); it != NULL;
	    it = list_next(&op->go_delegation_handles, it))
		count++;
	if (count >= GFX_DELEGATION_MAX_PER_CLIENT ||
	    gfx_delegation_count >= GFX_DELEGATION_MAX_GLOBAL) {
		error = ENOSPC;
		goto fail;
	}
	if (gfx_delegation_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail;
	}
	d->gdlg_id = gfx_next_delegation_id++;
	if (gfx_next_delegation_id == 0)
		gfx_next_delegation_id = 1;
	d->gdlg_state = GFX_DELEGATION_STATE_ACTIVE;
	d->gdlg_caps = ent.gdlg_caps;
	d->gdlg_generation = 1;
	d->gdlg_provider = p;
	d->gdlg_creator = op;
	gfx_provider_hold_locked(p);
	gfx_open_hold_locked(op);
	list_insert_tail(&gfx_delegations, d);
	gfx_delegation_count++;
	handle = gfx_delegation_handle_add_locked(op, d, h);
	ASSERT(handle != 0);
	h = NULL;
	ent.gdlg_handle = handle;
	ent.gdlg_object_id = d->gdlg_id;
	ent.gdlg_state = d->gdlg_state;
	ent.gdlg_generation = d->gdlg_generation;
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);
	error = ddi_copyout(&ent, (void *)arg, sizeof (ent), mode);
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (error == 0 ? 0 : EFAULT);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(d, sizeof (*d));
	if (h != NULL)
		kmem_free(h, sizeof (*h));
	return (error);
}

static int
gfx_ioc_accel_delegation_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_delegation_t ent;
	gfx_open_t *op;
	gfx_delegation_handle_t *h;
	gfx_accel_delegation_t *d;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GFX_DELEGATION_VERSION ||
	    ent.gdlg_caps != 0 || ent.gdlg_reserved0 != 0 ||
	    ent.gdlg_reserved1 != 0 || ent.gdlg_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	h = gfx_delegation_handle_find_locked(op, ent.gdlg_handle);
	if (h == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	d = h->gdlgh_delegation;
	ent.gdlg_object_id = d->gdlg_id;
	ent.gdlg_state = d->gdlg_state;
	ent.gdlg_caps = d->gdlg_caps;
	ent.gdlg_generation = d->gdlg_generation;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_accel_delegation_revoke(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_delegation_t ent;
	gfx_open_t *op;
	gfx_delegation_handle_t *h;
	gfx_accel_delegation_t *d;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GFX_DELEGATION_VERSION ||
	    ent.gdlg_caps != 0 || ent.gdlg_reserved0 != 0 ||
	    ent.gdlg_reserved1 != 0 || ent.gdlg_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	h = gfx_delegation_handle_find_locked(op, ent.gdlg_handle);
	if (h == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	d = h->gdlgh_delegation;
	if (d->gdlg_creator != op) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}
	gfx_delegation_revoke_locked(d);
	ent.gdlg_object_id = d->gdlg_id;
	ent.gdlg_state = d->gdlg_state;
	ent.gdlg_caps = d->gdlg_caps;
	ent.gdlg_generation = d->gdlg_generation;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_accel_delegation_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_delegation_t ent;
	gfx_open_t *op;
	gfx_delegation_handle_t *h;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GFX_DELEGATION_VERSION ||
	    ent.gdlg_caps != 0 || ent.gdlg_reserved0 != 0 ||
	    ent.gdlg_reserved1 != 0 || ent.gdlg_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	h = gfx_delegation_handle_find_locked(op, ent.gdlg_handle);
	if (h == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_delegation_handle_remove_locked(h);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_open_display_role_locked(gfx_open_t *op)
{
	if (op == NULL || op->go_closed)
		return (ENXIO);
	if (op->go_provider == NULL ||
	    op->go_provider->gpi_role != GFX_PROVIDER_ROLE_DISPLAY)
		return (ENOTTY);
	return (0);
}

static void
gfx_display_commit_hold_locked(gfx_display_commit_t *commit)
{
	commit->gdc_refcount++;
}

static void
gfx_display_commit_release_locked(gfx_display_commit_t *commit)
{
	ASSERT(commit->gdc_refcount > 0);
	if (--commit->gdc_refcount != 0)
		return;
	list_remove(&gfx_display_commits, commit);
	if (commit->gdc_provider != NULL)
		gfx_provider_release_locked(commit->gdc_provider);
	if (commit->gdc_completion_fence != NULL)
		gfx_sync_release_locked(commit->gdc_completion_fence);
	if (commit->gdc_release_fence != NULL)
		gfx_sync_release_locked(commit->gdc_release_fence);
	if (gfx_display_commit_count > 0)
		gfx_display_commit_count--;
	kmem_free(commit, sizeof (*commit));
}

static void
gfx_sync_fence_signal_locked(gfx_sync_t *s)
{
	if (s == NULL || s->gsy_error || s->gsy_signaled)
		return;
	s->gsy_signaled = B_TRUE;
	gfx_sync_notify_locked(s);
}

static gfx_display_handle_t *
gfx_display_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_display_handle_t *gdh;

	for (gdh = list_head(&op->go_display_handles); gdh != NULL;
	    gdh = list_next(&op->go_display_handles, gdh)) {
		if (gdh->gdh_handle == handle)
			return (gdh);
	}
	return (NULL);
}

static uint32_t
gfx_display_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_display_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static void
gfx_display_handle_remove_locked(gfx_display_handle_t *gdh)
{
	gfx_display_commit_t *commit = gdh->gdh_commit;

	list_remove(&gdh->gdh_open->go_display_handles, gdh);
	if (commit->gdc_handle_count > 0)
		commit->gdc_handle_count--;
	gfx_display_commit_release_locked(commit);
	kmem_free(gdh, sizeof (*gdh));
}

static void
gfx_delegation_hold_locked(gfx_accel_delegation_t *d)
{
	d->gdlg_refcount++;
}

static void
gfx_delegation_release_locked(gfx_accel_delegation_t *d)
{
	gfx_provider_inst_t *provider;
	gfx_open_t *creator;

	ASSERT(d->gdlg_refcount > 0);
	if (--d->gdlg_refcount != 0)
		return;
	list_remove(&gfx_delegations, d);
	provider = d->gdlg_provider;
	creator = d->gdlg_creator;
	if (gfx_delegation_count > 0)
		gfx_delegation_count--;
	if (provider != NULL)
		gfx_provider_release_locked(provider);
	if (creator != NULL)
		gfx_open_release_locked(creator);
	kmem_free(d, sizeof (*d));
}

static gfx_delegation_handle_t *
gfx_delegation_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_delegation_handle_t *h;

	for (h = list_head(&op->go_delegation_handles); h != NULL;
	    h = list_next(&op->go_delegation_handles, h)) {
		if (h->gdlgh_handle == handle)
			return (h);
	}
	return (NULL);
}

static uint32_t
gfx_delegation_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_delegation_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gfx_delegation_handle_add_locked(gfx_open_t *op,
    gfx_accel_delegation_t *d, gfx_delegation_handle_t *h)
{
	uint32_t handle = gfx_delegation_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	h->gdlgh_delegation = d;
	h->gdlgh_open = op;
	h->gdlgh_handle = handle;
	list_insert_tail(&op->go_delegation_handles, h);
	d->gdlg_handle_count++;
	gfx_delegation_hold_locked(d);
	return (handle);
}

static void
gfx_delegation_handle_remove_locked(gfx_delegation_handle_t *h)
{
	gfx_accel_delegation_t *d = h->gdlgh_delegation;

	list_remove(&h->gdlgh_open->go_delegation_handles, h);
	if (d->gdlg_handle_count > 0)
		d->gdlg_handle_count--;
	gfx_delegation_release_locked(d);
	kmem_free(h, sizeof (*h));
}

static void
gfx_delegation_revoke_locked(gfx_accel_delegation_t *d)
{
	if (d->gdlg_state == GFX_DELEGATION_STATE_REVOKED)
		return;
	d->gdlg_state = GFX_DELEGATION_STATE_REVOKED;
	d->gdlg_generation++;
}

static void
gfx_delegations_revoke_open_locked(gfx_open_t *op)
{
	gfx_accel_delegation_t *d;

	for (d = list_head(&gfx_delegations); d != NULL;
	    d = list_next(&gfx_delegations, d)) {
		if (d->gdlg_creator == op &&
		    d->gdlg_state == GFX_DELEGATION_STATE_ACTIVE)
			gfx_delegation_revoke_locked(d);
	}
}

static void
gfx_delegations_revoke_provider_locked(gfx_provider_inst_t *provider)
{
	gfx_accel_delegation_t *d;

	for (d = list_head(&gfx_delegations); d != NULL;
	    d = list_next(&gfx_delegations, d)) {
		if (d->gdlg_provider == provider &&
		    d->gdlg_state == GFX_DELEGATION_STATE_ACTIVE)
			gfx_delegation_revoke_locked(d);
	}
}

static boolean_t
gfx_open_has_delegation_locked(gfx_open_t *op, gfx_provider_inst_t *provider,
    uint32_t cap)
{
	gfx_delegation_handle_t *h;
	gfx_accel_delegation_t *d;

	for (h = list_head(&op->go_delegation_handles); h != NULL;
	    h = list_next(&op->go_delegation_handles, h)) {
		d = h->gdlgh_delegation;
		if (d->gdlg_provider != provider)
			continue;
		if (d->gdlg_state != GFX_DELEGATION_STATE_ACTIVE)
			continue;
		if ((d->gdlg_caps & cap) == cap)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static void
gfx_open_delegation_cleanup_locked(gfx_open_t *op)
{
	gfx_delegation_handle_t *h;

	gfx_delegations_revoke_open_locked(op);
	while ((h = list_head(&op->go_delegation_handles)) != NULL)
		gfx_delegation_handle_remove_locked(h);
}

static void
gfx_display_lease_hold_locked(gfx_display_lease_t *lease)
{
	lease->gdl_refcount++;
}

static void
gfx_display_lease_release_locked(gfx_display_lease_t *lease)
{
	gfx_provider_inst_t *provider;
	gfx_open_t *creator;

	ASSERT(lease->gdl_refcount > 0);
	if (--lease->gdl_refcount != 0)
		return;
	list_remove(&gfx_display_leases, lease);
	provider = lease->gdl_provider;
	creator = lease->gdl_creator;
	if (gfx_display_lease_count > 0)
		gfx_display_lease_count--;
	if (provider != NULL)
		gfx_provider_release_locked(provider);
	if (creator != NULL)
		gfx_open_release_locked(creator);
	kmem_free(lease, sizeof (*lease));
}

static gfx_display_lease_handle_t *
gfx_display_lease_handle_find_locked(gfx_open_t *op, uint32_t handle)
{
	gfx_display_lease_handle_t *h;

	for (h = list_head(&op->go_display_lease_handles); h != NULL;
	    h = list_next(&op->go_display_lease_handles, h)) {
		if (h->gdlh_handle == handle)
			return (h);
	}
	return (NULL);
}

static uint32_t
gfx_display_lease_handle_alloc_locked(gfx_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GFX_BO_HANDLE_MAX;
	    handle++) {
		if (gfx_display_lease_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gfx_display_lease_handle_add_locked(gfx_open_t *op,
    gfx_display_lease_t *lease, gfx_display_lease_handle_t *h)
{
	uint32_t handle = gfx_display_lease_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	h->gdlh_lease = lease;
	h->gdlh_open = op;
	h->gdlh_handle = handle;
	list_insert_tail(&op->go_display_lease_handles, h);
	lease->gdl_handle_count++;
	gfx_display_lease_hold_locked(lease);
	return (handle);
}

static void
gfx_display_lease_handle_remove_locked(gfx_display_lease_handle_t *h)
{
	gfx_display_lease_t *lease = h->gdlh_lease;

	list_remove(&h->gdlh_open->go_display_lease_handles, h);
	if (lease->gdl_handle_count > 0)
		lease->gdl_handle_count--;
	gfx_display_lease_release_locked(lease);
	kmem_free(h, sizeof (*h));
}

static void
gfx_display_lease_revoke_locked(gfx_display_lease_t *lease)
{
	gfx_provider_inst_t *p = lease->gdl_provider;

	if (lease->gdl_state == GFX_DISPLAY_LEASE_STATE_REVOKED)
		return;
	gfx_display_lease_hold_locked(lease);
	lease->gdl_state = GFX_DISPLAY_LEASE_STATE_REVOKED;
	lease->gdl_generation++;
	if (p != NULL && p->gpi_display_owner_lease == lease) {
		/*
		 * Revoking the lease that granted ownership is an ownership
		 * loss: stop scanout if possible, terminalize commits and
		 * notify observers.
		 */
		(void) gfx_display_scanout_release_locked(p, B_FALSE);
		gfx_display_commits_terminalize_provider_locked(p);
		if (p->gpi_display_owner != NULL) {
			gfx_open_release_locked(p->gpi_display_owner);
			p->gpi_display_owner = NULL;
		}
		p->gpi_display_owner_lease = NULL;
		gfx_display_lease_release_locked(lease);
		p->gpi_display_owner_gen++;
		gfx_display_event_post_locked(p,
		    GFX_DISPLAY_EVENT_OWNER_CHANGED,
		    p->gpi_display_owner_gen, 0, 1);
		gfx_job_progress_locked();
		gfx_display_progress_locked();
	}
	gfx_display_lease_release_locked(lease);
}

static void
gfx_display_leases_revoke_open_locked(gfx_open_t *op)
{
	gfx_display_lease_t *lease;
	boolean_t found;

	do {
		found = B_FALSE;
		for (lease = list_head(&gfx_display_leases); lease != NULL;
		    lease = list_next(&gfx_display_leases, lease)) {
			if (lease->gdl_creator != op ||
			    lease->gdl_state !=
			    GFX_DISPLAY_LEASE_STATE_ACTIVE)
				continue;
			gfx_display_lease_revoke_locked(lease);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static void
gfx_display_leases_revoke_provider_locked(gfx_provider_inst_t *provider)
{
	gfx_display_lease_t *lease;
	boolean_t found;

	do {
		found = B_FALSE;
		for (lease = list_head(&gfx_display_leases); lease != NULL;
		    lease = list_next(&gfx_display_leases, lease)) {
			if (lease->gdl_provider != provider ||
			    lease->gdl_state !=
			    GFX_DISPLAY_LEASE_STATE_ACTIVE)
				continue;
			gfx_display_lease_revoke_locked(lease);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static void
gfx_open_display_cleanup_locked(gfx_open_t *op)
{
	gfx_provider_inst_t *p = op->go_provider;
	gfx_display_handle_t *gdh;
	gfx_display_lease_handle_t *h;

	if (p != NULL && p->gpi_role == GFX_PROVIDER_ROLE_DISPLAY) {
		/*
		 * Creator death revokes leases first; revocation may itself
		 * clear ownership if the lessee currently owns the display.
		 */
		gfx_display_leases_revoke_open_locked(op);
		if (p->gpi_display_owner == op) {
			/*
			 * Owner death is an ownership loss: stop scanout if
			 * possible, terminalize commits and notify observers.
			 */
			(void) gfx_display_scanout_release_locked(p,
			    B_FALSE);
			gfx_display_commits_terminalize_provider_locked(p);
			p->gpi_display_owner = NULL;
			if (p->gpi_display_owner_lease != NULL) {
				gfx_display_lease_release_locked(
				    p->gpi_display_owner_lease);
				p->gpi_display_owner_lease = NULL;
			}
			p->gpi_display_owner_gen++;
			gfx_display_event_post_locked(p,
			    GFX_DISPLAY_EVENT_OWNER_CHANGED,
			    p->gpi_display_owner_gen, 0, 0);
			gfx_open_release_locked(op);
			gfx_job_progress_locked();
		}
		while ((h = list_head(&op->go_display_lease_handles)) !=
		    NULL)
			gfx_display_lease_handle_remove_locked(h);
	}
	while ((gdh = list_head(&op->go_display_handles)) != NULL)
		gfx_display_handle_remove_locked(gdh);
}

static void
gfx_display_event_post_locked(gfx_provider_inst_t *provider, uint32_t type,
    uint64_t object_id, uint64_t data0, uint64_t data1)
{
	gfx_open_t *op;
	gfx_display_event_t *ev;
	uint64_t seq;

	for (op = list_head(&gfx_opens); op != NULL;
	    op = list_next(&gfx_opens, op)) {
		if (op->go_provider != provider || op->go_closed)
			continue;
		seq = ++op->go_event_seq;
		if (op->go_event_count >= GFX_DISPLAY_EVENT_QUEUE_MAX) {
			op->go_event_dropped++;
			continue;
		}
		ev = &op->go_display_events[op->go_event_tail];
		(void) memset(ev, 0, sizeof (*ev));
		ev->gde_size = sizeof (*ev);
		ev->gde_version = GFX_DISPLAY_EVENT_VERSION;
		ev->gde_type = type;
		ev->gde_sequence = seq;
		ev->gde_timestamp_ns = gethrtime();
		ev->gde_object_id = object_id;
		ev->gde_data0 = data0;
		ev->gde_data1 = data1;
		op->go_event_tail = (op->go_event_tail + 1) %
		    GFX_DISPLAY_EVENT_QUEUE_MAX;
		op->go_event_count++;
		pollwakeup(&op->go_event_pollhead, POLLIN);
	}
}

static void
gfx_display_event_pollwake_locked(gfx_provider_inst_t *provider)
{
	gfx_open_t *op;

	for (op = list_head(&gfx_opens); op != NULL;
	    op = list_next(&gfx_opens, op)) {
		if (op->go_provider == provider && !op->go_closed)
			pollwakeup(&op->go_event_pollhead, POLLERR);
	}
}

static int
gfx_display_scanout_release_locked(gfx_provider_inst_t *provider,
    boolean_t quiesced)
{
	gfx_scanout_t *gs;
	uint32_t i;

	if (provider->gpi_scanout_count == 0)
		return (0);
	if (!quiesced) {
		if (provider->gpi_has_display_ops &&
		    provider->gpi_display_ops.gdo_disable_scanout != NULL) {
			if (provider->gpi_display_ops.gdo_disable_scanout(
			    provider->gpi_display_priv) != 0)
				return (EIO);
		}
	}
	for (i = 0; i < GFX_DISPLAY_MAX_PLANES; i++) {
		gs = &provider->gpi_scanouts[i];
		if (!gs->gs_active)
			continue;
		gs->gs_active = B_FALSE;
		if (gs->gs_release_fence != NULL) {
			gfx_sync_fence_signal_locked(gs->gs_release_fence);
			gfx_display_event_post_locked(provider,
			    GFX_DISPLAY_EVENT_SCANOUT_RELEASE,
			    gs->gs_commit_id, 0, 0);
			gfx_sync_release_locked(gs->gs_release_fence);
			gs->gs_release_fence = NULL;
		}
		if (gs->gs_bo != NULL) {
			if (gs->gs_bo->gbo_scanout_count > 0)
				gs->gs_bo->gbo_scanout_count--;
			gfx_bo_release_locked(gs->gs_bo);
			gs->gs_bo = NULL;
		}
		if (provider->gpi_scanout_count > 0)
			provider->gpi_scanout_count--;
		gs->gs_plane_id = 0;
		gs->gs_commit_id = 0;
	}
	return (0);
}

static gfx_scanout_t *
gfx_display_scanout_find_locked(gfx_provider_inst_t *provider,
    uint32_t plane_id)
{
	gfx_scanout_t *gs;
	uint32_t i;

	for (i = 0; i < GFX_DISPLAY_MAX_PLANES; i++) {
		gs = &provider->gpi_scanouts[i];
		if (gs->gs_active && gs->gs_plane_id == plane_id)
			return (gs);
	}
	return (NULL);
}

static gfx_scanout_t *
gfx_display_scanout_alloc_locked(gfx_provider_inst_t *provider)
{
	gfx_scanout_t *gs;
	uint32_t i;

	for (i = 0; i < GFX_DISPLAY_MAX_PLANES; i++) {
		gs = &provider->gpi_scanouts[i];
		if (!gs->gs_active)
			return (gs);
	}
	return (NULL);
}

static void
gfx_display_commit_drop_refs_locked(gfx_display_commit_t *commit)
{
	uint32_t i;

	for (i = 0; i < commit->gdc_plane_count; i++) {
		if (commit->gdc_bos[i] != NULL) {
			gfx_bo_release_locked(commit->gdc_bos[i]);
			commit->gdc_bos[i] = NULL;
		}
	}
	for (i = 0; i < commit->gdc_dep_count; i++) {
		if (commit->gdc_deps[i] != NULL) {
			gfx_sync_release_locked(commit->gdc_deps[i]);
			commit->gdc_deps[i] = NULL;
		}
	}
}

static void
gfx_display_commit_terminalize_locked(gfx_display_commit_t *commit,
    boolean_t error)
{
	if (commit->gdc_state == GFX_DISPLAY_STATE_COMPLETED ||
	    commit->gdc_state == GFX_DISPLAY_STATE_ERROR)
		return;
	if (commit->gdc_provider_active) {
		commit->gdc_provider_active = B_FALSE;
		if (commit->gdc_provider->gpi_has_display_ops &&
		    commit->gdc_provider->gpi_display_ops.gdo_cancel != NULL) {
			commit->gdc_provider->gpi_display_ops.gdo_cancel(
			    commit->gdc_provider->gpi_display_priv,
			    (uint64_t)commit->gdc_id);
		}
	}
	commit->gdc_state = error ? GFX_DISPLAY_STATE_ERROR :
	    GFX_DISPLAY_STATE_COMPLETED;
	if (error) {
		gfx_sync_error_locked(commit->gdc_completion_fence);
		gfx_sync_error_locked(commit->gdc_release_fence);
		gfx_display_event_post_locked(commit->gdc_provider,
		    GFX_DISPLAY_EVENT_COMMIT_COMPLETE, commit->gdc_id, 1, 0);
		gfx_display_event_post_locked(commit->gdc_provider,
		    GFX_DISPLAY_EVENT_SCANOUT_RELEASE, commit->gdc_id, 1, 0);
	}
	gfx_display_commit_drop_refs_locked(commit);
	gfx_display_progress_locked();
	gfx_job_progress_locked();
	gfx_display_commit_release_locked(commit);
}

static void
gfx_display_commit_complete_locked(gfx_display_commit_t *commit,
    boolean_t success)
{
	gfx_provider_inst_t *provider = commit->gdc_provider;
	gfx_scanout_t *gs;
	uint32_t i;
	uint32_t plane_id;

	if (commit->gdc_state != GFX_DISPLAY_STATE_ACTIVE ||
	    !commit->gdc_provider_active) {
		/* Late or duplicate completion: ignore safely. */
		return;
	}
	commit->gdc_provider_active = B_FALSE;
	if (!success) {
		gfx_display_commit_terminalize_locked(commit, B_TRUE);
		return;
	}
	commit->gdc_state = GFX_DISPLAY_STATE_COMPLETED;
	for (i = 0; i < commit->gdc_plane_count; i++) {
		plane_id = commit->gdc_state_snapshot.gds_planes[i].
		    gdsp_plane_id;
		gs = gfx_display_scanout_find_locked(provider, plane_id);
		if (gs != NULL) {
			if (gs->gs_release_fence != NULL) {
				gfx_sync_fence_signal_locked(
				    gs->gs_release_fence);
				gfx_display_event_post_locked(provider,
				    GFX_DISPLAY_EVENT_SCANOUT_RELEASE,
				    gs->gs_commit_id, 0, 0);
				gfx_sync_release_locked(
				    gs->gs_release_fence);
				gs->gs_release_fence = NULL;
			}
			if (gs->gs_bo != NULL) {
				if (gs->gs_bo->gbo_scanout_count > 0)
					gs->gs_bo->gbo_scanout_count--;
				gfx_bo_release_locked(gs->gs_bo);
				gs->gs_bo = NULL;
			}
			if (provider->gpi_scanout_count > 0)
				provider->gpi_scanout_count--;
			gs->gs_active = B_FALSE;
		}
		gs = gfx_display_scanout_alloc_locked(provider);
		if (gs == NULL)
			continue;
		gs->gs_active = B_TRUE;
		gs->gs_plane_id = plane_id;
		gs->gs_commit_id = commit->gdc_id;
		gs->gs_bo = commit->gdc_bos[i];
		if (gs->gs_bo != NULL) {
			gfx_bo_hold_locked(gs->gs_bo);
			gs->gs_bo->gbo_scanout_count++;
		}
		gs->gs_release_fence = commit->gdc_release_fence;
		gfx_sync_hold_locked(gs->gs_release_fence);
		provider->gpi_scanout_count++;
	}
	gfx_sync_fence_signal_locked(commit->gdc_completion_fence);
	gfx_display_event_post_locked(provider,
	    GFX_DISPLAY_EVENT_COMMIT_COMPLETE, commit->gdc_id, 0, 0);
	gfx_display_commit_drop_refs_locked(commit);
	gfx_display_progress_locked();
	gfx_job_progress_locked();
	gfx_display_commit_release_locked(commit);
}

static boolean_t
gfx_display_commit_deps_satisfied_locked(gfx_display_commit_t *commit,
    boolean_t *errorp)
{
	uint32_t i;
	boolean_t all_sat = B_TRUE;

	*errorp = B_FALSE;
	for (i = 0; i < commit->gdc_dep_count; i++) {
		if (commit->gdc_deps[i]->gsy_error)
			*errorp = B_TRUE;
		if (!gfx_sync_entry_satisfied_locked(commit->gdc_deps[i],
		    commit->gdc_dep_points[i]))
			all_sat = B_FALSE;
	}
	return (all_sat);
}

static void
gfx_display_activate_locked(gfx_display_commit_t *commit)
{
	gfx_provider_inst_t *provider = commit->gdc_provider;
	int error;

	if (provider->gpi_withdrawn || !provider->gpi_display_powered ||
	    provider->gpi_display_owner == NULL ||
	    provider->gpi_display_owner_gen != commit->gdc_owner_gen) {
		gfx_display_commit_terminalize_locked(commit, B_TRUE);
		return;
	}
	commit->gdc_state = GFX_DISPLAY_STATE_ACTIVE;
	commit->gdc_provider_active = B_TRUE;
	error = provider->gpi_display_ops.gdo_commit(
	    provider->gpi_display_priv, (uint64_t)commit->gdc_id,
	    &commit->gdc_state_snapshot, commit->gdc_flags,
	    commit->gdc_delay_ns);
	if (error != 0) {
		commit->gdc_provider_active = B_FALSE;
		gfx_display_commit_terminalize_locked(commit, B_TRUE);
	}
}

static boolean_t gfx_display_progress_active;
static boolean_t gfx_display_progress_rerun;

static void
gfx_display_progress_locked(void)
{
	gfx_display_commit_t *commit;
	boolean_t all_sat;
	boolean_t any_err;
	boolean_t progressed;

	if (gfx_display_progress_active) {
		gfx_display_progress_rerun = B_TRUE;
		return;
	}
	gfx_display_progress_active = B_TRUE;
	do {
		gfx_display_progress_rerun = B_FALSE;
		progressed = B_FALSE;
		for (commit = list_head(&gfx_display_commits);
		    commit != NULL;
		    commit = list_next(&gfx_display_commits, commit)) {
			if (commit->gdc_state != GFX_DISPLAY_STATE_PENDING)
				continue;
			all_sat = gfx_display_commit_deps_satisfied_locked(
			    commit, &any_err);
			if (any_err) {
				gfx_display_commit_hold_locked(commit);
				gfx_display_commit_terminalize_locked(commit,
				    B_TRUE);
				gfx_display_commit_release_locked(commit);
				progressed = B_TRUE;
				break;
			}
			if (!all_sat)
				continue;
			gfx_display_commit_hold_locked(commit);
			gfx_display_activate_locked(commit);
			gfx_display_commit_release_locked(commit);
			progressed = B_TRUE;
			break;
		}
		if (gfx_display_progress_rerun)
			progressed = B_TRUE;
	} while (progressed);
	gfx_display_progress_active = B_FALSE;
}

static void
gfx_display_commits_terminalize_provider_locked(gfx_provider_inst_t *provider)
{
	gfx_display_commit_t *commit;
	boolean_t found;

	do {
		found = B_FALSE;
		for (commit = list_head(&gfx_display_commits);
		    commit != NULL;
		    commit = list_next(&gfx_display_commits, commit)) {
			if (commit->gdc_provider != provider)
				continue;
			if (commit->gdc_state != GFX_DISPLAY_STATE_PENDING &&
			    commit->gdc_state != GFX_DISPLAY_STATE_ACTIVE)
				continue;
			gfx_display_commit_hold_locked(commit);
			gfx_display_commit_terminalize_locked(commit, B_TRUE);
			gfx_display_commit_release_locked(commit);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static int
gfx_display_owner_acquire_locked(gfx_open_t *op, gfx_provider_inst_t *p,
    uint32_t flags, gfx_display_lease_t *lease)
{
	boolean_t revoked = B_FALSE;
	int error;

	if (lease != NULL &&
	    (lease->gdl_provider != p ||
	    lease->gdl_state != GFX_DISPLAY_LEASE_STATE_ACTIVE))
		return (EACCES);
	if (p->gpi_display_owner == op) {
		if (lease != NULL && p->gpi_display_owner_lease != lease) {
			if (p->gpi_display_owner_lease != NULL)
				gfx_display_lease_release_locked(
				    p->gpi_display_owner_lease);
			p->gpi_display_owner_lease = lease;
			gfx_display_lease_hold_locked(lease);
		}
		return (0);
	}
	if (p->gpi_display_owner != NULL) {
		if ((flags & (GFX_DISPLAY_OWNER_FLAG_REVOKE |
		    GFX_DISPLAY_OWNER_FLAG_LEASE)) == 0)
			return (EBUSY);
		error = gfx_display_scanout_release_locked(p, B_FALSE);
		if (error != 0)
			return (error);
		gfx_display_commits_terminalize_provider_locked(p);
		gfx_open_release_locked(p->gpi_display_owner);
		p->gpi_display_owner = NULL;
		if (p->gpi_display_owner_lease != NULL) {
			gfx_display_lease_release_locked(
			    p->gpi_display_owner_lease);
			p->gpi_display_owner_lease = NULL;
		}
		p->gpi_display_owner_gen++;
		revoked = B_TRUE;
	}
	p->gpi_display_owner = op;
	gfx_open_hold_locked(op);
	if (lease != NULL) {
		p->gpi_display_owner_lease = lease;
		gfx_display_lease_hold_locked(lease);
	}
	p->gpi_display_owner_gen++;
	gfx_display_event_post_locked(p, GFX_DISPLAY_EVENT_OWNER_CHANGED,
	    p->gpi_display_owner_gen, 1, revoked ? 1 : 0);
	gfx_job_progress_locked();
	return (0);
}

static void
gfx_display_owner_fill_locked(gfx_provider_inst_t *p, gfx_open_t *op,
    gfx_ioc_display_owner_t *ent)
{
	ent->gdo_generation = p->gpi_display_owner_gen;
	ent->gdo_present = p->gpi_display_owner != NULL;
	ent->gdo_caller_owner = p->gpi_display_owner == op;
	ent->gdo_powered = p->gpi_display_powered;
	ent->gdo_active_scanouts = p->gpi_scanout_count;
	ent->gdo_reset_count = p->gpi_display_reset_count;
	ent->gdo_lease_handle = 0;
	ent->gdo_lease_object_id = p->gpi_display_owner_lease != NULL ?
	    p->gpi_display_owner_lease->gdl_id : 0;
}

static int
gfx_ioc_display_topology(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_topology_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdt_size != sizeof (ent) ||
	    ent.gdt_version != GFX_DISPLAY_VERSION ||
	    ent.gdt_reserved0 != 0 || ent.gdt_reserved1[0] != 0 ||
	    ent.gdt_reserved1[1] != 0 || ent.gdt_reserved1[2] != 0 ||
	    ent.gdt_reserved1[3] != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdt_size = sizeof (ent);
	ent.gdt_version = GFX_DISPLAY_VERSION;
	ent.gdt_generation = (uint32_t)gfx_display_topology_gen;
	ent.gdt_connector_count = p->gpi_connector_count;
	ent.gdt_head_count = p->gpi_head_count;
	ent.gdt_plane_count = p->gpi_plane_count;
	ent.gdt_powered = p->gpi_display_powered;
	(void) memcpy(ent.gdt_connectors, p->gpi_connectors,
	    p->gpi_connector_count * sizeof (gfx_display_connector_desc_t));
	(void) memcpy(ent.gdt_heads, p->gpi_heads,
	    p->gpi_head_count * sizeof (gfx_display_head_desc_t));
	(void) memcpy(ent.gdt_planes, p->gpi_planes,
	    p->gpi_plane_count * sizeof (gfx_display_plane_desc_t));
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_display_owner_acquire(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_owner_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	gfx_display_lease_handle_t *lh = NULL;
	gfx_display_lease_t *lease = NULL;
	uint32_t lease_handle;
	boolean_t use_lease;
	boolean_t use_revoke;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdo_size != sizeof (ent) ||
	    ent.gdo_version != GFX_DISPLAY_OWNER_VERSION ||
	    (ent.gdo_flags & ~GFX_DISPLAY_OWNER_FLAGS_MASK) != 0 ||
	    ent.gdo_reserved[0] != 0 || ent.gdo_reserved[1] != 0 ||
	    ent.gdo_reserved[2] != 0 || ent.gdo_reserved[3] != 0)
		return (EINVAL);
	use_lease = (ent.gdo_flags & GFX_DISPLAY_OWNER_FLAG_LEASE) != 0;
	use_revoke = (ent.gdo_flags & GFX_DISPLAY_OWNER_FLAG_REVOKE) != 0;
	if (use_lease && use_revoke)
		return (EINVAL);
	lease_handle = ent.gdo_lease_handle;
	if (use_lease && lease_handle == 0)
		return (EINVAL);
	if (!use_lease && lease_handle != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	p = op->go_provider;
	if (use_lease) {
		lh = gfx_display_lease_handle_find_locked(op, lease_handle);
		if (lh == NULL) {
			mutex_exit(&gfx_lock);
			return (EBADF);
		}
		lease = lh->gdlh_lease;
		if (lease->gdl_provider != p) {
			mutex_exit(&gfx_lock);
			return (EINVAL);
		}
		if (lease->gdl_state != GFX_DISPLAY_LEASE_STATE_ACTIVE) {
			mutex_exit(&gfx_lock);
			return (EACCES);
		}
	}
	error = gfx_display_owner_acquire_locked(op, p, ent.gdo_flags,
	    lease);
	if (error == 0)
		gfx_display_owner_fill_locked(p, op, &ent);
	mutex_exit(&gfx_lock);
	if (error != 0)
		return (error);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_display_owner_release(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_owner_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdo_size != sizeof (ent) ||
	    ent.gdo_version != GFX_DISPLAY_OWNER_VERSION ||
	    ent.gdo_flags != 0 || ent.gdo_lease_handle != 0 ||
	    ent.gdo_reserved[0] != 0 || ent.gdo_reserved[1] != 0 ||
	    ent.gdo_reserved[2] != 0 || ent.gdo_reserved[3] != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_display_owner != op) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}
	error = gfx_display_scanout_release_locked(p, B_FALSE);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gfx_display_commits_terminalize_provider_locked(p);
	p->gpi_display_owner = NULL;
	if (p->gpi_display_owner_lease != NULL) {
		gfx_display_lease_release_locked(
		    p->gpi_display_owner_lease);
		p->gpi_display_owner_lease = NULL;
	}
	p->gpi_display_owner_gen++;
	gfx_display_event_post_locked(p,
	    GFX_DISPLAY_EVENT_OWNER_CHANGED, p->gpi_display_owner_gen, 0, 0);
	gfx_open_release_locked(op);
	gfx_job_progress_locked();
	gfx_display_owner_fill_locked(p, op, &ent);
	mutex_exit(&gfx_lock);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_display_owner_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_owner_t ent;
	gfx_open_t *op;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdo_size != sizeof (ent) ||
	    ent.gdo_version != GFX_DISPLAY_OWNER_VERSION ||
	    ent.gdo_flags != 0 || ent.gdo_lease_handle != 0 ||
	    ent.gdo_reserved[0] != 0 || ent.gdo_reserved[1] != 0 ||
	    ent.gdo_reserved[2] != 0 || ent.gdo_reserved[3] != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gfx_display_owner_fill_locked(op->go_provider, op, &ent);
	mutex_exit(&gfx_lock);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_display_lease_create(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_lease_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	gfx_display_lease_t *lease;
	gfx_display_lease_handle_t *h;
	uint32_t handle;
	uint32_t count;
	gfx_display_lease_handle_t *it;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GFX_DISPLAY_LEASE_VERSION ||
	    (ent.gdl_flags & ~GFX_DISPLAY_LEASE_FLAGS_MASK) != 0 ||
	    ent.gdl_reserved0 != 0 || ent.gdl_reserved1 != 0 ||
	    ent.gdl_reserved2 != 0)
		return (EINVAL);

	lease = kmem_zalloc(sizeof (*lease), KM_SLEEP);
	h = kmem_zalloc(sizeof (*h), KM_SLEEP);
	if (lease == NULL || h == NULL) {
		if (lease != NULL)
			kmem_free(lease, sizeof (*lease));
		if (h != NULL)
			kmem_free(h, sizeof (*h));
		return (ENOMEM);
	}
	list_link_init(&lease->gdl_link);
	list_link_init(&h->gdlh_link);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0)
		goto fail;
	p = op->go_provider;
	if (p->gpi_display_owner != op) {
		error = EACCES;
		goto fail;
	}
	count = 0;
	for (it = list_head(&op->go_display_lease_handles); it != NULL;
	    it = list_next(&op->go_display_lease_handles, it))
		count++;
	if (count >= GFX_DISPLAY_LEASE_MAX_PER_CLIENT ||
	    gfx_display_lease_count >= GFX_DISPLAY_LEASE_MAX_GLOBAL) {
		error = ENOSPC;
		goto fail;
	}
	if (gfx_display_lease_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail;
	}
	lease->gdl_id = gfx_next_display_lease_id++;
	if (gfx_next_display_lease_id == 0)
		gfx_next_display_lease_id = 1;
	lease->gdl_state = GFX_DISPLAY_LEASE_STATE_ACTIVE;
	lease->gdl_flags = ent.gdl_flags;
	lease->gdl_generation = 1;
	lease->gdl_provider = p;
	lease->gdl_creator = op;
	gfx_provider_hold_locked(p);
	gfx_open_hold_locked(op);
	list_insert_tail(&gfx_display_leases, lease);
	gfx_display_lease_count++;
	handle = gfx_display_lease_handle_add_locked(op, lease, h);
	ASSERT(handle != 0);
	h = NULL;
	ent.gdl_handle = handle;
	ent.gdl_object_id = lease->gdl_id;
	ent.gdl_state = lease->gdl_state;
	ent.gdl_generation = lease->gdl_generation;
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);
	error = ddi_copyout(&ent, (void *)arg, sizeof (ent), mode);
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (error == 0 ? 0 : EFAULT);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(lease, sizeof (*lease));
	if (h != NULL)
		kmem_free(h, sizeof (*h));
	return (error);
}

static int
gfx_ioc_display_lease_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_lease_t ent;
	gfx_open_t *op;
	gfx_display_lease_handle_t *h;
	gfx_display_lease_t *lease;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GFX_DISPLAY_LEASE_VERSION ||
	    ent.gdl_flags != 0 || ent.gdl_reserved0 != 0 ||
	    ent.gdl_reserved1 != 0 || ent.gdl_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	h = gfx_display_lease_handle_find_locked(op, ent.gdl_handle);
	if (h == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	lease = h->gdlh_lease;
	ent.gdl_object_id = lease->gdl_id;
	ent.gdl_state = lease->gdl_state;
	ent.gdl_generation = lease->gdl_generation;
	ent.gdl_flags = lease->gdl_flags;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_display_lease_revoke(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_lease_t ent;
	gfx_open_t *op;
	gfx_display_lease_handle_t *h;
	gfx_display_lease_t *lease;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GFX_DISPLAY_LEASE_VERSION ||
	    ent.gdl_flags != 0 || ent.gdl_reserved0 != 0 ||
	    ent.gdl_reserved1 != 0 || ent.gdl_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	h = gfx_display_lease_handle_find_locked(op, ent.gdl_handle);
	if (h == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	lease = h->gdlh_lease;
	if (lease->gdl_creator != op &&
	    lease->gdl_provider->gpi_display_owner != op) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}
	gfx_display_lease_revoke_locked(lease);
	ent.gdl_object_id = lease->gdl_id;
	ent.gdl_state = lease->gdl_state;
	ent.gdl_generation = lease->gdl_generation;
	ent.gdl_flags = lease->gdl_flags;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_display_lease_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_lease_t ent;
	gfx_open_t *op;
	gfx_display_lease_handle_t *h;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GFX_DISPLAY_LEASE_VERSION ||
	    ent.gdl_flags != 0 || ent.gdl_reserved0 != 0 ||
	    ent.gdl_reserved1 != 0 || ent.gdl_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	h = gfx_display_lease_handle_find_locked(op, ent.gdl_handle);
	if (h == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_display_lease_handle_remove_locked(h);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_display_commit(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_commit_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	gfx_display_commit_t *commit = NULL;
	gfx_display_handle_t *gdh = NULL;
	gfx_sync_t *cfence = NULL;
	gfx_sync_t *rfence = NULL;
	gfx_sync_handle_t *csh = NULL;
	gfx_sync_handle_t *rsh = NULL;
	gfx_display_state_t state;
	gfx_display_plane_state_t *ps;
	gfx_display_plane_desc_t *pd;
	gfx_display_head_desc_t *hd;
	gfx_bo_handle_t *gbh;
	gfx_bo_t *bo;
	gfx_memory_domain_entry_t *domain;
	gfx_sync_handle_t *dsh;
	gfx_sync_t *dep_syncs[GFX_DISPLAY_MAX_DEPS];
	uint64_t dep_points[GFX_DISPLAY_MAX_DEPS];
	uint32_t dep_count = 0;
	uint32_t i;
	uint32_t j;
	uint32_t handle;
	uint32_t cfence_handle = 0;
	uint32_t rfence_handle = 0;
	uint64_t end;
	uint32_t bpp;
	boolean_t validate_only;
	boolean_t blocking;
	boolean_t all_sat;
	boolean_t any_err;
	uint64_t us;
	clock_t deadline = 0;
	boolean_t infinite;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdc_size != sizeof (ent) ||
	    ent.gdc_version != GFX_DISPLAY_COMMIT_VERSION ||
	    (ent.gdc_flags & ~GFX_DISPLAY_COMMIT_FLAGS_MASK) != 0 ||
	    ent.gdc_plane_count == 0 ||
	    ent.gdc_plane_count > GFX_DISPLAY_MAX_PLANES ||
	    ent.gdc_dep_count > GFX_DISPLAY_MAX_DEPS ||
	    ent.gdc_reserved0 != 0 || ent.gdc_reserved2 != 0 ||
	    ent.gdc_reserved1[0] != 0 || ent.gdc_reserved1[1] != 0 ||
	    ent.gdc_reserved1[2] != 0 || ent.gdc_reserved1[3] != 0)
		return (EINVAL);
	validate_only = (ent.gdc_flags & GFX_DISPLAY_COMMIT_FLAG_VALIDATE) != 0;
	blocking = (ent.gdc_flags & GFX_DISPLAY_COMMIT_FLAG_BLOCKING) != 0;
	if (validate_only &&
	    (ent.gdc_flags & (GFX_DISPLAY_COMMIT_FLAG_BLOCKING |
	    GFX_DISPLAY_COMMIT_FLAG_TEST_MASK)) != 0)
		return (EINVAL);
	if (validate_only && ent.gdc_dep_count != 0)
		return (EINVAL);
	if ((ent.gdc_flags & GFX_DISPLAY_COMMIT_FLAG_TEST_STUCK) != 0 &&
	    (ent.gdc_flags & (GFX_DISPLAY_COMMIT_FLAG_TEST_DELAYED |
	    GFX_DISPLAY_COMMIT_FLAG_TEST_FAIL)) != 0)
		return (EINVAL);
	if ((ent.gdc_flags & GFX_DISPLAY_COMMIT_FLAG_TEST_DELAYED) != 0) {
		if (ent.gdc_delay_ns == 0 ||
		    ent.gdc_delay_ns > GFX_DISPLAY_DELAY_MAX_NS)
			return (EINVAL);
	} else if (ent.gdc_delay_ns != 0) {
		return (EINVAL);
	}
	if (!blocking && ent.gdc_timeout_ns != 0)
		return (EINVAL);

	if (!validate_only) {
		commit = kmem_zalloc(sizeof (*commit), KM_SLEEP);
		gdh = kmem_zalloc(sizeof (*gdh), KM_SLEEP);
		cfence = kmem_zalloc(sizeof (*cfence), KM_SLEEP);
		rfence = kmem_zalloc(sizeof (*rfence), KM_SLEEP);
		csh = kmem_zalloc(sizeof (*csh), KM_SLEEP);
		rsh = kmem_zalloc(sizeof (*rsh), KM_SLEEP);
		if (commit == NULL || gdh == NULL || cfence == NULL ||
		    rfence == NULL || csh == NULL || rsh == NULL) {
			if (commit != NULL)
				kmem_free(commit, sizeof (*commit));
			if (gdh != NULL)
				kmem_free(gdh, sizeof (*gdh));
			if (cfence != NULL)
				kmem_free(cfence, sizeof (*cfence));
			if (rfence != NULL)
				kmem_free(rfence, sizeof (*rfence));
			if (csh != NULL)
				kmem_free(csh, sizeof (*csh));
			if (rsh != NULL)
				kmem_free(rsh, sizeof (*rsh));
			return (ENOMEM);
		}
		list_link_init(&commit->gdc_link);
		list_link_init(&gdh->gdh_link);
		list_link_init(&cfence->gsy_link);
		list_link_init(&rfence->gsy_link);
		list_link_init(&csh->gsh_link);
		list_link_init(&rsh->gsh_link);
	}
	(void) memset(&state, 0, sizeof (state));
	state.gds_plane_count = ent.gdc_plane_count;
	if (commit != NULL)
		commit->gdc_plane_count = ent.gdc_plane_count;

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0)
		goto fail;
	p = op->go_provider;
	if (!p->gpi_display_powered) {
		error = EIO;
		goto fail;
	}
	if (p->gpi_display_owner != op) {
		error = EACCES;
		goto fail;
	}

	domain = gfx_default_memory_domain_locked(p);
	if (domain == NULL) {
		error = ENOTSUP;
		goto fail;
	}

	for (i = 0; i < ent.gdc_plane_count; i++) {
		ps = &ent.gdc_planes[i];
		if (ps->gdps_flags != 0 || ps->gdps_reserved0 != 0) {
			error = EINVAL;
			goto fail;
		}
		for (j = 0; j < i; j++) {
			if (ent.gdc_planes[j].gdps_plane_id ==
			    ps->gdps_plane_id) {
				error = EINVAL;
				goto fail;
			}
		}
		pd = NULL;
		for (j = 0; j < p->gpi_plane_count; j++) {
			if (p->gpi_planes[j].gdpd_id == ps->gdps_plane_id) {
				pd = &p->gpi_planes[j];
				break;
			}
		}
		if (pd == NULL) {
			error = ENOENT;
			goto fail;
		}
		hd = NULL;
		for (j = 0; j < p->gpi_head_count; j++) {
			if (p->gpi_heads[j].gdhd_id == ps->gdps_head_id) {
				hd = &p->gpi_heads[j];
				break;
			}
		}
		if (hd == NULL) {
			error = ENOENT;
			goto fail;
		}
		if (pd->gdpd_head_id != hd->gdhd_id) {
			error = EINVAL;
			goto fail;
		}
		if ((ps->gdps_format & GFX_FORMAT_MASK) == 0 ||
		    (ps->gdps_format & (ps->gdps_format - 1)) != 0 ||
		    (pd->gdpd_formats & ps->gdps_format) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		bpp = 4;
		if (ps->gdps_width == 0 || ps->gdps_height == 0 ||
		    ps->gdps_width > pd->gdpd_max_width ||
		    ps->gdps_width > hd->gdhd_max_width ||
		    ps->gdps_height > pd->gdpd_max_height ||
		    ps->gdps_height > hd->gdhd_max_height) {
			error = ENOSPC;
			goto fail;
		}
		if (ps->gdps_stride < (uint64_t)ps->gdps_width * bpp ||
		    (pd->gdpd_stride_align != 0 &&
		    (ps->gdps_stride & (pd->gdpd_stride_align - 1)) != 0)) {
			error = ENOSPC;
			goto fail;
		}
		if (ps->gdps_height > (UINT64_MAX - ps->gdps_offset) /
		    ps->gdps_stride) {
			error = ENOSPC;
			goto fail;
		}
		end = ps->gdps_offset +
		    (uint64_t)ps->gdps_height * ps->gdps_stride;
		gbh = gfx_bo_handle_find_locked(op, ps->gdps_bo_handle);
		if (gbh == NULL) {
			error = EBADF;
			goto fail;
		}
		if ((gbh->gbh_rights & GFX_EXPORT_RIGHT_READ) == 0) {
			error = EACCES;
			goto fail;
		}
		bo = gbh->gbh_bo;
		if (end > bo->gbo_size) {
			error = ENOSPC;
			goto fail;
		}
		if (!gfx_bo_domains_compatible(bo->gbo_domain, domain)) {
			error = ENOTSUP;
			goto fail;
		}
		state.gds_planes[i].gdsp_plane_id = ps->gdps_plane_id;
		state.gds_planes[i].gdsp_head_id = ps->gdps_head_id;
		state.gds_planes[i].gdsp_format = ps->gdps_format;
		state.gds_planes[i].gdsp_flags = ps->gdps_flags;
		state.gds_planes[i].gdsp_bo_id = bo->gbo_id;
		state.gds_planes[i].gdsp_width = ps->gdps_width;
		state.gds_planes[i].gdsp_height = ps->gdps_height;
		state.gds_planes[i].gdsp_stride = ps->gdps_stride;
		state.gds_planes[i].gdsp_offset = ps->gdps_offset;
		state.gds_planes[i].gdsp_bo_size = bo->gbo_size;
		state.gds_planes[i].gdsp_bo_kvaddr = bo->gbo_kvaddr;
		(void) strlcpy(state.gds_planes[i].gdsp_domain,
		    bo->gbo_domain->gmde_name,
		    sizeof (state.gds_planes[i].gdsp_domain));
		if (commit != NULL) {
			commit->gdc_bos[i] = bo;
			gfx_bo_hold_locked(bo);
		}
	}
	if (p->gpi_has_display_ops &&
	    p->gpi_display_ops.gdo_validate != NULL) {
		error = p->gpi_display_ops.gdo_validate(
		    p->gpi_display_priv, &state);
		if (error != 0)
			goto fail;
	}
	for (i = 0; i < ent.gdc_dep_count; i++) {
		dsh = gfx_sync_handle_find_locked(op,
		    ent.gdc_dep_handles[i]);
		if (dsh == NULL) {
			error = EBADF;
			goto fail;
		}
		if ((dsh->gsh_rights & GFX_EXPORT_RIGHT_WAIT) == 0) {
			error = EACCES;
			goto fail;
		}
		if (dsh->gsh_sync->gsy_kind != GFX_SYNC_KIND_TIMELINE &&
		    ent.gdc_dep_points[i] != 0) {
			error = EINVAL;
			goto fail;
		}
		dep_syncs[dep_count] = dsh->gsh_sync;
		dep_points[dep_count] = ent.gdc_dep_points[i];
		dep_count++;
	}
	if (validate_only) {
		mutex_exit(&gfx_lock);
		ent.gdc_handle = 0;
		ent.gdc_commit_id = 0;
		ent.gdc_state = GFX_DISPLAY_STATE_PENDING;
		ent.gdc_completion_fence_handle = 0;
		ent.gdc_completion_fence_id = 0;
		ent.gdc_release_fence_handle = 0;
		ent.gdc_release_fence_id = 0;
		if (ddi_copyout(&ent, (void *)arg, sizeof (ent),
		    mode) != 0)
			return (EFAULT);
		return (0);
	}
	if (blocking && dep_count > 0) {
		/*
		 * Blocking commit waits for input dependencies before
		 * accepting the transaction.  The open is kept alive across
		 * the wait by holding a reference.
		 */
		for (i = 0; i < dep_count; i++)
			gfx_sync_hold_locked(dep_syncs[i]);
		gfx_open_hold_locked(op);
		infinite = (ent.gdc_timeout_ns ==
		    GFX_SYNC_WAIT_INFINITE);
		if (!infinite && ent.gdc_timeout_ns != 0) {
			us = (ent.gdc_timeout_ns + 999ULL) / 1000ULL;
			if (us == 0)
				us = 1;
			if (us > (uint64_t)0x7fffffffULL)
				infinite = B_TRUE;
			else
				deadline = ddi_get_lbolt64() +
				    drv_usectohz((clock_t)us);
		}
		for (;;) {
			all_sat = B_TRUE;
			any_err = B_FALSE;
			for (i = 0; i < dep_count; i++) {
				if (dep_syncs[i]->gsy_error)
					any_err = B_TRUE;
				if (!gfx_sync_entry_satisfied_locked(
				    dep_syncs[i], dep_points[i]))
					all_sat = B_FALSE;
			}
			if (any_err) {
				error = EIO;
				break;
			}
			if (all_sat)
				break;
			if (ent.gdc_timeout_ns == 0) {
				error = ETIME;
				break;
			}
			if (infinite) {
				if (cv_wait_sig(&gfx_sync_cv, &gfx_lock) == 0) {
					error = EINTR;
					break;
				}
			} else {
				clock_t rv = cv_timedwait_sig(&gfx_sync_cv,
				    &gfx_lock, deadline);
				if (rv == 0) {
					error = EINTR;
					break;
				}
				if (rv == -1) {
					error = ETIME;
					break;
				}
			}
		}
		for (i = 0; i < dep_count; i++)
			gfx_sync_release_locked(dep_syncs[i]);
		gfx_open_release_locked(op);
		if (error != 0)
			goto fail;
		if (op->go_provider->gpi_withdrawn ||
		    !op->go_provider->gpi_display_powered ||
		    op->go_provider->gpi_display_owner != op) {
			error = op->go_provider->gpi_withdrawn ? ENXIO :
			    (op->go_provider->gpi_display_owner != op ?
			    EACCES : EIO);
			goto fail;
		}
	}

	if (gfx_display_commit_count >= GFX_DISPLAY_MAX_COMMITS_GLOBAL) {
		error = ENOSPC;
		goto fail;
	}
	{
		uint32_t count = 0;
		gfx_display_handle_t *it;

		for (it = list_head(&op->go_display_handles); it != NULL;
		    it = list_next(&op->go_display_handles, it))
			count++;
		if (count >= GFX_DISPLAY_MAX_COMMITS_PER_CLIENT) {
			error = ENOSPC;
			goto fail;
		}
	}
	if (gfx_display_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail;
	}
	for (i = 0; i < dep_count; i++) {
		commit->gdc_deps[i] = dep_syncs[i];
		commit->gdc_dep_points[i] = dep_points[i];
		commit->gdc_dep_count++;
		gfx_sync_hold_locked(dep_syncs[i]);
	}
	commit->gdc_id = gfx_next_display_commit_id++;
	if (gfx_next_display_commit_id == 0)
		gfx_next_display_commit_id = 1;
	commit->gdc_flags = ent.gdc_flags;
	commit->gdc_plane_count = ent.gdc_plane_count;
	commit->gdc_delay_ns = ent.gdc_delay_ns;
	commit->gdc_owner_gen = p->gpi_display_owner_gen;
	commit->gdc_state_snapshot = state;
	commit->gdc_provider = p;
	gfx_provider_hold_locked(p);
	commit->gdc_state = GFX_DISPLAY_STATE_PENDING;
	commit->gdc_refcount = 1;

	cfence->gsy_id = gfx_next_sync_id++;
	if (gfx_next_sync_id == 0)
		gfx_next_sync_id = 1;
	cfence->gsy_kind = GFX_SYNC_KIND_FENCE;
	cfence->gsy_provider = p;
	p->gpi_sync_count++;
	gfx_provider_hold_locked(p);
	cfence->gsy_refcount = 1;
	list_insert_tail(&gfx_syncs, cfence);
	rfence->gsy_id = gfx_next_sync_id++;
	if (gfx_next_sync_id == 0)
		gfx_next_sync_id = 1;
	rfence->gsy_kind = GFX_SYNC_KIND_FENCE;
	rfence->gsy_provider = p;
	p->gpi_sync_count++;
	gfx_provider_hold_locked(p);
	rfence->gsy_refcount = 1;
	list_insert_tail(&gfx_syncs, rfence);
	commit->gdc_completion_fence = cfence;
	commit->gdc_release_fence = rfence;
	cfence = NULL;
	rfence = NULL;

	cfence_handle = gfx_sync_handle_add_locked(op,
	    commit->gdc_completion_fence, GFX_EXPORT_FENCE_RIGHTS, csh);
	if (cfence_handle == 0) {
		error = EMFILE;
		goto fail;
	}
	rfence_handle = gfx_sync_handle_add_locked(op,
	    commit->gdc_release_fence, GFX_EXPORT_FENCE_RIGHTS, rsh);
	if (rfence_handle == 0) {
		gfx_sync_handle_remove_locked(csh);
		csh = NULL;
		error = EMFILE;
		goto fail;
	}
	handle = gfx_display_handle_alloc_locked(op);
	ASSERT(handle != 0);
	list_insert_tail(&gfx_display_commits, commit);
	gfx_display_commit_count++;
	gdh->gdh_commit = commit;
	gdh->gdh_open = op;
	gdh->gdh_handle = handle;
	list_insert_tail(&op->go_display_handles, gdh);
	commit->gdc_handle_count = 1;
	gfx_display_commit_hold_locked(commit);
	gdh = NULL;
	if (dep_count == 0) {
		gfx_display_activate_locked(commit);
	} else {
		gfx_display_progress_locked();
	}
	ent.gdc_handle = handle;
	ent.gdc_commit_id = commit->gdc_id;
	ent.gdc_state = commit->gdc_state;
	ent.gdc_completion_fence_handle = cfence_handle;
	ent.gdc_completion_fence_id =
	    commit->gdc_completion_fence->gsy_id;
	ent.gdc_release_fence_handle = rfence_handle;
	ent.gdc_release_fence_id = commit->gdc_release_fence->gsy_id;
	gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);
	error = ddi_copyout(&ent, (void *)arg, sizeof (ent), mode);
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	return (error == 0 ? 0 : EFAULT);

fail:
	if (commit != NULL) {
		if (commit->gdc_completion_fence != NULL) {
			gfx_sync_release_locked(
			    commit->gdc_completion_fence);
			commit->gdc_completion_fence = NULL;
		}
		if (commit->gdc_release_fence != NULL) {
			gfx_sync_release_locked(commit->gdc_release_fence);
			commit->gdc_release_fence = NULL;
		}
		gfx_display_commit_drop_refs_locked(commit);
		if (commit->gdc_provider != NULL)
			gfx_provider_release_locked(commit->gdc_provider);
		if (gdh != NULL)
			kmem_free(gdh, sizeof (*gdh));
		kmem_free(commit, sizeof (*commit));
	}
	if (cfence != NULL)
		kmem_free(cfence, sizeof (*cfence));
	if (rfence != NULL)
		kmem_free(rfence, sizeof (*rfence));
	if (csh != NULL)
		kmem_free(csh, sizeof (*csh));
	if (rsh != NULL)
		kmem_free(rsh, sizeof (*rsh));
	mutex_exit(&gfx_lock);
	return (error);
}
static int
gfx_ioc_display_commit_query(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_commit_query_t ent;
	gfx_open_t *op;
	gfx_display_handle_t *gdh;
	gfx_display_commit_t *commit;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdcq_size != sizeof (ent) ||
	    ent.gdcq_version != GFX_DISPLAY_COMMIT_VERSION ||
	    ent.gdcq_reserved0 != 0 || ent.gdcq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gdh = gfx_display_handle_find_locked(op, ent.gdcq_handle);
	if (gdh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	commit = gdh->gdh_commit;
	ent.gdcq_commit_id = commit->gdc_id;
	ent.gdcq_state = commit->gdc_state;
	ent.gdcq_flags = commit->gdc_flags;
	ent.gdcq_plane_count = commit->gdc_plane_count;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioc_display_commit_destroy(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_commit_destroy_t ent;
	gfx_open_t *op;
	gfx_display_handle_t *gdh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gcd_size != sizeof (ent) ||
	    ent.gcd_version != GFX_DISPLAY_COMMIT_VERSION ||
	    ent.gcd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gdh = gfx_display_handle_find_locked(op, ent.gcd_handle);
	if (gdh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	gfx_display_handle_remove_locked(gdh);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_display_set_power(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_power_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdw_size != sizeof (ent) ||
	    ent.gdw_version != GFX_DISPLAY_VERSION ||
	    (ent.gdw_on != GFX_DISPLAY_POWER_OFF &&
	    ent.gdw_on != GFX_DISPLAY_POWER_ON) ||
	    ent.gdw_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_display_owner != op) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}
	if (ent.gdw_on == GFX_DISPLAY_POWER_ON) {
		if (p->gpi_display_powered) {
			mutex_exit(&gfx_lock);
			return (0);
		}
		if (p->gpi_has_display_ops &&
		    p->gpi_display_ops.gdo_set_power != NULL &&
		    p->gpi_display_ops.gdo_set_power(
		    p->gpi_display_priv, 1) != 0) {
			mutex_exit(&gfx_lock);
			return (EIO);
		}
		p->gpi_display_powered = B_TRUE;
		gfx_display_event_post_locked(p, GFX_DISPLAY_EVENT_POWER,
		    p->gpi_display_owner_gen, 1, 0);
		mutex_exit(&gfx_lock);
		return (0);
	}
	if (!p->gpi_display_powered) {
		mutex_exit(&gfx_lock);
		return (0);
	}
	if (p->gpi_has_display_ops &&
	    p->gpi_display_ops.gdo_set_power != NULL &&
	    p->gpi_display_ops.gdo_set_power(
	    p->gpi_display_priv, 0) != 0) {
		mutex_exit(&gfx_lock);
		return (EIO);
	}
	error = gfx_display_scanout_release_locked(p, B_FALSE);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gfx_display_commits_terminalize_provider_locked(p);
	p->gpi_display_powered = B_FALSE;
	gfx_display_event_post_locked(p, GFX_DISPLAY_EVENT_POWER,
	    p->gpi_display_owner_gen, 0, 0);
	gfx_job_progress_locked();
	gfx_display_progress_locked();
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_display_reset(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_reset_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdr_size != sizeof (ent) ||
	    ent.gdr_version != GFX_DISPLAY_RESET_VERSION ||
	    (ent.gdr_flags & ~GFX_DISPLAY_RESET_FLAGS_MASK) != 0 ||
	    ent.gdr_reserved != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_display_owner != op) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}
	if ((ent.gdr_flags & GFX_DISPLAY_RESET_FLAG_TEST_FAIL) != 0) {
		mutex_exit(&gfx_lock);
		return (EIO);
	}
	if (p->gpi_has_display_ops &&
	    p->gpi_display_ops.gdo_reset != NULL &&
	    p->gpi_display_ops.gdo_reset(p->gpi_display_priv) != 0) {
		mutex_exit(&gfx_lock);
		return (EIO);
	}
	gfx_display_commits_terminalize_provider_locked(p);
	(void) gfx_display_scanout_release_locked(p, B_TRUE);
	p->gpi_display_reset_count++;
	gfx_display_event_post_locked(p, GFX_DISPLAY_EVENT_RESET,
	    p->gpi_display_reset_count, 0, 0);
	gfx_job_progress_locked();
	gfx_display_progress_locked();
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_display_disable(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_disable_t ent;
	gfx_open_t *op;
	gfx_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdd_size != sizeof (ent) ||
	    ent.gdd_version != GFX_DISPLAY_VERSION ||
	    ent.gdd_reserved0 != 0 || ent.gdd_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_display_owner != op) {
		mutex_exit(&gfx_lock);
		return (EACCES);
	}
	error = gfx_display_scanout_release_locked(p, B_FALSE);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	gfx_display_commits_terminalize_provider_locked(p);
	gfx_job_progress_locked();
	gfx_display_progress_locked();
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_display_event_read(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_display_event_read_t ent;
	gfx_open_t *op;
	gfx_display_event_t *ev;
	uint32_t i;
	uint32_t count;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.ger_size != sizeof (ent) ||
	    ent.ger_version != GFX_DISPLAY_EVENT_VERSION ||
	    ent.ger_count > GFX_DISPLAY_EVENT_READ_MAX ||
	    ent.ger_reserved0 != 0 || ent.ger_reserved1 != 0 ||
	    ent.ger_reserved2 != 0 || ent.ger_reserved3 != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	error = gfx_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	count = ent.ger_count;
	if (count > op->go_event_count)
		count = op->go_event_count;
	(void) memset(ent.ger_events, 0, sizeof (ent.ger_events));
	for (i = 0; i < count; i++) {
		ev = &op->go_display_events[op->go_event_head];
		ent.ger_events[i] = *ev;
		op->go_event_head = (op->go_event_head + 1) %
		    GFX_DISPLAY_EVENT_QUEUE_MAX;
		op->go_event_count--;
	}
	ent.ger_count = count;
	ent.ger_dropped = op->go_event_dropped;
	op->go_event_dropped = 0;
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

int
gfx_core_poll(dev_t dev, short events, int anyyet, short *reventsp,
    struct pollhead **phpp)
{
	gfx_open_t *op;
	short revents = 0;

	(void) events;
	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL) {
		mutex_exit(&gfx_lock);
		*reventsp = POLLERR;
		return (0);
	}
	if (op->go_provider != NULL &&
	    op->go_provider->gpi_role == GFX_PROVIDER_ROLE_DISPLAY) {
		if (op->go_event_count > 0)
			revents |= POLLIN;
		if (op->go_provider->gpi_withdrawn)
			revents |= POLLERR;
		if (revents == 0 && !anyyet)
			*phpp = &op->go_event_pollhead;
	}
	mutex_exit(&gfx_lock);
	*reventsp = revents;
	return (0);
}

static int
gfx_bo_mapping_validate(gfx_bo_handle_t *gbh, offset_t off, size_t len)
{
	gfx_bo_t *bo = gbh->gbh_bo;
	uint64_t bo_off;

	if (off < 0 || GFX_BO_MMAP_HANDLE(off) != gbh->gbh_handle ||
	    (gbh->gbh_rights & GFX_EXPORT_RIGHT_MAP) == 0 ||
	    (bo->gbo_domain->gmde_capabilities &
	    GFX_MEMORY_CAP_CPU_MAPPABLE) == 0)
		return (EACCES);
	bo_off = GFX_BO_MMAP_BO_OFFSET(off);
	if ((bo_off & (PAGESIZE - 1)) != 0 || len == 0 ||
	    (len & (PAGESIZE - 1)) != 0)
		return (EINVAL);
	if (bo_off > bo->gbo_size || len > bo->gbo_size - bo_off)
		return (EINVAL);
	if (len > bo->gbo_domain->gmde_segment_limit)
		return (ENOTSUP);
	return (0);
}

static int
gfx_bo_devmap_map(devmap_cookie_t dhp, dev_t dev, uint_t flags,
    offset_t off, size_t len, void **pvtp)
{
	gfx_bo_mapping_t *map;
	gfx_open_t *op;
	gfx_bo_handle_t *gbh;
	int error;

	if ((flags & MAP_SHARED) == 0)
		return (EINVAL);
	map = kmem_zalloc(sizeof (*map), KM_SLEEP);
	if (map == NULL)
		return (ENOMEM);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		kmem_free(map, sizeof (*map));
		return (ENXIO);
	}
	gbh = gfx_bo_handle_find_locked(op, GFX_BO_MMAP_HANDLE(off));
	if (gbh == NULL) {
		mutex_exit(&gfx_lock);
		kmem_free(map, sizeof (*map));
		return (EBADF);
	}
	error = gfx_bo_mapping_validate(gbh, off, len);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		kmem_free(map, sizeof (*map));
		return (error);
	}
	if ((gbh->gbh_bo->gbo_domain->gmde_failure_flags &
	    GFX_MEMORY_FAIL_MAP) != 0) {
		mutex_exit(&gfx_lock);
		kmem_free(map, sizeof (*map));
		return (ENOMEM);
	}
	map->gbm_bo = gbh->gbh_bo;
	map->gbm_dhp = dhp;
	map->gbm_off = off;
	map->gbm_len = len;
	map->gbm_bo_off = GFX_BO_MMAP_BO_OFFSET(off);
	map->gbm_bo->gbo_mapping_count++;
	gfx_bo_hold_locked(map->gbm_bo);
	mutex_exit(&gfx_lock);
	*pvtp = map;
	return (0);
}

static int
gfx_bo_devmap_access(devmap_cookie_t dhp, void *pvtp, offset_t off,
    size_t len, uint_t type, uint_t rw)
{
	gfx_bo_mapping_t *map = pvtp;
	offset_t delta;

	if (off < map->gbm_off || off > map->gbm_off + map->gbm_len)
		return (EINVAL);
	delta = off - map->gbm_off;
	if (len > map->gbm_len - delta)
		return (EINVAL);
	return (devmap_default_access(dhp, pvtp, off, len, type, rw));
}

static int
gfx_bo_devmap_dup(devmap_cookie_t dhp, void *pvtp,
    devmap_cookie_t new_dhp, void **new_pvtp)
{
	gfx_bo_mapping_t *old = pvtp;
	gfx_bo_mapping_t *map;

	(void) dhp;
	map = kmem_zalloc(sizeof (*map), KM_SLEEP);
	if (map == NULL)
		return (ENOMEM);
	*map = *old;
	map->gbm_dhp = new_dhp;
	mutex_enter(&gfx_lock);
	map->gbm_bo->gbo_mapping_count++;
	gfx_bo_hold_locked(map->gbm_bo);
	mutex_exit(&gfx_lock);
	*new_pvtp = map;
	return (0);
}

static void
gfx_bo_devmap_unmap(devmap_cookie_t dhp, void *pvtp, offset_t off,
    size_t len, devmap_cookie_t new_dhp1, void **new_pvtp1,
    devmap_cookie_t new_dhp2, void **new_pvtp2)
{
	gfx_bo_mapping_t *old = pvtp;
	gfx_bo_mapping_t *map1 = NULL;
	gfx_bo_mapping_t *map2 = NULL;
	offset_t end = off + len;
	offset_t delta;

	(void) dhp;
	if (new_dhp1 != NULL) {
		map1 = kmem_zalloc(sizeof (*map1), KM_SLEEP);
		*map1 = *old;
		map1->gbm_dhp = new_dhp1;
		map1->gbm_len = off - old->gbm_off;
	}
	if (new_dhp2 != NULL) {
		map2 = kmem_zalloc(sizeof (*map2), KM_SLEEP);
		*map2 = *old;
		map2->gbm_dhp = new_dhp2;
		map2->gbm_off = end;
		delta = end - old->gbm_off;
		map2->gbm_bo_off = old->gbm_bo_off + delta;
		map2->gbm_len = old->gbm_len - delta;
	}

	mutex_enter(&gfx_lock);
	if (map1 != NULL) {
		map1->gbm_bo->gbo_mapping_count++;
		gfx_bo_hold_locked(map1->gbm_bo);
	}
	if (map2 != NULL) {
		map2->gbm_bo->gbo_mapping_count++;
		gfx_bo_hold_locked(map2->gbm_bo);
	}
	if (old->gbm_bo->gbo_mapping_count > 0)
		old->gbm_bo->gbo_mapping_count--;
	gfx_bo_release_locked(old->gbm_bo);
	mutex_exit(&gfx_lock);

	if (new_pvtp1 != NULL)
		*new_pvtp1 = map1;
	if (new_pvtp2 != NULL)
		*new_pvtp2 = map2;
	kmem_free(old, sizeof (*old));
}

static struct devmap_callback_ctl gfx_bo_devmap_ops = {
	DEVMAP_OPS_REV,
	gfx_bo_devmap_map,
	gfx_bo_devmap_access,
	gfx_bo_devmap_dup,
	gfx_bo_devmap_unmap
};

int
gfx_core_devmap(dev_t dev, devmap_cookie_t dhp, offset_t off, size_t len,
    size_t *maplen, uint_t model)
{
	gfx_open_t *op;
	gfx_bo_handle_t *gbh;
	gfx_bo_t *bo;
	dev_info_t *dip;
	uint_t maxprot;
	int error;

	(void) model;
	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	gbh = gfx_bo_handle_find_locked(op, GFX_BO_MMAP_HANDLE(off));
	if (gbh == NULL) {
		mutex_exit(&gfx_lock);
		return (EBADF);
	}
	error = gfx_bo_mapping_validate(gbh, off, len);
	if (error != 0) {
		mutex_exit(&gfx_lock);
		return (error);
	}
	bo = gbh->gbh_bo;
	gfx_bo_hold_locked(bo);
	dip = gfx_dip;
	maxprot = PROT_READ | PROT_USER;
	if ((gbh->gbh_rights & GFX_EXPORT_RIGHT_WRITE) != 0)
		maxprot |= PROT_WRITE;
	mutex_exit(&gfx_lock);

	error = devmap_umem_setup(dhp, dip, &gfx_bo_devmap_ops, bo->gbo_cookie,
	    GFX_BO_MMAP_BO_OFFSET(off), len, maxprot, IOMEM_DATA_CACHED, NULL);
	mutex_enter(&gfx_lock);
	gfx_bo_release_locked(bo);
	mutex_exit(&gfx_lock);
	if (error == 0)
		*maplen = len;
	return (error);
}

static boolean_t
gfx_export_type_rights_valid(uint32_t type, uint32_t rights)
{
	switch (type) {
	case GFX_EXPORT_TYPE_BO:
		return (rights != 0 &&
		    (rights & ~GFX_EXPORT_BO_RIGHTS) == 0);
	case GFX_EXPORT_TYPE_FENCE:
		return (rights != 0 &&
		    (rights & ~GFX_EXPORT_FENCE_RIGHTS) == 0);
	case GFX_EXPORT_TYPE_LEASE:
		return (rights != 0 &&
		    (rights & ~GFX_EXPORT_LEASE_RIGHTS) == 0);
	case GFX_EXPORT_TYPE_DELEGATION:
		return (rights != 0 &&
		    (rights & ~GFX_EXPORT_DELEGATION_RIGHTS) == 0);
	}
	return (B_FALSE);
}

static void
gfx_export_release_locked(gfx_export_obj_t *obj)
{
	if (--obj->geo_refcount != 0)
		return;

	list_remove(&gfx_export_objects, obj);
	if (obj->geo_provider != NULL) {
		if (obj->geo_provider->gpi_export_count > 0)
			obj->geo_provider->gpi_export_count--;
		gfx_provider_release_locked(obj->geo_provider);
	}
	if (obj->geo_bo != NULL) {
		if (obj->geo_bo->gbo_export_count > 0)
			obj->geo_bo->gbo_export_count--;
		gfx_bo_release_locked(obj->geo_bo);
	}
	if (obj->geo_sync != NULL) {
		if (obj->geo_sync->gsy_export_count > 0)
			obj->geo_sync->gsy_export_count--;
		gfx_sync_release_locked(obj->geo_sync);
	}
	if (obj->geo_lease != NULL) {
		if (obj->geo_lease->gdl_export_count > 0)
			obj->geo_lease->gdl_export_count--;
		gfx_display_lease_release_locked(obj->geo_lease);
	}
	if (obj->geo_delegation != NULL) {
		if (obj->geo_delegation->gdlg_export_count > 0)
			obj->geo_delegation->gdlg_export_count--;
		gfx_delegation_release_locked(obj->geo_delegation);
	}
	kmem_free(obj, sizeof (*obj));
}

static int
gfx_export_vop_open(vnode_t **vpp, int flag, cred_t *credp,
    caller_context_t *ct)
{
	(void) vpp;
	(void) flag;
	(void) credp;
	(void) ct;
	return (0);
}

static int
gfx_export_vop_close(vnode_t *vp, int flag, int count, offset_t offset,
    cred_t *credp, caller_context_t *ct)
{
	(void) vp;
	(void) flag;
	(void) count;
	(void) offset;
	(void) credp;
	(void) ct;
	return (0);
}

static int
gfx_export_vop_inactive(vnode_t *vp, cred_t *credp, caller_context_t *ct)
{
	gfx_export_obj_t *obj = vp->v_data;

	(void) credp;
	(void) ct;
	if (obj != NULL) {
		mutex_enter(&gfx_lock);
		vp->v_data = NULL;
		gfx_export_release_locked(obj);
		mutex_exit(&gfx_lock);
	}
	vn_free(vp);
	return (0);
}

static int
gfx_export_vop_poll(vnode_t *vp, short events, int anyyet, short *reventsp,
    struct pollhead **phpp, caller_context_t *ct)
{
	gfx_export_obj_t *obj = vp->v_data;
	gfx_sync_t *s;
	short revents = 0;

	(void) ct;
	if (obj == NULL || obj->geo_type != GFX_EXPORT_TYPE_FENCE ||
	    obj->geo_sync == NULL)
		return (ENODEV);

	mutex_enter(&gfx_lock);
	s = obj->geo_sync;
	if (s->gsy_error) {
		if ((events & (POLLIN | POLLERR)) != 0)
			revents |= POLLERR;
	} else if (gfx_sync_terminal_locked(s)) {
		if ((events & POLLIN) != 0)
			revents |= POLLIN;
	}
	if (revents == 0 && !anyyet)
		*phpp = &s->gsy_pollhead;
	mutex_exit(&gfx_lock);
	*reventsp = revents;
	return (0);
}

static int
gfx_export_create_fd(gfx_provider_inst_t *provider, uint32_t type,
    uint32_t rights, gfx_bo_t *bo, gfx_sync_t *sync,
    gfx_display_lease_t *lease, gfx_accel_delegation_t *delegation,
    zoneid_t zoneid, gfx_ioc_export_t *out)
{
	gfx_export_obj_t *obj;
	vnode_t *vp;
	file_t *fp;
	int fd;
	int error;

	obj = kmem_zalloc(sizeof (*obj), KM_SLEEP);
	if (obj == NULL)
		return (ENOMEM);
	list_link_init(&obj->geo_link);
	obj->geo_type = type;
	obj->geo_rights = rights;
	obj->geo_provider = provider;
	obj->geo_bo = bo;
	obj->geo_sync = sync;
	obj->geo_lease = lease;
	obj->geo_delegation = delegation;
	obj->geo_zoneid = zoneid;
	obj->geo_refcount = 1;
	obj->geo_withdrawn = B_FALSE;

	vp = vn_alloc(KM_SLEEP);
	if (vp == NULL) {
		kmem_free(obj, sizeof (*obj));
		return (ENOMEM);
	}
	vn_reinit(vp);
	vn_setops(vp, gfx_export_vnodeops);
	vp->v_type = VCHR;
	vp->v_data = obj;
	obj->geo_vnode = vp;

	mutex_enter(&gfx_lock);
	if (gfx_dip == NULL || provider == NULL || provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		vn_free(vp);
		kmem_free(obj, sizeof (*obj));
		return (ENXIO);
	}
	obj->geo_id = gfx_next_export_id++;
	if (gfx_next_export_id == 0)
		gfx_next_export_id = 1;
	if (bo != NULL) {
		obj->geo_id = bo->gbo_id;
		bo->gbo_export_count++;
		gfx_bo_hold_locked(bo);
	}
	if (sync != NULL) {
		obj->geo_id = sync->gsy_id;
		sync->gsy_export_count++;
		gfx_sync_hold_locked(sync);
	}
	if (lease != NULL) {
		obj->geo_id = lease->gdl_id;
		lease->gdl_export_count++;
		gfx_display_lease_hold_locked(lease);
	}
	if (delegation != NULL) {
		obj->geo_id = delegation->gdlg_id;
		delegation->gdlg_export_count++;
		gfx_delegation_hold_locked(delegation);
	}
	list_insert_tail(&gfx_export_objects, obj);
	provider->gpi_export_count++;
	gfx_provider_hold_locked(provider);
	mutex_exit(&gfx_lock);

	error = falloc(vp, FREAD | FWRITE, &fp, &fd);
	if (error != 0) {
		mutex_enter(&gfx_lock);
		list_remove(&gfx_export_objects, obj);
		if (provider->gpi_export_count > 0)
			provider->gpi_export_count--;
		gfx_provider_release_locked(provider);
		if (bo != NULL) {
			if (bo->gbo_export_count > 0)
				bo->gbo_export_count--;
			gfx_bo_release_locked(bo);
		}
		if (sync != NULL) {
			if (sync->gsy_export_count > 0)
				sync->gsy_export_count--;
			gfx_sync_release_locked(sync);
		}
		if (lease != NULL) {
			if (lease->gdl_export_count > 0)
				lease->gdl_export_count--;
			gfx_display_lease_release_locked(lease);
		}
		if (delegation != NULL) {
			if (delegation->gdlg_export_count > 0)
				delegation->gdlg_export_count--;
			gfx_delegation_release_locked(delegation);
		}
		mutex_exit(&gfx_lock);
		vn_free(vp);
		kmem_free(obj, sizeof (*obj));
		return (error);
	}
	setf(fd, fp);
	mutex_exit(&fp->f_tlock);

	error = f_setfd_error(fd, FD_CLOEXEC);
	if (error != 0) {
		(void) closeandsetf(fd, NULL);
		return (error);
	}

	out->gie_fd = fd;
	out->gie_object_id = obj->geo_id;
	return (0);
}

static int
gfx_export_import_info(gfx_open_t *op, int fd, uint32_t req_type,
    uint32_t req_rights, gfx_ioc_import_t *out)
{
	gfx_export_obj_t *obj;
	gfx_bo_handle_t *gbh = NULL;
	gfx_sync_handle_t *gsh = NULL;
	gfx_display_lease_handle_t *glh = NULL;
	gfx_delegation_handle_t *gdh = NULL;
	file_t *fp;
	uint32_t rights;
	int error = 0;

	if ((fp = getf(fd)) == NULL)
		return (EBADF);
	if (fp->f_vnode == NULL ||
	    vn_getops(fp->f_vnode) != gfx_export_vnodeops) {
		releasef(fd);
		return (EBADF);
	}

	obj = fp->f_vnode->v_data;
	if (obj == NULL || obj->geo_withdrawn) {
		releasef(fd);
		return (ENXIO);
	}
	if (obj->geo_type == GFX_EXPORT_TYPE_BO) {
		gbh = kmem_zalloc(sizeof (*gbh), KM_SLEEP);
		if (gbh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&gbh->gbh_link);
	} else if (obj->geo_type == GFX_EXPORT_TYPE_FENCE &&
	    obj->geo_sync != NULL) {
		gsh = kmem_zalloc(sizeof (*gsh), KM_SLEEP);
		if (gsh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&gsh->gsh_link);
	} else if (obj->geo_type == GFX_EXPORT_TYPE_LEASE &&
	    obj->geo_lease != NULL) {
		glh = kmem_zalloc(sizeof (*glh), KM_SLEEP);
		if (glh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&glh->gdlh_link);
	} else if (obj->geo_type == GFX_EXPORT_TYPE_DELEGATION &&
	    obj->geo_delegation != NULL) {
		gdh = kmem_zalloc(sizeof (*gdh), KM_SLEEP);
		if (gdh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&gdh->gdlgh_link);
	}

	mutex_enter(&gfx_lock);
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn)
		error = ENXIO;
	else if (op->go_zoneid != obj->geo_zoneid)
		error = EACCES;
	else if (obj->geo_type == GFX_EXPORT_TYPE_LEASE &&
	    (op->go_provider->gpi_role != GFX_PROVIDER_ROLE_DISPLAY ||
	    obj->geo_lease == NULL))
		error = obj->geo_lease == NULL ? ENXIO : ENOTTY;
	else if (obj->geo_type == GFX_EXPORT_TYPE_LEASE &&
	    obj->geo_lease->gdl_provider != op->go_provider)
		error = EINVAL;
	else if (obj->geo_type == GFX_EXPORT_TYPE_DELEGATION &&
	    (op->go_provider->gpi_role != GFX_PROVIDER_ROLE_ACCEL ||
	    obj->geo_delegation == NULL))
		error = obj->geo_delegation == NULL ? ENXIO : ENOTTY;
	else if (obj->geo_type == GFX_EXPORT_TYPE_DELEGATION &&
	    obj->geo_delegation->gdlg_provider != op->go_provider)
		error = EINVAL;
	else if (req_type != 0 && req_type != obj->geo_type)
		error = EBADF;
	else if (req_rights != 0 &&
	    (obj->geo_rights & req_rights) != req_rights)
		error = EACCES;
	else if ((obj->geo_rights & GFX_EXPORT_RIGHT_IMPORT) == 0)
		error = EACCES;
	else if (obj->geo_type == GFX_EXPORT_TYPE_BO && obj->geo_bo == NULL)
		error = ENXIO;
	if (error == 0) {
		out->gii_type = obj->geo_type;
		out->gii_rights = obj->geo_rights;
		out->gii_object_id = obj->geo_id;
		out->gii_handle = 0;
		rights = req_rights != 0 ? req_rights : obj->geo_rights;
		if (obj->geo_type == GFX_EXPORT_TYPE_BO) {
			out->gii_handle = gfx_bo_handle_add_locked(op,
			    obj->geo_bo, rights, gbh);
			if (out->gii_handle == 0)
				error = EMFILE;
		} else if (gsh != NULL) {
			out->gii_handle = gfx_sync_handle_add_locked(op,
			    obj->geo_sync, rights, gsh);
			if (out->gii_handle == 0)
				error = EMFILE;
		} else if (glh != NULL) {
			out->gii_handle = gfx_display_lease_handle_add_locked(
			    op, obj->geo_lease, glh);
			if (out->gii_handle == 0)
				error = EMFILE;
		} else if (gdh != NULL) {
			out->gii_handle = gfx_delegation_handle_add_locked(
			    op, obj->geo_delegation, gdh);
			if (out->gii_handle == 0)
				error = EMFILE;
		}
	}
	mutex_exit(&gfx_lock);

	if (error != 0) {
		if (gbh != NULL)
			kmem_free(gbh, sizeof (*gbh));
		if (gsh != NULL)
			kmem_free(gsh, sizeof (*gsh));
		if (glh != NULL)
			kmem_free(glh, sizeof (*glh));
		if (gdh != NULL)
			kmem_free(gdh, sizeof (*gdh));
	}
	releasef(fd);
	return (error);
}

static gfx_open_t *
gfx_open_find_locked(minor_t dev_minor)
{
	minor_t node_minor = dev_minor & GFX_MINOR_NODE_MASK;
	uint32_t clone_id = (uint32_t)dev_minor >> GFX_CLONE_SHIFT;
	gfx_open_t *op;

	if (clone_id == 0)
		return (NULL);
	for (op = list_head(&gfx_opens); op != NULL;
	    op = list_next(&gfx_opens, op)) {
		if (op->go_clone_id == clone_id &&
		    op->go_node_minor == node_minor)
			return (op);
	}
	return (NULL);
}

static boolean_t
gfx_clone_id_in_use_locked(uint32_t clone_id)
{
	gfx_open_t *op;

	for (op = list_head(&gfx_opens); op != NULL;
	    op = list_next(&gfx_opens, op)) {
		if (op->go_clone_id == clone_id)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static uint32_t
gfx_alloc_clone_id_locked(void)
{
	uint32_t clone_id;
	uint32_t tries;

	if (gfx_open_count >= GFX_CLONE_ID_MAX)
		return (0);
	for (tries = 0; tries < GFX_CLONE_ID_MAX; tries++) {
		clone_id = gfx_next_clone_id++;
		if (clone_id == 0 || clone_id > GFX_CLONE_ID_MAX) {
			gfx_next_clone_id = 1;
			clone_id = gfx_next_clone_id++;
		}
		if (!gfx_clone_id_in_use_locked(clone_id))
			return (clone_id);
	}
	return (0);
}

int
gfx_core_attach(dev_info_t *dip)
{
	mutex_enter(&gfx_lock);
	if (gfx_dip != NULL) {
		mutex_exit(&gfx_lock);
		return (EBUSY);
	}
	gfx_dip = dip;
	mutex_exit(&gfx_lock);
	return (0);
}

int
gfx_core_detach(void)
{
	mutex_enter(&gfx_lock);
	if (!list_is_empty(&gfx_opens) ||
	    !list_is_empty(&gfx_export_objects) ||
	    !list_is_empty(&gfx_bos) ||
	    !list_is_empty(&gfx_syncs) ||
	    !list_is_empty(&gfx_vms) ||
	    !list_is_empty(&gfx_jobs) ||
	    !list_is_empty(&gfx_queues) ||
	    !list_is_empty(&gfx_display_commits) ||
	    !list_is_empty(&gfx_display_leases) ||
	    !list_is_empty(&gfx_delegations) ||
	    !list_is_empty(&gfx_memory_domains) ||
	    !list_is_empty(&gfx_display_providers) ||
	    !list_is_empty(&gfx_accel_providers)) {
		mutex_exit(&gfx_lock);
		return (EBUSY);
	}
	gfx_dip = NULL;
	mutex_exit(&gfx_lock);
	return (0);
}

int
gfx_core_getinfo(ddi_info_cmd_t cmd, void *arg, void **result)
{
	if (cmd == DDI_INFO_DEVT2DEVINFO) {
		*result = gfx_dip;
		return (DDI_SUCCESS);
	}
	if (cmd == DDI_INFO_DEVT2INSTANCE) {
		*result = (void *)0;
		return (DDI_SUCCESS);
	}
	return (DDI_FAILURE);
}

int
gfx_core_open(dev_t *devp, int flag, int otyp, cred_t *credp)
{
	gfx_provider_inst_t *p;
	gfx_open_t *op;
	minor_t raw_minor;
	minor_t node_minor;
	uint32_t clone_id;
	int error = 0;

	if (otyp != OTYP_CHR || (flag & FEXCL) != 0)
		return (EINVAL);

	raw_minor = getminor(*devp);
	node_minor = raw_minor & GFX_MINOR_NODE_MASK;
	if ((raw_minor & ~(minor_t)GFX_MINOR_NODE_MASK) != 0)
		return (ENXIO);

	op = kmem_zalloc(sizeof (*op), KM_SLEEP);
	if (op == NULL)
		return (ENOMEM);
	list_link_init(&op->go_link);
	list_create(&op->go_bo_handles, sizeof (gfx_bo_handle_t),
	    offsetof(gfx_bo_handle_t, gbh_link));
	list_create(&op->go_attachments, sizeof (gfx_bo_attachment_t),
	    offsetof(gfx_bo_attachment_t, gba_link));
	list_create(&op->go_sync_handles, sizeof (gfx_sync_handle_t),
	    offsetof(gfx_sync_handle_t, gsh_link));
	list_create(&op->go_vm_handles, sizeof (gfx_vm_handle_t),
	    offsetof(gfx_vm_handle_t, gvh_link));
	list_create(&op->go_job_handles, sizeof (gfx_job_handle_t),
	    offsetof(gfx_job_handle_t, gjh_link));
	list_create(&op->go_queue_handles, sizeof (gfx_queue_handle_t),
	    offsetof(gfx_queue_handle_t, gqh_link));
	list_create(&op->go_display_handles, sizeof (gfx_display_handle_t),
	    offsetof(gfx_display_handle_t, gdh_link));
	list_create(&op->go_display_lease_handles,
	    sizeof (gfx_display_lease_handle_t),
	    offsetof(gfx_display_lease_handle_t, gdlh_link));
	list_create(&op->go_delegation_handles,
	    sizeof (gfx_delegation_handle_t),
	    offsetof(gfx_delegation_handle_t, gdlgh_link));
	op->go_refcount = 1;
	op->go_closed = B_FALSE;

	mutex_enter(&gfx_lock);
	p = gfx_find_provider_by_minor_locked(node_minor);
	if (p == NULL) {
		error = ENXIO;
		goto fail;
	}
	clone_id = gfx_alloc_clone_id_locked();
	if (clone_id == 0) {
		error = EMFILE;
		goto fail;
	}
	op->go_provider = p;
	op->go_node_minor = node_minor;
	op->go_clone_id = clone_id;
	op->go_zoneid = crgetzoneid(credp);
	op->go_flags = flag;
	list_insert_tail(&gfx_opens, op);
	p->gpi_open_count++;
	gfx_provider_hold_locked(p);
	gfx_open_count++;
	*devp = makedevice(getmajor(*devp),
	    (minor_t)((clone_id << GFX_CLONE_SHIFT) | node_minor));
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	list_destroy(&op->go_bo_handles);
	list_destroy(&op->go_attachments);
	list_destroy(&op->go_sync_handles);
	list_destroy(&op->go_vm_handles);
	list_destroy(&op->go_job_handles);
	list_destroy(&op->go_queue_handles);
	list_destroy(&op->go_display_handles);
	list_destroy(&op->go_display_lease_handles);
	list_destroy(&op->go_delegation_handles);
	kmem_free(op, sizeof (*op));
	return (error);
}

int
gfx_core_close(dev_t dev, int flag, int otyp, cred_t *credp)
{
	gfx_open_t *op;

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op != NULL) {
		gfx_provider_inst_t *p = op->go_provider;

		list_remove(&gfx_opens, op);
		op->go_closed = B_TRUE;
		gfx_open_display_cleanup_locked(op);
		gfx_open_delegation_cleanup_locked(op);
		gfx_open_job_cleanup_locked(op);
		gfx_open_queue_cleanup_locked(op);
		gfx_open_vm_cleanup_locked(op);
		gfx_open_sync_cleanup_locked(op);
		gfx_open_bo_cleanup_locked(op);
		if (p != NULL) {
			if (p->gpi_open_count > 0)
				p->gpi_open_count--;
			gfx_provider_release_locked(p);
		}
		if (gfx_open_count > 0)
			gfx_open_count--;
		gfx_open_release_locked(op);
	}
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_ioc_export_common(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_export_t ent;
	gfx_provider_inst_t *provider;
	gfx_open_t *op;
	gfx_bo_handle_t *gbh;
	gfx_sync_handle_t *gsh;
	gfx_bo_t *bo = NULL;
	gfx_sync_t *sync = NULL;
	gfx_display_lease_t *lease = NULL;
	gfx_accel_delegation_t *delegation = NULL;
	gfx_display_lease_handle_t *lh;
	gfx_delegation_handle_t *dh;
	zoneid_t zoneid = 0;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gie_size != sizeof (ent) ||
	    ent.gie_version != GFX_EXPORT_VERSION ||
	    !gfx_export_type_rights_valid(ent.gie_type, ent.gie_rights))
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL) {
		error = ENXIO;
	} else if (ent.gie_type == GFX_EXPORT_TYPE_BO) {
		provider = op->go_provider;
		gbh = gfx_bo_handle_find_locked(op, ent.gie_handle);
		if (gbh == NULL) {
			error = EBADF;
		} else if ((gbh->gbh_rights & GFX_EXPORT_RIGHT_EXPORT) == 0 ||
		    (gbh->gbh_rights & ent.gie_rights) != ent.gie_rights) {
			error = EACCES;
		} else {
			bo = gbh->gbh_bo;
			gfx_bo_hold_locked(bo);
			error = 0;
		}
	} else if (ent.gie_type == GFX_EXPORT_TYPE_FENCE &&
	    ent.gie_handle != 0) {
		/*
		 * First-class fence export: the handle names a core-owned
		 * synchronization object.  A zero handle keeps the Gate A
		 * descriptor-only prototype path.
		 */
		provider = op->go_provider;
		gsh = gfx_sync_handle_find_locked(op, ent.gie_handle);
		if (gsh == NULL) {
			error = EBADF;
		} else if ((gsh->gsh_rights & GFX_EXPORT_RIGHT_EXPORT) == 0 ||
		    (gsh->gsh_rights & ent.gie_rights) != ent.gie_rights) {
			error = EACCES;
		} else {
			sync = gsh->gsh_sync;
			gfx_sync_hold_locked(sync);
			error = 0;
		}
	} else if (ent.gie_type == GFX_EXPORT_TYPE_LEASE &&
	    ent.gie_handle != 0) {
		provider = op->go_provider;
		if (provider->gpi_role != GFX_PROVIDER_ROLE_DISPLAY) {
			error = ENOTTY;
		} else {
			lh = gfx_display_lease_handle_find_locked(op,
			    ent.gie_handle);
			if (lh == NULL) {
				error = EBADF;
			} else {
				lease = lh->gdlh_lease;
				gfx_display_lease_hold_locked(lease);
				error = 0;
			}
		}
	} else if (ent.gie_type == GFX_EXPORT_TYPE_DELEGATION &&
	    ent.gie_handle != 0) {
		provider = op->go_provider;
		if (provider->gpi_role != GFX_PROVIDER_ROLE_ACCEL) {
			error = ENOTTY;
		} else {
			dh = gfx_delegation_handle_find_locked(op,
			    ent.gie_handle);
			if (dh == NULL) {
				error = EBADF;
			} else {
				delegation = dh->gdlgh_delegation;
				gfx_delegation_hold_locked(delegation);
				error = 0;
			}
		}
	} else if (ent.gie_handle != 0) {
		error = EINVAL;
	} else {
		provider = op->go_provider;
		error = 0;
	}
	if (error == 0 && op != NULL)
		zoneid = op->go_zoneid;
	mutex_exit(&gfx_lock);
	if (error != 0)
		return (error);

	error = gfx_export_create_fd(provider, ent.gie_type, ent.gie_rights,
	    bo, sync, lease, delegation, zoneid, &ent);
	if (bo != NULL) {
		mutex_enter(&gfx_lock);
		gfx_bo_release_locked(bo);
		mutex_exit(&gfx_lock);
	}
	if (sync != NULL) {
		mutex_enter(&gfx_lock);
		gfx_sync_release_locked(sync);
		mutex_exit(&gfx_lock);
	}
	if (lease != NULL) {
		mutex_enter(&gfx_lock);
		gfx_display_lease_release_locked(lease);
		mutex_exit(&gfx_lock);
	}
	if (delegation != NULL) {
		mutex_enter(&gfx_lock);
		gfx_delegation_release_locked(delegation);
		mutex_exit(&gfx_lock);
	}
	if (error != 0)
		return (error);

	ent.gie_size = sizeof (ent);
	ent.gie_version = GFX_EXPORT_VERSION;
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		(void) closeandsetf(ent.gie_fd, NULL);
		return (EFAULT);
	}
	return (0);
}

static int
gfx_ioc_import_common(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_import_t ent;
	gfx_open_t *op;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gii_size != sizeof (ent) ||
	    ent.gii_version != GFX_EXPORT_VERSION ||
	    (ent.gii_type != 0 && ent.gii_rights != 0 &&
	    !gfx_export_type_rights_valid(ent.gii_type, ent.gii_rights)))
		return (EINVAL);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op != NULL)
		gfx_open_hold_locked(op);
	mutex_exit(&gfx_lock);
	if (op == NULL)
		return (ENXIO);

	error = gfx_export_import_info(op, ent.gii_fd, ent.gii_type,
	    ent.gii_rights, &ent);
	mutex_enter(&gfx_lock);
	gfx_open_release_locked(op);
	mutex_exit(&gfx_lock);
	if (error != 0)
		return (error);

	ent.gii_size = sizeof (ent);
	ent.gii_version = GFX_EXPORT_VERSION;
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

int
gfx_core_ioctl(dev_t dev, int cmd, intptr_t arg, int mode, cred_t *cr,
    int *rvalp)
{
	gfx_ioc_query_t query;
	gfx_open_t *op;
	gfx_provider_inst_t *p;

	if (cmd == GFX_IOC_BO_CREATE)
		return (gfx_ioc_bo_create(dev, arg, mode));
	if (cmd == GFX_IOC_BO_QUERY)
		return (gfx_ioc_bo_query(dev, arg, mode));
	if (cmd == GFX_IOC_BO_DESTROY)
		return (gfx_ioc_bo_destroy(dev, arg, mode));
	if (cmd == GFX_IOC_BO_ATTACH)
		return (gfx_ioc_bo_attach(dev, arg, mode));
	if (cmd == GFX_IOC_BO_DETACH)
		return (gfx_ioc_bo_detach(dev, arg, mode));
	if (cmd == GFX_IOC_BO_ACCOUNTING)
		return (gfx_ioc_bo_accounting(dev, arg, mode));
	if (cmd == GFX_IOC_EXPORT)
		return (gfx_ioc_export_common(dev, arg, mode));
	if (cmd == GFX_IOC_IMPORT)
		return (gfx_ioc_import_common(dev, arg, mode));
	if (cmd == GFX_IOC_SYNC_CREATE)
		return (gfx_ioc_sync_create(dev, arg, mode));
	if (cmd == GFX_IOC_SYNC_SIGNAL)
		return (gfx_ioc_sync_signal(dev, arg, mode));
	if (cmd == GFX_IOC_SYNC_RESET)
		return (gfx_ioc_sync_reset(dev, arg, mode));
	if (cmd == GFX_IOC_SYNC_ERROR)
		return (gfx_ioc_sync_error(dev, arg, mode));
	if (cmd == GFX_IOC_SYNC_QUERY)
		return (gfx_ioc_sync_query(dev, arg, mode));
	if (cmd == GFX_IOC_SYNC_WAIT)
		return (gfx_ioc_sync_wait(dev, arg, mode));
	if (cmd == GFX_IOC_SYNC_DESTROY)
		return (gfx_ioc_sync_destroy(dev, arg, mode));
	if (cmd == GFX_IOC_VM_CREATE)
		return (gfx_ioc_vm_create(dev, arg, mode));
	if (cmd == GFX_IOC_VM_BIND)
		return (gfx_ioc_vm_bind(dev, arg, mode));
	if (cmd == GFX_IOC_VM_UNBIND)
		return (gfx_ioc_vm_unbind(dev, arg, mode));
	if (cmd == GFX_IOC_VM_QUERY)
		return (gfx_ioc_vm_query(dev, arg, mode));
	if (cmd == GFX_IOC_VM_DESTROY)
		return (gfx_ioc_vm_destroy(dev, arg, mode));
	if (cmd == GFX_IOC_JOB_SUBMIT)
		return (gfx_ioc_job_submit(dev, arg, mode));
	if (cmd == GFX_IOC_JOB_QUERY)
		return (gfx_ioc_job_query(dev, arg, mode));
	if (cmd == GFX_IOC_JOB_DESTROY)
		return (gfx_ioc_job_destroy(dev, arg, mode));
	if (cmd == GFX_IOC_ACCEL_RESET)
		return (gfx_ioc_accel_reset(dev, arg, mode));
	if (cmd == GFX_IOC_ENGINE_QUERY)
		return (gfx_ioc_engine_query(dev, arg, mode));
	if (cmd == GFX_IOC_QUEUE_CREATE)
		return (gfx_ioc_queue_create(dev, arg, mode));
	if (cmd == GFX_IOC_QUEUE_QUERY)
		return (gfx_ioc_queue_query(dev, arg, mode));
	if (cmd == GFX_IOC_QUEUE_DESTROY)
		return (gfx_ioc_queue_destroy(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_TOPOLOGY)
		return (gfx_ioc_display_topology(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_OWNER_ACQUIRE)
		return (gfx_ioc_display_owner_acquire(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_OWNER_RELEASE)
		return (gfx_ioc_display_owner_release(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_OWNER_QUERY)
		return (gfx_ioc_display_owner_query(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_COMMIT)
		return (gfx_ioc_display_commit(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_COMMIT_QUERY)
		return (gfx_ioc_display_commit_query(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_COMMIT_DESTROY)
		return (gfx_ioc_display_commit_destroy(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_SET_POWER)
		return (gfx_ioc_display_set_power(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_RESET)
		return (gfx_ioc_display_reset(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_DISABLE)
		return (gfx_ioc_display_disable(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_EVENT_READ)
		return (gfx_ioc_display_event_read(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_LEASE_CREATE)
		return (gfx_ioc_display_lease_create(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_LEASE_QUERY)
		return (gfx_ioc_display_lease_query(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_LEASE_REVOKE)
		return (gfx_ioc_display_lease_revoke(dev, arg, mode));
	if (cmd == GFX_IOC_DISPLAY_LEASE_DESTROY)
		return (gfx_ioc_display_lease_destroy(dev, arg, mode));
	if (cmd == GFX_IOC_ACCEL_DELEGATE_CREATE)
		return (gfx_ioc_accel_delegation_create(dev, arg, mode));
	if (cmd == GFX_IOC_ACCEL_DELEGATE_QUERY)
		return (gfx_ioc_accel_delegation_query(dev, arg, mode));
	if (cmd == GFX_IOC_ACCEL_DELEGATE_REVOKE)
		return (gfx_ioc_accel_delegation_revoke(dev, arg, mode));
	if (cmd == GFX_IOC_ACCEL_DELEGATE_DESTROY)
		return (gfx_ioc_accel_delegation_destroy(dev, arg, mode));
	if (cmd != GFX_IOC_QUERY && cmd != GFX_IOC_DISPLAY_QUERY &&
	    cmd != GFX_IOC_ACCEL_QUERY)
		return (ENOTTY);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	p = op->go_provider;
	if (cmd == GFX_IOC_DISPLAY_QUERY &&
	    p->gpi_role != GFX_PROVIDER_ROLE_DISPLAY) {
		mutex_exit(&gfx_lock);
		return (ENOTTY);
	}
	if (cmd == GFX_IOC_ACCEL_QUERY &&
	    p->gpi_role != GFX_PROVIDER_ROLE_ACCEL) {
		mutex_exit(&gfx_lock);
		return (ENOTTY);
	}
	query.giq_size = sizeof (query);
	query.giq_version = GFX_UAPI_VERSION;
	query.giq_capabilities = p->gpi_capabilities;
	query.giq_node_type = gfx_role_node_type(p->gpi_role);
	query.giq_node_capabilities = p->gpi_capabilities;
	query.giq_instance = p->gpi_instance;
	query.giq_memory_domains = gfx_memory_domain_count_locked(
	    gfx_role_memory_owner(p->gpi_role)) +
	    gfx_memory_domain_count_locked(GFX_MEMORY_OWNER_CORE);
	query.giq_reserved = 0;
	(void) strlcpy(query.giq_provider, p->gpi_name,
	    sizeof (query.giq_provider));
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&query, (void *)arg, sizeof (query), mode) != 0)
		return (EFAULT);
	return (0);
}
