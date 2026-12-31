/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Preliminary Intel Kaby Lake igfx probe driver (Gate F).
 *
 * This compile-only bring-up stage validates the exact PCI allowlist, maps
 * the device BAR resources through DDI and logs the discovered identity.
 * It deliberately does not program the GPU or display engine, register gfx
 * provider roles or publish device nodes yet.  The probe maps only bounded
 * windows of the MMIO BARs so future attach work can grow into the full
 * resource map without changing the discovery/rollback structure.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/devops.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/cmn_err.h>
#include <sys/pci.h>

#define	IGFX_VENDOR_ID		0x8086
#define	IGFX_DEVICE_ID		0x5912
#define	IGFX_BAR_COUNT		3
#define	IGFX_BAR_GTTMMADR	0
#define	IGFX_BAR_GMADR		1
#define	IGFX_BAR_IOBAR		2
#define	IGFX_PROBE_MAP_LEN	4096

typedef struct igfx_state {
	dev_info_t	*is_dip;
	ddi_acc_handle_t is_cfg;
	ddi_acc_handle_t is_bar[IGFX_BAR_COUNT];
	caddr_t		is_bar_base[IGFX_BAR_COUNT];
	off_t		is_bar_size[IGFX_BAR_COUNT];
	off_t		is_bar_map_len[IGFX_BAR_COUNT];
	uint32_t	is_bar_mapped;
	uint16_t	is_vendor;
	uint16_t	is_device;
	uint16_t	is_subsys_vendor;
	uint16_t	is_subsys;
	uint8_t		is_revision;
} igfx_state_t;

static void *igfx_state;

static const uint_t igfx_bar_rnumber[IGFX_BAR_COUNT] = {
	1,	/* BAR0 GTTMMADR */
	2,	/* BAR2 GMADR */
	3	/* BAR4 IOBAR */
};

static const off_t igfx_bar_expected[IGFX_BAR_COUNT] = {
	0x01000000,	/* 16 MiB */
	0x10000000,	/* 256 MiB */
	0x40		/* 64 bytes */
};

static int igfx_attach(dev_info_t *, ddi_attach_cmd_t);
static int igfx_detach(dev_info_t *, ddi_detach_cmd_t);

static struct dev_ops igfx_ops = {
	DEVO_REV, 0, ddi_no_info, nulldev, nulldev, igfx_attach, igfx_detach,
	nodev, NULL, NULL, NULL, ddi_quiesce_not_needed
};

static struct modldrv modldrv = {
	&mod_driverops, "Intel Kaby Lake igfx probe (Gate F)", &igfx_ops
};

static struct modlinkage modlinkage = {
	MODREV_1, { &modldrv, NULL }
};

int
_init(void)
{
	int error;

	error = ddi_soft_state_init(&igfx_state, sizeof (igfx_state_t), 0);
	if (error != 0)
		return (error);
	error = mod_install(&modlinkage);
	if (error != 0)
		ddi_soft_state_fini(&igfx_state);
	return (error);
}

int
_fini(void)
{
	int error;

	error = mod_remove(&modlinkage);
	if (error == 0)
		ddi_soft_state_fini(&igfx_state);
	return (error);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}

static void
igfx_release(igfx_state_t *st)
{
	int i;

	for (i = IGFX_BAR_COUNT - 1; i >= 0; i--) {
		if ((st->is_bar_mapped & (1U << i)) == 0)
			continue;
		ddi_regs_map_free(&st->is_bar[i]);
		st->is_bar[i] = NULL;
		st->is_bar_base[i] = NULL;
		st->is_bar_size[i] = 0;
		st->is_bar_map_len[i] = 0;
		st->is_bar_mapped &= ~(1U << i);
	}
	if (st->is_cfg != NULL) {
		pci_config_teardown(&st->is_cfg);
		st->is_cfg = NULL;
	}
}

static int
igfx_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	ddi_device_acc_attr_t attr = {
		DDI_DEVICE_ATTR_V0,
		DDI_NEVERSWAP_ACC,
		DDI_STRICTORDER_ACC,
		DDI_CAUTIOUS_ACC
	};
	igfx_state_t *st;
	off_t size;
	off_t map_len;
	caddr_t base;
	int instance;
	int nregs;
	int i;

	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);

	instance = ddi_get_instance(dip);
	if (ddi_soft_state_zalloc(igfx_state, instance) != DDI_SUCCESS)
		return (DDI_FAILURE);
	st = ddi_get_soft_state(igfx_state, instance);
	if (st == NULL) {
		ddi_soft_state_free(igfx_state, instance);
		return (DDI_FAILURE);
	}
	st->is_dip = dip;

	if (pci_config_setup(dip, &st->is_cfg) != DDI_SUCCESS) {
		cmn_err(CE_WARN, "igfx: pci_config_setup failed");
		goto fail;
	}
	st->is_vendor = pci_config_get16(st->is_cfg, PCI_CONF_VENID);
	st->is_device = pci_config_get16(st->is_cfg, PCI_CONF_DEVID);
	st->is_subsys_vendor = pci_config_get16(st->is_cfg,
	    PCI_CONF_SUBVENID);
	st->is_subsys = pci_config_get16(st->is_cfg, PCI_CONF_SUBSYSID);
	st->is_revision = pci_config_get8(st->is_cfg, PCI_CONF_REVID);

	if (st->is_vendor != IGFX_VENDOR_ID ||
	    st->is_device != IGFX_DEVICE_ID) {
		cmn_err(CE_WARN,
		    "igfx: unsupported device %x:%x (expected %x:%x)",
		    st->is_vendor, st->is_device, IGFX_VENDOR_ID,
		    IGFX_DEVICE_ID);
		goto fail;
	}

	if (ddi_dev_nregs(dip, &nregs) != DDI_SUCCESS ||
	    nregs < IGFX_BAR_COUNT + 1) {
		cmn_err(CE_WARN, "igfx: unexpected register count %d", nregs);
		goto fail;
	}

	for (i = 0; i < IGFX_BAR_COUNT; i++) {
		if (ddi_dev_regsize(dip, igfx_bar_rnumber[i], &size) !=
		    DDI_SUCCESS) {
			cmn_err(CE_WARN, "igfx: cannot size BAR index %d",
			    i);
			goto fail;
		}
		if (size != igfx_bar_expected[i]) {
			cmn_err(CE_WARN,
			    "igfx: BAR index %d size 0x%lx, expected 0x%lx",
			    i, (ulong_t)size,
			    (ulong_t)igfx_bar_expected[i]);
			goto fail;
		}
		st->is_bar_size[i] = size;
		map_len = size < IGFX_PROBE_MAP_LEN ? size :
		    IGFX_PROBE_MAP_LEN;
		if (ddi_regs_map_setup(dip, igfx_bar_rnumber[i], &base, 0,
		    map_len, &attr, &st->is_bar[i]) != DDI_SUCCESS) {
			cmn_err(CE_WARN, "igfx: cannot map BAR index %d",
			    i);
			goto fail;
		}
		st->is_bar_base[i] = base;
		st->is_bar_map_len[i] = map_len;
		st->is_bar_mapped |= 1U << i;
	}

	cmn_err(CE_NOTE,
	    "igfx: probe %x:%x subsystem %x:%x rev %x "
	    "BAR0=0x%lx BAR2=0x%lx BAR4=0x%lx",
	    st->is_vendor, st->is_device, st->is_subsys_vendor,
	    st->is_subsys, st->is_revision,
	    (ulong_t)st->is_bar_size[IGFX_BAR_GTTMMADR],
	    (ulong_t)st->is_bar_size[IGFX_BAR_GMADR],
	    (ulong_t)st->is_bar_size[IGFX_BAR_IOBAR]);

	return (DDI_SUCCESS);

fail:
	igfx_release(st);
	ddi_soft_state_free(igfx_state, instance);
	return (DDI_FAILURE);
}

static int
igfx_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	igfx_state_t *st;
	int instance;

	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);

	instance = ddi_get_instance(dip);
	st = ddi_get_soft_state(igfx_state, instance);
	if (st == NULL)
		return (DDI_FAILURE);

	igfx_release(st);
	ddi_soft_state_free(igfx_state, instance);
	return (DDI_SUCCESS);
}
