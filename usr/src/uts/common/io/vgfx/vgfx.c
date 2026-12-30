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

typedef struct vgfx_state {
	dev_info_t *vs_dip;
	char vs_name[GFX_PROVIDER_NAME_MAX];
	char vs_display_mem_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	char vs_accel_mem_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	gfx_display_provider_t vs_display_provider;
	gfx_accel_provider_t vs_accel_provider;
	gfx_memory_domain_t vs_display_memory;
	gfx_memory_domain_t vs_accel_memory;
	boolean_t vs_display_registered;
	boolean_t vs_accel_registered;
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
vgfx_init_descriptors(vgfx_state_t *st, int instance)
{
	if (instance == 0)
		(void) strlcpy(st->vs_name, "vgfx", sizeof (st->vs_name));
	else
		(void) snprintf(st->vs_name, sizeof (st->vs_name), "vgfx%u",
		    instance);
	(void) snprintf(st->vs_display_mem_name,
	    sizeof (st->vs_display_mem_name), "vgfx-display%u", instance);
	(void) snprintf(st->vs_accel_mem_name,
	    sizeof (st->vs_accel_mem_name), "vgfx-accel%u", instance);

	st->vs_display_provider.gdp_size = sizeof (gfx_display_provider_t);
	st->vs_display_provider.gdp_version = GFX_DISPLAY_PROVIDER_VERSION;
	st->vs_display_provider.gdp_name = st->vs_name;
	st->vs_display_provider.gdp_capabilities = GFX_CAP_DISPLAY;

	st->vs_accel_provider.gac_size = sizeof (gfx_accel_provider_t);
	st->vs_accel_provider.gac_version = GFX_ACCEL_PROVIDER_VERSION;
	st->vs_accel_provider.gac_name = st->vs_name;
	st->vs_accel_provider.gac_capabilities = GFX_CAP_RENDER;

	st->vs_display_memory.gmd_size = sizeof (gfx_memory_domain_t);
	st->vs_display_memory.gmd_version = GFX_MEMORY_DOMAIN_VERSION;
	st->vs_display_memory.gmd_owner = GFX_MEMORY_OWNER_DISPLAY;
	st->vs_display_memory.gmd_capabilities =
	    GFX_MEMORY_CAP_DISPLAY_LOCAL | GFX_MEMORY_CAP_CPU_MAPPABLE;
	st->vs_display_memory.gmd_name = st->vs_display_mem_name;

	st->vs_accel_memory.gmd_size = sizeof (gfx_memory_domain_t);
	st->vs_accel_memory.gmd_version = GFX_MEMORY_DOMAIN_VERSION;
	st->vs_accel_memory.gmd_owner = GFX_MEMORY_OWNER_ACCEL;
	st->vs_accel_memory.gmd_capabilities =
	    GFX_MEMORY_CAP_DEVICE_LOCAL | GFX_MEMORY_CAP_CPU_MAPPABLE;
	st->vs_accel_memory.gmd_name = st->vs_accel_mem_name;
}

static void
vgfx_cleanup_state(vgfx_state_t *st)
{
	if (st->vs_accel_registered) {
		(void) gfx_accel_provider_unregister(&st->vs_accel_provider);
		st->vs_accel_registered = B_FALSE;
	}
	if (st->vs_display_registered) {
		(void) gfx_display_provider_unregister(
		    &st->vs_display_provider);
		st->vs_display_registered = B_FALSE;
	}
	if (st->vs_accel_memory_registered) {
		(void) gfx_memory_domain_unregister(&st->vs_accel_memory);
		st->vs_accel_memory_registered = B_FALSE;
	}
	if (st->vs_display_memory_registered) {
		(void) gfx_memory_domain_unregister(&st->vs_display_memory);
		st->vs_display_memory_registered = B_FALSE;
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
	vgfx_init_descriptors(st, instance);

	roles = ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "roles", GFX_CAP_DISPLAY | GFX_CAP_RENDER);
	if (roles == 0 || (roles & ~GFX_CAP_ALL) != 0) {
		ddi_soft_state_free(vgfx_state, instance);
		return (DDI_FAILURE);
	}

	if ((roles & GFX_CAP_DISPLAY) != 0) {
		if (gfx_memory_domain_register(&st->vs_display_memory) != 0)
			goto fail;
		st->vs_display_memory_registered = B_TRUE;
		if (gfx_display_provider_register(
		    &st->vs_display_provider) != 0)
			goto fail;
		st->vs_display_registered = B_TRUE;
	}

	if ((roles & GFX_CAP_RENDER) != 0) {
		if (gfx_memory_domain_register(&st->vs_accel_memory) != 0)
			goto fail;
		st->vs_accel_memory_registered = B_TRUE;
		if (gfx_accel_provider_register(&st->vs_accel_provider) != 0)
			goto fail;
		st->vs_accel_registered = B_TRUE;
	}

	return (DDI_SUCCESS);

fail:
	vgfx_cleanup_state(st);
	ddi_soft_state_free(vgfx_state, instance);
	return (DDI_FAILURE);
}

static int
vgfx_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	vgfx_state_t *st;
	boolean_t had_accel;
	int instance;

	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);

	instance = ddi_get_instance(dip);
	st = ddi_get_soft_state(vgfx_state, instance);
	if (st == NULL)
		return (DDI_FAILURE);

	/*
	 * Remove the accelerator role first. If the display role is still
	 * open, restore the accelerator role so a failed combined-driver
	 * detach leaves the other role intact.
	 */
	had_accel = st->vs_accel_registered;
	if (st->vs_accel_registered) {
		if (gfx_accel_provider_unregister(
		    &st->vs_accel_provider) != 0)
			return (DDI_FAILURE);
		st->vs_accel_registered = B_FALSE;
	}
	if (st->vs_display_registered) {
		if (gfx_display_provider_unregister(
		    &st->vs_display_provider) != 0) {
			if (had_accel && gfx_accel_provider_register(
			    &st->vs_accel_provider) == 0)
				st->vs_accel_registered = B_TRUE;
			return (DDI_FAILURE);
		}
		st->vs_display_registered = B_FALSE;
	}

	if (st->vs_accel_memory_registered) {
		if (gfx_memory_domain_unregister(
		    &st->vs_accel_memory) != 0)
			return (DDI_FAILURE);
		st->vs_accel_memory_registered = B_FALSE;
	}
	if (st->vs_display_memory_registered) {
		if (gfx_memory_domain_unregister(
		    &st->vs_display_memory) != 0)
			return (DDI_FAILURE);
		st->vs_display_memory_registered = B_FALSE;
	}

	ddi_soft_state_free(vgfx_state, instance);
	return (DDI_SUCCESS);
}
