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

typedef struct gdi_device_info {
	uint32_t gdi_version;
	uint32_t gdi_capabilities;
	uint32_t gdi_node_type;
	uint32_t gdi_node_capabilities;
	uint32_t gdi_instance;
	uint32_t gdi_memory_domains;
	char gdi_provider[32];
} gdi_device_info_t;

extern int gdi_device_query(int, gdi_device_info_t *);
extern int gdi_display_query(int, gdi_device_info_t *);
extern int gdi_accel_query(int, gdi_device_info_t *);
extern int gdi_export_object(int, uint32_t, uint32_t, uint32_t *, int *);
extern int gdi_import_object(int, uint32_t, uint32_t, int, uint32_t *,
    uint32_t *);
extern int gdi_bo_create(int, uint64_t, const char *, uint32_t,
    gdi_ioc_bo_create_t *);
extern int gdi_bo_query(int, uint32_t, gdi_ioc_bo_query_t *);
extern int gdi_bo_destroy(int, uint32_t);
extern int gdi_bo_attach(int, uint32_t, const char *, uint32_t *, uint32_t *);
extern int gdi_bo_attach_flags(int, uint32_t, const char *, uint32_t,
    uint32_t *, uint32_t *);
extern int gdi_bo_detach(int, uint32_t);
extern int gdi_bo_accounting(int, const char *,
    gdi_ioc_bo_accounting_t *);
extern int gdi_bo_export(int, uint32_t, uint32_t, uint32_t *, int *);
extern int gdi_bo_import(int, uint32_t, int, uint32_t *, uint32_t *,
    uint32_t *);
extern int gdi_sync_create(int, uint32_t, uint32_t, uint32_t, uint64_t,
    gdi_ioc_sync_create_t *);
extern int gdi_sync_signal(int, uint32_t, uint64_t);
extern int gdi_sync_reset(int, uint32_t);
extern int gdi_sync_error(int, uint32_t);
extern int gdi_sync_query(int, uint32_t, gdi_ioc_sync_query_t *);
extern int gdi_sync_wait(int, uint32_t, const gdi_ioc_sync_wait_ent_t *,
    uint32_t, uint64_t, uint32_t *);
extern int gdi_sync_wait_one(int, uint32_t, uint64_t, uint64_t);
extern int gdi_sync_destroy(int, uint32_t);
extern int gdi_sync_export(int, uint32_t, uint32_t, uint32_t *, int *);
extern int gdi_sync_import(int, uint32_t, int, uint32_t *, uint32_t *,
    uint32_t *);
extern int gdi_vm_create(int, uint64_t, gdi_ioc_vm_create_t *);
extern int gdi_vm_bind(int, uint32_t, uint32_t, uint64_t, uint64_t,
    uint32_t, uint32_t, uint32_t *);
extern int gdi_vm_unbind(int, uint32_t, uint64_t, uint64_t);
extern int gdi_vm_query(int, uint32_t, gdi_ioc_vm_query_t *);
extern int gdi_vm_destroy(int, uint32_t);
extern int gdi_job_submit(int, gdi_ioc_job_submit_t *);
extern int gdi_job_query(int, uint32_t, gdi_ioc_job_query_t *);
extern int gdi_job_destroy(int, uint32_t);
extern int gdi_accel_reset(int, uint32_t);
extern int gdi_engine_query(int, gdi_ioc_engine_query_t *);
extern int gdi_queue_create(int, uint32_t, uint32_t, uint32_t,
    gdi_ioc_queue_create_t *);
extern int gdi_queue_query(int, uint32_t, gdi_ioc_queue_query_t *);
extern int gdi_queue_destroy(int, uint32_t);
extern int gdi_display_topology(int, gdi_ioc_display_topology_t *);
extern int gdi_display_topology_v2(int,
    gdi_ioc_display_topology_v2_t *);
extern int gdi_display_modes(int, uint32_t, gdi_ioc_display_modes_t *);
extern int gdi_display_modes_v2(int, uint32_t, uint32_t, uint32_t,
    gdi_ioc_display_modes_v2_t *);
extern int gdi_display_audio(int, uint32_t, gdi_ioc_display_audio_t *);
extern int gdi_display_stats(int, gdi_ioc_display_stats_t *);
extern int gdi_display_owner_acquire(int, uint32_t,
    gdi_ioc_display_owner_t *);
extern int gdi_display_owner_acquire_lease(int, uint32_t, uint32_t,
    gdi_ioc_display_owner_t *);
extern int gdi_display_owner_release(int, gdi_ioc_display_owner_t *);
extern int gdi_display_owner_query(int, gdi_ioc_display_owner_t *);
extern int gdi_display_commit(int, gdi_ioc_display_commit_t *);
extern int gdi_display_commit_v2(int, gdi_ioc_display_commit_v2_t *);
extern int gdi_display_commit_query(int, uint32_t,
    gdi_ioc_display_commit_query_t *);
extern int gdi_display_commit_query_v2(int, uint32_t,
    gdi_ioc_display_commit_query_v2_t *);
extern int gdi_display_commit_destroy(int, uint32_t);
extern int gdi_display_set_power(int, uint32_t);
extern int gdi_display_reset(int, uint32_t);
extern int gdi_display_disable(int);
extern int gdi_display_event_read(int, gdi_ioc_display_event_read_t *);
extern int gdi_display_lease_create(int, uint32_t,
    gdi_ioc_display_lease_t *);
extern int gdi_display_lease_query(int, uint32_t,
    gdi_ioc_display_lease_t *);
extern int gdi_display_lease_revoke(int, uint32_t,
    gdi_ioc_display_lease_t *);
extern int gdi_display_lease_destroy(int, uint32_t);
extern int gdi_display_lease_export(int, uint32_t, uint32_t, uint32_t *,
    int *);
extern int gdi_display_lease_import(int, uint32_t, int, uint32_t *,
    uint32_t *, uint32_t *);
extern int gdi_accel_delegation_create(int, uint32_t,
    gdi_ioc_delegation_t *);
extern int gdi_accel_delegation_query(int, uint32_t,
    gdi_ioc_delegation_t *);
extern int gdi_accel_delegation_revoke(int, uint32_t,
    gdi_ioc_delegation_t *);
extern int gdi_accel_delegation_destroy(int, uint32_t);
extern int gdi_accel_delegation_export(int, uint32_t, uint32_t, uint32_t *,
    int *);
extern int gdi_accel_delegation_import(int, uint32_t, int, uint32_t *,
    uint32_t *, uint32_t *);

#endif /* _LIBGFX_H */
