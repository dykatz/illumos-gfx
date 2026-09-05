/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Oxide Computer Company */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/gfx/gfx_provider.h>

static gfx_provider_t vgfx_provider = {
	sizeof (gfx_provider_t), GFX_PROVIDER_VERSION,
	GFX_CAP_RENDER | GFX_CAP_DISPLAY, "vgfx"
};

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
	return (mod_install(&modlinkage));
}

int
_fini(void)
{
	return (mod_remove(&modlinkage));
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}

static int
vgfx_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);
	return (gfx_provider_register(&vgfx_provider) == 0 ? DDI_SUCCESS :
	    DDI_FAILURE);
}

static int
vgfx_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);
	return (gfx_provider_unregister(&vgfx_provider) == 0 ? DDI_SUCCESS :
	    DDI_FAILURE);
}
