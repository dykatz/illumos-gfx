/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/cmn_err.h>
#include <sys/gfx/gfx.h>
#include <sys/gfx/gfx_provider.h>
#include <sys/gfx/gfx_display_provider.h>
#include <sys/gfx/gfx_accel_provider.h>
#include <sys/gfx/gfx_memory_provider.h>
#include <sys/gfx/gfx_bo.h>

#define	VGFX_EXTRA_FAIL_ALLOC	0
#define	VGFX_EXTRA_FAIL_ATTACH	1
#define	VGFX_EXTRA_FAIL_MAP	2
#define	VGFX_EXTRA_IOMMU		3
#define	VGFX_EXTRA_COUNT		4

typedef struct vgfx_extra_domain {
	char ved_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	gfx_memory_domain_t ved_domain;
	boolean_t ved_registered;
} vgfx_extra_domain_t;

#define	VGFX_MAX_COMPLETIONS	GFX_JOB_MAX_GLOBAL

#define	VGFX_SLOT_FREE		0U
#define	VGFX_SLOT_PENDING	1U
#define	VGFX_SLOT_RUNNING	2U
#define	VGFX_SLOT_CANCELED	3U

typedef struct vgfx_completion {
	uint32_t vc_state;
	uint32_t vc_fail;
	uint64_t vc_job_id;
	timeout_id_t vc_timer;
	void *vc_statep;
} vgfx_completion_t;

typedef struct vgfx_state {
	dev_info_t *vs_dip;
	kmutex_t vs_lock;
	kcondvar_t vs_cv;
	gfx_accel_ops_t vs_ops;
	vgfx_completion_t vs_completions[VGFX_MAX_COMPLETIONS];
	char vs_name[GFX_PROVIDER_NAME_MAX];
	char vs_core_mem_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	char vs_display_mem_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	char vs_accel_mem_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	gfx_display_provider_t vs_display_provider;
	gfx_accel_provider_t vs_accel_provider;
	gfx_engine_desc_t vs_engine;
	gfx_memory_domain_t vs_core_memory;
	gfx_memory_domain_t vs_display_memory;
	gfx_memory_domain_t vs_accel_memory;
	vgfx_extra_domain_t vs_extra[VGFX_EXTRA_COUNT];
	boolean_t vs_display_registered;
	boolean_t vs_accel_registered;
	boolean_t vs_core_memory_registered;
	boolean_t vs_display_memory_registered;
	boolean_t vs_accel_memory_registered;
} vgfx_state_t;

static void *vgfx_state;

static int vgfx_attach(dev_info_t *, ddi_attach_cmd_t);
static int vgfx_detach(dev_info_t *, ddi_detach_cmd_t);

static struct dev_ops vgfx_ops = {
	DEVO_REV, 0, nulldev, nulldev, nulldev, vgfx_attach, vgfx_detach,
	nodev, NULL, NULL, NULL, ddi_quiesce_not_needed
};

static struct modldrv modldrv = {
	&mod_driverops, "synthetic gfx provider", &vgfx_ops
};

static struct modlinkage modlinkage = {
	MODREV_1, { &modldrv, NULL }
};

int
_init(void)
{
	int error;

	error = ddi_soft_state_init(&vgfx_state, sizeof (vgfx_state_t), 1);
	if (error != 0)
		return (error);
	error = mod_install(&modlinkage);
	if (error != 0)
		ddi_soft_state_fini(&vgfx_state);
	return (error);
}

int
_fini(void)
{
	int error = mod_remove(&modlinkage);

	if (error == 0)
		ddi_soft_state_fini(&vgfx_state);
	return (error);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}

static void
vgfx_job_timeout(void *arg)
{
	vgfx_completion_t *vc = arg;
	vgfx_state_t *st = vc->vc_statep;
	uint64_t job_id;
	uint32_t status;

	mutex_enter(&st->vs_lock);
	if (vc->vc_state != VGFX_SLOT_PENDING) {
		if (vc->vc_state == VGFX_SLOT_CANCELED) {
			vc->vc_state = VGFX_SLOT_FREE;
			vc->vc_timer = NULL;
			cv_broadcast(&st->vs_cv);
		}
		mutex_exit(&st->vs_lock);
		return;
	}
	vc->vc_state = VGFX_SLOT_RUNNING;
	vc->vc_timer = NULL;
	job_id = vc->vc_job_id;
	status = vc->vc_fail ? GFX_ACCEL_COMPLETE_ERROR :
	    GFX_ACCEL_COMPLETE_OK;
	mutex_exit(&st->vs_lock);

	(void) gfx_accel_job_complete(&st->vs_accel_provider, job_id, status);

	mutex_enter(&st->vs_lock);
	vc->vc_state = VGFX_SLOT_FREE;
	cv_broadcast(&st->vs_cv);
	mutex_exit(&st->vs_lock);
}

static int
vgfx_job_submit(void *arg, uint64_t job_id, uint32_t engine,
    uint32_t flags, uint64_t delay_ns)
{
	vgfx_state_t *st = arg;
	vgfx_completion_t *vc;
	uint32_t i;
	uint64_t us;
	clock_t ticks;

	(void) engine;
	mutex_enter(&st->vs_lock);
	vc = NULL;
	for (i = 0; i < VGFX_MAX_COMPLETIONS; i++) {
		if (st->vs_completions[i].vc_state == VGFX_SLOT_FREE) {
			vc = &st->vs_completions[i];
			break;
		}
	}
	if (vc == NULL) {
		mutex_exit(&st->vs_lock);
		return (ENOSPC);
	}
	vc->vc_state = VGFX_SLOT_PENDING;
	vc->vc_fail = (flags & GFX_JOB_FLAG_TEST_FAIL) != 0;
	vc->vc_job_id = job_id;
	vc->vc_timer = NULL;
	vc->vc_statep = st;
	if ((flags & GFX_JOB_FLAG_TEST_STUCK) == 0) {
		if ((flags & GFX_JOB_FLAG_TEST_DELAYED) != 0) {
			us = (delay_ns + 999ULL) / 1000ULL;
			if (us == 0)
				us = 1;
		} else {
			us = 1;
		}
		ticks = drv_usectohz((clock_t)us);
		if (ticks <= 0)
			ticks = 1;
		vc->vc_timer = timeout(vgfx_job_timeout, vc, ticks);
	}
	mutex_exit(&st->vs_lock);
	return (0);
}

static void
vgfx_job_cancel(void *arg, uint64_t job_id)
{
	vgfx_state_t *st = arg;
	vgfx_completion_t *vc;
	uint32_t i;

	mutex_enter(&st->vs_lock);
	for (i = 0; i < VGFX_MAX_COMPLETIONS; i++) {
		vc = &st->vs_completions[i];
		if (vc->vc_state == VGFX_SLOT_FREE ||
		    vc->vc_job_id != job_id)
			continue;
		if (vc->vc_state == VGFX_SLOT_PENDING) {
			vc->vc_state = VGFX_SLOT_CANCELED;
			if (vc->vc_timer == NULL ||
			    untimeout(vc->vc_timer) != -1) {
				vc->vc_state = VGFX_SLOT_FREE;
			}
			vc->vc_timer = NULL;
		}
		break;
	}
	mutex_exit(&st->vs_lock);
}

static void
vgfx_drain_completions(vgfx_state_t *st)
{
	vgfx_completion_t *vc;
	uint32_t i;

	mutex_enter(&st->vs_lock);
	for (i = 0; i < VGFX_MAX_COMPLETIONS; i++) {
		vc = &st->vs_completions[i];
		while (vc->vc_state != VGFX_SLOT_FREE) {
			if (vc->vc_state == VGFX_SLOT_PENDING) {
				vc->vc_state = VGFX_SLOT_CANCELED;
				if (vc->vc_timer == NULL ||
				    untimeout(vc->vc_timer) != -1) {
					vc->vc_state = VGFX_SLOT_FREE;
					vc->vc_timer = NULL;
					break;
				}
				vc->vc_timer = NULL;
			}
			cv_wait(&st->vs_cv, &st->vs_lock);
		}
	}
	mutex_exit(&st->vs_lock);
}

static void
vgfx_init_domain(gfx_memory_domain_t *domain, const char *name,
    uint32_t owner, uint32_t capabilities, uint32_t import_capabilities,
    uint64_t max_bytes, uint64_t max_address, uint64_t segment_limit,
    uint32_t iommu_capabilities, uint32_t iommu_requirements,
    uint32_t failure_flags)
{
	(void) memset(domain, 0, sizeof (*domain));
	domain->gmd_size = sizeof (*domain);
	domain->gmd_version = GFX_MEMORY_DOMAIN_VERSION;
	domain->gmd_owner = owner;
	domain->gmd_capabilities = capabilities;
	domain->gmd_name = name;
	domain->gmd_import_capabilities = import_capabilities;
	domain->gmd_max_bytes = max_bytes;
	domain->gmd_max_address = max_address;
	domain->gmd_segment_limit = segment_limit;
	domain->gmd_iommu_capabilities = iommu_capabilities;
	domain->gmd_iommu_requirements = iommu_requirements;
	domain->gmd_failure_flags = failure_flags;
}

static void
vgfx_init_descriptors(vgfx_state_t *st, int instance)
{
	vgfx_extra_domain_t *extra;

	if (instance == 0)
		(void) strlcpy(st->vs_name, "vgfx", sizeof (st->vs_name));
	else
		(void) snprintf(st->vs_name, sizeof (st->vs_name), "vgfx%u",
		    instance);
	(void) snprintf(st->vs_display_mem_name,
	    sizeof (st->vs_display_mem_name), "vgfx-display%u", instance);
	(void) snprintf(st->vs_accel_mem_name,
	    sizeof (st->vs_accel_mem_name), "vgfx-accel%u", instance);
	(void) snprintf(st->vs_core_mem_name,
	    sizeof (st->vs_core_mem_name), "vgfx-core%u", instance);

	st->vs_display_provider.gdp_size = sizeof (gfx_display_provider_t);
	st->vs_display_provider.gdp_version = GFX_DISPLAY_PROVIDER_VERSION;
	st->vs_display_provider.gdp_name = st->vs_name;
	st->vs_display_provider.gdp_capabilities = GFX_CAP_DISPLAY;

	(void) memset(&st->vs_engine, 0, sizeof (st->vs_engine));
	st->vs_engine.ged_size = sizeof (gfx_engine_desc_t);
	st->vs_engine.ged_version = GFX_ENGINE_DESC_VERSION;
	st->vs_engine.ged_id = 0;
	st->vs_engine.ged_capabilities = GFX_ENGINE_CAP_SOFTWARE_SCHED;
	st->vs_engine.ged_priorities = 4;
	st->vs_engine.ged_max_queue_depth = 16;
	st->vs_engine.ged_max_active = 1;
	(void) strlcpy(st->vs_engine.ged_name, "vgfx-engine0",
	    sizeof (st->vs_engine.ged_name));

	(void) memset(&st->vs_ops, 0, sizeof (st->vs_ops));
	st->vs_ops.gao_size = sizeof (gfx_accel_ops_t);
	st->vs_ops.gao_version = GFX_ACCEL_OPS_VERSION;
	st->vs_ops.gao_submit = vgfx_job_submit;
	st->vs_ops.gao_cancel = vgfx_job_cancel;

	st->vs_accel_provider.gac_size = sizeof (gfx_accel_provider_t);
	st->vs_accel_provider.gac_version = GFX_ACCEL_PROVIDER_VERSION;
	st->vs_accel_provider.gac_name = st->vs_name;
	st->vs_accel_provider.gac_capabilities = GFX_CAP_RENDER;
	st->vs_accel_provider.gac_engine_count = 1;
	st->vs_accel_provider.gac_engines = &st->vs_engine;
	st->vs_accel_provider.gac_ops = &st->vs_ops;
	st->vs_accel_provider.gac_priv = st;

	vgfx_init_domain(&st->vs_core_memory, st->vs_core_mem_name,
	    GFX_MEMORY_OWNER_CORE,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_CPU_MAPPABLE |
	    GFX_MEMORY_CAP_COHERENT,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_DISPLAY_LOCAL |
	    GFX_MEMORY_CAP_DEVICE_LOCAL,
	    GFX_BO_MAX_BYTES, GFX_BO_MAX_BYTES, GFX_BO_MAX_BYTES,
	    GFX_MEMORY_IOMMU_IDENTITY | GFX_MEMORY_IOMMU_SHARED |
	    GFX_MEMORY_IOMMU_COHERENT, GFX_MEMORY_IOMMU_NONE,
	    GFX_MEMORY_FAIL_NONE);

	vgfx_init_domain(&st->vs_display_memory, st->vs_display_mem_name,
	    GFX_MEMORY_OWNER_DISPLAY,
	    GFX_MEMORY_CAP_DISPLAY_LOCAL | GFX_MEMORY_CAP_CPU_MAPPABLE,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_DISPLAY_LOCAL,
	    GFX_BO_MAX_BYTES, 16ULL * 1024ULL * 1024ULL, PAGESIZE,
	    GFX_MEMORY_IOMMU_SHARED, GFX_MEMORY_IOMMU_COHERENT,
	    GFX_MEMORY_FAIL_NONE);

	vgfx_init_domain(&st->vs_accel_memory, st->vs_accel_mem_name,
	    GFX_MEMORY_OWNER_ACCEL,
	    GFX_MEMORY_CAP_DEVICE_LOCAL | GFX_MEMORY_CAP_CPU_MAPPABLE,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_DEVICE_LOCAL,
	    GFX_BO_MAX_BYTES, 64ULL * 1024ULL * 1024ULL, 2 * PAGESIZE,
	    GFX_MEMORY_IOMMU_IDENTITY | GFX_MEMORY_IOMMU_SHARED,
	    GFX_MEMORY_IOMMU_IDENTITY, GFX_MEMORY_FAIL_NONE);

	extra = &st->vs_extra[VGFX_EXTRA_FAIL_ALLOC];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "vgfx-fail-alloc%u", instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name,
	    GFX_MEMORY_OWNER_CORE,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_CPU_MAPPABLE |
	    GFX_MEMORY_CAP_COHERENT,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_DISPLAY_LOCAL |
	    GFX_MEMORY_CAP_DEVICE_LOCAL,
	    GFX_BO_MAX_BYTES, GFX_BO_MAX_BYTES, GFX_BO_MAX_BYTES,
	    GFX_MEMORY_IOMMU_IDENTITY | GFX_MEMORY_IOMMU_SHARED |
	    GFX_MEMORY_IOMMU_COHERENT, GFX_MEMORY_IOMMU_NONE,
	    GFX_MEMORY_FAIL_ALLOC);

	extra = &st->vs_extra[VGFX_EXTRA_FAIL_ATTACH];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "vgfx-fail-attach%u", instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name,
	    GFX_MEMORY_OWNER_DISPLAY,
	    GFX_MEMORY_CAP_DISPLAY_LOCAL | GFX_MEMORY_CAP_CPU_MAPPABLE,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_DISPLAY_LOCAL |
	    GFX_MEMORY_CAP_DEVICE_LOCAL,
	    GFX_BO_MAX_BYTES, 16ULL * 1024ULL * 1024ULL, PAGESIZE,
	    GFX_MEMORY_IOMMU_SHARED, GFX_MEMORY_IOMMU_COHERENT,
	    GFX_MEMORY_FAIL_ATTACH);

	extra = &st->vs_extra[VGFX_EXTRA_FAIL_MAP];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "vgfx-fail-map%u", instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name,
	    GFX_MEMORY_OWNER_CORE,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_CPU_MAPPABLE |
	    GFX_MEMORY_CAP_COHERENT,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_DISPLAY_LOCAL |
	    GFX_MEMORY_CAP_DEVICE_LOCAL,
	    GFX_BO_MAX_BYTES, GFX_BO_MAX_BYTES, GFX_BO_MAX_BYTES,
	    GFX_MEMORY_IOMMU_IDENTITY | GFX_MEMORY_IOMMU_SHARED |
	    GFX_MEMORY_IOMMU_COHERENT, GFX_MEMORY_IOMMU_NONE,
	    GFX_MEMORY_FAIL_MAP);

	extra = &st->vs_extra[VGFX_EXTRA_IOMMU];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "vgfx-iommu%u", instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name,
	    GFX_MEMORY_OWNER_ACCEL,
	    GFX_MEMORY_CAP_DEVICE_LOCAL | GFX_MEMORY_CAP_CPU_MAPPABLE,
	    GFX_MEMORY_CAP_SYSTEM | GFX_MEMORY_CAP_DISPLAY_LOCAL |
	    GFX_MEMORY_CAP_DEVICE_LOCAL,
	    GFX_BO_MAX_BYTES, 64ULL * 1024ULL * 1024ULL, 2 * PAGESIZE,
	    GFX_MEMORY_IOMMU_IDENTITY | GFX_MEMORY_IOMMU_SHARED,
	    GFX_MEMORY_IOMMU_IDENTITY, GFX_MEMORY_FAIL_NONE);
}

static int
vgfx_register_domain(gfx_memory_domain_t *domain, boolean_t *registered)
{
	if (gfx_memory_domain_register(domain) != 0)
		return (-1);
	*registered = B_TRUE;
	return (0);
}

static void
vgfx_cleanup_state(vgfx_state_t *st)
{
	int i;

	if (st->vs_accel_registered) {
		(void) gfx_accel_provider_unregister(&st->vs_accel_provider);
		st->vs_accel_registered = B_FALSE;
	}
	if (st->vs_display_registered) {
		(void) gfx_display_provider_unregister(
		    &st->vs_display_provider);
		st->vs_display_registered = B_FALSE;
	}
	for (i = 0; i < VGFX_EXTRA_COUNT; i++) {
		if (st->vs_extra[i].ved_registered) {
			(void) gfx_memory_domain_unregister(
			    &st->vs_extra[i].ved_domain);
			st->vs_extra[i].ved_registered = B_FALSE;
		}
	}
	if (st->vs_accel_memory_registered) {
		(void) gfx_memory_domain_unregister(&st->vs_accel_memory);
		st->vs_accel_memory_registered = B_FALSE;
	}
	if (st->vs_display_memory_registered) {
		(void) gfx_memory_domain_unregister(&st->vs_display_memory);
		st->vs_display_memory_registered = B_FALSE;
	}
	if (st->vs_core_memory_registered) {
		(void) gfx_memory_domain_unregister(&st->vs_core_memory);
		st->vs_core_memory_registered = B_FALSE;
	}
}

static int
vgfx_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	vgfx_state_t *st;
	int instance;
	int roles;

	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);

	instance = ddi_get_instance(dip);
	if (ddi_soft_state_zalloc(vgfx_state, instance) != DDI_SUCCESS)
		return (DDI_FAILURE);
	st = ddi_get_soft_state(vgfx_state, instance);
	if (st == NULL) {
		ddi_soft_state_free(vgfx_state, instance);
		return (DDI_FAILURE);
	}
	st->vs_dip = dip;
	mutex_init(&st->vs_lock, NULL, MUTEX_DRIVER, NULL);
	cv_init(&st->vs_cv, NULL, CV_DEFAULT, NULL);
	(void) memset(st->vs_completions, 0, sizeof (st->vs_completions));
	vgfx_init_descriptors(st, instance);

	if (vgfx_register_domain(&st->vs_core_memory,
	    &st->vs_core_memory_registered) != 0 ||
	    vgfx_register_domain(
	    &st->vs_extra[VGFX_EXTRA_FAIL_ALLOC].ved_domain,
	    &st->vs_extra[VGFX_EXTRA_FAIL_ALLOC].ved_registered) != 0 ||
	    vgfx_register_domain(
	    &st->vs_extra[VGFX_EXTRA_FAIL_MAP].ved_domain,
	    &st->vs_extra[VGFX_EXTRA_FAIL_MAP].ved_registered) != 0)
		goto fail;

	roles = ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "roles", GFX_CAP_DISPLAY | GFX_CAP_RENDER);
	if (roles == 0 || (roles & ~GFX_CAP_ALL) != 0)
		goto fail;

	if ((roles & GFX_CAP_DISPLAY) != 0) {
		if (vgfx_register_domain(&st->vs_display_memory,
		    &st->vs_display_memory_registered) != 0 ||
		    vgfx_register_domain(
		    &st->vs_extra[VGFX_EXTRA_FAIL_ATTACH].ved_domain,
		    &st->vs_extra[VGFX_EXTRA_FAIL_ATTACH].ved_registered) != 0)
			goto fail;
		if (gfx_display_provider_register(
		    &st->vs_display_provider) != 0)
			goto fail;
		st->vs_display_registered = B_TRUE;
	}

	if ((roles & GFX_CAP_RENDER) != 0) {
		if (vgfx_register_domain(&st->vs_accel_memory,
		    &st->vs_accel_memory_registered) != 0 ||
		    vgfx_register_domain(
		    &st->vs_extra[VGFX_EXTRA_IOMMU].ved_domain,
		    &st->vs_extra[VGFX_EXTRA_IOMMU].ved_registered) != 0)
			goto fail;
		if (gfx_accel_provider_register(
		    &st->vs_accel_provider) != 0)
			goto fail;
		st->vs_accel_registered = B_TRUE;
	}

	return (DDI_SUCCESS);

fail:
	vgfx_cleanup_state(st);
	vgfx_drain_completions(st);
	cv_destroy(&st->vs_cv);
	mutex_destroy(&st->vs_lock);
	ddi_soft_state_free(vgfx_state, instance);
	return (DDI_FAILURE);
}

static int
vgfx_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	vgfx_state_t *st;
	int instance;

	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);

	instance = ddi_get_instance(dip);
	st = ddi_get_soft_state(vgfx_state, instance);
	if (st == NULL)
		return (DDI_FAILURE);

	vgfx_cleanup_state(st);
	vgfx_drain_completions(st);
	cv_destroy(&st->vs_cv);
	mutex_destroy(&st->vs_lock);
	ddi_soft_state_free(vgfx_state, instance);
	return (DDI_SUCCESS);
}
