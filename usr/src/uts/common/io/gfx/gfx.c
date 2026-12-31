/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <sys/types.h>
#include <sys/cred.h>
#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>

extern int gdi_core_open(dev_t *, int, int, cred_t *);
extern int gdi_core_close(dev_t, int, int, cred_t *);
extern int gdi_core_ioctl(dev_t, int, intptr_t, int, cred_t *, int *);
extern int gdi_core_devmap(dev_t, devmap_cookie_t, offset_t, size_t, size_t *,
    uint_t);
extern int gdi_core_attach(dev_info_t *);
extern int gdi_core_detach(void);
extern int gdi_core_getinfo(ddi_info_cmd_t, void *, void **);
extern int gdi_core_poll(dev_t, short, int, short *,
    struct pollhead **);

static int gdi_attach(dev_info_t *, ddi_attach_cmd_t);
static int gdi_detach(dev_info_t *, ddi_detach_cmd_t);
static int gdi_getinfo(dev_info_t *, ddi_info_cmd_t, void *, void **);

static struct cb_ops gdi_cb_ops = {
	gdi_core_open, gdi_core_close, nodev, nodev, nodev, nodev, nodev,
	gdi_core_ioctl, gdi_core_devmap, nodev, ddi_devmap_segmap,
	gdi_core_poll, ddi_prop_op, NULL, D_NEW | D_MP | D_DEVMAP, CB_REV,
	nodev, nodev
};

static struct dev_ops gdi_ops = {
	DEVO_REV, 0, gdi_getinfo, nulldev, nulldev, gdi_attach, gdi_detach,
	nodev, &gdi_cb_ops, NULL, NULL, ddi_quiesce_not_needed
};

static struct modldrv modldrv = {
	&mod_driverops, "experimental gfx device nodes", &gdi_ops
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
gdi_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);
	return (gdi_core_attach(dip) == 0 ? DDI_SUCCESS : DDI_FAILURE);
}

static int
gdi_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);
	return (gdi_core_detach() == 0 ? DDI_SUCCESS : DDI_FAILURE);
}

static int
gdi_getinfo(dev_info_t *dip, ddi_info_cmd_t cmd, void *arg, void **result)
{
	return (gdi_core_getinfo(cmd, arg, result));
}
