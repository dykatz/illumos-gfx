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
#include <sys/cred.h>
#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/systm.h>
#include <sys/gfx/gfx.h>
#include <sys/gfx/gfx_provider.h>

static dev_info_t *gfx_dip;
static const gfx_provider_t *gfx_provider;
static kmutex_t gfx_lock;

static int gfx_open(dev_t *, int, int, cred_t *);
static int gfx_close(dev_t, int, int, cred_t *);
static int gfx_ioctl(dev_t, int, intptr_t, int, cred_t *, int *);
static int gfx_attach(dev_info_t *, ddi_attach_cmd_t);
static int gfx_detach(dev_info_t *, ddi_detach_cmd_t);
static int gfx_getinfo(dev_info_t *, ddi_info_cmd_t, void *, void **);
static int gfx_node_info(minor_t, uint32_t *, uint32_t *);

static struct cb_ops gfx_cb_ops = {
	gfx_open, gfx_close, nodev, nodev, nodev, nodev, nodev, gfx_ioctl,
	nodev, nodev, nodev, nochpoll, ddi_prop_op, NULL, D_NEW | D_MP,
	CB_REV, nodev, nodev
};

static struct dev_ops gfx_ops = {
	DEVO_REV, 0, gfx_getinfo, nulldev, nulldev, gfx_attach, gfx_detach,
	nodev, &gfx_cb_ops, NULL, NULL, ddi_quiesce_not_needed
};

static struct modldrv modldrv = {
	&mod_driverops, "experimental gfx core", &gfx_ops
};

static struct modlinkage modlinkage = {
	MODREV_1, { &modldrv, NULL }
};

int
_init(void)
{
	int error;

	mutex_init(&gfx_lock, NULL, MUTEX_DRIVER, NULL);
	error = mod_install(&modlinkage);
	if (error != 0)
		mutex_destroy(&gfx_lock);
	return (error);
}

int
_fini(void)
{
	int error = mod_remove(&modlinkage);
	if (error == 0)
		mutex_destroy(&gfx_lock);
	return (error);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}

int
gfx_provider_register(const gfx_provider_t *provider)
{
	int error = 0;

	if (provider == NULL || provider->gp_size != sizeof (*provider) ||
	    provider->gp_version != GFX_PROVIDER_VERSION || provider->gp_name == NULL ||
	    provider->gp_capabilities == 0 ||
	    (provider->gp_capabilities & ~(GFX_CAP_RENDER | GFX_CAP_DISPLAY)) != 0)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	if (gfx_dip == NULL || gfx_provider != NULL) {
		error = EBUSY;
	} else if ((provider->gp_capabilities & GFX_CAP_DISPLAY) != 0 &&
	    ddi_create_minor_node(gfx_dip, "card0", S_IFCHR, 0,
	    DDI_PSEUDO, 0) != DDI_SUCCESS) {
		error = ENXIO;
	} else if ((provider->gp_capabilities & GFX_CAP_RENDER) != 0 &&
	    ddi_create_minor_node(gfx_dip, "render0", S_IFCHR, 1,
	    DDI_PSEUDO, 0) != DDI_SUCCESS) {
		ddi_remove_minor_node(gfx_dip, "card0");
		error = ENXIO;
	} else {
		gfx_provider = provider;
	}
	mutex_exit(&gfx_lock);
	return (error);
}

int
gfx_provider_unregister(const gfx_provider_t *provider)
{
	mutex_enter(&gfx_lock);
	if (provider != gfx_provider) {
		mutex_exit(&gfx_lock);
		return (EINVAL);
	}
	ddi_remove_minor_node(gfx_dip, NULL);
	gfx_provider = NULL;
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);
	mutex_enter(&gfx_lock);
	gfx_dip = dip;
	mutex_exit(&gfx_lock);
	return (DDI_SUCCESS);
}

static int
gfx_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);
	mutex_enter(&gfx_lock);
	if (gfx_provider != NULL) {
		mutex_exit(&gfx_lock);
		return (DDI_FAILURE);
	}
	gfx_dip = NULL;
	mutex_exit(&gfx_lock);
	return (DDI_SUCCESS);
}

static int
gfx_getinfo(dev_info_t *dip, ddi_info_cmd_t cmd, void *arg, void **result)
{
	if (cmd == DDI_INFO_DEVT2DEVINFO) {
		*result = gfx_dip;
		return (DDI_SUCCESS);
	}
	if (cmd == DDI_INFO_DEVT2INSTANCE) {
		*result = (void *)0;
		return (DDI_SUCCESS);
	}
	return (DDI_FAILURE);
}

static int
gfx_open(dev_t *devp, int flag, int otyp, cred_t *credp)
{
	if (otyp != OTYP_CHR || (flag & FEXCL) != 0)
		return (EINVAL);
	mutex_enter(&gfx_lock);
	if (gfx_provider == NULL ||
	    gfx_node_info(getminor(*devp), NULL, NULL) != 0) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_close(dev_t dev, int flag, int otyp, cred_t *credp)
{
	return (0);
}

static int
gfx_ioctl(dev_t dev, int cmd, intptr_t arg, int mode, cred_t *cr, int *rvalp)
{
	gfx_ioc_query_t query;

	if (cmd != GFX_IOC_QUERY)
		return (ENOTTY);
	mutex_enter(&gfx_lock);
	if (gfx_provider == NULL) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	if (gfx_node_info(getminor(dev), &query.giq_node_type,
	    &query.giq_node_capabilities) != 0) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	query.giq_size = sizeof (query);
	query.giq_version = GFX_UAPI_VERSION;
	query.giq_capabilities = gfx_provider->gp_capabilities;
	(void) strlcpy(query.giq_provider, gfx_provider->gp_name,
	    sizeof (query.giq_provider));
	mutex_exit(&gfx_lock);
	if (ddi_copyout(&query, (void *)arg, sizeof (query), mode) != 0)
		return (EFAULT);
	return (0);
}

/*
 * Keep the minor-to-node mapping in one place until the core grows a device
 * registry.  A node is published only when its capability is present.
 */
static int
gfx_node_info(minor_t minor, uint32_t *typep, uint32_t *capabilitiesp)
{
	if (minor == 0 && (gfx_provider->gp_capabilities & GFX_CAP_DISPLAY) != 0) {
		if (typep != NULL)
			*typep = GFX_NODE_CARD;
		if (capabilitiesp != NULL)
			*capabilitiesp = GFX_CAP_DISPLAY;
		return (0);
	}
	if (minor == 1 && (gfx_provider->gp_capabilities & GFX_CAP_RENDER) != 0) {
		if (typep != NULL)
			*typep = GFX_NODE_RENDER;
		if (capabilitiesp != NULL)
			*capabilitiesp = GFX_CAP_RENDER;
		return (0);
	}
	return (ENXIO);
}
