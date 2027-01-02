/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_ACCEL_PROVIDER_H
#define	_SYS_GDI_GDI_ACCEL_PROVIDER_H

#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_accel.h>

#define	GDI_ACCEL_PROVIDER_VERSION	7
#define	GDI_ACCEL_MAX_ENGINES		4
#define	GDI_ENGINE_DESC_VERSION		1
#define	GDI_ACCEL_OPS_VERSION		5

/*
 * Provider flags.  A provider may advertise UNPRIVILEGED_SUBMIT only when
 * its fixed-job path enforces an isolation boundary (for example,
 * kernel-built command streams restricted to the caller's validated BO/VM
 * mappings).  UNPRIVILEGED_COMMAND is a separate opt-in for user-supplied
 * command buffers and requires an engine advertising
 * GDI_ENGINE_CAP_USER_COMMAND plus provider-side command validation and VM
 * isolation.  Without the
 * applicable flag, submission requires drv_priv(9F) credentials.
 */
#define	GDI_ACCEL_PROVIDER_FLAG_NONE			0U
#define	GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT	0x00000001U
#define	GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND	0x00000002U
#define	GDI_ACCEL_PROVIDER_FLAGS_MASK			\
	(GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT | \
	GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND)

#define	GDI_ACCEL_COMPLETE_OK		0U
#define	GDI_ACCEL_COMPLETE_ERROR	1U

typedef struct gdi_engine_desc {
	uint32_t ged_size;
	uint32_t ged_version;
	uint32_t ged_id;
	uint32_t ged_capabilities;
	uint32_t ged_priorities;
	uint32_t ged_max_queue_depth;
	uint32_t ged_max_active;
	uint32_t ged_reserved;
	char ged_name[GDI_ENGINE_NAME_MAX];
} gdi_engine_desc_t;

#define	GDI_ACCEL_JOB_DESC_VERSION	4

/*
 * Core-owned job context passed to gao_submit_job.  The BO fields describe
 * the optional job BO pinned by core for the lifetime of the active job;
 * gajd_bo_kvaddr is a kernel virtual mapping valid until the provider reports
 * completion or the job is canceled.  Provider code must not retain it after
 * completion.  gajd_vm_id is zero when the job has no VM; when nonzero,
 * gajd_vm_mapping_id identifies the core VM mapping that covers the job BO
 * and gajd_vm_va/gajd_vm_length/gajd_vm_prot describe that mapping at
 * submission time.
 *
 * When GDI_JOB_FLAG_COMMAND is set, the command fields describe the pinned
 * command BO and its VM mapping.  gajd_cmd_bo_kvaddr is the BO base kernel VA
 * and gajd_cmd_offset is the byte offset of the command buffer within that
 * BO (also equal to gajd_cmd_va - mapping base VA).  Providers must validate
 * the command stream and all referenced VM addresses before touching the
 * engine; an invalid command must fail the job without partial execution.
 */
typedef struct gdi_accel_job_desc {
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
	uint64_t gajd_vm_mapping_id;
	uint64_t gajd_vm_va;
	uint64_t gajd_vm_length;
	uint32_t gajd_vm_prot;
	uint32_t gajd_reserved0;
	uint64_t gajd_reserved;
	uint64_t gajd_cmd_bo_id;
	uint64_t gajd_cmd_bo_size;
	void *gajd_cmd_bo_kvaddr;
	uint64_t gajd_cmd_mapping_id;
	uint64_t gajd_cmd_va;
	uint64_t gajd_cmd_length;
	uint64_t gajd_cmd_offset;
	uint32_t gajd_cmd_prot;
	uint32_t gajd_cmd_flags;
	uint64_t gajd_cmd_reserved;
} gdi_accel_job_desc_t;

/*
 * Optional accelerator provider callbacks.  gao_submit_job (preferred when
 * non-NULL) or gao_submit and gao_cancel are invoked by the core with the
 * core lock held: they must not sleep and must not call any gfx core entry
 * point.  Providers report completion later through gdi_accel_job_complete(),
 * which may be called from thread or high-level interrupt context.  Providers
 * without callbacks fall back to the core's controlled synthetic completion
 * source.
 *
 * Optional persistent VM callbacks (either all four are supplied or none)
 * are likewise invoked with the core lock held and must not sleep or call
 * core entry points.  gao_vm_bind carries GDI_VM_BIND_REPLACE when it must
 * atomically replace overlapping provider mappings; gao_vm_unbind removes
 * all provider mappings fully contained in the supplied range.  Core holds
 * the core VM and mapping BO references until these callbacks return.  On
 * provider withdrawal gao_vm_destroy is called for every remaining VM; later
 * core VM teardown must not call the withdrawn provider again.
 *
 * Optional gao_reset is invoked with the core lock held for role-scoped
 * accelerator reset and must not sleep or call core entry points.  It returns
 * 0 only after the provider has quiesced/reset its engine; nonzero keeps core
 * jobs and storage active so failed reset is never reported as quiescence.
 * Providers without gao_reset keep the core's controlled reset behavior.
 *
 * Optional gao_suspend and gao_resume (either both or none) are invoked with
 * the core lock held for role-scoped suspend/resume and must not sleep or
 * call core entry points.  gao_suspend returns 0 only after the provider has
 * quiesced the accelerator role; ENOTSUP means the requested shared-power
 * combination is unsupported and leaves the role ONLINE; any other nonzero
 * return marks the role WEDGED without releasing storage.  gao_resume
 * returns 0 only after the role can accept work again; nonzero wedges the
 * role.
 */
typedef struct gdi_accel_ops {
	uint32_t gao_size;
	uint32_t gao_version;
	int (*gao_submit)(void *gao_priv, uint64_t job_id, uint32_t engine,
	    uint32_t flags, uint64_t delay_ns);
	void (*gao_cancel)(void *gao_priv, uint64_t job_id);
	int (*gao_submit_job)(void *gao_priv,
	    const gdi_accel_job_desc_t *job);
	int (*gao_vm_create)(void *gao_priv, uint64_t vm_id,
	    uint64_t va_size);
	void (*gao_vm_destroy)(void *gao_priv, uint64_t vm_id);
	int (*gao_vm_bind)(void *gao_priv, uint64_t vm_id,
	    uint64_t mapping_id, uint64_t bo_id, uint64_t bo_size,
	    void *bo_kvaddr, uint64_t va, uint64_t length, uint32_t prot,
	    uint32_t flags);
	int (*gao_vm_unbind)(void *gao_priv, uint64_t vm_id,
	    uint64_t va, uint64_t length);
	int (*gao_reset)(void *gao_priv, uint32_t flags);
	int (*gao_suspend)(void *gao_priv, uint32_t flags);
	int (*gao_resume)(void *gao_priv, uint32_t flags);
} gdi_accel_ops_t;

typedef struct gdi_accel_provider {
	uint32_t gac_size;
	uint32_t gac_version;
	uint32_t gac_capabilities;
	uint32_t gac_flags;
	uint32_t gac_engine_count;
	const char *gac_name;
	const gdi_engine_desc_t *gac_engines;
	const gdi_accel_ops_t *gac_ops;
	void *gac_priv;
} gdi_accel_provider_t;

#ifdef _KERNEL
extern int gdi_accel_provider_register(const gdi_accel_provider_t *);
extern int gdi_accel_provider_unregister(const gdi_accel_provider_t *);
/*
 * Provider-certified job completion.  Late or duplicate completions after
 * reset, withdrawal or job teardown are safely ignored.  Returns 0 when the
 * completion was accepted or safely ignored, EINVAL on invalid arguments.
 */
extern int gdi_accel_job_complete(const gdi_accel_provider_t *,
    uint64_t, uint32_t);
extern int gdi_accel_provider_event(const gdi_accel_provider_t *,
    const gdi_provider_event_t *);
#endif

#endif /* _SYS_GDI_GDI_ACCEL_PROVIDER_H */
