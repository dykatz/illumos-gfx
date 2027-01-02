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
#include <sys/gdi/gdi.h>
#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_display.h>
#include <sys/gdi/gdi_display_provider.h>
#include <sys/gdi/gdi_accel_provider.h>
#include <sys/gdi/gdi_memory_provider.h>
#include <sys/gdi/gdi_bo.h>

#ifndef VGFX_PROVIDER_PREFIX
#define	VGFX_PROVIDER_PREFIX	"vgfx"
#endif

#ifndef VGFX_ROLE_MASK
#define	VGFX_ROLE_MASK		GDI_CAP_ALL
#endif

#ifndef VGFX_DESCRIPTION
#define	VGFX_DESCRIPTION	"synthetic gfx provider"
#endif

#define	VGFX_EXTRA_FAIL_ALLOC	0
#define	VGFX_EXTRA_FAIL_ATTACH	1
#define	VGFX_EXTRA_FAIL_MAP	2
#define	VGFX_EXTRA_IOMMU		3
#define	VGFX_EXTRA_COUNT		4

typedef struct vgfx_extra_domain {
	char ved_name[GDI_MEMORY_DOMAIN_NAME_MAX];
	gdi_memory_domain_t ved_domain;
	boolean_t ved_registered;
} vgfx_extra_domain_t;

#define	VGFX_MAX_COMPLETIONS	GDI_JOB_MAX_GLOBAL
#define	VGFX_ENGINE_COUNT	4U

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

#define	VGFX_MAX_DCOMPLETIONS	GDI_DISPLAY_MAX_COMMITS_GLOBAL

typedef struct vgfx_dcompletion {
	uint32_t vdc_state;
	uint32_t vdc_fail;
	uint64_t vdc_commit_id;
	timeout_id_t vdc_timer;
	void *vdc_statep;
} vgfx_dcompletion_t;

typedef struct vgfx_state {
	dev_info_t *vs_dip;
	kmutex_t vs_lock;
	kcondvar_t vs_cv;
	gdi_accel_ops_t vs_ops;
	vgfx_completion_t vs_completions[VGFX_MAX_COMPLETIONS];
	gdi_display_ops_t vs_display_ops;
	vgfx_dcompletion_t vs_dcompletions[VGFX_MAX_DCOMPLETIONS];
	gdi_display_connector_desc_t
	    vs_connectors[GDI_DISPLAY_MAX_CONNECTORS];
	gdi_display_encoder_desc_t
	    vs_encoders[GDI_DISPLAY_MAX_ENCODERS];
	gdi_display_head_desc_t vs_heads[GDI_DISPLAY_MAX_HEADS];
	gdi_display_plane_desc_t vs_planes[GDI_DISPLAY_MAX_PLANES];
	char vs_name[GDI_PROVIDER_NAME_MAX];
	char vs_core_mem_name[GDI_MEMORY_DOMAIN_NAME_MAX];
	char vs_display_mem_name[GDI_MEMORY_DOMAIN_NAME_MAX];
	char vs_accel_mem_name[GDI_MEMORY_DOMAIN_NAME_MAX];
	gdi_display_provider_t vs_display_provider;
	gdi_accel_provider_t vs_accel_provider;
	gdi_engine_desc_t vs_engines[VGFX_ENGINE_COUNT];
	gdi_memory_domain_t vs_core_memory;
	gdi_memory_domain_t vs_display_memory;
	gdi_memory_domain_t vs_accel_memory;
	vgfx_extra_domain_t vs_extra[VGFX_EXTRA_COUNT];
	boolean_t vs_display_registered;
	boolean_t vs_accel_registered;
	boolean_t vs_display_suspended;
	boolean_t vs_accel_suspended;
	boolean_t vs_core_memory_registered;
	boolean_t vs_display_memory_registered;
	boolean_t vs_accel_memory_registered;
	boolean_t vs_audio_enabled;
	gdi_audio_config_t vs_audio_config;
	uint32_t vs_audio_enable_count;
	uint32_t vs_audio_disable_count;
	uint64_t vs_audio_test_endpoint;
	char vs_audio_test_name[GDI_AUDIO_CONSUMER_NAME_MAX];
} vgfx_state_t;

static void *vgfx_state;

static int vgfx_attach(dev_info_t *, ddi_attach_cmd_t);
static int vgfx_detach(dev_info_t *, ddi_detach_cmd_t);

static struct dev_ops vgfx_ops = {
	DEVO_REV, 0, nulldev, nulldev, nulldev, vgfx_attach, vgfx_detach,
	nodev, NULL, NULL, NULL, ddi_quiesce_not_needed
};

static struct modldrv modldrv = {
	&mod_driverops, VGFX_DESCRIPTION, &vgfx_ops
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
	status = vc->vc_fail ? GDI_ACCEL_COMPLETE_ERROR :
	    GDI_ACCEL_COMPLETE_OK;
	mutex_exit(&st->vs_lock);

	(void) gdi_accel_job_complete(&st->vs_accel_provider, job_id, status);

	mutex_enter(&st->vs_lock);
	vc->vc_state = VGFX_SLOT_FREE;
	cv_broadcast(&st->vs_cv);
	mutex_exit(&st->vs_lock);
}

static int vgfx_job_submit(void *, uint64_t, uint32_t, uint32_t, uint64_t);

static int
vgfx_job_submit_job(void *arg, const gdi_accel_job_desc_t *desc)
{
	if (desc == NULL || desc->gajd_size != sizeof (*desc) ||
	    desc->gajd_version != GDI_ACCEL_JOB_DESC_VERSION ||
	    desc->gajd_reserved != 0 || desc->gajd_reserved0 != 0 ||
	    desc->gajd_cmd_reserved != 0)
		return (EINVAL);
	if ((desc->gajd_flags & GDI_JOB_FLAG_COMMAND) != 0) {
		if ((desc->gajd_flags & GDI_JOB_FLAG_TEST_MASK) != 0 ||
		    desc->gajd_vm_id == 0 ||
		    desc->gajd_cmd_mapping_id == 0 ||
		    desc->gajd_cmd_bo_id == 0 ||
		    desc->gajd_cmd_bo_size == 0 ||
		    desc->gajd_cmd_bo_kvaddr == NULL ||
		    desc->gajd_cmd_length == 0 ||
		    desc->gajd_cmd_length > GDI_COMMAND_MAX_LENGTH ||
		    (desc->gajd_cmd_length &
		    (GDI_COMMAND_ALIGNMENT - 1)) != 0 ||
		    (desc->gajd_cmd_offset &
		    (GDI_COMMAND_ALIGNMENT - 1)) != 0 ||
		    desc->gajd_cmd_offset > desc->gajd_cmd_bo_size ||
		    desc->gajd_cmd_length >
		    desc->gajd_cmd_bo_size - desc->gajd_cmd_offset ||
		    desc->gajd_cmd_flags != 0 ||
		    (desc->gajd_cmd_prot & GDI_VM_PROT_READ) == 0)
			return (EINVAL);
		/*
		 * Controlled negative-command hook for synthetic tests.  The
		 * first command word 0xffffffff is rejected before completion.
		 */
		if (*(const uint32_t *)((const uint8_t *)
		    desc->gajd_cmd_bo_kvaddr + desc->gajd_cmd_offset) ==
		    0xffffffffU)
			return (EIO);
	}
	return (vgfx_job_submit(arg, desc->gajd_job_id, desc->gajd_engine,
	    desc->gajd_flags, desc->gajd_delay_ns));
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
	if ((flags & GDI_JOB_FLAG_TEST_SUBMIT_FAIL) != 0)
		return (EIO);
	mutex_enter(&st->vs_lock);
	if (st->vs_accel_suspended) {
		mutex_exit(&st->vs_lock);
		return (EIO);
	}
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
	vc->vc_fail = (flags & (GDI_JOB_FLAG_TEST_FAIL |
	    GDI_JOB_FLAG_TEST_FAULT)) != 0;
	vc->vc_job_id = job_id;
	vc->vc_timer = NULL;
	vc->vc_statep = st;
	if ((flags & GDI_JOB_FLAG_TEST_STUCK) == 0) {
		if ((flags & GDI_JOB_FLAG_TEST_DELAYED) != 0) {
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
vgfx_display_timeout(void *arg)
{
	vgfx_dcompletion_t *vdc = arg;
	vgfx_state_t *st = vdc->vdc_statep;
	uint64_t commit_id;
	uint32_t status;

	mutex_enter(&st->vs_lock);
	if (vdc->vdc_state != VGFX_SLOT_PENDING) {
		if (vdc->vdc_state == VGFX_SLOT_CANCELED) {
			vdc->vdc_state = VGFX_SLOT_FREE;
			vdc->vdc_timer = NULL;
			cv_broadcast(&st->vs_cv);
		}
		mutex_exit(&st->vs_lock);
		return;
	}
	vdc->vdc_state = VGFX_SLOT_RUNNING;
	vdc->vdc_timer = NULL;
	commit_id = vdc->vdc_commit_id;
	status = vdc->vdc_fail ? GDI_DISPLAY_COMPLETE_ERROR :
	    GDI_DISPLAY_COMPLETE_OK;
	mutex_exit(&st->vs_lock);

	(void) gdi_display_commit_complete(&st->vs_display_provider,
	    commit_id, status);

	mutex_enter(&st->vs_lock);
	vdc->vdc_state = VGFX_SLOT_FREE;
	cv_broadcast(&st->vs_cv);
	mutex_exit(&st->vs_lock);
}

static int
vgfx_display_schedule(vgfx_state_t *st, uint64_t commit_id, uint32_t flags,
    uint64_t delay_ns)
{
	vgfx_dcompletion_t *vdc;
	uint32_t i;
	uint64_t us;
	clock_t ticks;

	mutex_enter(&st->vs_lock);
	if (st->vs_display_suspended) {
		mutex_exit(&st->vs_lock);
		return (EIO);
	}
	vdc = NULL;
	for (i = 0; i < VGFX_MAX_DCOMPLETIONS; i++) {
		if (st->vs_dcompletions[i].vdc_state == VGFX_SLOT_FREE) {
			vdc = &st->vs_dcompletions[i];
			break;
		}
	}
	if (vdc == NULL) {
		mutex_exit(&st->vs_lock);
		return (ENOSPC);
	}
	vdc->vdc_state = VGFX_SLOT_PENDING;
	vdc->vdc_fail = (flags & GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL) != 0;
	vdc->vdc_commit_id = commit_id;
	vdc->vdc_timer = NULL;
	vdc->vdc_statep = st;
	if ((flags & GDI_DISPLAY_COMMIT_FLAG_TEST_STUCK) == 0) {
		if ((flags & GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED) != 0) {
			us = (delay_ns + 999ULL) / 1000ULL;
			if (us == 0)
				us = 1;
		} else {
			us = 1;
		}
		ticks = drv_usectohz((clock_t)us);
		if (ticks <= 0)
			ticks = 1;
		vdc->vdc_timer = timeout(vgfx_display_timeout, vdc, ticks);
	}
	mutex_exit(&st->vs_lock);
	return (0);
}

static int
vgfx_display_validate(void *arg, const gdi_display_state_t *state)
{
	vgfx_state_t *st = arg;
	uint32_t i;
	uint32_t j;

	if (st == NULL || st->vs_display_suspended)
		return (EIO);
	if (state == NULL || state->gds_head_count == 0 ||
	    state->gds_head_count > GDI_DISPLAY_MAX_HEADS ||
	    state->gds_plane_count == 0 ||
	    state->gds_plane_count > GDI_DISPLAY_MAX_PLANES)
		return (EINVAL);
	for (i = 0; i < state->gds_plane_count; i++) {
		if (state->gds_planes[i].gdsp_bo_id == 0)
			return (EINVAL);
		for (j = 0; j < state->gds_head_count; j++) {
			if (state->gds_heads[j].gdhs_head_id ==
			    state->gds_planes[i].gdsp_head_id)
				break;
		}
		if (j == state->gds_head_count)
			return (EINVAL);
	}
	return (0);
}

static int
vgfx_display_commit(void *arg, uint64_t commit_id,
    const gdi_display_state_t *state, uint32_t flags, uint64_t delay_ns)
{
	vgfx_state_t *st = arg;

	(void) state;
	return (vgfx_display_schedule(st, commit_id, flags, delay_ns));
}

static int
vgfx_display_get_modes(void *arg, uint32_t connector_id,
    gdi_display_mode_desc_t *modes, uint32_t max_modes, uint32_t *countp)
{
	vgfx_state_t *st = arg;
	gdi_display_mode_desc_t desc[3];
	uint32_t total = 3;
	uint32_t i;
	uint32_t n;

	if (st == NULL || countp == NULL)
		return (EINVAL);
	if (connector_id >= 2)
		return (ENOENT);
	(void) memset(desc, 0, sizeof (desc));
	for (i = 0; i < total; i++) {
		gdi_display_mode_desc_t *m = &desc[i];

		m->gdmd_id = i;
		m->gdmd_connector_id = connector_id;
		m->gdmd_bpc = 8;
		m->gdmd_color_space = GDI_COLOR_SPACE_RGB;
		m->gdmd_colorimetry = GDI_COLORIMETRY_BT709;
		m->gdmd_refresh_hz = 60;
		if (i == 0) {
			m->gdmd_flags = GDI_DISPLAY_MODE_FLAG_PREFERRED |
			    GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE |
			    GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE |
			    GDI_DISPLAY_MODE_FLAG_CEA;
			m->gdmd_width = 1920;
			m->gdmd_height = 1080;
			m->gdmd_pixel_clock_khz = 148500;
			m->gdmd_htotal = 2200;
			m->gdmd_hblank = 280;
			m->gdmd_hsync_start = 2008;
			m->gdmd_hsync_end = 2052;
			m->gdmd_vtotal = 1125;
			m->gdmd_vblank = 45;
			m->gdmd_vsync_start = 1084;
			m->gdmd_vsync_end = 1088;
			m->gdmd_vic = 16;
		} else if (i == 1) {
			m->gdmd_flags =
			    GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE |
			    GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE |
			    GDI_DISPLAY_MODE_FLAG_CEA;
			m->gdmd_width = 1366;
			m->gdmd_height = 768;
			m->gdmd_pixel_clock_khz = 85500;
			m->gdmd_htotal = 1792;
			m->gdmd_hblank = 426;
			m->gdmd_hsync_start = 1436;
			m->gdmd_hsync_end = 1579;
			m->gdmd_vtotal = 798;
			m->gdmd_vblank = 30;
			m->gdmd_vsync_start = 771;
			m->gdmd_vsync_end = 774;
			m->gdmd_vic = 0x51;
		} else {
			m->gdmd_flags = GDI_DISPLAY_MODE_FLAG_CEA |
			    GDI_DISPLAY_MODE_FLAG_YCBCR420 |
			    GDI_DISPLAY_MODE_FLAG_HDR_STATIC |
			    GDI_DISPLAY_MODE_FLAG_VRR;
			m->gdmd_width = 1920;
			m->gdmd_height = 1080;
			m->gdmd_refresh_hz = 120;
			m->gdmd_pixel_clock_khz = 297000;
			m->gdmd_htotal = 2200;
			m->gdmd_hblank = 280;
			m->gdmd_hsync_start = 2008;
			m->gdmd_hsync_end = 2052;
			m->gdmd_vtotal = 1125;
			m->gdmd_vblank = 45;
			m->gdmd_vsync_start = 1084;
			m->gdmd_vsync_end = 1088;
			m->gdmd_vic = 16;
			m->gdmd_bpc = 10;
			m->gdmd_color_space = GDI_COLOR_SPACE_YCBCR420;
			m->gdmd_colorimetry = GDI_COLORIMETRY_BT2020;
			m->gdmd_vrr_min_hz = 48;
			m->gdmd_vrr_max_hz = 120;
		}
	}
	if (modes == NULL || max_modes == 0) {
		*countp = total;
		return (0);
	}
	n = total;
	if (n > max_modes)
		n = max_modes;
	(void) memcpy(modes, desc, n * sizeof (*modes));
	*countp = n;
	return (0);
}

static void
vgfx_display_cancel(void *arg, uint64_t commit_id)
{
	vgfx_state_t *st = arg;
	vgfx_dcompletion_t *vdc;
	uint32_t i;

	mutex_enter(&st->vs_lock);
	for (i = 0; i < VGFX_MAX_DCOMPLETIONS; i++) {
		vdc = &st->vs_dcompletions[i];
		if (vdc->vdc_state == VGFX_SLOT_FREE ||
		    vdc->vdc_commit_id != commit_id)
			continue;
		if (vdc->vdc_state == VGFX_SLOT_PENDING) {
			vdc->vdc_state = VGFX_SLOT_CANCELED;
			if (vdc->vdc_timer == NULL ||
			    untimeout(vdc->vdc_timer) != -1) {
				vdc->vdc_state = VGFX_SLOT_FREE;
			}
			vdc->vdc_timer = NULL;
		}
		break;
	}
	mutex_exit(&st->vs_lock);
}

static void
vgfx_drain_dcompletions(vgfx_state_t *st)
{
	vgfx_dcompletion_t *vdc;
	uint32_t i;

	mutex_enter(&st->vs_lock);
	for (i = 0; i < VGFX_MAX_DCOMPLETIONS; i++) {
		vdc = &st->vs_dcompletions[i];
		while (vdc->vdc_state != VGFX_SLOT_FREE) {
			if (vdc->vdc_state == VGFX_SLOT_PENDING) {
				vdc->vdc_state = VGFX_SLOT_CANCELED;
				if (vdc->vdc_timer == NULL ||
				    untimeout(vdc->vdc_timer) != -1) {
					vdc->vdc_state = VGFX_SLOT_FREE;
					vdc->vdc_timer = NULL;
					break;
				}
				vdc->vdc_timer = NULL;
			}
			cv_wait(&st->vs_cv, &st->vs_lock);
		}
	}
	mutex_exit(&st->vs_lock);
}

static int
vgfx_display_disable_scanout(void *arg)
{
	(void) arg;
	return (0);
}

static int
vgfx_display_set_power(void *arg, uint32_t on)
{
	vgfx_state_t *st = arg;

	(void) on;
	if (st == NULL)
		return (EINVAL);
	if (st->vs_display_suspended)
		return (EIO);
	return (0);
}

static int
vgfx_display_reset(void *arg)
{
	vgfx_state_t *st = arg;

	if (st == NULL)
		return (EINVAL);
	if (st->vs_display_suspended)
		return (EIO);
	return (0);
}

static int
vgfx_display_suspend(void *arg, uint32_t flags)
{
	vgfx_state_t *st = arg;

	if (st == NULL)
		return (EINVAL);
	if ((flags & ~GDI_ROLE_POWER_FLAGS_MASK) != 0)
		return (EINVAL);
	mutex_enter(&st->vs_lock);
	st->vs_display_suspended = B_TRUE;
	mutex_exit(&st->vs_lock);
	return (0);
}

static int
vgfx_display_resume(void *arg, uint32_t flags)
{
	vgfx_state_t *st = arg;

	if (st == NULL)
		return (EINVAL);
	if ((flags & ~GDI_ROLE_POWER_FLAGS_MASK) != 0)
		return (EINVAL);
	mutex_enter(&st->vs_lock);
	st->vs_display_suspended = B_FALSE;
	mutex_exit(&st->vs_lock);
	return (0);
}

static int
vgfx_accel_suspend(void *arg, uint32_t flags)
{
	vgfx_state_t *st = arg;

	if (st == NULL)
		return (EINVAL);
	if ((flags & ~GDI_ROLE_POWER_FLAGS_MASK) != 0)
		return (EINVAL);
	mutex_enter(&st->vs_lock);
	st->vs_accel_suspended = B_TRUE;
	mutex_exit(&st->vs_lock);
	return (0);
}

static int
vgfx_accel_resume(void *arg, uint32_t flags)
{
	vgfx_state_t *st = arg;

	if (st == NULL)
		return (EINVAL);
	if ((flags & ~GDI_ROLE_POWER_FLAGS_MASK) != 0)
		return (EINVAL);
	mutex_enter(&st->vs_lock);
	st->vs_accel_suspended = B_FALSE;
	mutex_exit(&st->vs_lock);
	return (0);
}

static const uint8_t vgfx_display_audio_eld[] = {
	0x10, 0x00, 0x05, 0x00,		/* ELD header, baseline len 5 */
	0x60, 0x10, 0x00, 0x01,		/* CEA rev 3, 1 SAD, HDMI, FL/FR */
	0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00,
	0x4c, 0x2d, 0x01, 0x00,		/* manufacturer/product bytes */
	0x09, 0x07, 0x01, 0x00		/* LPCM 2ch, 32/44.1/48k, 16-bit */
};

static int
vgfx_display_get_audio(void *arg, uint32_t connector_id,
    gdi_display_audio_desc_t *desc)
{
	vgfx_state_t *st = arg;

	if (st == NULL || desc == NULL)
		return (EINVAL);
	if (connector_id != 0)
		return (ENOENT);
	desc->gdad_flags = GDI_DISPLAY_AUDIO_FLAG_PRESENT |
	    GDI_DISPLAY_AUDIO_FLAG_ELD_VALID;
	desc->gdad_eld_size = sizeof (vgfx_display_audio_eld);
	desc->gdad_sad_count = 1;
	desc->gdad_speaker_mask = 0x01;
	desc->gdad_max_channels = 2;
	desc->gdad_sample_rates = GDI_DISPLAY_AUDIO_RATE_32K |
	    GDI_DISPLAY_AUDIO_RATE_44K1 | GDI_DISPLAY_AUDIO_RATE_48K;
	desc->gdad_formats = GDI_DISPLAY_AUDIO_FORMAT_LPCM;
	desc->gdad_reserved0 = 0;
	(void) memcpy(desc->gdad_eld, vgfx_display_audio_eld,
	    sizeof (vgfx_display_audio_eld));
	return (0);
}

static int
vgfx_display_audio_enable(void *arg, uint32_t connector_id,
    const gdi_audio_config_t *config)
{
	vgfx_state_t *st = arg;

	if (st == NULL || config == NULL)
		return (EINVAL);
	if (st->vs_display_suspended)
		return (EIO);
	if (connector_id != 0)
		return (ENOENT);
	if ((config->gac_flags & GDI_AUDIO_CONFIG_FLAG_TEST_FAIL_ENABLE) != 0)
		return (EIO);
	mutex_enter(&st->vs_lock);
	if (st->vs_audio_enabled) {
		mutex_exit(&st->vs_lock);
		return (EBUSY);
	}
	st->vs_audio_enabled = B_TRUE;
	st->vs_audio_config = *config;
	st->vs_audio_enable_count++;
	mutex_exit(&st->vs_lock);
	return (0);
}

static int
vgfx_display_audio_disable(void *arg, uint32_t connector_id, uint32_t flags)
{
	vgfx_state_t *st = arg;

	if (st == NULL)
		return (EINVAL);
	if (st->vs_display_suspended)
		return (EIO);
	if (connector_id != 0)
		return (ENOENT);
	if ((flags & GDI_AUDIO_DISABLE_FLAG_TEST_FAIL) != 0)
		return (EIO);
	mutex_enter(&st->vs_lock);
	st->vs_audio_enabled = B_FALSE;
	(void) memset(&st->vs_audio_config, 0,
	    sizeof (st->vs_audio_config));
	st->vs_audio_disable_count++;
	mutex_exit(&st->vs_lock);
	return (0);
}

static void
vgfx_audio_test_add(void *priv, const gdi_audio_endpoint_t *ep)
{
	vgfx_state_t *st = priv;

	if (ep == NULL || st == NULL ||
	    strcmp(ep->gae_provider, st->vs_name) != 0 ||
	    ep->gae_connector_id != 0)
		return;
	if (st->vs_audio_test_endpoint == 0)
		st->vs_audio_test_endpoint = ep->gae_id;
}

static void
vgfx_audio_test_update(void *priv, const gdi_audio_endpoint_t *ep)
{
	(void) priv;
	(void) ep;
}

static void
vgfx_audio_test_remove(void *priv, const gdi_audio_endpoint_t *ep)
{
	vgfx_state_t *st = priv;

	if (ep == NULL || st == NULL)
		return;
	if (st->vs_audio_test_endpoint == ep->gae_id)
		st->vs_audio_test_endpoint = 0;
}

static int
vgfx_audio_self_test(vgfx_state_t *st)
{
	gdi_audio_consumer_ops_t ops;
	gdi_audio_consumer_t consumer;
	gdi_audio_config_t cfg;
	uint64_t id;
	int error;
	boolean_t registered = B_FALSE;
	boolean_t bound = B_FALSE;
	boolean_t enabled = B_FALSE;

	(void) memset(&ops, 0, sizeof (ops));
	ops.gaco_size = sizeof (ops);
	ops.gaco_version = GDI_AUDIO_CONSUMER_OPS_VERSION;
	ops.gaco_endpoint_add = vgfx_audio_test_add;
	ops.gaco_endpoint_update = vgfx_audio_test_update;
	ops.gaco_endpoint_remove = vgfx_audio_test_remove;

	(void) snprintf(st->vs_audio_test_name, sizeof (st->vs_audio_test_name),
	    "%s-audio-test", st->vs_name);
	(void) memset(&consumer, 0, sizeof (consumer));
	consumer.gac_size = sizeof (consumer);
	consumer.gac_version = GDI_AUDIO_CONSUMER_VERSION;
	consumer.gac_name = st->vs_audio_test_name;
	consumer.gac_ops = &ops;
	consumer.gac_priv = st;

	(void) memset(&cfg, 0, sizeof (cfg));
	cfg.gac_size = sizeof (cfg);
	cfg.gac_version = GDI_AUDIO_CONFIG_VERSION;
	cfg.gac_sample_rate_hz = 48000;
	cfg.gac_channels = 2;
	cfg.gac_format = GDI_AUDIO_FORMAT_LPCM;

	st->vs_audio_enabled = B_FALSE;
	st->vs_audio_enable_count = 0;
	st->vs_audio_disable_count = 0;
	st->vs_audio_test_endpoint = 0;
	if (gdi_audio_consumer_register(&consumer) != 0)
		return (-1);
	registered = B_TRUE;
	if (gdi_audio_consumer_register(&consumer) != EEXIST)
		goto fail;
	id = st->vs_audio_test_endpoint;
	if (id == 0)
		goto fail;
	if (gdi_audio_consumer_bind(&consumer, id + 1000) != ENOENT)
		goto fail;
	if (gdi_audio_consumer_bind(&consumer, id) != 0)
		goto fail;
	bound = B_TRUE;
	cfg.gac_flags = GDI_AUDIO_CONFIG_FLAG_TEST_FAIL_ENABLE;
	if (gdi_audio_consumer_enable(&consumer, id, &cfg) == 0 ||
	    st->vs_audio_enabled)
		goto fail;
	cfg.gac_flags = 0;
	cfg.gac_sample_rate_hz = 96000;
	if (gdi_audio_consumer_enable(&consumer, id, &cfg) != ENOTSUP ||
	    st->vs_audio_enabled)
		goto fail;
	cfg.gac_sample_rate_hz = 48000;
	if (gdi_audio_consumer_enable(&consumer, id, &cfg) != 0 ||
	    !st->vs_audio_enabled)
		goto fail;
	enabled = B_TRUE;
	if (gdi_audio_consumer_enable(&consumer, id, &cfg) != EBUSY)
		goto fail;
	if (gdi_audio_consumer_unbind(&consumer, id) != EBUSY)
		goto fail;
	if (gdi_audio_consumer_disable(&consumer, id,
	    GDI_AUDIO_DISABLE_FLAG_TEST_FAIL) == 0 ||
	    !st->vs_audio_enabled)
		goto fail;
	if (gdi_audio_consumer_disable(&consumer, id, 0) != 0 ||
	    st->vs_audio_enabled)
		goto fail;
	enabled = B_FALSE;
	if (gdi_audio_consumer_disable(&consumer, id, 0) != 0)
		goto fail;
	if (gdi_audio_consumer_unbind(&consumer, id) != 0)
		goto fail;
	bound = B_FALSE;
	if (gdi_audio_consumer_unbind(&consumer, id) != EINVAL)
		goto fail;
	if (gdi_audio_consumer_enable(&consumer, id, &cfg) != EINVAL)
		goto fail;
	if (gdi_audio_consumer_bind(&consumer, id) != 0)
		goto fail;
	bound = B_TRUE;
	if (gdi_audio_consumer_enable(&consumer, id, &cfg) != 0 ||
	    !st->vs_audio_enabled)
		goto fail;
	enabled = B_TRUE;
	error = gdi_audio_consumer_unregister(&consumer);
	if (error != 0 || st->vs_audio_enabled)
		goto fail;
	registered = B_FALSE;
	bound = B_FALSE;
	enabled = B_FALSE;
	if (st->vs_audio_enable_count != 2 ||
	    st->vs_audio_disable_count != 2)
		goto fail;
	return (0);

fail:
	if (registered) {
		if (enabled)
			(void) gdi_audio_consumer_disable(&consumer, id, 0);
		if (bound)
			(void) gdi_audio_consumer_unbind(&consumer, id);
		(void) gdi_audio_consumer_unregister(&consumer);
	}
	return (-1);
}

static void
vgfx_init_domain(gdi_memory_domain_t *domain, const char *name,
    const char *provider, uint32_t owner, uint32_t capabilities,
    uint32_t import_capabilities, uint64_t max_bytes, uint64_t max_address,
    uint64_t segment_limit, uint32_t iommu_capabilities,
    uint32_t iommu_requirements, uint32_t failure_flags)
{
	(void) memset(domain, 0, sizeof (*domain));
	domain->gmd_size = sizeof (*domain);
	domain->gmd_version = GDI_MEMORY_DOMAIN_VERSION;
	domain->gmd_owner = owner;
	domain->gmd_capabilities = capabilities;
	domain->gmd_name = name;
	domain->gmd_provider = provider;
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
	static const char *const engine_names[VGFX_ENGINE_COUNT] = {
		"vgfx-engine0", "vgfx-engine1",
		"vgfx-engine2", "vgfx-engine3"
	};
	vgfx_extra_domain_t *extra;
	uint32_t e;

	if (instance == 0) {
		(void) strlcpy(st->vs_name, VGFX_PROVIDER_PREFIX,
		    sizeof (st->vs_name));
	} else {
		(void) snprintf(st->vs_name, sizeof (st->vs_name), "%s%u",
		    VGFX_PROVIDER_PREFIX, instance);
	}
	(void) snprintf(st->vs_display_mem_name,
	    sizeof (st->vs_display_mem_name), "%s-display%u",
	    VGFX_PROVIDER_PREFIX, instance);
	(void) snprintf(st->vs_accel_mem_name,
	    sizeof (st->vs_accel_mem_name), "%s-accel%u",
	    VGFX_PROVIDER_PREFIX, instance);
	(void) snprintf(st->vs_core_mem_name,
	    sizeof (st->vs_core_mem_name), "%s-core%u",
	    VGFX_PROVIDER_PREFIX, instance);

	(void) memset(st->vs_connectors, 0,
	    sizeof (st->vs_connectors));
	(void) memset(st->vs_encoders, 0, sizeof (st->vs_encoders));
	(void) memset(st->vs_heads, 0, sizeof (st->vs_heads));
	(void) memset(st->vs_planes, 0, sizeof (st->vs_planes));
	st->vs_connectors[0].gdcd_id = 0;
	st->vs_connectors[0].gdcd_type = GDI_DISPLAY_CONNECTOR_HDMI;
	st->vs_connectors[0].gdcd_status =
	    GDI_DISPLAY_CONNECTOR_CONNECTED;
	st->vs_connectors[0].gdcd_capabilities =
	    GDI_CONNECTOR_CAP_HOTPLUG | GDI_CONNECTOR_CAP_HDR_STATIC |
	    GDI_CONNECTOR_CAP_VRR | GDI_CONNECTOR_CAP_AUDIO |
	    GDI_CONNECTOR_CAP_SCDC | GDI_CONNECTOR_CAP_HDMI20 |
	    GDI_CONNECTOR_CAP_YCBCR420;
	st->vs_connectors[0].gdcd_vrr_min_hz = 48;
	st->vs_connectors[0].gdcd_vrr_max_hz = 144;
	(void) strlcpy(st->vs_connectors[0].gdcd_name, "vgfx-hdmi0",
	    sizeof (st->vs_connectors[0].gdcd_name));
	st->vs_connectors[1].gdcd_id = 1;
	st->vs_connectors[1].gdcd_type =
	    GDI_DISPLAY_CONNECTOR_DISPLAYPORT;
	st->vs_connectors[1].gdcd_status =
	    GDI_DISPLAY_CONNECTOR_CONNECTED;
	st->vs_connectors[1].gdcd_capabilities =
	    GDI_CONNECTOR_CAP_HOTPLUG | GDI_CONNECTOR_CAP_HDR_STATIC |
	    GDI_CONNECTOR_CAP_VRR | GDI_CONNECTOR_CAP_DP |
	    GDI_CONNECTOR_CAP_YCBCR420;
	st->vs_connectors[1].gdcd_max_lanes = 4;
	st->vs_connectors[1].gdcd_max_link_rate_khz = 540000;
	st->vs_connectors[1].gdcd_vrr_min_hz = 48;
	st->vs_connectors[1].gdcd_vrr_max_hz = 144;
	(void) strlcpy(st->vs_connectors[1].gdcd_name, "vgfx-dp1",
	    sizeof (st->vs_connectors[1].gdcd_name));

	st->vs_encoders[0].gdde_id = 0;
	st->vs_encoders[0].gdde_type = GDI_ENCODER_TYPE_HDMI;
	st->vs_encoders[0].gdde_connector_id = 0;
	st->vs_encoders[0].gdde_capabilities =
	    GDI_CONNECTOR_CAP_HDR_STATIC | GDI_CONNECTOR_CAP_VRR |
	    GDI_CONNECTOR_CAP_SCDC | GDI_CONNECTOR_CAP_HDMI20;
	st->vs_encoders[1].gdde_id = 1;
	st->vs_encoders[1].gdde_type = GDI_ENCODER_TYPE_DP;
	st->vs_encoders[1].gdde_connector_id = 1;
	st->vs_encoders[1].gdde_capabilities =
	    GDI_CONNECTOR_CAP_HDR_STATIC | GDI_CONNECTOR_CAP_VRR |
	    GDI_CONNECTOR_CAP_DP;

	st->vs_heads[0].gdhd_id = 0;
	st->vs_heads[0].gdhd_connector_id = 0;
	st->vs_heads[0].gdhd_encoder_id = 0;
	st->vs_heads[0].gdhd_capabilities =
	    GDI_HEAD_CAP_HDR | GDI_HEAD_CAP_VRR |
	    GDI_HEAD_CAP_MULTI_PLANE | GDI_HEAD_CAP_SCALING |
	    GDI_HEAD_CAP_ROTATION | GDI_HEAD_CAP_COLOR_MGMT;
	st->vs_heads[0].gdhd_max_width = 4096;
	st->vs_heads[0].gdhd_max_height = 2160;
	st->vs_heads[0].gdhd_max_pixel_clock_khz = 600000;
	st->vs_heads[0].gdhd_max_planes = 4;
	st->vs_heads[0].gdhd_vrr_min_hz = 48;
	st->vs_heads[0].gdhd_vrr_max_hz = 144;
	st->vs_heads[1].gdhd_id = 1;
	st->vs_heads[1].gdhd_connector_id = 1;
	st->vs_heads[1].gdhd_encoder_id = 1;
	st->vs_heads[1].gdhd_capabilities =
	    GDI_HEAD_CAP_HDR | GDI_HEAD_CAP_VRR |
	    GDI_HEAD_CAP_MULTI_PLANE | GDI_HEAD_CAP_SCALING |
	    GDI_HEAD_CAP_ROTATION | GDI_HEAD_CAP_COLOR_MGMT;
	st->vs_heads[1].gdhd_max_width = 4096;
	st->vs_heads[1].gdhd_max_height = 2160;
	st->vs_heads[1].gdhd_max_pixel_clock_khz = 600000;
	st->vs_heads[1].gdhd_max_planes = 4;
	st->vs_heads[1].gdhd_vrr_min_hz = 48;
	st->vs_heads[1].gdhd_vrr_max_hz = 144;

	{
		static const uint32_t all_formats[] = {
			GDI_FORMAT_XRGB8888, GDI_FORMAT_ARGB8888,
			GDI_FORMAT_XBGR8888, GDI_FORMAT_XRGB2101010,
			GDI_FORMAT_ARGB2101010, GDI_FORMAT_XBGR2101010,
			GDI_FORMAT_YUV444_8, GDI_FORMAT_YUV444_10,
			GDI_FORMAT_YUV422_8, GDI_FORMAT_YUV420_8,
			GDI_FORMAT_YUV420_10
		};
		uint32_t fi;
		uint32_t pi;

		for (pi = 0; pi < 3; pi++) {
			gdi_display_plane_desc_t *pl =
			    &st->vs_planes[pi];

			pl->gdpd_id = pi;
			pl->gdpd_head_id = pi == 2 ? 1 : 0;
			pl->gdpd_head_mask = pi == 0 ? 0x3 : (1U <<
			    pl->gdpd_head_id);
			pl->gdpd_format_count =
			    sizeof (all_formats) / sizeof (all_formats[0]);
			for (fi = 0; fi < pl->gdpd_format_count; fi++)
				pl->gdpd_formats[fi] = all_formats[fi];
			pl->gdpd_max_width = 4096;
			pl->gdpd_max_height = 2160;
			pl->gdpd_stride_align = 64;
			pl->gdpd_scale_max_num = 8;
			pl->gdpd_scale_max_den = 1;
			pl->gdpd_rotation_mask = (1U << 0) | (1U << 1) |
			    (1U << 2) | (1U << 3) | (1U << 4) | (1U << 8);
			pl->gdpd_max_zorder = 7;
			if (pi == 0) {
				pl->gdpd_flags =
				    GDI_DISPLAY_PLANE_FLAG_PRIMARY;
				pl->gdpd_capabilities =
				    GDI_PLANE_CAP_PRIMARY |
				    GDI_PLANE_CAP_SCALING |
				    GDI_PLANE_CAP_ROTATION |
				    GDI_PLANE_CAP_ALPHA |
				    GDI_PLANE_CAP_ZORDER |
				    GDI_PLANE_CAP_HDR |
				    GDI_PLANE_CAP_COLOR_MGMT |
				    GDI_PLANE_CAP_TILING;
			} else if (pi == 1) {
				pl->gdpd_flags =
				    GDI_DISPLAY_PLANE_FLAG_OVERLAY;
				pl->gdpd_capabilities =
				    GDI_PLANE_CAP_OVERLAY |
				    GDI_PLANE_CAP_SCALING |
				    GDI_PLANE_CAP_ROTATION |
				    GDI_PLANE_CAP_ALPHA |
				    GDI_PLANE_CAP_ZORDER |
				    GDI_PLANE_CAP_HDR |
				    GDI_PLANE_CAP_COLOR_MGMT;
			} else {
				pl->gdpd_flags =
				    GDI_DISPLAY_PLANE_FLAG_CURSOR;
				pl->gdpd_capabilities =
				    GDI_PLANE_CAP_CURSOR |
				    GDI_PLANE_CAP_SCALING |
				    GDI_PLANE_CAP_ALPHA |
				    GDI_PLANE_CAP_ZORDER;
				pl->gdpd_max_width = 512;
				pl->gdpd_max_height = 512;
				pl->gdpd_max_zorder = 15;
			}
		}
	}

	(void) memset(&st->vs_display_ops, 0, sizeof (st->vs_display_ops));
	st->vs_display_ops.gdo_size = sizeof (gdi_display_ops_t);
	st->vs_display_ops.gdo_version = GDI_DISPLAY_OPS_VERSION;
	st->vs_display_ops.gdo_validate = vgfx_display_validate;
	st->vs_display_ops.gdo_commit = vgfx_display_commit;
	st->vs_display_ops.gdo_cancel = vgfx_display_cancel;
	st->vs_display_ops.gdo_disable_scanout = vgfx_display_disable_scanout;
	st->vs_display_ops.gdo_set_power = vgfx_display_set_power;
	st->vs_display_ops.gdo_reset = vgfx_display_reset;
	st->vs_display_ops.gdo_get_modes = vgfx_display_get_modes;
	st->vs_display_ops.gdo_get_audio = vgfx_display_get_audio;
	st->vs_display_ops.gdo_audio_enable = vgfx_display_audio_enable;
	st->vs_display_ops.gdo_audio_disable = vgfx_display_audio_disable;
	st->vs_display_ops.gdo_suspend = vgfx_display_suspend;
	st->vs_display_ops.gdo_resume = vgfx_display_resume;

	st->vs_display_provider.gdp_size = sizeof (gdi_display_provider_t);
	st->vs_display_provider.gdp_version = GDI_DISPLAY_PROVIDER_VERSION;
	st->vs_display_provider.gdp_name = st->vs_name;
	st->vs_display_provider.gdp_capabilities = GDI_CAP_DISPLAY;
	st->vs_display_provider.gdp_connectors = st->vs_connectors;
	st->vs_display_provider.gdp_connector_count = 2;
	st->vs_display_provider.gdp_encoders = st->vs_encoders;
	st->vs_display_provider.gdp_encoder_count = 2;
	st->vs_display_provider.gdp_heads = st->vs_heads;
	st->vs_display_provider.gdp_head_count = 2;
	st->vs_display_provider.gdp_planes = st->vs_planes;
	st->vs_display_provider.gdp_plane_count = 3;
	st->vs_display_provider.gdp_ops = &st->vs_display_ops;
	st->vs_display_provider.gdp_priv = st;
	st->vs_display_provider.gdp_display_flags =
	    GDI_DISPLAY_CAP_HOTPLUG | GDI_DISPLAY_CAP_HDR_STATIC |
	    GDI_DISPLAY_CAP_HDR_DYNAMIC | GDI_DISPLAY_CAP_VRR |
	    GDI_DISPLAY_CAP_MST | GDI_DISPLAY_CAP_DSC |
	    GDI_DISPLAY_CAP_SCALING | GDI_DISPLAY_CAP_ROTATION |
	    GDI_DISPLAY_CAP_MULTI_PLANE | GDI_DISPLAY_CAP_ALPHA_BLEND |
	    GDI_DISPLAY_CAP_ZORDER | GDI_DISPLAY_CAP_CURSOR |
	    GDI_DISPLAY_CAP_YCBCR | GDI_DISPLAY_CAP_10BIT |
	    GDI_DISPLAY_CAP_12BIT | GDI_DISPLAY_CAP_COLOR_MGMT |
	    GDI_DISPLAY_CAP_COMPLEX_TOPOLOGY;

	(void) memset(st->vs_engines, 0, sizeof (st->vs_engines));
	for (e = 0; e < VGFX_ENGINE_COUNT; e++) {
		st->vs_engines[e].ged_size = sizeof (gdi_engine_desc_t);
		st->vs_engines[e].ged_version = GDI_ENGINE_DESC_VERSION;
		st->vs_engines[e].ged_id = e;
		st->vs_engines[e].ged_capabilities =
		    GDI_ENGINE_CAP_SOFTWARE_SCHED |
		    GDI_ENGINE_CAP_USER_COMMAND;
		st->vs_engines[e].ged_priorities = 4;
		st->vs_engines[e].ged_max_queue_depth = 16;
		st->vs_engines[e].ged_max_active = 1;
		(void) strlcpy(st->vs_engines[e].ged_name,
		    engine_names[e], sizeof (st->vs_engines[e].ged_name));
	}

	(void) memset(&st->vs_ops, 0, sizeof (st->vs_ops));
	st->vs_ops.gao_size = sizeof (gdi_accel_ops_t);
	st->vs_ops.gao_version = GDI_ACCEL_OPS_VERSION;
	st->vs_ops.gao_submit = vgfx_job_submit;
	st->vs_ops.gao_submit_job = vgfx_job_submit_job;
	st->vs_ops.gao_cancel = vgfx_job_cancel;
	st->vs_ops.gao_suspend = vgfx_accel_suspend;
	st->vs_ops.gao_resume = vgfx_accel_resume;

	st->vs_accel_provider.gac_size = sizeof (gdi_accel_provider_t);
	st->vs_accel_provider.gac_version = GDI_ACCEL_PROVIDER_VERSION;
	st->vs_accel_provider.gac_name = st->vs_name;
	st->vs_accel_provider.gac_capabilities = GDI_CAP_RENDER;
	st->vs_accel_provider.gac_flags =
	    GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT |
	    GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND;
	st->vs_accel_provider.gac_engine_count = VGFX_ENGINE_COUNT;
	st->vs_accel_provider.gac_engines = st->vs_engines;
	st->vs_accel_provider.gac_ops = &st->vs_ops;
	st->vs_accel_provider.gac_priv = st;

	vgfx_init_domain(&st->vs_core_memory, st->vs_core_mem_name, NULL,
	    GDI_MEMORY_OWNER_CORE,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_CPU_MAPPABLE |
	    GDI_MEMORY_CAP_COHERENT,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL |
	    GDI_MEMORY_CAP_DEVICE_LOCAL,
	    GDI_BO_MAX_BYTES, GDI_BO_MAX_BYTES, GDI_BO_MAX_BYTES,
	    GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED |
	    GDI_MEMORY_IOMMU_COHERENT, GDI_MEMORY_IOMMU_NONE,
	    GDI_MEMORY_FAIL_NONE);

	vgfx_init_domain(&st->vs_display_memory, st->vs_display_mem_name,
	    st->vs_name, GDI_MEMORY_OWNER_DISPLAY,
	    GDI_MEMORY_CAP_DISPLAY_LOCAL | GDI_MEMORY_CAP_CPU_MAPPABLE,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL,
	    GDI_BO_MAX_BYTES, 16ULL * 1024ULL * 1024ULL, PAGESIZE,
	    GDI_MEMORY_IOMMU_SHARED, GDI_MEMORY_IOMMU_COHERENT,
	    GDI_MEMORY_FAIL_NONE);

	vgfx_init_domain(&st->vs_accel_memory, st->vs_accel_mem_name,
	    st->vs_name, GDI_MEMORY_OWNER_ACCEL,
	    GDI_MEMORY_CAP_DEVICE_LOCAL | GDI_MEMORY_CAP_CPU_MAPPABLE,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DEVICE_LOCAL,
	    GDI_BO_MAX_BYTES, 64ULL * 1024ULL * 1024ULL, 2 * PAGESIZE,
	    GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED,
	    GDI_MEMORY_IOMMU_IDENTITY, GDI_MEMORY_FAIL_NONE);

	extra = &st->vs_extra[VGFX_EXTRA_FAIL_ALLOC];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "%s-fail-alloc%u", VGFX_PROVIDER_PREFIX, instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name, NULL,
	    GDI_MEMORY_OWNER_CORE,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_CPU_MAPPABLE |
	    GDI_MEMORY_CAP_COHERENT,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL |
	    GDI_MEMORY_CAP_DEVICE_LOCAL,
	    GDI_BO_MAX_BYTES, GDI_BO_MAX_BYTES, GDI_BO_MAX_BYTES,
	    GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED |
	    GDI_MEMORY_IOMMU_COHERENT, GDI_MEMORY_IOMMU_NONE,
	    GDI_MEMORY_FAIL_ALLOC);

	extra = &st->vs_extra[VGFX_EXTRA_FAIL_ATTACH];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "%s-fail-attach%u", VGFX_PROVIDER_PREFIX, instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name, st->vs_name,
	    GDI_MEMORY_OWNER_DISPLAY,
	    GDI_MEMORY_CAP_DISPLAY_LOCAL | GDI_MEMORY_CAP_CPU_MAPPABLE,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL |
	    GDI_MEMORY_CAP_DEVICE_LOCAL,
	    GDI_BO_MAX_BYTES, 16ULL * 1024ULL * 1024ULL, PAGESIZE,
	    GDI_MEMORY_IOMMU_SHARED, GDI_MEMORY_IOMMU_COHERENT,
	    GDI_MEMORY_FAIL_ATTACH);

	extra = &st->vs_extra[VGFX_EXTRA_FAIL_MAP];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "%s-fail-map%u", VGFX_PROVIDER_PREFIX, instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name, NULL,
	    GDI_MEMORY_OWNER_CORE,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_CPU_MAPPABLE |
	    GDI_MEMORY_CAP_COHERENT,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL |
	    GDI_MEMORY_CAP_DEVICE_LOCAL,
	    GDI_BO_MAX_BYTES, GDI_BO_MAX_BYTES, GDI_BO_MAX_BYTES,
	    GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED |
	    GDI_MEMORY_IOMMU_COHERENT, GDI_MEMORY_IOMMU_NONE,
	    GDI_MEMORY_FAIL_MAP);

	extra = &st->vs_extra[VGFX_EXTRA_IOMMU];
	(void) snprintf(extra->ved_name, sizeof (extra->ved_name),
	    "%s-iommu%u", VGFX_PROVIDER_PREFIX, instance);
	vgfx_init_domain(&extra->ved_domain, extra->ved_name, st->vs_name,
	    GDI_MEMORY_OWNER_ACCEL,
	    GDI_MEMORY_CAP_DEVICE_LOCAL | GDI_MEMORY_CAP_CPU_MAPPABLE,
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL |
	    GDI_MEMORY_CAP_DEVICE_LOCAL,
	    GDI_BO_MAX_BYTES, 64ULL * 1024ULL * 1024ULL, 2 * PAGESIZE,
	    GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED,
	    GDI_MEMORY_IOMMU_IDENTITY, GDI_MEMORY_FAIL_NONE);
}

static int
vgfx_register_domain(gdi_memory_domain_t *domain, boolean_t *registered)
{
	if (gdi_memory_domain_register(domain) != 0)
		return (-1);
	*registered = B_TRUE;
	return (0);
}

static void
vgfx_cleanup_state(vgfx_state_t *st)
{
	int i;

	if (st->vs_accel_registered) {
		(void) gdi_accel_provider_unregister(&st->vs_accel_provider);
		st->vs_accel_registered = B_FALSE;
	}
	if (st->vs_display_registered) {
		(void) gdi_display_provider_unregister(
		    &st->vs_display_provider);
		st->vs_display_registered = B_FALSE;
	}
	for (i = 0; i < VGFX_EXTRA_COUNT; i++) {
		if (st->vs_extra[i].ved_registered) {
			(void) gdi_memory_domain_unregister(
			    &st->vs_extra[i].ved_domain);
			st->vs_extra[i].ved_registered = B_FALSE;
		}
	}
	if (st->vs_accel_memory_registered) {
		(void) gdi_memory_domain_unregister(&st->vs_accel_memory);
		st->vs_accel_memory_registered = B_FALSE;
	}
	if (st->vs_display_memory_registered) {
		(void) gdi_memory_domain_unregister(&st->vs_display_memory);
		st->vs_display_memory_registered = B_FALSE;
	}
	if (st->vs_core_memory_registered) {
		(void) gdi_memory_domain_unregister(&st->vs_core_memory);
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
	st->vs_display_suspended = B_FALSE;
	st->vs_accel_suspended = B_FALSE;
	mutex_init(&st->vs_lock, NULL, MUTEX_DRIVER, NULL);
	cv_init(&st->vs_cv, NULL, CV_DEFAULT, NULL);
	(void) memset(st->vs_completions, 0, sizeof (st->vs_completions));
	(void) memset(st->vs_dcompletions, 0,
	    sizeof (st->vs_dcompletions));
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
	    "roles", VGFX_ROLE_MASK);
	roles &= VGFX_ROLE_MASK;
	if (roles == 0 || (roles & ~GDI_CAP_ALL) != 0)
		goto fail;

	if ((roles & GDI_CAP_DISPLAY) != 0) {
		if (vgfx_register_domain(&st->vs_display_memory,
		    &st->vs_display_memory_registered) != 0 ||
		    vgfx_register_domain(
		    &st->vs_extra[VGFX_EXTRA_FAIL_ATTACH].ved_domain,
		    &st->vs_extra[VGFX_EXTRA_FAIL_ATTACH].ved_registered) != 0)
			goto fail;
		if (gdi_display_provider_register(
		    &st->vs_display_provider) != 0)
			goto fail;
		st->vs_display_registered = B_TRUE;
		if (vgfx_audio_self_test(st) != 0)
			goto fail;
	}

	if ((roles & GDI_CAP_RENDER) != 0) {
		if (vgfx_register_domain(&st->vs_accel_memory,
		    &st->vs_accel_memory_registered) != 0 ||
		    vgfx_register_domain(
		    &st->vs_extra[VGFX_EXTRA_IOMMU].ved_domain,
		    &st->vs_extra[VGFX_EXTRA_IOMMU].ved_registered) != 0)
			goto fail;
		if (gdi_accel_provider_register(
		    &st->vs_accel_provider) != 0)
			goto fail;
		st->vs_accel_registered = B_TRUE;
	}

	return (DDI_SUCCESS);

fail:
	vgfx_cleanup_state(st);
	vgfx_drain_completions(st);
	vgfx_drain_dcompletions(st);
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
	vgfx_drain_dcompletions(st);
	cv_destroy(&st->vs_cv);
	mutex_destroy(&st->vs_lock);
	ddi_soft_state_free(vgfx_state, instance);
	return (DDI_SUCCESS);
}
