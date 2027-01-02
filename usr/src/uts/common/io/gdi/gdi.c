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
#include <sys/vnode.h>
#include <sys/vfs.h>
#include <sys/vfs_opreg.h>
#include <sys/fcntl.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/time.h>
#include <sys/sdt.h>
#include <sys/kstat.h>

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
#define	GDI_MINOR_NODE_BITS	8
#define	GDI_MINOR_NODE_MASK	((1U << GDI_MINOR_NODE_BITS) - 1U)
#define	GDI_MINOR_ACCEL_BIT	(1U << (GDI_MINOR_NODE_BITS - 1U))
#define	GDI_MINOR_INSTANCE_MASK	(GDI_MINOR_ACCEL_BIT - 1U)
#define	GDI_MAX_INSTANCES	(GDI_MINOR_INSTANCE_MASK + 1U)
#define	GDI_CLONE_SHIFT		GDI_MINOR_NODE_BITS
#define	GDI_CLONE_ID_MAX	\
	((uint32_t)((1ULL << (NBITSMINOR - GDI_CLONE_SHIFT)) - 1ULL))
#define	GDI_INSTANCE_NONE	((uint32_t)-1)

#define	GDI_SDT1(n, a1) \
	DTRACE_PROBE1(gdi__##n, uintptr_t, (uintptr_t)(a1))
#define	GDI_SDT2(n, a1, a2) \
	DTRACE_PROBE2(gdi__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2))
#define	GDI_SDT3(n, a1, a2, a3) \
	DTRACE_PROBE3(gdi__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2), uintptr_t, (uintptr_t)(a3))
#define	GDI_SDT4(n, a1, a2, a3, a4) \
	DTRACE_PROBE4(gdi__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2), uintptr_t, (uintptr_t)(a3), \
	    uintptr_t, (uintptr_t)(a4))
#define	GDI_SDT5(n, a1, a2, a3, a4, a5) \
	DTRACE_PROBE5(gdi__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2), uintptr_t, (uintptr_t)(a3), \
	    uintptr_t, (uintptr_t)(a4), uintptr_t, (uintptr_t)(a5))

#include "gdi_impl.h"

static dev_info_t *gdi_dip;
static kmutex_t gdi_lock;
static list_t gdi_display_providers;
static list_t gdi_accel_providers;
static list_t gdi_memory_domains;
static list_t gdi_export_objects;
static list_t gdi_bos;
static list_t gdi_opens;
static list_t gdi_syncs;
static list_t gdi_vms;
static list_t gdi_jobs;
static list_t gdi_queues;
static list_t gdi_display_commits;
static list_t gdi_display_leases;
static list_t gdi_delegations;
static list_t gdi_audio_consumers;
static list_t gdi_audio_endpoints;
static kcondvar_t gdi_sync_cv;
static uint32_t gdi_next_clone_id = 1;
static uint32_t gdi_next_export_id = 1;
static uint32_t gdi_next_bo_id = 1;
static uint32_t gdi_next_attachment_id = 1;
static uint32_t gdi_next_sync_id = 1;
static uint32_t gdi_next_vm_id = 1;
static uint32_t gdi_next_vm_mapping_id = 1;
static uint32_t gdi_next_job_id = 1;
static uint32_t gdi_next_queue_id = 1;
static uint32_t gdi_next_display_commit_id = 1;
static uint32_t gdi_next_display_lease_id = 1;
static uint32_t gdi_next_delegation_id = 1;
static uint64_t gdi_next_audio_endpoint_id = 1;
static uint32_t gdi_display_commit_count;
static uint32_t gdi_display_lease_count;
static uint32_t gdi_delegation_count;
static uint64_t gdi_display_topology_gen = 1;
static uint64_t gdi_next_job_seq = 1;
static uint64_t gdi_sched_dispatch_seq;
static boolean_t gdi_scheduler_active;
static boolean_t gdi_scheduler_rerun;
static uint32_t gdi_sync_count;
static uint32_t gdi_vm_count;
static uint32_t gdi_job_count;
static uint32_t gdi_queue_count;
static uint64_t gdi_bo_bytes;
static uint32_t gdi_open_count;
static vnodeops_t *gdi_export_vnodeops;
static uint32_t gdi_next_domain_id = 1;
static uint64_t gdi_denial_count[GDI_DENY_MAX + 1];
static uint64_t gdi_display_events_dropped_total;
static uint64_t gdi_zone_accounting_dropped;
static kstat_t *gdi_core_kstat;

static gdi_zone_accounting_t gdi_zone_accounting[GDI_ZONE_ACCOUNTING_MAX];

#define	GDI_ZONE_DEFAULT_MAX_BYTES	(68ULL * 1024ULL * 1024ULL)
#define	GDI_ZONE_DEFAULT_DISPLAY_MAX_BYTES (68ULL * 1024ULL * 1024ULL)
#define	GDI_ZONE_DEFAULT_ACCEL_MAX_BYTES (8ULL * 1024ULL * 1024ULL)
#define	GDI_ZONE_DEFAULT_MAX_BOS	256U
#define	GDI_ZONE_DEFAULT_DISPLAY_MAX_BOS	128U
#define	GDI_ZONE_DEFAULT_ACCEL_MAX_BOS	128U
#define	GDI_ZONE_DEFAULT_MAX_DELEGATIONS	32U

typedef struct gdi_zone_policy {
	uint64_t	gzp_max_bytes;
	uint64_t	gzp_display_max_bytes;
	uint64_t	gzp_accel_max_bytes;
	uint32_t	gzp_max_bos;
	uint32_t	gzp_display_max_bos;
	uint32_t	gzp_accel_max_bos;
	uint32_t	gzp_max_delegations;
} gdi_zone_policy_t;

static gdi_zone_policy_t gdi_zone_policy = {
	GDI_ZONE_DEFAULT_MAX_BYTES,
	GDI_ZONE_DEFAULT_DISPLAY_MAX_BYTES,
	GDI_ZONE_DEFAULT_ACCEL_MAX_BYTES,
	GDI_ZONE_DEFAULT_MAX_BOS,
	GDI_ZONE_DEFAULT_DISPLAY_MAX_BOS,
	GDI_ZONE_DEFAULT_ACCEL_MAX_BOS,
	GDI_ZONE_DEFAULT_MAX_DELEGATIONS
};

typedef struct gdi_kstat_desc {
	const char	*gkd_name;
	uchar_t		gkd_type;
} gdi_kstat_desc_t;

static const gdi_kstat_desc_t gdi_core_kstat_desc[] = {
	{ "opens", KSTAT_DATA_UINT32 },
	{ "providers_display", KSTAT_DATA_UINT32 },
	{ "providers_accel", KSTAT_DATA_UINT32 },
	{ "memory_domains", KSTAT_DATA_UINT32 },
	{ "bos", KSTAT_DATA_UINT32 },
	{ "bo_bytes", KSTAT_DATA_UINT64 },
	{ "syncs", KSTAT_DATA_UINT32 },
	{ "vms", KSTAT_DATA_UINT32 },
	{ "jobs", KSTAT_DATA_UINT32 },
	{ "queues", KSTAT_DATA_UINT32 },
	{ "display_commits", KSTAT_DATA_UINT32 },
	{ "display_leases", KSTAT_DATA_UINT32 },
	{ "delegations", KSTAT_DATA_UINT32 },
	{ "display_events_dropped", KSTAT_DATA_UINT64 },
	{ "zone_accounting_dropped", KSTAT_DATA_UINT64 },
	{ "denied_bo", KSTAT_DATA_UINT64 },
	{ "denied_sync", KSTAT_DATA_UINT64 },
	{ "denied_vm", KSTAT_DATA_UINT64 },
	{ "denied_queue", KSTAT_DATA_UINT64 },
	{ "denied_job", KSTAT_DATA_UINT64 },
	{ "denied_lease", KSTAT_DATA_UINT64 },
	{ "denied_delegation", KSTAT_DATA_UINT64 },
	{ "denied_display_commit", KSTAT_DATA_UINT64 }
};

static const gdi_kstat_desc_t gdi_provider_kstat_desc[] = {
	{ "role", KSTAT_DATA_UINT32 },
	{ "instance", KSTAT_DATA_UINT32 },
	{ "state", KSTAT_DATA_UINT32 },
	{ "reason", KSTAT_DATA_UINT32 },
	{ "engine", KSTAT_DATA_UINT32 },
	{ "generation", KSTAT_DATA_UINT64 },
	{ "reset_count", KSTAT_DATA_UINT64 },
	{ "fault_count", KSTAT_DATA_UINT64 },
	{ "wedged_count", KSTAT_DATA_UINT64 },
	{ "recovered_count", KSTAT_DATA_UINT64 },
	{ "quarantined_bytes", KSTAT_DATA_UINT64 },
	{ "state_age_ns", KSTAT_DATA_UINT64 },
	{ "opens", KSTAT_DATA_UINT32 },
	{ "bos", KSTAT_DATA_UINT32 },
	{ "exports", KSTAT_DATA_UINT32 },
	{ "attachments", KSTAT_DATA_UINT32 },
	{ "syncs", KSTAT_DATA_UINT32 }
};

static const gdi_kstat_desc_t gdi_domain_kstat_desc[] = {
	{ "owner", KSTAT_DATA_UINT32 },
	{ "capabilities", KSTAT_DATA_UINT32 },
	{ "bytes", KSTAT_DATA_UINT64 },
	{ "bo_count", KSTAT_DATA_UINT32 },
	{ "attachment_count", KSTAT_DATA_UINT32 },
	{ "max_bytes", KSTAT_DATA_UINT64 },
	{ "segment_limit", KSTAT_DATA_UINT64 },
	{ "withdrawn", KSTAT_DATA_UINT32 }
};

int gdi_gfx_open(dev_t *, int, int, cred_t *);
int gdi_gfx_close(dev_t, int, int, cred_t *);
int gdi_gfx_ioctl(dev_t, int, intptr_t, int, cred_t *, int *);
int gdi_gfx_devmap(dev_t, devmap_cookie_t, offset_t, size_t, size_t *,
    uint_t);
int gdi_gfx_attach(dev_info_t *);
int gdi_gfx_detach(void);
int gdi_gfx_getinfo(ddi_info_cmd_t, void *, void **);
static int gdi_provider_register_common(gdi_provider_role_t, const void *,
    uint32_t, uint32_t, uint32_t, uint32_t, const char *, uint32_t,
    uint32_t, const gdi_engine_desc_t *, uint32_t,
    const gdi_accel_ops_t *, void *, const gdi_display_provider_t *);
static int gdi_provider_unregister_common(gdi_provider_role_t, const void *);
static int gdi_export_vop_open(vnode_t **, int, cred_t *, caller_context_t *);
static int gdi_export_vop_close(vnode_t *, int, int, offset_t, cred_t *,
    caller_context_t *);
static int gdi_export_vop_inactive(vnode_t *, cred_t *, caller_context_t *);
static int gdi_export_vop_poll(vnode_t *, short, int, short *,
    struct pollhead **, caller_context_t *);
static void gdi_open_release_locked(gdi_open_t *);
static void gdi_open_bo_cleanup_locked(gdi_open_t *);
static void gdi_open_sync_cleanup_locked(gdi_open_t *);
static void gdi_open_vm_cleanup_locked(gdi_open_t *);
static void gdi_open_job_cleanup_locked(gdi_open_t *);
static void gdi_open_queue_cleanup_locked(gdi_open_t *);
static void gdi_bo_hold_locked(gdi_bo_t *);
static void gdi_bo_release_locked(gdi_bo_t *);
static void gdi_sync_hold_locked(gdi_sync_t *);
static void gdi_sync_release_locked(gdi_sync_t *);
static void gdi_sync_notify_locked(gdi_sync_t *);
static void gdi_sync_error_locked(gdi_sync_t *);
static void gdi_sync_handle_remove_locked(gdi_sync_handle_t *);
static gdi_sync_handle_t *gdi_sync_handle_find_locked(gdi_open_t *, uint32_t);
static void gdi_vm_hold_locked(gdi_vm_t *);
static void gdi_vm_release_locked(gdi_vm_t *);
static void gdi_vm_provider_destroy_locked(gdi_vm_t *, boolean_t);
static void gdi_vm_handle_remove_locked(gdi_vm_handle_t *);
static gdi_vm_handle_t *gdi_vm_handle_find_locked(gdi_open_t *, uint32_t);
static void gdi_job_hold_locked(gdi_job_t *);
static void gdi_job_release_locked(gdi_job_t *);
static void gdi_job_terminalize_locked(gdi_job_t *, uint32_t);
static void gdi_job_progress_locked(void);
static void gdi_jobs_terminalize_provider_locked(gdi_provider_inst_t *);
static void gdi_job_handle_remove_locked(gdi_job_handle_t *);
static gdi_job_handle_t *gdi_job_handle_find_locked(gdi_open_t *, uint32_t);
static gdi_job_handle_t *gdi_job_handle_find_token_locked(gdi_open_t *,
    uint64_t);
static void gdi_queue_hold_locked(gdi_queue_t *);
static void gdi_queue_release_locked(gdi_queue_t *);
static void gdi_queue_handle_remove_locked(gdi_queue_handle_t *);
static void gdi_open_display_cleanup_locked(gdi_open_t *);
static void gdi_display_commit_hold_locked(gdi_display_commit_t *);
static void gdi_display_commit_release_locked(gdi_display_commit_t *);
static void gdi_display_commit_terminalize_locked(gdi_display_commit_t *,
    boolean_t);
static void gdi_display_commit_complete_locked(gdi_display_commit_t *,
    boolean_t);
static void gdi_display_progress_locked(void);
static void gdi_display_commits_terminalize_provider_locked(
    gdi_provider_inst_t *);
static void gdi_display_handle_remove_locked(gdi_display_handle_t *);
static gdi_display_handle_t *gdi_display_handle_find_locked(gdi_open_t *,
    uint32_t);
static void gdi_display_event_post_locked(gdi_provider_inst_t *, uint32_t,
    uint64_t, uint64_t, uint64_t);
static int gdi_display_audio_refresh_locked(gdi_provider_inst_t *, uint32_t);
static void gdi_display_audio_sync_provider_locked(gdi_provider_inst_t *);
static void gdi_display_audio_remove_provider_locked(gdi_provider_inst_t *);
static void gdi_display_event_pollwake_locked(gdi_provider_inst_t *);
static int gdi_display_scanout_release_locked(gdi_provider_inst_t *,
    boolean_t);
static int gdi_ioc_display_topology(dev_t, intptr_t, int);
static int gdi_ioc_display_modes(dev_t, intptr_t, int);
static int gdi_ioc_display_audio(dev_t, intptr_t, int);
static int gdi_ioc_display_stats(dev_t, intptr_t, int);
static int gdi_ioc_role_power(dev_t, intptr_t, int, cred_t *, boolean_t);
static int gdi_ioc_display_owner_acquire(dev_t, intptr_t, int);
static int gdi_ioc_display_owner_release(dev_t, intptr_t, int);
static int gdi_ioc_display_owner_query(dev_t, intptr_t, int);
static int gdi_ioc_display_commit(dev_t, intptr_t, int);
static int gdi_ioc_display_commit_query(dev_t, intptr_t, int);
static int gdi_ioc_display_commit_destroy(dev_t, intptr_t, int);
static int gdi_ioc_display_set_power(dev_t, intptr_t, int);
static int gdi_ioc_display_reset(dev_t, intptr_t, int);
static int gdi_ioc_display_disable(dev_t, intptr_t, int);
static int gdi_ioc_display_event_read(dev_t, intptr_t, int);
static void gdi_display_lease_hold_locked(gdi_display_lease_t *);
static void gdi_display_lease_release_locked(gdi_display_lease_t *);
static void gdi_display_lease_revoke_locked(gdi_display_lease_t *);
static void gdi_display_lease_handle_remove_locked(
    gdi_display_lease_handle_t *);
static gdi_display_lease_handle_t *gdi_display_lease_handle_find_locked(
    gdi_open_t *, uint32_t);
static void gdi_display_leases_revoke_open_locked(gdi_open_t *);
static void gdi_display_leases_revoke_provider_locked(
    gdi_provider_inst_t *);
static int gdi_ioc_display_lease_create(dev_t, intptr_t, int);
static int gdi_ioc_display_lease_query(dev_t, intptr_t, int);
static int gdi_ioc_display_lease_revoke(dev_t, intptr_t, int);
static int gdi_ioc_display_lease_destroy(dev_t, intptr_t, int);
static void gdi_delegation_hold_locked(gdi_accel_delegation_t *);
static void gdi_delegation_release_locked(gdi_accel_delegation_t *);
static void gdi_delegation_revoke_locked(gdi_accel_delegation_t *);
static void gdi_delegation_handle_remove_locked(gdi_delegation_handle_t *);
static gdi_delegation_handle_t *gdi_delegation_handle_find_locked(
    gdi_open_t *, uint32_t);
static uint32_t gdi_delegation_handle_alloc_locked(gdi_open_t *);
static uint32_t gdi_delegation_handle_add_locked(gdi_open_t *,
    gdi_accel_delegation_t *, gdi_delegation_handle_t *, uint32_t);
static boolean_t gdi_open_has_delegation_locked(gdi_open_t *,
    gdi_provider_inst_t *, uint32_t);
static void gdi_delegations_revoke_open_locked(gdi_open_t *);
static void gdi_delegations_revoke_provider_locked(gdi_provider_inst_t *);
static void gdi_open_delegation_cleanup_locked(gdi_open_t *);
static int gdi_ioc_accel_delegation_create(dev_t, intptr_t, int, cred_t *);
static int gdi_ioc_accel_delegation_query(dev_t, intptr_t, int);
static int gdi_ioc_accel_delegation_revoke(dev_t, intptr_t, int);
static int gdi_ioc_accel_delegation_destroy(dev_t, intptr_t, int);
static gdi_queue_handle_t *gdi_queue_handle_find_locked(gdi_open_t *,
    uint32_t);
static gdi_engine_desc_t *gdi_provider_engine_locked(gdi_provider_inst_t *,
    uint32_t);
static void gdi_scheduler_dispatch_locked(void);
static int gdi_ioc_engine_query(dev_t, intptr_t, int);
static int gdi_ioc_queue_create(dev_t, intptr_t, int);
static int gdi_ioc_queue_query(dev_t, intptr_t, int);
static int gdi_ioc_queue_destroy(dev_t, intptr_t, int);
static int gdi_ioc_vm_create(dev_t, intptr_t, int);
static int gdi_ioc_vm_bind(dev_t, intptr_t, int);
static int gdi_ioc_vm_unbind(dev_t, intptr_t, int);
static int gdi_ioc_vm_query(dev_t, intptr_t, int);
static int gdi_ioc_vm_destroy(dev_t, intptr_t, int);
static int gdi_ioc_job_submit(dev_t, intptr_t, int, cred_t *);
static int gdi_ioc_job_query(dev_t, intptr_t, int);
static int gdi_ioc_job_destroy(dev_t, intptr_t, int);
static int gdi_ioc_accel_reset(dev_t, intptr_t, int);
static int gdi_ioc_sync_create(dev_t, intptr_t, int);
static int gdi_ioc_sync_signal(dev_t, intptr_t, int);
static int gdi_ioc_sync_reset(dev_t, intptr_t, int);
static int gdi_ioc_sync_error(dev_t, intptr_t, int);
static int gdi_ioc_sync_query(dev_t, intptr_t, int);
static int gdi_ioc_sync_wait(dev_t, intptr_t, int);
static int gdi_ioc_sync_destroy(dev_t, intptr_t, int);
static int gdi_ioc_bo_create(dev_t, intptr_t, int);
static int gdi_ioc_bo_query(dev_t, intptr_t, int);
static int gdi_ioc_bo_destroy(dev_t, intptr_t, int);
static int gdi_ioc_bo_attach(dev_t, intptr_t, int);
static int gdi_ioc_bo_detach(dev_t, intptr_t, int);
static int gdi_ioc_bo_accounting(dev_t, intptr_t, int);
static gdi_open_t *gdi_open_find_locked(minor_t);
static boolean_t gdi_export_type_rights_valid(uint32_t, uint32_t);

static const fs_operation_def_t gdi_export_vnodeops_table[] = {
	{ VOPNAME_OPEN, (fs_generic_func_p)gdi_export_vop_open },
	{ VOPNAME_CLOSE, (fs_generic_func_p)gdi_export_vop_close },
	{ VOPNAME_INACTIVE, (fs_generic_func_p)gdi_export_vop_inactive },
	{ VOPNAME_POLL, (fs_generic_func_p)gdi_export_vop_poll },
	{ NULL, NULL }
};

static struct modlmisc gdi_modlmisc = {
	&mod_miscops, "experimental gfx core interfaces"
};

static struct modlinkage modlinkage = {
	MODREV_1, { &gdi_modlmisc, NULL }
};

static int gdi_core_kstat_update(kstat_t *, int);
static void gdi_kstat_init_named(kstat_t *, const gdi_kstat_desc_t *,
    uint32_t);

int
_init(void)
{
	int error;

	mutex_init(&gdi_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&gdi_display_providers, sizeof (gdi_provider_inst_t),
	    offsetof(gdi_provider_inst_t, gpi_link));
	list_create(&gdi_accel_providers, sizeof (gdi_provider_inst_t),
	    offsetof(gdi_provider_inst_t, gpi_link));
	list_create(&gdi_memory_domains, sizeof (gdi_memory_domain_entry_t),
	    offsetof(gdi_memory_domain_entry_t, gmde_link));
	list_create(&gdi_export_objects, sizeof (gdi_export_obj_t),
	    offsetof(gdi_export_obj_t, geo_link));
	list_create(&gdi_bos, sizeof (gdi_bo_t), offsetof(gdi_bo_t, gbo_link));
	list_create(&gdi_opens, sizeof (gdi_open_t),
	    offsetof(gdi_open_t, go_link));
	list_create(&gdi_syncs, sizeof (gdi_sync_t),
	    offsetof(gdi_sync_t, gsy_link));
	list_create(&gdi_vms, sizeof (gdi_vm_t), offsetof(gdi_vm_t, gvm_link));
	list_create(&gdi_jobs, sizeof (gdi_job_t),
	    offsetof(gdi_job_t, gjb_link));
	list_create(&gdi_queues, sizeof (gdi_queue_t),
	    offsetof(gdi_queue_t, gqu_link));
	list_create(&gdi_display_commits, sizeof (gdi_display_commit_t),
	    offsetof(gdi_display_commit_t, gdc_link));
	list_create(&gdi_display_leases, sizeof (gdi_display_lease_t),
	    offsetof(gdi_display_lease_t, gdl_link));
	list_create(&gdi_delegations, sizeof (gdi_accel_delegation_t),
	    offsetof(gdi_accel_delegation_t, gdlg_link));
	list_create(&gdi_audio_consumers, sizeof (gdi_audio_consumer_inst_t),
	    offsetof(gdi_audio_consumer_inst_t, gaci_link));
	list_create(&gdi_audio_endpoints, sizeof (gdi_audio_endpoint_inst_t),
	    offsetof(gdi_audio_endpoint_inst_t, gaei_link));
	cv_init(&gdi_sync_cv, NULL, CV_DEFAULT, NULL);

	error = vn_make_ops("gdi_export", gdi_export_vnodeops_table,
	    &gdi_export_vnodeops);
	if (error != 0) {
		cv_destroy(&gdi_sync_cv);
		list_destroy(&gdi_delegations);
		list_destroy(&gdi_audio_endpoints);
		list_destroy(&gdi_audio_consumers);
		list_destroy(&gdi_display_leases);
		list_destroy(&gdi_display_commits);
		list_destroy(&gdi_queues);
		list_destroy(&gdi_jobs);
		list_destroy(&gdi_vms);
		list_destroy(&gdi_syncs);
		list_destroy(&gdi_opens);
		list_destroy(&gdi_bos);
		list_destroy(&gdi_export_objects);
		list_destroy(&gdi_memory_domains);
		list_destroy(&gdi_accel_providers);
		list_destroy(&gdi_display_providers);
		mutex_destroy(&gdi_lock);
		return (error);
	}

	gdi_core_kstat = kstat_create("gdi", 0, "core", "gfx",
	    KSTAT_TYPE_NAMED,
	    sizeof (gdi_core_kstat_desc) /
	    sizeof (gdi_core_kstat_desc[0]), 0);
	if (gdi_core_kstat != NULL) {
		gdi_core_kstat->ks_update = gdi_core_kstat_update;
		gdi_core_kstat->ks_lock = &gdi_lock;
		gdi_kstat_init_named(gdi_core_kstat, gdi_core_kstat_desc,
		    sizeof (gdi_core_kstat_desc) /
		    sizeof (gdi_core_kstat_desc[0]));
		kstat_install(gdi_core_kstat);
	} else {
		cmn_err(CE_WARN, "gdi: core kstat create failed");
	}

	error = mod_install(&modlinkage);
	if (error != 0) {
		if (gdi_core_kstat != NULL) {
			kstat_delete(gdi_core_kstat);
			gdi_core_kstat = NULL;
		}
		vn_freevnodeops(gdi_export_vnodeops);
		cv_destroy(&gdi_sync_cv);
		list_destroy(&gdi_delegations);
		list_destroy(&gdi_audio_endpoints);
		list_destroy(&gdi_audio_consumers);
		list_destroy(&gdi_display_leases);
		list_destroy(&gdi_display_commits);
		list_destroy(&gdi_queues);
		list_destroy(&gdi_jobs);
		list_destroy(&gdi_vms);
		list_destroy(&gdi_syncs);
		list_destroy(&gdi_opens);
		list_destroy(&gdi_bos);
		list_destroy(&gdi_export_objects);
		list_destroy(&gdi_memory_domains);
		list_destroy(&gdi_accel_providers);
		list_destroy(&gdi_display_providers);
		mutex_destroy(&gdi_lock);
	}
	return (error);
}

int
_fini(void)
{
	int error;

	mutex_enter(&gdi_lock);
	if (gdi_dip != NULL ||
	    !list_is_empty(&gdi_opens) ||
	    !list_is_empty(&gdi_export_objects) ||
	    !list_is_empty(&gdi_bos) ||
	    !list_is_empty(&gdi_syncs) ||
	    !list_is_empty(&gdi_vms) ||
	    !list_is_empty(&gdi_jobs) ||
	    !list_is_empty(&gdi_queues) ||
	    !list_is_empty(&gdi_display_commits) ||
	    !list_is_empty(&gdi_display_leases) ||
	    !list_is_empty(&gdi_delegations) ||
	    !list_is_empty(&gdi_audio_consumers) ||
	    !list_is_empty(&gdi_audio_endpoints) ||
	    !list_is_empty(&gdi_memory_domains) ||
	    !list_is_empty(&gdi_display_providers) ||
	    !list_is_empty(&gdi_accel_providers)) {
		mutex_exit(&gdi_lock);
		return (EBUSY);
	}
	mutex_exit(&gdi_lock);

	error = mod_remove(&modlinkage);
	if (error == 0) {
		if (gdi_core_kstat != NULL) {
			kstat_delete(gdi_core_kstat);
			gdi_core_kstat = NULL;
		}
		vn_freevnodeops(gdi_export_vnodeops);
		cv_destroy(&gdi_sync_cv);
		list_destroy(&gdi_delegations);
		list_destroy(&gdi_audio_endpoints);
		list_destroy(&gdi_audio_consumers);
		list_destroy(&gdi_display_leases);
		list_destroy(&gdi_display_commits);
		list_destroy(&gdi_queues);
		list_destroy(&gdi_jobs);
		list_destroy(&gdi_vms);
		list_destroy(&gdi_syncs);
		list_destroy(&gdi_opens);
		list_destroy(&gdi_bos);
		list_destroy(&gdi_export_objects);
		list_destroy(&gdi_memory_domains);
		list_destroy(&gdi_accel_providers);
		list_destroy(&gdi_display_providers);
		mutex_destroy(&gdi_lock);
	}
	return (error);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}

static gdi_zone_accounting_t *
gdi_zone_accounting_find_locked(zoneid_t zoneid)
{
	uint32_t i;

	for (i = 0; i < GDI_ZONE_ACCOUNTING_MAX; i++) {
		if (gdi_zone_accounting[i].gza_used &&
		    gdi_zone_accounting[i].gza_zoneid == zoneid)
			return (&gdi_zone_accounting[i]);
	}
	return (NULL);
}

static gdi_zone_accounting_t *
gdi_zone_accounting_ensure_locked(zoneid_t zoneid)
{
	gdi_zone_accounting_t *rec;
	uint32_t i;

	rec = gdi_zone_accounting_find_locked(zoneid);
	if (rec != NULL)
		return (rec);
	for (i = 0; i < GDI_ZONE_ACCOUNTING_MAX; i++) {
		if (!gdi_zone_accounting[i].gza_used) {
			rec = &gdi_zone_accounting[i];
			(void) memset(rec, 0, sizeof (*rec));
			rec->gza_zoneid = zoneid;
			rec->gza_used = B_TRUE;
			return (rec);
		}
	}
	gdi_zone_accounting_dropped++;
	return (NULL);
}

static void
gdi_zone_accounting_maybe_release_locked(gdi_zone_accounting_t *rec)
{
	if (rec == NULL)
		return;
	if (rec->gza_bo_bytes == 0 && rec->gza_bo_count == 0 &&
	    rec->gza_display_bo_bytes == 0 &&
	    rec->gza_display_bo_count == 0 &&
	    rec->gza_accel_bo_bytes == 0 &&
	    rec->gza_accel_bo_count == 0 &&
	    rec->gza_delegation_count == 0 &&
	    rec->gza_denied_bo == 0 &&
	    rec->gza_denied_delegation == 0)
		rec->gza_used = B_FALSE;
}

static void
gdi_zone_accounting_update_locked(zoneid_t zoneid, uint32_t role,
    int64_t bytes_delta, int32_t count_delta)
{
	gdi_zone_accounting_t *rec;
	int64_t new_bytes;
	int64_t new_count;

	rec = gdi_zone_accounting_find_locked(zoneid);
	if (rec == NULL) {
		if (bytes_delta <= 0 && count_delta <= 0)
			return;
		rec = gdi_zone_accounting_ensure_locked(zoneid);
		if (rec == NULL)
			return;
	}
	new_bytes = (int64_t)rec->gza_bo_bytes + bytes_delta;
	new_count = (int64_t)rec->gza_bo_count + count_delta;
	rec->gza_bo_bytes = new_bytes > 0 ? (uint64_t)new_bytes : 0;
	rec->gza_bo_count = new_count > 0 ? (uint32_t)new_count : 0;
	if (role == GDI_PROVIDER_ROLE_DISPLAY) {
		new_bytes = (int64_t)rec->gza_display_bo_bytes + bytes_delta;
		new_count = (int64_t)rec->gza_display_bo_count + count_delta;
		rec->gza_display_bo_bytes =
		    new_bytes > 0 ? (uint64_t)new_bytes : 0;
		rec->gza_display_bo_count =
		    new_count > 0 ? (uint32_t)new_count : 0;
	} else if (role == GDI_PROVIDER_ROLE_ACCEL) {
		new_bytes = (int64_t)rec->gza_accel_bo_bytes + bytes_delta;
		new_count = (int64_t)rec->gza_accel_bo_count + count_delta;
		rec->gza_accel_bo_bytes =
		    new_bytes > 0 ? (uint64_t)new_bytes : 0;
		rec->gza_accel_bo_count =
		    new_count > 0 ? (uint32_t)new_count : 0;
	}
	gdi_zone_accounting_maybe_release_locked(rec);
}

static void
gdi_zone_accounting_delegation_update_locked(zoneid_t zoneid, int32_t delta)
{
	gdi_zone_accounting_t *rec;
	int64_t new_count;

	rec = gdi_zone_accounting_find_locked(zoneid);
	if (rec == NULL) {
		if (delta <= 0)
			return;
		rec = gdi_zone_accounting_ensure_locked(zoneid);
		if (rec == NULL)
			return;
	}
	new_count = (int64_t)rec->gza_delegation_count + delta;
	rec->gza_delegation_count =
	    new_count > 0 ? (uint32_t)new_count : 0;
	gdi_zone_accounting_maybe_release_locked(rec);
}

static void
gdi_zone_accounting_denied_locked(zoneid_t zoneid, uint32_t kind)
{
	gdi_zone_accounting_t *rec;

	rec = gdi_zone_accounting_find_locked(zoneid);
	if (rec == NULL)
		rec = gdi_zone_accounting_ensure_locked(zoneid);
	if (rec == NULL)
		return;
	if (kind == GDI_DENY_BO)
		rec->gza_denied_bo++;
	else if (kind == GDI_DENY_DELEGATION)
		rec->gza_denied_delegation++;
}

static void
gdi_zone_accounting_lookup_locked(zoneid_t zoneid, uint64_t *bytes,
    uint32_t *count)
{
	gdi_zone_accounting_t *rec = gdi_zone_accounting_find_locked(zoneid);

	if (rec == NULL) {
		*bytes = 0;
		*count = 0;
		return;
	}
	*bytes = rec->gza_bo_bytes;
	*count = rec->gza_bo_count;
}

static boolean_t
gdi_zone_bo_quota_allowed_locked(const gdi_zone_accounting_t *rec,
    uint32_t role, uint64_t size, uint64_t *current, uint64_t *limit)
{
	uint64_t role_bytes;
	uint64_t role_limit;
	uint32_t role_count;
	uint32_t role_count_limit;

	if (size > gdi_zone_policy.gzp_max_bytes ||
	    rec->gza_bo_bytes > gdi_zone_policy.gzp_max_bytes - size) {
		*current = rec->gza_bo_bytes;
		*limit = gdi_zone_policy.gzp_max_bytes;
		return (B_FALSE);
	}
	if (rec->gza_bo_count >= gdi_zone_policy.gzp_max_bos) {
		*current = rec->gza_bo_count;
		*limit = gdi_zone_policy.gzp_max_bos;
		return (B_FALSE);
	}
	if (role == GDI_PROVIDER_ROLE_DISPLAY) {
		role_bytes = rec->gza_display_bo_bytes;
		role_limit = gdi_zone_policy.gzp_display_max_bytes;
		role_count = rec->gza_display_bo_count;
		role_count_limit = gdi_zone_policy.gzp_display_max_bos;
	} else if (role == GDI_PROVIDER_ROLE_ACCEL) {
		role_bytes = rec->gza_accel_bo_bytes;
		role_limit = gdi_zone_policy.gzp_accel_max_bytes;
		role_count = rec->gza_accel_bo_count;
		role_count_limit = gdi_zone_policy.gzp_accel_max_bos;
	} else {
		*current = rec->gza_bo_bytes;
		*limit = gdi_zone_policy.gzp_max_bytes;
		return (B_FALSE);
	}
	if (size > role_limit || role_bytes > role_limit - size) {
		*current = role_bytes;
		*limit = role_limit;
		return (B_FALSE);
	}
	if (role_count >= role_count_limit) {
		*current = role_count;
		*limit = role_count_limit;
		return (B_FALSE);
	}
	return (B_TRUE);
}

static void
gdi_zone_accounting_get_locked(zoneid_t zoneid, gdi_zone_accounting_t *out)
{
	gdi_zone_accounting_t *rec = gdi_zone_accounting_find_locked(zoneid);

	if (rec != NULL)
		*out = *rec;
	else
		(void) memset(out, 0, sizeof (*out));
}

static void
gdi_limit_denied_locked(gdi_open_t *op, uint32_t kind, uint64_t current,
    uint64_t limit)
{
	zoneid_t zoneid = op != NULL ? op->go_zoneid : GLOBAL_ZONEID;

	if (kind >= 1 && kind <= GDI_DENY_MAX)
		gdi_denial_count[kind]++;
	if (op != NULL && (kind == GDI_DENY_BO ||
	    kind == GDI_DENY_DELEGATION))
		gdi_zone_accounting_denied_locked(zoneid, kind);
	GDI_SDT5(zone__denied, zoneid, kind, current, limit, ENOSPC);
}

static void
gdi_kstat_init_named(kstat_t *ksp, const gdi_kstat_desc_t *desc,
    uint32_t count)
{
	kstat_named_t *knp = ksp->ks_data;
	uint32_t i;

	for (i = 0; i < count; i++)
		kstat_named_init(&knp[i], desc[i].gkd_name, desc[i].gkd_type);
}

static int
gdi_core_kstat_update(kstat_t *ksp, int flag)
{
	kstat_named_t *knp = ksp->ks_data;
	uint32_t ndisplay = 0;
	uint32_t naccel = 0;
	uint32_t ndomain = 0;
	gdi_provider_inst_t *p;
	gdi_memory_domain_entry_t *mde;

	if (flag != KSTAT_READ)
		return (EACCES);
	for (p = list_head(&gdi_display_providers); p != NULL;
	    p = list_next(&gdi_display_providers, p))
		ndisplay++;
	for (p = list_head(&gdi_accel_providers); p != NULL;
	    p = list_next(&gdi_accel_providers, p))
		naccel++;
	for (mde = list_head(&gdi_memory_domains); mde != NULL;
	    mde = list_next(&gdi_memory_domains, mde))
		ndomain++;
	knp[0].value.ui32 = gdi_open_count;
	knp[1].value.ui32 = ndisplay;
	knp[2].value.ui32 = naccel;
	knp[3].value.ui32 = ndomain;
	knp[4].value.ui32 = 0;
	{
		uint32_t nbo = 0;
		gdi_bo_t *bo;

		for (bo = list_head(&gdi_bos); bo != NULL;
		    bo = list_next(&gdi_bos, bo))
			nbo++;
		knp[4].value.ui32 = nbo;
	}
	knp[5].value.ui64 = gdi_bo_bytes;
	knp[6].value.ui32 = gdi_sync_count;
	knp[7].value.ui32 = gdi_vm_count;
	knp[8].value.ui32 = gdi_job_count;
	knp[9].value.ui32 = gdi_queue_count;
	knp[10].value.ui32 = gdi_display_commit_count;
	knp[11].value.ui32 = gdi_display_lease_count;
	knp[12].value.ui32 = gdi_delegation_count;
	knp[13].value.ui64 = gdi_display_events_dropped_total;
	knp[14].value.ui64 = gdi_zone_accounting_dropped;
	knp[15].value.ui64 = gdi_denial_count[GDI_DENY_BO];
	knp[16].value.ui64 = gdi_denial_count[GDI_DENY_SYNC];
	knp[17].value.ui64 = gdi_denial_count[GDI_DENY_VM];
	knp[18].value.ui64 = gdi_denial_count[GDI_DENY_QUEUE];
	knp[19].value.ui64 = gdi_denial_count[GDI_DENY_JOB];
	knp[20].value.ui64 = gdi_denial_count[GDI_DENY_LEASE];
	knp[21].value.ui64 = gdi_denial_count[GDI_DENY_DELEGATION];
	knp[22].value.ui64 = gdi_denial_count[GDI_DENY_DISPLAY_COMMIT];
	return (0);
}

static int
gdi_provider_kstat_update(kstat_t *ksp, int flag)
{
	kstat_named_t *knp = ksp->ks_data;
	gdi_provider_inst_t *p = ksp->ks_private;
	hrtime_t now;

	if (flag != KSTAT_READ)
		return (EACCES);
	now = gethrtime();
	knp[0].value.ui32 = p->gpi_role;
	knp[1].value.ui32 = p->gpi_instance;
	knp[2].value.ui32 = p->gpi_role_state;
	knp[3].value.ui32 = p->gpi_role_reason;
	knp[4].value.ui32 = p->gpi_role_engine;
	knp[5].value.ui64 = p->gpi_role_generation;
	knp[6].value.ui64 = p->gpi_role_reset_count;
	knp[7].value.ui64 = p->gpi_role_fault_count;
	knp[8].value.ui64 = p->gpi_role_wedged_count;
	knp[9].value.ui64 = p->gpi_role_recovered_count;
	knp[10].value.ui64 = p->gpi_role_quarantined_bytes;
	knp[11].value.ui64 = now >= p->gpi_role_state_ns ?
	    (uint64_t)(now - p->gpi_role_state_ns) : 0;
	knp[12].value.ui32 = p->gpi_open_count;
	knp[13].value.ui32 = p->gpi_bo_count;
	knp[14].value.ui32 = p->gpi_export_count;
	knp[15].value.ui32 = p->gpi_attachment_count;
	knp[16].value.ui32 = p->gpi_sync_count;
	return (0);
}

static int
gdi_domain_kstat_update(kstat_t *ksp, int flag)
{
	kstat_named_t *knp = ksp->ks_data;
	gdi_memory_domain_entry_t *mde = ksp->ks_private;

	if (flag != KSTAT_READ)
		return (EACCES);
	knp[0].value.ui32 = mde->gmde_owner;
	knp[1].value.ui32 = mde->gmde_capabilities;
	knp[2].value.ui64 = mde->gmde_bytes;
	knp[3].value.ui32 = mde->gmde_bo_count;
	knp[4].value.ui32 = mde->gmde_attachment_count;
	knp[5].value.ui64 = mde->gmde_max_bytes;
	knp[6].value.ui64 = mde->gmde_segment_limit;
	knp[7].value.ui32 = mde->gmde_withdrawn ? 1U : 0U;
	return (0);
}

static void
gdi_provider_kstat_create(gdi_provider_inst_t *p)
{
	const char *name;
	kstat_t *ksp;

	if (p == NULL)
		return;
	name = p->gpi_role == GDI_PROVIDER_ROLE_DISPLAY ?
	    "display_role" : "accel_role";
	ksp = kstat_create("gdi", (int)p->gpi_instance, name, "gfx",
	    KSTAT_TYPE_NAMED,
	    sizeof (gdi_provider_kstat_desc) /
	    sizeof (gdi_provider_kstat_desc[0]), 0);
	if (ksp == NULL) {
		cmn_err(CE_WARN, "gdi: provider kstat create failed");
		return;
	}
	ksp->ks_private = p;
	ksp->ks_update = gdi_provider_kstat_update;
	ksp->ks_lock = &gdi_lock;
	gdi_kstat_init_named(ksp, gdi_provider_kstat_desc,
	    sizeof (gdi_provider_kstat_desc) /
	    sizeof (gdi_provider_kstat_desc[0]));
	kstat_install(ksp);
	p->gpi_kstat = ksp;
}

static void
gdi_provider_kstat_delete(gdi_provider_inst_t *p)
{
	kstat_t *ksp;

	if (p == NULL)
		return;
	ksp = p->gpi_kstat;
	p->gpi_kstat = NULL;
	if (ksp != NULL)
		kstat_delete(ksp);
}

static void
gdi_domain_kstat_create(gdi_memory_domain_entry_t *mde)
{
	kstat_t *ksp;

	if (mde == NULL)
		return;
	ksp = kstat_create("gdi", (int)mde->gmde_id, "domain", "gfx",
	    KSTAT_TYPE_NAMED,
	    sizeof (gdi_domain_kstat_desc) /
	    sizeof (gdi_domain_kstat_desc[0]), 0);
	if (ksp == NULL) {
		cmn_err(CE_WARN, "gdi: domain kstat create failed");
		return;
	}
	ksp->ks_private = mde;
	ksp->ks_update = gdi_domain_kstat_update;
	ksp->ks_lock = &gdi_lock;
	gdi_kstat_init_named(ksp, gdi_domain_kstat_desc,
	    sizeof (gdi_domain_kstat_desc) /
	    sizeof (gdi_domain_kstat_desc[0]));
	kstat_install(ksp);
	mde->gmde_kstat = ksp;
}

static void
gdi_domain_kstat_delete(gdi_memory_domain_entry_t *mde)
{
	kstat_t *ksp;

	if (mde == NULL)
		return;
	ksp = mde->gmde_kstat;
	mde->gmde_kstat = NULL;
	if (ksp != NULL)
		kstat_delete(ksp);
}

static list_t *
gdi_role_list(gdi_provider_role_t role)
{
	if (role == GDI_PROVIDER_ROLE_DISPLAY)
		return (&gdi_display_providers);
	if (role == GDI_PROVIDER_ROLE_ACCEL)
		return (&gdi_accel_providers);
	return (NULL);
}

static uint32_t
gdi_role_capability(gdi_provider_role_t role)
{
	if (role == GDI_PROVIDER_ROLE_DISPLAY)
		return (GDI_CAP_DISPLAY);
	if (role == GDI_PROVIDER_ROLE_ACCEL)
		return (GDI_CAP_RENDER);
	return (0);
}

static uint32_t
gdi_role_node_type(gdi_provider_role_t role)
{
	if (role == GDI_PROVIDER_ROLE_DISPLAY)
		return (GDI_NODE_DISPLAY);
	if (role == GDI_PROVIDER_ROLE_ACCEL)
		return (GDI_NODE_RENDER);
	return (GDI_NODE_NONE);
}

static uint32_t
gdi_role_memory_owner(gdi_provider_role_t role)
{
	if (role == GDI_PROVIDER_ROLE_DISPLAY)
		return (GDI_MEMORY_OWNER_DISPLAY);
	if (role == GDI_PROVIDER_ROLE_ACCEL)
		return (GDI_MEMORY_OWNER_ACCEL);
	return (GDI_MEMORY_OWNER_CORE);
}

static const char *
gdi_role_node_prefix(gdi_provider_role_t role)
{
	if (role == GDI_PROVIDER_ROLE_DISPLAY)
		return ("display");
	if (role == GDI_PROVIDER_ROLE_ACCEL)
		return ("render");
	return ("unknown");
}

static minor_t
gdi_role_minor(gdi_provider_role_t role, uint32_t instance)
{
	minor_t minor = (minor_t)(instance & GDI_MINOR_INSTANCE_MASK);

	if (role == GDI_PROVIDER_ROLE_ACCEL)
		minor |= (minor_t)GDI_MINOR_ACCEL_BIT;
	return (minor);
}

static gdi_provider_role_t
gdi_minor_role(minor_t node_minor)
{
	if ((node_minor & GDI_MINOR_ACCEL_BIT) != 0)
		return (GDI_PROVIDER_ROLE_ACCEL);
	return (GDI_PROVIDER_ROLE_DISPLAY);
}

static gdi_provider_inst_t *
gdi_find_provider_by_minor_locked(minor_t node_minor)
{
	gdi_provider_role_t role = gdi_minor_role(node_minor);
	list_t *list = gdi_role_list(role);
	gdi_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (p->gpi_minor == node_minor && !p->gpi_withdrawn)
			return (p);
	}
	return (NULL);
}

static gdi_provider_inst_t *
gdi_find_provider_by_desc_locked(gdi_provider_role_t role, const void *desc)
{
	list_t *list = gdi_role_list(role);
	gdi_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (p->gpi_desc == desc)
			return (p);
	}
	return (NULL);
}

static gdi_provider_inst_t *
gdi_find_provider_by_name_locked(gdi_provider_role_t role, const char *name)
{
	list_t *list = gdi_role_list(role);
	gdi_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (strcmp(p->gpi_name, name) == 0)
			return (p);
	}
	return (NULL);
}

static uint32_t
gdi_alloc_instance_locked(gdi_provider_role_t role)
{
	uint32_t instance;

	for (instance = 0; instance < GDI_MAX_INSTANCES; instance++) {
		if (gdi_find_provider_by_minor_locked(
		    gdi_role_minor(role, instance)) == NULL)
			return (instance);
	}
	return (GDI_INSTANCE_NONE);
}

static void
gdi_provider_hold_locked(gdi_provider_inst_t *p)
{
	p->gpi_refcount++;
}

static void
gdi_provider_release_locked(gdi_provider_inst_t *p)
{
	if (--p->gpi_refcount != 0)
		return;
	kmem_free(p, sizeof (*p));
}

static boolean_t
gdi_role_state_transition_valid(uint32_t old, uint32_t new)
{
	if (new < GDI_ROLE_STATE_INITIALIZING ||
	    new > GDI_ROLE_STATE_RESUMING)
		return (B_FALSE);
	if (old == new)
		return (B_TRUE);
	switch (old) {
	case GDI_ROLE_STATE_NONE:
		return (new == GDI_ROLE_STATE_INITIALIZING);
	case GDI_ROLE_STATE_INITIALIZING:
		return (new == GDI_ROLE_STATE_ONLINE ||
		    new == GDI_ROLE_STATE_WITHDRAWN ||
		    new == GDI_ROLE_STATE_DEAD);
	case GDI_ROLE_STATE_ONLINE:
		return (new == GDI_ROLE_STATE_SUSPENDED ||
		    new == GDI_ROLE_STATE_RESETTING ||
		    new == GDI_ROLE_STATE_WEDGED ||
		    new == GDI_ROLE_STATE_WITHDRAWN);
	case GDI_ROLE_STATE_SUSPENDED:
		return (new == GDI_ROLE_STATE_RESUMING ||
		    new == GDI_ROLE_STATE_WEDGED ||
		    new == GDI_ROLE_STATE_WITHDRAWN);
	case GDI_ROLE_STATE_RESUMING:
		return (new == GDI_ROLE_STATE_ONLINE ||
		    new == GDI_ROLE_STATE_WEDGED ||
		    new == GDI_ROLE_STATE_WITHDRAWN);
	case GDI_ROLE_STATE_RESETTING:
		return (new == GDI_ROLE_STATE_ONLINE ||
		    new == GDI_ROLE_STATE_WEDGED ||
		    new == GDI_ROLE_STATE_WITHDRAWN);
	case GDI_ROLE_STATE_WEDGED:
		return (new == GDI_ROLE_STATE_ONLINE ||
		    new == GDI_ROLE_STATE_RESETTING ||
		    new == GDI_ROLE_STATE_WITHDRAWN ||
		    new == GDI_ROLE_STATE_DEAD);
	case GDI_ROLE_STATE_WITHDRAWN:
		return (new == GDI_ROLE_STATE_DEAD);
	case GDI_ROLE_STATE_DEAD:
		return (B_FALSE);
	default:
		return (B_FALSE);
	}
}

static boolean_t
gdi_display_has_activity_locked(gdi_provider_inst_t *p)
{
	gdi_display_commit_t *commit;

	if (p->gpi_scanout_count != 0)
		return (B_TRUE);
	for (commit = list_head(&gdi_display_commits); commit != NULL;
	    commit = list_next(&gdi_display_commits, commit)) {
		if (commit->gdc_provider != p)
			continue;
		if (commit->gdc_state == GDI_DISPLAY_STATE_PENDING ||
		    commit->gdc_state == GDI_DISPLAY_STATE_ACTIVE)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static boolean_t
gdi_accel_has_active_provider_jobs_locked(gdi_provider_inst_t *p)
{
	gdi_job_t *job;

	for (job = list_head(&gdi_jobs); job != NULL;
	    job = list_next(&gdi_jobs, job)) {
		if (job->gjb_provider == p && job->gjb_provider_active)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static void
gdi_role_quiesce_locked(gdi_provider_inst_t *p)
{
	if (p->gpi_role == GDI_PROVIDER_ROLE_DISPLAY) {
		gdi_display_commits_terminalize_provider_locked(p);
		(void) gdi_display_scanout_release_locked(p, B_TRUE);
		gdi_display_event_post_locked(p,
		    GDI_DISPLAY_EVENT_SUSPEND, 0, 0, 0);
	} else if (p->gpi_role == GDI_PROVIDER_ROLE_ACCEL) {
		gdi_jobs_terminalize_provider_locked(p);
	}
}

static int
gdi_provider_role_event_locked(gdi_provider_inst_t *p, uint32_t type,
    uint32_t state, uint32_t reason, uint32_t engine)
{
	uint32_t old_state;

	if (p == NULL || p->gpi_withdrawn)
		return (ENXIO);
	old_state = p->gpi_role_state;
	switch (type) {
	case GDI_PROVIDER_EVENT_STATE:
		if (!gdi_role_state_transition_valid(old_state, state))
			return (EINVAL);
		if (state == GDI_ROLE_STATE_WEDGED &&
		    old_state != GDI_ROLE_STATE_WEDGED)
			p->gpi_role_wedged_count++;
		if (state == GDI_ROLE_STATE_ONLINE &&
		    (old_state == GDI_ROLE_STATE_WEDGED ||
		    old_state == GDI_ROLE_STATE_RESETTING))
			p->gpi_role_recovered_count++;
		p->gpi_role_state = state;
		break;
	case GDI_PROVIDER_EVENT_RESET:
		if (state != GDI_ROLE_STATE_ONLINE &&
		    state != GDI_ROLE_STATE_WEDGED)
			return (EINVAL);
		p->gpi_role_reset_count++;
		if (state == GDI_ROLE_STATE_WEDGED) {
			if (old_state != GDI_ROLE_STATE_WEDGED)
				p->gpi_role_wedged_count++;
			p->gpi_role_state = GDI_ROLE_STATE_WEDGED;
		} else {
			if (old_state == GDI_ROLE_STATE_WEDGED ||
			    old_state == GDI_ROLE_STATE_RESETTING)
				p->gpi_role_recovered_count++;
			if (old_state != GDI_ROLE_STATE_ONLINE &&
			    !gdi_role_state_transition_valid(old_state,
			    GDI_ROLE_STATE_ONLINE))
				return (EINVAL);
			p->gpi_role_state = GDI_ROLE_STATE_ONLINE;
		}
		break;
	case GDI_PROVIDER_EVENT_WEDGED:
		if (old_state == GDI_ROLE_STATE_WITHDRAWN ||
		    old_state == GDI_ROLE_STATE_DEAD)
			return (EINVAL);
		if (old_state != GDI_ROLE_STATE_WEDGED)
			p->gpi_role_wedged_count++;
		p->gpi_role_state = GDI_ROLE_STATE_WEDGED;
		break;
	case GDI_PROVIDER_EVENT_RECOVERED:
		if (old_state != GDI_ROLE_STATE_WEDGED &&
		    old_state != GDI_ROLE_STATE_RESETTING)
			return (EINVAL);
		p->gpi_role_state = GDI_ROLE_STATE_ONLINE;
		p->gpi_role_recovered_count++;
		break;
	case GDI_PROVIDER_EVENT_FAULT:
		p->gpi_role_fault_count++;
		break;
	case GDI_PROVIDER_EVENT_FIRMWARE_DEGRADED:
	case GDI_PROVIDER_EVENT_FIRMWARE_RECOVERED:
		if (p->gpi_role != GDI_PROVIDER_ROLE_ACCEL)
			return (EINVAL);
		break;
	case GDI_PROVIDER_EVENT_CONSOLE_RESTORE_FAILED:
		if (p->gpi_role != GDI_PROVIDER_ROLE_DISPLAY)
			return (EINVAL);
		if (old_state == GDI_ROLE_STATE_WITHDRAWN ||
		    old_state == GDI_ROLE_STATE_DEAD)
			return (EINVAL);
		if (old_state != GDI_ROLE_STATE_WEDGED)
			p->gpi_role_wedged_count++;
		p->gpi_role_state = GDI_ROLE_STATE_WEDGED;
		reason = GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED;
		break;
	default:
		return (EINVAL);
	}
	p->gpi_role_reason = reason;
	p->gpi_role_engine = engine;
	p->gpi_role_generation++;
	p->gpi_role_state_ns = gethrtime();
	GDI_SDT5(provider__state, p->gpi_role, p->gpi_instance,
	    p->gpi_role_state, p->gpi_role_reason, p->gpi_role_generation);
	if (type == GDI_PROVIDER_EVENT_RESET) {
		GDI_SDT5(role__reset, p->gpi_role, p->gpi_instance,
		    p->gpi_role_state, p->gpi_role_reason,
		    p->gpi_role_generation);
	}
	if (p->gpi_role_state == GDI_ROLE_STATE_WEDGED ||
	    type == GDI_PROVIDER_EVENT_WEDGED ||
	    type == GDI_PROVIDER_EVENT_CONSOLE_RESTORE_FAILED) {
		GDI_SDT5(role__wedged, p->gpi_role, p->gpi_instance,
		    p->gpi_role_reason, p->gpi_role_engine,
		    p->gpi_role_generation);
	}
	if (p->gpi_role_state == GDI_ROLE_STATE_ONLINE &&
	    (old_state == GDI_ROLE_STATE_WEDGED ||
	    old_state == GDI_ROLE_STATE_RESETTING)) {
		GDI_SDT5(role__recovered, p->gpi_role, p->gpi_instance,
		    p->gpi_role_reason, p->gpi_role_engine,
		    p->gpi_role_generation);
	}
	if (p->gpi_role_state == GDI_ROLE_STATE_SUSPENDED &&
	    old_state != GDI_ROLE_STATE_SUSPENDED) {
		GDI_SDT5(role__suspend, p->gpi_role, p->gpi_instance,
		    p->gpi_role_reason, p->gpi_role_engine,
		    p->gpi_role_generation);
		if (type == GDI_PROVIDER_EVENT_STATE)
			gdi_role_quiesce_locked(p);
	}
	if (p->gpi_role_state == GDI_ROLE_STATE_ONLINE &&
	    old_state == GDI_ROLE_STATE_RESUMING) {
		GDI_SDT5(role__resume, p->gpi_role, p->gpi_instance,
		    p->gpi_role_reason, p->gpi_role_engine,
		    p->gpi_role_generation);
		if (p->gpi_role == GDI_PROVIDER_ROLE_DISPLAY)
			gdi_display_event_post_locked(p,
			    GDI_DISPLAY_EVENT_RESUME, 0, 0, 0);
	}
	return (0);
}

static int
gdi_provider_validate(gdi_provider_role_t role, const void *desc,
    uint32_t size, uint32_t version, uint32_t expected_size,
    uint32_t expected_version, const char *name, uint32_t capabilities)
{
	uint32_t role_cap = gdi_role_capability(role);

	if (role_cap == 0 || desc == NULL || size != expected_size ||
	    version != expected_version || name == NULL || name[0] == '\0' ||
	    strnlen(name, GDI_PROVIDER_NAME_MAX) >= GDI_PROVIDER_NAME_MAX)
		return (EINVAL);
	if ((capabilities & role_cap) == 0 ||
	    (capabilities & ~role_cap) != 0)
		return (EINVAL);
	return (0);
}

static int
gdi_accel_engines_validate(const gdi_engine_desc_t *engines, uint32_t count)
{
	uint32_t i;
	uint32_t j;

	if (engines == NULL || count == 0 ||
	    count > GDI_ACCEL_MAX_ENGINES)
		return (EINVAL);
	for (i = 0; i < count; i++) {
		const gdi_engine_desc_t *e = &engines[i];

		if (e->ged_size != sizeof (*e) ||
		    e->ged_version != GDI_ENGINE_DESC_VERSION ||
		    e->ged_capabilities == 0 ||
		    (e->ged_capabilities & ~GDI_ENGINE_CAP_MASK) != 0 ||
		    e->ged_priorities == 0 ||
		    e->ged_priorities > GDI_ENGINE_MAX_PRIORITIES ||
		    e->ged_max_queue_depth == 0 ||
		    e->ged_max_queue_depth > GDI_ENGINE_MAX_QUEUE_DEPTH ||
		    e->ged_max_active == 0 ||
		    e->ged_max_active > GDI_ENGINE_MAX_ACTIVE ||
		    e->ged_reserved != 0 || e->ged_name[0] == '\0' ||
		    strnlen(e->ged_name, GDI_ENGINE_NAME_MAX) >=
		    GDI_ENGINE_NAME_MAX)
			return (EINVAL);
		for (j = 0; j < i; j++) {
			if (engines[j].ged_id == e->ged_id)
				return (EINVAL);
		}
	}
	return (0);
}

static int
gdi_accel_ops_validate(const gdi_accel_ops_t *ops, void *priv)
{
	boolean_t any_vm;
	boolean_t all_vm;

	if (ops == NULL)
		return (EINVAL);
	if (ops->gao_size != sizeof (*ops) ||
	    ops->gao_version != GDI_ACCEL_OPS_VERSION ||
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
	if ((ops->gao_suspend == NULL) != (ops->gao_resume == NULL))
		return (EINVAL);
	return (0);
}

static int
gdi_display_descs_validate(const gdi_display_provider_t *dprov)
{
	const gdi_display_connector_desc_t *c;
	const gdi_display_encoder_desc_t *e;
	const gdi_display_head_desc_t *h;
	const gdi_display_plane_desc_t *pl;
	uint32_t i;
	uint32_t j;
	uint32_t k;
	uint32_t mask;

	if (dprov == NULL || dprov->gdp_connectors == NULL ||
	    dprov->gdp_connector_count == 0 ||
	    dprov->gdp_connector_count > GDI_DISPLAY_MAX_CONNECTORS ||
	    dprov->gdp_encoders == NULL ||
	    dprov->gdp_encoder_count == 0 ||
	    dprov->gdp_encoder_count > GDI_DISPLAY_MAX_ENCODERS ||
	    dprov->gdp_heads == NULL || dprov->gdp_head_count == 0 ||
	    dprov->gdp_head_count > GDI_DISPLAY_MAX_HEADS ||
	    dprov->gdp_planes == NULL || dprov->gdp_plane_count == 0 ||
	    dprov->gdp_plane_count > GDI_DISPLAY_MAX_PLANES ||
	    (dprov->gdp_display_flags & ~GDI_DISPLAY_CAP_MASK) != 0)
		return (EINVAL);
	for (i = 0; i < 4; i++) {
		if (dprov->gdp_reserved[i] != 0)
			return (EINVAL);
	}
	for (i = 0; i < dprov->gdp_connector_count; i++) {
		c = &dprov->gdp_connectors[i];
		if (c->gdcd_id != i ||
		    c->gdcd_type < GDI_DISPLAY_CONNECTOR_VIRTUAL ||
		    c->gdcd_type > GDI_DISPLAY_CONNECTOR_DSI ||
		    c->gdcd_status > GDI_DISPLAY_CONNECTOR_UNKNOWN ||
		    (c->gdcd_capabilities & ~GDI_CONNECTOR_CAP_MASK) != 0 ||
		    c->gdcd_name[0] == '\0' ||
		    strnlen(c->gdcd_name, GDI_DISPLAY_NAME_MAX) >=
		    GDI_DISPLAY_NAME_MAX)
			return (EINVAL);
		if ((c->gdcd_capabilities & GDI_CONNECTOR_CAP_VRR) != 0) {
			if (c->gdcd_vrr_min_hz == 0 ||
			    c->gdcd_vrr_max_hz < c->gdcd_vrr_min_hz)
				return (EINVAL);
		} else if (c->gdcd_vrr_min_hz != 0 ||
		    c->gdcd_vrr_max_hz != 0) {
			return (EINVAL);
		}
		for (j = 0; j < 4; j++) {
			if (c->gdcd_reserved[j] != 0)
				return (EINVAL);
		}
	}
	for (i = 0; i < dprov->gdp_encoder_count; i++) {
		e = &dprov->gdp_encoders[i];
		if (e->gdde_id != i ||
		    e->gdde_type < GDI_ENCODER_TYPE_HDMI ||
		    e->gdde_type > GDI_ENCODER_TYPE_VIRTUAL ||
		    e->gdde_connector_id >= dprov->gdp_connector_count ||
		    (e->gdde_capabilities & ~GDI_CONNECTOR_CAP_MASK) != 0)
			return (EINVAL);
		for (j = 0; j < 4; j++) {
			if (e->gdde_reserved[j] != 0)
				return (EINVAL);
		}
	}
	for (i = 0; i < dprov->gdp_head_count; i++) {
		h = &dprov->gdp_heads[i];
		if (h->gdhd_id != i ||
		    h->gdhd_connector_id >= dprov->gdp_connector_count ||
		    h->gdhd_encoder_id >= dprov->gdp_encoder_count ||
		    (h->gdhd_capabilities & ~GDI_HEAD_CAP_MASK) != 0 ||
		    h->gdhd_max_width == 0 || h->gdhd_max_height == 0 ||
		    h->gdhd_max_pixel_clock_khz == 0 ||
		    h->gdhd_max_planes == 0 ||
		    h->gdhd_max_planes > GDI_DISPLAY_MAX_PLANES)
			return (EINVAL);
		e = &dprov->gdp_encoders[h->gdhd_encoder_id];
		if (e->gdde_connector_id != h->gdhd_connector_id)
			return (EINVAL);
		if ((h->gdhd_capabilities & GDI_HEAD_CAP_VRR) != 0) {
			if (h->gdhd_vrr_min_hz == 0 ||
			    h->gdhd_vrr_max_hz < h->gdhd_vrr_min_hz)
				return (EINVAL);
		} else if (h->gdhd_vrr_min_hz != 0 ||
		    h->gdhd_vrr_max_hz != 0) {
			return (EINVAL);
		}
		for (j = 0; j < 4; j++) {
			if (h->gdhd_reserved[j] != 0)
				return (EINVAL);
		}
	}
	mask = (1U << dprov->gdp_head_count) - 1U;
	for (i = 0; i < dprov->gdp_plane_count; i++) {
		pl = &dprov->gdp_planes[i];
		if (pl->gdpd_id != i ||
		    pl->gdpd_head_id >= dprov->gdp_head_count ||
		    pl->gdpd_head_mask == 0 ||
		    (pl->gdpd_head_mask & ~mask) != 0 ||
		    (pl->gdpd_head_mask & (1U << pl->gdpd_head_id)) == 0 ||
		    (pl->gdpd_flags & ~GDI_DISPLAY_PLANE_FLAGS_MASK) != 0 ||
		    (pl->gdpd_capabilities & ~GDI_PLANE_CAP_MASK) != 0 ||
		    pl->gdpd_format_count == 0 ||
		    pl->gdpd_format_count > GDI_DISPLAY_MAX_FORMATS ||
		    pl->gdpd_max_width == 0 || pl->gdpd_max_height == 0 ||
		    (pl->gdpd_stride_align != 0 &&
		    (pl->gdpd_stride_align & (pl->gdpd_stride_align - 1)) !=
		    0) || pl->gdpd_scale_max_num == 0 ||
		    pl->gdpd_scale_max_den == 0 ||
		    (pl->gdpd_rotation_mask & ~((1U << 9) - 1U)) != 0 ||
		    pl->gdpd_max_zorder == 0)
			return (EINVAL);
		for (j = 0; j < 4; j++) {
			if (pl->gdpd_reserved[j] != 0)
				return (EINVAL);
		}
		for (j = 0; j < pl->gdpd_format_count; j++) {
			uint32_t fmt = pl->gdpd_formats[j];

			if (fmt == 0 || (fmt & (fmt - 1)) != 0 ||
			    (fmt & ~GDI_FORMAT_ALL_MASK) != 0)
				return (EINVAL);
			for (k = 0; k < j; k++) {
				if (pl->gdpd_formats[k] == fmt)
					return (EINVAL);
			}
		}
	}
	return (0);
}

static int
gdi_display_ops_validate(const gdi_display_ops_t *ops, void *priv)
{
	if (ops == NULL)
		return (EINVAL);
	if (ops->gdo_size != sizeof (*ops) ||
	    ops->gdo_version != GDI_DISPLAY_OPS_VERSION ||
	    ops->gdo_validate == NULL || ops->gdo_commit == NULL ||
	    ops->gdo_get_modes == NULL)
		return (EINVAL);
	if ((ops->gdo_audio_enable == NULL) !=
	    (ops->gdo_audio_disable == NULL))
		return (EINVAL);
	if ((ops->gdo_audio_enable != NULL ||
	    ops->gdo_audio_disable != NULL) && ops->gdo_get_audio == NULL)
		return (EINVAL);
	if ((ops->gdo_suspend == NULL) != (ops->gdo_resume == NULL))
		return (EINVAL);
	return (0);
}

static int
gdi_provider_register_common(gdi_provider_role_t role, const void *desc,
    uint32_t size, uint32_t version, uint32_t expected_size,
    uint32_t expected_version, const char *name, uint32_t capabilities,
    uint32_t accel_flags, const gdi_engine_desc_t *engines,
    uint32_t engine_count, const gdi_accel_ops_t *ops, void *priv,
    const gdi_display_provider_t *dprov)
{
	gdi_provider_inst_t *p;
	list_t *list;
	dev_info_t *dip;
	uint32_t instance;
	minor_t minor;
	char node_name[GDI_NODE_NAME_MAX];
	int error;

	error = gdi_provider_validate(role, desc, size, version,
	    expected_size, expected_version, name, capabilities);
	if (error != 0)
		return (error);
	if (role == GDI_PROVIDER_ROLE_ACCEL) {
		error = gdi_accel_engines_validate(engines, engine_count);
		if (error == 0)
			error = gdi_accel_ops_validate(ops, priv);
		if (dprov != NULL)
			error = EINVAL;
	} else if (engines != NULL || engine_count != 0 ||
	    ops != NULL || priv != NULL) {
		error = EINVAL;
	} else {
		error = gdi_display_descs_validate(dprov);
		if (error == 0)
			error = gdi_display_ops_validate(dprov->gdp_ops,
			    dprov->gdp_priv);
	}
	if (error != 0)
		return (error);

	p = kmem_zalloc(sizeof (*p), KM_SLEEP);
	if (p == NULL)
		return (ENOMEM);
	list_link_init(&p->gpi_link);

	mutex_enter(&gdi_lock);
	if (gdi_dip == NULL) {
		error = EBUSY;
		goto fail;
	}
	list = gdi_role_list(role);
	if (gdi_find_provider_by_desc_locked(role, desc) != NULL ||
	    gdi_find_provider_by_name_locked(role, name) != NULL) {
		error = EEXIST;
		goto fail;
	}
	instance = gdi_alloc_instance_locked(role);
	if (instance == GDI_INSTANCE_NONE) {
		error = ENOSPC;
		goto fail;
	}
	minor = gdi_role_minor(role, instance);
	(void) snprintf(node_name, sizeof (node_name), "%s%u",
	    gdi_role_node_prefix(role), instance);
	p->gpi_desc = desc;
	p->gpi_role = role;
	p->gpi_capabilities = capabilities;
	p->gpi_accel_flags = accel_flags;
	p->gpi_instance = instance;
	p->gpi_minor = minor;
	p->gpi_open_count = 0;
	p->gpi_export_count = 0;
	p->gpi_bo_count = 0;
	p->gpi_attachment_count = 0;
	p->gpi_engine_count = engine_count;
	if (engine_count != 0)
		(void) memcpy(p->gpi_engines, engines,
		    engine_count * sizeof (gdi_engine_desc_t));
	if (ops != NULL) {
		p->gpi_has_ops = B_TRUE;
		p->gpi_ops = *ops;
		p->gpi_priv = priv;
	}
	if (dprov != NULL) {
		p->gpi_connector_count = dprov->gdp_connector_count;
		p->gpi_encoder_count = dprov->gdp_encoder_count;
		p->gpi_head_count = dprov->gdp_head_count;
		p->gpi_plane_count = dprov->gdp_plane_count;
		p->gpi_display_flags = dprov->gdp_display_flags;
		(void) memcpy(p->gpi_connectors, dprov->gdp_connectors,
		    dprov->gdp_connector_count *
		    sizeof (gdi_display_connector_desc_t));
		(void) memcpy(p->gpi_encoders, dprov->gdp_encoders,
		    dprov->gdp_encoder_count *
		    sizeof (gdi_display_encoder_desc_t));
		(void) memcpy(p->gpi_heads, dprov->gdp_heads,
		    dprov->gdp_head_count * sizeof (gdi_display_head_desc_t));
		(void) memcpy(p->gpi_planes, dprov->gdp_planes,
		    dprov->gdp_plane_count *
		    sizeof (gdi_display_plane_desc_t));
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
	p->gpi_role_state = GDI_ROLE_STATE_ONLINE;
	p->gpi_role_reason = GDI_ROLE_REASON_NONE;
	p->gpi_role_engine = GDI_ROLE_ENGINE_NONE;
	p->gpi_role_reserved = 0;
	p->gpi_role_generation = 1;
	p->gpi_role_reset_count = 0;
	p->gpi_role_fault_count = 0;
	p->gpi_role_wedged_count = 0;
	p->gpi_role_recovered_count = 0;
	p->gpi_role_quarantined_bytes = 0;
	p->gpi_role_state_ns = gethrtime();
	(void) strlcpy(p->gpi_name, name, sizeof (p->gpi_name));
	(void) strlcpy(p->gpi_node_name, node_name,
	    sizeof (p->gpi_node_name));
	list_insert_tail(list, p);
	if (role == GDI_PROVIDER_ROLE_DISPLAY)
		gdi_display_topology_gen++;
	dip = gdi_dip;
	mutex_exit(&gdi_lock);

	/*
	 * Publish the role-scoped minor node only after the provider is fully
	 * initialized and linked into the provider list.
	 */
	if (ddi_create_minor_node(dip, node_name, S_IFCHR, minor,
	    DDI_PSEUDO, 0) != DDI_SUCCESS) {
		mutex_enter(&gdi_lock);
		if (role == GDI_PROVIDER_ROLE_DISPLAY)
			gdi_display_topology_gen++;
		list_remove(list, p);
		mutex_exit(&gdi_lock);
		kmem_free(p, sizeof (*p));
		return (ENOSPC);
	}
	mutex_enter(&gdi_lock);
	p->gpi_published = B_TRUE;
	if (role == GDI_PROVIDER_ROLE_DISPLAY) {
		gdi_display_audio_sync_provider_locked(p);
	}
	GDI_SDT5(provider__register, role, instance, capabilities,
	    accel_flags, engine_count);
	mutex_exit(&gdi_lock);
	gdi_provider_kstat_create(p);
	return (0);

fail:
	mutex_exit(&gdi_lock);
	kmem_free(p, sizeof (*p));
	return (error);
}

static int
gdi_provider_unregister_common(gdi_provider_role_t role, const void *desc)
{
	gdi_provider_inst_t *p;
	gdi_sync_t *s;
	list_t *list = gdi_role_list(role);
	dev_info_t *dip;
	int error = 0;

	if (list == NULL || desc == NULL)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	p = gdi_find_provider_by_desc_locked(role, desc);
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
		(void) gdi_provider_role_event_locked(p,
		    GDI_PROVIDER_EVENT_STATE, GDI_ROLE_STATE_WITHDRAWN,
		    GDI_ROLE_REASON_WITHDRAW, GDI_ROLE_ENGINE_NONE);
		GDI_SDT4(provider__withdraw, role, p->gpi_instance,
		    GDI_ROLE_STATE_WITHDRAWN, GDI_ROLE_REASON_WITHDRAW);
		{
			uint64_t qbytes = 0;
			gdi_bo_t *qbo;

			for (qbo = list_head(&gdi_bos); qbo != NULL;
			    qbo = list_next(&gdi_bos, qbo)) {
				if (qbo->gbo_provider == p)
					qbytes += qbo->gbo_size;
			}
			p->gpi_role_quarantined_bytes = qbytes;
			GDI_SDT5(object__quarantine, role, p->gpi_instance,
			    p->gpi_bo_count, qbytes, p->gpi_open_count);
		}
		if (role == GDI_PROVIDER_ROLE_DISPLAY) {
			/*
			 * Display provider withdrawal must quiesce scanout
			 * before unregistering.  Revoke leases, terminalize
			 * commits, release active scanout references, clear
			 * ownership and tell observers the display is gone.
			 */
			gdi_display_leases_revoke_provider_locked(p);
			gdi_display_commits_terminalize_provider_locked(p);
			(void) gdi_display_scanout_release_locked(p, B_TRUE);
			if (p->gpi_display_owner_lease != NULL) {
				gdi_display_lease_release_locked(
				    p->gpi_display_owner_lease);
				p->gpi_display_owner_lease = NULL;
			}
			if (p->gpi_display_owner != NULL) {
				gdi_open_t *owner = p->gpi_display_owner;

				p->gpi_display_owner = NULL;
				p->gpi_display_owner_gen++;
				gdi_open_release_locked(owner);
			}
			gdi_display_audio_remove_provider_locked(p);
			gdi_display_event_post_locked(p,
			    GDI_DISPLAY_EVENT_OWNER_CHANGED,
			    p->gpi_display_owner_gen, 0, 0);
			gdi_display_event_post_locked(p,
			    GDI_DISPLAY_EVENT_DISPLAY_LOST, 0, 0, 0);
			gdi_display_event_pollwake_locked(p);
			gdi_display_topology_gen++;
		}
		if (role == GDI_PROVIDER_ROLE_ACCEL)
			gdi_delegations_revoke_provider_locked(p);
		for (s = list_head(&gdi_syncs); s != NULL;
		    s = list_next(&gdi_syncs, s)) {
			if (s->gsy_provider == p)
				gdi_sync_error_locked(s);
		}
		if (role == GDI_PROVIDER_ROLE_ACCEL) {
			gdi_vm_t *vm;

			for (vm = list_head(&gdi_vms); vm != NULL;
			    vm = list_next(&gdi_vms, vm)) {
				if (vm->gvm_provider == p)
					gdi_vm_provider_destroy_locked(vm,
					    B_TRUE);
			}
		}
		gdi_jobs_terminalize_provider_locked(p);
		list_remove(list, p);
		dip = gdi_dip;
		mutex_exit(&gdi_lock);
		if (dip != NULL)
			ddi_remove_minor_node(dip, p->gpi_node_name);
		gdi_provider_kstat_delete(p);
		mutex_enter(&gdi_lock);
		gdi_provider_release_locked(p);
		mutex_exit(&gdi_lock);
		return (0);
	}
	mutex_exit(&gdi_lock);
	return (error);
}


int
gdi_display_provider_register(const gdi_display_provider_t *provider)
{
	if (provider == NULL)
		return (EINVAL);
	return (gdi_provider_register_common(GDI_PROVIDER_ROLE_DISPLAY,
	    provider, provider->gdp_size, provider->gdp_version,
	    sizeof (gdi_display_provider_t), GDI_DISPLAY_PROVIDER_VERSION,
	    provider->gdp_name, provider->gdp_capabilities, 0, NULL, 0,
	    NULL, NULL, provider));
}

int
gdi_display_provider_unregister(const gdi_display_provider_t *provider)
{
	return (gdi_provider_unregister_common(GDI_PROVIDER_ROLE_DISPLAY,
	    provider));
}

static uint32_t
gdi_display_head_connector_locked(gdi_provider_inst_t *p, uint32_t head_id)
{
	uint32_t j;

	for (j = 0; j < p->gpi_head_count; j++) {
		if (p->gpi_heads[j].gdhd_id == head_id)
			return (p->gpi_heads[j].gdhd_connector_id);
	}
	return (UINT32_MAX);
}

static uint32_t
gdi_display_plane_head_locked(gdi_provider_inst_t *p, uint32_t plane_id)
{
	uint32_t j;

	for (j = 0; j < p->gpi_plane_count; j++) {
		if (p->gpi_planes[j].gdpd_id == plane_id)
			return (p->gpi_planes[j].gdpd_head_id);
	}
	return (UINT32_MAX);
}

static boolean_t
gdi_display_connector_scanout_locked(gdi_provider_inst_t *p,
    uint32_t connector_id)
{
	uint32_t i;
	uint32_t head_id;

	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
		gdi_scanout_t *gs = &p->gpi_scanouts[i];

		if (!gs->gs_active)
			continue;
		head_id = gs->gs_head_id;
		if (head_id == UINT32_MAX)
			head_id = gdi_display_plane_head_locked(p,
			    gs->gs_plane_id);
		if (head_id == UINT32_MAX)
			continue;
		if (gdi_display_head_connector_locked(p, head_id) ==
		    connector_id)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static boolean_t
gdi_display_connector_commit_locked(gdi_provider_inst_t *p,
    gdi_display_commit_t *commit, uint32_t connector_id)
{
	uint32_t i;
	uint32_t head_id;

	for (i = 0; i < commit->gdc_plane_count; i++) {
		head_id = commit->gdc_state_snapshot.gds_planes[i].
		    gdsp_head_id;
		if (head_id == UINT32_MAX)
			continue;
		if (gdi_display_head_connector_locked(p, head_id) ==
		    connector_id)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static void
gdi_display_connector_commits_terminalize_locked(gdi_provider_inst_t *p,
    uint32_t connector_id)
{
	gdi_display_commit_t *commit;
	boolean_t found;

	do {
		found = B_FALSE;
		for (commit = list_head(&gdi_display_commits);
		    commit != NULL;
		    commit = list_next(&gdi_display_commits, commit)) {
			if (commit->gdc_provider != p ||
			    (commit->gdc_state != GDI_DISPLAY_STATE_PENDING &&
			    commit->gdc_state != GDI_DISPLAY_STATE_ACTIVE))
				continue;
			if (!gdi_display_connector_commit_locked(p, commit,
			    connector_id))
				continue;
			gdi_display_commit_hold_locked(commit);
			gdi_display_commit_terminalize_locked(commit, B_TRUE);
			gdi_display_commit_release_locked(commit);
			found = B_TRUE;
			break;
		}
	} while (found);
}

/*
 * Providers call this from their own taskq/context when a connector status
 * changes.  It updates the core topology snapshot and emits a
 * CONNECTOR_CHANGED event.  Disconnecting the connector that owns an active
 * scanout quiesces scanout and releases its core scanout/fence references; a
 * failed provider restore leaves scanout active and returns EIO so storage is
 * not reclaimed while hardware may still reference it.
 */
int
gdi_display_provider_connector_changed(const gdi_display_provider_t *provider,
    uint32_t connector_id, uint32_t status)
{
	gdi_provider_inst_t *p;
	gdi_display_connector_desc_t *conn = NULL;
	uint32_t old_status;
	uint32_t i;
	int error = 0;
	int audio_error;

	if (provider == NULL ||
	    (status != GDI_DISPLAY_CONNECTOR_DISCONNECTED &&
	    status != GDI_DISPLAY_CONNECTOR_CONNECTED &&
	    status != GDI_DISPLAY_CONNECTOR_UNKNOWN))
		return (EINVAL);
	mutex_enter(&gdi_lock);
	p = gdi_find_provider_by_desc_locked(GDI_PROVIDER_ROLE_DISPLAY,
	    provider);
	if (p == NULL || !p->gpi_published || p->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	for (i = 0; i < p->gpi_connector_count; i++) {
		if (p->gpi_connectors[i].gdcd_id == connector_id) {
			conn = &p->gpi_connectors[i];
			break;
		}
	}
	if (conn == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOENT);
	}
	old_status = conn->gdcd_status;
	if (old_status != status) {
		conn->gdcd_status = status;
		gdi_display_topology_gen++;
		gdi_display_event_post_locked(p,
		    GDI_DISPLAY_EVENT_CONNECTOR_CHANGED, connector_id,
		    status, old_status);
	}

	if (status != GDI_DISPLAY_CONNECTOR_CONNECTED) {
		if (gdi_display_connector_scanout_locked(p, connector_id)) {
			if (p->gpi_has_display_ops &&
			    p->gpi_display_ops.gdo_disable_scanout != NULL &&
			    p->gpi_display_ops.gdo_disable_scanout(
			    p->gpi_display_priv) != 0) {
				error = EIO;
			} else {
				(void) gdi_display_scanout_release_locked(p,
				    B_TRUE);
				gdi_display_event_post_locked(p,
				    GDI_DISPLAY_EVENT_DISPLAY_LOST,
				    connector_id, status, old_status);
				gdi_display_event_pollwake_locked(p);
			}
		}
		gdi_display_connector_commits_terminalize_locked(p,
		    connector_id);
	}
	audio_error = gdi_display_audio_refresh_locked(p, connector_id);
	if (error == 0 && audio_error != 0)
		error = audio_error;
	mutex_exit(&gdi_lock);
	return (error);
}

int
gdi_display_commit_complete(const gdi_display_provider_t *provider,
    uint64_t commit_id, uint32_t status)
{
	gdi_provider_inst_t *p;
	gdi_display_commit_t *commit;

	if (provider == NULL ||
	    (status != GDI_DISPLAY_COMPLETE_OK &&
	    status != GDI_DISPLAY_COMPLETE_ERROR))
		return (EINVAL);

	mutex_enter(&gdi_lock);
	p = gdi_find_provider_by_desc_locked(GDI_PROVIDER_ROLE_DISPLAY,
	    provider);
	if (p == NULL) {
		/* Withdrawn provider: late completion is safely ignored. */
		mutex_exit(&gdi_lock);
		return (0);
	}
	for (commit = list_head(&gdi_display_commits); commit != NULL;
	    commit = list_next(&gdi_display_commits, commit)) {
		if (commit->gdc_provider != p ||
		    (uint64_t)commit->gdc_id != commit_id)
			continue;
		if (commit->gdc_state == GDI_DISPLAY_STATE_ACTIVE &&
		    commit->gdc_provider_active) {
			gdi_display_commit_hold_locked(commit);
			gdi_display_commit_complete_locked(commit,
			    status == GDI_DISPLAY_COMPLETE_OK);
			gdi_display_commit_release_locked(commit);
		}
		break;
	}
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_provider_event_common(gdi_provider_role_t role, const void *desc,
    const gdi_provider_event_t *event)
{
	gdi_provider_inst_t *p;
	int error;

	if (desc == NULL || event == NULL)
		return (EINVAL);
	if (event->gpe_size != sizeof (*event) ||
	    event->gpe_version != GDI_PROVIDER_EVENT_VERSION ||
	    (event->gpe_flags & ~GDI_PROVIDER_EVENT_FLAGS_MASK) != 0 ||
	    event->gpe_reserved[0] != 0 || event->gpe_reserved[1] != 0)
		return (EINVAL);
	if (event->gpe_role != 0 && event->gpe_role != role)
		return (EINVAL);
	if (event->gpe_type < GDI_PROVIDER_EVENT_STATE ||
	    event->gpe_type > GDI_PROVIDER_EVENT_FIRMWARE_RECOVERED)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	p = gdi_find_provider_by_desc_locked(role, desc);
	if (p == NULL) {
		/* Late event from a withdrawn/unregistered provider. */
		mutex_exit(&gdi_lock);
		return (0);
	}
	if (p->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		return (0);
	}
	if (event->gpe_generation != 0 &&
	    event->gpe_generation != p->gpi_role_generation) {
		mutex_exit(&gdi_lock);
		return (ESTALE);
	}
	if ((event->gpe_flags & GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY) != 0) {
		mutex_exit(&gdi_lock);
		return (0);
	}
	error = gdi_provider_role_event_locked(p, event->gpe_type,
	    event->gpe_state, event->gpe_reason, event->gpe_engine);
	mutex_exit(&gdi_lock);
	return (error);
}

int
gdi_accel_provider_event(const gdi_accel_provider_t *provider,
    const gdi_provider_event_t *event)
{
	if (provider == NULL)
		return (EINVAL);
	return (gdi_provider_event_common(GDI_PROVIDER_ROLE_ACCEL,
	    provider, event));
}

int
gdi_display_provider_event(const gdi_display_provider_t *provider,
    const gdi_provider_event_t *event)
{
	if (provider == NULL)
		return (EINVAL);
	return (gdi_provider_event_common(GDI_PROVIDER_ROLE_DISPLAY,
	    provider, event));
}

int
gdi_accel_provider_register(const gdi_accel_provider_t *provider)
{
	if (provider == NULL)
		return (EINVAL);
	if ((provider->gac_flags & ~GDI_ACCEL_PROVIDER_FLAGS_MASK) != 0)
		return (EINVAL);
	return (gdi_provider_register_common(GDI_PROVIDER_ROLE_ACCEL,
	    provider, provider->gac_size, provider->gac_version,
	    sizeof (gdi_accel_provider_t), GDI_ACCEL_PROVIDER_VERSION,
	    provider->gac_name, provider->gac_capabilities,
	    provider->gac_flags, provider->gac_engines,
	    provider->gac_engine_count, provider->gac_ops,
	    provider->gac_priv, NULL));
}

int
gdi_accel_provider_unregister(const gdi_accel_provider_t *provider)
{
	return (gdi_provider_unregister_common(GDI_PROVIDER_ROLE_ACCEL,
	    provider));
}

int
gdi_accel_job_complete(const gdi_accel_provider_t *provider,
    uint64_t job_id, uint32_t status)
{
	gdi_provider_inst_t *p;
	gdi_job_t *job;

	if (provider == NULL ||
	    (status != GDI_ACCEL_COMPLETE_OK &&
	    status != GDI_ACCEL_COMPLETE_ERROR))
		return (EINVAL);

	mutex_enter(&gdi_lock);
	p = gdi_find_provider_by_desc_locked(GDI_PROVIDER_ROLE_ACCEL,
	    provider);
	if (p == NULL) {
		/* Withdrawn provider: late completion is safely ignored. */
		mutex_exit(&gdi_lock);
		return (0);
	}
	for (job = list_head(&gdi_jobs); job != NULL;
	    job = list_next(&gdi_jobs, job)) {
		if (job->gjb_provider != p ||
		    (uint64_t)job->gjb_id != job_id)
			continue;
		if (job->gjb_state == GDI_JOB_STATE_ACTIVE &&
		    job->gjb_provider_active) {
			job->gjb_provider_active = B_FALSE;
			gdi_job_hold_locked(job);
			gdi_job_terminalize_locked(job,
			    status == GDI_ACCEL_COMPLETE_OK ?
			    GDI_JOB_STATE_COMPLETED : GDI_JOB_STATE_ERROR);
			gdi_job_release_locked(job);
		}
		break;
	}
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_memory_domain_validate(const gdi_memory_domain_t *domain)
{
	if (domain == NULL || domain->gmd_size != sizeof (*domain) ||
	    domain->gmd_version != GDI_MEMORY_DOMAIN_VERSION ||
	    domain->gmd_name == NULL || domain->gmd_name[0] == '\0' ||
	    strnlen(domain->gmd_name, GDI_MEMORY_DOMAIN_NAME_MAX) >=
	    GDI_MEMORY_DOMAIN_NAME_MAX)
		return (EINVAL);
	if (domain->gmd_provider != NULL &&
	    (domain->gmd_provider[0] == '\0' ||
	    strnlen(domain->gmd_provider, GDI_PROVIDER_NAME_MAX) >=
	    GDI_PROVIDER_NAME_MAX))
		return (EINVAL);
	if (domain->gmd_owner != GDI_MEMORY_OWNER_CORE &&
	    domain->gmd_owner != GDI_MEMORY_OWNER_DISPLAY &&
	    domain->gmd_owner != GDI_MEMORY_OWNER_ACCEL)
		return (EINVAL);
	if (domain->gmd_capabilities == 0 ||
	    (domain->gmd_capabilities & ~GDI_MEMORY_CAP_ALL) != 0)
		return (EINVAL);
	if ((domain->gmd_import_capabilities & ~GDI_MEMORY_CAP_ALL) != 0 ||
	    domain->gmd_max_bytes == 0 || domain->gmd_max_address == 0 ||
	    domain->gmd_segment_limit == 0 ||
	    (domain->gmd_segment_limit & (PAGESIZE - 1)) != 0 ||
	    domain->gmd_reserved != 0)
		return (EINVAL);
	if ((domain->gmd_iommu_capabilities & ~GDI_MEMORY_IOMMU_ALL) != 0 ||
	    (domain->gmd_iommu_requirements & ~GDI_MEMORY_IOMMU_ALL) != 0 ||
	    (domain->gmd_failure_flags & ~GDI_MEMORY_FAIL_ALL) != 0)
		return (EINVAL);
	if (domain->gmd_alignment != 0 &&
	    (domain->gmd_alignment & (domain->gmd_alignment - 1)) != 0)
		return (EINVAL);
	return (0);
}

static gdi_memory_domain_entry_t *
gdi_find_memory_domain_locked(const gdi_memory_domain_t *domain)
{
	gdi_memory_domain_entry_t *mde;

	for (mde = list_head(&gdi_memory_domains); mde != NULL;
	    mde = list_next(&gdi_memory_domains, mde)) {
		if (mde->gmde_desc == domain)
			return (mde);
	}
	return (NULL);
}

static gdi_memory_domain_entry_t *
gdi_find_memory_domain_by_name_locked(const char *name)
{
	gdi_memory_domain_entry_t *mde;

	for (mde = list_head(&gdi_memory_domains); mde != NULL;
	    mde = list_next(&gdi_memory_domains, mde)) {
		if (strcmp(mde->gmde_name, name) == 0)
			return (mde);
	}
	return (NULL);
}

int
gdi_memory_domain_register(const gdi_memory_domain_t *domain)
{
	gdi_memory_domain_entry_t *mde;
	int error;

	error = gdi_memory_domain_validate(domain);
	if (error != 0)
		return (error);

	mde = kmem_zalloc(sizeof (*mde), KM_SLEEP);
	if (mde == NULL)
		return (ENOMEM);
	list_link_init(&mde->gmde_link);

	mutex_enter(&gdi_lock);
	if (gdi_dip == NULL) {
		error = EBUSY;
		goto fail;
	}
	if (gdi_find_memory_domain_locked(domain) != NULL ||
	    gdi_find_memory_domain_by_name_locked(domain->gmd_name) != NULL) {
		error = EEXIST;
		goto fail;
	}
	mde->gmde_desc = domain;
	mde->gmde_id = gdi_next_domain_id++;
	if (gdi_next_domain_id == 0)
		gdi_next_domain_id = 1;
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
	mde->gmde_ref = 1;
	(void) strlcpy(mde->gmde_name, domain->gmd_name,
	    sizeof (mde->gmde_name));
	if (domain->gmd_provider != NULL) {
		(void) strlcpy(mde->gmde_provider, domain->gmd_provider,
		    sizeof (mde->gmde_provider));
	}
	list_insert_tail(&gdi_memory_domains, mde);
	GDI_SDT5(domain__register, mde->gmde_id, mde->gmde_owner,
	    mde->gmde_capabilities, mde->gmde_max_bytes,
	    mde->gmde_segment_limit);
	mutex_exit(&gdi_lock);
	gdi_domain_kstat_create(mde);
	return (0);

fail:
	mutex_exit(&gdi_lock);
	kmem_free(mde, sizeof (*mde));
	return (error);
}

static void
gdi_memory_domain_maybe_free_locked(gdi_memory_domain_entry_t *mde)
{
	if (mde->gmde_withdrawn && mde->gmde_ref == 0 &&
	    mde->gmde_bo_count == 0 && mde->gmde_attachment_count == 0 &&
	    mde->gmde_bytes == 0)
		kmem_free(mde, sizeof (*mde));
}

int
gdi_memory_domain_unregister(const gdi_memory_domain_t *domain)
{
	gdi_memory_domain_entry_t *mde;
	int error = 0;

	if (domain == NULL)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	mde = gdi_find_memory_domain_locked(domain);
	if (mde == NULL) {
		error = EINVAL;
		mutex_exit(&gdi_lock);
		return (error);
	}
	/*
	 * Withdraw the domain from active lookup immediately.  BOs and
	 * attachments already using it keep the entry and its copied
	 * constraint metadata pinned until their references drain, so the
	 * owning provider module can unload safely.
	 */
	mde->gmde_withdrawn = B_TRUE;
	list_remove(&gdi_memory_domains, mde);
	GDI_SDT4(domain__withdraw, mde->gmde_id, mde->gmde_owner,
	    mde->gmde_bytes, mde->gmde_bo_count);
	mutex_exit(&gdi_lock);
	gdi_domain_kstat_delete(mde);
	mutex_enter(&gdi_lock);
	if (mde->gmde_ref > 0)
		mde->gmde_ref--;
	gdi_memory_domain_maybe_free_locked(mde);
	mutex_exit(&gdi_lock);
	return (0);
}

static uint32_t
gdi_memory_domain_count_locked(uint32_t owner)
{
	gdi_memory_domain_entry_t *mde;
	uint32_t count = 0;

	for (mde = list_head(&gdi_memory_domains); mde != NULL;
	    mde = list_next(&gdi_memory_domains, mde)) {
		if (mde->gmde_owner == owner)
			count++;
	}
	return (count);
}

static void
gdi_open_hold_locked(gdi_open_t *op)
{
	op->go_refcount++;
}

static void
gdi_open_release_locked(gdi_open_t *op)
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
gdi_bo_hold_locked(gdi_bo_t *bo)
{
	bo->gbo_refcount++;
}

static void
gdi_bo_release_locked(gdi_bo_t *bo)
{
	gdi_memory_domain_entry_t *domain;
	gdi_provider_inst_t *provider;
	gdi_open_t *client;

	if (--bo->gbo_refcount != 0)
		return;

	list_remove(&gdi_bos, bo);
	domain = bo->gbo_domain;
	provider = bo->gbo_provider;
	client = bo->gbo_client;
	GDI_SDT5(bo__destroy, bo->gbo_id, bo->gbo_size, bo->gbo_flags,
	    domain->gmde_owner,
	    provider != NULL ? provider->gpi_instance : 0);
	if (provider != NULL && provider->gpi_withdrawn) {
		if (provider->gpi_role_quarantined_bytes >= bo->gbo_size)
			provider->gpi_role_quarantined_bytes -=
			    bo->gbo_size;
		GDI_SDT4(object__release, 1, bo->gbo_id, bo->gbo_size,
		    provider->gpi_instance);
	}
	gdi_zone_accounting_update_locked(bo->gbo_zoneid, bo->gbo_role,
	    -(int64_t)bo->gbo_size, -1);
	if (domain->gmde_bo_count > 0)
		domain->gmde_bo_count--;
	domain->gmde_bytes -= bo->gbo_size;
	if (provider != NULL) {
		if (provider->gpi_bo_count > 0)
			provider->gpi_bo_count--;
		gdi_provider_release_locked(provider);
	}
	client->go_bo_bytes -= bo->gbo_size;
	gdi_bo_bytes -= bo->gbo_size;
	gdi_open_release_locked(client);
	ddi_umem_free(bo->gbo_cookie);
	gdi_memory_domain_maybe_free_locked(domain);
	kmem_free(bo, sizeof (*bo));
}

static gdi_bo_handle_t *
gdi_bo_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_bo_handle_t *gbh;

	for (gbh = list_head(&op->go_bo_handles); gbh != NULL;
	    gbh = list_next(&op->go_bo_handles, gbh)) {
		if (gbh->gbh_handle == handle)
			return (gbh);
	}
	return (NULL);
}

static uint32_t
gdi_bo_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_bo_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gdi_bo_handle_add_locked(gdi_open_t *op, gdi_bo_t *bo, uint32_t rights,
    gdi_bo_handle_t *gbh)
{
	uint32_t handle = gdi_bo_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	gbh->gbh_bo = bo;
	gbh->gbh_open = op;
	gbh->gbh_handle = handle;
	gbh->gbh_rights = rights;
	list_insert_tail(&op->go_bo_handles, gbh);
	bo->gbo_handle_count++;
	gdi_bo_hold_locked(bo);
	return (handle);
}

static void
gdi_bo_handle_remove_locked(gdi_bo_handle_t *gbh)
{
	gdi_bo_t *bo = gbh->gbh_bo;

	list_remove(&gbh->gbh_open->go_bo_handles, gbh);
	if (bo->gbo_handle_count > 0)
		bo->gbo_handle_count--;
	gdi_bo_release_locked(bo);
	kmem_free(gbh, sizeof (*gbh));
}

static gdi_bo_attachment_t *
gdi_bo_attachment_find_locked(gdi_open_t *op, uint32_t id)
{
	gdi_bo_attachment_t *gba;

	for (gba = list_head(&op->go_attachments); gba != NULL;
	    gba = list_next(&op->go_attachments, gba)) {
		if (gba->gba_id == id)
			return (gba);
	}
	return (NULL);
}

static void
gdi_bo_attachment_remove_locked(gdi_bo_attachment_t *gba)
{
	gdi_bo_t *bo = gba->gba_bo;
	gdi_provider_inst_t *provider = gba->gba_provider;
	gdi_memory_domain_entry_t *domain = gba->gba_domain;

	list_remove(&gba->gba_open->go_attachments, gba);
	if (bo->gbo_attachment_count > 0)
		bo->gbo_attachment_count--;
	if (provider->gpi_attachment_count > 0)
		provider->gpi_attachment_count--;
	gdi_provider_release_locked(provider);
	if (domain->gmde_attachment_count > 0)
		domain->gmde_attachment_count--;
	gdi_memory_domain_maybe_free_locked(domain);
	gdi_bo_release_locked(bo);
	kmem_free(gba, sizeof (*gba));
}

static void
gdi_open_bo_cleanup_locked(gdi_open_t *op)
{
	gdi_bo_attachment_t *gba;
	gdi_bo_handle_t *gbh;

	while ((gba = list_head(&op->go_attachments)) != NULL)
		gdi_bo_attachment_remove_locked(gba);
	while ((gbh = list_head(&op->go_bo_handles)) != NULL)
		gdi_bo_handle_remove_locked(gbh);
}

static void
gdi_open_sync_cleanup_locked(gdi_open_t *op)
{
	gdi_sync_handle_t *gsh;

	while ((gsh = list_head(&op->go_sync_handles)) != NULL)
		gdi_sync_handle_remove_locked(gsh);
}

static void
gdi_open_vm_cleanup_locked(gdi_open_t *op)
{
	gdi_vm_handle_t *gvh;

	while ((gvh = list_head(&op->go_vm_handles)) != NULL)
		gdi_vm_handle_remove_locked(gvh);
}

static void
gdi_open_job_cleanup_locked(gdi_open_t *op)
{
	gdi_job_handle_t *gjh;

	while ((gjh = list_head(&op->go_job_handles)) != NULL)
		gdi_job_handle_remove_locked(gjh);
}

static void
gdi_open_queue_cleanup_locked(gdi_open_t *op)
{
	gdi_queue_handle_t *gqh;

	while ((gqh = list_head(&op->go_queue_handles)) != NULL)
		gdi_queue_handle_remove_locked(gqh);
}

static gdi_memory_domain_entry_t *
gdi_default_memory_domain_locked(gdi_provider_inst_t *provider)
{
	gdi_memory_domain_entry_t *mde;
	gdi_memory_domain_entry_t *core = NULL;
	gdi_memory_domain_entry_t *generic = NULL;
	uint32_t owner = gdi_role_memory_owner(provider->gpi_role);

	for (mde = list_head(&gdi_memory_domains); mde != NULL;
	    mde = list_next(&gdi_memory_domains, mde)) {
		if (mde->gmde_owner == owner &&
		    mde->gmde_provider[0] != '\0' &&
		    strcmp(mde->gmde_provider, provider->gpi_name) == 0)
			return (mde);
		if (mde->gmde_owner == owner &&
		    mde->gmde_provider[0] == '\0' && generic == NULL)
			generic = mde;
		if (mde->gmde_owner == GDI_MEMORY_OWNER_CORE && core == NULL)
			core = mde;
	}
	if (generic != NULL)
		return (generic);
	return (core);
}

static boolean_t
gdi_bo_domain_role_allowed(gdi_memory_domain_entry_t *domain,
    gdi_provider_role_t role)
{
	return (domain->gmde_owner == GDI_MEMORY_OWNER_CORE ||
	    domain->gmde_owner == gdi_role_memory_owner(role));
}

static boolean_t
gdi_bo_domains_compatible(gdi_memory_domain_entry_t *source,
    gdi_memory_domain_entry_t *target)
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
gdi_bo_uncharge_locked(gdi_open_t *op, gdi_memory_domain_entry_t *domain,
    uint64_t size)
{
	op->go_bo_bytes -= size;
	domain->gmde_bytes -= size;
	gdi_bo_bytes -= size;
	gdi_open_release_locked(op);
}

static int
gdi_ioc_bo_create(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_bo_create_t ent;
	gdi_open_t *op;
	gdi_memory_domain_entry_t *domain;
	gdi_bo_t *bo;
	gdi_bo_handle_t *gbh;
	gdi_zone_accounting_t *zone_rec;
	uint64_t align;
	uint64_t alloc_size;
	uint64_t zone_current;
	uint64_t zone_limit;
	uint32_t role;
	uint32_t handle;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbc_size != sizeof (ent) ||
	    ent.gbc_version != GDI_BO_VERSION ||
	    ent.gbc_flags != GDI_BO_FLAG_NONE || ent.gbc_reserved[0] != 0 ||
	    ent.gbc_reserved[1] != 0 || ent.gbc_bytes == 0 ||
	    ent.gbc_bytes > GDI_BO_MAX_BYTES ||
	    strnlen(ent.gbc_domain, sizeof (ent.gbc_domain)) >=
	    sizeof (ent.gbc_domain))
		return (EINVAL);
	if (ent.gbc_rights == 0)
		ent.gbc_rights = GDI_EXPORT_BO_RIGHTS;
	if (!gdi_export_type_rights_valid(GDI_EXPORT_TYPE_BO,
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

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		error = ENXIO;
		goto fail;
	}
	if (ent.gbc_domain[0] == '\0')
		domain = gdi_default_memory_domain_locked(op->go_provider);
	else
		domain = gdi_find_memory_domain_by_name_locked(ent.gbc_domain);
	if (domain == NULL) {
		mutex_exit(&gdi_lock);
		error = ENOENT;
		goto fail;
	}
	role = op->go_provider->gpi_role;
	if (!gdi_bo_domain_role_allowed(domain, role)) {
		mutex_exit(&gdi_lock);
		error = EACCES;
		goto fail;
	}

	align = domain->gmde_alignment != 0 ? domain->gmde_alignment : PAGESIZE;
	if (align < PAGESIZE)
		align = PAGESIZE;
	if (align > GDI_BO_MAX_BYTES) {
		mutex_exit(&gdi_lock);
		error = EINVAL;
		goto fail;
	}
	alloc_size = (ent.gbc_bytes + align - 1) & ~(align - 1);
	if (alloc_size > GDI_BO_MAX_BYTES ||
	    alloc_size > domain->gmde_max_address ||
	    op->go_bo_bytes + alloc_size > GDI_BO_CLIENT_MAX_BYTES ||
	    gdi_bo_bytes + alloc_size > GDI_BO_MAX_BYTES ||
	    domain->gmde_bytes + alloc_size > domain->gmde_max_bytes) {
		gdi_limit_denied_locked(op, GDI_DENY_BO,
		    op->go_bo_bytes, GDI_BO_CLIENT_MAX_BYTES);
		mutex_exit(&gdi_lock);
		error = ENOSPC;
		goto fail;
	}
	zone_rec = gdi_zone_accounting_find_locked(op->go_zoneid);
	if (zone_rec == NULL) {
		zone_rec = gdi_zone_accounting_ensure_locked(op->go_zoneid);
		if (zone_rec == NULL) {
			gdi_limit_denied_locked(op, GDI_DENY_BO, 0, 0);
			mutex_exit(&gdi_lock);
			error = ENOSPC;
			goto fail;
		}
	}
	if (!gdi_zone_bo_quota_allowed_locked(zone_rec, role, alloc_size,
	    &zone_current, &zone_limit)) {
		gdi_limit_denied_locked(op, GDI_DENY_BO, zone_current,
		    zone_limit);
		mutex_exit(&gdi_lock);
		error = ENOSPC;
		goto fail;
	}

	op->go_bo_bytes += alloc_size;
	domain->gmde_bytes += alloc_size;
	gdi_bo_bytes += alloc_size;
	gdi_open_hold_locked(op);
	if ((domain->gmde_failure_flags & GDI_MEMORY_FAIL_ALLOC) != 0) {
		gdi_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gdi_lock);
		error = ENOMEM;
		goto fail;
	}
	mutex_exit(&gdi_lock);

	bo->gbo_kvaddr = ddi_umem_alloc(alloc_size, DDI_UMEM_SLEEP,
	    &bo->gbo_cookie);
	if (bo->gbo_kvaddr == NULL) {
		mutex_enter(&gdi_lock);
		gdi_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gdi_lock);
		error = ENOMEM;
		goto fail;
	}
	bzero(bo->gbo_kvaddr, alloc_size);

	mutex_enter(&gdi_lock);
	if (op->go_closed || op->go_provider->gpi_withdrawn) {
		gdi_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gdi_lock);
		ddi_umem_free(bo->gbo_cookie);
		error = ENXIO;
		goto fail;
	}
	handle = gdi_bo_handle_alloc_locked(op);
	if (handle == 0) {
		gdi_bo_uncharge_locked(op, domain, alloc_size);
		mutex_exit(&gdi_lock);
		ddi_umem_free(bo->gbo_cookie);
		error = EMFILE;
		goto fail;
	}

	bo->gbo_id = gdi_next_bo_id++;
	if (gdi_next_bo_id == 0)
		gdi_next_bo_id = 1;
	bo->gbo_requested = ent.gbc_bytes;
	bo->gbo_size = alloc_size;
	bo->gbo_flags = ent.gbc_flags;
	bo->gbo_domain = domain;
	bo->gbo_client = op;
	bo->gbo_zoneid = op->go_zoneid;
	bo->gbo_role = role;
	if (domain->gmde_owner != GDI_MEMORY_OWNER_CORE) {
		bo->gbo_provider = op->go_provider;
		bo->gbo_provider->gpi_bo_count++;
		gdi_provider_hold_locked(bo->gbo_provider);
	}
	list_insert_tail(&gdi_bos, bo);
	domain->gmde_bo_count++;
	gdi_zone_accounting_update_locked(bo->gbo_zoneid, bo->gbo_role,
	    (int64_t)alloc_size, 1);
	GDI_SDT5(bo__create, bo->gbo_id, bo->gbo_size, bo->gbo_flags,
	    domain->gmde_owner, op->go_zoneid);

	gbh->gbh_bo = bo;
	gbh->gbh_open = op;
	gbh->gbh_handle = handle;
	gbh->gbh_rights = ent.gbc_rights;
	list_insert_tail(&op->go_bo_handles, gbh);
	bo->gbo_handle_count = 1;
	bo->gbo_refcount = 1;
	ent.gbc_alloc_size = alloc_size;
	ent.gbc_mmap_offset = GDI_BO_MMAP_OFFSET(handle);
	ent.gbc_handle = handle;
	ent.gbc_object_id = bo->gbo_id;
	(void) strlcpy(ent.gbc_domain, domain->gmde_name,
	    sizeof (ent.gbc_domain));
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gdi_lock);
		gbh = gdi_bo_handle_find_locked(op, handle);
		if (gbh != NULL)
			gdi_bo_handle_remove_locked(gbh);
		gdi_open_release_locked(op);
		mutex_exit(&gdi_lock);
		return (EFAULT);
	}
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (0);

fail:
	kmem_free(bo, sizeof (*bo));
	kmem_free(gbh, sizeof (*gbh));
	return (error);
}

static int
gdi_ioc_bo_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_bo_query_t ent;
	gdi_open_t *op;
	gdi_bo_handle_t *gbh;
	gdi_bo_t *bo;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbq_size != sizeof (ent) ||
	    ent.gbq_version != GDI_BO_VERSION || ent.gbq_reserved[0] != 0 ||
	    ent.gbq_reserved[1] != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	gbh = gdi_bo_handle_find_locked(op, ent.gbq_handle);
	if (gbh == NULL) {
		mutex_exit(&gdi_lock);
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
	ent.gbq_mmap_offset = GDI_BO_MMAP_OFFSET(gbh->gbh_handle);
	(void) strlcpy(ent.gbq_domain, bo->gbo_domain->gmde_name,
	    sizeof (ent.gbq_domain));
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_bo_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_bo_destroy_t ent;
	gdi_open_t *op;
	gdi_bo_handle_t *gbh;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbd_size != sizeof (ent) ||
	    ent.gbd_version != GDI_BO_VERSION || ent.gbd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	gbh = gdi_bo_handle_find_locked(op, ent.gbd_handle);
	if (gbh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_bo_handle_remove_locked(gbh);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_bo_attach(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_bo_attach_t ent;
	gdi_open_t *op;
	gdi_bo_handle_t *gbh;
	gdi_bo_t *bo;
	gdi_memory_domain_entry_t *domain;
	gdi_bo_attachment_t *gba;
	uint32_t id;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gba_size != sizeof (ent) ||
	    ent.gba_version != GDI_BO_VERSION ||
	    (ent.gba_flags & ~GDI_BO_ATTACH_SYNTHETIC_MASK) != 0 ||
	    ent.gba_reserved != 0 ||
	    strnlen(ent.gba_domain, sizeof (ent.gba_domain)) >=
	    sizeof (ent.gba_domain))
		return (EINVAL);

	gba = kmem_zalloc(sizeof (*gba), KM_SLEEP);
	if (gba == NULL)
		return (ENOMEM);
	list_link_init(&gba->gba_link);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENXIO);
	}
	if (((ent.gba_flags & GDI_BO_ATTACH_SYNTHETIC_SCANOUT) != 0 &&
	    op->go_provider->gpi_role != GDI_PROVIDER_ROLE_DISPLAY) ||
	    ((ent.gba_flags & GDI_BO_ATTACH_SYNTHETIC_JOB) != 0 &&
	    op->go_provider->gpi_role != GDI_PROVIDER_ROLE_ACCEL)) {
		mutex_exit(&gdi_lock);
		kmem_free(gba, sizeof (*gba));
		return (EINVAL);
	}
	gbh = gdi_bo_handle_find_locked(op, ent.gba_handle);
	if (gbh == NULL) {
		mutex_exit(&gdi_lock);
		kmem_free(gba, sizeof (*gba));
		return (EBADF);
	}
	bo = gbh->gbh_bo;
	if (ent.gba_domain[0] == '\0')
		domain = gdi_default_memory_domain_locked(op->go_provider);
	else
		domain = gdi_find_memory_domain_by_name_locked(ent.gba_domain);
	if (domain == NULL) {
		mutex_exit(&gdi_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENOENT);
	}
	if (!gdi_bo_domain_role_allowed(domain, op->go_provider->gpi_role)) {
		mutex_exit(&gdi_lock);
		kmem_free(gba, sizeof (*gba));
		return (EACCES);
	}
	if (!gdi_bo_domains_compatible(bo->gbo_domain, domain)) {
		mutex_exit(&gdi_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENOTSUP);
	}
	if ((domain->gmde_failure_flags & GDI_MEMORY_FAIL_ATTACH) != 0) {
		mutex_exit(&gdi_lock);
		kmem_free(gba, sizeof (*gba));
		return (ENOMEM);
	}

	id = gdi_next_attachment_id++;
	if (gdi_next_attachment_id == 0)
		gdi_next_attachment_id = 1;
	gba->gba_bo = bo;
	gba->gba_open = op;
	gba->gba_provider = op->go_provider;
	gba->gba_domain = domain;
	gba->gba_flags = ent.gba_flags;
	gba->gba_id = id;
	list_insert_tail(&op->go_attachments, gba);
	bo->gbo_attachment_count++;
	op->go_provider->gpi_attachment_count++;
	gdi_provider_hold_locked(op->go_provider);
	domain->gmde_attachment_count++;
	gdi_bo_hold_locked(bo);
	ent.gba_attachment_id = id;
	ent.gba_object_id = bo->gbo_id;
	(void) strlcpy(ent.gba_domain, domain->gmde_name,
	    sizeof (ent.gba_domain));
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gdi_lock);
		gba = gdi_bo_attachment_find_locked(op, id);
		if (gba != NULL)
			gdi_bo_attachment_remove_locked(gba);
		gdi_open_release_locked(op);
		mutex_exit(&gdi_lock);
		return (EFAULT);
	}
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_bo_detach(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_bo_detach_t ent;
	gdi_open_t *op;
	gdi_bo_attachment_t *gba;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbx_size != sizeof (ent) ||
	    ent.gbx_version != GDI_BO_VERSION || ent.gbx_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	gba = gdi_bo_attachment_find_locked(op, ent.gbx_attachment_id);
	if (gba == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOENT);
	}
	gdi_bo_attachment_remove_locked(gba);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_bo_accounting(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_bo_accounting_t ent;
	gdi_open_t *op;
	gdi_memory_domain_entry_t *domain;
	gdi_provider_role_t role;
	gdi_bo_handle_t *gbh;
	gdi_bo_attachment_t *gba;
	gdi_bo_t *bo;
	uint32_t count;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gbz_size != sizeof (ent) ||
	    ent.gbz_version != GDI_BO_VERSION ||
	    ent.gbz_zone_bytes != 0 || ent.gbz_zone_bos != 0 ||
	    ent.gbz_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	role = op->go_provider->gpi_role;
	if (ent.gbz_domain[0] == '\0')
		domain = gdi_default_memory_domain_locked(op->go_provider);
	else
		domain = gdi_find_memory_domain_by_name_locked(ent.gbz_domain);
	if (domain == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOENT);
	}
	if (!gdi_bo_domain_role_allowed(domain, role)) {
		mutex_exit(&gdi_lock);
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
	for (bo = list_head(&gdi_bos); bo != NULL;
	    bo = list_next(&gdi_bos, bo)) {
		count++;
		if (bo->gbo_domain != domain)
			continue;
		ent.gbz_domain_mappings += bo->gbo_mapping_count;
	}

	ent.gbz_client_bytes = op->go_bo_bytes;
	ent.gbz_domain_bytes = domain->gmde_bytes;
	ent.gbz_domain_bos = domain->gmde_bo_count;
	ent.gbz_domain_attachments = domain->gmde_attachment_count;
	ent.gbz_global_bytes = gdi_bo_bytes;
	ent.gbz_global_bos = count;
	gdi_zone_accounting_lookup_locked(op->go_zoneid,
	    &ent.gbz_zone_bytes, &ent.gbz_zone_bos);
	(void) strlcpy(ent.gbz_domain, domain->gmde_name,
	    sizeof (ent.gbz_domain));
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_zone_accounting(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_zone_accounting_t ent;
	gdi_open_t *op;
	gdi_zone_accounting_t rec;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gza_size != sizeof (ent) ||
	    ent.gza_version != GDI_ZONE_ACCOUNTING_VERSION ||
	    ent.gza_flags != GDI_ZONE_ACCOUNTING_FLAG_NONE ||
	    ent.gza_reserved[0] != 0 || ent.gza_reserved[1] != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	if (ent.gza_zoneid != 0 &&
	    ent.gza_zoneid != (uint32_t)op->go_zoneid) {
		mutex_exit(&gdi_lock);
		return (EACCES);
	}
	gdi_zone_accounting_get_locked(op->go_zoneid, &rec);
	(void) memset(&ent, 0, sizeof (ent));
	ent.gza_size = sizeof (ent);
	ent.gza_version = GDI_ZONE_ACCOUNTING_VERSION;
	ent.gza_zoneid = (uint32_t)op->go_zoneid;
	ent.gza_flags = GDI_ZONE_ACCOUNTING_FLAG_NONE;
	ent.gza_bo_bytes = rec.gza_bo_bytes;
	ent.gza_bo_limit_bytes = gdi_zone_policy.gzp_max_bytes;
	ent.gza_display_bo_bytes = rec.gza_display_bo_bytes;
	ent.gza_display_bo_limit_bytes =
	    gdi_zone_policy.gzp_display_max_bytes;
	ent.gza_accel_bo_bytes = rec.gza_accel_bo_bytes;
	ent.gza_accel_bo_limit_bytes =
	    gdi_zone_policy.gzp_accel_max_bytes;
	ent.gza_bo_count = rec.gza_bo_count;
	ent.gza_bo_limit_count = gdi_zone_policy.gzp_max_bos;
	ent.gza_display_bo_count = rec.gza_display_bo_count;
	ent.gza_display_bo_limit_count =
	    gdi_zone_policy.gzp_display_max_bos;
	ent.gza_accel_bo_count = rec.gza_accel_bo_count;
	ent.gza_accel_bo_limit_count =
	    gdi_zone_policy.gzp_accel_max_bos;
	ent.gza_delegation_count = rec.gza_delegation_count;
	ent.gza_delegation_limit_count =
	    gdi_zone_policy.gzp_max_delegations;
	ent.gza_denied_bo = rec.gza_denied_bo;
	ent.gza_denied_delegation = rec.gza_denied_delegation;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static void
gdi_sync_hold_locked(gdi_sync_t *s)
{
	s->gsy_refcount++;
}

static void
gdi_sync_free_locked(gdi_sync_t *s)
{
	gdi_provider_inst_t *provider = s->gsy_provider;

	ASSERT(!s->gsy_timer_pending);
	list_remove(&gdi_syncs, s);
	if (gdi_sync_count > 0)
		gdi_sync_count--;
	if (provider != NULL) {
		if (provider->gpi_sync_count > 0)
			provider->gpi_sync_count--;
		gdi_provider_release_locked(provider);
	}
	kmem_free(s, sizeof (*s));
}

static void
gdi_sync_release_locked(gdi_sync_t *s)
{
	ASSERT(s->gsy_refcount > 0);
	if (--s->gsy_refcount == 0)
		gdi_sync_free_locked(s);
}

static void
gdi_sync_notify_locked(gdi_sync_t *s)
{
	GDI_SDT5(fence__signal, s->gsy_id, s->gsy_kind,
	    s->gsy_signaled ? 1U : 0U, s->gsy_error ? 1U : 0U,
	    s->gsy_last_signaled);
	cv_broadcast(&gdi_sync_cv);
	pollwakeup(&s->gsy_pollhead, POLLIN);
}

static void
gdi_sync_error_locked(gdi_sync_t *s)
{
	if (s->gsy_error)
		return;
	if (s->gsy_kind == GDI_SYNC_KIND_FENCE && s->gsy_signaled)
		return;
	s->gsy_error = B_TRUE;
	gdi_sync_notify_locked(s);
}

static void
gdi_sync_timer(void *arg)
{
	gdi_sync_t *s = arg;

	mutex_enter(&gdi_lock);
	if (s->gsy_timer_pending) {
		s->gsy_timer_pending = B_FALSE;
		if (!s->gsy_error && !s->gsy_signaled) {
			s->gsy_signaled = B_TRUE;
			gdi_sync_notify_locked(s);
		}
		gdi_job_progress_locked();
		gdi_display_progress_locked();
		gdi_sync_release_locked(s);
	}
	mutex_exit(&gdi_lock);
}

static gdi_sync_handle_t *
gdi_sync_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_sync_handle_t *gsh;

	for (gsh = list_head(&op->go_sync_handles); gsh != NULL;
	    gsh = list_next(&op->go_sync_handles, gsh)) {
		if (gsh->gsh_handle == handle)
			return (gsh);
	}
	return (NULL);
}

static uint32_t
gdi_sync_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_sync_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gdi_sync_handle_count_locked(gdi_open_t *op)
{
	gdi_sync_handle_t *gsh;
	uint32_t count = 0;

	for (gsh = list_head(&op->go_sync_handles); gsh != NULL;
	    gsh = list_next(&op->go_sync_handles, gsh))
		count++;
	return (count);
}

static uint32_t
gdi_sync_handle_add_locked(gdi_open_t *op, gdi_sync_t *s, uint32_t rights,
    gdi_sync_handle_t *gsh)
{
	uint32_t handle = gdi_sync_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	gsh->gsh_sync = s;
	gsh->gsh_open = op;
	gsh->gsh_handle = handle;
	gsh->gsh_rights = rights;
	list_insert_tail(&op->go_sync_handles, gsh);
	s->gsy_handle_count++;
	gdi_sync_hold_locked(s);
	return (handle);
}

static void
gdi_sync_handle_remove_locked(gdi_sync_handle_t *gsh)
{
	gdi_sync_t *s = gsh->gsh_sync;

	list_remove(&gsh->gsh_open->go_sync_handles, gsh);
	if (s->gsy_handle_count > 0)
		s->gsy_handle_count--;
	gdi_sync_release_locked(s);
	kmem_free(gsh, sizeof (*gsh));
}

static uint32_t
gdi_sync_status_locked(gdi_sync_t *s)
{
	if (s->gsy_error)
		return (GDI_SYNC_STATUS_ERROR);
	if (s->gsy_kind == GDI_SYNC_KIND_TIMELINE)
		return (s->gsy_last_signaled > 0 ?
		    GDI_SYNC_STATUS_SIGNALED : GDI_SYNC_STATUS_UNSIGNALED);
	return (s->gsy_signaled ?
	    GDI_SYNC_STATUS_SIGNALED : GDI_SYNC_STATUS_UNSIGNALED);
}

static boolean_t
gdi_sync_terminal_locked(gdi_sync_t *s)
{
	if (s->gsy_kind == GDI_SYNC_KIND_TIMELINE)
		return (s->gsy_last_signaled > 0);
	return (s->gsy_signaled);
}

static boolean_t
gdi_sync_entry_satisfied_locked(gdi_sync_t *s, uint64_t point)
{
	if (s->gsy_kind == GDI_SYNC_KIND_TIMELINE)
		return (s->gsy_last_signaled >= point);
	return (s->gsy_signaled);
}

static int
gdi_ioc_sync_create(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_sync_create_t ent;
	gdi_open_t *op;
	gdi_sync_t *s;
	gdi_sync_handle_t *gsh;
	uint32_t handle;
	uint64_t us;
	clock_t ticks;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gsc_size != sizeof (ent) ||
	    ent.gsc_version != GDI_SYNC_VERSION ||
	    (ent.gsc_kind != GDI_SYNC_KIND_FENCE &&
	    ent.gsc_kind != GDI_SYNC_KIND_BINARY &&
	    ent.gsc_kind != GDI_SYNC_KIND_TIMELINE) ||
	    (ent.gsc_flags & ~GDI_SYNC_FLAG_TEST_MASK) != 0 ||
	    ent.gsc_reserved0 != 0 || ent.gsc_reserved1 != 0)
		return (EINVAL);
	if (ent.gsc_rights == 0)
		ent.gsc_rights = GDI_EXPORT_FENCE_RIGHTS;
	if (!gdi_export_type_rights_valid(GDI_EXPORT_TYPE_FENCE,
	    ent.gsc_rights))
		return (EINVAL);
	if ((ent.gsc_flags & GDI_SYNC_FLAG_TEST_DELAYED) != 0) {
		if (ent.gsc_kind != GDI_SYNC_KIND_FENCE ||
		    ent.gsc_signal_delay_ns == 0 ||
		    ent.gsc_signal_delay_ns > GDI_SYNC_DELAY_MAX_NS)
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

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		error = ENXIO;
		goto fail;
	}
	if (gdi_sync_handle_count_locked(op) >= GDI_SYNC_MAX_PER_CLIENT ||
	    gdi_sync_count >= GDI_SYNC_MAX_GLOBAL) {
		gdi_limit_denied_locked(op, GDI_DENY_SYNC,
		    gdi_sync_count, GDI_SYNC_MAX_GLOBAL);
		mutex_exit(&gdi_lock);
		error = ENOSPC;
		goto fail;
	}
	handle = gdi_sync_handle_alloc_locked(op);
	if (handle == 0) {
		mutex_exit(&gdi_lock);
		error = EMFILE;
		goto fail;
	}

	s->gsy_id = gdi_next_sync_id++;
	if (gdi_next_sync_id == 0)
		gdi_next_sync_id = 1;
	s->gsy_kind = ent.gsc_kind;
	s->gsy_flags = ent.gsc_flags;
	s->gsy_delay_ns = ent.gsc_signal_delay_ns;
	s->gsy_provider = op->go_provider;
	s->gsy_provider->gpi_sync_count++;
	gdi_provider_hold_locked(s->gsy_provider);
	list_insert_tail(&gdi_syncs, s);
	gdi_sync_count++;
	GDI_SDT4(fence__create, s->gsy_id, s->gsy_kind, s->gsy_flags,
	    op->go_provider->gpi_instance);

	gsh->gsh_sync = s;
	gsh->gsh_open = op;
	gsh->gsh_handle = handle;
	gsh->gsh_rights = ent.gsc_rights;
	list_insert_tail(&op->go_sync_handles, gsh);
	s->gsy_handle_count = 1;
	gdi_sync_hold_locked(s);

	if ((ent.gsc_flags & GDI_SYNC_FLAG_TEST_DELAYED) != 0) {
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
		gdi_sync_hold_locked(s);
		s->gsy_timer_id = timeout(gdi_sync_timer, s, ticks);
	}

	ent.gsc_handle = handle;
	ent.gsc_object_id = s->gsy_id;
	ent.gsc_signal_delay_ns = s->gsy_delay_ns;
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gdi_lock);
		gsh = gdi_sync_handle_find_locked(op, handle);
		if (gsh != NULL)
			gdi_sync_handle_remove_locked(gsh);
		gdi_open_release_locked(op);
		mutex_exit(&gdi_lock);
		return (EFAULT);
	}
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (0);

fail:
	kmem_free(s, sizeof (*s));
	kmem_free(gsh, sizeof (*gsh));
	return (error);
}

static int
gdi_ioc_sync_signal(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_sync_signal_t ent;
	gdi_open_t *op;
	gdi_sync_handle_t *gsh;
	gdi_sync_t *s;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gss_size != sizeof (ent) ||
	    ent.gss_version != GDI_SYNC_VERSION || ent.gss_flags != 0 ||
	    ent.gss_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto out;
	}
	gsh = gdi_sync_handle_find_locked(op, ent.gss_handle);
	if (gsh == NULL) {
		error = EBADF;
		goto out;
	}
	if ((gsh->gsh_rights & GDI_EXPORT_RIGHT_SIGNAL) == 0) {
		error = EACCES;
		goto out;
	}
	s = gsh->gsh_sync;
	switch (s->gsy_kind) {
	case GDI_SYNC_KIND_FENCE:
		/* Kernel-certified; never user-signalled. */
		error = EACCES;
		break;
	case GDI_SYNC_KIND_BINARY:
		if (ent.gss_point != 0) {
			error = EINVAL;
		} else if (s->gsy_error) {
			error = EIO;
		} else if (!s->gsy_signaled) {
			s->gsy_signaled = B_TRUE;
			gdi_sync_notify_locked(s);
			gdi_job_progress_locked();
			gdi_display_progress_locked();
		}
		break;
	case GDI_SYNC_KIND_TIMELINE:
		if (ent.gss_point == 0 ||
		    ent.gss_point <= s->gsy_last_signaled) {
			error = EINVAL;
		} else if (s->gsy_error) {
			error = EIO;
		} else {
			s->gsy_last_signaled = ent.gss_point;
			if (ent.gss_point > s->gsy_pending)
				s->gsy_pending = ent.gss_point;
			gdi_sync_notify_locked(s);
			gdi_job_progress_locked();
			gdi_display_progress_locked();
		}
		break;
	default:
		error = EINVAL;
		break;
	}

out:
	mutex_exit(&gdi_lock);
	return (error);
}

static int
gdi_ioc_sync_reset(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_sync_signal_t ent;
	gdi_open_t *op;
	gdi_sync_handle_t *gsh;
	gdi_sync_t *s;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gss_size != sizeof (ent) ||
	    ent.gss_version != GDI_SYNC_VERSION || ent.gss_flags != 0 ||
	    ent.gss_point != 0 || ent.gss_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto out;
	}
	gsh = gdi_sync_handle_find_locked(op, ent.gss_handle);
	if (gsh == NULL) {
		error = EBADF;
		goto out;
	}
	if ((gsh->gsh_rights & GDI_EXPORT_RIGHT_SIGNAL) == 0) {
		error = EACCES;
		goto out;
	}
	s = gsh->gsh_sync;
	if (s->gsy_kind != GDI_SYNC_KIND_BINARY) {
		error = EINVAL;
	} else if (s->gsy_error) {
		error = EIO;
	} else if (s->gsy_signaled) {
		s->gsy_signaled = B_FALSE;
		gdi_sync_notify_locked(s);
	}

out:
	mutex_exit(&gdi_lock);
	return (error);
}

static int
gdi_ioc_sync_error(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_sync_signal_t ent;
	gdi_open_t *op;
	gdi_sync_handle_t *gsh;
	gdi_sync_t *s;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gss_size != sizeof (ent) ||
	    ent.gss_version != GDI_SYNC_VERSION || ent.gss_flags != 0 ||
	    ent.gss_point != 0 || ent.gss_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto out;
	}
	gsh = gdi_sync_handle_find_locked(op, ent.gss_handle);
	if (gsh == NULL) {
		error = EBADF;
		goto out;
	}
	if ((gsh->gsh_rights & GDI_EXPORT_RIGHT_SIGNAL) == 0) {
		error = EACCES;
		goto out;
	}
	s = gsh->gsh_sync;
	if (s->gsy_kind == GDI_SYNC_KIND_FENCE) {
		error = EACCES;
	} else {
		gdi_sync_error_locked(s);
		gdi_job_progress_locked();
		gdi_display_progress_locked();
	}

out:
	mutex_exit(&gdi_lock);
	return (error);
}

static int
gdi_ioc_sync_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_sync_query_t ent;
	gdi_open_t *op;
	gdi_sync_handle_t *gsh;
	gdi_sync_t *s;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gsq_size != sizeof (ent) ||
	    ent.gsq_version != GDI_SYNC_VERSION ||
	    ent.gsq_reserved0 != 0 || ent.gsq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	gsh = gdi_sync_handle_find_locked(op, ent.gsq_handle);
	if (gsh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	s = gsh->gsh_sync;
	ent.gsq_kind = s->gsy_kind;
	ent.gsq_status = gdi_sync_status_locked(s);
	ent.gsq_point = s->gsy_last_signaled;
	ent.gsq_pending = s->gsy_pending;
	if (s->gsy_kind != GDI_SYNC_KIND_TIMELINE && s->gsy_signaled)
		ent.gsq_point = 1;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_sync_wait(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_sync_wait_t ent;
	gdi_open_t *op;
	gdi_sync_handle_t *gsh;
	gdi_sync_t *syncs[GDI_SYNC_WAIT_MAX];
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
	    ent.gsw_version != GDI_SYNC_VERSION ||
	    (ent.gsw_flags != GDI_SYNC_WAIT_ANY &&
	    ent.gsw_flags != GDI_SYNC_WAIT_ALL) ||
	    ent.gsw_count == 0 || ent.gsw_count > GDI_SYNC_WAIT_MAX ||
	    ent.gsw_reserved0 != 0 || ent.gsw_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	for (i = 0; i < ent.gsw_count; i++) {
		if (ent.gsw_entries[i].gswe_reserved != 0) {
			error = EINVAL;
			break;
		}
		gsh = gdi_sync_handle_find_locked(op,
		    ent.gsw_entries[i].gswe_handle);
		if (gsh == NULL) {
			error = EBADF;
			break;
		}
		if ((gsh->gsh_rights & GDI_EXPORT_RIGHT_WAIT) == 0) {
			error = EACCES;
			break;
		}
		if (gsh->gsh_sync->gsy_kind != GDI_SYNC_KIND_TIMELINE &&
		    ent.gsw_entries[i].gswe_point != 0) {
			error = EINVAL;
			break;
		}
		syncs[i] = gsh->gsh_sync;
	}
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	for (i = 0; i < ent.gsw_count; i++)
		gdi_sync_hold_locked(syncs[i]);

	infinite = (ent.gsw_timeout_ns == GDI_SYNC_WAIT_INFINITE);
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
			if (gdi_sync_entry_satisfied_locked(syncs[i],
			    ent.gsw_entries[i].gswe_point)) {
				if (!any_sat)
					first_sat = i;
				any_sat = B_TRUE;
			} else {
				all_sat = B_FALSE;
			}
		}
		if (ent.gsw_flags == GDI_SYNC_WAIT_ANY) {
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
			if (cv_wait_sig(&gdi_sync_cv, &gdi_lock) == 0) {
				error = EINTR;
				break;
			}
		} else {
			clock_t rv = cv_timedwait_sig(&gdi_sync_cv, &gdi_lock,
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

	GDI_SDT5(fence__wait, syncs[0]->gsy_id, ent.gsw_count,
	    ent.gsw_flags, error, ent.gsw_timeout_ns);
	for (i = 0; i < ent.gsw_count; i++)
		gdi_sync_release_locked(syncs[i]);
	mutex_exit(&gdi_lock);

	if (error != 0)
		return (error);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_sync_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_sync_destroy_t ent;
	gdi_open_t *op;
	gdi_sync_handle_t *gsh;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gsd_size != sizeof (ent) ||
	    ent.gsd_version != GDI_SYNC_VERSION || ent.gsd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	gsh = gdi_sync_handle_find_locked(op, ent.gsd_handle);
	if (gsh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_sync_handle_remove_locked(gsh);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_open_accel_role_locked(gdi_open_t *op)
{
	if (op == NULL || op->go_closed || op->go_provider == NULL)
		return (ENXIO);
	if (op->go_provider->gpi_role != GDI_PROVIDER_ROLE_ACCEL)
		return (ENOTTY);
	return (0);
}

static void
gdi_vm_hold_locked(gdi_vm_t *vm)
{
	vm->gvm_refcount++;
}

static void
gdi_vm_provider_destroy_locked(gdi_vm_t *vm, boolean_t force)
{
	gdi_provider_inst_t *provider = vm->gvm_provider;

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
gdi_vm_free_locked(gdi_vm_t *vm)
{
	gdi_vm_mapping_t *m;
	gdi_provider_inst_t *provider = vm->gvm_provider;

	gdi_vm_provider_destroy_locked(vm, B_FALSE);
	while ((m = list_head(&vm->gvm_mappings)) != NULL) {
		list_remove(&vm->gvm_mappings, m);
		if (vm->gvm_mapping_count > 0)
			vm->gvm_mapping_count--;
		vm->gvm_bound_bytes -= m->gvmm_length;
		gdi_bo_release_locked(m->gvmm_bo);
		kmem_free(m, sizeof (*m));
	}
	list_destroy(&vm->gvm_mappings);
	list_remove(&gdi_vms, vm);
	GDI_SDT4(vm__destroy, vm->gvm_id, vm->gvm_va_size,
	    vm->gvm_mapping_count, vm->gvm_bound_bytes);
	if (provider != NULL)
		gdi_provider_release_locked(provider);
	if (gdi_vm_count > 0)
		gdi_vm_count--;
	kmem_free(vm, sizeof (*vm));
}

static void
gdi_vm_release_locked(gdi_vm_t *vm)
{
	ASSERT(vm->gvm_refcount > 0);
	if (--vm->gvm_refcount == 0)
		gdi_vm_free_locked(vm);
}

static gdi_vm_handle_t *
gdi_vm_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_vm_handle_t *gvh;

	for (gvh = list_head(&op->go_vm_handles); gvh != NULL;
	    gvh = list_next(&op->go_vm_handles, gvh)) {
		if (gvh->gvh_handle == handle)
			return (gvh);
	}
	return (NULL);
}

static uint32_t
gdi_vm_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_vm_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static void
gdi_vm_handle_remove_locked(gdi_vm_handle_t *gvh)
{
	gdi_vm_t *vm = gvh->gvh_vm;

	list_remove(&gvh->gvh_open->go_vm_handles, gvh);
	if (vm->gvm_handle_count > 0)
		vm->gvm_handle_count--;
	gdi_vm_release_locked(vm);
	kmem_free(gvh, sizeof (*gvh));
}

static uint32_t
gdi_vm_handle_count_locked(gdi_open_t *op)
{
	gdi_vm_handle_t *gvh;
	uint32_t count = 0;

	for (gvh = list_head(&op->go_vm_handles); gvh != NULL;
	    gvh = list_next(&op->go_vm_handles, gvh)) {
		count++;
	}
	return (count);
}

static int
gdi_ioc_vm_create(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_vm_create_t ent;
	gdi_open_t *op;
	gdi_vm_t *vm;
	gdi_vm_handle_t *gvh;
	uint32_t handle;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvc_size != sizeof (ent) ||
	    ent.gvc_version != GDI_VM_VERSION || ent.gvc_flags != 0 ||
	    ent.gvc_reserved0 != 0 || ent.gvc_reserved1 != 0 ||
	    ent.gvc_va_size == 0 ||
	    ent.gvc_va_size > GDI_VM_MAX_VA_SIZE ||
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

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}
	if (gdi_vm_handle_count_locked(op) >= GDI_VM_MAX_PER_CLIENT ||
	    gdi_vm_count >= GDI_VM_MAX_GLOBAL) {
		gdi_limit_denied_locked(op, GDI_DENY_VM,
		    gdi_vm_count, GDI_VM_MAX_GLOBAL);
		error = ENOSPC;
		goto fail;
	}
	handle = gdi_vm_handle_alloc_locked(op);
	if (handle == 0) {
		error = EMFILE;
		goto fail;
	}

	list_create(&vm->gvm_mappings, sizeof (gdi_vm_mapping_t),
	    offsetof(gdi_vm_mapping_t, gvmm_link));
	vm->gvm_id = gdi_next_vm_id++;
	if (gdi_next_vm_id == 0)
		gdi_next_vm_id = 1;
	vm->gvm_va_size = ent.gvc_va_size;
	vm->gvm_provider = op->go_provider;
	gdi_provider_hold_locked(vm->gvm_provider);
	if (vm->gvm_provider->gpi_has_ops &&
	    vm->gvm_provider->gpi_ops.gao_vm_create != NULL) {
		error = vm->gvm_provider->gpi_ops.gao_vm_create(
		    vm->gvm_provider->gpi_priv, (uint64_t)vm->gvm_id,
		    vm->gvm_va_size);
		if (error != 0) {
			gdi_provider_release_locked(vm->gvm_provider);
			vm->gvm_provider = NULL;
			list_destroy(&vm->gvm_mappings);
			goto fail;
		}
	}
	vm->gvm_refcount = 1;
	list_insert_tail(&gdi_vms, vm);
	gdi_vm_count++;
	GDI_SDT5(vm__create, vm->gvm_id, vm->gvm_va_size,
	    op->go_provider->gpi_instance, op->go_zoneid,
	    op->go_provider->gpi_role);

	gvh->gvh_vm = vm;
	gvh->gvh_open = op;
	gvh->gvh_handle = handle;
	list_insert_tail(&op->go_vm_handles, gvh);
	vm->gvm_handle_count = 1;

	ent.gvc_handle = handle;
	ent.gvc_object_id = vm->gvm_id;
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gdi_lock);
		gvh = gdi_vm_handle_find_locked(op, handle);
		if (gvh != NULL)
			gdi_vm_handle_remove_locked(gvh);
		gdi_open_release_locked(op);
		mutex_exit(&gdi_lock);
		return (EFAULT);
	}
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (0);

fail:
	mutex_exit(&gdi_lock);
	kmem_free(vm, sizeof (*vm));
	kmem_free(gvh, sizeof (*gvh));
	return (error);
}

static int
gdi_ioc_vm_bind(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_vm_bind_t ent;
	gdi_open_t *op;
	gdi_vm_handle_t *gvh;
	gdi_vm_t *vm;
	gdi_bo_handle_t *gbh;
	gdi_bo_t *bo;
	gdi_vm_mapping_t *map;
	gdi_vm_mapping_t *m;
	gdi_vm_mapping_t *next;
	uint32_t overlaps = 0;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvb_size != sizeof (ent) ||
	    ent.gvb_version != GDI_VM_VERSION ||
	    (ent.gvb_prot & ~GDI_VM_PROT_MASK) != 0 ||
	    ent.gvb_prot == GDI_VM_PROT_NONE ||
	    (ent.gvb_flags & ~GDI_VM_BIND_FLAGS_MASK) != 0 ||
	    ent.gvb_reserved0 != 0 || ent.gvb_reserved1 != 0 ||
	    ent.gvb_length == 0 ||
	    (ent.gvb_va & (PAGESIZE - 1)) != 0 ||
	    (ent.gvb_length & (PAGESIZE - 1)) != 0)
		return (EINVAL);

	map = kmem_zalloc(sizeof (*map), KM_SLEEP);
	if (map == NULL)
		return (ENOMEM);
	list_link_init(&map->gvmm_link);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}
	gvh = gdi_vm_handle_find_locked(op, ent.gvb_vm_handle);
	if (gvh == NULL) {
		error = EBADF;
		goto fail;
	}
	gbh = gdi_bo_handle_find_locked(op, ent.gvb_bo_handle);
	if (gbh == NULL) {
		error = EBADF;
		goto fail;
	}
	if (((ent.gvb_prot & GDI_VM_PROT_READ) != 0 &&
	    (gbh->gbh_rights & GDI_EXPORT_RIGHT_READ) == 0) ||
	    ((ent.gvb_prot & GDI_VM_PROT_WRITE) != 0 &&
	    (gbh->gbh_rights & GDI_EXPORT_RIGHT_WRITE) == 0)) {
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
	for (m = list_head(&vm->gvm_mappings); m != NULL; m = next) {
		next = list_next(&vm->gvm_mappings, m);
		if (ent.gvb_va >= m->gvmm_va + m->gvmm_length ||
		    m->gvmm_va >= ent.gvb_va + ent.gvb_length)
			continue;
		if ((ent.gvb_flags & GDI_VM_BIND_REPLACE) == 0) {
			error = EEXIST;
			goto fail;
		}
		overlaps++;
	}
	if (vm->gvm_mapping_count - overlaps >= GDI_VM_MAX_MAPPINGS) {
		gdi_limit_denied_locked(op, GDI_DENY_VM,
		    vm->gvm_mapping_count, GDI_VM_MAX_MAPPINGS);
		error = ENOSPC;
		goto fail;
	}

	map->gvmm_id = gdi_next_vm_mapping_id++;
	if (gdi_next_vm_mapping_id == 0)
		gdi_next_vm_mapping_id = 1;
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
		gdi_bo_release_locked(m->gvmm_bo);
		kmem_free(m, sizeof (*m));
	}
	list_insert_tail(&vm->gvm_mappings, map);
	vm->gvm_mapping_count++;
	vm->gvm_bound_bytes += ent.gvb_length;
	gdi_bo_hold_locked(bo);
	GDI_SDT5(vm__bind, vm->gvm_id, bo->gbo_id, map->gvmm_id,
	    ent.gvb_va, ent.gvb_length);
	ent.gvb_mapping_id = map->gvmm_id;
	mutex_exit(&gdi_lock);
	return (0);

fail:
	mutex_exit(&gdi_lock);
	kmem_free(map, sizeof (*map));
	return (error);
}

static int
gdi_ioc_vm_unbind(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_vm_unbind_t ent;
	gdi_open_t *op;
	gdi_vm_handle_t *gvh;
	gdi_vm_t *vm;
	gdi_vm_mapping_t *m;
	gdi_vm_mapping_t *next;
	uint32_t removed = 0;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvu_size != sizeof (ent) ||
	    ent.gvu_version != GDI_VM_VERSION || ent.gvu_reserved0 != 0 ||
	    ent.gvu_length == 0 ||
	    (ent.gvu_va & (PAGESIZE - 1)) != 0 ||
	    (ent.gvu_length & (PAGESIZE - 1)) != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gvh = gdi_vm_handle_find_locked(op, ent.gvu_vm_handle);
	if (gvh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	vm = gvh->gvh_vm;
	if (ent.gvu_va >= vm->gvm_va_size ||
	    ent.gvu_length > vm->gvm_va_size - ent.gvu_va) {
		mutex_exit(&gdi_lock);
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
		mutex_exit(&gdi_lock);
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
			mutex_exit(&gdi_lock);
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
		GDI_SDT4(vm__unbind, vm->gvm_id, m->gvmm_id,
		    m->gvmm_va, m->gvmm_length);
		gdi_bo_release_locked(m->gvmm_bo);
		kmem_free(m, sizeof (*m));
	}
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_vm_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_vm_query_t ent;
	gdi_open_t *op;
	gdi_vm_handle_t *gvh;
	gdi_vm_t *vm;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvq_size != sizeof (ent) ||
	    ent.gvq_version != GDI_VM_VERSION || ent.gvq_reserved0 != 0 ||
	    ent.gvq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gvh = gdi_vm_handle_find_locked(op, ent.gvq_handle);
	if (gvh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	vm = gvh->gvh_vm;
	ent.gvq_object_id = vm->gvm_id;
	ent.gvq_va_size = vm->gvm_va_size;
	ent.gvq_mappings = vm->gvm_mapping_count;
	ent.gvq_bound_bytes = vm->gvm_bound_bytes;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_vm_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_vm_destroy_t ent;
	gdi_open_t *op;
	gdi_vm_handle_t *gvh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gvd_size != sizeof (ent) ||
	    ent.gvd_version != GDI_VM_VERSION || ent.gvd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gvh = gdi_vm_handle_find_locked(op, ent.gvd_handle);
	if (gvh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_vm_handle_remove_locked(gvh);
	mutex_exit(&gdi_lock);
	return (0);
}

static void
gdi_queue_hold_locked(gdi_queue_t *q)
{
	q->gqu_refcount++;
}

static void
gdi_queue_free_locked(gdi_queue_t *q)
{
	gdi_provider_inst_t *provider = q->gqu_provider;

	GDI_SDT4(queue__destroy, q->gqu_id, q->gqu_engine,
	    q->gqu_depth, q->gqu_skips);
	list_remove(&gdi_queues, q);
	if (provider != NULL)
		gdi_provider_release_locked(provider);
	if (gdi_queue_count > 0)
		gdi_queue_count--;
	kmem_free(q, sizeof (*q));
}

static void
gdi_queue_release_locked(gdi_queue_t *q)
{
	ASSERT(q->gqu_refcount > 0);
	if (--q->gqu_refcount == 0)
		gdi_queue_free_locked(q);
}

static gdi_queue_handle_t *
gdi_queue_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_queue_handle_t *gqh;

	for (gqh = list_head(&op->go_queue_handles); gqh != NULL;
	    gqh = list_next(&op->go_queue_handles, gqh)) {
		if (gqh->gqh_handle == handle)
			return (gqh);
	}
	return (NULL);
}

static uint32_t
gdi_queue_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_queue_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gdi_queue_handle_count_locked(gdi_open_t *op)
{
	gdi_queue_handle_t *gqh;
	uint32_t count = 0;

	for (gqh = list_head(&op->go_queue_handles); gqh != NULL;
	    gqh = list_next(&op->go_queue_handles, gqh)) {
		count++;
	}
	return (count);
}

static void
gdi_queue_handle_remove_locked(gdi_queue_handle_t *gqh)
{
	gdi_queue_t *q = gqh->gqh_queue;

	list_remove(&gqh->gqh_open->go_queue_handles, gqh);
	if (q->gqu_handle_count > 0)
		q->gqu_handle_count--;
	if (q->gqu_handle_count == 0)
		q->gqu_detached = B_TRUE;
	gdi_queue_release_locked(q);
	kmem_free(gqh, sizeof (*gqh));
}

static uint32_t
gdi_queue_pending_locked(gdi_queue_t *q)
{
	gdi_job_t *job;
	uint32_t count = 0;

	for (job = list_head(&gdi_jobs); job != NULL;
	    job = list_next(&gdi_jobs, job)) {
		if (job->gjb_queue != q)
			continue;
		if (job->gjb_state == GDI_JOB_STATE_PENDING ||
		    job->gjb_state == GDI_JOB_STATE_ACTIVE)
			count++;
	}
	return (count);
}

static gdi_engine_desc_t *
gdi_provider_engine_locked(gdi_provider_inst_t *provider, uint32_t engine_id)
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
gdi_ioc_engine_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_engine_query_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	uint32_t i;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.geq_size != sizeof (ent) ||
	    ent.geq_version != GDI_QUEUE_VERSION || ent.geq_reserved0 != 0 ||
	    ent.geq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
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
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_queue_create(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_queue_create_t ent;
	gdi_open_t *op;
	gdi_queue_t *q;
	gdi_queue_handle_t *gqh;
	gdi_engine_desc_t *engine;
	uint32_t handle;
	uint32_t depth;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gqc_size != sizeof (ent) ||
	    ent.gqc_version != GDI_QUEUE_VERSION ||
	    (ent.gqc_flags & ~GDI_QUEUE_FLAGS_MASK) != 0 ||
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

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}
	engine = gdi_provider_engine_locked(op->go_provider, ent.gqc_engine);
	if (engine == NULL) {
		error = ENOENT;
		goto fail;
	}
	if (ent.gqc_priority >= engine->ged_priorities) {
		error = EINVAL;
		goto fail;
	}
	if (ent.gqc_priority != 0 &&
	    !gdi_open_has_delegation_locked(op, op->go_provider,
	    GDI_DELEGATION_CAP_HIGH_PRIORITY)) {
		error = EACCES;
		goto fail;
	}
	depth = ent.gqc_depth != 0 ? ent.gqc_depth :
	    engine->ged_max_queue_depth;
	if (depth == 0 || depth > engine->ged_max_queue_depth) {
		error = EINVAL;
		goto fail;
	}
	if (gdi_queue_handle_count_locked(op) >= GDI_QUEUE_MAX_PER_CLIENT ||
	    gdi_queue_count >= GDI_QUEUE_MAX_GLOBAL) {
		gdi_limit_denied_locked(op, GDI_DENY_QUEUE,
		    gdi_queue_count, GDI_QUEUE_MAX_GLOBAL);
		error = ENOSPC;
		goto fail;
	}
	handle = gdi_queue_handle_alloc_locked(op);
	if (handle == 0) {
		error = EMFILE;
		goto fail;
	}

	q->gqu_id = gdi_next_queue_id++;
	if (gdi_next_queue_id == 0)
		gdi_next_queue_id = 1;
	q->gqu_engine = ent.gqc_engine;
	q->gqu_priority = ent.gqc_priority;
	q->gqu_depth = depth;
	q->gqu_provider = op->go_provider;
	gdi_provider_hold_locked(q->gqu_provider);
	q->gqu_refcount = 1;
	q->gqu_detached = B_FALSE;
	list_insert_tail(&gdi_queues, q);
	gdi_queue_count++;
	GDI_SDT5(queue__create, q->gqu_id, q->gqu_engine,
	    q->gqu_priority, q->gqu_depth,
	    op->go_provider->gpi_instance);

	gqh->gqh_queue = q;
	gqh->gqh_open = op;
	gqh->gqh_handle = handle;
	list_insert_tail(&op->go_queue_handles, gqh);
	q->gqu_handle_count = 1;

	ent.gqc_handle = handle;
	ent.gqc_object_id = q->gqu_id;
	ent.gqc_depth = depth;
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		mutex_enter(&gdi_lock);
		gqh = gdi_queue_handle_find_locked(op, handle);
		if (gqh != NULL)
			gdi_queue_handle_remove_locked(gqh);
		gdi_open_release_locked(op);
		mutex_exit(&gdi_lock);
		return (EFAULT);
	}
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (0);

fail:
	mutex_exit(&gdi_lock);
	kmem_free(q, sizeof (*q));
	kmem_free(gqh, sizeof (*gqh));
	return (error);
}

static int
gdi_ioc_queue_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_queue_query_t ent;
	gdi_open_t *op;
	gdi_queue_handle_t *gqh;
	gdi_queue_t *q;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gqq_size != sizeof (ent) ||
	    ent.gqq_version != GDI_QUEUE_VERSION ||
	    ent.gqq_reserved[0] != 0 || ent.gqq_reserved[1] != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gqh = gdi_queue_handle_find_locked(op, ent.gqq_handle);
	if (gqh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	q = gqh->gqh_queue;
	ent.gqq_object_id = q->gqu_id;
	ent.gqq_engine = q->gqu_engine;
	ent.gqq_priority = q->gqu_priority;
	ent.gqq_depth = q->gqu_depth;
	ent.gqq_pending = gdi_queue_pending_locked(q);
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_queue_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_queue_destroy_t ent;
	gdi_open_t *op;
	gdi_queue_handle_t *gqh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gqd_size != sizeof (ent) ||
	    ent.gqd_version != GDI_QUEUE_VERSION || ent.gqd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gqh = gdi_queue_handle_find_locked(op, ent.gqd_handle);
	if (gqh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_queue_handle_remove_locked(gqh);
	mutex_exit(&gdi_lock);
	return (0);
}

static void
gdi_job_hold_locked(gdi_job_t *job)
{
	job->gjb_refcount++;
}

static void
gdi_job_free_locked(gdi_job_t *job)
{
	uint32_t i;
	gdi_provider_inst_t *provider = job->gjb_provider;

	list_remove(&gdi_jobs, job);
	for (i = 0; i < job->gjb_dep_count; i++)
		gdi_sync_release_locked(job->gjb_deps[i]);
	if (job->gjb_fence != NULL)
		gdi_sync_release_locked(job->gjb_fence);
	if (job->gjb_bo != NULL)
		gdi_bo_release_locked(job->gjb_bo);
	if (job->gjb_cmd_bo != NULL)
		gdi_bo_release_locked(job->gjb_cmd_bo);
	if (job->gjb_vm != NULL)
		gdi_vm_release_locked(job->gjb_vm);
	if (job->gjb_queue != NULL)
		gdi_queue_release_locked(job->gjb_queue);
	if (provider != NULL)
		gdi_provider_release_locked(provider);
	if (gdi_job_count > 0)
		gdi_job_count--;
	kmem_free(job, sizeof (*job));
}

static void
gdi_job_release_locked(gdi_job_t *job)
{
	ASSERT(job->gjb_refcount > 0);
	if (--job->gjb_refcount == 0)
		gdi_job_free_locked(job);
}

static void
gdi_job_terminalize_locked(gdi_job_t *job, uint32_t state)
{
	if (job->gjb_state == GDI_JOB_STATE_COMPLETED ||
	    job->gjb_state == GDI_JOB_STATE_ERROR ||
	    job->gjb_state == GDI_JOB_STATE_CANCELED)
		return;
	/*
	 * Drop pending delay/timeout timer references immediately.  If a
	 * callback is already pending on gdi_lock, untimeout returns -1 and
	 * that callback releases its own reference after seeing the job in a
	 * terminal state.
	 */
	if (job->gjb_timer_pending) {
		if (untimeout(job->gjb_timer_id) != -1) {
			job->gjb_timer_pending = B_FALSE;
			gdi_job_release_locked(job);
		}
	}
	if (job->gjb_timeout_pending) {
		if (untimeout(job->gjb_timeout_id) != -1) {
			job->gjb_timeout_pending = B_FALSE;
			gdi_job_release_locked(job);
		}
	}
	if (job->gjb_provider_active) {
		job->gjb_provider_active = B_FALSE;
		if (job->gjb_provider->gpi_has_ops &&
		    job->gjb_provider->gpi_ops.gao_cancel != NULL)
			job->gjb_provider->gpi_ops.gao_cancel(
			    job->gjb_provider->gpi_priv,
			    (uint64_t)job->gjb_id);
	}
	job->gjb_state = state;
	GDI_SDT5(job__complete, job->gjb_id, state,
	    job->gjb_flags,
	    job->gjb_provider != NULL ? job->gjb_provider->gpi_instance : 0,
	    job->gjb_fence != NULL ? job->gjb_fence->gsy_id : 0);
	if (job->gjb_fence != NULL) {
		if (state != GDI_JOB_STATE_COMPLETED) {
			gdi_sync_error_locked(job->gjb_fence);
		} else if (!job->gjb_fence->gsy_error &&
		    !job->gjb_fence->gsy_signaled) {
			job->gjb_fence->gsy_signaled = B_TRUE;
			gdi_sync_notify_locked(job->gjb_fence);
		}
	}
	gdi_job_release_locked(job);
	gdi_scheduler_dispatch_locked();
	gdi_display_progress_locked();
}

static void
gdi_job_timer(void *arg)
{
	gdi_job_t *job = arg;

	mutex_enter(&gdi_lock);
	if (job->gjb_timer_pending) {
		job->gjb_timer_pending = B_FALSE;
		if (job->gjb_state == GDI_JOB_STATE_ACTIVE) {
			gdi_job_terminalize_locked(job,
			    (job->gjb_flags & (GDI_JOB_FLAG_TEST_FAIL |
			    GDI_JOB_FLAG_TEST_FAULT)) != 0 ?
			    GDI_JOB_STATE_ERROR : GDI_JOB_STATE_COMPLETED);
		}
		gdi_job_release_locked(job);
	}
	mutex_exit(&gdi_lock);
}

static void
gdi_job_timeout_cb(void *arg)
{
	gdi_job_t *job = arg;

	mutex_enter(&gdi_lock);
	if (job->gjb_timeout_pending) {
		job->gjb_timeout_pending = B_FALSE;
		if (job->gjb_state == GDI_JOB_STATE_PENDING ||
		    job->gjb_state == GDI_JOB_STATE_ACTIVE) {
			GDI_SDT4(job__timeout, job->gjb_id, job->gjb_state,
			    job->gjb_timeout_ns,
			    job->gjb_provider != NULL ?
			    job->gjb_provider->gpi_instance : 0);
			gdi_job_terminalize_locked(job,
			    GDI_JOB_STATE_ERROR);
		}
		gdi_job_release_locked(job);
	}
	mutex_exit(&gdi_lock);
}

static void
gdi_job_arm_timeout_locked(gdi_job_t *job)
{
	uint64_t us;
	clock_t ticks;

	if (job->gjb_timeout_ns == 0 || job->gjb_timeout_pending ||
	    (job->gjb_state != GDI_JOB_STATE_PENDING &&
	    job->gjb_state != GDI_JOB_STATE_ACTIVE))
		return;
	us = (job->gjb_timeout_ns + 999ULL) / 1000ULL;
	if (us == 0)
		us = 1;
	ticks = drv_usectohz((clock_t)us);
	if (ticks <= 0)
		ticks = 1;
	job->gjb_timeout_pending = B_TRUE;
	gdi_job_hold_locked(job);
	job->gjb_timeout_id = timeout(gdi_job_timeout_cb, job, ticks);
}

static void
gdi_job_activate_locked(gdi_job_t *job)
{
	uint64_t us;
	clock_t ticks;
	uint32_t engine_id;
	int error;

	job->gjb_state = GDI_JOB_STATE_ACTIVE;
	GDI_SDT5(job__dispatch, job->gjb_id,
	    job->gjb_provider->gpi_instance,
	    job->gjb_queue != NULL ? job->gjb_queue->gqu_engine :
	    (job->gjb_provider->gpi_engine_count != 0 ?
	    job->gjb_provider->gpi_engines[0].ged_id : 0),
	    job->gjb_queue != NULL ? job->gjb_queue->gqu_id : 0,
	    job->gjb_state);
	if (job->gjb_provider->gpi_role_state != GDI_ROLE_STATE_ONLINE) {
		gdi_job_terminalize_locked(job, GDI_JOB_STATE_ERROR);
		return;
	}
	if (job->gjb_provider->gpi_has_ops) {
		if (job->gjb_queue != NULL)
			engine_id = job->gjb_queue->gqu_engine;
		else
			engine_id =
			    job->gjb_provider->gpi_engines[0].ged_id;
		job->gjb_provider_active = B_TRUE;
		if (job->gjb_provider->gpi_ops.gao_submit_job != NULL) {
			gdi_accel_job_desc_t desc;

			(void) memset(&desc, 0, sizeof (desc));
			desc.gajd_size = sizeof (desc);
			desc.gajd_version = GDI_ACCEL_JOB_DESC_VERSION;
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
			if (job->gjb_cmd_bo != NULL) {
				desc.gajd_cmd_bo_id =
				    job->gjb_cmd_bo->gbo_id;
				desc.gajd_cmd_bo_size =
				    job->gjb_cmd_bo->gbo_size;
				desc.gajd_cmd_bo_kvaddr =
				    job->gjb_cmd_bo->gbo_kvaddr;
				desc.gajd_cmd_mapping_id =
				    job->gjb_cmd_mapping_id;
				desc.gajd_cmd_va = job->gjb_cmd_va;
				desc.gajd_cmd_length =
				    job->gjb_cmd_length;
				desc.gajd_cmd_offset =
				    job->gjb_cmd_va -
				    job->gjb_cmd_mapping_va;
				desc.gajd_cmd_prot = job->gjb_cmd_prot;
				desc.gajd_cmd_flags = job->gjb_cmd_flags;
			}
			error = job->gjb_provider->gpi_ops.gao_submit_job(
			    job->gjb_provider->gpi_priv, &desc);
		} else {
			error = job->gjb_provider->gpi_ops.gao_submit(
			    job->gjb_provider->gpi_priv,
			    (uint64_t)job->gjb_id, engine_id,
			    job->gjb_flags, job->gjb_delay_ns);
		}
		if (error == 0) {
			gdi_job_arm_timeout_locked(job);
			return;
		}
		job->gjb_provider_active = B_FALSE;
		gdi_job_terminalize_locked(job, GDI_JOB_STATE_ERROR);
		return;
	}
	if ((job->gjb_flags & GDI_JOB_FLAG_TEST_STUCK) != 0) {
		gdi_job_arm_timeout_locked(job);
		return;
	}
	if ((job->gjb_flags & GDI_JOB_FLAG_TEST_DELAYED) != 0) {
		us = (job->gjb_delay_ns + 999ULL) / 1000ULL;
		if (us == 0)
			us = 1;
		ticks = drv_usectohz((clock_t)us);
		if (ticks <= 0)
			ticks = 1;
		job->gjb_timer_pending = B_TRUE;
		gdi_job_hold_locked(job);
		job->gjb_timer_id = timeout(gdi_job_timer, job, ticks);
		gdi_job_arm_timeout_locked(job);
		return;
	}
	gdi_job_terminalize_locked(job,
	    (job->gjb_flags & (GDI_JOB_FLAG_TEST_FAIL |
	    GDI_JOB_FLAG_TEST_FAULT)) != 0 ?
	    GDI_JOB_STATE_ERROR : GDI_JOB_STATE_COMPLETED);
}

static boolean_t
gdi_job_deps_satisfied_locked(gdi_job_t *job)
{
	uint32_t i;

	for (i = 0; i < job->gjb_dep_count; i++) {
		if (job->gjb_deps[i]->gsy_error)
			return (B_FALSE);
		if (!gdi_sync_entry_satisfied_locked(job->gjb_deps[i],
		    job->gjb_dep_points[i]))
			return (B_FALSE);
	}
	return (B_TRUE);
}

static boolean_t
gdi_queue_software_scheduled_locked(gdi_queue_t *q)
{
	gdi_engine_desc_t *engine;

	engine = gdi_provider_engine_locked(q->gqu_provider, q->gqu_engine);
	if (engine == NULL)
		return (B_FALSE);
	return ((engine->ged_capabilities &
	    GDI_ENGINE_CAP_SOFTWARE_SCHED) != 0);
}

static uint32_t
gdi_engine_active_locked(gdi_provider_inst_t *provider, uint32_t engine_id)
{
	gdi_job_t *job;
	uint32_t count = 0;

	for (job = list_head(&gdi_jobs); job != NULL;
	    job = list_next(&gdi_jobs, job)) {
		if (job->gjb_state != GDI_JOB_STATE_ACTIVE ||
		    job->gjb_queue == NULL)
			continue;
		if (job->gjb_queue->gqu_provider != provider ||
		    job->gjb_queue->gqu_engine != engine_id)
			continue;
		count++;
	}
	return (count);
}

static gdi_job_t *
gdi_queue_head_locked(gdi_queue_t *q)
{
	gdi_job_t *job;
	gdi_job_t *head = NULL;

	for (job = list_head(&gdi_jobs); job != NULL;
	    job = list_next(&gdi_jobs, job)) {
		if (job->gjb_queue != q)
			continue;
		if (job->gjb_state != GDI_JOB_STATE_PENDING &&
		    job->gjb_state != GDI_JOB_STATE_ACTIVE)
			continue;
		if (head == NULL || job->gjb_seq < head->gjb_seq)
			head = job;
	}
	return (head);
}

static boolean_t
gdi_queue_runnable_locked(gdi_queue_t *q, gdi_job_t **jobp)
{
	gdi_engine_desc_t *engine;
	gdi_job_t *head;

	head = gdi_queue_head_locked(q);
	if (head == NULL || head->gjb_state != GDI_JOB_STATE_PENDING)
		return (B_FALSE);
	engine = gdi_provider_engine_locked(q->gqu_provider, q->gqu_engine);
	if (engine == NULL ||
	    (engine->ged_capabilities & GDI_ENGINE_CAP_SOFTWARE_SCHED) == 0)
		return (B_FALSE);
	if (gdi_engine_active_locked(q->gqu_provider, q->gqu_engine) >=
	    engine->ged_max_active)
		return (B_FALSE);
	if (!gdi_job_deps_satisfied_locked(head))
		return (B_FALSE);
	*jobp = head;
	return (B_TRUE);
}

static boolean_t
gdi_scheduler_dispatch_once_locked(void)
{
	gdi_queue_t *q;
	gdi_queue_t *best = NULL;
	gdi_job_t *job;
	gdi_job_t *best_job = NULL;
	gdi_engine_desc_t *engine;
	uint32_t eff;
	uint32_t best_eff = 0;
	uint64_t best_last = 0;

	for (q = list_head(&gdi_queues); q != NULL;
	    q = list_next(&gdi_queues, q)) {
		job = NULL;
		if (!gdi_queue_runnable_locked(q, &job))
			continue;
		engine = gdi_provider_engine_locked(q->gqu_provider,
		    q->gqu_engine);
		eff = q->gqu_priority +
		    (uint32_t)(q->gqu_skips / GDI_SCHED_AGING_SKIPS);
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
	for (q = list_head(&gdi_queues); q != NULL;
	    q = list_next(&gdi_queues, q)) {
		if (q == best || q->gqu_provider != best->gqu_provider ||
		    q->gqu_engine != best->gqu_engine)
			continue;
		job = NULL;
		if (gdi_queue_runnable_locked(q, &job))
			q->gqu_skips++;
	}
	best->gqu_skips = 0;
	best->gqu_last_dispatch = ++gdi_sched_dispatch_seq;
	gdi_job_hold_locked(best_job);
	gdi_job_activate_locked(best_job);
	gdi_job_release_locked(best_job);
	return (B_TRUE);
}

static void
gdi_scheduler_dispatch_locked(void)
{
	if (gdi_scheduler_active) {
		gdi_scheduler_rerun = B_TRUE;
		return;
	}
	gdi_scheduler_active = B_TRUE;
	for (;;) {
		gdi_scheduler_rerun = B_FALSE;
		if (!gdi_scheduler_dispatch_once_locked() &&
		    !gdi_scheduler_rerun)
			break;
	}
	gdi_scheduler_active = B_FALSE;
}

static void
gdi_job_progress_locked(void)
{
	gdi_job_t *job;
	uint32_t i;
	boolean_t progressed;
	boolean_t all_sat;
	boolean_t any_err;

	do {
		progressed = B_FALSE;
		for (job = list_head(&gdi_jobs); job != NULL;
		    job = list_next(&gdi_jobs, job)) {
			if (job->gjb_state != GDI_JOB_STATE_PENDING)
				continue;
			all_sat = B_TRUE;
			any_err = B_FALSE;
			for (i = 0; i < job->gjb_dep_count; i++) {
				if (job->gjb_deps[i]->gsy_error)
					any_err = B_TRUE;
				if (!gdi_sync_entry_satisfied_locked(
				    job->gjb_deps[i],
				    job->gjb_dep_points[i]))
					all_sat = B_FALSE;
			}
			if (!any_err && !all_sat)
				continue;
			GDI_SDT5(job__dependency, job->gjb_id,
			    job->gjb_dep_count, all_sat ? 1U : 0U,
			    any_err ? 1U : 0U, job->gjb_state);
			if (!any_err && job->gjb_queue != NULL &&
			    gdi_queue_software_scheduled_locked(
			    job->gjb_queue))
				continue;
			gdi_job_hold_locked(job);
			if (any_err)
				gdi_job_terminalize_locked(job,
				    GDI_JOB_STATE_ERROR);
			else
				gdi_job_activate_locked(job);
			gdi_job_release_locked(job);
			progressed = B_TRUE;
			break;
		}
	} while (progressed);
	gdi_scheduler_dispatch_locked();
}

static void
gdi_jobs_terminalize_provider_locked(gdi_provider_inst_t *provider)
{
	gdi_job_t *job;
	boolean_t found;

	do {
		found = B_FALSE;
		for (job = list_head(&gdi_jobs); job != NULL;
		    job = list_next(&gdi_jobs, job)) {
			if (job->gjb_provider != provider)
				continue;
			if (job->gjb_state != GDI_JOB_STATE_PENDING &&
			    job->gjb_state != GDI_JOB_STATE_ACTIVE)
				continue;
			gdi_job_hold_locked(job);
			gdi_job_terminalize_locked(job,
			    GDI_JOB_STATE_ERROR);
			gdi_job_release_locked(job);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static gdi_job_handle_t *
gdi_job_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_job_handle_t *gjh;

	for (gjh = list_head(&op->go_job_handles); gjh != NULL;
	    gjh = list_next(&op->go_job_handles, gjh)) {
		if (gjh->gjh_handle == handle)
			return (gjh);
	}
	return (NULL);
}

static gdi_job_handle_t *
gdi_job_handle_find_token_locked(gdi_open_t *op, uint64_t token)
{
	gdi_job_handle_t *gjh;

	for (gjh = list_head(&op->go_job_handles); gjh != NULL;
	    gjh = list_next(&op->go_job_handles, gjh)) {
		if (gjh->gjh_job->gjb_token == token)
			return (gjh);
	}
	return (NULL);
}

static uint32_t
gdi_job_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_job_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gdi_job_handle_count_locked(gdi_open_t *op)
{
	gdi_job_handle_t *gjh;
	uint32_t count = 0;

	for (gjh = list_head(&op->go_job_handles); gjh != NULL;
	    gjh = list_next(&op->go_job_handles, gjh)) {
		count++;
	}
	return (count);
}

static uint32_t
gdi_sync_handle_for_sync_locked(gdi_open_t *op, gdi_sync_t *s)
{
	gdi_sync_handle_t *gsh;

	for (gsh = list_head(&op->go_sync_handles); gsh != NULL;
	    gsh = list_next(&op->go_sync_handles, gsh)) {
		if (gsh->gsh_sync == s)
			return (gsh->gsh_handle);
	}
	return (0);
}

static void
gdi_job_handle_remove_locked(gdi_job_handle_t *gjh)
{
	gdi_job_t *job = gjh->gjh_job;

	list_remove(&gjh->gjh_open->go_job_handles, gjh);
	if (job->gjb_handle_count > 0)
		job->gjb_handle_count--;
	gdi_job_release_locked(job);
	kmem_free(gjh, sizeof (*gjh));
}

static int
gdi_ioc_job_submit(dev_t dev, intptr_t arg, int mode, cred_t *cr)
{
	gdi_ioc_job_submit_t ent;
	gdi_open_t *op;
	gdi_job_t *job;
	gdi_sync_t *fence;
	gdi_sync_handle_t *fsh;
	gdi_job_handle_t *gjh;
	gdi_job_handle_t *existing;
	gdi_vm_handle_t *gvh = NULL;
	gdi_bo_handle_t *gbh = NULL;
	gdi_bo_handle_t *gc_bh = NULL;
	gdi_vm_mapping_t *jmap = NULL;
	gdi_vm_mapping_t *cmap = NULL;
	gdi_vm_mapping_t *vm_map;
	gdi_queue_handle_t *gqh = NULL;
	gdi_queue_t *queue = NULL;
	gdi_engine_desc_t *engine;
	gdi_sync_handle_t *dsh;
	uint32_t handle;
	uint32_t fence_handle;
	uint32_t i;
	boolean_t command;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	command = (ent.gjs_flags & GDI_JOB_FLAG_COMMAND) != 0;
	if (ent.gjs_size != sizeof (ent) ||
	    ent.gjs_version != GDI_JOB_VERSION ||
	    (ent.gjs_flags & ~GDI_JOB_FLAGS_MASK) != 0 ||
	    ent.gjs_dep_count > GDI_JOB_MAX_DEPS ||
	    ent.gjs_reserved1 != 0 || ent.gjs_token == 0 ||
	    ent.gjs_timeout_ns > GDI_JOB_TIMEOUT_MAX_NS ||
	    ent.gjs_cmd_reserved != 0 ||
	    (ent.gjs_cmd_flags & ~GDI_COMMAND_FLAGS_MASK) != 0)
		return (EINVAL);
	if (command) {
		if ((ent.gjs_flags & GDI_JOB_FLAG_TEST_MASK) != 0 ||
		    ent.gjs_vm_handle == 0 ||
		    ent.gjs_queue_handle == 0 ||
		    ent.gjs_cmd_bo_handle == 0 ||
		    ent.gjs_cmd_length == 0 ||
		    ent.gjs_cmd_length > GDI_COMMAND_MAX_LENGTH ||
		    (ent.gjs_cmd_length & (GDI_COMMAND_ALIGNMENT - 1)) != 0 ||
		    (ent.gjs_cmd_va & (GDI_COMMAND_ALIGNMENT - 1)) != 0 ||
		    ent.gjs_cmd_va > UINT64_MAX - ent.gjs_cmd_length)
			return (EINVAL);
	} else if (ent.gjs_cmd_bo_handle != 0 ||
	    ent.gjs_cmd_flags != 0 || ent.gjs_cmd_va != 0 ||
	    ent.gjs_cmd_length != 0) {
		return (EINVAL);
	}
	if ((ent.gjs_flags & GDI_JOB_FLAG_TEST_STUCK) != 0 &&
	    (ent.gjs_flags & (GDI_JOB_FLAG_TEST_DELAYED |
	    GDI_JOB_FLAG_TEST_FAIL | GDI_JOB_FLAG_TEST_FAULT |
	    GDI_JOB_FLAG_TEST_SUBMIT_FAIL)) != 0)
		return (EINVAL);
	if ((ent.gjs_flags & GDI_JOB_FLAG_TEST_FAULT) != 0 &&
	    (ent.gjs_flags & ~GDI_JOB_FLAG_TEST_FAULT) != 0)
		return (EINVAL);
	if ((ent.gjs_flags & GDI_JOB_FLAG_TEST_SUBMIT_FAIL) != 0 &&
	    (ent.gjs_flags & ~GDI_JOB_FLAG_TEST_SUBMIT_FAIL) != 0)
		return (EINVAL);
	if ((ent.gjs_flags & GDI_JOB_FLAG_TEST_DELAYED) != 0) {
		if (ent.gjs_signal_delay_ns == 0 ||
		    ent.gjs_signal_delay_ns > GDI_JOB_DELAY_MAX_NS)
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

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0)
		goto fail;
	if (op->go_provider->gpi_withdrawn) {
		error = ENXIO;
		goto fail;
	}
	if (((command ? (op->go_provider->gpi_accel_flags &
	    GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND) :
	    (op->go_provider->gpi_accel_flags &
	    GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT)) == 0) &&
	    drv_priv(cr) != 0) {
		error = EACCES;
		goto fail;
	}

	/*
	 * Idempotent retry: a live job handle for the same token means the
	 * job was already accepted (for example, result copyout failed).
	 * Return the existing acceptance instead of submitting duplicate work.
	 */
	existing = gdi_job_handle_find_token_locked(op, ent.gjs_token);
	if (existing != NULL) {
		job = existing->gjh_job;
		ent.gjs_job_handle = existing->gjh_handle;
		ent.gjs_job_id = job->gjb_id;
		ent.gjs_fence_handle = gdi_sync_handle_for_sync_locked(op,
		    job->gjb_fence);
		ent.gjs_fence_id = job->gjb_fence->gsy_id;
		ent.gjs_state = job->gjb_state;
		mutex_exit(&gdi_lock);
		kmem_free(fence, sizeof (*fence));
		kmem_free(fsh, sizeof (*fsh));
		kmem_free(gjh, sizeof (*gjh));
		if (ddi_copyout(&ent, (void *)arg, sizeof (ent),
		    mode) != 0)
			return (EFAULT);
		return (0);
	}

	if (gdi_job_handle_count_locked(op) >= GDI_JOB_MAX_PER_CLIENT ||
	    gdi_job_count >= GDI_JOB_MAX_GLOBAL) {
		gdi_limit_denied_locked(op, GDI_DENY_JOB,
		    gdi_job_count, GDI_JOB_MAX_GLOBAL);
		error = ENOSPC;
		goto fail;
	}
	if (ent.gjs_vm_handle != 0) {
		gvh = gdi_vm_handle_find_locked(op, ent.gjs_vm_handle);
		if (gvh == NULL) {
			error = EBADF;
			goto fail;
		}
	}
	if (ent.gjs_bo_handle != 0) {
		gbh = gdi_bo_handle_find_locked(op, ent.gjs_bo_handle);
		if (gbh == NULL) {
			error = EBADF;
			goto fail;
		}
	}
	if (ent.gjs_cmd_bo_handle != 0) {
		gc_bh = gdi_bo_handle_find_locked(op,
		    ent.gjs_cmd_bo_handle);
		if (gc_bh == NULL) {
			error = EBADF;
			goto fail;
		}
	}
	if (gvh != NULL && gbh != NULL) {
		gdi_vm_mapping_t *fallback = NULL;

		for (vm_map = list_head(&gvh->gvh_vm->gvm_mappings);
		    vm_map != NULL;
		    vm_map = list_next(&gvh->gvh_vm->gvm_mappings,
		    vm_map)) {
			if (vm_map->gvmm_bo != gbh->gbh_bo)
				continue;
			if (fallback == NULL)
				fallback = vm_map;
			if ((vm_map->gvmm_prot & GDI_VM_PROT_WRITE) != 0) {
				jmap = vm_map;
				break;
			}
		}
		if (jmap == NULL)
			jmap = fallback;
		if (jmap == NULL) {
			error = ENOENT;
			goto fail;
		}
	}
	if (command) {
		if (gvh == NULL || gc_bh == NULL) {
			error = ENOENT;
			goto fail;
		}
		for (vm_map = list_head(&gvh->gvh_vm->gvm_mappings);
		    vm_map != NULL;
		    vm_map = list_next(&gvh->gvh_vm->gvm_mappings,
		    vm_map)) {
			uint64_t off;

			if (vm_map->gvmm_bo != gc_bh->gbh_bo)
				continue;
			if (ent.gjs_cmd_va < vm_map->gvmm_va)
				continue;
			off = ent.gjs_cmd_va - vm_map->gvmm_va;
			if (off > vm_map->gvmm_length ||
			    ent.gjs_cmd_length >
			    vm_map->gvmm_length - off)
				continue;
			if ((vm_map->gvmm_prot & GDI_VM_PROT_READ) == 0)
				continue;
			cmap = vm_map;
			break;
		}
		if (cmap == NULL) {
			error = ENOENT;
			goto fail;
		}
	}
	if (ent.gjs_queue_handle != 0) {
		gqh = gdi_queue_handle_find_locked(op,
		    ent.gjs_queue_handle);
		if (gqh == NULL || gqh->gqh_queue->gqu_detached) {
			error = EBADF;
			goto fail;
		}
		queue = gqh->gqh_queue;
		if (gdi_queue_pending_locked(queue) >= queue->gqu_depth) {
			gdi_limit_denied_locked(op, GDI_DENY_QUEUE,
			    gdi_queue_pending_locked(queue),
			    queue->gqu_depth);
			error = ENOSPC;
			goto fail;
		}
		if (command) {
			engine = gdi_provider_engine_locked(queue->gqu_provider,
			    queue->gqu_engine);
			if (engine == NULL) {
				error = ENOENT;
				goto fail;
			}
			if ((engine->ged_capabilities &
			    GDI_ENGINE_CAP_USER_COMMAND) == 0) {
				error = EOPNOTSUPP;
				goto fail;
			}
		}
	}
	for (i = 0; i < ent.gjs_dep_count; i++) {
		dsh = gdi_sync_handle_find_locked(op,
		    ent.gjs_dep_handles[i]);
		if (dsh == NULL) {
			error = EBADF;
			goto fail_deps;
		}
		if ((dsh->gsh_rights & GDI_EXPORT_RIGHT_WAIT) == 0) {
			error = EACCES;
			goto fail_deps;
		}
		if (dsh->gsh_sync->gsy_kind != GDI_SYNC_KIND_TIMELINE &&
		    ent.gjs_dep_points[i] != 0) {
			error = EINVAL;
			goto fail_deps;
		}
		job->gjb_deps[i] = dsh->gsh_sync;
		job->gjb_dep_points[i] = ent.gjs_dep_points[i];
		job->gjb_dep_count++;
		gdi_sync_hold_locked(dsh->gsh_sync);
	}

	/*
	 * Reserve both handle numbers before linking any object so no
	 * allocation can fail after acceptance state exists.
	 */
	if (gdi_job_handle_alloc_locked(op) == 0 ||
	    gdi_sync_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail_deps;
	}

	/* Internal completion fence, provider-bound like any other fence. */
	fence->gsy_id = gdi_next_sync_id++;
	if (gdi_next_sync_id == 0)
		gdi_next_sync_id = 1;
	fence->gsy_kind = GDI_SYNC_KIND_FENCE;
	fence->gsy_flags = 0;
	fence->gsy_provider = op->go_provider;
	fence->gsy_provider->gpi_sync_count++;
	gdi_provider_hold_locked(fence->gsy_provider);
	fence->gsy_refcount = 1;
	list_insert_tail(&gdi_syncs, fence);

	fence_handle = gdi_sync_handle_add_locked(op, fence,
	    GDI_EXPORT_FENCE_RIGHTS, fsh);
	handle = gdi_job_handle_alloc_locked(op);
	ASSERT(fence_handle != 0 && handle != 0);

	job->gjb_id = gdi_next_job_id++;
	if (gdi_next_job_id == 0)
		gdi_next_job_id = 1;
	job->gjb_flags = ent.gjs_flags;
	job->gjb_token = ent.gjs_token;
	job->gjb_delay_ns = ent.gjs_signal_delay_ns;
	job->gjb_timeout_ns = ent.gjs_timeout_ns;
	job->gjb_seq = gdi_next_job_seq++;
	job->gjb_fence = fence;
	job->gjb_provider = op->go_provider;
	gdi_provider_hold_locked(job->gjb_provider);
	if (gvh != NULL) {
		job->gjb_vm = gvh->gvh_vm;
		gdi_vm_hold_locked(job->gjb_vm);
	}
	if (gbh != NULL) {
		job->gjb_bo = gbh->gbh_bo;
		gdi_bo_hold_locked(job->gjb_bo);
	}
	if (jmap != NULL) {
		job->gjb_vm_mapping_id = jmap->gvmm_id;
		job->gjb_vm_va = jmap->gvmm_va;
		job->gjb_vm_length = jmap->gvmm_length;
		job->gjb_vm_prot = jmap->gvmm_prot;
	}
	if (cmap != NULL) {
		job->gjb_cmd_bo = gc_bh->gbh_bo;
		gdi_bo_hold_locked(job->gjb_cmd_bo);
		job->gjb_cmd_mapping_id = cmap->gvmm_id;
		job->gjb_cmd_mapping_va = cmap->gvmm_va;
		job->gjb_cmd_va = ent.gjs_cmd_va;
		job->gjb_cmd_length = ent.gjs_cmd_length;
		job->gjb_cmd_prot = cmap->gvmm_prot;
		job->gjb_cmd_flags = ent.gjs_cmd_flags;
	}
	if (queue != NULL) {
		job->gjb_queue = queue;
		gdi_queue_hold_locked(queue);
	}
	job->gjb_state = GDI_JOB_STATE_PENDING;
	job->gjb_refcount = 1;	/* active execution reference */
	list_insert_tail(&gdi_jobs, job);
	gdi_job_count++;
	GDI_SDT5(job__submit, job->gjb_id, job->gjb_token,
	    job->gjb_flags, job->gjb_provider->gpi_instance,
	    job->gjb_queue != NULL ? job->gjb_queue->gqu_id : 0);
	gdi_job_arm_timeout_locked(job);

	gjh->gjh_job = job;
	gjh->gjh_open = op;
	gjh->gjh_handle = handle;
	list_insert_tail(&op->go_job_handles, gjh);
	job->gjb_handle_count = 1;
	gdi_job_hold_locked(job);

	if (job->gjb_queue == NULL && job->gjb_dep_count == 0)
		gdi_job_activate_locked(job);
	else
		gdi_job_progress_locked();

	ent.gjs_job_handle = handle;
	ent.gjs_job_id = job->gjb_id;
	ent.gjs_fence_handle = fence_handle;
	ent.gjs_fence_id = fence->gsy_id;
	ent.gjs_state = job->gjb_state;
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);

	/*
	 * Acceptance is final once the job is linked.  A copyout failure leaves
	 * the job and its handles in place so a retry with the same token
	 * resolves the ambiguous acceptance without duplicate execution.
	 */
	error = ddi_copyout(&ent, (void *)arg, sizeof (ent), mode);
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (error == 0 ? 0 : EFAULT);

fail_deps:
	while (job->gjb_dep_count > 0) {
		job->gjb_dep_count--;
		gdi_sync_release_locked(job->gjb_deps[job->gjb_dep_count]);
	}
fail:
	mutex_exit(&gdi_lock);
	kmem_free(job, sizeof (*job));
	kmem_free(fence, sizeof (*fence));
	kmem_free(fsh, sizeof (*fsh));
	kmem_free(gjh, sizeof (*gjh));
	return (error);
}

static int
gdi_ioc_job_cancel(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_job_cancel_t ent;
	gdi_open_t *op;
	gdi_job_handle_t *gjh;
	gdi_job_t *job;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gjc_size != sizeof (ent) ||
	    ent.gjc_version != GDI_JOB_VERSION ||
	    ent.gjc_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gjh = gdi_job_handle_find_locked(op, ent.gjc_handle);
	if (gjh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	job = gjh->gjh_job;
	if (job->gjb_state == GDI_JOB_STATE_COMPLETED ||
	    job->gjb_state == GDI_JOB_STATE_ERROR) {
		mutex_exit(&gdi_lock);
		return (EALREADY);
	}
	if (job->gjb_state == GDI_JOB_STATE_PENDING ||
	    job->gjb_state == GDI_JOB_STATE_ACTIVE) {
		GDI_SDT4(job__cancel, job->gjb_id, job->gjb_state,
		    job->gjb_flags,
		    job->gjb_provider != NULL ?
		    job->gjb_provider->gpi_instance : 0);
		gdi_job_hold_locked(job);
		gdi_job_terminalize_locked(job, GDI_JOB_STATE_CANCELED);
		gdi_job_release_locked(job);
	}
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_job_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_job_query_t ent;
	gdi_open_t *op;
	gdi_job_handle_t *gjh;
	gdi_job_t *job;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gjq_size != sizeof (ent) ||
	    ent.gjq_version != GDI_JOB_VERSION || ent.gjq_reserved0 != 0 ||
	    ent.gjq_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gjh = gdi_job_handle_find_locked(op, ent.gjq_handle);
	if (gjh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	job = gjh->gjh_job;
	ent.gjq_job_id = job->gjb_id;
	ent.gjq_state = job->gjb_state;
	ent.gjq_token = job->gjb_token;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_job_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_job_destroy_t ent;
	gdi_open_t *op;
	gdi_job_handle_t *gjh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gjd_size != sizeof (ent) ||
	    ent.gjd_version != GDI_JOB_VERSION || ent.gjd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gjh = gdi_job_handle_find_locked(op, ent.gjd_handle);
	if (gjh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_job_handle_remove_locked(gjh);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_accel_reset(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_accel_reset_t ent;
	gdi_open_t *op;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gar_size != sizeof (ent) ||
	    ent.gar_version != GDI_RESET_VERSION ||
	    (ent.gar_flags & ~GDI_RESET_FLAGS_MASK) != 0 ||
	    ent.gar_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	if (op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	if (op->go_provider->gpi_role_state == GDI_ROLE_STATE_SUSPENDED ||
	    op->go_provider->gpi_role_state == GDI_ROLE_STATE_RESUMING) {
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	if (!gdi_open_has_delegation_locked(op, op->go_provider,
	    GDI_DELEGATION_CAP_RESET)) {
		mutex_exit(&gdi_lock);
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
			(void) gdi_provider_role_event_locked(
			    op->go_provider, GDI_PROVIDER_EVENT_RESET,
			    GDI_ROLE_STATE_WEDGED,
			    GDI_ROLE_REASON_RESET_FAILED,
			    GDI_ROLE_ENGINE_NONE);
			mutex_exit(&gdi_lock);
			return (error);
		}
	} else if ((ent.gar_flags & GDI_RESET_FLAG_TEST_FAIL) != 0) {
		(void) gdi_provider_role_event_locked(op->go_provider,
		    GDI_PROVIDER_EVENT_RESET, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_RESET_FAILED, GDI_ROLE_ENGINE_NONE);
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	(void) gdi_provider_role_event_locked(op->go_provider,
	    GDI_PROVIDER_EVENT_RESET, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, GDI_ROLE_ENGINE_NONE);
	gdi_jobs_terminalize_provider_locked(op->go_provider);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_accel_delegation_create(dev_t dev, intptr_t arg, int mode,
    cred_t *cr)
{
	gdi_ioc_delegation_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	gdi_accel_delegation_t *d;
	gdi_delegation_handle_t *h;
	gdi_zone_accounting_t *zone_rec = NULL;
	uint32_t handle;
	uint32_t count;
	gdi_delegation_handle_t *it;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GDI_DELEGATION_VERSION ||
	    ent.gdlg_caps == 0 ||
	    (ent.gdlg_caps & ~GDI_DELEGATION_CAP_ALL) != 0 ||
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

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error == 0 && drv_priv(cr) != 0)
		error = EACCES;
	if (error != 0)
		goto fail;
	p = op->go_provider;
	count = 0;
	for (it = list_head(&op->go_delegation_handles); it != NULL;
	    it = list_next(&op->go_delegation_handles, it))
		count++;
	if (count >= GDI_DELEGATION_MAX_PER_CLIENT ||
	    gdi_delegation_count >= GDI_DELEGATION_MAX_GLOBAL) {
		gdi_limit_denied_locked(op, GDI_DENY_DELEGATION,
		    gdi_delegation_count, GDI_DELEGATION_MAX_GLOBAL);
		error = ENOSPC;
		goto fail;
	}
	zone_rec = gdi_zone_accounting_find_locked(op->go_zoneid);
	if (zone_rec == NULL) {
		zone_rec = gdi_zone_accounting_ensure_locked(op->go_zoneid);
		if (zone_rec == NULL) {
			gdi_limit_denied_locked(op, GDI_DENY_DELEGATION, 0,
			    0);
			error = ENOSPC;
			goto fail;
		}
	}
	if (zone_rec->gza_delegation_count >=
	    gdi_zone_policy.gzp_max_delegations) {
		gdi_limit_denied_locked(op, GDI_DENY_DELEGATION,
		    zone_rec->gza_delegation_count,
		    gdi_zone_policy.gzp_max_delegations);
		error = ENOSPC;
		goto fail;
	}
	if (gdi_delegation_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail;
	}
	d->gdlg_id = gdi_next_delegation_id++;
	if (gdi_next_delegation_id == 0)
		gdi_next_delegation_id = 1;
	d->gdlg_state = GDI_DELEGATION_STATE_ACTIVE;
	d->gdlg_caps = ent.gdlg_caps;
	d->gdlg_generation = 1;
	d->gdlg_zoneid = op->go_zoneid;
	d->gdlg_provider = p;
	d->gdlg_creator = op;
	gdi_provider_hold_locked(p);
	gdi_open_hold_locked(op);
	list_insert_tail(&gdi_delegations, d);
	gdi_delegation_count++;
	gdi_zone_accounting_delegation_update_locked(d->gdlg_zoneid, 1);
	GDI_SDT5(delegation__create, d->gdlg_id, d->gdlg_caps,
	    p->gpi_instance, op->go_zoneid, d->gdlg_state);
	handle = gdi_delegation_handle_add_locked(op, d, h,
	    GDI_EXPORT_DELEGATION_RIGHTS);
	ASSERT(handle != 0);
	h = NULL;
	ent.gdlg_handle = handle;
	ent.gdlg_object_id = d->gdlg_id;
	ent.gdlg_state = d->gdlg_state;
	ent.gdlg_generation = d->gdlg_generation;
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);
	error = ddi_copyout(&ent, (void *)arg, sizeof (ent), mode);
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (error == 0 ? 0 : EFAULT);

fail:
	if (zone_rec != NULL)
		gdi_zone_accounting_maybe_release_locked(zone_rec);
	mutex_exit(&gdi_lock);
	kmem_free(d, sizeof (*d));
	if (h != NULL)
		kmem_free(h, sizeof (*h));
	return (error);
}

static int
gdi_ioc_accel_delegation_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_delegation_t ent;
	gdi_open_t *op;
	gdi_delegation_handle_t *h;
	gdi_accel_delegation_t *d;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GDI_DELEGATION_VERSION ||
	    ent.gdlg_caps != 0 || ent.gdlg_reserved0 != 0 ||
	    ent.gdlg_reserved1 != 0 || ent.gdlg_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	h = gdi_delegation_handle_find_locked(op, ent.gdlg_handle);
	if (h == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	d = h->gdlgh_delegation;
	ent.gdlg_object_id = d->gdlg_id;
	ent.gdlg_state = d->gdlg_state;
	ent.gdlg_caps = d->gdlg_caps;
	ent.gdlg_generation = d->gdlg_generation;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_accel_delegation_revoke(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_delegation_t ent;
	gdi_open_t *op;
	gdi_delegation_handle_t *h;
	gdi_accel_delegation_t *d;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GDI_DELEGATION_VERSION ||
	    ent.gdlg_caps != 0 || ent.gdlg_reserved0 != 0 ||
	    ent.gdlg_reserved1 != 0 || ent.gdlg_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	h = gdi_delegation_handle_find_locked(op, ent.gdlg_handle);
	if (h == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	d = h->gdlgh_delegation;
	if (d->gdlg_creator != op) {
		mutex_exit(&gdi_lock);
		return (EACCES);
	}
	gdi_delegation_revoke_locked(d);
	ent.gdlg_object_id = d->gdlg_id;
	ent.gdlg_state = d->gdlg_state;
	ent.gdlg_caps = d->gdlg_caps;
	ent.gdlg_generation = d->gdlg_generation;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_accel_delegation_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_delegation_t ent;
	gdi_open_t *op;
	gdi_delegation_handle_t *h;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdlg_size != sizeof (ent) ||
	    ent.gdlg_version != GDI_DELEGATION_VERSION ||
	    ent.gdlg_caps != 0 || ent.gdlg_reserved0 != 0 ||
	    ent.gdlg_reserved1 != 0 || ent.gdlg_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_accel_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	h = gdi_delegation_handle_find_locked(op, ent.gdlg_handle);
	if (h == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_delegation_handle_remove_locked(h);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_open_display_role_locked(gdi_open_t *op)
{
	if (op == NULL || op->go_closed)
		return (ENXIO);
	if (op->go_provider == NULL ||
	    op->go_provider->gpi_role != GDI_PROVIDER_ROLE_DISPLAY)
		return (ENOTTY);
	return (0);
}

static void
gdi_display_commit_hold_locked(gdi_display_commit_t *commit)
{
	commit->gdc_refcount++;
}

static void
gdi_display_commit_release_locked(gdi_display_commit_t *commit)
{
	ASSERT(commit->gdc_refcount > 0);
	if (--commit->gdc_refcount != 0)
		return;
	list_remove(&gdi_display_commits, commit);
	if (commit->gdc_provider != NULL)
		gdi_provider_release_locked(commit->gdc_provider);
	if (commit->gdc_completion_fence != NULL)
		gdi_sync_release_locked(commit->gdc_completion_fence);
	if (commit->gdc_release_fence != NULL)
		gdi_sync_release_locked(commit->gdc_release_fence);
	if (gdi_display_commit_count > 0)
		gdi_display_commit_count--;
	kmem_free(commit, sizeof (*commit));
}

static void
gdi_sync_fence_signal_locked(gdi_sync_t *s)
{
	if (s == NULL || s->gsy_error || s->gsy_signaled)
		return;
	s->gsy_signaled = B_TRUE;
	gdi_sync_notify_locked(s);
}

static gdi_display_handle_t *
gdi_display_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_display_handle_t *gdh;

	for (gdh = list_head(&op->go_display_handles); gdh != NULL;
	    gdh = list_next(&op->go_display_handles, gdh)) {
		if (gdh->gdh_handle == handle)
			return (gdh);
	}
	return (NULL);
}

static uint32_t
gdi_display_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_display_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static void
gdi_display_handle_remove_locked(gdi_display_handle_t *gdh)
{
	gdi_display_commit_t *commit = gdh->gdh_commit;

	list_remove(&gdh->gdh_open->go_display_handles, gdh);
	if (commit->gdc_handle_count > 0)
		commit->gdc_handle_count--;
	gdi_display_commit_release_locked(commit);
	kmem_free(gdh, sizeof (*gdh));
}

static void
gdi_delegation_hold_locked(gdi_accel_delegation_t *d)
{
	d->gdlg_refcount++;
}

static void
gdi_delegation_release_locked(gdi_accel_delegation_t *d)
{
	gdi_provider_inst_t *provider;
	gdi_open_t *creator;

	ASSERT(d->gdlg_refcount > 0);
	if (--d->gdlg_refcount != 0)
		return;
	list_remove(&gdi_delegations, d);
	provider = d->gdlg_provider;
	creator = d->gdlg_creator;
	if (gdi_delegation_count > 0)
		gdi_delegation_count--;
	gdi_zone_accounting_delegation_update_locked(d->gdlg_zoneid, -1);
	if (provider != NULL)
		gdi_provider_release_locked(provider);
	if (creator != NULL)
		gdi_open_release_locked(creator);
	kmem_free(d, sizeof (*d));
}

static gdi_delegation_handle_t *
gdi_delegation_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_delegation_handle_t *h;

	for (h = list_head(&op->go_delegation_handles); h != NULL;
	    h = list_next(&op->go_delegation_handles, h)) {
		if (h->gdlgh_handle == handle)
			return (h);
	}
	return (NULL);
}

static uint32_t
gdi_delegation_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_delegation_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gdi_delegation_handle_add_locked(gdi_open_t *op,
    gdi_accel_delegation_t *d, gdi_delegation_handle_t *h, uint32_t rights)
{
	uint32_t handle = gdi_delegation_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	h->gdlgh_delegation = d;
	h->gdlgh_open = op;
	h->gdlgh_handle = handle;
	h->gdlgh_rights = rights;
	list_insert_tail(&op->go_delegation_handles, h);
	d->gdlg_handle_count++;
	gdi_delegation_hold_locked(d);
	return (handle);
}

static void
gdi_delegation_handle_remove_locked(gdi_delegation_handle_t *h)
{
	gdi_accel_delegation_t *d = h->gdlgh_delegation;

	list_remove(&h->gdlgh_open->go_delegation_handles, h);
	if (d->gdlg_handle_count > 0)
		d->gdlg_handle_count--;
	gdi_delegation_release_locked(d);
	kmem_free(h, sizeof (*h));
}

static void
gdi_delegation_revoke_locked(gdi_accel_delegation_t *d)
{
	if (d->gdlg_state == GDI_DELEGATION_STATE_REVOKED)
		return;
	d->gdlg_state = GDI_DELEGATION_STATE_REVOKED;
	d->gdlg_generation++;
	GDI_SDT5(delegation__revoke, d->gdlg_id, d->gdlg_state,
	    d->gdlg_generation,
	    d->gdlg_provider != NULL ? d->gdlg_provider->gpi_instance : 0,
	    d->gdlg_caps);
}

static void
gdi_delegations_revoke_open_locked(gdi_open_t *op)
{
	gdi_accel_delegation_t *d;

	for (d = list_head(&gdi_delegations); d != NULL;
	    d = list_next(&gdi_delegations, d)) {
		if (d->gdlg_creator == op &&
		    d->gdlg_state == GDI_DELEGATION_STATE_ACTIVE)
			gdi_delegation_revoke_locked(d);
	}
}

static void
gdi_delegations_revoke_provider_locked(gdi_provider_inst_t *provider)
{
	gdi_accel_delegation_t *d;

	for (d = list_head(&gdi_delegations); d != NULL;
	    d = list_next(&gdi_delegations, d)) {
		if (d->gdlg_provider == provider &&
		    d->gdlg_state == GDI_DELEGATION_STATE_ACTIVE)
			gdi_delegation_revoke_locked(d);
	}
}

static boolean_t
gdi_open_has_delegation_locked(gdi_open_t *op, gdi_provider_inst_t *provider,
    uint32_t cap)
{
	gdi_delegation_handle_t *h;
	gdi_accel_delegation_t *d;

	for (h = list_head(&op->go_delegation_handles); h != NULL;
	    h = list_next(&op->go_delegation_handles, h)) {
		d = h->gdlgh_delegation;
		if (d->gdlg_provider != provider)
			continue;
		if (d->gdlg_zoneid != op->go_zoneid)
			continue;
		if (d->gdlg_state != GDI_DELEGATION_STATE_ACTIVE)
			continue;
		if ((d->gdlg_caps & cap) == cap)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static void
gdi_open_delegation_cleanup_locked(gdi_open_t *op)
{
	gdi_delegation_handle_t *h;

	gdi_delegations_revoke_open_locked(op);
	while ((h = list_head(&op->go_delegation_handles)) != NULL)
		gdi_delegation_handle_remove_locked(h);
}

static void
gdi_display_lease_hold_locked(gdi_display_lease_t *lease)
{
	lease->gdl_refcount++;
}

static void
gdi_display_lease_release_locked(gdi_display_lease_t *lease)
{
	gdi_provider_inst_t *provider;
	gdi_open_t *creator;

	ASSERT(lease->gdl_refcount > 0);
	if (--lease->gdl_refcount != 0)
		return;
	list_remove(&gdi_display_leases, lease);
	provider = lease->gdl_provider;
	creator = lease->gdl_creator;
	if (gdi_display_lease_count > 0)
		gdi_display_lease_count--;
	if (provider != NULL)
		gdi_provider_release_locked(provider);
	if (creator != NULL)
		gdi_open_release_locked(creator);
	kmem_free(lease, sizeof (*lease));
}

static gdi_display_lease_handle_t *
gdi_display_lease_handle_find_locked(gdi_open_t *op, uint32_t handle)
{
	gdi_display_lease_handle_t *h;

	for (h = list_head(&op->go_display_lease_handles); h != NULL;
	    h = list_next(&op->go_display_lease_handles, h)) {
		if (h->gdlh_handle == handle)
			return (h);
	}
	return (NULL);
}

static uint32_t
gdi_display_lease_handle_alloc_locked(gdi_open_t *op)
{
	uint32_t handle;

	for (handle = 1; handle != 0 && handle <= GDI_BO_HANDLE_MAX;
	    handle++) {
		if (gdi_display_lease_handle_find_locked(op, handle) == NULL)
			return (handle);
	}
	return (0);
}

static uint32_t
gdi_display_lease_handle_add_locked(gdi_open_t *op,
    gdi_display_lease_t *lease, gdi_display_lease_handle_t *h,
    uint32_t rights)
{
	uint32_t handle = gdi_display_lease_handle_alloc_locked(op);

	if (handle == 0)
		return (0);
	h->gdlh_lease = lease;
	h->gdlh_open = op;
	h->gdlh_handle = handle;
	h->gdlh_rights = rights;
	list_insert_tail(&op->go_display_lease_handles, h);
	lease->gdl_handle_count++;
	gdi_display_lease_hold_locked(lease);
	return (handle);
}

static void
gdi_display_lease_handle_remove_locked(gdi_display_lease_handle_t *h)
{
	gdi_display_lease_t *lease = h->gdlh_lease;

	list_remove(&h->gdlh_open->go_display_lease_handles, h);
	if (lease->gdl_handle_count > 0)
		lease->gdl_handle_count--;
	gdi_display_lease_release_locked(lease);
	kmem_free(h, sizeof (*h));
}

static void
gdi_display_lease_revoke_locked(gdi_display_lease_t *lease)
{
	gdi_provider_inst_t *p = lease->gdl_provider;

	if (lease->gdl_state == GDI_DISPLAY_LEASE_STATE_REVOKED)
		return;
	gdi_display_lease_hold_locked(lease);
	lease->gdl_state = GDI_DISPLAY_LEASE_STATE_REVOKED;
	lease->gdl_generation++;
	GDI_SDT5(lease__revoke, lease->gdl_id, lease->gdl_state,
	    lease->gdl_generation,
	    p != NULL ? p->gpi_instance : 0, lease->gdl_flags);
	if (p != NULL)
		p->gpi_display_leases_revoked++;
	if (p != NULL && p->gpi_display_owner_lease == lease) {
		/*
		 * Revoking the lease that granted ownership is an ownership
		 * loss: stop scanout if possible, terminalize commits and
		 * notify observers.
		 */
		(void) gdi_display_scanout_release_locked(p, B_FALSE);
		gdi_display_commits_terminalize_provider_locked(p);
		if (p->gpi_display_owner != NULL) {
			gdi_open_release_locked(p->gpi_display_owner);
			p->gpi_display_owner = NULL;
		}
		p->gpi_display_owner_lease = NULL;
		gdi_display_lease_release_locked(lease);
		p->gpi_display_owner_gen++;
		gdi_display_event_post_locked(p,
		    GDI_DISPLAY_EVENT_OWNER_CHANGED,
		    p->gpi_display_owner_gen, 0, 1);
		gdi_job_progress_locked();
		gdi_display_progress_locked();
	}
	gdi_display_lease_release_locked(lease);
}

static void
gdi_display_leases_revoke_open_locked(gdi_open_t *op)
{
	gdi_display_lease_t *lease;
	boolean_t found;

	do {
		found = B_FALSE;
		for (lease = list_head(&gdi_display_leases); lease != NULL;
		    lease = list_next(&gdi_display_leases, lease)) {
			if (lease->gdl_creator != op ||
			    lease->gdl_state !=
			    GDI_DISPLAY_LEASE_STATE_ACTIVE)
				continue;
			gdi_display_lease_revoke_locked(lease);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static void
gdi_display_leases_revoke_provider_locked(gdi_provider_inst_t *provider)
{
	gdi_display_lease_t *lease;
	boolean_t found;

	do {
		found = B_FALSE;
		for (lease = list_head(&gdi_display_leases); lease != NULL;
		    lease = list_next(&gdi_display_leases, lease)) {
			if (lease->gdl_provider != provider ||
			    lease->gdl_state !=
			    GDI_DISPLAY_LEASE_STATE_ACTIVE)
				continue;
			gdi_display_lease_revoke_locked(lease);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static void
gdi_open_display_cleanup_locked(gdi_open_t *op)
{
	gdi_provider_inst_t *p = op->go_provider;
	gdi_display_handle_t *gdh;
	gdi_display_lease_handle_t *h;

	if (p != NULL && p->gpi_role == GDI_PROVIDER_ROLE_DISPLAY) {
		/*
		 * Creator death revokes leases first; revocation may itself
		 * clear ownership if the lessee currently owns the display.
		 */
		gdi_display_leases_revoke_open_locked(op);
		if (p->gpi_display_owner == op) {
			/*
			 * Owner death is an ownership loss: stop scanout if
			 * possible, terminalize commits and notify observers.
			 */
			(void) gdi_display_scanout_release_locked(p,
			    B_FALSE);
			gdi_display_commits_terminalize_provider_locked(p);
			p->gpi_display_owner = NULL;
			if (p->gpi_display_owner_lease != NULL) {
				gdi_display_lease_release_locked(
				    p->gpi_display_owner_lease);
				p->gpi_display_owner_lease = NULL;
			}
			p->gpi_display_owner_gen++;
			gdi_display_event_post_locked(p,
			    GDI_DISPLAY_EVENT_OWNER_CHANGED,
			    p->gpi_display_owner_gen, 0, 0);
			gdi_open_release_locked(op);
			gdi_job_progress_locked();
		}
		while ((h = list_head(&op->go_display_lease_handles)) !=
		    NULL)
			gdi_display_lease_handle_remove_locked(h);
	}
	while ((gdh = list_head(&op->go_display_handles)) != NULL)
		gdi_display_handle_remove_locked(gdh);
}

static void
gdi_display_event_post_locked(gdi_provider_inst_t *provider, uint32_t type,
    uint64_t object_id, uint64_t data0, uint64_t data1)
{
	gdi_open_t *op;
	gdi_display_event_t *ev;
	uint64_t seq;

	for (op = list_head(&gdi_opens); op != NULL;
	    op = list_next(&gdi_opens, op)) {
		if (op->go_provider != provider || op->go_closed)
			continue;
		seq = ++op->go_event_seq;
		if (op->go_event_count >= GDI_DISPLAY_EVENT_QUEUE_MAX) {
			op->go_event_dropped++;
			provider->gpi_display_events_dropped++;
			gdi_display_events_dropped_total++;
			continue;
		}
		ev = &op->go_display_events[op->go_event_tail];
		(void) memset(ev, 0, sizeof (*ev));
		ev->gde_size = sizeof (*ev);
		ev->gde_version = GDI_DISPLAY_EVENT_VERSION;
		ev->gde_type = type;
		ev->gde_sequence = seq;
		ev->gde_timestamp_ns = gethrtime();
		ev->gde_object_id = object_id;
		ev->gde_data0 = data0;
		ev->gde_data1 = data1;
		op->go_event_tail = (op->go_event_tail + 1) %
		    GDI_DISPLAY_EVENT_QUEUE_MAX;
		op->go_event_count++;
		if (op->go_event_count > provider->gpi_display_event_peak)
			provider->gpi_display_event_peak =
			    op->go_event_count;
		pollwakeup(&op->go_event_pollhead, POLLIN);
	}
	GDI_SDT5(display__event, provider->gpi_instance, type,
	    object_id, data0, data1);
}

static void
gdi_display_event_pollwake_locked(gdi_provider_inst_t *provider)
{
	gdi_open_t *op;

	for (op = list_head(&gdi_opens); op != NULL;
	    op = list_next(&gdi_opens, op)) {
		if (op->go_provider == provider && !op->go_closed)
			pollwakeup(&op->go_event_pollhead, POLLERR);
	}
}

static boolean_t
gdi_display_scanout_has_commit_locked(gdi_provider_inst_t *provider,
    uint64_t commit_id)
{
	uint32_t i;

	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
		if (provider->gpi_scanouts[i].gs_active &&
		    provider->gpi_scanouts[i].gs_commit_id == commit_id)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static void
gdi_display_scanout_release_entry_locked(gdi_provider_inst_t *provider,
    gdi_scanout_t *gs)
{
	gdi_sync_t *fence;
	uint64_t commit_id;

	if (!gs->gs_active)
		return;
	commit_id = gs->gs_commit_id;
	fence = gs->gs_release_fence;
	GDI_SDT5(display__release, commit_id, gs->gs_plane_id,
	    gs->gs_head_id, provider->gpi_instance,
	    gs->gs_active ? 1U : 0U);
	gs->gs_active = B_FALSE;
	gs->gs_plane_id = 0;
	gs->gs_head_id = UINT32_MAX;
	gs->gs_commit_id = 0;
	gs->gs_release_fence = NULL;
	if (gs->gs_bo != NULL) {
		if (gs->gs_bo->gbo_scanout_count > 0)
			gs->gs_bo->gbo_scanout_count--;
		gdi_bo_release_locked(gs->gs_bo);
		gs->gs_bo = NULL;
	}
	if (provider->gpi_scanout_count > 0)
		provider->gpi_scanout_count--;
	if (fence != NULL) {
		if (!gdi_display_scanout_has_commit_locked(provider,
		    commit_id)) {
			gdi_sync_fence_signal_locked(fence);
			gdi_display_event_post_locked(provider,
			    GDI_DISPLAY_EVENT_SCANOUT_RELEASE,
			    commit_id, 0, 0);
		}
		gdi_sync_release_locked(fence);
	}
}

static int
gdi_display_scanout_release_locked(gdi_provider_inst_t *provider,
    boolean_t quiesced)
{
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
	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++)
		gdi_display_scanout_release_entry_locked(provider,
		    &provider->gpi_scanouts[i]);
	return (0);
}

static gdi_scanout_t *
gdi_display_scanout_find_locked(gdi_provider_inst_t *provider,
    uint32_t plane_id)
{
	gdi_scanout_t *gs;
	uint32_t i;

	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
		gs = &provider->gpi_scanouts[i];
		if (gs->gs_active && gs->gs_plane_id == plane_id)
			return (gs);
	}
	return (NULL);
}

static gdi_scanout_t *
gdi_display_scanout_alloc_locked(gdi_provider_inst_t *provider)
{
	gdi_scanout_t *gs;
	uint32_t i;

	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
		gs = &provider->gpi_scanouts[i];
		if (!gs->gs_active)
			return (gs);
	}
	return (NULL);
}

static void
gdi_display_scanout_install_locked(gdi_provider_inst_t *provider,
    uint32_t plane_id, uint32_t head_id, gdi_bo_t *bo, uint32_t commit_id,
    gdi_sync_t *release_fence)
{
	gdi_scanout_t *gs;

	gs = gdi_display_scanout_find_locked(provider, plane_id);
	if (gs != NULL)
		gdi_display_scanout_release_entry_locked(provider, gs);
	gs = gdi_display_scanout_alloc_locked(provider);
	if (gs == NULL)
		return;
	gs->gs_active = B_TRUE;
	gs->gs_plane_id = plane_id;
	gs->gs_head_id = head_id;
	gs->gs_commit_id = commit_id;
	gs->gs_bo = bo;
	if (gs->gs_bo != NULL) {
		gdi_bo_hold_locked(gs->gs_bo);
		gs->gs_bo->gbo_scanout_count++;
	}
	gs->gs_release_fence = release_fence;
	if (gs->gs_release_fence != NULL)
		gdi_sync_hold_locked(gs->gs_release_fence);
	provider->gpi_scanout_count++;
}

static void
gdi_display_commit_drop_refs_locked(gdi_display_commit_t *commit)
{
	uint32_t i;

	for (i = 0; i < commit->gdc_plane_count; i++) {
		if (commit->gdc_bos[i] != NULL) {
			gdi_bo_release_locked(commit->gdc_bos[i]);
			commit->gdc_bos[i] = NULL;
		}
	}
	for (i = 0; i < commit->gdc_dep_count; i++) {
		if (commit->gdc_deps[i] != NULL) {
			gdi_sync_release_locked(commit->gdc_deps[i]);
			commit->gdc_deps[i] = NULL;
		}
	}
}

static void
gdi_display_commit_terminalize_locked(gdi_display_commit_t *commit,
    boolean_t error)
{
	if (commit->gdc_state == GDI_DISPLAY_STATE_COMPLETED ||
	    commit->gdc_state == GDI_DISPLAY_STATE_ERROR)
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
	commit->gdc_state = error ? GDI_DISPLAY_STATE_ERROR :
	    GDI_DISPLAY_STATE_COMPLETED;
	if (error) {
		commit->gdc_provider->gpi_display_commits_failed++;
		gdi_sync_error_locked(commit->gdc_completion_fence);
		gdi_sync_error_locked(commit->gdc_release_fence);
		gdi_display_event_post_locked(commit->gdc_provider,
		    GDI_DISPLAY_EVENT_COMMIT_COMPLETE, commit->gdc_id, 1, 0);
		gdi_display_event_post_locked(commit->gdc_provider,
		    GDI_DISPLAY_EVENT_SCANOUT_RELEASE, commit->gdc_id, 1, 0);
	}
	gdi_display_commit_drop_refs_locked(commit);
	gdi_display_progress_locked();
	gdi_job_progress_locked();
	gdi_display_commit_release_locked(commit);
}

static void
gdi_display_commit_complete_locked(gdi_display_commit_t *commit,
    boolean_t success)
{
	gdi_provider_inst_t *provider = commit->gdc_provider;
	uint32_t i;
	uint32_t plane_id;
	uint32_t head_id;
	gdi_bo_t *bo;

	if (commit->gdc_state != GDI_DISPLAY_STATE_ACTIVE ||
	    !commit->gdc_provider_active) {
		/* Late or duplicate completion: ignore safely. */
		return;
	}
	commit->gdc_provider_active = B_FALSE;
	if (!success) {
		gdi_display_commit_terminalize_locked(commit, B_TRUE);
		return;
	}
	commit->gdc_state = GDI_DISPLAY_STATE_COMPLETED;
	provider->gpi_display_commits_completed++;
	GDI_SDT5(display__present, commit->gdc_id, provider->gpi_instance,
	    commit->gdc_plane_count, commit->gdc_head_count,
	    provider->gpi_display_commits_completed);
	for (i = 0; i < commit->gdc_plane_count; i++) {
		plane_id = commit->gdc_state_snapshot.gds_planes[i].
		    gdsp_plane_id;
		head_id = commit->gdc_state_snapshot.gds_planes[i].
		    gdsp_head_id;
		bo = commit->gdc_bos[i];
		gdi_display_scanout_install_locked(provider, plane_id,
		    head_id, bo, commit->gdc_id,
		    commit->gdc_release_fence);
	}
	gdi_sync_fence_signal_locked(commit->gdc_completion_fence);
	gdi_display_event_post_locked(provider,
	    GDI_DISPLAY_EVENT_COMMIT_COMPLETE, commit->gdc_id, 0, 0);
	gdi_display_commit_drop_refs_locked(commit);
	gdi_display_progress_locked();
	gdi_job_progress_locked();
	gdi_display_commit_release_locked(commit);
}

static boolean_t
gdi_display_commit_deps_satisfied_locked(gdi_display_commit_t *commit,
    boolean_t *errorp)
{
	uint32_t i;
	boolean_t all_sat = B_TRUE;

	*errorp = B_FALSE;
	for (i = 0; i < commit->gdc_dep_count; i++) {
		if (commit->gdc_deps[i]->gsy_error)
			*errorp = B_TRUE;
		if (!gdi_sync_entry_satisfied_locked(commit->gdc_deps[i],
		    commit->gdc_dep_points[i]))
			all_sat = B_FALSE;
	}
	return (all_sat);
}

static void
gdi_display_activate_locked(gdi_display_commit_t *commit)
{
	gdi_provider_inst_t *provider = commit->gdc_provider;
	int error;

	if (provider->gpi_withdrawn || !provider->gpi_display_powered ||
	    provider->gpi_role_state != GDI_ROLE_STATE_ONLINE ||
	    provider->gpi_display_owner == NULL ||
	    provider->gpi_display_owner_gen != commit->gdc_owner_gen) {
		gdi_display_commit_terminalize_locked(commit, B_TRUE);
		return;
	}
	commit->gdc_state = GDI_DISPLAY_STATE_ACTIVE;
	commit->gdc_provider_active = B_TRUE;
	error = provider->gpi_display_ops.gdo_commit(
	    provider->gpi_display_priv, (uint64_t)commit->gdc_id,
	    &commit->gdc_state_snapshot, commit->gdc_flags,
	    commit->gdc_delay_ns);
	if (error != 0) {
		commit->gdc_provider_active = B_FALSE;
		gdi_display_commit_terminalize_locked(commit, B_TRUE);
	}
}

static boolean_t gdi_display_progress_active;
static boolean_t gdi_display_progress_rerun;

static void
gdi_display_progress_locked(void)
{
	gdi_display_commit_t *commit;
	boolean_t all_sat;
	boolean_t any_err;
	boolean_t progressed;

	if (gdi_display_progress_active) {
		gdi_display_progress_rerun = B_TRUE;
		return;
	}
	gdi_display_progress_active = B_TRUE;
	do {
		gdi_display_progress_rerun = B_FALSE;
		progressed = B_FALSE;
		for (commit = list_head(&gdi_display_commits);
		    commit != NULL;
		    commit = list_next(&gdi_display_commits, commit)) {
			if (commit->gdc_state != GDI_DISPLAY_STATE_PENDING)
				continue;
			all_sat = gdi_display_commit_deps_satisfied_locked(
			    commit, &any_err);
			if (any_err) {
				gdi_display_commit_hold_locked(commit);
				gdi_display_commit_terminalize_locked(commit,
				    B_TRUE);
				gdi_display_commit_release_locked(commit);
				progressed = B_TRUE;
				break;
			}
			if (!all_sat)
				continue;
			gdi_display_commit_hold_locked(commit);
			gdi_display_activate_locked(commit);
			gdi_display_commit_release_locked(commit);
			progressed = B_TRUE;
			break;
		}
		if (gdi_display_progress_rerun)
			progressed = B_TRUE;
	} while (progressed);
	gdi_display_progress_active = B_FALSE;
}

static void
gdi_display_commits_terminalize_provider_locked(gdi_provider_inst_t *provider)
{
	gdi_display_commit_t *commit;
	boolean_t found;

	do {
		found = B_FALSE;
		for (commit = list_head(&gdi_display_commits);
		    commit != NULL;
		    commit = list_next(&gdi_display_commits, commit)) {
			if (commit->gdc_provider != provider)
				continue;
			if (commit->gdc_state != GDI_DISPLAY_STATE_PENDING &&
			    commit->gdc_state != GDI_DISPLAY_STATE_ACTIVE)
				continue;
			gdi_display_commit_hold_locked(commit);
			gdi_display_commit_terminalize_locked(commit, B_TRUE);
			gdi_display_commit_release_locked(commit);
			found = B_TRUE;
			break;
		}
	} while (found);
}

static int
gdi_display_owner_acquire_locked(gdi_open_t *op, gdi_provider_inst_t *p,
    uint32_t flags, gdi_display_lease_t *lease)
{
	boolean_t revoked = B_FALSE;
	int error;

	if (lease != NULL &&
	    (lease->gdl_provider != p ||
	    lease->gdl_state != GDI_DISPLAY_LEASE_STATE_ACTIVE))
		return (EACCES);
	if (p->gpi_display_owner == op) {
		if (lease != NULL && p->gpi_display_owner_lease != lease) {
			if (p->gpi_display_owner_lease != NULL)
				gdi_display_lease_release_locked(
				    p->gpi_display_owner_lease);
			p->gpi_display_owner_lease = lease;
			gdi_display_lease_hold_locked(lease);
		}
		return (0);
	}
	if (p->gpi_display_owner != NULL) {
		if ((flags & (GDI_DISPLAY_OWNER_FLAG_REVOKE |
		    GDI_DISPLAY_OWNER_FLAG_LEASE)) == 0)
			return (EBUSY);
		error = gdi_display_scanout_release_locked(p, B_FALSE);
		if (error != 0)
			return (error);
		gdi_display_commits_terminalize_provider_locked(p);
		gdi_open_release_locked(p->gpi_display_owner);
		p->gpi_display_owner = NULL;
		if (p->gpi_display_owner_lease != NULL) {
			gdi_display_lease_release_locked(
			    p->gpi_display_owner_lease);
			p->gpi_display_owner_lease = NULL;
		}
		p->gpi_display_owner_gen++;
		revoked = B_TRUE;
	}
	p->gpi_display_owner = op;
	gdi_open_hold_locked(op);
	if (lease != NULL) {
		p->gpi_display_owner_lease = lease;
		gdi_display_lease_hold_locked(lease);
	}
	p->gpi_display_owner_gen++;
	gdi_display_event_post_locked(p, GDI_DISPLAY_EVENT_OWNER_CHANGED,
	    p->gpi_display_owner_gen, 1, revoked ? 1 : 0);
	gdi_job_progress_locked();
	return (0);
}

static void
gdi_display_owner_fill_locked(gdi_provider_inst_t *p, gdi_open_t *op,
    gdi_ioc_display_owner_t *ent)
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
gdi_ioc_display_topology(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_topology_t *ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	int error;

	ent = kmem_zalloc(sizeof (*ent), KM_SLEEP);
	if (ent == NULL)
		return (ENOMEM);
	if (ddi_copyin((void *)arg, ent, sizeof (*ent), mode) != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EFAULT);
	}
	if (ent->gdt_size != sizeof (*ent) ||
	    ent->gdt_version != GDI_DISPLAY_VERSION ||
	    ent->gdt_reserved0 != 0 ||
	    ent->gdt_reserved1[0] != 0 || ent->gdt_reserved1[1] != 0 ||
	    ent->gdt_reserved1[2] != 0 || ent->gdt_reserved1[3] != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}
	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		kmem_free(ent, sizeof (*ent));
		return (error);
	}
	p = op->go_provider;
	(void) memset(ent, 0, sizeof (*ent));
	ent->gdt_size = sizeof (*ent);
	ent->gdt_version = GDI_DISPLAY_VERSION;
	ent->gdt_generation = (uint32_t)gdi_display_topology_gen;
	ent->gdt_powered = p->gpi_display_powered ? 1U : 0U;
	ent->gdt_flags = p->gpi_display_flags;
	ent->gdt_connector_count = p->gpi_connector_count;
	ent->gdt_encoder_count = p->gpi_encoder_count;
	ent->gdt_head_count = p->gpi_head_count;
	ent->gdt_plane_count = p->gpi_plane_count;
	(void) memcpy(ent->gdt_connectors, p->gpi_connectors,
	    p->gpi_connector_count *
	    sizeof (gdi_display_connector_desc_t));
	(void) memcpy(ent->gdt_encoders, p->gpi_encoders,
	    p->gpi_encoder_count *
	    sizeof (gdi_display_encoder_desc_t));
	(void) memcpy(ent->gdt_heads, p->gpi_heads,
	    p->gpi_head_count * sizeof (gdi_display_head_desc_t));
	(void) memcpy(ent->gdt_planes, p->gpi_planes,
	    p->gpi_plane_count * sizeof (gdi_display_plane_desc_t));
	mutex_exit(&gdi_lock);

	if (ddi_copyout(ent, (void *)arg, sizeof (*ent), mode) != 0)
		error = EFAULT;
	kmem_free(ent, sizeof (*ent));
	return (error);
}

static int
gdi_display_mode_validate(const gdi_display_mode_desc_t *m,
    uint32_t connector_id, uint32_t index)
{
	if (m->gdmd_id != index ||
	    m->gdmd_connector_id != connector_id ||
	    (m->gdmd_flags & ~GDI_DISPLAY_MODE_FLAGS_MASK) != 0 ||
	    m->gdmd_width == 0 || m->gdmd_height == 0 ||
	    m->gdmd_htotal <= m->gdmd_width ||
	    m->gdmd_vtotal <= m->gdmd_height ||
	    m->gdmd_hblank != m->gdmd_htotal - m->gdmd_width ||
	    m->gdmd_vblank != m->gdmd_vtotal - m->gdmd_height ||
	    m->gdmd_hsync_start < m->gdmd_width ||
	    m->gdmd_hsync_end <= m->gdmd_hsync_start ||
	    m->gdmd_hsync_end > m->gdmd_htotal ||
	    m->gdmd_vsync_start < m->gdmd_height ||
	    m->gdmd_vsync_end <= m->gdmd_vsync_start ||
	    m->gdmd_vsync_end > m->gdmd_vtotal ||
	    m->gdmd_pixel_clock_khz == 0 || m->gdmd_refresh_hz == 0 ||
	    (m->gdmd_bpc != 0 && m->gdmd_bpc != 8 &&
	    m->gdmd_bpc != 10 && m->gdmd_bpc != 12 &&
	    m->gdmd_bpc != 16) ||
	    (m->gdmd_color_space & ~GDI_COLOR_SPACE_MASK) != 0 ||
	    (m->gdmd_colorimetry & ~GDI_COLORIMETRY_MASK) != 0 ||
	    m->gdmd_vic > 255U ||
	    ((m->gdmd_flags & GDI_DISPLAY_MODE_FLAG_VRR) != 0 ?
	    (m->gdmd_vrr_min_hz == 0 ||
	    m->gdmd_vrr_max_hz < m->gdmd_vrr_min_hz) :
	    (m->gdmd_vrr_min_hz != 0 || m->gdmd_vrr_max_hz != 0)) ||
	    m->gdmd_reserved[0] != 0 || m->gdmd_reserved[1] != 0 ||
	    m->gdmd_reserved[2] != 0 || m->gdmd_reserved[3] != 0)
		return (EIO);
	return (0);
}

static int
gdi_ioc_display_modes(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_modes_t *ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	uint32_t i;
	uint32_t count = 0;
	int error = 0;
	boolean_t found = B_FALSE;

	ent = kmem_zalloc(sizeof (*ent), KM_SLEEP);
	if (ent == NULL)
		return (ENOMEM);
	if (ddi_copyin((void *)arg, ent, sizeof (*ent), mode) != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EFAULT);
	}
	if (ent->gdm_size != sizeof (*ent) ||
	    ent->gdm_version != GDI_DISPLAY_MODES_VERSION ||
	    ent->gdm_reserved0[0] != 0 || ent->gdm_reserved0[1] != 0 ||
	    ent->gdm_reserved0[2] != 0 || ent->gdm_reserved0[3] != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}
	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		kmem_free(ent, sizeof (*ent));
		return (error);
	}
	p = op->go_provider;
	for (i = 0; i < p->gpi_connector_count; i++) {
		if (p->gpi_connectors[i].gdcd_id ==
		    ent->gdm_connector_id) {
			found = B_TRUE;
			break;
		}
	}
	if (!found) {
		mutex_exit(&gdi_lock);
		kmem_free(ent, sizeof (*ent));
		return (ENOENT);
	}
	if (!p->gpi_has_display_ops ||
	    p->gpi_display_ops.gdo_get_modes == NULL) {
		mutex_exit(&gdi_lock);
		kmem_free(ent, sizeof (*ent));
		return (ENOTSUP);
	}
	(void) memset(ent->gdm_modes, 0, sizeof (ent->gdm_modes));
	error = p->gpi_display_ops.gdo_get_modes(
	    p->gpi_display_priv, ent->gdm_connector_id, ent->gdm_modes,
	    GDI_DISPLAY_MAX_MODES, &count);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		kmem_free(ent, sizeof (*ent));
		return (error);
	}
	if (count > GDI_DISPLAY_MAX_MODES) {
		mutex_exit(&gdi_lock);
		kmem_free(ent, sizeof (*ent));
		return (EIO);
	}
	for (i = 0; i < count; i++) {
		error = gdi_display_mode_validate(&ent->gdm_modes[i],
		    ent->gdm_connector_id, i);
		if (error != 0)
			break;
	}
	if (error != 0) {
		mutex_exit(&gdi_lock);
		kmem_free(ent, sizeof (*ent));
		return (error);
	}
	ent->gdm_count = count;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(ent, (void *)arg, sizeof (*ent), mode) != 0)
		error = EFAULT;
	kmem_free(ent, sizeof (*ent));
	return (error);
}

static int
gdi_display_audio_validate(const gdi_display_audio_desc_t *desc)
{
	uint32_t baseline;
	uint32_t mnl;
	uint32_t sad_count;
	uint32_t required;
	uint32_t i;

	if (desc == NULL || desc->gdad_reserved0 != 0 ||
	    (desc->gdad_flags & ~GDI_DISPLAY_AUDIO_FLAGS_MASK) != 0)
		return (EIO);
	if ((desc->gdad_flags & GDI_DISPLAY_AUDIO_FLAG_PRESENT) == 0) {
		if (desc->gdad_flags != 0 || desc->gdad_eld_size != 0 ||
		    desc->gdad_sad_count != 0 ||
		    desc->gdad_speaker_mask != 0 ||
		    desc->gdad_max_channels != 0 ||
		    desc->gdad_sample_rates != 0 ||
		    desc->gdad_formats != 0)
			return (EIO);
		return (0);
	}
	if ((desc->gdad_flags & GDI_DISPLAY_AUDIO_FLAG_ELD_VALID) == 0) {
		if (desc->gdad_eld_size != 0 ||
		    desc->gdad_sad_count != 0 ||
		    desc->gdad_speaker_mask != 0 ||
		    desc->gdad_max_channels != 0 ||
		    desc->gdad_sample_rates != 0 ||
		    desc->gdad_formats != 0)
			return (EIO);
		return (0);
	}
	if (desc->gdad_eld_size < 4 ||
	    desc->gdad_eld_size > GDI_DISPLAY_AUDIO_ELD_MAX ||
	    (desc->gdad_eld_size & 3U) != 0)
		return (EIO);
	if ((desc->gdad_eld[0] & 0xf8U) != (2U << 3))
		return (EIO);
	baseline = desc->gdad_eld[2];
	if (baseline == 0 || 4U + baseline * 4U != desc->gdad_eld_size)
		return (EIO);
	mnl = desc->gdad_eld[4] & 0x1fU;
	if (mnl > 16U)
		return (EIO);
	sad_count = desc->gdad_eld[5] >> 4;
	if (sad_count != desc->gdad_sad_count || sad_count > 15U)
		return (EIO);
	required = 20U - 4U + mnl + sad_count * 3U;
	if ((required + 3U) / 4U != baseline)
		return (EIO);
	if (desc->gdad_speaker_mask != (desc->gdad_eld[7] & 0x7fU) ||
	    desc->gdad_speaker_mask > GDI_DISPLAY_AUDIO_SPEAKER_MASK)
		return (EIO);
	if ((desc->gdad_sample_rates & ~GDI_DISPLAY_AUDIO_RATE_MASK) != 0 ||
	    (desc->gdad_formats & ~GDI_DISPLAY_AUDIO_FORMATS_MASK) != 0 ||
	    desc->gdad_max_channels > GDI_DISPLAY_AUDIO_MAX_CHANNELS)
		return (EIO);
	for (i = desc->gdad_eld_size; i < GDI_DISPLAY_AUDIO_ELD_MAX; i++) {
		if (desc->gdad_eld[i] != 0)
			return (EIO);
	}
	return (0);
}

static gdi_audio_consumer_inst_t *
gdi_audio_consumer_find_locked(const gdi_audio_consumer_t *consumer)
{
	gdi_audio_consumer_inst_t *inst;

	for (inst = list_head(&gdi_audio_consumers); inst != NULL;
	    inst = list_next(&gdi_audio_consumers, inst)) {
		if (inst->gaci_desc == consumer)
			return (inst);
	}
	return (NULL);
}

static boolean_t
gdi_audio_consumer_name_exists_locked(const char *name)
{
	gdi_audio_consumer_inst_t *inst;

	for (inst = list_head(&gdi_audio_consumers); inst != NULL;
	    inst = list_next(&gdi_audio_consumers, inst)) {
		if (strcmp(inst->gaci_name, name) == 0)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static gdi_audio_endpoint_inst_t *
gdi_audio_endpoint_find_locked(gdi_provider_inst_t *provider,
    uint32_t connector_id)
{
	gdi_audio_endpoint_inst_t *ep;

	for (ep = list_head(&gdi_audio_endpoints); ep != NULL;
	    ep = list_next(&gdi_audio_endpoints, ep)) {
		if (ep->gaei_provider == provider &&
		    ep->gaei_connector_id == connector_id)
			return (ep);
	}
	return (NULL);
}

static gdi_audio_endpoint_inst_t *
gdi_audio_endpoint_find_id_locked(uint64_t endpoint_id)
{
	gdi_audio_endpoint_inst_t *ep;

	for (ep = list_head(&gdi_audio_endpoints); ep != NULL;
	    ep = list_next(&gdi_audio_endpoints, ep)) {
		if (ep->gaei_id == endpoint_id)
			return (ep);
	}
	return (NULL);
}

static void
gdi_audio_endpoint_fill(const gdi_audio_endpoint_inst_t *ep,
    gdi_audio_endpoint_t *out)
{
	(void) memset(out, 0, sizeof (*out));
	out->gae_size = sizeof (*out);
	out->gae_version = GDI_AUDIO_ENDPOINT_VERSION;
	out->gae_id = ep->gaei_id;
	out->gae_connector_id = ep->gaei_connector_id;
	(void) strlcpy(out->gae_provider, ep->gaei_provider->gpi_name,
	    sizeof (out->gae_provider));
	out->gae_desc = ep->gaei_desc;
}

static void
gdi_audio_endpoint_notify_add_locked(gdi_audio_endpoint_inst_t *ep)
{
	gdi_audio_endpoint_t pub;
	gdi_audio_consumer_inst_t *inst;

	gdi_audio_endpoint_fill(ep, &pub);
	for (inst = list_head(&gdi_audio_consumers); inst != NULL;
	    inst = list_next(&gdi_audio_consumers, inst)) {
		if (inst->gaci_desc->gac_ops->gaco_endpoint_add != NULL) {
			inst->gaci_desc->gac_ops->gaco_endpoint_add(
			    inst->gaci_desc->gac_priv, &pub);
		}
	}
}

static void
gdi_audio_endpoint_notify_update_locked(gdi_audio_endpoint_inst_t *ep)
{
	gdi_audio_endpoint_t pub;
	gdi_audio_consumer_inst_t *inst;

	gdi_audio_endpoint_fill(ep, &pub);
	for (inst = list_head(&gdi_audio_consumers); inst != NULL;
	    inst = list_next(&gdi_audio_consumers, inst)) {
		if (inst->gaci_desc->gac_ops->gaco_endpoint_update != NULL) {
			inst->gaci_desc->gac_ops->gaco_endpoint_update(
			    inst->gaci_desc->gac_priv, &pub);
		}
	}
}

static void
gdi_audio_endpoint_notify_remove_locked(const gdi_audio_endpoint_t *pub)
{
	gdi_audio_consumer_inst_t *inst;

	for (inst = list_head(&gdi_audio_consumers); inst != NULL;
	    inst = list_next(&gdi_audio_consumers, inst)) {
		if (inst->gaci_desc->gac_ops->gaco_endpoint_remove != NULL) {
			inst->gaci_desc->gac_ops->gaco_endpoint_remove(
			    inst->gaci_desc->gac_priv, pub);
		}
	}
}

static int
gdi_display_audio_refresh_locked(gdi_provider_inst_t *p,
    uint32_t connector_id)
{
	gdi_display_audio_desc_t desc;
	gdi_audio_endpoint_inst_t *ep;
	gdi_audio_endpoint_t pub;
	boolean_t present;
	int error;

	if (p == NULL || !p->gpi_published || p->gpi_withdrawn)
		return (0);
	(void) memset(&desc, 0, sizeof (desc));
	if (!p->gpi_has_display_ops ||
	    p->gpi_display_ops.gdo_get_audio == NULL) {
		present = B_FALSE;
	} else {
		error = p->gpi_display_ops.gdo_get_audio(
		    p->gpi_display_priv, connector_id, &desc);
		if (error != 0)
			return (error);
		error = gdi_display_audio_validate(&desc);
		if (error != 0)
			return (error);
		present = (desc.gdad_flags &
		    GDI_DISPLAY_AUDIO_FLAG_PRESENT) != 0;
	}
	ep = gdi_audio_endpoint_find_locked(p, connector_id);
	if (!present) {
		if (ep == NULL)
			return (0);
		if (ep->gaei_enabled) {
			if (!p->gpi_has_display_ops ||
			    p->gpi_display_ops.gdo_audio_disable == NULL)
				return (EIO);
			error = p->gpi_display_ops.gdo_audio_disable(
			    p->gpi_display_priv, connector_id, 0);
			if (error != 0)
				return (error);
			ep->gaei_enabled = B_FALSE;
			(void) memset(&ep->gaei_config, 0,
			    sizeof (ep->gaei_config));
		}
		ep->gaei_consumer = NULL;
		gdi_audio_endpoint_fill(ep, &pub);
		list_remove(&gdi_audio_endpoints, ep);
		gdi_audio_endpoint_notify_remove_locked(&pub);
		kmem_free(ep, sizeof (*ep));
		return (0);
	}
	if (ep == NULL) {
		ep = kmem_zalloc(sizeof (*ep), KM_SLEEP);
		if (ep == NULL)
			return (ENOMEM);
		list_link_init(&ep->gaei_link);
		ep->gaei_id = gdi_next_audio_endpoint_id++;
		if (ep->gaei_id == 0)
			ep->gaei_id = gdi_next_audio_endpoint_id++;
		ep->gaei_provider = p;
		ep->gaei_connector_id = connector_id;
		ep->gaei_desc = desc;
		list_insert_tail(&gdi_audio_endpoints, ep);
		gdi_audio_endpoint_notify_add_locked(ep);
		return (0);
	}
	if (memcmp(&ep->gaei_desc, &desc, sizeof (desc)) != 0) {
		ep->gaei_desc = desc;
		gdi_audio_endpoint_notify_update_locked(ep);
	}
	return (0);
}

static void
gdi_display_audio_sync_provider_locked(gdi_provider_inst_t *p)
{
	uint32_t i;

	if (p == NULL || !p->gpi_has_display_ops ||
	    p->gpi_display_ops.gdo_get_audio == NULL)
		return;
	for (i = 0; i < p->gpi_connector_count; i++) {
		(void) gdi_display_audio_refresh_locked(p,
		    p->gpi_connectors[i].gdcd_id);
	}
}

static void
gdi_display_audio_remove_provider_locked(gdi_provider_inst_t *p)
{
	gdi_audio_endpoint_inst_t *ep;
	gdi_audio_endpoint_t pub;

	for (;;) {
		ep = NULL;
		for (ep = list_head(&gdi_audio_endpoints); ep != NULL;
		    ep = list_next(&gdi_audio_endpoints, ep)) {
			if (ep->gaei_provider == p)
				break;
		}
		if (ep == NULL)
			break;
		if (ep->gaei_enabled && p->gpi_has_display_ops &&
		    p->gpi_display_ops.gdo_audio_disable != NULL) {
			(void) p->gpi_display_ops.gdo_audio_disable(
			    p->gpi_display_priv, ep->gaei_connector_id, 0);
		}
		ep->gaei_enabled = B_FALSE;
		ep->gaei_consumer = NULL;
		gdi_audio_endpoint_fill(ep, &pub);
		list_remove(&gdi_audio_endpoints, ep);
		gdi_audio_endpoint_notify_remove_locked(&pub);
		kmem_free(ep, sizeof (*ep));
	}
}

static uint32_t
gdi_audio_rate_bit(uint32_t hz)
{
	switch (hz) {
	case 32000:
		return (GDI_DISPLAY_AUDIO_RATE_32K);
	case 44100:
		return (GDI_DISPLAY_AUDIO_RATE_44K1);
	case 48000:
		return (GDI_DISPLAY_AUDIO_RATE_48K);
	case 88200:
		return (GDI_DISPLAY_AUDIO_RATE_88K2);
	case 96000:
		return (GDI_DISPLAY_AUDIO_RATE_96K);
	case 176400:
		return (GDI_DISPLAY_AUDIO_RATE_176K4);
	case 192000:
		return (GDI_DISPLAY_AUDIO_RATE_192K);
	default:
		return (0);
	}
}

static int
gdi_audio_config_validate(const gdi_audio_config_t *cfg,
    const gdi_display_audio_desc_t *desc)
{
	uint32_t rate_bit;

	if (cfg == NULL || cfg->gac_size != sizeof (*cfg) ||
	    cfg->gac_version != GDI_AUDIO_CONFIG_VERSION ||
	    cfg->gac_reserved0 != 0 || cfg->gac_reserved1 != 0 ||
	    (cfg->gac_flags & ~GDI_AUDIO_CONFIG_FLAGS_MASK) != 0 ||
	    cfg->gac_format != GDI_AUDIO_FORMAT_LPCM ||
	    cfg->gac_channels == 0 ||
	    cfg->gac_channels > GDI_DISPLAY_AUDIO_MAX_CHANNELS)
		return (EINVAL);
	rate_bit = gdi_audio_rate_bit(cfg->gac_sample_rate_hz);
	if (rate_bit == 0)
		return (EINVAL);
	if ((desc->gdad_flags & GDI_DISPLAY_AUDIO_FLAG_ELD_VALID) == 0 ||
	    (desc->gdad_sample_rates & rate_bit) == 0 ||
	    (desc->gdad_formats & GDI_DISPLAY_AUDIO_FORMAT_LPCM) == 0 ||
	    (desc->gdad_max_channels != 0 &&
	    cfg->gac_channels > desc->gdad_max_channels))
		return (ENOTSUP);
	return (0);
}

static int
gdi_audio_consumer_validate(const gdi_audio_consumer_t *consumer)
{
	const gdi_audio_consumer_ops_t *ops;

	if (consumer == NULL || consumer->gac_size != sizeof (*consumer) ||
	    consumer->gac_version != GDI_AUDIO_CONSUMER_VERSION ||
	    consumer->gac_name == NULL || consumer->gac_name[0] == '\0' ||
	    strnlen(consumer->gac_name, GDI_AUDIO_CONSUMER_NAME_MAX) >=
	    GDI_AUDIO_CONSUMER_NAME_MAX || consumer->gac_ops == NULL)
		return (EINVAL);
	ops = consumer->gac_ops;
	if (ops->gaco_size != sizeof (*ops) ||
	    ops->gaco_version != GDI_AUDIO_CONSUMER_OPS_VERSION ||
	    ops->gaco_endpoint_add == NULL ||
	    ops->gaco_endpoint_remove == NULL)
		return (EINVAL);
	return (0);
}

int
gdi_audio_consumer_register(const gdi_audio_consumer_t *consumer)
{
	gdi_audio_consumer_inst_t *inst;
	gdi_audio_endpoint_inst_t *ep;
	gdi_audio_endpoint_t pub;
	int error;

	error = gdi_audio_consumer_validate(consumer);
	if (error != 0)
		return (error);
	inst = kmem_zalloc(sizeof (*inst), KM_SLEEP);
	if (inst == NULL)
		return (ENOMEM);
	list_link_init(&inst->gaci_link);
	inst->gaci_desc = consumer;
	(void) strlcpy(inst->gaci_name, consumer->gac_name,
	    sizeof (inst->gaci_name));

	mutex_enter(&gdi_lock);
	if (gdi_audio_consumer_find_locked(consumer) != NULL ||
	    gdi_audio_consumer_name_exists_locked(inst->gaci_name)) {
		mutex_exit(&gdi_lock);
		kmem_free(inst, sizeof (*inst));
		return (EEXIST);
	}
	list_insert_tail(&gdi_audio_consumers, inst);
	for (ep = list_head(&gdi_audio_endpoints); ep != NULL;
	    ep = list_next(&gdi_audio_endpoints, ep)) {
		if (consumer->gac_ops->gaco_endpoint_add == NULL)
			continue;
		gdi_audio_endpoint_fill(ep, &pub);
		consumer->gac_ops->gaco_endpoint_add(consumer->gac_priv,
		    &pub);
	}
	mutex_exit(&gdi_lock);
	return (0);
}

int
gdi_audio_consumer_unregister(const gdi_audio_consumer_t *consumer)
{
	gdi_audio_consumer_inst_t *inst;
	gdi_audio_endpoint_inst_t *ep;
	int error;

	error = gdi_audio_consumer_validate(consumer);
	if (error != 0)
		return (error);
	mutex_enter(&gdi_lock);
	inst = gdi_audio_consumer_find_locked(consumer);
	if (inst == NULL) {
		mutex_exit(&gdi_lock);
		return (EINVAL);
	}
	for (ep = list_head(&gdi_audio_endpoints); ep != NULL;
	    ep = list_next(&gdi_audio_endpoints, ep)) {
		if (ep->gaei_consumer != inst || !ep->gaei_enabled)
			continue;
		if (!ep->gaei_provider->gpi_has_display_ops ||
		    ep->gaei_provider->gpi_display_ops.gdo_audio_disable ==
		    NULL) {
			error = EIO;
			break;
		}
		error = ep->gaei_provider->gpi_display_ops.gdo_audio_disable(
		    ep->gaei_provider->gpi_display_priv,
		    ep->gaei_connector_id, 0);
		if (error != 0)
			break;
		ep->gaei_enabled = B_FALSE;
		(void) memset(&ep->gaei_config, 0,
		    sizeof (ep->gaei_config));
	}
	if (error == 0) {
		for (ep = list_head(&gdi_audio_endpoints); ep != NULL;
		    ep = list_next(&gdi_audio_endpoints, ep)) {
			if (ep->gaei_consumer == inst)
				ep->gaei_consumer = NULL;
		}
		list_remove(&gdi_audio_consumers, inst);
		kmem_free(inst, sizeof (*inst));
	}
	mutex_exit(&gdi_lock);
	return (error);
}

int
gdi_audio_consumer_bind(const gdi_audio_consumer_t *consumer,
    uint64_t endpoint_id)
{
	gdi_audio_consumer_inst_t *inst;
	gdi_audio_endpoint_inst_t *ep;
	int error;

	error = gdi_audio_consumer_validate(consumer);
	if (error != 0)
		return (error);
	mutex_enter(&gdi_lock);
	inst = gdi_audio_consumer_find_locked(consumer);
	if (inst == NULL) {
		mutex_exit(&gdi_lock);
		return (EINVAL);
	}
	ep = gdi_audio_endpoint_find_id_locked(endpoint_id);
	if (ep == NULL)
		error = ENOENT;
	else if (ep->gaei_consumer != NULL && ep->gaei_consumer != inst)
		error = EBUSY;
	else
		ep->gaei_consumer = inst;
	mutex_exit(&gdi_lock);
	return (error);
}

int
gdi_audio_consumer_unbind(const gdi_audio_consumer_t *consumer,
    uint64_t endpoint_id)
{
	gdi_audio_consumer_inst_t *inst;
	gdi_audio_endpoint_inst_t *ep;
	int error = 0;

	error = gdi_audio_consumer_validate(consumer);
	if (error != 0)
		return (error);
	mutex_enter(&gdi_lock);
	inst = gdi_audio_consumer_find_locked(consumer);
	if (inst == NULL) {
		mutex_exit(&gdi_lock);
		return (EINVAL);
	}
	ep = gdi_audio_endpoint_find_id_locked(endpoint_id);
	if (ep == NULL)
		error = ENOENT;
	else if (ep->gaei_consumer != inst)
		error = EINVAL;
	else if (ep->gaei_enabled)
		error = EBUSY;
	else
		ep->gaei_consumer = NULL;
	mutex_exit(&gdi_lock);
	return (error);
}

int
gdi_audio_consumer_enable(const gdi_audio_consumer_t *consumer,
    uint64_t endpoint_id, const gdi_audio_config_t *config)
{
	gdi_audio_consumer_inst_t *inst;
	gdi_audio_endpoint_inst_t *ep;
	int error;

	error = gdi_audio_consumer_validate(consumer);
	if (error != 0)
		return (error);
	mutex_enter(&gdi_lock);
	inst = gdi_audio_consumer_find_locked(consumer);
	if (inst == NULL) {
		mutex_exit(&gdi_lock);
		return (EINVAL);
	}
	ep = gdi_audio_endpoint_find_id_locked(endpoint_id);
	if (ep == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOENT);
	}
	if (ep->gaei_consumer != inst) {
		mutex_exit(&gdi_lock);
		return (EINVAL);
	}
	if (ep->gaei_enabled) {
		mutex_exit(&gdi_lock);
		return (EBUSY);
	}
	error = gdi_audio_config_validate(config, &ep->gaei_desc);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	if (!ep->gaei_provider->gpi_has_display_ops ||
	    ep->gaei_provider->gpi_display_ops.gdo_audio_enable == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOTSUP);
	}
	error = ep->gaei_provider->gpi_display_ops.gdo_audio_enable(
	    ep->gaei_provider->gpi_display_priv, ep->gaei_connector_id,
	    config);
	if (error == 0) {
		ep->gaei_config = *config;
		ep->gaei_enabled = B_TRUE;
	}
	mutex_exit(&gdi_lock);
	return (error);
}

int
gdi_audio_consumer_disable(const gdi_audio_consumer_t *consumer,
    uint64_t endpoint_id, uint32_t flags)
{
	gdi_audio_consumer_inst_t *inst;
	gdi_audio_endpoint_inst_t *ep;
	int error;

	error = gdi_audio_consumer_validate(consumer);
	if (error != 0)
		return (error);
	if ((flags & ~GDI_AUDIO_DISABLE_FLAGS_MASK) != 0)
		return (EINVAL);
	mutex_enter(&gdi_lock);
	inst = gdi_audio_consumer_find_locked(consumer);
	if (inst == NULL) {
		mutex_exit(&gdi_lock);
		return (EINVAL);
	}
	ep = gdi_audio_endpoint_find_id_locked(endpoint_id);
	if (ep == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOENT);
	}
	if (ep->gaei_consumer != inst) {
		mutex_exit(&gdi_lock);
		return (EINVAL);
	}
	if (!ep->gaei_enabled) {
		mutex_exit(&gdi_lock);
		return (0);
	}
	if (!ep->gaei_provider->gpi_has_display_ops ||
	    ep->gaei_provider->gpi_display_ops.gdo_audio_disable == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOTSUP);
	}
	error = ep->gaei_provider->gpi_display_ops.gdo_audio_disable(
	    ep->gaei_provider->gpi_display_priv, ep->gaei_connector_id,
	    flags);
	if (error == 0) {
		ep->gaei_enabled = B_FALSE;
		(void) memset(&ep->gaei_config, 0,
		    sizeof (ep->gaei_config));
	}
	mutex_exit(&gdi_lock);
	return (error);
}

static int
gdi_ioc_display_audio(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_audio_t ent;
	gdi_display_audio_desc_t desc;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	uint32_t i;
	boolean_t found = B_FALSE;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gda_size != sizeof (ent) ||
	    ent.gda_version != GDI_DISPLAY_AUDIO_VERSION ||
	    ent.gda_reserved0 != 0 || ent.gda_reserved1 != 0 ||
	    ent.gda_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	for (i = 0; i < p->gpi_connector_count; i++) {
		if (p->gpi_connectors[i].gdcd_id == ent.gda_connector_id) {
			found = B_TRUE;
			break;
		}
	}
	if (!found) {
		mutex_exit(&gdi_lock);
		return (ENOENT);
	}
	if (!p->gpi_has_display_ops ||
	    p->gpi_display_ops.gdo_get_audio == NULL) {
		mutex_exit(&gdi_lock);
		return (ENOTSUP);
	}
	(void) memset(&desc, 0, sizeof (desc));
	error = p->gpi_display_ops.gdo_get_audio(p->gpi_display_priv,
	    ent.gda_connector_id, &desc);
	if (error == 0)
		error = gdi_display_audio_validate(&desc);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	(void) memset(ent.gda_eld, 0, sizeof (ent.gda_eld));
	ent.gda_flags = desc.gdad_flags;
	ent.gda_eld_size = desc.gdad_eld_size;
	ent.gda_sad_count = desc.gdad_sad_count;
	ent.gda_speaker_mask = desc.gdad_speaker_mask;
	ent.gda_max_channels = desc.gdad_max_channels;
	ent.gda_sample_rates = desc.gdad_sample_rates;
	ent.gda_formats = desc.gdad_formats;
	ent.gda_reserved0 = 0;
	ent.gda_reserved1 = 0;
	ent.gda_reserved2 = 0;
	if (desc.gdad_eld_size != 0) {
		(void) memcpy(ent.gda_eld, desc.gdad_eld,
		    desc.gdad_eld_size);
	}
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_stats(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_stats_t ent;
	gdi_display_commit_t *commit;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdst_size != sizeof (ent) ||
	    ent.gdst_version != GDI_DISPLAY_STATS_VERSION ||
	    ent.gdst_reserved0 != 0 || ent.gdst_reserved1 != 0 ||
	    ent.gdst_reserved64[0] != 0 || ent.gdst_reserved64[1] != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdst_size = sizeof (ent);
	ent.gdst_version = GDI_DISPLAY_STATS_VERSION;
	ent.gdst_topology_generation = gdi_display_topology_gen;
	ent.gdst_owner_present = p->gpi_display_owner != NULL ? 1U : 0U;
	ent.gdst_powered = p->gpi_display_powered ? 1U : 0U;
	ent.gdst_active_scanouts = p->gpi_scanout_count;
	ent.gdst_reset_count = p->gpi_display_reset_count;
	ent.gdst_event_queue_peak = p->gpi_display_event_peak;
	ent.gdst_commits_created = p->gpi_display_commits_created;
	ent.gdst_commits_completed = p->gpi_display_commits_completed;
	ent.gdst_commits_failed = p->gpi_display_commits_failed;
	ent.gdst_power_off_count = p->gpi_display_power_off_count;
	ent.gdst_leases_revoked = p->gpi_display_leases_revoked;
	ent.gdst_events_dropped = p->gpi_display_events_dropped;
	for (commit = list_head(&gdi_display_commits); commit != NULL;
	    commit = list_next(&gdi_display_commits, commit)) {
		if (commit->gdc_provider != p)
			continue;
		if (commit->gdc_state == GDI_DISPLAY_STATE_PENDING)
			ent.gdst_commits_pending++;
		else if (commit->gdc_state == GDI_DISPLAY_STATE_ACTIVE)
			ent.gdst_commits_active++;
	}
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_owner_acquire(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_owner_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	gdi_display_lease_handle_t *lh = NULL;
	gdi_display_lease_t *lease = NULL;
	uint32_t lease_handle;
	boolean_t use_lease;
	boolean_t use_revoke;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdo_size != sizeof (ent) ||
	    ent.gdo_version != GDI_DISPLAY_OWNER_VERSION ||
	    (ent.gdo_flags & ~GDI_DISPLAY_OWNER_FLAGS_MASK) != 0 ||
	    ent.gdo_reserved[0] != 0 || ent.gdo_reserved[1] != 0 ||
	    ent.gdo_reserved[2] != 0 || ent.gdo_reserved[3] != 0)
		return (EINVAL);
	use_lease = (ent.gdo_flags & GDI_DISPLAY_OWNER_FLAG_LEASE) != 0;
	use_revoke = (ent.gdo_flags & GDI_DISPLAY_OWNER_FLAG_REVOKE) != 0;
	if (use_lease && use_revoke)
		return (EINVAL);
	lease_handle = ent.gdo_lease_handle;
	if (use_lease && lease_handle == 0)
		return (EINVAL);
	if (!use_lease && lease_handle != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	if (use_lease) {
		lh = gdi_display_lease_handle_find_locked(op, lease_handle);
		if (lh == NULL) {
			mutex_exit(&gdi_lock);
			return (EBADF);
		}
		lease = lh->gdlh_lease;
		if (lease->gdl_provider != p) {
			mutex_exit(&gdi_lock);
			return (EINVAL);
		}
		if (lease->gdl_state != GDI_DISPLAY_LEASE_STATE_ACTIVE) {
			mutex_exit(&gdi_lock);
			return (EACCES);
		}
	}
	error = gdi_display_owner_acquire_locked(op, p, ent.gdo_flags,
	    lease);
	if (error == 0)
		gdi_display_owner_fill_locked(p, op, &ent);
	mutex_exit(&gdi_lock);
	if (error != 0)
		return (error);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_owner_release(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_owner_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdo_size != sizeof (ent) ||
	    ent.gdo_version != GDI_DISPLAY_OWNER_VERSION ||
	    ent.gdo_flags != 0 || ent.gdo_lease_handle != 0 ||
	    ent.gdo_reserved[0] != 0 || ent.gdo_reserved[1] != 0 ||
	    ent.gdo_reserved[2] != 0 || ent.gdo_reserved[3] != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_role_state == GDI_ROLE_STATE_SUSPENDED ||
	    p->gpi_role_state == GDI_ROLE_STATE_RESUMING) {
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	if (p->gpi_display_owner != op) {
		mutex_exit(&gdi_lock);
		return (EACCES);
	}
	error = gdi_display_scanout_release_locked(p, B_FALSE);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gdi_display_commits_terminalize_provider_locked(p);
	p->gpi_display_owner = NULL;
	if (p->gpi_display_owner_lease != NULL) {
		gdi_display_lease_release_locked(
		    p->gpi_display_owner_lease);
		p->gpi_display_owner_lease = NULL;
	}
	p->gpi_display_owner_gen++;
	gdi_display_event_post_locked(p,
	    GDI_DISPLAY_EVENT_OWNER_CHANGED, p->gpi_display_owner_gen, 0, 0);
	gdi_open_release_locked(op);
	gdi_job_progress_locked();
	gdi_display_owner_fill_locked(p, op, &ent);
	mutex_exit(&gdi_lock);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_owner_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_owner_t ent;
	gdi_open_t *op;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdo_size != sizeof (ent) ||
	    ent.gdo_version != GDI_DISPLAY_OWNER_VERSION ||
	    ent.gdo_flags != 0 || ent.gdo_lease_handle != 0 ||
	    ent.gdo_reserved[0] != 0 || ent.gdo_reserved[1] != 0 ||
	    ent.gdo_reserved[2] != 0 || ent.gdo_reserved[3] != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gdi_display_owner_fill_locked(op->go_provider, op, &ent);
	mutex_exit(&gdi_lock);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_lease_create(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_lease_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	gdi_display_lease_t *lease;
	gdi_display_lease_handle_t *h;
	uint32_t handle;
	uint32_t count;
	gdi_display_lease_handle_t *it;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GDI_DISPLAY_LEASE_VERSION ||
	    (ent.gdl_flags & ~GDI_DISPLAY_LEASE_FLAGS_MASK) != 0 ||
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

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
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
	if (count >= GDI_DISPLAY_LEASE_MAX_PER_CLIENT ||
	    gdi_display_lease_count >= GDI_DISPLAY_LEASE_MAX_GLOBAL) {
		gdi_limit_denied_locked(op, GDI_DENY_LEASE,
		    gdi_display_lease_count,
		    GDI_DISPLAY_LEASE_MAX_GLOBAL);
		error = ENOSPC;
		goto fail;
	}
	if (gdi_display_lease_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail;
	}
	lease->gdl_id = gdi_next_display_lease_id++;
	if (gdi_next_display_lease_id == 0)
		gdi_next_display_lease_id = 1;
	lease->gdl_state = GDI_DISPLAY_LEASE_STATE_ACTIVE;
	lease->gdl_flags = ent.gdl_flags;
	lease->gdl_generation = 1;
	lease->gdl_provider = p;
	lease->gdl_creator = op;
	gdi_provider_hold_locked(p);
	gdi_open_hold_locked(op);
	list_insert_tail(&gdi_display_leases, lease);
	gdi_display_lease_count++;
	GDI_SDT5(lease__create, lease->gdl_id, lease->gdl_flags,
	    p->gpi_instance, op->go_zoneid, lease->gdl_state);
	handle = gdi_display_lease_handle_add_locked(op, lease, h,
	    GDI_EXPORT_LEASE_RIGHTS);
	ASSERT(handle != 0);
	h = NULL;
	ent.gdl_handle = handle;
	ent.gdl_object_id = lease->gdl_id;
	ent.gdl_state = lease->gdl_state;
	ent.gdl_generation = lease->gdl_generation;
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);
	error = ddi_copyout(&ent, (void *)arg, sizeof (ent), mode);
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	return (error == 0 ? 0 : EFAULT);

fail:
	mutex_exit(&gdi_lock);
	kmem_free(lease, sizeof (*lease));
	if (h != NULL)
		kmem_free(h, sizeof (*h));
	return (error);
}

static int
gdi_ioc_display_lease_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_lease_t ent;
	gdi_open_t *op;
	gdi_display_lease_handle_t *h;
	gdi_display_lease_t *lease;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GDI_DISPLAY_LEASE_VERSION ||
	    ent.gdl_flags != 0 || ent.gdl_reserved0 != 0 ||
	    ent.gdl_reserved1 != 0 || ent.gdl_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	h = gdi_display_lease_handle_find_locked(op, ent.gdl_handle);
	if (h == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	lease = h->gdlh_lease;
	ent.gdl_object_id = lease->gdl_id;
	ent.gdl_state = lease->gdl_state;
	ent.gdl_generation = lease->gdl_generation;
	ent.gdl_flags = lease->gdl_flags;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_lease_revoke(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_lease_t ent;
	gdi_open_t *op;
	gdi_display_lease_handle_t *h;
	gdi_display_lease_t *lease;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GDI_DISPLAY_LEASE_VERSION ||
	    ent.gdl_flags != 0 || ent.gdl_reserved0 != 0 ||
	    ent.gdl_reserved1 != 0 || ent.gdl_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	h = gdi_display_lease_handle_find_locked(op, ent.gdl_handle);
	if (h == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	lease = h->gdlh_lease;
	if (lease->gdl_creator != op &&
	    lease->gdl_provider->gpi_display_owner != op) {
		mutex_exit(&gdi_lock);
		return (EACCES);
	}
	gdi_display_lease_revoke_locked(lease);
	ent.gdl_object_id = lease->gdl_id;
	ent.gdl_state = lease->gdl_state;
	ent.gdl_generation = lease->gdl_generation;
	ent.gdl_flags = lease->gdl_flags;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_lease_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_lease_t ent;
	gdi_open_t *op;
	gdi_display_lease_handle_t *h;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdl_size != sizeof (ent) ||
	    ent.gdl_version != GDI_DISPLAY_LEASE_VERSION ||
	    ent.gdl_flags != 0 || ent.gdl_reserved0 != 0 ||
	    ent.gdl_reserved1 != 0 || ent.gdl_reserved2 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	h = gdi_display_lease_handle_find_locked(op, ent.gdl_handle);
	if (h == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_display_lease_handle_remove_locked(h);
	mutex_exit(&gdi_lock);
	return (0);
}

static uint32_t
gdi_display_format_bpp(uint32_t format)
{
	switch (format) {
	case GDI_FORMAT_XRGB8888:
	case GDI_FORMAT_ARGB8888:
	case GDI_FORMAT_XBGR8888:
	case GDI_FORMAT_XRGB2101010:
	case GDI_FORMAT_ARGB2101010:
	case GDI_FORMAT_XBGR2101010:
		return (4);
	case GDI_FORMAT_XRGB16161616:
		return (8);
	case GDI_FORMAT_YUV444_8:
		return (3);
	case GDI_FORMAT_YUV444_10:
	case GDI_FORMAT_YUV420_10:
		return (4);
	case GDI_FORMAT_YUV422_8:
	case GDI_FORMAT_YUV420_8:
		return (2);
	default:
		return (0);
	}
}

static int
gdi_display_head_index_locked(gdi_provider_inst_t *p, uint32_t head_id)
{
	uint32_t i;

	for (i = 0; i < p->gpi_head_count; i++) {
		if (p->gpi_heads[i].gdhd_id == head_id)
			return ((int)i);
	}
	return (-1);
}

static int
gdi_display_plane_index_locked(gdi_provider_inst_t *p,
    uint32_t plane_id)
{
	uint32_t i;

	for (i = 0; i < p->gpi_plane_count; i++) {
		if (p->gpi_planes[i].gdpd_id == plane_id)
			return ((int)i);
	}
	return (-1);
}

static int
gdi_display_connector_index_locked(gdi_provider_inst_t *p,
    uint32_t connector_id)
{
	uint32_t i;

	for (i = 0; i < p->gpi_connector_count; i++) {
		if (p->gpi_connectors[i].gdcd_id == connector_id)
			return ((int)i);
	}
	return (-1);
}

static int
gdi_ioc_display_commit(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_commit_t *ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	gdi_display_commit_t *commit = NULL;
	gdi_display_handle_t *gdh = NULL;
	gdi_sync_t *cfence = NULL;
	gdi_sync_t *rfence = NULL;
	gdi_sync_handle_t *csh = NULL;
	gdi_sync_handle_t *rsh = NULL;
	gdi_display_state_t state;
	gdi_display_plane_state_t *ps;
	gdi_display_plane_desc_t *pd;
	gdi_display_head_state_t *hs;
	gdi_display_head_desc_t *hd;
	gdi_display_connector_desc_t *cd;
	gdi_bo_handle_t *gbh;
	gdi_bo_t *bo;
	gdi_memory_domain_entry_t *domain;
	gdi_sync_handle_t *dsh;
	gdi_sync_t *dep_syncs[GDI_DISPLAY_MAX_DEPS];
	uint64_t dep_points[GDI_DISPLAY_MAX_DEPS];
	uint32_t dep_count = 0;
	uint32_t i;
	uint32_t j;
	uint32_t handle;
	uint32_t cfence_handle = 0;
	uint32_t rfence_handle = 0;
	uint32_t bpp;
	uint32_t planes_per_head[GDI_DISPLAY_MAX_HEADS];
	uint32_t total_modes;
	uint32_t dst_w;
	uint32_t dst_h;
	uint64_t end;
	uint64_t src_end;
	uint64_t us;
	clock_t deadline = 0;
	boolean_t validate_only;
	boolean_t blocking;
	boolean_t all_sat;
	boolean_t any_err;
	boolean_t infinite;
	int hi;
	int pi;
	int ci;
	int error = 0;

	ent = kmem_zalloc(sizeof (*ent), KM_SLEEP);
	if (ent == NULL)
		return (ENOMEM);
	if (ddi_copyin((void *)arg, ent, sizeof (*ent), mode) != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EFAULT);
	}
	if (ent->gdc_size != sizeof (*ent) ||
	    ent->gdc_version != GDI_DISPLAY_VERSION ||
	    (ent->gdc_flags & ~GDI_DISPLAY_COMMIT_FLAGS_MASK) != 0 ||
	    ent->gdc_plane_count == 0 ||
	    ent->gdc_plane_count > GDI_DISPLAY_MAX_PLANES ||
	    ent->gdc_head_count == 0 ||
	    ent->gdc_head_count > GDI_DISPLAY_MAX_HEADS ||
	    ent->gdc_dep_count > GDI_DISPLAY_MAX_DEPS ||
	    ent->gdc_reserved_align != 0 ||
	    ent->gdc_reserved0 != 0 || ent->gdc_reserved2 != 0 ||
	    ent->gdc_reserved1[0] != 0 || ent->gdc_reserved1[1] != 0 ||
	    ent->gdc_reserved1[2] != 0 || ent->gdc_reserved1[3] != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}
	validate_only =
	    (ent->gdc_flags & GDI_DISPLAY_COMMIT_FLAG_VALIDATE) != 0;
	blocking = (ent->gdc_flags & GDI_DISPLAY_COMMIT_FLAG_BLOCKING) != 0;
	if (validate_only &&
	    (ent->gdc_flags & (GDI_DISPLAY_COMMIT_FLAG_BLOCKING |
	    GDI_DISPLAY_COMMIT_FLAG_TEST_MASK)) != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}
	if (validate_only && ent->gdc_dep_count != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}
	if ((ent->gdc_flags & GDI_DISPLAY_COMMIT_FLAG_TEST_STUCK) != 0 &&
	    (ent->gdc_flags & (GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED |
	    GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL)) != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}
	if ((ent->gdc_flags & GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED) != 0) {
		if (ent->gdc_delay_ns == 0 ||
		    ent->gdc_delay_ns > GDI_DISPLAY_DELAY_MAX_NS) {
			kmem_free(ent, sizeof (*ent));
			return (EINVAL);
		}
	} else if (ent->gdc_delay_ns != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}
	if (!blocking && ent->gdc_timeout_ns != 0) {
		kmem_free(ent, sizeof (*ent));
		return (EINVAL);
	}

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
			kmem_free(ent, sizeof (*ent));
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
	(void) memset(planes_per_head, 0, sizeof (planes_per_head));
	state.gds_head_count = ent->gdc_head_count;
	state.gds_plane_count = ent->gdc_plane_count;
	if (commit != NULL) {
		commit->gdc_plane_count = ent->gdc_plane_count;
		commit->gdc_head_count = ent->gdc_head_count;
	}

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0)
		goto fail;
	p = op->go_provider;
	if (!p->gpi_has_display_ops ||
	    p->gpi_display_ops.gdo_get_modes == NULL ||
	    p->gpi_display_ops.gdo_validate == NULL ||
	    p->gpi_display_ops.gdo_commit == NULL) {
		error = ENOTSUP;
		goto fail;
	}
	if (!p->gpi_display_powered) {
		error = EIO;
		goto fail;
	}
	if (p->gpi_display_owner != op) {
		error = EACCES;
		goto fail;
	}
	domain = gdi_default_memory_domain_locked(p);
	if (domain == NULL) {
		error = ENOTSUP;
		goto fail;
	}

	/* Validate head state and mode/color/HDR/VRR capability requests. */
	for (i = 0; i < ent->gdc_head_count; i++) {
		hs = &ent->gdc_heads[i];
		if ((hs->gdhs_flags & ~GDI_DISPLAY_HEAD_FLAGS_MASK) != 0 ||
		    (hs->gdhs_color_space & ~GDI_COLOR_SPACE_MASK) != 0 ||
		    (hs->gdhs_colorimetry & ~GDI_COLORIMETRY_MASK) != 0 ||
		    (hs->gdhs_transfer & ~GDI_TRANSFER_MASK) != 0 ||
		    (hs->gdhs_bpc != 0 && hs->gdhs_bpc != 8 &&
		    hs->gdhs_bpc != 10 && hs->gdhs_bpc != 12 &&
		    hs->gdhs_bpc != 16) ||
		    hs->gdhs_reserved[0] != 0 ||
		    hs->gdhs_reserved[1] != 0 ||
		    hs->gdhs_reserved[2] != 0 ||
		    hs->gdhs_reserved[3] != 0) {
			error = EINVAL;
			goto fail;
		}
		for (j = 0; j < i; j++) {
			if (ent->gdc_heads[j].gdhs_head_id ==
			    hs->gdhs_head_id) {
				error = EINVAL;
				goto fail;
			}
		}
		hi = gdi_display_head_index_locked(p, hs->gdhs_head_id);
		if (hi < 0) {
			error = ENOENT;
			goto fail;
		}
		hd = &p->gpi_heads[hi];
		if (hs->gdhs_connector_id != hd->gdhd_connector_id) {
			error = EINVAL;
			goto fail;
		}
		ci = gdi_display_connector_index_locked(p,
		    hs->gdhs_connector_id);
		if (ci < 0) {
			error = ENOENT;
			goto fail;
		}
		cd = &p->gpi_connectors[ci];
		if (cd->gdcd_status != GDI_DISPLAY_CONNECTOR_CONNECTED) {
			error = ENXIO;
			goto fail;
		}
		total_modes = 0;
		error = p->gpi_display_ops.gdo_get_modes(
		    p->gpi_display_priv, hs->gdhs_connector_id, NULL,
		    0, &total_modes);
		if (error != 0)
			goto fail;
		if (total_modes > GDI_DISPLAY_MAX_MODES ||
		    hs->gdhs_mode_id >= total_modes) {
			error = ENOSPC;
			goto fail;
		}
		if ((hs->gdhs_flags & GDI_DISPLAY_HEAD_FLAG_VRR) != 0) {
			if ((hd->gdhd_capabilities & GDI_HEAD_CAP_VRR) == 0 ||
			    (cd->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_VRR) == 0 ||
			    hs->gdhs_vrr_min_hz == 0 ||
			    hs->gdhs_vrr_max_hz < hs->gdhs_vrr_min_hz ||
			    hs->gdhs_vrr_min_hz < hd->gdhd_vrr_min_hz ||
			    hs->gdhs_vrr_max_hz > hd->gdhd_vrr_max_hz) {
				error = ENOTSUP;
				goto fail;
			}
		} else if (hs->gdhs_vrr_min_hz != 0 ||
		    hs->gdhs_vrr_max_hz != 0) {
			error = EINVAL;
			goto fail;
		}
		if ((hs->gdhs_hdr.gdhm_flags & ~GDI_DISPLAY_HDR_FLAGS_MASK) !=
		    0 || (hs->gdhs_hdr.gdhm_eotf & ~GDI_TRANSFER_MASK) != 0 ||
		    (hs->gdhs_hdr.gdhm_colorimetry &
		    ~GDI_COLORIMETRY_MASK) != 0 ||
		    hs->gdhs_hdr.gdhm_reserved0 != 0 ||
		    hs->gdhs_hdr.gdhm_reserved[0] != 0 ||
		    hs->gdhs_hdr.gdhm_reserved[1] != 0) {
			error = EINVAL;
			goto fail;
		}
		if ((hs->gdhs_flags & GDI_DISPLAY_HEAD_FLAG_HDR) != 0) {
			if ((hd->gdhd_capabilities & GDI_HEAD_CAP_HDR) == 0 ||
			    (cd->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_HDR_STATIC) == 0 ||
			    (p->gpi_display_flags &
			    GDI_DISPLAY_CAP_HDR_STATIC) == 0 ||
			    hs->gdhs_hdr.gdhm_flags == 0 ||
			    (hs->gdhs_transfer != GDI_TRANSFER_PQ &&
			    hs->gdhs_transfer != GDI_TRANSFER_HLG) ||
			    hs->gdhs_bpc < 10) {
				error = ENOTSUP;
				goto fail;
			}
		}
		if (hs->gdhs_color_space != GDI_COLOR_SPACE_RGB) {
			if ((p->gpi_display_flags & GDI_DISPLAY_CAP_YCBCR) ==
			    0 || (hs->gdhs_color_space ==
			    GDI_COLOR_SPACE_YCBCR420 &&
			    (cd->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_YCBCR420) == 0)) {
				error = ENOTSUP;
				goto fail;
			}
		}
		if (hs->gdhs_colorimetry == GDI_COLORIMETRY_BT2020 &&
		    (p->gpi_display_flags & GDI_DISPLAY_CAP_COLOR_MGMT) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		if (hs->gdhs_bpc == 10 &&
		    (p->gpi_display_flags & GDI_DISPLAY_CAP_10BIT) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		if (hs->gdhs_bpc >= 12 &&
		    (p->gpi_display_flags & GDI_DISPLAY_CAP_12BIT) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		state.gds_heads[i] = *hs;
	}

	/* Validate plane state, scaling, format, BO and capability requests. */
	for (i = 0; i < ent->gdc_plane_count; i++) {
		ps = &ent->gdc_planes[i];
		if ((ps->gdps_flags & ~GDI_DISPLAY_PLANE_FLAGS_MASK) != 0 ||
		    (ps->gdps_color_space & ~GDI_COLOR_SPACE_MASK) != 0 ||
		    (ps->gdps_colorimetry & ~GDI_COLORIMETRY_MASK) != 0 ||
		    (ps->gdps_transfer & ~GDI_TRANSFER_MASK) != 0 ||
		    (ps->gdps_bpc != 0 && ps->gdps_bpc != 8 &&
		    ps->gdps_bpc != 10 && ps->gdps_bpc != 12 &&
		    ps->gdps_bpc != 16) ||
		    ps->gdps_reserved[0] != 0 ||
		    ps->gdps_reserved[1] != 0 ||
		    ps->gdps_reserved[2] != 0 ||
		    ps->gdps_reserved[3] != 0 ||
		    ps->gdps_width == 0 ||
		    ps->gdps_height == 0 ||
		    ps->gdps_alpha > 255U) {
			error = EINVAL;
			goto fail;
		}
		dst_w = ps->gdps_dst_width != 0 ?
		    ps->gdps_dst_width : ps->gdps_width;
		dst_h = ps->gdps_dst_height != 0 ?
		    ps->gdps_dst_height : ps->gdps_height;
		for (j = 0; j < i; j++) {
			if (ent->gdc_planes[j].gdps_plane_id ==
			    ps->gdps_plane_id) {
				error = EINVAL;
				goto fail;
			}
		}
		pi = gdi_display_plane_index_locked(p,
		    ps->gdps_plane_id);
		if (pi < 0) {
			error = ENOENT;
			goto fail;
		}
		pd = &p->gpi_planes[pi];
		hi = gdi_display_head_index_locked(p,
		    ps->gdps_head_id);
		if (hi < 0) {
			error = ENOENT;
			goto fail;
		}
		hd = &p->gpi_heads[hi];
		if ((pd->gdpd_head_mask & (1U << ps->gdps_head_id)) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		hs = NULL;
		for (j = 0; j < ent->gdc_head_count; j++) {
			if (ent->gdc_heads[j].gdhs_head_id ==
			    ps->gdps_head_id) {
				hs = &ent->gdc_heads[j];
				break;
			}
		}
		if (hs == NULL || hs->gdhs_mode_id != ps->gdps_mode_id) {
			error = EINVAL;
			goto fail;
		}
		if (ps->gdps_format == 0 ||
		    (ps->gdps_format & (ps->gdps_format - 1)) != 0 ||
		    (ps->gdps_format & ~GDI_FORMAT_ALL_MASK) != 0) {
			error = EINVAL;
			goto fail;
		}
		for (j = 0; j < pd->gdpd_format_count; j++) {
			if (pd->gdpd_formats[j] == ps->gdps_format)
				break;
		}
		if (j == pd->gdpd_format_count) {
			error = ENOTSUP;
			goto fail;
		}
		bpp = gdi_display_format_bpp(ps->gdps_format);
		if (bpp == 0) {
			error = ENOTSUP;
			goto fail;
		}
		if (ps->gdps_width > pd->gdpd_max_width ||
		    ps->gdps_height > pd->gdpd_max_height ||
		    ps->gdps_dst_x > hd->gdhd_max_width ||
		    ps->gdps_dst_y > hd->gdhd_max_height ||
		    dst_w > hd->gdhd_max_width - ps->gdps_dst_x ||
		    dst_h > hd->gdhd_max_height - ps->gdps_dst_y) {
			error = ENOSPC;
			goto fail;
		}
		if (ps->gdps_width != dst_w ||
		    ps->gdps_height != dst_h) {
			if ((pd->gdpd_capabilities &
			    GDI_PLANE_CAP_SCALING) == 0 ||
			    (hd->gdhd_capabilities &
			    GDI_HEAD_CAP_SCALING) == 0 ||
			    (uint64_t)dst_w * pd->gdpd_scale_max_den >
			    (uint64_t)ps->gdps_width *
			    pd->gdpd_scale_max_num ||
			    (uint64_t)ps->gdps_width *
			    pd->gdpd_scale_max_den >
			    (uint64_t)dst_w * pd->gdpd_scale_max_num ||
			    (uint64_t)dst_h * pd->gdpd_scale_max_den >
			    (uint64_t)ps->gdps_height *
			    pd->gdpd_scale_max_num ||
			    (uint64_t)ps->gdps_height *
			    pd->gdpd_scale_max_den >
			    (uint64_t)dst_h * pd->gdpd_scale_max_num) {
				error = ENOSPC;
				goto fail;
			}
		}
		if (ps->gdps_rotation != GDI_ROTATION_NONE) {
			if (ps->gdps_rotation != GDI_ROTATION_90 &&
			    ps->gdps_rotation != GDI_ROTATION_180 &&
			    ps->gdps_rotation != GDI_ROTATION_270 &&
			    ps->gdps_rotation != GDI_ROTATION_FLIP_H &&
			    ps->gdps_rotation != GDI_ROTATION_FLIP_V) {
				error = EINVAL;
				goto fail;
			}
			if ((pd->gdpd_capabilities &
			    GDI_PLANE_CAP_ROTATION) == 0 ||
			    (hd->gdhd_capabilities &
			    GDI_HEAD_CAP_ROTATION) == 0 ||
			    (pd->gdpd_rotation_mask &
			    (1U << ps->gdps_rotation)) == 0) {
				error = ENOTSUP;
				goto fail;
			}
		}
		if (((ps->gdps_flags & GDI_DISPLAY_PLANE_FLAG_CURSOR) != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_CURSOR) == 0) ||
		    ((ps->gdps_flags & GDI_DISPLAY_PLANE_FLAG_OVERLAY) != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_OVERLAY) == 0)) {
			error = ENOTSUP;
			goto fail;
		}
		if ((ps->gdps_flags &
		    (GDI_DISPLAY_PLANE_FLAG_ALPHA |
		    GDI_DISPLAY_PLANE_FLAG_PREMULT)) != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_ALPHA) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		if (ps->gdps_zorder > pd->gdpd_max_zorder ||
		    (ps->gdps_zorder != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_ZORDER) == 0)) {
			error = ENOSPC;
			goto fail;
		}
		if (ps->gdps_color_space != GDI_COLOR_SPACE_RGB &&
		    (p->gpi_display_flags & GDI_DISPLAY_CAP_YCBCR) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		if (ps->gdps_transfer != GDI_TRANSFER_SDR &&
		    ((p->gpi_display_flags & GDI_DISPLAY_CAP_HDR_STATIC) == 0 ||
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_HDR) == 0)) {
			error = ENOTSUP;
			goto fail;
		}
		if (ps->gdps_bpc == 10 &&
		    (p->gpi_display_flags & GDI_DISPLAY_CAP_10BIT) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		if (ps->gdps_bpc >= 12 &&
		    (p->gpi_display_flags & GDI_DISPLAY_CAP_12BIT) == 0) {
			error = ENOTSUP;
			goto fail;
		}
		if (ps->gdps_stride <
		    (uint64_t)(ps->gdps_src_x + ps->gdps_width) *
		    bpp ||
		    (pd->gdpd_stride_align != 0 &&
		    (ps->gdps_stride &
		    (pd->gdpd_stride_align - 1)) != 0) ||
		    ps->gdps_src_y > UINT32_MAX - ps->gdps_height) {
			error = ENOSPC;
			goto fail;
		}
		if (ps->gdps_stride >
		    (UINT64_MAX - ps->gdps_offset) /
		    (ps->gdps_src_y + ps->gdps_height)) {
			error = ENOSPC;
			goto fail;
		}
		src_end = ps->gdps_offset + ps->gdps_stride *
		    (ps->gdps_src_y + ps->gdps_height);
		gbh = gdi_bo_handle_find_locked(op, ps->gdps_bo_handle);
		if (gbh == NULL) {
			error = EBADF;
			goto fail;
		}
		if ((gbh->gbh_rights & GDI_EXPORT_RIGHT_READ) == 0) {
			error = EACCES;
			goto fail;
		}
		bo = gbh->gbh_bo;
		end = src_end;
		if (end > bo->gbo_size) {
			error = ENOSPC;
			goto fail;
		}
		if (!gdi_bo_domains_compatible(bo->gbo_domain, domain)) {
			error = ENOTSUP;
			goto fail;
		}
		state.gds_planes[i].gdsp_plane_id = ps->gdps_plane_id;
		state.gds_planes[i].gdsp_head_id = ps->gdps_head_id;
		state.gds_planes[i].gdsp_format = ps->gdps_format;
		state.gds_planes[i].gdsp_flags = ps->gdps_flags;
		state.gds_planes[i].gdsp_bo_id = bo->gbo_id;
		state.gds_planes[i].gdsp_mode_id = ps->gdps_mode_id;
		state.gds_planes[i].gdsp_src_x = ps->gdps_src_x;
		state.gds_planes[i].gdsp_src_y = ps->gdps_src_y;
		state.gds_planes[i].gdsp_width =
		    ps->gdps_width;
		state.gds_planes[i].gdsp_height =
		    ps->gdps_height;
		state.gds_planes[i].gdsp_dst_x = ps->gdps_dst_x;
		state.gds_planes[i].gdsp_dst_y = ps->gdps_dst_y;
		state.gds_planes[i].gdsp_dst_width = dst_w;
		state.gds_planes[i].gdsp_dst_height = dst_h;
		state.gds_planes[i].gdsp_rotation = ps->gdps_rotation;
		state.gds_planes[i].gdsp_alpha = ps->gdps_alpha;
		state.gds_planes[i].gdsp_zorder = ps->gdps_zorder;
		state.gds_planes[i].gdsp_color_space =
		    ps->gdps_color_space;
		state.gds_planes[i].gdsp_colorimetry =
		    ps->gdps_colorimetry;
		state.gds_planes[i].gdsp_transfer =
		    ps->gdps_transfer;
		state.gds_planes[i].gdsp_bpc = ps->gdps_bpc;
		state.gds_planes[i].gdsp_stride = ps->gdps_stride;
		state.gds_planes[i].gdsp_offset = ps->gdps_offset;
		state.gds_planes[i].gdsp_modifier = ps->gdps_modifier;
		state.gds_planes[i].gdsp_bo_size = bo->gbo_size;
		state.gds_planes[i].gdsp_bo_kvaddr = bo->gbo_kvaddr;
		(void) strlcpy(state.gds_planes[i].gdsp_domain,
		    bo->gbo_domain->gmde_name,
		    sizeof (state.gds_planes[i].gdsp_domain));
		planes_per_head[hi]++;
		if (planes_per_head[hi] > hd->gdhd_max_planes) {
			error = ENOSPC;
			goto fail;
		}
		if (commit != NULL) {
			commit->gdc_bos[i] = bo;
			gdi_bo_hold_locked(bo);
		}
	}
	if (p->gpi_display_ops.gdo_validate != NULL) {
		error = p->gpi_display_ops.gdo_validate(
		    p->gpi_display_priv, &state);
		if (error != 0)
			goto fail;
	}
	for (i = 0; i < ent->gdc_dep_count; i++) {
		dsh = gdi_sync_handle_find_locked(op,
		    ent->gdc_dep_handles[i]);
		if (dsh == NULL) {
			error = EBADF;
			goto fail;
		}
		if ((dsh->gsh_rights & GDI_EXPORT_RIGHT_WAIT) == 0) {
			error = EACCES;
			goto fail;
		}
		if (dsh->gsh_sync->gsy_kind != GDI_SYNC_KIND_TIMELINE &&
		    ent->gdc_dep_points[i] != 0) {
			error = EINVAL;
			goto fail;
		}
		dep_syncs[dep_count] = dsh->gsh_sync;
		dep_points[dep_count] = ent->gdc_dep_points[i];
		dep_count++;
	}
	if (validate_only) {
		mutex_exit(&gdi_lock);
		ent->gdc_handle = 0;
		ent->gdc_commit_id = 0;
		ent->gdc_state = GDI_DISPLAY_STATE_PENDING;
		ent->gdc_completion_fence_handle = 0;
		ent->gdc_completion_fence_id = 0;
		ent->gdc_release_fence_handle = 0;
		ent->gdc_release_fence_id = 0;
		if (ddi_copyout(ent, (void *)arg, sizeof (*ent),
		    mode) != 0)
			error = EFAULT;
		kmem_free(ent, sizeof (*ent));
		return (error);
	}
	if (blocking && dep_count > 0) {
		for (i = 0; i < dep_count; i++)
			gdi_sync_hold_locked(dep_syncs[i]);
		gdi_open_hold_locked(op);
		infinite = (ent->gdc_timeout_ns ==
		    GDI_SYNC_WAIT_INFINITE);
		if (!infinite && ent->gdc_timeout_ns != 0) {
			us = (ent->gdc_timeout_ns + 999ULL) / 1000ULL;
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
				if (!gdi_sync_entry_satisfied_locked(
				    dep_syncs[i], dep_points[i]))
					all_sat = B_FALSE;
			}
			if (any_err) {
				error = EIO;
				break;
			}
			if (all_sat)
				break;
			if (ent->gdc_timeout_ns == 0) {
				error = ETIME;
				break;
			}
			if (infinite) {
				if (cv_wait_sig(&gdi_sync_cv, &gdi_lock) == 0) {
					error = EINTR;
					break;
				}
			} else {
				clock_t rv = cv_timedwait_sig(&gdi_sync_cv,
				    &gdi_lock, deadline);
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
			gdi_sync_release_locked(dep_syncs[i]);
		gdi_open_release_locked(op);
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

	if (gdi_display_commit_count >= GDI_DISPLAY_MAX_COMMITS_GLOBAL) {
		gdi_limit_denied_locked(op, GDI_DENY_DISPLAY_COMMIT,
		    gdi_display_commit_count,
		    GDI_DISPLAY_MAX_COMMITS_GLOBAL);
		error = ENOSPC;
		goto fail;
	}
	{
		uint32_t count = 0;
		gdi_display_handle_t *it;

		for (it = list_head(&op->go_display_handles); it != NULL;
		    it = list_next(&op->go_display_handles, it))
			count++;
		if (count >= GDI_DISPLAY_MAX_COMMITS_PER_CLIENT) {
			gdi_limit_denied_locked(op,
			    GDI_DENY_DISPLAY_COMMIT, count,
			    GDI_DISPLAY_MAX_COMMITS_PER_CLIENT);
			error = ENOSPC;
			goto fail;
		}
	}
	if (gdi_display_handle_alloc_locked(op) == 0) {
		error = EMFILE;
		goto fail;
	}
	for (i = 0; i < dep_count; i++) {
		commit->gdc_deps[i] = dep_syncs[i];
		commit->gdc_dep_points[i] = dep_points[i];
		commit->gdc_dep_count++;
		gdi_sync_hold_locked(dep_syncs[i]);
	}
	commit->gdc_id = gdi_next_display_commit_id++;
	if (gdi_next_display_commit_id == 0)
		gdi_next_display_commit_id = 1;
	commit->gdc_flags = ent->gdc_flags;
	commit->gdc_plane_count = ent->gdc_plane_count;
	commit->gdc_head_count = ent->gdc_head_count;
	commit->gdc_delay_ns = ent->gdc_delay_ns;
	commit->gdc_owner_gen = p->gpi_display_owner_gen;
	commit->gdc_state_snapshot = state;
	commit->gdc_provider = p;
	gdi_provider_hold_locked(p);
	commit->gdc_state = GDI_DISPLAY_STATE_PENDING;
	commit->gdc_refcount = 1;

	cfence->gsy_id = gdi_next_sync_id++;
	if (gdi_next_sync_id == 0)
		gdi_next_sync_id = 1;
	cfence->gsy_kind = GDI_SYNC_KIND_FENCE;
	cfence->gsy_provider = p;
	p->gpi_sync_count++;
	gdi_provider_hold_locked(p);
	cfence->gsy_refcount = 1;
	list_insert_tail(&gdi_syncs, cfence);
	rfence->gsy_id = gdi_next_sync_id++;
	if (gdi_next_sync_id == 0)
		gdi_next_sync_id = 1;
	rfence->gsy_kind = GDI_SYNC_KIND_FENCE;
	rfence->gsy_provider = p;
	p->gpi_sync_count++;
	gdi_provider_hold_locked(p);
	rfence->gsy_refcount = 1;
	list_insert_tail(&gdi_syncs, rfence);
	commit->gdc_completion_fence = cfence;
	commit->gdc_release_fence = rfence;
	cfence = NULL;
	rfence = NULL;

	cfence_handle = gdi_sync_handle_add_locked(op,
	    commit->gdc_completion_fence, GDI_EXPORT_FENCE_RIGHTS, csh);
	if (cfence_handle == 0) {
		error = EMFILE;
		goto fail;
	}
	rfence_handle = gdi_sync_handle_add_locked(op,
	    commit->gdc_release_fence, GDI_EXPORT_FENCE_RIGHTS, rsh);
	if (rfence_handle == 0) {
		gdi_sync_handle_remove_locked(csh);
		csh = NULL;
		error = EMFILE;
		goto fail;
	}
	handle = gdi_display_handle_alloc_locked(op);
	ASSERT(handle != 0);
	list_insert_tail(&gdi_display_commits, commit);
	gdi_display_commit_count++;
	p->gpi_display_commits_created++;
	GDI_SDT5(display__commit, commit->gdc_id, p->gpi_instance,
	    commit->gdc_plane_count, commit->gdc_flags,
	    commit->gdc_state);
	gdh->gdh_commit = commit;
	gdh->gdh_open = op;
	gdh->gdh_handle = handle;
	list_insert_tail(&op->go_display_handles, gdh);
	commit->gdc_handle_count = 1;
	gdi_display_commit_hold_locked(commit);
	gdh = NULL;
	if (dep_count == 0) {
		gdi_display_activate_locked(commit);
	} else {
		gdi_display_progress_locked();
	}
	ent->gdc_handle = handle;
	ent->gdc_commit_id = commit->gdc_id;
	ent->gdc_state = commit->gdc_state;
	ent->gdc_completion_fence_handle = cfence_handle;
	ent->gdc_completion_fence_id =
	    commit->gdc_completion_fence->gsy_id;
	ent->gdc_release_fence_handle = rfence_handle;
	ent->gdc_release_fence_id =
	    commit->gdc_release_fence->gsy_id;
	gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);
	error = ddi_copyout(ent, (void *)arg, sizeof (*ent), mode);
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	kmem_free(ent, sizeof (*ent));
	return (error == 0 ? 0 : EFAULT);

fail:
	if (commit != NULL) {
		if (commit->gdc_completion_fence != NULL) {
			gdi_sync_release_locked(
			    commit->gdc_completion_fence);
			commit->gdc_completion_fence = NULL;
		}
		if (commit->gdc_release_fence != NULL) {
			gdi_sync_release_locked(commit->gdc_release_fence);
			commit->gdc_release_fence = NULL;
		}
		gdi_display_commit_drop_refs_locked(commit);
		if (commit->gdc_provider != NULL)
			gdi_provider_release_locked(commit->gdc_provider);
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
	mutex_exit(&gdi_lock);
	kmem_free(ent, sizeof (*ent));
	return (error);
}

static int
gdi_ioc_display_commit_query(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_commit_query_t ent;
	gdi_open_t *op;
	gdi_display_handle_t *gdh;
	gdi_display_commit_t *commit;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdcq_size != sizeof (ent) ||
	    ent.gdcq_version != GDI_DISPLAY_VERSION ||
	    ent.gdcq_reserved[0] != 0 || ent.gdcq_reserved[1] != 0 ||
	    ent.gdcq_reserved[2] != 0 || ent.gdcq_reserved[3] != 0)
		return (EINVAL);
	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gdh = gdi_display_handle_find_locked(op, ent.gdcq_handle);
	if (gdh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	commit = gdh->gdh_commit;
	ent.gdcq_commit_id = commit->gdc_id;
	ent.gdcq_state = commit->gdc_state;
	ent.gdcq_flags = commit->gdc_flags;
	ent.gdcq_plane_count = commit->gdc_plane_count;
	ent.gdcq_head_count = commit->gdc_head_count;
	mutex_exit(&gdi_lock);
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_display_commit_destroy(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_commit_destroy_t ent;
	gdi_open_t *op;
	gdi_display_handle_t *gdh;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gcd_size != sizeof (ent) ||
	    ent.gcd_version != GDI_DISPLAY_COMMIT_VERSION ||
	    ent.gcd_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gdh = gdi_display_handle_find_locked(op, ent.gcd_handle);
	if (gdh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	gdi_display_handle_remove_locked(gdh);
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_display_set_power(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_power_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdw_size != sizeof (ent) ||
	    ent.gdw_version != GDI_DISPLAY_VERSION ||
	    (ent.gdw_on != GDI_DISPLAY_POWER_OFF &&
	    ent.gdw_on != GDI_DISPLAY_POWER_ON) ||
	    ent.gdw_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_role_state == GDI_ROLE_STATE_SUSPENDED ||
	    p->gpi_role_state == GDI_ROLE_STATE_RESUMING) {
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	if (p->gpi_display_owner != op) {
		mutex_exit(&gdi_lock);
		return (EACCES);
	}
	if (ent.gdw_on == GDI_DISPLAY_POWER_ON) {
		if (p->gpi_display_powered) {
			mutex_exit(&gdi_lock);
			return (0);
		}
		if (p->gpi_has_display_ops &&
		    p->gpi_display_ops.gdo_set_power != NULL &&
		    p->gpi_display_ops.gdo_set_power(
		    p->gpi_display_priv, 1) != 0) {
			mutex_exit(&gdi_lock);
			return (EIO);
		}
		p->gpi_display_powered = B_TRUE;
		gdi_display_event_post_locked(p, GDI_DISPLAY_EVENT_POWER,
		    p->gpi_display_owner_gen, 1, 0);
		mutex_exit(&gdi_lock);
		return (0);
	}
	if (!p->gpi_display_powered) {
		mutex_exit(&gdi_lock);
		return (0);
	}
	if (p->gpi_has_display_ops &&
	    p->gpi_display_ops.gdo_set_power != NULL &&
	    p->gpi_display_ops.gdo_set_power(
	    p->gpi_display_priv, 0) != 0) {
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	error = gdi_display_scanout_release_locked(p, B_FALSE);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gdi_display_commits_terminalize_provider_locked(p);
	p->gpi_display_powered = B_FALSE;
	p->gpi_display_power_off_count++;
	gdi_display_event_post_locked(p, GDI_DISPLAY_EVENT_POWER,
	    p->gpi_display_owner_gen, 0, 0);
	gdi_job_progress_locked();
	gdi_display_progress_locked();
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_display_reset(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_reset_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdr_size != sizeof (ent) ||
	    ent.gdr_version != GDI_DISPLAY_RESET_VERSION ||
	    (ent.gdr_flags & ~GDI_DISPLAY_RESET_FLAGS_MASK) != 0 ||
	    ent.gdr_reserved != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_role_state == GDI_ROLE_STATE_SUSPENDED ||
	    p->gpi_role_state == GDI_ROLE_STATE_RESUMING) {
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	if (p->gpi_display_owner != op) {
		mutex_exit(&gdi_lock);
		return (EACCES);
	}
	if ((ent.gdr_flags & GDI_DISPLAY_RESET_FLAG_TEST_FAIL) != 0) {
		(void) gdi_provider_role_event_locked(p,
		    GDI_PROVIDER_EVENT_RESET, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_RESET_FAILED, GDI_ROLE_ENGINE_NONE);
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	if (p->gpi_has_display_ops &&
	    p->gpi_display_ops.gdo_reset != NULL &&
	    p->gpi_display_ops.gdo_reset(p->gpi_display_priv) != 0) {
		/*
		 * Display reset failure is a console-restoration failure:
		 * the provider must not claim quiescence, and the display
		 * role fails closed with the console-restore reason.
		 */
		(void) gdi_provider_role_event_locked(p,
		    GDI_PROVIDER_EVENT_RESET, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED,
		    GDI_ROLE_ENGINE_NONE);
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	(void) gdi_provider_role_event_locked(p, GDI_PROVIDER_EVENT_RESET,
	    GDI_ROLE_STATE_ONLINE, GDI_ROLE_REASON_NONE,
	    GDI_ROLE_ENGINE_NONE);
	gdi_display_commits_terminalize_provider_locked(p);
	(void) gdi_display_scanout_release_locked(p, B_TRUE);
	p->gpi_display_reset_count++;
	gdi_display_event_post_locked(p, GDI_DISPLAY_EVENT_RESET,
	    p->gpi_display_reset_count, 0, 0);
	gdi_job_progress_locked();
	gdi_display_progress_locked();
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_display_disable(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_disable_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gdd_size != sizeof (ent) ||
	    ent.gdd_version != GDI_DISPLAY_VERSION ||
	    ent.gdd_reserved0 != 0 || ent.gdd_reserved1 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error == 0 && op->go_provider->gpi_withdrawn)
		error = ENXIO;
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	p = op->go_provider;
	if (p->gpi_display_owner != op) {
		mutex_exit(&gdi_lock);
		return (EACCES);
	}
	error = gdi_display_scanout_release_locked(p, B_FALSE);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	gdi_display_commits_terminalize_provider_locked(p);
	gdi_job_progress_locked();
	gdi_display_progress_locked();
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_display_event_read(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_display_event_read_t ent;
	gdi_open_t *op;
	gdi_display_event_t *ev;
	uint32_t i;
	uint32_t count;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.ger_size != sizeof (ent) ||
	    ent.ger_version != GDI_DISPLAY_EVENT_VERSION ||
	    ent.ger_count > GDI_DISPLAY_EVENT_READ_MAX ||
	    ent.ger_reserved0 != 0 || ent.ger_reserved1 != 0 ||
	    ent.ger_reserved2 != 0 || ent.ger_reserved3 != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	error = gdi_open_display_role_locked(op);
	if (error != 0) {
		mutex_exit(&gdi_lock);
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
		    GDI_DISPLAY_EVENT_QUEUE_MAX;
		op->go_event_count--;
	}
	ent.ger_count = count;
	ent.ger_dropped = op->go_event_dropped;
	op->go_event_dropped = 0;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

int
gdi_gfx_poll(dev_t dev, short events, int anyyet, short *reventsp,
    struct pollhead **phpp)
{
	gdi_open_t *op;
	short revents = 0;

	(void) events;
	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL) {
		mutex_exit(&gdi_lock);
		*reventsp = POLLERR;
		return (0);
	}
	if (op->go_provider != NULL &&
	    op->go_provider->gpi_role == GDI_PROVIDER_ROLE_DISPLAY) {
		if (op->go_event_count > 0)
			revents |= POLLIN;
		if (op->go_provider->gpi_withdrawn)
			revents |= POLLERR;
		if (revents == 0 && !anyyet)
			*phpp = &op->go_event_pollhead;
	}
	mutex_exit(&gdi_lock);
	*reventsp = revents;
	return (0);
}

static int
gdi_bo_mapping_validate(gdi_bo_handle_t *gbh, offset_t off, size_t len)
{
	gdi_bo_t *bo = gbh->gbh_bo;
	uint64_t bo_off;

	if (off < 0 || GDI_BO_MMAP_HANDLE(off) != gbh->gbh_handle ||
	    (gbh->gbh_rights & GDI_EXPORT_RIGHT_MAP) == 0 ||
	    (bo->gbo_domain->gmde_capabilities &
	    GDI_MEMORY_CAP_CPU_MAPPABLE) == 0)
		return (EACCES);
	bo_off = GDI_BO_MMAP_BO_OFFSET(off);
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
gdi_bo_devmap_map(devmap_cookie_t dhp, dev_t dev, uint_t flags,
    offset_t off, size_t len, void **pvtp)
{
	gdi_bo_mapping_t *map;
	gdi_open_t *op;
	gdi_bo_handle_t *gbh;
	int error;

	if ((flags & MAP_SHARED) == 0)
		return (EINVAL);
	map = kmem_zalloc(sizeof (*map), KM_SLEEP);
	if (map == NULL)
		return (ENOMEM);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		kmem_free(map, sizeof (*map));
		return (ENXIO);
	}
	gbh = gdi_bo_handle_find_locked(op, GDI_BO_MMAP_HANDLE(off));
	if (gbh == NULL) {
		mutex_exit(&gdi_lock);
		kmem_free(map, sizeof (*map));
		return (EBADF);
	}
	error = gdi_bo_mapping_validate(gbh, off, len);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		kmem_free(map, sizeof (*map));
		return (error);
	}
	if ((gbh->gbh_bo->gbo_domain->gmde_failure_flags &
	    GDI_MEMORY_FAIL_MAP) != 0) {
		mutex_exit(&gdi_lock);
		kmem_free(map, sizeof (*map));
		return (ENOMEM);
	}
	map->gbm_bo = gbh->gbh_bo;
	map->gbm_dhp = dhp;
	map->gbm_off = off;
	map->gbm_len = len;
	map->gbm_bo_off = GDI_BO_MMAP_BO_OFFSET(off);
	map->gbm_bo->gbo_mapping_count++;
	gdi_bo_hold_locked(map->gbm_bo);
	GDI_SDT4(bo__map, map->gbm_bo->gbo_id, off, len, op->go_zoneid);
	mutex_exit(&gdi_lock);
	*pvtp = map;
	return (0);
}

static int
gdi_bo_devmap_access(devmap_cookie_t dhp, void *pvtp, offset_t off,
    size_t len, uint_t type, uint_t rw)
{
	gdi_bo_mapping_t *map = pvtp;
	offset_t delta;

	if (off < map->gbm_off || off > map->gbm_off + map->gbm_len)
		return (EINVAL);
	delta = off - map->gbm_off;
	if (len > map->gbm_len - delta)
		return (EINVAL);
	return (devmap_default_access(dhp, pvtp, off, len, type, rw));
}

static int
gdi_bo_devmap_dup(devmap_cookie_t dhp, void *pvtp,
    devmap_cookie_t new_dhp, void **new_pvtp)
{
	gdi_bo_mapping_t *old = pvtp;
	gdi_bo_mapping_t *map;

	(void) dhp;
	map = kmem_zalloc(sizeof (*map), KM_SLEEP);
	if (map == NULL)
		return (ENOMEM);
	*map = *old;
	map->gbm_dhp = new_dhp;
	mutex_enter(&gdi_lock);
	map->gbm_bo->gbo_mapping_count++;
	gdi_bo_hold_locked(map->gbm_bo);
	mutex_exit(&gdi_lock);
	*new_pvtp = map;
	return (0);
}

static void
gdi_bo_devmap_unmap(devmap_cookie_t dhp, void *pvtp, offset_t off,
    size_t len, devmap_cookie_t new_dhp1, void **new_pvtp1,
    devmap_cookie_t new_dhp2, void **new_pvtp2)
{
	gdi_bo_mapping_t *old = pvtp;
	gdi_bo_mapping_t *map1 = NULL;
	gdi_bo_mapping_t *map2 = NULL;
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

	mutex_enter(&gdi_lock);
	if (map1 != NULL) {
		map1->gbm_bo->gbo_mapping_count++;
		gdi_bo_hold_locked(map1->gbm_bo);
	}
	if (map2 != NULL) {
		map2->gbm_bo->gbo_mapping_count++;
		gdi_bo_hold_locked(map2->gbm_bo);
	}
	GDI_SDT4(bo__unmap, old->gbm_bo->gbo_id, old->gbm_off,
	    old->gbm_len, (map1 != NULL ? 1U : 0U) |
	    (map2 != NULL ? 2U : 0U));
	if (old->gbm_bo->gbo_mapping_count > 0)
		old->gbm_bo->gbo_mapping_count--;
	gdi_bo_release_locked(old->gbm_bo);
	mutex_exit(&gdi_lock);

	if (new_pvtp1 != NULL)
		*new_pvtp1 = map1;
	if (new_pvtp2 != NULL)
		*new_pvtp2 = map2;
	kmem_free(old, sizeof (*old));
}

static struct devmap_callback_ctl gdi_bo_devmap_ops = {
	DEVMAP_OPS_REV,
	gdi_bo_devmap_map,
	gdi_bo_devmap_access,
	gdi_bo_devmap_dup,
	gdi_bo_devmap_unmap
};

int
gdi_gfx_devmap(dev_t dev, devmap_cookie_t dhp, offset_t off, size_t len,
    size_t *maplen, uint_t model)
{
	gdi_open_t *op;
	gdi_bo_handle_t *gbh;
	gdi_bo_t *bo;
	dev_info_t *dip;
	uint_t maxprot;
	int error;

	(void) model;
	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	gbh = gdi_bo_handle_find_locked(op, GDI_BO_MMAP_HANDLE(off));
	if (gbh == NULL) {
		mutex_exit(&gdi_lock);
		return (EBADF);
	}
	error = gdi_bo_mapping_validate(gbh, off, len);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	bo = gbh->gbh_bo;
	gdi_bo_hold_locked(bo);
	dip = gdi_dip;
	maxprot = PROT_READ | PROT_USER;
	if ((gbh->gbh_rights & GDI_EXPORT_RIGHT_WRITE) != 0)
		maxprot |= PROT_WRITE;
	mutex_exit(&gdi_lock);

	error = devmap_umem_setup(dhp, dip, &gdi_bo_devmap_ops, bo->gbo_cookie,
	    GDI_BO_MMAP_BO_OFFSET(off), len, maxprot, IOMEM_DATA_CACHED, NULL);
	mutex_enter(&gdi_lock);
	gdi_bo_release_locked(bo);
	mutex_exit(&gdi_lock);
	if (error == 0)
		*maplen = len;
	return (error);
}

static boolean_t
gdi_export_type_rights_valid(uint32_t type, uint32_t rights)
{
	switch (type) {
	case GDI_EXPORT_TYPE_BO:
		return (rights != 0 &&
		    (rights & ~GDI_EXPORT_BO_RIGHTS) == 0);
	case GDI_EXPORT_TYPE_FENCE:
		return (rights != 0 &&
		    (rights & ~GDI_EXPORT_FENCE_RIGHTS) == 0);
	case GDI_EXPORT_TYPE_LEASE:
		return (rights != 0 &&
		    (rights & ~GDI_EXPORT_LEASE_RIGHTS) == 0);
	case GDI_EXPORT_TYPE_DELEGATION:
		return (rights != 0 &&
		    (rights & ~GDI_EXPORT_DELEGATION_RIGHTS) == 0);
	}
	return (B_FALSE);
}

static void
gdi_export_release_locked(gdi_export_obj_t *obj)
{
	if (--obj->geo_refcount != 0)
		return;

	list_remove(&gdi_export_objects, obj);
	if (obj->geo_provider != NULL) {
		if (obj->geo_provider->gpi_export_count > 0)
			obj->geo_provider->gpi_export_count--;
		gdi_provider_release_locked(obj->geo_provider);
	}
	if (obj->geo_bo != NULL) {
		if (obj->geo_bo->gbo_export_count > 0)
			obj->geo_bo->gbo_export_count--;
		gdi_bo_release_locked(obj->geo_bo);
	}
	if (obj->geo_sync != NULL) {
		if (obj->geo_sync->gsy_export_count > 0)
			obj->geo_sync->gsy_export_count--;
		gdi_sync_release_locked(obj->geo_sync);
	}
	if (obj->geo_lease != NULL) {
		if (obj->geo_lease->gdl_export_count > 0)
			obj->geo_lease->gdl_export_count--;
		gdi_display_lease_release_locked(obj->geo_lease);
	}
	if (obj->geo_delegation != NULL) {
		if (obj->geo_delegation->gdlg_export_count > 0)
			obj->geo_delegation->gdlg_export_count--;
		gdi_delegation_release_locked(obj->geo_delegation);
	}
	kmem_free(obj, sizeof (*obj));
}

static int
gdi_export_vop_open(vnode_t **vpp, int flag, cred_t *credp,
    caller_context_t *ct)
{
	(void) vpp;
	(void) flag;
	(void) credp;
	(void) ct;
	return (0);
}

static int
gdi_export_vop_close(vnode_t *vp, int flag, int count, offset_t offset,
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
gdi_export_vop_inactive(vnode_t *vp, cred_t *credp, caller_context_t *ct)
{
	gdi_export_obj_t *obj = vp->v_data;

	(void) credp;
	(void) ct;
	if (obj != NULL) {
		mutex_enter(&gdi_lock);
		vp->v_data = NULL;
		gdi_export_release_locked(obj);
		mutex_exit(&gdi_lock);
	}
	vn_free(vp);
	return (0);
}

static int
gdi_export_vop_poll(vnode_t *vp, short events, int anyyet, short *reventsp,
    struct pollhead **phpp, caller_context_t *ct)
{
	gdi_export_obj_t *obj = vp->v_data;
	gdi_sync_t *s;
	short revents = 0;

	(void) ct;
	if (obj == NULL || obj->geo_type != GDI_EXPORT_TYPE_FENCE ||
	    obj->geo_sync == NULL)
		return (ENODEV);

	mutex_enter(&gdi_lock);
	s = obj->geo_sync;
	if (s->gsy_error) {
		if ((events & (POLLIN | POLLERR)) != 0)
			revents |= POLLERR;
	} else if (gdi_sync_terminal_locked(s)) {
		if ((events & POLLIN) != 0)
			revents |= POLLIN;
	}
	if (revents == 0 && !anyyet)
		*phpp = &s->gsy_pollhead;
	mutex_exit(&gdi_lock);
	*reventsp = revents;
	return (0);
}

static int
gdi_export_create_fd(gdi_provider_inst_t *provider, uint32_t type,
    uint32_t rights, gdi_bo_t *bo, gdi_sync_t *sync,
    gdi_display_lease_t *lease, gdi_accel_delegation_t *delegation,
    zoneid_t zoneid, gdi_ioc_export_t *out)
{
	gdi_export_obj_t *obj;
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
	vn_setops(vp, gdi_export_vnodeops);
	/*
	 * Attach the anonymous export vnode to the root VFS so VFS-level
	 * checks (for example zone_enter's files_can_change_zones ->
	 * vn_can_change_zones) have a valid v_vfsp and zone-safe vfsops.
	 */
	VN_SET_VFS_TYPE_DEV(vp, rootvfs, VCHR, 0);
	vp->v_data = obj;
	obj->geo_vnode = vp;

	mutex_enter(&gdi_lock);
	if (gdi_dip == NULL || provider == NULL || provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		vn_free(vp);
		kmem_free(obj, sizeof (*obj));
		return (ENXIO);
	}
	obj->geo_id = gdi_next_export_id++;
	if (gdi_next_export_id == 0)
		gdi_next_export_id = 1;
	if (bo != NULL) {
		obj->geo_id = bo->gbo_id;
		bo->gbo_export_count++;
		gdi_bo_hold_locked(bo);
	}
	if (sync != NULL) {
		obj->geo_id = sync->gsy_id;
		sync->gsy_export_count++;
		gdi_sync_hold_locked(sync);
	}
	if (lease != NULL) {
		obj->geo_id = lease->gdl_id;
		lease->gdl_export_count++;
		gdi_display_lease_hold_locked(lease);
	}
	if (delegation != NULL) {
		obj->geo_id = delegation->gdlg_id;
		delegation->gdlg_export_count++;
		gdi_delegation_hold_locked(delegation);
	}
	list_insert_tail(&gdi_export_objects, obj);
	provider->gpi_export_count++;
	gdi_provider_hold_locked(provider);
	if (bo != NULL) {
		GDI_SDT5(bo__export, bo->gbo_id, type, rights, zoneid,
		    provider->gpi_instance);
	}
	mutex_exit(&gdi_lock);

	error = falloc(vp, FREAD | FWRITE, &fp, &fd);
	if (error != 0) {
		mutex_enter(&gdi_lock);
		list_remove(&gdi_export_objects, obj);
		if (provider->gpi_export_count > 0)
			provider->gpi_export_count--;
		gdi_provider_release_locked(provider);
		if (bo != NULL) {
			if (bo->gbo_export_count > 0)
				bo->gbo_export_count--;
			gdi_bo_release_locked(bo);
		}
		if (sync != NULL) {
			if (sync->gsy_export_count > 0)
				sync->gsy_export_count--;
			gdi_sync_release_locked(sync);
		}
		if (lease != NULL) {
			if (lease->gdl_export_count > 0)
				lease->gdl_export_count--;
			gdi_display_lease_release_locked(lease);
		}
		if (delegation != NULL) {
			if (delegation->gdlg_export_count > 0)
				delegation->gdlg_export_count--;
			gdi_delegation_release_locked(delegation);
		}
		mutex_exit(&gdi_lock);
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
gdi_export_import_info(gdi_open_t *op, int fd, uint32_t req_type,
    uint32_t req_rights, gdi_ioc_import_t *out)
{
	gdi_export_obj_t *obj;
	gdi_bo_handle_t *gbh = NULL;
	gdi_sync_handle_t *gsh = NULL;
	gdi_display_lease_handle_t *glh = NULL;
	gdi_delegation_handle_t *gdh = NULL;
	file_t *fp;
	uint32_t rights;
	int error = 0;

	if ((fp = getf(fd)) == NULL)
		return (EBADF);
	if (fp->f_vnode == NULL ||
	    vn_getops(fp->f_vnode) != gdi_export_vnodeops) {
		releasef(fd);
		return (EBADF);
	}

	obj = fp->f_vnode->v_data;
	if (obj == NULL || obj->geo_withdrawn) {
		releasef(fd);
		return (ENXIO);
	}
	if (obj->geo_type == GDI_EXPORT_TYPE_BO) {
		gbh = kmem_zalloc(sizeof (*gbh), KM_SLEEP);
		if (gbh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&gbh->gbh_link);
	} else if (obj->geo_type == GDI_EXPORT_TYPE_FENCE &&
	    obj->geo_sync != NULL) {
		gsh = kmem_zalloc(sizeof (*gsh), KM_SLEEP);
		if (gsh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&gsh->gsh_link);
	} else if (obj->geo_type == GDI_EXPORT_TYPE_LEASE &&
	    obj->geo_lease != NULL) {
		glh = kmem_zalloc(sizeof (*glh), KM_SLEEP);
		if (glh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&glh->gdlh_link);
	} else if (obj->geo_type == GDI_EXPORT_TYPE_DELEGATION &&
	    obj->geo_delegation != NULL) {
		gdh = kmem_zalloc(sizeof (*gdh), KM_SLEEP);
		if (gdh == NULL) {
			releasef(fd);
			return (ENOMEM);
		}
		list_link_init(&gdh->gdlgh_link);
	}

	mutex_enter(&gdi_lock);
	if (op == NULL || op->go_closed || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn)
		error = ENXIO;
	else if (op->go_zoneid != obj->geo_zoneid)
		error = EACCES;
	else if (obj->geo_type == GDI_EXPORT_TYPE_LEASE &&
	    (op->go_provider->gpi_role != GDI_PROVIDER_ROLE_DISPLAY ||
	    obj->geo_lease == NULL))
		error = obj->geo_lease == NULL ? ENXIO : ENOTTY;
	else if (obj->geo_type == GDI_EXPORT_TYPE_LEASE &&
	    obj->geo_lease->gdl_provider != op->go_provider)
		error = EINVAL;
	else if (obj->geo_type == GDI_EXPORT_TYPE_DELEGATION &&
	    (op->go_provider->gpi_role != GDI_PROVIDER_ROLE_ACCEL ||
	    obj->geo_delegation == NULL))
		error = obj->geo_delegation == NULL ? ENXIO : ENOTTY;
	else if (obj->geo_type == GDI_EXPORT_TYPE_DELEGATION &&
	    obj->geo_delegation->gdlg_provider != op->go_provider)
		error = EINVAL;
	else if (req_type != 0 && req_type != obj->geo_type)
		error = EBADF;
	else if (req_rights != 0 &&
	    (obj->geo_rights & req_rights) != req_rights)
		error = EACCES;
	else if ((obj->geo_rights & GDI_EXPORT_RIGHT_IMPORT) == 0)
		error = EACCES;
	else if (obj->geo_type == GDI_EXPORT_TYPE_BO && obj->geo_bo == NULL)
		error = ENXIO;
	if (error == 0) {
		out->gii_type = obj->geo_type;
		out->gii_rights = obj->geo_rights;
		out->gii_object_id = obj->geo_id;
		out->gii_handle = 0;
		rights = req_rights != 0 ? req_rights : obj->geo_rights;
		if (obj->geo_type == GDI_EXPORT_TYPE_BO) {
			out->gii_handle = gdi_bo_handle_add_locked(op,
			    obj->geo_bo, rights, gbh);
			if (out->gii_handle == 0)
				error = EMFILE;
			else
				GDI_SDT5(bo__import, obj->geo_bo->gbo_id,
				    rights, op->go_zoneid,
				    op->go_provider->gpi_instance,
				    out->gii_handle);
		} else if (gsh != NULL) {
			out->gii_handle = gdi_sync_handle_add_locked(op,
			    obj->geo_sync, rights, gsh);
			if (out->gii_handle == 0)
				error = EMFILE;
		} else if (glh != NULL) {
			out->gii_handle = gdi_display_lease_handle_add_locked(
			    op, obj->geo_lease, glh, rights);
			if (out->gii_handle == 0)
				error = EMFILE;
		} else if (gdh != NULL) {
			out->gii_handle = gdi_delegation_handle_add_locked(
			    op, obj->geo_delegation, gdh, rights);
			if (out->gii_handle == 0)
				error = EMFILE;
		}
	}
	mutex_exit(&gdi_lock);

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

static gdi_open_t *
gdi_open_find_locked(minor_t dev_minor)
{
	minor_t node_minor = dev_minor & GDI_MINOR_NODE_MASK;
	uint32_t clone_id = (uint32_t)dev_minor >> GDI_CLONE_SHIFT;
	gdi_open_t *op;

	if (clone_id == 0)
		return (NULL);
	for (op = list_head(&gdi_opens); op != NULL;
	    op = list_next(&gdi_opens, op)) {
		if (op->go_clone_id == clone_id &&
		    op->go_node_minor == node_minor)
			return (op);
	}
	return (NULL);
}

static boolean_t
gdi_clone_id_in_use_locked(uint32_t clone_id)
{
	gdi_open_t *op;

	for (op = list_head(&gdi_opens); op != NULL;
	    op = list_next(&gdi_opens, op)) {
		if (op->go_clone_id == clone_id)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static uint32_t
gdi_alloc_clone_id_locked(void)
{
	uint32_t clone_id;
	uint32_t tries;

	if (gdi_open_count >= GDI_CLONE_ID_MAX)
		return (0);
	for (tries = 0; tries < GDI_CLONE_ID_MAX; tries++) {
		clone_id = gdi_next_clone_id++;
		if (clone_id == 0 || clone_id > GDI_CLONE_ID_MAX) {
			gdi_next_clone_id = 1;
			clone_id = gdi_next_clone_id++;
		}
		if (!gdi_clone_id_in_use_locked(clone_id))
			return (clone_id);
	}
	return (0);
}

static uint64_t
gdi_zone_policy_get_u64(dev_info_t *dip, const char *name, uint64_t def)
{
	int64_t v;

	v = ddi_prop_get_int64(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    (char *)name, (int64_t)def);
	if (v <= 0 || (uint64_t)v > GDI_BO_MAX_BYTES) {
		if (v != (int64_t)def)
			cmn_err(CE_WARN, "gdi: invalid zone policy %s=%ld; "
			    "using default", name, (long)v);
		return (def);
	}
	return ((uint64_t)v);
}

static uint32_t
gdi_zone_policy_get_u32(dev_info_t *dip, const char *name, uint32_t def,
    uint32_t max)
{
	int v;

	v = ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    (char *)name, (int)def);
	if (v <= 0 || (uint32_t)v > max) {
		if (v != (int)def)
			cmn_err(CE_WARN, "gdi: invalid zone policy %s=%d; "
			    "using default", name, v);
		return (def);
	}
	return ((uint32_t)v);
}

static void
gdi_zone_policy_load(dev_info_t *dip)
{
	gdi_zone_policy.gzp_max_bytes = GDI_ZONE_DEFAULT_MAX_BYTES;
	gdi_zone_policy.gzp_display_max_bytes =
	    GDI_ZONE_DEFAULT_DISPLAY_MAX_BYTES;
	gdi_zone_policy.gzp_accel_max_bytes =
	    GDI_ZONE_DEFAULT_ACCEL_MAX_BYTES;
	gdi_zone_policy.gzp_max_bos = GDI_ZONE_DEFAULT_MAX_BOS;
	gdi_zone_policy.gzp_display_max_bos =
	    GDI_ZONE_DEFAULT_DISPLAY_MAX_BOS;
	gdi_zone_policy.gzp_accel_max_bos =
	    GDI_ZONE_DEFAULT_ACCEL_MAX_BOS;
	gdi_zone_policy.gzp_max_delegations =
	    GDI_ZONE_DEFAULT_MAX_DELEGATIONS;
	if (dip == NULL)
		return;
	gdi_zone_policy.gzp_max_bytes = gdi_zone_policy_get_u64(dip,
	    "gdi_zone_max_bytes", gdi_zone_policy.gzp_max_bytes);
	gdi_zone_policy.gzp_display_max_bytes = gdi_zone_policy_get_u64(dip,
	    "gdi_zone_display_max_bytes",
	    gdi_zone_policy.gzp_display_max_bytes);
	gdi_zone_policy.gzp_accel_max_bytes = gdi_zone_policy_get_u64(dip,
	    "gdi_zone_accel_max_bytes",
	    gdi_zone_policy.gzp_accel_max_bytes);
	gdi_zone_policy.gzp_max_bos = gdi_zone_policy_get_u32(dip,
	    "gdi_zone_max_bos", gdi_zone_policy.gzp_max_bos, 65536U);
	gdi_zone_policy.gzp_display_max_bos = gdi_zone_policy_get_u32(dip,
	    "gdi_zone_display_max_bos",
	    gdi_zone_policy.gzp_display_max_bos, 65536U);
	gdi_zone_policy.gzp_accel_max_bos = gdi_zone_policy_get_u32(dip,
	    "gdi_zone_accel_max_bos",
	    gdi_zone_policy.gzp_accel_max_bos, 65536U);
	gdi_zone_policy.gzp_max_delegations = gdi_zone_policy_get_u32(dip,
	    "gdi_zone_max_delegations",
	    gdi_zone_policy.gzp_max_delegations,
	    GDI_DELEGATION_MAX_GLOBAL);
}

int
gdi_gfx_attach(dev_info_t *dip)
{
	gdi_zone_policy_load(dip);
	mutex_enter(&gdi_lock);
	if (gdi_dip != NULL) {
		mutex_exit(&gdi_lock);
		return (EBUSY);
	}
	gdi_dip = dip;
	mutex_exit(&gdi_lock);
	return (0);
}

int
gdi_gfx_detach(void)
{
	mutex_enter(&gdi_lock);
	if (!list_is_empty(&gdi_opens) ||
	    !list_is_empty(&gdi_export_objects) ||
	    !list_is_empty(&gdi_bos) ||
	    !list_is_empty(&gdi_syncs) ||
	    !list_is_empty(&gdi_vms) ||
	    !list_is_empty(&gdi_jobs) ||
	    !list_is_empty(&gdi_queues) ||
	    !list_is_empty(&gdi_display_commits) ||
	    !list_is_empty(&gdi_display_leases) ||
	    !list_is_empty(&gdi_delegations) ||
	    !list_is_empty(&gdi_audio_consumers) ||
	    !list_is_empty(&gdi_audio_endpoints) ||
	    !list_is_empty(&gdi_memory_domains) ||
	    !list_is_empty(&gdi_display_providers) ||
	    !list_is_empty(&gdi_accel_providers)) {
		mutex_exit(&gdi_lock);
		return (EBUSY);
	}
	gdi_dip = NULL;
	mutex_exit(&gdi_lock);
	return (0);
}

int
gdi_gfx_getinfo(ddi_info_cmd_t cmd, void *arg, void **result)
{
	if (cmd == DDI_INFO_DEVT2DEVINFO) {
		*result = gdi_dip;
		return (DDI_SUCCESS);
	}
	if (cmd == DDI_INFO_DEVT2INSTANCE) {
		*result = (void *)0;
		return (DDI_SUCCESS);
	}
	return (DDI_FAILURE);
}

int
gdi_gfx_open(dev_t *devp, int flag, int otyp, cred_t *credp)
{
	gdi_provider_inst_t *p;
	gdi_open_t *op;
	minor_t raw_minor;
	minor_t node_minor;
	uint32_t clone_id;
	int error = 0;

	if (otyp != OTYP_CHR || (flag & FEXCL) != 0)
		return (EINVAL);

	raw_minor = getminor(*devp);
	node_minor = raw_minor & GDI_MINOR_NODE_MASK;
	if ((raw_minor & ~(minor_t)GDI_MINOR_NODE_MASK) != 0)
		return (ENXIO);

	op = kmem_zalloc(sizeof (*op), KM_SLEEP);
	if (op == NULL)
		return (ENOMEM);
	list_link_init(&op->go_link);
	list_create(&op->go_bo_handles, sizeof (gdi_bo_handle_t),
	    offsetof(gdi_bo_handle_t, gbh_link));
	list_create(&op->go_attachments, sizeof (gdi_bo_attachment_t),
	    offsetof(gdi_bo_attachment_t, gba_link));
	list_create(&op->go_sync_handles, sizeof (gdi_sync_handle_t),
	    offsetof(gdi_sync_handle_t, gsh_link));
	list_create(&op->go_vm_handles, sizeof (gdi_vm_handle_t),
	    offsetof(gdi_vm_handle_t, gvh_link));
	list_create(&op->go_job_handles, sizeof (gdi_job_handle_t),
	    offsetof(gdi_job_handle_t, gjh_link));
	list_create(&op->go_queue_handles, sizeof (gdi_queue_handle_t),
	    offsetof(gdi_queue_handle_t, gqh_link));
	list_create(&op->go_display_handles, sizeof (gdi_display_handle_t),
	    offsetof(gdi_display_handle_t, gdh_link));
	list_create(&op->go_display_lease_handles,
	    sizeof (gdi_display_lease_handle_t),
	    offsetof(gdi_display_lease_handle_t, gdlh_link));
	list_create(&op->go_delegation_handles,
	    sizeof (gdi_delegation_handle_t),
	    offsetof(gdi_delegation_handle_t, gdlgh_link));
	op->go_refcount = 1;
	op->go_closed = B_FALSE;

	mutex_enter(&gdi_lock);
	p = gdi_find_provider_by_minor_locked(node_minor);
	if (p == NULL) {
		error = ENXIO;
		goto fail;
	}
	clone_id = gdi_alloc_clone_id_locked();
	if (clone_id == 0) {
		error = EMFILE;
		goto fail;
	}
	op->go_provider = p;
	op->go_node_minor = node_minor;
	op->go_clone_id = clone_id;
	op->go_zoneid = crgetzoneid(credp);
	op->go_flags = flag;
	list_insert_tail(&gdi_opens, op);
	p->gpi_open_count++;
	gdi_provider_hold_locked(p);
	gdi_open_count++;
	*devp = makedevice(getmajor(*devp),
	    (minor_t)((clone_id << GDI_CLONE_SHIFT) | node_minor));
	mutex_exit(&gdi_lock);
	return (0);

fail:
	mutex_exit(&gdi_lock);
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
gdi_gfx_close(dev_t dev, int flag, int otyp, cred_t *credp)
{
	gdi_open_t *op;

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op != NULL) {
		gdi_provider_inst_t *p = op->go_provider;

		list_remove(&gdi_opens, op);
		op->go_closed = B_TRUE;
		gdi_open_display_cleanup_locked(op);
		gdi_open_delegation_cleanup_locked(op);
		gdi_open_job_cleanup_locked(op);
		gdi_open_queue_cleanup_locked(op);
		gdi_open_vm_cleanup_locked(op);
		gdi_open_sync_cleanup_locked(op);
		gdi_open_bo_cleanup_locked(op);
		if (p != NULL) {
			if (p->gpi_open_count > 0)
				p->gpi_open_count--;
			gdi_provider_release_locked(p);
		}
		if (gdi_open_count > 0)
			gdi_open_count--;
		gdi_open_release_locked(op);
	}
	mutex_exit(&gdi_lock);
	return (0);
}

static int
gdi_ioc_export_common(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_export_t ent;
	gdi_provider_inst_t *provider;
	gdi_open_t *op;
	gdi_bo_handle_t *gbh;
	gdi_sync_handle_t *gsh;
	gdi_bo_t *bo = NULL;
	gdi_sync_t *sync = NULL;
	gdi_display_lease_t *lease = NULL;
	gdi_accel_delegation_t *delegation = NULL;
	gdi_display_lease_handle_t *lh;
	gdi_delegation_handle_t *dh;
	zoneid_t zoneid = 0;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gie_size != sizeof (ent) ||
	    ent.gie_version != GDI_EXPORT_VERSION ||
	    !gdi_export_type_rights_valid(ent.gie_type, ent.gie_rights))
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_closed || op->go_provider == NULL) {
		error = ENXIO;
	} else if (ent.gie_type == GDI_EXPORT_TYPE_BO) {
		provider = op->go_provider;
		gbh = gdi_bo_handle_find_locked(op, ent.gie_handle);
		if (gbh == NULL) {
			error = EBADF;
		} else if ((gbh->gbh_rights & GDI_EXPORT_RIGHT_EXPORT) == 0 ||
		    (gbh->gbh_rights & ent.gie_rights) != ent.gie_rights) {
			error = EACCES;
		} else {
			bo = gbh->gbh_bo;
			gdi_bo_hold_locked(bo);
			error = 0;
		}
	} else if (ent.gie_type == GDI_EXPORT_TYPE_FENCE &&
	    ent.gie_handle != 0) {
		/*
		 * First-class fence export: the handle names a core-owned
		 * synchronization object.  A zero handle keeps the Gate A
		 * descriptor-only prototype path.
		 */
		provider = op->go_provider;
		gsh = gdi_sync_handle_find_locked(op, ent.gie_handle);
		if (gsh == NULL) {
			error = EBADF;
		} else if ((gsh->gsh_rights & GDI_EXPORT_RIGHT_EXPORT) == 0 ||
		    (gsh->gsh_rights & ent.gie_rights) != ent.gie_rights) {
			error = EACCES;
		} else {
			sync = gsh->gsh_sync;
			gdi_sync_hold_locked(sync);
			error = 0;
		}
	} else if (ent.gie_type == GDI_EXPORT_TYPE_LEASE &&
	    ent.gie_handle != 0) {
		provider = op->go_provider;
		if (provider->gpi_role != GDI_PROVIDER_ROLE_DISPLAY) {
			error = ENOTTY;
		} else {
			lh = gdi_display_lease_handle_find_locked(op,
			    ent.gie_handle);
			if (lh == NULL) {
				error = EBADF;
			} else if ((lh->gdlh_rights &
			    GDI_EXPORT_RIGHT_EXPORT) == 0 ||
			    (lh->gdlh_rights & ent.gie_rights) !=
			    ent.gie_rights) {
				error = EACCES;
			} else {
				lease = lh->gdlh_lease;
				gdi_display_lease_hold_locked(lease);
				error = 0;
			}
		}
	} else if (ent.gie_type == GDI_EXPORT_TYPE_DELEGATION &&
	    ent.gie_handle != 0) {
		provider = op->go_provider;
		if (provider->gpi_role != GDI_PROVIDER_ROLE_ACCEL) {
			error = ENOTTY;
		} else {
			dh = gdi_delegation_handle_find_locked(op,
			    ent.gie_handle);
			if (dh == NULL) {
				error = EBADF;
			} else if ((dh->gdlgh_rights &
			    GDI_EXPORT_RIGHT_EXPORT) == 0 ||
			    (dh->gdlgh_rights & ent.gie_rights) !=
			    ent.gie_rights) {
				error = EACCES;
			} else {
				delegation = dh->gdlgh_delegation;
				gdi_delegation_hold_locked(delegation);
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
	mutex_exit(&gdi_lock);
	if (error != 0)
		return (error);

	error = gdi_export_create_fd(provider, ent.gie_type, ent.gie_rights,
	    bo, sync, lease, delegation, zoneid, &ent);
	if (bo != NULL) {
		mutex_enter(&gdi_lock);
		gdi_bo_release_locked(bo);
		mutex_exit(&gdi_lock);
	}
	if (sync != NULL) {
		mutex_enter(&gdi_lock);
		gdi_sync_release_locked(sync);
		mutex_exit(&gdi_lock);
	}
	if (lease != NULL) {
		mutex_enter(&gdi_lock);
		gdi_display_lease_release_locked(lease);
		mutex_exit(&gdi_lock);
	}
	if (delegation != NULL) {
		mutex_enter(&gdi_lock);
		gdi_delegation_release_locked(delegation);
		mutex_exit(&gdi_lock);
	}
	if (error != 0)
		return (error);

	ent.gie_size = sizeof (ent);
	ent.gie_version = GDI_EXPORT_VERSION;
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		(void) closeandsetf(ent.gie_fd, NULL);
		return (EFAULT);
	}
	return (0);
}

static int
gdi_ioc_import_common(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_import_t ent;
	gdi_open_t *op;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gii_size != sizeof (ent) ||
	    ent.gii_version != GDI_EXPORT_VERSION ||
	    (ent.gii_type != 0 && ent.gii_rights != 0 &&
	    !gdi_export_type_rights_valid(ent.gii_type, ent.gii_rights)))
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op != NULL)
		gdi_open_hold_locked(op);
	mutex_exit(&gdi_lock);
	if (op == NULL)
		return (ENXIO);

	error = gdi_export_import_info(op, ent.gii_fd, ent.gii_type,
	    ent.gii_rights, &ent);
	mutex_enter(&gdi_lock);
	gdi_open_release_locked(op);
	mutex_exit(&gdi_lock);
	if (error != 0)
		return (error);

	ent.gii_size = sizeof (ent);
	ent.gii_version = GDI_EXPORT_VERSION;
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gdi_ioc_role_power(dev_t dev, intptr_t arg, int mode, cred_t *cr,
    boolean_t suspend)
{
	gdi_ioc_role_power_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	int error = 0;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.grp_size != sizeof (ent) ||
	    ent.grp_version != GDI_ROLE_POWER_VERSION ||
	    (ent.grp_flags & ~GDI_ROLE_POWER_FLAGS_MASK) != 0 ||
	    ent.grp_reserved0 != 0 || ent.grp_reserved1 != 0)
		return (EINVAL);
	if (drv_priv(cr) != 0)
		return (EACCES);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	p = op->go_provider;
	if (suspend) {
		if (p->gpi_role_state == GDI_ROLE_STATE_SUSPENDED) {
			mutex_exit(&gdi_lock);
			return (0);
		}
		if (p->gpi_role_state != GDI_ROLE_STATE_ONLINE) {
			error = (p->gpi_role_state == GDI_ROLE_STATE_WEDGED ||
			    p->gpi_role_state == GDI_ROLE_STATE_DEAD) ?
			    EIO : EBUSY;
			mutex_exit(&gdi_lock);
			return (error);
		}
		if (p->gpi_role == GDI_PROVIDER_ROLE_DISPLAY) {
			if (p->gpi_has_display_ops &&
			    p->gpi_display_ops.gdo_suspend != NULL) {
				error = p->gpi_display_ops.gdo_suspend(
				    p->gpi_display_priv, ent.grp_flags);
			} else if (gdi_display_has_activity_locked(p)) {
				if (p->gpi_has_display_ops &&
				    p->gpi_display_ops.gdo_disable_scanout !=
				    NULL) {
					gdi_display_ops_t *dops =
					    &p->gpi_display_ops;

					error = dops->gdo_disable_scanout(
					    p->gpi_display_priv);
				} else {
					mutex_exit(&gdi_lock);
					return (ENOTSUP);
				}
			}
		} else if (p->gpi_role == GDI_PROVIDER_ROLE_ACCEL) {
			if (p->gpi_has_ops &&
			    p->gpi_ops.gao_suspend != NULL) {
				error = p->gpi_ops.gao_suspend(
				    p->gpi_priv, ent.grp_flags);
			} else if (gdi_accel_has_active_provider_jobs_locked(
			    p)) {
				mutex_exit(&gdi_lock);
				return (ENOTSUP);
			}
		}
		if (error == ENOTSUP) {
			mutex_exit(&gdi_lock);
			return (ENOTSUP);
		}
		if (error != 0) {
			(void) gdi_provider_role_event_locked(p,
			    GDI_PROVIDER_EVENT_WEDGED,
			    GDI_ROLE_STATE_WEDGED,
			    GDI_ROLE_REASON_SUSPEND_FAILED,
			    GDI_ROLE_ENGINE_NONE);
			mutex_exit(&gdi_lock);
			return (EIO);
		}
		error = gdi_provider_role_event_locked(p,
		    GDI_PROVIDER_EVENT_STATE, GDI_ROLE_STATE_SUSPENDED,
		    GDI_ROLE_REASON_SUSPEND, GDI_ROLE_ENGINE_NONE);
		mutex_exit(&gdi_lock);
		return (error);
	}

	if (p->gpi_role_state == GDI_ROLE_STATE_ONLINE) {
		mutex_exit(&gdi_lock);
		return (0);
	}
	if (p->gpi_role_state != GDI_ROLE_STATE_SUSPENDED) {
		error = (p->gpi_role_state == GDI_ROLE_STATE_RESUMING) ?
		    EBUSY : EIO;
		mutex_exit(&gdi_lock);
		return (error);
	}
	error = gdi_provider_role_event_locked(p,
	    GDI_PROVIDER_EVENT_STATE, GDI_ROLE_STATE_RESUMING,
	    GDI_ROLE_REASON_RESUME, GDI_ROLE_ENGINE_NONE);
	if (error != 0) {
		mutex_exit(&gdi_lock);
		return (error);
	}
	if (p->gpi_role == GDI_PROVIDER_ROLE_DISPLAY &&
	    p->gpi_has_display_ops &&
	    p->gpi_display_ops.gdo_resume != NULL) {
		error = p->gpi_display_ops.gdo_resume(
		    p->gpi_display_priv, ent.grp_flags);
	} else if (p->gpi_role == GDI_PROVIDER_ROLE_ACCEL &&
	    p->gpi_has_ops && p->gpi_ops.gao_resume != NULL) {
		error = p->gpi_ops.gao_resume(p->gpi_priv,
		    ent.grp_flags);
	}
	if (error != 0) {
		(void) gdi_provider_role_event_locked(p,
		    GDI_PROVIDER_EVENT_WEDGED, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_RESUME_FAILED, GDI_ROLE_ENGINE_NONE);
		mutex_exit(&gdi_lock);
		return (EIO);
	}
	error = gdi_provider_role_event_locked(p,
	    GDI_PROVIDER_EVENT_STATE, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, GDI_ROLE_ENGINE_NONE);
	mutex_exit(&gdi_lock);
	return (error);
}

static int
gdi_ioc_provider_status(dev_t dev, intptr_t arg, int mode)
{
	gdi_ioc_provider_status_t ent;
	gdi_open_t *op;
	gdi_provider_inst_t *p;
	hrtime_t now;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gps_size != sizeof (ent) ||
	    ent.gps_version != GDI_PROVIDER_STATUS_VERSION ||
	    ent.gps_reserved0 != 0 || ent.gps_reserved64[0] != 0 ||
	    ent.gps_reserved64[1] != 0 || ent.gps_reserved64[2] != 0 ||
	    ent.gps_reserved64[3] != 0 || ent.gps_reserved64[4] != 0)
		return (EINVAL);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	p = op->go_provider;
	now = gethrtime();
	(void) memset(&ent, 0, sizeof (ent));
	ent.gps_size = sizeof (ent);
	ent.gps_version = GDI_PROVIDER_STATUS_VERSION;
	ent.gps_node_type = gdi_role_node_type(p->gpi_role);
	ent.gps_state = p->gpi_role_state;
	ent.gps_reason = p->gpi_role_reason;
	ent.gps_instance = p->gpi_instance;
	ent.gps_engine = p->gpi_role_engine;
	ent.gps_reserved0 = 0;
	ent.gps_generation = p->gpi_role_generation;
	ent.gps_reset_count = p->gpi_role_reset_count;
	ent.gps_fault_count = p->gpi_role_fault_count;
	ent.gps_wedged_count = p->gpi_role_wedged_count;
	ent.gps_recovered_count = p->gpi_role_recovered_count;
	ent.gps_quarantined_bytes = p->gpi_role_quarantined_bytes;
	ent.gps_state_age_ns = now >= p->gpi_role_state_ns ?
	    (uint64_t)(now - p->gpi_role_state_ns) : 0;
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

int
gdi_gfx_ioctl(dev_t dev, int cmd, intptr_t arg, int mode, cred_t *cr,
    int *rvalp)
{
	gdi_ioc_query_t query;
	gdi_open_t *op;
	gdi_provider_inst_t *p;

	if (cmd == GDI_IOC_BO_CREATE)
		return (gdi_ioc_bo_create(dev, arg, mode));
	if (cmd == GDI_IOC_BO_QUERY)
		return (gdi_ioc_bo_query(dev, arg, mode));
	if (cmd == GDI_IOC_BO_DESTROY)
		return (gdi_ioc_bo_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_BO_ATTACH)
		return (gdi_ioc_bo_attach(dev, arg, mode));
	if (cmd == GDI_IOC_BO_DETACH)
		return (gdi_ioc_bo_detach(dev, arg, mode));
	if (cmd == GDI_IOC_BO_ACCOUNTING)
		return (gdi_ioc_bo_accounting(dev, arg, mode));
	if (cmd == GDI_IOC_ZONE_ACCOUNTING)
		return (gdi_ioc_zone_accounting(dev, arg, mode));
	if (cmd == GDI_IOC_EXPORT)
		return (gdi_ioc_export_common(dev, arg, mode));
	if (cmd == GDI_IOC_IMPORT)
		return (gdi_ioc_import_common(dev, arg, mode));
	if (cmd == GDI_IOC_SYNC_CREATE)
		return (gdi_ioc_sync_create(dev, arg, mode));
	if (cmd == GDI_IOC_SYNC_SIGNAL)
		return (gdi_ioc_sync_signal(dev, arg, mode));
	if (cmd == GDI_IOC_SYNC_RESET)
		return (gdi_ioc_sync_reset(dev, arg, mode));
	if (cmd == GDI_IOC_SYNC_ERROR)
		return (gdi_ioc_sync_error(dev, arg, mode));
	if (cmd == GDI_IOC_SYNC_QUERY)
		return (gdi_ioc_sync_query(dev, arg, mode));
	if (cmd == GDI_IOC_SYNC_WAIT)
		return (gdi_ioc_sync_wait(dev, arg, mode));
	if (cmd == GDI_IOC_SYNC_DESTROY)
		return (gdi_ioc_sync_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_VM_CREATE)
		return (gdi_ioc_vm_create(dev, arg, mode));
	if (cmd == GDI_IOC_VM_BIND)
		return (gdi_ioc_vm_bind(dev, arg, mode));
	if (cmd == GDI_IOC_VM_UNBIND)
		return (gdi_ioc_vm_unbind(dev, arg, mode));
	if (cmd == GDI_IOC_VM_QUERY)
		return (gdi_ioc_vm_query(dev, arg, mode));
	if (cmd == GDI_IOC_VM_DESTROY)
		return (gdi_ioc_vm_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_JOB_SUBMIT)
		return (gdi_ioc_job_submit(dev, arg, mode, cr));
	if (cmd == GDI_IOC_JOB_QUERY)
		return (gdi_ioc_job_query(dev, arg, mode));
	if (cmd == GDI_IOC_JOB_DESTROY)
		return (gdi_ioc_job_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_JOB_CANCEL)
		return (gdi_ioc_job_cancel(dev, arg, mode));
	if (cmd == GDI_IOC_ACCEL_RESET)
		return (gdi_ioc_accel_reset(dev, arg, mode));
	if (cmd == GDI_IOC_ENGINE_QUERY)
		return (gdi_ioc_engine_query(dev, arg, mode));
	if (cmd == GDI_IOC_QUEUE_CREATE)
		return (gdi_ioc_queue_create(dev, arg, mode));
	if (cmd == GDI_IOC_QUEUE_QUERY)
		return (gdi_ioc_queue_query(dev, arg, mode));
	if (cmd == GDI_IOC_QUEUE_DESTROY)
		return (gdi_ioc_queue_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_TOPOLOGY)
		return (gdi_ioc_display_topology(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_OWNER_ACQUIRE)
		return (gdi_ioc_display_owner_acquire(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_OWNER_RELEASE)
		return (gdi_ioc_display_owner_release(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_OWNER_QUERY)
		return (gdi_ioc_display_owner_query(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_COMMIT)
		return (gdi_ioc_display_commit(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_COMMIT_QUERY)
		return (gdi_ioc_display_commit_query(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_COMMIT_DESTROY)
		return (gdi_ioc_display_commit_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_SET_POWER)
		return (gdi_ioc_display_set_power(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_RESET)
		return (gdi_ioc_display_reset(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_DISABLE)
		return (gdi_ioc_display_disable(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_EVENT_READ)
		return (gdi_ioc_display_event_read(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_LEASE_CREATE)
		return (gdi_ioc_display_lease_create(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_LEASE_QUERY)
		return (gdi_ioc_display_lease_query(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_LEASE_REVOKE)
		return (gdi_ioc_display_lease_revoke(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_LEASE_DESTROY)
		return (gdi_ioc_display_lease_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_MODES)
		return (gdi_ioc_display_modes(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_AUDIO)
		return (gdi_ioc_display_audio(dev, arg, mode));
	if (cmd == GDI_IOC_DISPLAY_STATS)
		return (gdi_ioc_display_stats(dev, arg, mode));
	if (cmd == GDI_IOC_ACCEL_DELEGATE_CREATE)
		return (gdi_ioc_accel_delegation_create(dev, arg, mode,
		    cr));
	if (cmd == GDI_IOC_ACCEL_DELEGATE_QUERY)
		return (gdi_ioc_accel_delegation_query(dev, arg, mode));
	if (cmd == GDI_IOC_ACCEL_DELEGATE_REVOKE)
		return (gdi_ioc_accel_delegation_revoke(dev, arg, mode));
	if (cmd == GDI_IOC_ACCEL_DELEGATE_DESTROY)
		return (gdi_ioc_accel_delegation_destroy(dev, arg, mode));
	if (cmd == GDI_IOC_PROVIDER_STATUS)
		return (gdi_ioc_provider_status(dev, arg, mode));
	if (cmd == GDI_IOC_ROLE_SUSPEND)
		return (gdi_ioc_role_power(dev, arg, mode, cr, B_TRUE));
	if (cmd == GDI_IOC_ROLE_RESUME)
		return (gdi_ioc_role_power(dev, arg, mode, cr, B_FALSE));
	if (cmd != GDI_IOC_QUERY && cmd != GDI_IOC_DISPLAY_QUERY &&
	    cmd != GDI_IOC_ACCEL_QUERY)
		return (ENOTTY);

	mutex_enter(&gdi_lock);
	op = gdi_open_find_locked(getminor(dev));
	if (op == NULL || op->go_provider == NULL ||
	    op->go_provider->gpi_withdrawn) {
		mutex_exit(&gdi_lock);
		return (ENXIO);
	}
	p = op->go_provider;
	if (cmd == GDI_IOC_DISPLAY_QUERY &&
	    p->gpi_role != GDI_PROVIDER_ROLE_DISPLAY) {
		mutex_exit(&gdi_lock);
		return (ENOTTY);
	}
	if (cmd == GDI_IOC_ACCEL_QUERY &&
	    p->gpi_role != GDI_PROVIDER_ROLE_ACCEL) {
		mutex_exit(&gdi_lock);
		return (ENOTTY);
	}
	query.giq_size = sizeof (query);
	query.giq_version = GDI_UAPI_VERSION;
	query.giq_capabilities = p->gpi_capabilities;
	query.giq_node_type = gdi_role_node_type(p->gpi_role);
	query.giq_node_capabilities = p->gpi_capabilities;
	query.giq_instance = p->gpi_instance;
	query.giq_memory_domains = gdi_memory_domain_count_locked(
	    gdi_role_memory_owner(p->gpi_role)) +
	    gdi_memory_domain_count_locked(GDI_MEMORY_OWNER_CORE);
	query.giq_reserved = 0;
	(void) strlcpy(query.giq_provider, p->gpi_name,
	    sizeof (query.giq_provider));
	mutex_exit(&gdi_lock);

	if (ddi_copyout(&query, (void *)arg, sizeof (query), mode) != 0)
		return (EFAULT);
	return (0);
}
