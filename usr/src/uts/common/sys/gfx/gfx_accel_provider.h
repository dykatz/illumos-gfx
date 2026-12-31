/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GFX_GFX_ACCEL_PROVIDER_H
#define	_SYS_GFX_GFX_ACCEL_PROVIDER_H

#include <sys/gfx/gfx_provider.h>
#include <sys/gfx/gfx_accel.h>

#define	GFX_ACCEL_PROVIDER_VERSION	4
#define	GFX_ACCEL_MAX_ENGINES		4
#define	GFX_ENGINE_DESC_VERSION		1
#define	GFX_ACCEL_OPS_VERSION		2

#define	GFX_ACCEL_COMPLETE_OK		0U
#define	GFX_ACCEL_COMPLETE_ERROR	1U

typedef struct gfx_engine_desc {
	uint32_t ged_size;
	uint32_t ged_version;
	uint32_t ged_id;
	uint32_t ged_capabilities;
	uint32_t ged_priorities;
	uint32_t ged_max_queue_depth;
	uint32_t ged_max_active;
	uint32_t ged_reserved;
	char ged_name[GFX_ENGINE_NAME_MAX];
} gfx_engine_desc_t;

#define	GFX_ACCEL_JOB_DESC_VERSION	2

/*
 * Core-owned job context passed to gao_submit_job.  The BO fields describe
 * the optional job BO pinned by core for the lifetime of the active job;
 * gajd_bo_kvaddr is a kernel virtual mapping valid until the provider reports
 * completion or the job is canceled.  Provider code must not retain it after
 * completion.  gajd_vm_id is zero when the job has no VM; when nonzero,
 * gajd_vm_va/gajd_vm_length/gajd_vm_prot describe the core VM mapping that
 * covers the job BO at submission time.
 */
typedef struct gfx_accel_job_desc {
	uint32_t gajd_size;
	uint32_t gajd_version;
	uint64_t gajd_job_id;
	uint32_t gajd_engine;
	uint32_t gajd_flags;
	uint64_t gajd_delay_ns;
	uint64_t gajd_bo_id;
	uint64_t gajd_bo_size;
	void *gajd_bo_kvaddr;
	uint64_t gajd_vm_id;
	uint64_t gajd_vm_va;
	uint64_t gajd_vm_length;
	uint32_t gajd_vm_prot;
	uint32_t gajd_reserved0;
	uint64_t gajd_reserved;
} gfx_accel_job_desc_t;

/*
 * Optional accelerator provider callbacks.  gao_submit_job (preferred when
 * non-NULL) or gao_submit and gao_cancel are invoked by the core with the
 * core lock held: they must not sleep and must not call any gfx core entry
 * point.  Providers report completion later through gfx_accel_job_complete(),
 * which may be called from thread or high-level interrupt context.  Providers
 * without callbacks fall back to the core's controlled synthetic completion
 * source.
 */
typedef struct gfx_accel_ops {
	uint32_t gao_size;
	uint32_t gao_version;
	int (*gao_submit)(void *gao_priv, uint64_t job_id, uint32_t engine,
	    uint32_t flags, uint64_t delay_ns);
	void (*gao_cancel)(void *gao_priv, uint64_t job_id);
	int (*gao_submit_job)(void *gao_priv,
	    const gfx_accel_job_desc_t *job);
} gfx_accel_ops_t;

typedef struct gfx_accel_provider {
	uint32_t gac_size;
	uint32_t gac_version;
	uint32_t gac_capabilities;
	uint32_t gac_engine_count;
	const char *gac_name;
	const gfx_engine_desc_t *gac_engines;
	const gfx_accel_ops_t *gac_ops;
	void *gac_priv;
} gfx_accel_provider_t;

#ifdef _KERNEL
extern int gfx_accel_provider_register(const gfx_accel_provider_t *);
extern int gfx_accel_provider_unregister(const gfx_accel_provider_t *);
/*
 * Provider-certified job completion.  Late or duplicate completions after
 * reset, withdrawal or job teardown are safely ignored.  Returns 0 when the
 * completion was accepted or safely ignored, EINVAL on invalid arguments.
 */
extern int gfx_accel_job_complete(const gfx_accel_provider_t *,
    uint64_t, uint32_t);
#endif

#endif /* _SYS_GFX_GFX_ACCEL_PROVIDER_H */
