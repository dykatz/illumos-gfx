/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _LIBGFX_H
#define	_LIBGFX_H

#include <stdint.h>
#include <sys/gdi/gdi_export.h>
#include <sys/gdi/gdi_bo.h>
#include <sys/gdi/gdi_sync.h>
#include <sys/gdi/gdi_accel.h>
#include <sys/gdi/gdi_display.h>

typedef struct gfx_device_info {
	uint32_t gdi_version;
	uint32_t gdi_capabilities;
	uint32_t gdi_node_type;
	uint32_t gdi_node_capabilities;
	uint32_t gdi_instance;
	uint32_t gdi_memory_domains;
	char gdi_provider[32];
} gfx_device_info_t;

extern int gfx_device_query(int, gfx_device_info_t *);
extern int gfx_display_query(int, gfx_device_info_t *);
extern int gfx_accel_query(int, gfx_device_info_t *);
extern int gfx_provider_status(int, gdi_ioc_provider_status_t *);
extern int gfx_role_suspend(int, uint32_t);
extern int gfx_role_resume(int, uint32_t);
extern int gfx_export_object(int, uint32_t, uint32_t, uint32_t *, int *);
extern int gfx_import_object(int, uint32_t, uint32_t, int, uint32_t *,
    uint32_t *);
extern int gfx_bo_create(int, uint64_t, const char *, uint32_t,
    gdi_ioc_bo_create_t *);
extern int gfx_bo_query(int, uint32_t, gdi_ioc_bo_query_t *);
extern int gfx_bo_destroy(int, uint32_t);
extern int gfx_bo_attach(int, uint32_t, const char *, uint32_t *, uint32_t *);
extern int gfx_bo_attach_flags(int, uint32_t, const char *, uint32_t,
    uint32_t *, uint32_t *);
extern int gfx_bo_detach(int, uint32_t);
extern int gfx_bo_accounting(int, const char *,
    gdi_ioc_bo_accounting_t *);
extern int gfx_zone_accounting(int, gdi_ioc_zone_accounting_t *);
extern int gfx_bo_export(int, uint32_t, uint32_t, uint32_t *, int *);
extern int gfx_bo_import(int, uint32_t, int, uint32_t *, uint32_t *,
    uint32_t *);
extern int gfx_sync_create(int, uint32_t, uint32_t, uint32_t, uint64_t,
    gdi_ioc_sync_create_t *);
extern int gfx_sync_signal(int, uint32_t, uint64_t);
extern int gfx_sync_reset(int, uint32_t);
extern int gfx_sync_error(int, uint32_t);
extern int gfx_sync_query(int, uint32_t, gdi_ioc_sync_query_t *);
extern int gfx_sync_wait(int, uint32_t, const gdi_ioc_sync_wait_ent_t *,
    uint32_t, uint64_t, uint32_t *);
extern int gfx_sync_wait_one(int, uint32_t, uint64_t, uint64_t);
extern int gfx_sync_destroy(int, uint32_t);
extern int gfx_sync_export(int, uint32_t, uint32_t, uint32_t *, int *);
extern int gfx_sync_import(int, uint32_t, int, uint32_t *, uint32_t *,
    uint32_t *);
extern int gfx_vm_create(int, uint64_t, gdi_ioc_vm_create_t *);
extern int gfx_vm_bind(int, uint32_t, uint32_t, uint64_t, uint64_t,
    uint32_t, uint32_t, uint32_t *);
extern int gfx_vm_unbind(int, uint32_t, uint64_t, uint64_t);
extern int gfx_vm_query(int, uint32_t, gdi_ioc_vm_query_t *);
extern int gfx_vm_destroy(int, uint32_t);
typedef struct gfx_command_desc {
	uint32_t gcd_bo_handle;
	uint32_t gcd_flags;
	uint64_t gcd_va;
	uint64_t gcd_length;
} gfx_command_desc_t;

extern int gfx_job_submit(int, gdi_ioc_job_submit_t *);
extern int gfx_job_submit_command(int, const gfx_command_desc_t *,
    gdi_ioc_job_submit_t *);
extern int gfx_job_query(int, uint32_t, gdi_ioc_job_query_t *);
extern int gfx_job_destroy(int, uint32_t);
extern int gfx_job_cancel(int, uint32_t);
extern int gfx_accel_reset(int, uint32_t);
extern int gfx_engine_query(int, gdi_ioc_engine_query_t *);
extern int gfx_queue_create(int, uint32_t, uint32_t, uint32_t,
    gdi_ioc_queue_create_t *);
extern int gfx_queue_query(int, uint32_t, gdi_ioc_queue_query_t *);
extern int gfx_queue_destroy(int, uint32_t);
extern int gfx_display_topology(int, gdi_ioc_display_topology_t *);
extern int gfx_display_modes(int, uint32_t, gdi_ioc_display_modes_t *);
extern int gfx_display_audio(int, uint32_t, gdi_ioc_display_audio_t *);
extern int gfx_display_stats(int, gdi_ioc_display_stats_t *);
extern int gfx_display_owner_acquire(int, uint32_t,
    gdi_ioc_display_owner_t *);
extern int gfx_display_owner_acquire_lease(int, uint32_t, uint32_t,
    gdi_ioc_display_owner_t *);
extern int gfx_display_owner_release(int, gdi_ioc_display_owner_t *);
extern int gfx_display_owner_query(int, gdi_ioc_display_owner_t *);
extern int gfx_display_commit(int, gdi_ioc_display_commit_t *);
extern int gfx_display_commit_query(int, uint32_t,
    gdi_ioc_display_commit_query_t *);
extern int gfx_display_commit_destroy(int, uint32_t);
extern int gfx_display_set_power(int, uint32_t);
extern int gfx_display_reset(int, uint32_t);
extern int gfx_display_disable(int);
extern int gfx_display_event_read(int, gdi_ioc_display_event_read_t *);
extern int gfx_display_lease_create(int, uint32_t,
    gdi_ioc_display_lease_t *);
extern int gfx_display_lease_query(int, uint32_t,
    gdi_ioc_display_lease_t *);
extern int gfx_display_lease_revoke(int, uint32_t,
    gdi_ioc_display_lease_t *);
extern int gfx_display_lease_destroy(int, uint32_t);
extern int gfx_display_lease_export(int, uint32_t, uint32_t, uint32_t *,
    int *);
extern int gfx_display_lease_import(int, uint32_t, int, uint32_t *,
    uint32_t *, uint32_t *);
extern int gfx_accel_delegation_create(int, uint32_t,
    gdi_ioc_delegation_t *);
extern int gfx_accel_delegation_query(int, uint32_t,
    gdi_ioc_delegation_t *);
extern int gfx_accel_delegation_revoke(int, uint32_t,
    gdi_ioc_delegation_t *);
extern int gfx_accel_delegation_destroy(int, uint32_t);
extern int gfx_accel_delegation_export(int, uint32_t, uint32_t, uint32_t *,
    int *);
extern int gfx_accel_delegation_import(int, uint32_t, int, uint32_t *,
    uint32_t *, uint32_t *);

#endif /* _LIBGFX_H */
