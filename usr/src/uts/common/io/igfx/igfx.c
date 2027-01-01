/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Preliminary Intel Kaby Lake igfx driver (Gate F).
 *
 * This restricted bring-up driver validates the exact PCI allowlist, maps
 * the device BAR resources through DDI, exercises Gen9 forcewake/status
 * reads and has a property-gated internal blitter self-test.  With
 * bringup_provider=1 it also registers a restricted accelerator provider
 * role and accelerator-owned system-memory domain with gdi, and executes
 * restricted core BO jobs through dynamically allocated GGTT windows or
 * persistent per-VM 3-level PPGTT page tables with interrupt-driven
 * completion.  Restricted accelerator reset, wedged-role rejection and
 * engine-fault recovery are implemented.  The display provider supports the
 * restricted HDMIB/DDI B/transcoder A path, EDID mode discovery and explicit
 * progressive HDMI modesetting with DPLL1/DDI/pipe/plane programming and
 * AVI/GCP infoframes; selected-connector hotplug polling and connector-status
 * notifications are implemented, and connector display-audio/ELD capability
 * queries are exposed through gdi.  Visual console observation, HDMI audio
 * playback/audiohd integration and full GPUVM isolation/security remain
 * incomplete.  Unprivileged submission is advertised only for the restricted
 * kernel-built blitter command path with validated BO/VM mappings.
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
#include <sys/atomic.h>
#include <sys/list.h>
#include <sys/ddi_intr.h>
#include <sys/time.h>
#include <sys/stddef.h>

#include <sys/gdi/gdi.h>
#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_accel_provider.h>
#include <sys/gdi/gdi_display_provider.h>
#include <sys/gdi/gdi_memory_provider.h>
#include <sys/gdi/gdi_bo.h>

#include "igfx_reg.h"
#include "igfx_vbt.h"
#include "igfx_edid.h"

#define	IGFX_VENDOR_ID		0x8086
#define	IGFX_DEVICE_ID		0x5912
#define	IGFX_BAR_COUNT		3
#define	IGFX_BAR_GTTMMADR	0
#define	IGFX_BAR_GMADR		1
#define	IGFX_BAR_IOBAR		2
#define	IGFX_PROBE_MAP_LEN	4096
#define	IGFX_BAR0_MAP_LEN	0x01000000
#define	IGFX_FW_MAX_DOMAINS	3
#define	IGFX_EDID_SLAVE_ADDR	0x50U
#define	IGFX_GMBUS_POLL_USECS	100
#define	IGFX_GMBUS_POLL_COUNT	500
#define	IGFX_HDMI_PLL_DPLL1	1U
#define	IGFX_HDMI_REF_CLOCK_KHZ	24000U
#define	IGFX_HDMI_DIP_FIELDS	8U
#define	IGFX_HDMI_DDI_POLL_USECS	10
#define	IGFX_HDMI_DDI_POLL_COUNT	500
#define	IGFX_HDMI_PLL_POLL_USECS	100
#define	IGFX_HDMI_PLL_POLL_COUNT	50
#define	IGFX_HDMI_PIPE_POLL_USECS	100
#define	IGFX_HDMI_PIPE_POLL_COUNT	1000
#define	IGFX_HOTPLUG_POLL_USECS	2000000

typedef struct igfx_state igfx_state_t;
typedef struct igfx_vm igfx_vm_t;
typedef struct igfx_vm_mapping igfx_vm_mapping_t;
typedef struct igfx_display_work igfx_display_work_t;
typedef struct igfx_wrpll_params igfx_wrpll_params_t;

typedef struct igfx_ggtt_map {
	igfx_state_t	*igm_state;
	uint32_t	igm_base;
	uint32_t	igm_pages;
	uint64_t	*igm_saved;
	boolean_t	igm_mapped;
} igfx_ggtt_map_t;

typedef struct igfx_job {
	list_node_t	ij_link;
	igfx_state_t	*ij_state;
	uint64_t	ij_job_id;
	uint64_t	ij_bo_id;
	uint64_t	ij_bo_size;
	uint64_t	ij_vm_id;
	uint64_t	ij_vm_mapping_id;
	uint64_t	ij_vm_va;
	uint64_t	ij_vm_length;
	uint32_t	ij_vm_prot;
	caddr_t		ij_bo_kvaddr;
	uint32_t	ij_engine;
	uint32_t	ij_flags;
	boolean_t	ij_canceled;
	igfx_vm_t	*ij_vm;
	igfx_vm_mapping_t *ij_mapping;
} igfx_job_t;

struct igfx_wrpll_params {
	uint32_t	iwp_dco_integer;
	uint32_t	iwp_dco_fraction;
	uint32_t	iwp_qdiv_ratio;
	uint32_t	iwp_qdiv_mode;
	uint32_t	iwp_kdiv;
	uint32_t	iwp_pdiv;
	uint32_t	iwp_central_freq;
};

struct igfx_display_work {
	igfx_state_t	*idw_state;
	uint64_t	idw_commit_id;
	uint32_t	idw_plane_id;
	uint32_t	idw_head_id;
	uint32_t	idw_format;
	uint64_t	idw_bo_id;
	uint64_t	idw_bo_size;
	caddr_t		idw_bo_kvaddr;
	uint32_t	idw_width;
	uint32_t	idw_height;
	uint64_t	idw_stride;
	uint64_t	idw_offset;
	uint32_t	idw_flags;
	uint32_t	idw_mode_id;
	uint32_t	idw_pixel_clock_khz;
	uint32_t	idw_refresh_hz;
	uint32_t	idw_htotal;
	uint32_t	idw_hblank;
	uint32_t	idw_hsync_start;
	uint32_t	idw_hsync_end;
	uint32_t	idw_vtotal;
	uint32_t	idw_vblank;
	uint32_t	idw_vsync_start;
	uint32_t	idw_vsync_end;
	uint32_t	idw_sync_flags;
	uint32_t	idw_surf_pages;
	uint32_t	idw_pipe;
	uint32_t	idw_trans;
	uint32_t	idw_ddi;
	uint32_t	idw_pll;
	uint32_t	idw_connector;
	uint8_t		idw_avi_data[IGFX_HDMI_DIP_FIELDS * 4U];
	boolean_t	idw_canceled;
};

typedef struct igfx_display_regs {
	uint32_t	idr_dspcntr;
	uint32_t	idr_dspstride;
	uint32_t	idr_dspsize;
	uint32_t	idr_dsppos;
	uint32_t	idr_dspoffset;
	uint32_t	idr_dspaddr;
	uint32_t	idr_dspsurf;
	uint32_t	idr_htotal;
	uint32_t	idr_hblank;
	uint32_t	idr_hsync;
	uint32_t	idr_vtotal;
	uint32_t	idr_vblank;
	uint32_t	idr_vsync;
	uint32_t	idr_pipesrc;
	uint32_t	idr_pipeconf;
	uint32_t	idr_gamma_mode;
	uint32_t	idr_trans_clk_sel;
	uint32_t	idr_trans_ddi;
	uint32_t	idr_ddi_buf;
	uint32_t	idr_dpll_ctrl1;
	uint32_t	idr_dpll_ctrl2;
	uint32_t	idr_lcpll2;
	uint32_t	idr_dpll1_cfgcr1;
	uint32_t	idr_dpll1_cfgcr2;
	uint32_t	idr_chicken_trans;
	uint32_t	idr_ddi_trans_lo;
	uint32_t	idr_ddi_trans_hi;
	uint32_t	idr_balance_leg;
	uint32_t	idr_dip_ctl;
	uint32_t	idr_dip_avi[IGFX_HDMI_DIP_FIELDS];
	uint32_t	idr_dip_gcp;
	uint32_t	idr_aud_cfg;
	uint32_t	idr_aud_m_cts;
	uint32_t	idr_aud_pin_eld;
} igfx_display_regs_t;

struct igfx_state {
	dev_info_t	*is_dip;
	ddi_acc_handle_t is_cfg;
	ddi_acc_handle_t is_bar[IGFX_BAR_COUNT];
	caddr_t		is_bar_base[IGFX_BAR_COUNT];
	off_t		is_bar_size[IGFX_BAR_COUNT];
	off_t		is_bar_map_len[IGFX_BAR_COUNT];
	uint32_t	is_bar_mapped;
	kmutex_t	is_fw_lock;
	uint32_t	is_fw_ref[IGFX_FW_MAX_DOMAINS];
	uint16_t	is_vendor;
	uint16_t	is_device;
	uint16_t	is_subsys_vendor;
	uint16_t	is_subsys;
	uint8_t		is_revision;
	char		is_name[GDI_PROVIDER_NAME_MAX];
	char		is_mem_name[GDI_MEMORY_DOMAIN_NAME_MAX];
	char		is_display_mem_name[GDI_MEMORY_DOMAIN_NAME_MAX];
	gdi_engine_desc_t is_engine;
	gdi_accel_ops_t	is_accel_ops;
	gdi_accel_provider_t is_accel_provider;
	gdi_display_ops_t is_display_ops;
	gdi_display_provider_t is_display_provider;
	gdi_display_connector_desc_t
	    is_connectors[GDI_DISPLAY_MAX_CONNECTORS];
	gdi_display_head_desc_t is_heads[GDI_DISPLAY_MAX_HEADS];
	gdi_display_plane_desc_t is_planes[GDI_DISPLAY_MAX_PLANES];
	gdi_display_mode_desc_t
	    is_connector_modes[GDI_DISPLAY_MAX_CONNECTORS]
	    [GDI_DISPLAY_MAX_MODES];
	uint32_t	is_connector_mode_counts[GDI_DISPLAY_MAX_CONNECTORS];
	gdi_display_audio_desc_t
	    is_connector_audio[GDI_DISPLAY_MAX_CONNECTORS];
	uint8_t		is_connector_ddc[GDI_DISPLAY_MAX_CONNECTORS];
	uint32_t	is_connector_count;
	uint32_t	is_head_count;
	uint32_t	is_plane_count;
	uint32_t	is_connector_ddi[GDI_DISPLAY_V2_MAX_CONNECTORS];
	gdi_display_connector_v2_desc_t
	    is_connectors_v2[GDI_DISPLAY_V2_MAX_CONNECTORS];
	gdi_display_encoder_v2_desc_t
	    is_encoders_v2[GDI_DISPLAY_V2_MAX_ENCODERS];
	gdi_display_head_v2_desc_t
	    is_heads_v2[GDI_DISPLAY_V2_MAX_HEADS];
	gdi_display_plane_v2_desc_t
	    is_planes_v2[GDI_DISPLAY_V2_MAX_PLANES];
	gdi_display_mode_v2_desc_t
	    is_connector_modes_v2[GDI_DISPLAY_V2_MAX_CONNECTORS]
	    [GDI_DISPLAY_V2_MAX_MODES];
	uint32_t	is_connector_mode_counts_v2[
	    GDI_DISPLAY_V2_MAX_CONNECTORS];
	uint32_t	is_connector_count_v2;
	uint32_t	is_head_count_v2;
	uint32_t	is_plane_count_v2;
	uint32_t	is_active_pipe;
	uint32_t	is_active_trans;
	uint32_t	is_active_ddi;
	uint32_t	is_active_pll;
	int		is_active_connector;
	int		is_selected_connector;
	int		is_selected_ddi;
	boolean_t	is_display_path_ready;
	uint32_t	is_display_width;
	uint32_t	is_display_height;
	uint32_t	is_display_htotal;
	uint32_t	is_display_hblank;
	uint32_t	is_display_hsync;
	uint32_t	is_display_vtotal;
	uint32_t	is_display_vblank;
	uint32_t	is_display_vsync;
	uint32_t	is_display_pipesrc;
	uint32_t	is_display_pipeconf;
	uint32_t	is_display_dspcntr;
	uint32_t	is_display_ddi_buf;
	uint32_t	is_display_port_clk_sel;
	uint32_t	is_display_stride;
	uint32_t	is_display_surf;
	uint32_t	is_display_surf_pages;
	uint32_t	is_display_gamma_mode;
	uint32_t	is_display_trans_clk_sel;
	uint32_t	is_display_trans_ddi;
	uint32_t	is_display_dsp_stride;
	uint32_t	is_display_dsp_size;
	uint32_t	is_display_dsp_pos;
	uint32_t	is_display_dsp_offset;
	uint32_t	is_display_dsp_addr;
	uint32_t	is_display_restore_count;
	uint32_t	is_display_restore_fail_count;
	uint32_t	is_display_dpll_ctrl1;
	uint32_t	is_display_dpll_ctrl2;
	uint32_t	is_display_lcpll2;
	uint32_t	is_display_dpll1_cfgcr1;
	uint32_t	is_display_dpll1_cfgcr2;
	uint32_t	is_display_chicken_trans;
	uint32_t	is_display_ddi_trans_lo;
	uint32_t	is_display_ddi_trans_hi;
	uint32_t	is_display_balance_leg;
	uint32_t	is_display_dip_ctl;
	uint32_t	is_display_dip_avi[IGFX_HDMI_DIP_FIELDS];
	uint32_t	is_display_dip_gcp;
	uint32_t	is_display_aud_cfg;
	uint32_t	is_display_aud_m_cts;
	uint32_t	is_display_aud_pin_eld;
	uint64_t	*is_display_orig_ptes;
	kmutex_t	is_display_lock;
	boolean_t	is_scanout_active;
	uint64_t	is_scanout_commit;
	uint32_t	is_scanout_pixel_clock_khz;
	uint32_t	is_scanout_htotal;
	uint32_t	is_scanout_vtotal;
	uint32_t	is_scanout_frame_usecs;
	boolean_t	is_bringup_audio;
	boolean_t	is_audio_selftest;
	boolean_t	is_audio_selftest_done;
	boolean_t	is_audio_enabled;
	boolean_t	is_audio_regs_dirty;
	gdi_audio_config_t is_audio_config;
	uint32_t	is_audio_enable_count;
	uint32_t	is_audio_disable_count;
	uint32_t	is_audio_selftest_count;
	uint32_t	is_audio_selftest_fail_count;
	igfx_display_work_t *is_display_pending;
	ddi_taskq_t	*is_display_taskq;
	ddi_taskq_t	*is_hotplug_taskq;
	kcondvar_t	is_hotplug_cv;
	boolean_t	is_hotplug_stop;
	boolean_t	is_hotplug_retry;
	gdi_memory_domain_t is_memory_domain;
	gdi_memory_domain_t is_display_memory_domain;
	boolean_t	is_provider_registered;
	boolean_t	is_display_registered;
	boolean_t	is_memory_registered;
	boolean_t	is_display_memory_registered;
	ddi_taskq_t	*is_taskq;
	ddi_taskq_t	*is_irq_taskq;
	kmutex_t	is_job_lock;
	kmutex_t	is_engine_lock;
	kcondvar_t	is_job_cv;
	list_t		is_jobs;
	boolean_t	is_wedged;
	uint32_t	is_fault_count;
	uint32_t	is_reset_count;
	kmutex_t	is_vm_lock;
	list_t		is_vms;
	uint32_t	is_irq_seq;
	ddi_intr_handle_t is_intr_handle;
	uint_t		is_intr_pri;
	int		is_intr_type;
	boolean_t	is_intr_added;
	boolean_t	is_intr_enabled;
	boolean_t	is_intr_block;
	boolean_t	is_irq_active;
	kmutex_t	is_ggtt_lock;
	uint8_t		*is_ggtt_used;
	uint32_t	is_ggtt_pages;
	boolean_t	is_ggtt_ready;
};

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

typedef struct igfx_fw_domain {
	uint32_t	ifd_set;
	uint32_t	ifd_ack;
	const char	*ifd_name;
} igfx_fw_domain_t;

static const igfx_fw_domain_t igfx_fw_domains[] = {
	{ IGFX_FW_SET_GT, IGFX_FW_ACK_GT, "gt" },
	{ IGFX_FW_SET_RENDER, IGFX_FW_ACK_RENDER, "render" },
	{ IGFX_FW_SET_MEDIA, IGFX_FW_ACK_MEDIA, "media" }
};
#define	IGFX_FW_DOMAIN_COUNT	\
	(sizeof (igfx_fw_domains) / sizeof (igfx_fw_domains[0]))

static int igfx_accel_submit_job(void *, const gdi_accel_job_desc_t *);
static void igfx_accel_cancel(void *, uint64_t);
static int igfx_accel_reset(void *, uint32_t);
static void igfx_job_worker(void *);
static void igfx_irq_worker(void *);
static uint_t igfx_intr_handler(caddr_t, caddr_t);
static void igfx_irq_teardown(igfx_state_t *);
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

static uint32_t
igfx_mmio_read32(igfx_state_t *st, uint32_t reg)
{
	return (ddi_get32(st->is_bar[IGFX_BAR_GTTMMADR],
	    (uint32_t *)(uintptr_t)(st->is_bar_base[IGFX_BAR_GTTMMADR] +
	    reg)));
}

static uint16_t
igfx_mmio_read16(igfx_state_t *st, uint32_t reg)
{
	return (ddi_get16(st->is_bar[IGFX_BAR_GTTMMADR],
	    (uint16_t *)(uintptr_t)(st->is_bar_base[IGFX_BAR_GTTMMADR] +
	    reg)));
}

static void
igfx_mmio_write32(igfx_state_t *st, uint32_t reg, uint32_t val)
{
	ddi_put32(st->is_bar[IGFX_BAR_GTTMMADR],
	    (uint32_t *)(uintptr_t)(st->is_bar_base[IGFX_BAR_GTTMMADR] +
	    reg), val);
}

static uint32_t
igfx_pipe_htotal(uint32_t pipe)
{
	return (0x60000U + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_hblank(uint32_t pipe)
{
	return (0x60004U + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_hsync(uint32_t pipe)
{
	return (0x60008U + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_vtotal(uint32_t pipe)
{
	return (0x6000cU + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_vblank(uint32_t pipe)
{
	return (0x60010U + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_vsync(uint32_t pipe)
{
	return (0x60014U + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_pipesrc(uint32_t pipe)
{
	return (0x6001cU + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_pipeconf(uint32_t pipe)
{
	return (0x70008U + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_plane(uint32_t pipe, uint32_t base)
{
	return (base + pipe * 0x1000U);
}

static uint32_t
igfx_pipe_gamma(uint32_t pipe)
{
	return (pipe == 0 ? 0x4a480U : 0x4ac80U);
}

static uint32_t
igfx_pipe_dspcntr(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x70180U));
}

static uint32_t
igfx_pipe_dspaddr(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x70184U));
}

static uint32_t
igfx_pipe_dspstride(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x70188U));
}

static uint32_t
igfx_pipe_dsppos(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x7018cU));
}

static uint32_t
igfx_pipe_dspsize(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x70190U));
}

static uint32_t
igfx_pipe_dspsurf(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x7019cU));
}

static uint32_t
igfx_pipe_dspoffset(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x701a4U));
}

static uint32_t
igfx_pipe_dspsurflive(uint32_t pipe)
{
	return (igfx_pipe_plane(pipe, 0x701acU));
}

static int
igfx_display_pipe_off(igfx_state_t *st, boolean_t wait)
{
	uint32_t v;
	uint32_t reg;
	int i;

	reg = igfx_pipe_pipeconf(st->is_active_pipe);
	v = igfx_mmio_read32(st, reg);
	if ((v & IGFX_PIPECONF_ENABLE) != 0) {
		igfx_mmio_write32(st, reg, v & ~IGFX_PIPECONF_ENABLE);
		(void) igfx_mmio_read32(st, reg);
	}
	if (!wait)
		return (0);
	for (i = 0; i < IGFX_HDMI_PIPE_POLL_COUNT; i++) {
		v = igfx_mmio_read32(st, reg);
		if ((v & IGFX_PIPECONF_STATE_ENABLE) == 0)
			return (0);
		drv_usecwait(IGFX_HDMI_PIPE_POLL_USECS);
	}
	cmn_err(CE_WARN, "igfx: display pipe %c off timeout pipeconf=0x%x",
	    'A' + st->is_active_pipe, igfx_mmio_read32(st, reg));
	return (-1);
}

static int
igfx_fw_wait_ack(igfx_state_t *st, const igfx_fw_domain_t *d,
    uint32_t bit, boolean_t set)
{
	int i;

	for (i = 0; i < IGFX_FW_POLL_MAX; i++) {
		uint32_t ack = igfx_mmio_read32(st, d->ifd_ack);
		boolean_t is_set = (ack & bit) != 0;

		if (is_set == set)
			return (0);
		drv_usecwait(IGFX_FW_POLL_USECS);
	}
	cmn_err(CE_WARN, "igfx: forcewake %s ack %s timeout (ack=0x%x)",
	    d->ifd_name, set ? "set" : "clear",
	    igfx_mmio_read32(st, d->ifd_ack));
	return (-1);
}

static int
igfx_fw_get(igfx_state_t *st, int idx)
{
	const igfx_fw_domain_t *d = &igfx_fw_domains[idx];
	int rc = 0;

	ASSERT(idx >= 0 && idx < (int)IGFX_FW_DOMAIN_COUNT);
	mutex_enter(&st->is_fw_lock);
	if (st->is_fw_ref[idx] > 0) {
		st->is_fw_ref[idx]++;
		mutex_exit(&st->is_fw_lock);
		return (0);
	}
	if (igfx_fw_wait_ack(st, d, IGFX_FW_KERNEL, B_FALSE) != 0) {
		rc = -1;
		goto out;
	}
	igfx_mmio_write32(st, d->ifd_set,
	    IGFX_FW_MASKED_SET(IGFX_FW_KERNEL));
	if (igfx_fw_wait_ack(st, d, IGFX_FW_KERNEL, B_TRUE) != 0) {
		igfx_mmio_write32(st, d->ifd_set,
		    IGFX_FW_MASKED_CLEAR(IGFX_FW_KERNEL));
		rc = -1;
		goto out;
	}
	st->is_fw_ref[idx] = 1;
out:
	mutex_exit(&st->is_fw_lock);
	return (rc);
}

static void
igfx_fw_put(igfx_state_t *st, int idx)
{
	const igfx_fw_domain_t *d = &igfx_fw_domains[idx];

	ASSERT(idx >= 0 && idx < (int)IGFX_FW_DOMAIN_COUNT);
	mutex_enter(&st->is_fw_lock);
	if (st->is_fw_ref[idx] == 0) {
		mutex_exit(&st->is_fw_lock);
		return;
	}
	if (--st->is_fw_ref[idx] > 0) {
		mutex_exit(&st->is_fw_lock);
		return;
	}
	igfx_mmio_write32(st, d->ifd_set,
	    IGFX_FW_MASKED_CLEAR(IGFX_FW_KERNEL));
	(void) igfx_fw_wait_ack(st, d, IGFX_FW_KERNEL, B_FALSE);
	mutex_exit(&st->is_fw_lock);
}

static void
igfx_fw_release_all(igfx_state_t *st)
{
	int i;

	for (i = (int)IGFX_FW_DOMAIN_COUNT - 1; i >= 0; i--)
		igfx_fw_put(st, i);
}

static void
igfx_irq_worker(void *arg)
{
	igfx_state_t *st = arg;

	mutex_enter(&st->is_job_lock);
	st->is_irq_seq++;
	cv_broadcast(&st->is_job_cv);
	mutex_exit(&st->is_job_lock);
}

static uint_t
igfx_intr_handler(caddr_t arg1, caddr_t arg2)
{
	igfx_state_t *st = (igfx_state_t *)arg1;
	uint32_t iir;

	(void) arg2;
	iir = igfx_mmio_read32(st, IGFX_GEN8_GT_IIR0);
	if ((iir & IGFX_GT_BCS_USER_IRQ) == 0)
		return (DDI_INTR_UNCLAIMED);
	igfx_mmio_write32(st, IGFX_GEN8_GT_IIR0, iir);
	if (st->is_irq_taskq != NULL) {
		(void) ddi_taskq_dispatch(st->is_irq_taskq,
		    igfx_irq_worker, st, DDI_NOSLEEP);
	}
	return (DDI_INTR_CLAIMED);
}

static int
igfx_irq_hw_enable(igfx_state_t *st)
{
	int i;

	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0) {
			igfx_fw_release_all(st);
			return (-1);
		}
	}
	/*
	 * Mask and clear display/PCH interrupt sources; only the GT BCS
	 * user interrupt is handled by this restricted driver.  A pending
	 * GMBUS/display interrupt would otherwise be delivered as an
	 * unclaimed MSI and can interfere with GT interrupt delivery.
	 */
	igfx_mmio_write32(st, IGFX_DEIMR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_DEIIR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_DEIER, 0);
	igfx_mmio_write32(st, IGFX_SDEIMR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_SDEIIR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_SDEIER, 0);
	igfx_mmio_write32(st, IGFX_RING_IMR(IGFX_BLT_MMIO_BASE),
	    ~IGFX_GT_BCS_USER_IRQ);
	igfx_mmio_write32(st, IGFX_GEN8_GT_IIR0, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_GEN8_GT_IER0, IGFX_GT_BCS_USER_IRQ);
	igfx_mmio_write32(st, IGFX_GEN8_GT_IMR0, ~IGFX_GT_BCS_USER_IRQ);
	igfx_mmio_write32(st, IGFX_GEN8_MASTER_IRQ,
	    IGFX_GEN8_MASTER_IRQ_CONTROL);
	(void) igfx_mmio_read32(st, IGFX_GEN8_GT_IIR0);
	igfx_fw_release_all(st);
	return (0);
}

static void
igfx_irq_hw_disable(igfx_state_t *st)
{
	int i;

	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0) {
			igfx_fw_release_all(st);
			return;
		}
	}
	igfx_mmio_write32(st, IGFX_RING_IMR(IGFX_BLT_MMIO_BASE), 0xffffffffU);
	igfx_mmio_write32(st, IGFX_GEN8_GT_IER0, 0);
	igfx_mmio_write32(st, IGFX_GEN8_GT_IMR0, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_GEN8_GT_IIR0, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_DEIMR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_DEIIR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_DEIER, 0);
	igfx_mmio_write32(st, IGFX_SDEIMR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_SDEIIR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_SDEIER, 0);
	igfx_fw_release_all(st);
}

static int
igfx_irq_setup(igfx_state_t *st)
{
	int types = 0;
	int actual = 0;
	int rc;
	ddi_intr_handle_t h = NULL;

	rc = ddi_intr_get_supported_types(st->is_dip, &types);
	if (rc != DDI_SUCCESS) {
		cmn_err(CE_WARN, "igfx: intr supported types failed rc=%d",
		    rc);
		return (-1);
	}
	if ((types & DDI_INTR_TYPE_MSI) != 0) {
		rc = ddi_intr_alloc(st->is_dip, &h, DDI_INTR_TYPE_MSI, 0,
		    1, &actual, DDI_INTR_ALLOC_NORMAL);
		if (rc == DDI_SUCCESS && actual >= 1) {
			st->is_intr_type = DDI_INTR_TYPE_MSI;
		} else {
			cmn_err(CE_WARN,
			    "igfx: MSI alloc failed rc=%d actual=%d",
			    rc, actual);
			if (h != NULL)
				(void) ddi_intr_free(h);
			h = NULL;
		}
	} else {
		cmn_err(CE_WARN, "igfx: MSI not supported types=0x%x",
		    types);
	}
	if (h == NULL && (types & DDI_INTR_TYPE_FIXED) != 0) {
		rc = ddi_intr_alloc(st->is_dip, &h, DDI_INTR_TYPE_FIXED,
		    0, 1, &actual, DDI_INTR_ALLOC_NORMAL);
		if (rc == DDI_SUCCESS && actual >= 1) {
			st->is_intr_type = DDI_INTR_TYPE_FIXED;
		} else {
			cmn_err(CE_WARN,
			    "igfx: fixed intr alloc failed rc=%d actual=%d",
			    rc, actual);
			if (h != NULL)
				(void) ddi_intr_free(h);
			h = NULL;
		}
	}
	if (h == NULL)
		return (-1);
	st->is_intr_handle = h;
	rc = ddi_intr_get_pri(h, &st->is_intr_pri);
	if (rc != DDI_SUCCESS) {
		cmn_err(CE_WARN, "igfx: intr get_pri failed rc=%d", rc);
		goto fail;
	}
	rc = ddi_intr_add_handler(h, igfx_intr_handler, st, NULL);
	if (rc != DDI_SUCCESS) {
		cmn_err(CE_WARN, "igfx: intr add_handler failed rc=%d", rc);
		goto fail;
	}
	st->is_intr_added = B_TRUE;
	{
		int cap = 0;

		rc = ddi_intr_get_cap(h, &cap);
		if (rc != DDI_SUCCESS) {
			cmn_err(CE_WARN, "igfx: intr get_cap failed rc=%d",
			    rc);
			goto fail;
		}
		st->is_intr_block = (cap & DDI_INTR_FLAG_BLOCK) != 0;
	}
	if (st->is_intr_block) {
		rc = ddi_intr_block_enable(&st->is_intr_handle, 1);
	} else {
		rc = ddi_intr_enable(h);
	}
	if (rc != DDI_SUCCESS) {
		cmn_err(CE_WARN,
		    "igfx: intr enable failed rc=%d block=%d",
		    rc, st->is_intr_block);
		goto fail;
	}
	st->is_intr_enabled = B_TRUE;
	if (igfx_irq_hw_enable(st) != 0) {
		cmn_err(CE_WARN, "igfx: intr hw enable failed");
		goto fail;
	}
	st->is_irq_active = B_TRUE;
	cmn_err(CE_NOTE, "igfx: using %s interrupt",
	    st->is_intr_type == DDI_INTR_TYPE_MSI ? "MSI" : "fixed");
	return (0);
fail:
	igfx_irq_teardown(st);
	return (-1);
}

static void
igfx_irq_teardown(igfx_state_t *st)
{
	if (st->is_intr_enabled) {
		if (st->is_intr_block) {
			(void) ddi_intr_block_disable(&st->is_intr_handle, 1);
		} else {
			(void) ddi_intr_disable(st->is_intr_handle);
		}
		st->is_intr_enabled = B_FALSE;
	}
	if (st->is_intr_handle != NULL)
		igfx_irq_hw_disable(st);
	st->is_irq_active = B_FALSE;
	if (st->is_intr_added) {
		(void) ddi_intr_remove_handler(st->is_intr_handle);
		st->is_intr_added = B_FALSE;
	}
	if (st->is_intr_handle != NULL) {
		(void) ddi_intr_free(st->is_intr_handle);
		st->is_intr_handle = NULL;
	}
}

typedef struct igfx_dma_buf {
	ddi_dma_handle_t	idb_handle;
	ddi_acc_handle_t	idb_acc;
	caddr_t			idb_vaddr;
	size_t			idb_len;
	ddi_dma_cookie_t	idb_cookie;
	uint_t			idb_cookie_count;
	boolean_t		idb_bound;
	boolean_t		idb_mapped;
} igfx_dma_buf_t;

static ddi_dma_attr_t igfx_dma_attr = {
	DMA_ATTR_V0,
	0,
	0x000000ffffffffffULL,
	0x00000000ffffffffULL,
	4096,
	0xfff,
	1,
	0x00000000ffffffffULL,
	0x00000000ffffffffULL,
	1,
	4096,
	0
};

static ddi_dma_attr_t igfx_bo_dma_attr = {
	DMA_ATTR_V0,
	0,
	0x000000ffffffffffULL,
	0x00000000ffffffffULL,
	4096,
	0xfff,
	1,
	0x00000000ffffffffULL,
	0x00000000ffffffffULL,
	IGFX_DISPLAY_MAX_PAGES,
	4096,
	0
};

static ddi_device_acc_attr_t igfx_dma_acc_attr = {
	DDI_DEVICE_ATTR_V0,
	DDI_NEVERSWAP_ACC,
	DDI_STRICTORDER_ACC,
	DDI_FLAGERR_ACC
};

static void
igfx_dma_free(igfx_dma_buf_t *buf)
{
	if (buf->idb_bound) {
		(void) ddi_dma_unbind_handle(buf->idb_handle);
		buf->idb_bound = B_FALSE;
	}
	if (buf->idb_mapped) {
		ddi_dma_mem_free(&buf->idb_acc);
		buf->idb_acc = NULL;
		buf->idb_vaddr = NULL;
		buf->idb_mapped = B_FALSE;
	}
	if (buf->idb_handle != NULL) {
		ddi_dma_free_handle(&buf->idb_handle);
		buf->idb_handle = NULL;
	}
}

static int
igfx_dma_alloc_flags(igfx_state_t *st, size_t size, igfx_dma_buf_t *buf,
    boolean_t can_sleep)
{
	ddi_dma_cookie_t cookie;
	uint_t count;
	int (*wait)(caddr_t) = can_sleep ? DDI_DMA_SLEEP :
	    DDI_DMA_DONTWAIT;
	int rc;

	(void) memset(buf, 0, sizeof (*buf));
	rc = ddi_dma_alloc_handle(st->is_dip, &igfx_dma_attr, wait, NULL,
	    &buf->idb_handle);
	if (rc != DDI_SUCCESS) {
		if (can_sleep)
			cmn_err(CE_WARN,
			    "igfx: dma alloc handle failed (%d)", rc);
		return (-1);
	}
	rc = ddi_dma_mem_alloc(buf->idb_handle, size, &igfx_dma_acc_attr,
	    DDI_DMA_CONSISTENT | IOMEM_DATA_UNCACHED, wait, NULL,
	    &buf->idb_vaddr, &buf->idb_len, &buf->idb_acc);
	if (rc != DDI_SUCCESS) {
		if (can_sleep)
			cmn_err(CE_WARN,
			    "igfx: dma mem alloc failed (%d)", rc);
		igfx_dma_free(buf);
		return (-1);
	}
	buf->idb_mapped = B_TRUE;
	rc = ddi_dma_addr_bind_handle(buf->idb_handle, NULL,
	    buf->idb_vaddr, buf->idb_len,
	    DDI_DMA_RDWR | DDI_DMA_CONSISTENT, wait, NULL,
	    &cookie, &count);
	if (rc != DDI_DMA_MAPPED) {
		if (can_sleep)
			cmn_err(CE_WARN, "igfx: dma bind failed (%d)", rc);
		igfx_dma_free(buf);
		return (-1);
	}
	buf->idb_bound = B_TRUE;
	if (count != 1 || cookie.dmac_size < size) {
		if (can_sleep)
			cmn_err(CE_WARN,
			    "igfx: DMA not contiguous count=%u size=0x%lx "
			    "need=0x%lx", count,
			    (ulong_t)cookie.dmac_size, (ulong_t)size);
		igfx_dma_free(buf);
		return (-1);
	}
	buf->idb_cookie = cookie;
	buf->idb_cookie_count = count;
	return (0);
}

static int
igfx_dma_alloc(igfx_state_t *st, size_t size, igfx_dma_buf_t *buf)
{
	return (igfx_dma_alloc_flags(st, size, buf, B_TRUE));
}

static uint64_t
igfx_ggtt_read64(igfx_state_t *st, uint32_t pte_off)
{
	uint64_t lo = igfx_mmio_read32(st, pte_off);
	uint64_t hi = igfx_mmio_read32(st, pte_off + 4);

	return (lo | (hi << 32));
}

static void
igfx_ggtt_write64(igfx_state_t *st, uint32_t pte_off, uint64_t val)
{
	igfx_mmio_write32(st, pte_off, (uint32_t)val);
	igfx_mmio_write32(st, pte_off + 4, (uint32_t)(val >> 32));
}

static void
igfx_ggtt_invalidate(igfx_state_t *st)
{
	igfx_mmio_write32(st, IGFX_GGTT_FLUSH, IGFX_GGTT_FLUSH_EN);
	(void) igfx_mmio_read32(st, IGFX_GGTT_FLUSH);
}

static void
igfx_mark_wedged(igfx_state_t *st, const char *reason)
{
	boolean_t was_wedged;

	mutex_enter(&st->is_job_lock);
	was_wedged = st->is_wedged;
	st->is_wedged = B_TRUE;
	mutex_exit(&st->is_job_lock);
	if (!was_wedged)
		cmn_err(CE_WARN, "igfx: accelerator wedged: %s", reason);
}

static int
igfx_blitter_reset(igfx_state_t *st)
{
	uint32_t base = IGFX_BLT_MMIO_BASE;
	uint32_t val;
	int i;

	igfx_mmio_write32(st, IGFX_GEN6_GDRST, IGFX_GEN6_GRDOM_BLT);
	for (i = 0; i < 1000; i++) {
		val = igfx_mmio_read32(st, IGFX_GEN6_GDRST);
		if ((val & IGFX_GEN6_GRDOM_BLT) == 0) {
			igfx_mmio_write32(st, IGFX_RING_EIR(base),
			    0xffffffffU);
			igfx_mmio_write32(st, IGFX_RING_EMR(base),
			    ~(uint32_t)1);
			igfx_mmio_write32(st, IGFX_GEN8_GT_IIR0,
			    0xffffffffU);
			return (0);
		}
		drv_usecwait(100);
	}
	cmn_err(CE_WARN, "igfx: blitter reset timeout gdrst=0x%x",
	    igfx_mmio_read32(st, IGFX_GEN6_GDRST));
	return (-1);
}

static int
igfx_engine_stop(igfx_state_t *st)
{
	uint32_t base = IGFX_BLT_MMIO_BASE;
	int i;

	igfx_mmio_write32(st, IGFX_RING_MI_MODE(base),
	    IGFX_MASKED_ENABLE(IGFX_RING_STOP));
	for (i = 0; i < 10000; i++) {
		if ((igfx_mmio_read32(st, IGFX_RING_MI_MODE(base)) &
		    IGFX_RING_MODE_IDLE) != 0)
			return (0);
		drv_usecwait(10);
	}
	cmn_err(CE_WARN,
	    "igfx: blitter did not stop mi_mode=0x%x head=0x%x tail=0x%x",
	    igfx_mmio_read32(st, IGFX_RING_MI_MODE(base)),
	    igfx_mmio_read32(st, IGFX_RING_HEAD(base)),
	    igfx_mmio_read32(st, IGFX_RING_TAIL(base)));
	if (igfx_blitter_reset(st) == 0) {
		cmn_err(CE_WARN, "igfx: blitter reset recovered engine");
		return (0);
	}
	return (-1);
}

static int
igfx_accel_reset(void *arg, uint32_t flags)
{
	igfx_state_t *st = arg;
	igfx_job_t *job;
	uint32_t i;
	int rc;

	if (st == NULL || (flags & ~GDI_RESET_FLAGS_MASK) != 0)
		return (EINVAL);
	mutex_enter(&st->is_job_lock);
	for (job = list_head(&st->is_jobs); job != NULL;
	    job = list_next(&st->is_jobs, job)) {
		job->ij_canceled = B_TRUE;
	}
	cv_broadcast(&st->is_job_cv);
	mutex_exit(&st->is_job_lock);
	if ((flags & GDI_RESET_FLAG_TEST_FAIL) != 0) {
		igfx_mark_wedged(st, "test reset failure");
		return (EIO);
	}
	/*
	 * Serialize reset against the job worker.  Cancellation above wakes
	 * an active blitter wait so the worker releases is_engine_lock before
	 * this reset touches the engine.
	 */
	mutex_enter(&st->is_engine_lock);
	for (i = 0; i < (uint32_t)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, (int)i) != 0) {
			while (i > 0) {
				i--;
				igfx_fw_put(st, (int)i);
			}
			mutex_exit(&st->is_engine_lock);
			igfx_mark_wedged(st, "forcewake failed during reset");
			return (EIO);
		}
	}
	rc = igfx_blitter_reset(st);
	for (i = 0; i < (uint32_t)IGFX_FW_DOMAIN_COUNT; i++)
		igfx_fw_put(st, (int)i);
	mutex_exit(&st->is_engine_lock);
	if (rc != 0) {
		igfx_mark_wedged(st, "blitter reset failed");
		return (EIO);
	}
	mutex_enter(&st->is_job_lock);
	st->is_wedged = B_FALSE;
	st->is_reset_count++;
	cmn_err(CE_NOTE, "igfx: accelerator reset ok count=%u faults=%u",
	    st->is_reset_count, st->is_fault_count);
	mutex_exit(&st->is_job_lock);
	return (0);
}

typedef struct igfx_dma_map {
	ddi_dma_handle_t idm_handle;
	boolean_t	idm_bound;
} igfx_dma_map_t;

static void
igfx_dma_map_free(igfx_dma_map_t *map)
{
	if (map->idm_bound) {
		(void) ddi_dma_unbind_handle(map->idm_handle);
		map->idm_bound = B_FALSE;
	}
	if (map->idm_handle != NULL) {
		ddi_dma_free_handle(&map->idm_handle);
		map->idm_handle = NULL;
	}
}

static int
igfx_dma_bind_pages_flags_max(igfx_state_t *st, caddr_t vaddr, size_t size,
    igfx_dma_map_t *map, uint64_t *pages, uint32_t *page_count,
    boolean_t can_sleep, uint32_t max_pages)
{
	const ddi_dma_cookie_t *cookie;
	uint64_t off;
	uint32_t want;
	uint32_t idx = 0;
	int (*wait)(caddr_t) = can_sleep ? DDI_DMA_SLEEP :
	    DDI_DMA_DONTWAIT;
	int nc;
	int i;
	int rc;

	(void) memset(map, 0, sizeof (*map));
	if (vaddr == NULL || size == 0 || (size & (PAGESIZE - 1)) != 0)
		return (-1);
	want = (uint32_t)(size / PAGESIZE);
	if (want == 0 || want > max_pages)
		return (-1);
	rc = ddi_dma_alloc_handle(st->is_dip, &igfx_bo_dma_attr,
	    wait, NULL, &map->idm_handle);
	if (rc != DDI_SUCCESS) {
		if (can_sleep)
			cmn_err(CE_WARN,
			    "igfx: BO dma alloc handle failed (%d)", rc);
		return (-1);
	}
	rc = ddi_dma_addr_bind_handle(map->idm_handle, NULL, vaddr, size,
	    DDI_DMA_RDWR | DDI_DMA_CONSISTENT, wait, NULL, NULL, NULL);
	if (rc != DDI_DMA_MAPPED) {
		if (can_sleep)
			cmn_err(CE_WARN,
			    "igfx: BO dma bind failed rc=%d size=0x%lx",
			    rc, (ulong_t)size);
		igfx_dma_map_free(map);
		return (-1);
	}
	map->idm_bound = B_TRUE;
	nc = ddi_dma_ncookies(map->idm_handle);
	if (nc <= 0)
		goto fail;
	for (i = 0; i < nc; i++) {
		cookie = ddi_dma_cookie_get(map->idm_handle, i);
		if (cookie == NULL ||
		    (cookie->dmac_laddress & (PAGESIZE - 1)) != 0 ||
		    (cookie->dmac_size & (PAGESIZE - 1)) != 0)
			goto fail;
		for (off = 0; off < cookie->dmac_size; off += PAGESIZE) {
			if (idx >= want)
				goto fail;
			pages[idx++] =
			    cookie->dmac_laddress + off;
		}
	}
	if (idx != want)
		goto fail;
	*page_count = want;
	return (0);
fail:
	igfx_dma_map_free(map);
	return (-1);
}

static int
igfx_dma_bind_pages_flags(igfx_state_t *st, caddr_t vaddr, size_t size,
    igfx_dma_map_t *map, uint64_t *pages, uint32_t *page_count,
    boolean_t can_sleep)
{
	return (igfx_dma_bind_pages_flags_max(st, vaddr, size, map, pages,
	    page_count, can_sleep, IGFX_GGTT_JOB_MAX_PAGES));
}

static int
igfx_dma_bind_pages(igfx_state_t *st, caddr_t vaddr, size_t size,
    igfx_dma_map_t *map, uint64_t *pages, uint32_t *page_count)
{
	return (igfx_dma_bind_pages_flags(st, vaddr, size, map, pages,
	    page_count, B_TRUE));
}

static uint32_t
igfx_ggtt_total_pages(igfx_state_t *st)
{
	off_t map_len = st->is_bar_map_len[IGFX_BAR_GTTMMADR];
	uint64_t pages;

	if (map_len <= IGFX_GGTT_PTE_OFFSET)
		return (0);
	pages = (uint64_t)(map_len - IGFX_GGTT_PTE_OFFSET) /
	    sizeof (uint64_t);
	/*
	 * GGTT addresses used by this restricted path are 32-bit byte
	 * addresses, so cap the managed table at 4 GiB (1M pages).
	 */
	if (pages > (1ULL << 20))
		pages = 1ULL << 20;
	if (pages <= 2 * (uint64_t)IGFX_GGTT_GUARD_PAGES)
		return (0);
	return ((uint32_t)pages);
}

static boolean_t
igfx_ggtt_page_used(const uint8_t *used, uint32_t page)
{
	return ((used[page >> 3] & (1U << (page & 7))) != 0);
}

static void
igfx_ggtt_set_used(uint8_t *used, uint32_t page)
{
	used[page >> 3] |= (uint8_t)(1U << (page & 7));
}

static void
igfx_ggtt_clear_used(uint8_t *used, uint32_t page)
{
	used[page >> 3] &= (uint8_t)~(1U << (page & 7));
}

static void
igfx_ggtt_scan(igfx_state_t *st, uint8_t *used, uint32_t total,
    uint32_t *used_count)
{
	uint32_t i;
	uint32_t count = 0;

	for (i = 0; i < total; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    i * (uint32_t)sizeof (uint64_t);
		uint64_t pte = igfx_ggtt_read64(st, off);

		/*
		 * Unused GGTT PTE slots are not guaranteed to read as zero
		 * after firmware handoff.  Treat only slots whose present bit
		 * is set as occupied so we never overwrite an active mapping;
		 * non-present slots can be safely saved, replaced and restored.
		 */
		if ((pte & IGFX_GGTT_PAGE_PRESENT) != 0) {
			igfx_ggtt_set_used(used, i);
			count++;
		}
	}
	for (i = 0; i < IGFX_GGTT_GUARD_PAGES; i++) {
		if (!igfx_ggtt_page_used(used, i)) {
			igfx_ggtt_set_used(used, i);
			count++;
		}
		if (!igfx_ggtt_page_used(used, total - 1 - i)) {
			igfx_ggtt_set_used(used, total - 1 - i);
			count++;
		}
	}
	*used_count = count;
}

static int
igfx_ggtt_ensure_init(igfx_state_t *st)
{
	uint32_t total;
	uint32_t used_count = 0;
	uint8_t *used;
	size_t bytes;
	boolean_t ready;

	total = igfx_ggtt_total_pages(st);
	if (total == 0)
		return (-1);
	mutex_enter(&st->is_ggtt_lock);
	if (st->is_ggtt_ready) {
		mutex_exit(&st->is_ggtt_lock);
		return (0);
	}
	mutex_exit(&st->is_ggtt_lock);

	bytes = (total + 7) / 8;
	used = kmem_zalloc(bytes, KM_SLEEP);
	if (used == NULL)
		return (-1);
	igfx_ggtt_scan(st, used, total, &used_count);

	mutex_enter(&st->is_ggtt_lock);
	if (!st->is_ggtt_ready) {
		st->is_ggtt_used = used;
		st->is_ggtt_pages = total;
		st->is_ggtt_ready = B_TRUE;
		used = NULL;
		cmn_err(CE_NOTE,
		    "igfx: ggtt allocator pages=%u reserved=%u",
		    total, used_count);
	}
	ready = st->is_ggtt_ready;
	mutex_exit(&st->is_ggtt_lock);
	if (used != NULL)
		kmem_free(used, bytes);
	return (ready ? 0 : -1);
}

static int
igfx_ggtt_alloc_locked(igfx_state_t *st, uint32_t count, uint32_t *base_out)
{
	uint32_t start = IGFX_GGTT_GUARD_PAGES;
	uint32_t end = st->is_ggtt_pages - IGFX_GGTT_GUARD_PAGES;
	uint32_t run = 0;
	uint32_t maxrun = 0;
	uint32_t i;

	if (count == 0 || count > IGFX_GGTT_MAX_MAP_PAGES ||
	    end <= start || count > end - start)
		return (-1);
	for (i = start; i < end; i++) {
		uint32_t j;

		if (igfx_ggtt_page_used(st->is_ggtt_used, i)) {
			run = 0;
			continue;
		}
		run++;
		if (run > maxrun)
			maxrun = run;
		if (run != count)
			continue;
		for (j = i + 1 - count; j <= i; j++)
			igfx_ggtt_set_used(st->is_ggtt_used, j);
		*base_out = (i + 1 - count) * 4096U;
		return (0);
	}
	cmn_err(CE_WARN,
	    "igfx: ggtt alloc failed count=%u max_free_run=%u pages=%u",
	    count, maxrun, st->is_ggtt_pages);
	return (-1);
}

static void
igfx_ggtt_release_locked(igfx_state_t *st, uint32_t base_page,
    uint32_t count)
{
	uint32_t i;

	for (i = 0; i < count; i++)
		igfx_ggtt_clear_used(st->is_ggtt_used, base_page + i);
}

static int
igfx_ggtt_map(igfx_state_t *st, const uint64_t *pages, uint32_t count,
    igfx_ggtt_map_t *map)
{
	uint32_t base = 0;
	uint32_t base_page;
	uint32_t i;
	uint64_t *saved;

	(void) memset(map, 0, sizeof (*map));
	map->igm_state = st;
	if (pages == NULL || count == 0 || count > IGFX_GGTT_MAX_MAP_PAGES)
		return (-1);
	if (igfx_ggtt_ensure_init(st) != 0)
		return (-1);
	saved = kmem_alloc(count * sizeof (uint64_t), KM_SLEEP);
	if (saved == NULL)
		return (-1);

	mutex_enter(&st->is_ggtt_lock);
	if (igfx_ggtt_alloc_locked(st, count, &base) != 0) {
		mutex_exit(&st->is_ggtt_lock);
		kmem_free(saved, count * sizeof (uint64_t));
		return (-1);
	}
	base_page = base / 4096U;
	for (i = 0; i < count; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    (base_page + i) * (uint32_t)sizeof (uint64_t);

		saved[i] = igfx_ggtt_read64(st, off);
		if ((saved[i] & IGFX_GGTT_PAGE_PRESENT) != 0) {
			igfx_ggtt_release_locked(st, base_page, count);
			mutex_exit(&st->is_ggtt_lock);
			kmem_free(saved, count * sizeof (uint64_t));
			cmn_err(CE_WARN,
			    "igfx: ggtt busy PTE conflict page=%u pte=0x%llx",
			    base_page + i, (u_longlong_t)saved[i]);
			return (-1);
		}
	}
	for (i = 0; i < count; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    (base_page + i) * (uint32_t)sizeof (uint64_t);

		igfx_ggtt_write64(st, off,
		    pages[i] | IGFX_GGTT_PAGE_PRESENT);
	}
	igfx_ggtt_invalidate(st);
	map->igm_base = base;
	map->igm_pages = count;
	map->igm_saved = saved;
	map->igm_mapped = B_TRUE;
	mutex_exit(&st->is_ggtt_lock);
	return (0);
}

static void
igfx_ggtt_unmap(igfx_state_t *st, igfx_ggtt_map_t *map)
{
	uint32_t base_page;
	uint32_t count;
	uint32_t i;
	uint64_t *saved;

	if (map == NULL || !map->igm_mapped)
		return;
	base_page = map->igm_base / 4096U;
	count = map->igm_pages;
	saved = map->igm_saved;

	mutex_enter(&st->is_ggtt_lock);
	for (i = 0; i < count; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    (base_page + i) * (uint32_t)sizeof (uint64_t);

		igfx_ggtt_write64(st, off, saved[i]);
	}
	igfx_ggtt_invalidate(st);
	igfx_ggtt_release_locked(st, base_page, count);
	map->igm_mapped = B_FALSE;
	map->igm_saved = NULL;
	mutex_exit(&st->is_ggtt_lock);
	kmem_free(saved, count * sizeof (uint64_t));
}

typedef struct igfx_pt_page {
	igfx_dma_buf_t	ipp_dma;
	uint64_t	ipp_dma_addr;
} igfx_pt_page_t;

struct igfx_vm_mapping {
	list_node_t	ivm_link;
	uint64_t	ivm_id;
	uint64_t	ivm_bo_id;
	uint64_t	ivm_va;
	uint64_t	ivm_length;
	uint32_t	ivm_prot;
	igfx_dma_map_t	ivm_dma;
};

struct igfx_vm {
	list_node_t	iv_link;
	uint64_t	iv_id;
	uint64_t	iv_va_size;
	uint32_t	iv_refcount;
	uint32_t	iv_active_jobs;
	boolean_t	iv_invalidate;
	igfx_dma_buf_t	iv_pd;
	uint64_t	iv_pd_dma;
	igfx_pt_page_t	*iv_pt[IGFX_PPGTT_PDE_COUNT];
	list_t		iv_mappings;
};

static void
igfx_vm_free_locked(igfx_vm_t *vm)
{
	igfx_vm_mapping_t *m;
	uint32_t i;

	while ((m = list_head(&vm->iv_mappings)) != NULL) {
		list_remove(&vm->iv_mappings, m);
		igfx_dma_map_free(&m->ivm_dma);
		kmem_free(m, sizeof (*m));
	}
	list_destroy(&vm->iv_mappings);
	for (i = 0; i < IGFX_PPGTT_PDE_COUNT; i++) {
		if (vm->iv_pt[i] != NULL) {
			igfx_dma_free(&vm->iv_pt[i]->ipp_dma);
			kmem_free(vm->iv_pt[i], sizeof (igfx_pt_page_t));
			vm->iv_pt[i] = NULL;
		}
	}
	igfx_dma_free(&vm->iv_pd);
	kmem_free(vm, sizeof (*vm));
}

static void
igfx_vm_release_locked(igfx_vm_t *vm)
{
	ASSERT(vm->iv_refcount > 0);
	if (--vm->iv_refcount == 0)
		igfx_vm_free_locked(vm);
}

static igfx_vm_t *
igfx_vm_find_locked(igfx_state_t *st, uint64_t vm_id)
{
	igfx_vm_t *vm;

	for (vm = list_head(&st->is_vms); vm != NULL;
	    vm = list_next(&st->is_vms, vm)) {
		if (vm->iv_id == vm_id)
			return (vm);
	}
	return (NULL);
}

static igfx_vm_mapping_t *
igfx_vm_mapping_find_locked(igfx_vm_t *vm, uint64_t mapping_id)
{
	igfx_vm_mapping_t *m;

	for (m = list_head(&vm->iv_mappings); m != NULL;
	    m = list_next(&vm->iv_mappings, m)) {
		if (m->ivm_id == mapping_id)
			return (m);
	}
	return (NULL);
}

static int
igfx_vm_ensure_pt_locked(igfx_state_t *st, igfx_vm_t *vm, uint32_t pde)
{
	igfx_pt_page_t *pt;
	uint64_t *pd;

	if (vm->iv_pt[pde] != NULL)
		return (0);
	pt = kmem_zalloc(sizeof (*pt), KM_NOSLEEP);
	if (pt == NULL)
		return (-1);
	if (igfx_dma_alloc_flags(st, PAGESIZE, &pt->ipp_dma,
	    B_FALSE) != 0) {
		kmem_free(pt, sizeof (*pt));
		return (-1);
	}
	(void) memset(pt->ipp_dma.idb_vaddr, 0, PAGESIZE);
	pt->ipp_dma_addr = pt->ipp_dma.idb_cookie.dmac_laddress;
	membar_producer();
	(void) ddi_dma_sync(pt->ipp_dma.idb_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	vm->iv_pt[pde] = pt;
	pd = (uint64_t *)vm->iv_pd.idb_vaddr;
	pd[pde] = pt->ipp_dma_addr | IGFX_PPGTT_PAGE_PRESENT |
	    IGFX_PPGTT_PAGE_RW;
	membar_producer();
	(void) ddi_dma_sync(vm->iv_pd.idb_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	return (0);
}

static void
igfx_vm_clear_ptes_locked(igfx_vm_t *vm, uint64_t va, uint64_t length)
{
	uint64_t pva;
	uint64_t end = va + length;

	for (pva = va; pva < end; pva += PAGESIZE) {
		uint32_t pde = (uint32_t)((pva >> 21) & 0x1ff);
		uint32_t pte = (uint32_t)((pva >> 12) & 0x1ff);
		uint64_t *pt;

		if (vm->iv_pt[pde] == NULL)
			continue;
		pt = (uint64_t *)vm->iv_pt[pde]->ipp_dma.idb_vaddr;
		pt[pte] = 0;
		(void) ddi_dma_sync(vm->iv_pt[pde]->ipp_dma.idb_handle,
		    0, 0, DDI_DMA_SYNC_FORDEV);
	}
	(void) ddi_dma_sync(vm->iv_pd.idb_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	membar_producer();
	vm->iv_invalidate = B_TRUE;
}

static void
igfx_vm_write_ptes_locked(igfx_vm_t *vm, uint64_t va,
    const uint64_t *pages, uint32_t page_count, uint32_t prot)
{
	uint64_t flags = IGFX_PPGTT_PAGE_PRESENT;
	uint32_t i;

	if ((prot & GDI_VM_PROT_WRITE) != 0)
		flags |= IGFX_PPGTT_PAGE_RW;
	for (i = 0; i < page_count; i++) {
		uint64_t pva = va + (uint64_t)i * PAGESIZE;
		uint32_t pde = (uint32_t)((pva >> 21) & 0x1ff);
		uint32_t pte = (uint32_t)((pva >> 12) & 0x1ff);
		uint64_t *pt;

		pt = (uint64_t *)vm->iv_pt[pde]->ipp_dma.idb_vaddr;
		pt[pte] = pages[i] | flags;
		(void) ddi_dma_sync(vm->iv_pt[pde]->ipp_dma.idb_handle,
		    0, 0, DDI_DMA_SYNC_FORDEV);
	}
	(void) ddi_dma_sync(vm->iv_pd.idb_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	membar_producer();
	vm->iv_invalidate = B_TRUE;
}

static int
igfx_accel_vm_create(void *arg, uint64_t vm_id, uint64_t va_size)
{
	igfx_state_t *st = arg;
	igfx_vm_t *vm;

	if (st == NULL || va_size == 0 ||
	    (va_size & (PAGESIZE - 1)) != 0 ||
	    va_size > IGFX_PPGTT_MAX_VA)
		return (EINVAL);
	vm = kmem_zalloc(sizeof (*vm), KM_NOSLEEP);
	if (vm == NULL)
		return (ENOMEM);
	list_link_init(&vm->iv_link);
	list_create(&vm->iv_mappings, sizeof (igfx_vm_mapping_t),
	    offsetof(igfx_vm_mapping_t, ivm_link));
	if (igfx_dma_alloc_flags(st, PAGESIZE, &vm->iv_pd,
	    B_FALSE) != 0) {
		list_destroy(&vm->iv_mappings);
		kmem_free(vm, sizeof (*vm));
		return (ENOMEM);
	}
	(void) memset(vm->iv_pd.idb_vaddr, 0, PAGESIZE);
	vm->iv_pd_dma = vm->iv_pd.idb_cookie.dmac_laddress;
	membar_producer();
	(void) ddi_dma_sync(vm->iv_pd.idb_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	vm->iv_id = vm_id;
	vm->iv_va_size = va_size;
	vm->iv_refcount = 1;
	vm->iv_active_jobs = 0;
	vm->iv_invalidate = B_FALSE;

	mutex_enter(&st->is_vm_lock);
	if (igfx_vm_find_locked(st, vm_id) != NULL) {
		mutex_exit(&st->is_vm_lock);
		list_destroy(&vm->iv_mappings);
		igfx_dma_free(&vm->iv_pd);
		kmem_free(vm, sizeof (*vm));
		return (EEXIST);
	}
	list_insert_tail(&st->is_vms, vm);
	mutex_exit(&st->is_vm_lock);
	cmn_err(CE_NOTE, "igfx: vm %llu created va=0x%llx pd=0x%llx",
	    (u_longlong_t)vm_id, (u_longlong_t)va_size,
	    (u_longlong_t)vm->iv_pd_dma);
	return (0);
}

static void
igfx_accel_vm_destroy(void *arg, uint64_t vm_id)
{
	igfx_state_t *st = arg;
	igfx_vm_t *vm;

	if (st == NULL)
		return;
	mutex_enter(&st->is_vm_lock);
	vm = igfx_vm_find_locked(st, vm_id);
	if (vm != NULL) {
		list_remove(&st->is_vms, vm);
		igfx_vm_release_locked(vm);
		cmn_err(CE_NOTE, "igfx: vm %llu destroyed",
		    (u_longlong_t)vm_id);
	}
	mutex_exit(&st->is_vm_lock);
}

static int
igfx_accel_vm_bind(void *arg, uint64_t vm_id, uint64_t mapping_id,
    uint64_t bo_id, uint64_t bo_size, void *bo_kvaddr, uint64_t va,
    uint64_t length, uint32_t prot, uint32_t flags)
{
	igfx_state_t *st = arg;
	igfx_vm_t *vm;
	igfx_vm_mapping_t *m;
	igfx_vm_mapping_t *next;
	igfx_vm_mapping_t *map;
	uint64_t pages[IGFX_VM_MAX_MAP_PAGES];
	uint32_t page_count = 0;
	uint64_t pva;
	uint64_t end;

	if (st == NULL || bo_kvaddr == NULL || bo_size == 0 ||
	    ((uintptr_t)bo_kvaddr & (PAGESIZE - 1)) != 0 ||
	    length == 0 || (length & (PAGESIZE - 1)) != 0 ||
	    length > bo_size || length > IGFX_PPGTT_MAX_VA ||
	    (va & (PAGESIZE - 1)) != 0 || va >= IGFX_PPGTT_MAX_VA ||
	    length > IGFX_PPGTT_MAX_VA - va ||
	    length > (uint64_t)IGFX_VM_MAX_MAP_PAGES * PAGESIZE ||
	    prot == 0 || (prot & ~GDI_VM_PROT_MASK) != 0 ||
	    (flags & ~GDI_VM_BIND_FLAGS_MASK) != 0)
		return (EINVAL);
	map = kmem_zalloc(sizeof (*map), KM_NOSLEEP);
	if (map == NULL)
		return (ENOMEM);
	list_link_init(&map->ivm_link);
	map->ivm_id = mapping_id;
	map->ivm_bo_id = bo_id;
	map->ivm_va = va;
	map->ivm_length = length;
	map->ivm_prot = prot;

	mutex_enter(&st->is_vm_lock);
	vm = igfx_vm_find_locked(st, vm_id);
	if (vm == NULL) {
		mutex_exit(&st->is_vm_lock);
		kmem_free(map, sizeof (*map));
		return (ENOENT);
	}
	if (vm->iv_active_jobs != 0) {
		mutex_exit(&st->is_vm_lock);
		kmem_free(map, sizeof (*map));
		return (EBUSY);
	}
	if (va >= vm->iv_va_size || length > vm->iv_va_size - va) {
		mutex_exit(&st->is_vm_lock);
		kmem_free(map, sizeof (*map));
		return (EINVAL);
	}
	for (m = list_head(&vm->iv_mappings); m != NULL; m = next) {
		next = list_next(&vm->iv_mappings, m);
		if (va >= m->ivm_va + m->ivm_length ||
		    m->ivm_va >= va + length)
			continue;
		if ((flags & GDI_VM_BIND_REPLACE) == 0) {
			mutex_exit(&st->is_vm_lock);
			kmem_free(map, sizeof (*map));
			return (EEXIST);
		}
	}
	if (igfx_dma_bind_pages_flags(st, bo_kvaddr, length,
	    &map->ivm_dma, pages, &page_count, B_FALSE) != 0) {
		mutex_exit(&st->is_vm_lock);
		kmem_free(map, sizeof (*map));
		return (ENOMEM);
	}
	end = va + length;
	for (pva = va; pva < end; pva += PAGESIZE) {
		uint32_t pde = (uint32_t)((pva >> 21) & 0x1ff);

		if (igfx_vm_ensure_pt_locked(st, vm, pde) != 0) {
			igfx_dma_map_free(&map->ivm_dma);
			mutex_exit(&st->is_vm_lock);
			kmem_free(map, sizeof (*map));
			return (ENOMEM);
		}
	}
	for (m = list_head(&vm->iv_mappings); m != NULL; m = next) {
		next = list_next(&vm->iv_mappings, m);
		if (va >= m->ivm_va + m->ivm_length ||
		    m->ivm_va >= va + length)
			continue;
		igfx_vm_clear_ptes_locked(vm, m->ivm_va, m->ivm_length);
		list_remove(&vm->iv_mappings, m);
		igfx_dma_map_free(&m->ivm_dma);
		kmem_free(m, sizeof (*m));
	}
	igfx_vm_write_ptes_locked(vm, va, pages, page_count, prot);
	list_insert_tail(&vm->iv_mappings, map);
	mutex_exit(&st->is_vm_lock);
	cmn_err(CE_NOTE,
	    "igfx: vm %llu bind %llu bo=%llu va=0x%llx len=0x%llx "
	    "prot=0x%x flags=0x%x",
	    (u_longlong_t)vm_id, (u_longlong_t)mapping_id,
	    (u_longlong_t)bo_id, (u_longlong_t)va,
	    (u_longlong_t)length, prot, flags);
	return (0);
}

static int
igfx_accel_vm_unbind(void *arg, uint64_t vm_id, uint64_t va,
    uint64_t length)
{
	igfx_state_t *st = arg;
	igfx_vm_t *vm;
	igfx_vm_mapping_t *m;
	igfx_vm_mapping_t *next;
	uint32_t removed = 0;

	if (st == NULL || length == 0 ||
	    (va & (PAGESIZE - 1)) != 0 ||
	    (length & (PAGESIZE - 1)) != 0)
		return (EINVAL);
	mutex_enter(&st->is_vm_lock);
	vm = igfx_vm_find_locked(st, vm_id);
	if (vm == NULL) {
		mutex_exit(&st->is_vm_lock);
		return (ENOENT);
	}
	if (vm->iv_active_jobs != 0) {
		mutex_exit(&st->is_vm_lock);
		return (EBUSY);
	}
	for (m = list_head(&vm->iv_mappings); m != NULL; m = next) {
		next = list_next(&vm->iv_mappings, m);
		if (m->ivm_va < va ||
		    m->ivm_va + m->ivm_length > va + length)
			continue;
		removed++;
	}
	if (removed == 0) {
		mutex_exit(&st->is_vm_lock);
		return (ENOENT);
	}
	for (m = list_head(&vm->iv_mappings); m != NULL; m = next) {
		next = list_next(&vm->iv_mappings, m);
		if (m->ivm_va < va ||
		    m->ivm_va + m->ivm_length > va + length)
			continue;
		igfx_vm_clear_ptes_locked(vm, m->ivm_va, m->ivm_length);
		list_remove(&vm->iv_mappings, m);
		igfx_dma_map_free(&m->ivm_dma);
		kmem_free(m, sizeof (*m));
	}
	mutex_exit(&st->is_vm_lock);
	cmn_err(CE_NOTE,
	    "igfx: vm %llu unbind va=0x%llx len=0x%llx removed=%u",
	    (u_longlong_t)vm_id, (u_longlong_t)va,
	    (u_longlong_t)length, removed);
	return (0);
}

static int
igfx_blitter_exec(igfx_state_t *st, igfx_dma_buf_t *buf,
    uint32_t scratch_ggtt, uint64_t dest_addr, boolean_t use_ggtt,
    boolean_t use_ppgtt, uint64_t pd_dma, uint32_t ctx_tag,
    volatile uint32_t *dest_cpu, uint32_t pattern, const char *label,
    igfx_job_t *job, ddi_dma_handle_t dest_dma)
{
	uint32_t *hws;
	uint32_t *ctx;
	uint32_t *ctx_base;
	uint32_t *ring;
	uint32_t *batch;
	uint32_t base = IGFX_BLT_MMIO_BASE;
	uint32_t ring_ggtt = scratch_ggtt + IGFX_SELFTEST_RING_OFF;
	uint32_t ctx_ggtt = scratch_ggtt + IGFX_SELFTEST_CTX_OFF;
	uint32_t batch_ggtt = scratch_ggtt + IGFX_SELFTEST_BATCH_OFF;
	uint32_t ccid;
	uint32_t ring_tail;
	uint32_t irq_seq = 0;
	uint32_t i;
	clock_t ticks;
	uint32_t esr;
	uint32_t eir;
	boolean_t use_irq;
	boolean_t got_irq;
	boolean_t canceled;
	boolean_t fault_inject;
	int attempt;

	fault_inject = (job != NULL &&
	    (job->ij_flags & GDI_JOB_FLAG_TEST_FAULT) != 0);
	mutex_enter(&st->is_job_lock);
	canceled = (job != NULL && job->ij_canceled);
	mutex_exit(&st->is_job_lock);
	if (canceled)
		return (-1);
	if (igfx_engine_stop(st) != 0) {
		igfx_mark_wedged(st, "engine stop failed before submit");
		return (-1);
	}
	esr = igfx_mmio_read32(st, IGFX_RING_ESR(base));
	if ((esr & IGFX_RING_ESR_ERROR_MASK) != 0) {
		cmn_err(CE_WARN, "igfx: %s stale engine fault esr=0x%x",
		    label, esr);
		mutex_enter(&st->is_job_lock);
		st->is_fault_count++;
		mutex_exit(&st->is_job_lock);
		if (igfx_blitter_reset(st) != 0) {
			igfx_mark_wedged(st, "stale fault reset failed");
			return (-1);
		}
	}

	for (attempt = 0; attempt < 2; attempt++) {
		(void) memset(buf->idb_vaddr, 0, IGFX_SELFTEST_SIZE);

		hws = (uint32_t *)(buf->idb_vaddr + IGFX_SELFTEST_HWS_OFF);
		for (i = 0; i < 12; i++)
			hws[0x10 + i] = 0xffffffffU;
		hws[0x1f] = 5;

		ring = (uint32_t *)(buf->idb_vaddr +
		    IGFX_SELFTEST_RING_OFF);
		/*
		 * The restricted VA range uses only PDP0.  Invalidate
		 * translations and program PDP0 through the ring LRI below,
		 * writing UDW before LDW; leave the legacy context PDP slots
		 * zero.  Populating the context PDP slots on this path
		 * produced an ESR instruction-error status even though the
		 * batch executed.
		 */
		if (use_ppgtt) {
			*ring++ = IGFX_MI_ARB_ON_OFF | IGFX_MI_ARB_DISABLE;
			*ring++ = IGFX_MI_NOOP;
			*ring++ = IGFX_MI_FLUSH_DW |
			    IGFX_MI_FLUSH_DW_STORE_INDEX |
			    IGFX_MI_FLUSH_DW_OP_STOREDW |
			    IGFX_MI_INVALIDATE_TLB;
			*ring++ = IGFX_LRC_PPHWSP_SCRATCH_ADDR;
			*ring++ = 0;
			*ring++ = 0;
			*ring++ = IGFX_MI_LOAD_REGISTER_IMM(2);
			*ring++ = IGFX_RING_PDP_UDW(base, 0);
			*ring++ = (uint32_t)(pd_dma >> 32);
			*ring++ = IGFX_RING_PDP_LDW(base, 0);
			*ring++ = (uint32_t)pd_dma;
			*ring++ = IGFX_MI_ARB_ON_OFF | IGFX_MI_ARB_ENABLE;
		} else {
			*ring++ = IGFX_MI_ARB_ON_OFF | IGFX_MI_ARB_ENABLE;
		}
		*ring++ = IGFX_MI_BATCH_BUFFER_START_GEN8;
		*ring++ = batch_ggtt;
		*ring++ = 0;
		*ring++ = IGFX_MI_ARB_ON_OFF | IGFX_MI_ARB_DISABLE;
		*ring++ = IGFX_MI_NOOP;
		*ring++ = IGFX_MI_USER_INTERRUPT;
		*ring++ = IGFX_MI_ARB_ON_OFF | IGFX_MI_ARB_ENABLE;
		*ring++ = IGFX_MI_ARB_CHECK;
		*ring++ = IGFX_MI_NOOP;
		ring_tail = (uint32_t)((uint8_t *)ring -
		    (uint8_t *)(buf->idb_vaddr + IGFX_SELFTEST_RING_OFF));

		ctx_base = (uint32_t *)(buf->idb_vaddr +
		    IGFX_SELFTEST_CTX_OFF + 4096);
		ctx = ctx_base;
		*ctx++ = IGFX_MI_NOOP;
		*ctx++ = IGFX_MI_LOAD_REGISTER_IMM(6);
		*ctx++ = base + 0x244;
		*ctx++ = 0x000f0009U;
		*ctx++ = base + 0x034;
		*ctx++ = 0;
		*ctx++ = base + 0x030;
		*ctx++ = ring_tail;
		*ctx++ = base + 0x038;
		*ctx++ = ring_ggtt;
		*ctx++ = base + 0x03c;
		*ctx++ = (IGFX_SELFTEST_RING_SIZE - 4096) |
		    IGFX_RING_VALID;
		*ctx++ = base + 0x09c;
		*ctx++ = IGFX_MASKED_DISABLE(IGFX_RING_STOP);
		*ctx++ = IGFX_MI_BATCH_BUFFER_END;

		batch = (uint32_t *)(buf->idb_vaddr +
		    IGFX_SELFTEST_BATCH_OFF);
		if (fault_inject) {
			/*
			 * Controlled fault-containment hook: an invalid
			 * command must raise an engine fault, be detected and
			 * reset, and fail only this job.
			 */
			*batch++ = 0xffffffffU;
		} else {
			*batch++ = IGFX_MI_STORE_DWORD_IMM_GEN4 |
			    (use_ggtt ? IGFX_MI_USE_GGTT : 0);
			*batch++ = (uint32_t)dest_addr;
			*batch++ = (uint32_t)(dest_addr >> 32);
			*batch++ = pattern;
		}
		*batch++ = IGFX_MI_BATCH_BUFFER_END;

		*dest_cpu = 0;
		membar_producer();
		(void) ddi_dma_sync(buf->idb_handle, 0, 0,
		    DDI_DMA_SYNC_FORDEV);

		igfx_mmio_write32(st, IGFX_RING_EIR(base), 0xffffffffU);
		igfx_mmio_write32(st, IGFX_RING_EMR(base), ~(uint32_t)1);
		use_irq = st->is_irq_active;
		if (use_irq) {
			igfx_mmio_write32(st, IGFX_GEN8_GT_IIR0,
			    0xffffffffU);
			mutex_enter(&st->is_job_lock);
			irq_seq = st->is_irq_seq;
			mutex_exit(&st->is_job_lock);
		}
		igfx_mmio_write32(st, IGFX_RING_IMR(base),
		    use_irq ? ~IGFX_GT_BCS_USER_IRQ : 0xffffffffU);
		igfx_mmio_write32(st, IGFX_RING_MODE_GEN7(base),
		    IGFX_MASKED_ENABLE(IGFX_RUN_LIST_ENABLE));
		igfx_mmio_write32(st, IGFX_RING_MI_MODE(base),
		    IGFX_MASKED_DISABLE(IGFX_RING_STOP));
		igfx_mmio_write32(st, IGFX_RING_HWS_PGA(base),
		    scratch_ggtt + IGFX_SELFTEST_HWS_OFF);
		(void) igfx_mmio_read32(st, IGFX_RING_HWS_PGA(base));
		igfx_mmio_write32(st, IGFX_RING_CONTEXT_STATUS_PTR(base),
		    0xffff0505U);
		(void) igfx_mmio_read32(st,
		    IGFX_RING_CONTEXT_STATUS_PTR(base));
		membar_producer();

		/*
		 * Submit both execlist ports: port 1 empty, then the port 0
		 * context descriptor.  Writing only one descriptor pair can be
		 * consumed as the empty/other port and delay execution until a
		 * later submission.
		 */
		if (ctx_tag == 0)
			ctx_tag = 1;
		ccid = (ctx_tag & 0x1fffffU) << 5;
		mutex_enter(&st->is_job_lock);
		if (job != NULL && job->ij_canceled) {
			mutex_exit(&st->is_job_lock);
			return (-1);
		}
		igfx_mmio_write32(st, IGFX_RING_ELSP(base), 0);
		igfx_mmio_write32(st, IGFX_RING_ELSP(base), 0);
		igfx_mmio_write32(st, IGFX_RING_ELSP(base), ccid);
		igfx_mmio_write32(st, IGFX_RING_ELSP(base),
		    ctx_ggtt | 0x10dU);
		mutex_exit(&st->is_job_lock);

		if (use_irq) {
			ticks = drv_usectohz(1000000);
			got_irq = B_FALSE;
			canceled = B_FALSE;
			mutex_enter(&st->is_job_lock);
			while (st->is_irq_seq == irq_seq) {
				if (job != NULL && job->ij_canceled) {
					canceled = B_TRUE;
					break;
				}
				if (ticks <= 0)
					break;
				ticks = cv_reltimedwait(&st->is_job_cv,
				    &st->is_job_lock, ticks, TR_CLOCK_TICK);
				if (ticks < 0)
					break;
			}
			if (st->is_irq_seq != irq_seq)
				got_irq = B_TRUE;
			if (job != NULL && job->ij_canceled)
				canceled = B_TRUE;
			mutex_exit(&st->is_job_lock);
			if (canceled)
				return (-1);
			if (dest_dma != NULL) {
				(void) ddi_dma_sync(dest_dma, 0, 0,
				    DDI_DMA_SYNC_FORKERNEL);
			}
			esr = igfx_mmio_read32(st, IGFX_RING_ESR(base));
			if ((esr & IGFX_RING_ESR_ERROR_MASK) != 0) {
				eir = igfx_mmio_read32(st,
				    IGFX_RING_EIR(base));
				cmn_err(CE_WARN,
				    "igfx: %s engine fault dest=0x%x "
				    "esr=0x%x eir=0x%x acthd=0x%x "
				    "ipeir=0x%x ipehr=0x%x",
				    label, *dest_cpu, esr, eir,
				    igfx_mmio_read32(st,
				    IGFX_RING_ACTHD(base)),
				    igfx_mmio_read32(st,
				    IGFX_RING_IPEIR(base)),
				    igfx_mmio_read32(st,
				    IGFX_RING_IPEHR(base)));
				mutex_enter(&st->is_job_lock);
				st->is_fault_count++;
				mutex_exit(&st->is_job_lock);
				if (igfx_blitter_reset(st) != 0) {
					igfx_mark_wedged(st,
					    "engine fault reset failed");
					return (-1);
				}
				continue;
			}
			if (got_irq && *dest_cpu == pattern)
				break;
		} else {
			for (i = 0; i < 100000; i++) {
				if (*dest_cpu == pattern)
					break;
				drv_usecwait(10);
			}
			esr = igfx_mmio_read32(st, IGFX_RING_ESR(base));
			if ((esr & IGFX_RING_ESR_ERROR_MASK) != 0) {
				eir = igfx_mmio_read32(st,
				    IGFX_RING_EIR(base));
				cmn_err(CE_WARN,
				    "igfx: %s engine fault dest=0x%x "
				    "esr=0x%x eir=0x%x acthd=0x%x "
				    "ipeir=0x%x ipehr=0x%x",
				    label, *dest_cpu, esr, eir,
				    igfx_mmio_read32(st,
				    IGFX_RING_ACTHD(base)),
				    igfx_mmio_read32(st,
				    IGFX_RING_IPEIR(base)),
				    igfx_mmio_read32(st,
				    IGFX_RING_IPEHR(base)));
				mutex_enter(&st->is_job_lock);
				st->is_fault_count++;
				mutex_exit(&st->is_job_lock);
				if (igfx_blitter_reset(st) != 0) {
					igfx_mark_wedged(st,
					    "engine fault reset failed");
					return (-1);
				}
				continue;
			}
			if (*dest_cpu == pattern)
				break;
		}
		cmn_err(CE_WARN,
		    "igfx: %s attempt %d timeout dest=0x%x "
		    "mi_mode=0x%x head=0x%x tail=0x%x esr=0x%x eir=0x%x "
		    "acthd=0x%x ipeir=0x%x ipehr=0x%x",
		    label, attempt, *dest_cpu,
		    igfx_mmio_read32(st, IGFX_RING_MI_MODE(base)),
		    igfx_mmio_read32(st, IGFX_RING_HEAD(base)),
		    igfx_mmio_read32(st, IGFX_RING_TAIL(base)),
		    igfx_mmio_read32(st, IGFX_RING_ESR(base)),
		    igfx_mmio_read32(st, IGFX_RING_EIR(base)),
		    igfx_mmio_read32(st, IGFX_RING_ACTHD(base)),
		    igfx_mmio_read32(st, IGFX_RING_IPEIR(base)),
		    igfx_mmio_read32(st, IGFX_RING_IPEHR(base)));
		mutex_enter(&st->is_job_lock);
		st->is_fault_count++;
		mutex_exit(&st->is_job_lock);
		if (igfx_blitter_reset(st) != 0) {
			igfx_mark_wedged(st, "timeout reset failed");
			return (-1);
		}
	}
	if (attempt == 2)
		return (-1);
	if (igfx_engine_stop(st) != 0) {
		igfx_mark_wedged(st, "engine stop failed after submit");
		return (-1);
	}
	return (0);
}

static int
igfx_selftest(igfx_state_t *st)
{
	igfx_dma_buf_t buf;
	igfx_ggtt_map_t scratch_map;
	volatile uint32_t *dest;
	uint32_t dest_ggtt;
	uint64_t scratch_pages[IGFX_SELFTEST_PAGES];
	uint32_t i;
	int fw_held = 0;
	int stopped = 0;
	int rc = -1;

	(void) memset(&buf, 0, sizeof (buf));
	(void) memset(&scratch_map, 0, sizeof (scratch_map));
	if (igfx_dma_alloc(st, IGFX_SELFTEST_SIZE, &buf) != 0)
		return (-1);

	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0)
			goto out;
		fw_held = 1;
	}

	for (i = 0; i < IGFX_SELFTEST_PAGES; i++)
		scratch_pages[i] = buf.idb_cookie.dmac_laddress +
		    (uint64_t)i * 4096;
	if (igfx_ggtt_map(st, scratch_pages, IGFX_SELFTEST_PAGES,
	    &scratch_map) != 0) {
		cmn_err(CE_WARN, "igfx: selftest GGTT map failed");
		goto out;
	}

	dest_ggtt = scratch_map.igm_base + IGFX_SELFTEST_DEST_OFF;
	dest = (volatile uint32_t *)(buf.idb_vaddr +
	    IGFX_SELFTEST_DEST_OFF);
	if (igfx_blitter_exec(st, &buf, scratch_map.igm_base,
	    dest_ggtt, B_TRUE, B_FALSE, 0, 1, dest,
	    IGFX_SELFTEST_PATTERN, "selftest", NULL, NULL) != 0)
		goto out;

	cmn_err(CE_NOTE,
	    "igfx: blitter selftest ok dest=0x%x head=0x%x tail=0x%x",
	    *dest, igfx_mmio_read32(st, IGFX_RING_HEAD(IGFX_BLT_MMIO_BASE)),
	    igfx_mmio_read32(st, IGFX_RING_TAIL(IGFX_BLT_MMIO_BASE)));
	rc = 0;

out:
	if (fw_held && igfx_engine_stop(st) == 0)
		stopped = 1;
	if (stopped && scratch_map.igm_mapped)
		igfx_ggtt_unmap(st, &scratch_map);
	if (fw_held) {
		for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++)
			igfx_fw_put(st, i);
	}
	if (stopped || !scratch_map.igm_mapped)
		igfx_dma_free(&buf);
	else
		cmn_err(CE_WARN,
		    "igfx: leaving selftest mappings pinned; "
		    "engine stop failed");
	return (rc);
}

static int
igfx_run_job(igfx_state_t *st, igfx_job_t *job)
{
	igfx_dma_buf_t buf;
	igfx_dma_map_t bo_map;
	igfx_ggtt_map_t scratch_map;
	igfx_ggtt_map_t bo_ggtt_map;
	volatile uint32_t *dest;
	uint64_t dest_addr;
	uint64_t pd_dma = 0;
	ddi_dma_handle_t dest_dma = NULL;
	uint64_t scratch_pages[IGFX_SELFTEST_PAGES];
	uint64_t bo_pages[IGFX_GGTT_JOB_MAX_PAGES];
	uint32_t bo_page_count = 0;
	uint32_t ctx_tag;
	uint32_t pattern;
	uint32_t i;
	boolean_t use_ppgtt;
	int fw_held = 0;
	int safe;
	int rc = -1;

	if (job->ij_bo_kvaddr == NULL ||
	    job->ij_bo_size < 2 * sizeof (uint32_t)) {
		cmn_err(CE_WARN,
		    "igfx: job missing BO kvaddr=%p size=0x%llx",
		    job->ij_bo_kvaddr, (u_longlong_t)job->ij_bo_size);
		return (-1);
	}
	use_ppgtt = job->ij_vm != NULL;
	if (use_ppgtt) {
		if (job->ij_mapping == NULL ||
		    job->ij_vm_va >= IGFX_PPGTT_MAX_VA ||
		    (job->ij_vm_va & (PAGESIZE - 1)) != 0 ||
		    job->ij_vm_length == 0 ||
		    (job->ij_vm_length & (PAGESIZE - 1)) != 0 ||
		    job->ij_vm_length > job->ij_bo_size ||
		    job->ij_vm_length > IGFX_PPGTT_MAX_VA - job->ij_vm_va ||
		    (job->ij_vm_prot & GDI_VM_PROT_WRITE) == 0) {
			cmn_err(CE_WARN,
			    "igfx: job invalid VM mapping va=0x%llx "
			    "len=0x%llx prot=0x%x",
			    (u_longlong_t)job->ij_vm_va,
			    (u_longlong_t)job->ij_vm_length,
			    job->ij_vm_prot);
			return (-1);
		}
		pd_dma = job->ij_vm->iv_pd_dma;
		dest_dma = job->ij_mapping->ivm_dma.idm_handle;
	}
	pattern = *(volatile uint32_t *)(job->ij_bo_kvaddr);
	dest = (volatile uint32_t *)(job->ij_bo_kvaddr +
	    sizeof (uint32_t));

	(void) memset(&buf, 0, sizeof (buf));
	(void) memset(&bo_map, 0, sizeof (bo_map));
	(void) memset(&scratch_map, 0, sizeof (scratch_map));
	(void) memset(&bo_ggtt_map, 0, sizeof (bo_ggtt_map));
	if (igfx_dma_alloc(st, IGFX_SELFTEST_SIZE, &buf) != 0) {
		cmn_err(CE_WARN, "igfx: job scratch DMA alloc failed");
		return (-1);
	}
	if (!use_ppgtt &&
	    igfx_dma_bind_pages(st, job->ij_bo_kvaddr, job->ij_bo_size,
	    &bo_map, bo_pages, &bo_page_count) != 0) {
		cmn_err(CE_WARN,
		    "igfx: job BO DMA bind failed size=0x%llx",
		    (u_longlong_t)job->ij_bo_size);
		goto out;
	}

	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0)
			goto out;
		fw_held = 1;
	}

	for (i = 0; i < IGFX_SELFTEST_PAGES; i++)
		scratch_pages[i] = buf.idb_cookie.dmac_laddress +
		    (uint64_t)i * 4096;
	if (igfx_ggtt_map(st, scratch_pages, IGFX_SELFTEST_PAGES,
	    &scratch_map) != 0) {
		cmn_err(CE_WARN, "igfx: job scratch GGTT map failed");
		goto out;
	}
	if (!use_ppgtt) {
		if (igfx_ggtt_map(st, bo_pages, bo_page_count,
		    &bo_ggtt_map) != 0) {
			cmn_err(CE_WARN, "igfx: job BO GGTT map failed");
			goto out;
		}
		dest_addr = bo_ggtt_map.igm_base + sizeof (uint32_t);
		dest_dma = bo_map.idm_handle;
	} else {
		dest_addr = job->ij_vm_va + sizeof (uint32_t);
	}
	ctx_tag = (uint32_t)(job->ij_job_id & 0x1fffffU);
	if (ctx_tag == 0)
		ctx_tag = 1;
	if (use_ppgtt) {
		cmn_err(CE_NOTE,
		    "igfx: job %llu ppgtt scratch=0x%x pd=0x%llx "
		    "va=0x%llx pages=%u",
		    (u_longlong_t)job->ij_job_id, scratch_map.igm_base,
		    (u_longlong_t)pd_dma,
		    (u_longlong_t)job->ij_vm_va,
		    (uint32_t)(job->ij_vm_length / PAGESIZE));
	} else {
		cmn_err(CE_NOTE,
		    "igfx: job %llu ggtt scratch=0x%x bo=0x%x pages=%u",
		    (u_longlong_t)job->ij_job_id, scratch_map.igm_base,
		    bo_ggtt_map.igm_base, bo_page_count);
	}
	if (igfx_blitter_exec(st, &buf, scratch_map.igm_base, dest_addr,
	    !use_ppgtt, use_ppgtt, pd_dma, ctx_tag, dest,
	    pattern, "job", job, dest_dma) != 0) {
		cmn_err(CE_WARN, "igfx: job blitter execution failed");
		goto out;
	}
	rc = 0;

out:
	safe = 1;
	if (fw_held)
		safe = igfx_engine_stop(st) == 0;
	if (safe) {
		if (bo_ggtt_map.igm_mapped)
			igfx_ggtt_unmap(st, &bo_ggtt_map);
		if (scratch_map.igm_mapped)
			igfx_ggtt_unmap(st, &scratch_map);
	}
	if (fw_held) {
		for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++)
			igfx_fw_put(st, i);
	}
	if (!safe) {
		igfx_mark_wedged(st, "engine stop failed after job");
		cmn_err(CE_WARN,
		    "igfx: leaving job mappings pinned; engine stop failed");
		return (-2);
	}
	if (use_ppgtt && job->ij_mapping != NULL) {
		(void) ddi_dma_sync(job->ij_mapping->ivm_dma.idm_handle,
		    0, 0, DDI_DMA_SYNC_FORKERNEL);
	} else if (bo_map.idm_bound) {
		(void) ddi_dma_sync(bo_map.idm_handle, 0, 0,
		    DDI_DMA_SYNC_FORKERNEL);
	}
	if (!use_ppgtt)
		igfx_dma_map_free(&bo_map);
	igfx_dma_free(&buf);
	return (rc);
}

static void
igfx_job_worker(void *arg)
{
	igfx_job_t *job = arg;
	igfx_state_t *st = job->ij_state;
	boolean_t canceled;
	int rc = -1;

	mutex_enter(&st->is_job_lock);
	canceled = job->ij_canceled;
	mutex_exit(&st->is_job_lock);
	if (!canceled) {
		mutex_enter(&st->is_engine_lock);
		rc = igfx_run_job(st, job);
		mutex_exit(&st->is_engine_lock);
		cmn_err(CE_NOTE, "igfx: job %llu worker rc=%d",
		    (u_longlong_t)job->ij_job_id, rc);
	}

	mutex_enter(&st->is_job_lock);
	canceled = job->ij_canceled;
	list_remove(&st->is_jobs, job);
	mutex_exit(&st->is_job_lock);

	if (job->ij_vm != NULL) {
		mutex_enter(&st->is_vm_lock);
		if (job->ij_vm->iv_active_jobs > 0)
			job->ij_vm->iv_active_jobs--;
		igfx_vm_release_locked(job->ij_vm);
		job->ij_vm = NULL;
		job->ij_mapping = NULL;
		mutex_exit(&st->is_vm_lock);
	}
	if (!canceled && rc != -2) {
		(void) gdi_accel_job_complete(&st->is_accel_provider,
		    job->ij_job_id, rc == 0 ? GDI_ACCEL_COMPLETE_OK :
		    GDI_ACCEL_COMPLETE_ERROR);
	}
	kmem_free(job, sizeof (*job));
}

static int
igfx_accel_submit_job(void *arg, const gdi_accel_job_desc_t *desc)
{
	igfx_state_t *st = arg;
	igfx_job_t *job;
	igfx_vm_t *vm = NULL;
	igfx_vm_mapping_t *mapping = NULL;

	if (desc == NULL || desc->gajd_size != sizeof (*desc) ||
	    desc->gajd_version != GDI_ACCEL_JOB_DESC_VERSION ||
	    desc->gajd_reserved != 0 || desc->gajd_reserved0 != 0 ||
	    desc->gajd_job_id == 0 || desc->gajd_bo_id == 0) {
		cmn_err(CE_WARN, "igfx: job submit bad descriptor");
		return (EINVAL);
	}
	if (desc->gajd_engine != 0 ||
	    (desc->gajd_flags & ~GDI_JOB_FLAG_TEST_FAULT) != 0) {
		cmn_err(CE_WARN,
		    "igfx: job submit unsupported engine=%u flags=0x%x",
		    desc->gajd_engine, desc->gajd_flags);
		return (EINVAL);
	}
	if (desc->gajd_bo_kvaddr == NULL || desc->gajd_bo_size == 0 ||
	    desc->gajd_bo_size < 2 * sizeof (uint32_t) ||
	    desc->gajd_bo_size >
	    (uint64_t)IGFX_GGTT_JOB_MAX_PAGES * PAGESIZE ||
	    (desc->gajd_bo_size & (PAGESIZE - 1)) != 0 ||
	    ((uintptr_t)desc->gajd_bo_kvaddr & (PAGESIZE - 1)) != 0) {
		cmn_err(CE_WARN,
		    "igfx: job submit invalid BO kvaddr=%p size=0x%llx",
		    desc->gajd_bo_kvaddr,
		    (u_longlong_t)desc->gajd_bo_size);
		return (EINVAL);
	}
	if (desc->gajd_vm_id == 0) {
		if (desc->gajd_vm_mapping_id != 0 ||
		    desc->gajd_vm_va != 0 || desc->gajd_vm_length != 0 ||
		    desc->gajd_vm_prot != 0) {
			cmn_err(CE_WARN,
			    "igfx: job submit VM fields without VM");
			return (EINVAL);
		}
	} else if (desc->gajd_vm_mapping_id == 0 ||
	    desc->gajd_vm_va >= IGFX_PPGTT_MAX_VA ||
	    (desc->gajd_vm_va & (PAGESIZE - 1)) != 0 ||
	    desc->gajd_vm_length == 0 ||
	    (desc->gajd_vm_length & (PAGESIZE - 1)) != 0 ||
	    desc->gajd_vm_length > desc->gajd_bo_size ||
	    desc->gajd_vm_length > IGFX_PPGTT_MAX_VA - desc->gajd_vm_va ||
	    desc->gajd_vm_prot == 0 ||
	    (desc->gajd_vm_prot & ~GDI_VM_PROT_MASK) != 0 ||
	    (desc->gajd_vm_prot & GDI_VM_PROT_WRITE) == 0) {
		cmn_err(CE_WARN,
		    "igfx: job submit invalid VM mapping va=0x%llx "
		    "len=0x%llx prot=0x%x",
		    (u_longlong_t)desc->gajd_vm_va,
		    (u_longlong_t)desc->gajd_vm_length,
		    desc->gajd_vm_prot);
		return (EINVAL);
	}
	if (st->is_taskq == NULL)
		return (ENXIO);
	mutex_enter(&st->is_job_lock);
	if (st->is_wedged) {
		mutex_exit(&st->is_job_lock);
		cmn_err(CE_WARN,
		    "igfx: job submit rejected: accelerator wedged");
		return (EIO);
	}
	mutex_exit(&st->is_job_lock);
	job = kmem_zalloc(sizeof (*job), KM_NOSLEEP);
	if (job == NULL)
		return (ENOMEM);
	list_link_init(&job->ij_link);
	job->ij_state = st;
	job->ij_job_id = desc->gajd_job_id;
	job->ij_bo_id = desc->gajd_bo_id;
	job->ij_bo_size = desc->gajd_bo_size;
	job->ij_vm_id = desc->gajd_vm_id;
	job->ij_vm_mapping_id = desc->gajd_vm_mapping_id;
	job->ij_vm_va = desc->gajd_vm_va;
	job->ij_vm_length = desc->gajd_vm_length;
	job->ij_vm_prot = desc->gajd_vm_prot;
	job->ij_bo_kvaddr = (caddr_t)desc->gajd_bo_kvaddr;
	job->ij_engine = desc->gajd_engine;
	job->ij_flags = desc->gajd_flags;

	if (desc->gajd_vm_id != 0) {
		mutex_enter(&st->is_vm_lock);
		vm = igfx_vm_find_locked(st, desc->gajd_vm_id);
		if (vm == NULL) {
			mutex_exit(&st->is_vm_lock);
			kmem_free(job, sizeof (*job));
			return (ENOENT);
		}
		mapping = igfx_vm_mapping_find_locked(vm,
		    desc->gajd_vm_mapping_id);
		if (mapping == NULL || mapping->ivm_bo_id != desc->gajd_bo_id ||
		    mapping->ivm_va != desc->gajd_vm_va ||
		    mapping->ivm_length != desc->gajd_vm_length ||
		    mapping->ivm_prot != desc->gajd_vm_prot) {
			mutex_exit(&st->is_vm_lock);
			kmem_free(job, sizeof (*job));
			return (ENOENT);
		}
		vm->iv_active_jobs++;
		vm->iv_refcount++;
		job->ij_vm = vm;
		job->ij_mapping = mapping;
		mutex_exit(&st->is_vm_lock);
	}

	mutex_enter(&st->is_job_lock);
	list_insert_tail(&st->is_jobs, job);
	mutex_exit(&st->is_job_lock);
	if (ddi_taskq_dispatch(st->is_taskq, igfx_job_worker, job,
	    DDI_NOSLEEP) != DDI_SUCCESS) {
		mutex_enter(&st->is_job_lock);
		list_remove(&st->is_jobs, job);
		mutex_exit(&st->is_job_lock);
		if (job->ij_vm != NULL) {
			mutex_enter(&st->is_vm_lock);
			if (job->ij_vm->iv_active_jobs > 0)
				job->ij_vm->iv_active_jobs--;
			igfx_vm_release_locked(job->ij_vm);
			mutex_exit(&st->is_vm_lock);
		}
		kmem_free(job, sizeof (*job));
		return (ENOMEM);
	}
	return (0);
}

/*ARGSUSED*/
static void
igfx_accel_cancel(void *arg, uint64_t job_id)
{
	igfx_state_t *st = arg;
	igfx_job_t *job;

	mutex_enter(&st->is_job_lock);
	for (job = list_head(&st->is_jobs); job != NULL;
	    job = list_next(&st->is_jobs, job)) {
		if (job->ij_job_id == job_id) {
			job->ij_canceled = B_TRUE;
			cv_broadcast(&st->is_job_cv);
			break;
		}
	}
	mutex_exit(&st->is_job_lock);
}

static void
igfx_init_jobs(igfx_state_t *st)
{
	mutex_init(&st->is_fw_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&st->is_job_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&st->is_engine_lock, NULL, MUTEX_DRIVER, NULL);
	cv_init(&st->is_job_cv, NULL, CV_DEFAULT, NULL);
	list_create(&st->is_jobs, sizeof (igfx_job_t),
	    offsetof(igfx_job_t, ij_link));
	st->is_wedged = B_FALSE;
	st->is_fault_count = 0;
	st->is_reset_count = 0;
	mutex_init(&st->is_vm_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&st->is_vms, sizeof (igfx_vm_t),
	    offsetof(igfx_vm_t, iv_link));
	st->is_taskq = NULL;
	st->is_irq_taskq = NULL;
	st->is_irq_seq = 0;
	st->is_intr_handle = NULL;
	st->is_intr_added = B_FALSE;
	st->is_intr_enabled = B_FALSE;
	st->is_intr_block = B_FALSE;
	st->is_irq_active = B_FALSE;
	mutex_init(&st->is_ggtt_lock, NULL, MUTEX_DRIVER, NULL);
	st->is_ggtt_used = NULL;
	st->is_ggtt_pages = 0;
	st->is_ggtt_ready = B_FALSE;
	mutex_init(&st->is_display_lock, NULL, MUTEX_DRIVER, NULL);
	st->is_selected_connector = -1;
	st->is_selected_ddi = -1;
	st->is_display_path_ready = B_FALSE;
	st->is_scanout_active = B_FALSE;
	st->is_scanout_commit = 0;
	st->is_scanout_pixel_clock_khz = 0;
	st->is_scanout_htotal = 0;
	st->is_scanout_vtotal = 0;
	st->is_scanout_frame_usecs = 0;
	st->is_bringup_audio = B_FALSE;
	st->is_audio_selftest = B_FALSE;
	st->is_audio_selftest_done = B_FALSE;
	st->is_audio_enabled = B_FALSE;
	st->is_audio_regs_dirty = B_FALSE;
	(void) memset(&st->is_audio_config, 0, sizeof (st->is_audio_config));
	st->is_audio_enable_count = 0;
	st->is_audio_disable_count = 0;
	st->is_audio_selftest_count = 0;
	st->is_audio_selftest_fail_count = 0;
	st->is_display_surf = 0;
	st->is_display_surf_pages = 0;
	st->is_display_gamma_mode = 0;
	st->is_display_trans_clk_sel = 0;
	st->is_display_trans_ddi = 0;
	st->is_display_dsp_stride = 0;
	st->is_display_dsp_size = 0;
	st->is_display_dsp_pos = 0;
	st->is_display_dsp_offset = 0;
	st->is_display_dsp_addr = 0;
	st->is_display_restore_count = 0;
	st->is_display_restore_fail_count = 0;
	st->is_display_orig_ptes = NULL;
	st->is_display_pending = NULL;
	st->is_display_taskq = NULL;
	st->is_hotplug_taskq = NULL;
	cv_init(&st->is_hotplug_cv, NULL, CV_DEFAULT, NULL);
	st->is_hotplug_stop = B_FALSE;
	st->is_hotplug_retry = B_FALSE;
}

static void
igfx_cleanup_jobs(igfx_state_t *st)
{
	igfx_job_t *job;
	igfx_vm_t *vm;

	mutex_enter(&st->is_job_lock);
	while ((job = list_head(&st->is_jobs)) != NULL) {
		list_remove(&st->is_jobs, job);
		kmem_free(job, sizeof (*job));
	}
	mutex_exit(&st->is_job_lock);
	list_destroy(&st->is_jobs);
	cv_destroy(&st->is_job_cv);
	mutex_destroy(&st->is_engine_lock);
	mutex_destroy(&st->is_job_lock);
	mutex_enter(&st->is_vm_lock);
	while ((vm = list_head(&st->is_vms)) != NULL) {
		list_remove(&st->is_vms, vm);
		igfx_vm_free_locked(vm);
	}
	mutex_exit(&st->is_vm_lock);
	list_destroy(&st->is_vms);
	mutex_destroy(&st->is_vm_lock);
	if (st->is_ggtt_used != NULL) {
		kmem_free(st->is_ggtt_used, (st->is_ggtt_pages + 7) / 8);
		st->is_ggtt_used = NULL;
	}
	st->is_ggtt_pages = 0;
	st->is_ggtt_ready = B_FALSE;
	mutex_destroy(&st->is_ggtt_lock);
	cv_destroy(&st->is_hotplug_cv);
	mutex_destroy(&st->is_display_lock);
}

static int
igfx_gmbus_wait_status(igfx_state_t *st, uint32_t status)
{
	uint32_t gmbus2;
	int i;

	for (i = 0; i < IGFX_GMBUS_POLL_COUNT; i++) {
		gmbus2 = igfx_mmio_read32(st, IGFX_GMBUS2);
		if (gmbus2 == 0xffffffffU)
			return (-EIO);
		if ((gmbus2 & IGFX_GMBUS_SATOER) != 0)
			return (-ENXIO);
		if ((gmbus2 & status) != 0)
			return (0);
		drv_usecwait(IGFX_GMBUS_POLL_USECS);
	}
	return (-ETIME);
}

static int
igfx_gmbus_wait_idle(igfx_state_t *st)
{
	uint32_t gmbus2;
	int i;

	for (i = 0; i < IGFX_GMBUS_POLL_COUNT; i++) {
		gmbus2 = igfx_mmio_read32(st, IGFX_GMBUS2);
		if (gmbus2 == 0xffffffffU)
			return (-EIO);
		if ((gmbus2 & IGFX_GMBUS_ACTIVE) == 0)
			return (0);
		drv_usecwait(IGFX_GMBUS_POLL_USECS);
	}
	return (-ETIME);
}

static int
igfx_gmbus_clear_error(igfx_state_t *st, int rc)
{
	(void) igfx_gmbus_wait_idle(st);
	igfx_mmio_write32(st, IGFX_GMBUS1, IGFX_GMBUS_SW_CLR_INT);
	igfx_mmio_write32(st, IGFX_GMBUS1, 0);
	igfx_mmio_write32(st, IGFX_GMBUS0, 0);
	return (rc);
}

static int
igfx_gmbus_read_edid_block(igfx_state_t *st, uint8_t ddc_pin,
    uint32_t index, uint8_t *buf)
{
	uint32_t gmbus1;
	uint32_t val;
	uint32_t len = IGFX_EDID_BLOCK_SIZE;
	uint32_t i;
	int rc;

	if (ddc_pin == 0 || ddc_pin > 7)
		return (-EINVAL);
	if (igfx_mmio_read32(st, IGFX_GMBUS0) == 0xffffffffU)
		return (-EIO);
	/*
	 * Keep GMBUS interrupts masked and clear any stale controller state.
	 * GMBUS shares the GPU interrupt path; leaving its interrupt enabled
	 * or pending can interfere with GT/BCS user-interrupt delivery.
	 */
	igfx_mmio_write32(st, IGFX_GMBUS4, 0);
	igfx_mmio_write32(st, IGFX_GMBUS1, IGFX_GMBUS_SW_CLR_INT);
	igfx_mmio_write32(st, IGFX_GMBUS1, 0);
	igfx_mmio_write32(st, IGFX_GMBUS0,
	    (uint32_t)ddc_pin | IGFX_GMBUS_RATE_100KHZ);
	gmbus1 = IGFX_GMBUS_CYCLE_INDEX | IGFX_GMBUS_CYCLE_WAIT |
	    (index << IGFX_GMBUS_SLAVE_INDEX_SHIFT) |
	    (len << IGFX_GMBUS_BYTE_COUNT_SHIFT) |
	    (IGFX_EDID_SLAVE_ADDR << IGFX_GMBUS_SLAVE_ADDR_SHIFT) |
	    IGFX_GMBUS_SLAVE_READ | IGFX_GMBUS_SW_RDY;
	igfx_mmio_write32(st, IGFX_GMBUS1, gmbus1);
	while (len > 0) {
		rc = igfx_gmbus_wait_status(st, IGFX_GMBUS_HW_RDY);
		if (rc != 0)
			return (igfx_gmbus_clear_error(st, rc));
		val = igfx_mmio_read32(st, IGFX_GMBUS3);
		for (i = 0; i < 4 && len > 0; i++) {
			*buf++ = (uint8_t)(val & 0xff);
			val >>= 8;
			len--;
		}
	}
	rc = igfx_gmbus_wait_status(st, IGFX_GMBUS_HW_WAIT_PHASE);
	if (rc != 0)
		return (igfx_gmbus_clear_error(st, rc));
	igfx_mmio_write32(st, IGFX_GMBUS1,
	    IGFX_GMBUS_CYCLE_STOP | IGFX_GMBUS_SW_RDY);
	rc = igfx_gmbus_wait_idle(st);
	if (rc != 0)
		return (igfx_gmbus_clear_error(st, rc));
	igfx_mmio_write32(st, IGFX_GMBUS1, IGFX_GMBUS_SW_CLR_INT);
	igfx_mmio_write32(st, IGFX_GMBUS1, 0);
	igfx_mmio_write32(st, IGFX_GMBUS0, 0);
	igfx_mmio_write32(st, IGFX_SDEIIR,
	    IGFX_SDE_GMBUS_CPT | IGFX_SDE_GMBUS);
	return (0);
}

static int
igfx_gmbus_read_edid(igfx_state_t *st, uint8_t ddc_pin, uint8_t *buf,
    uint32_t *lenp)
{
	uint32_t len = IGFX_EDID_BLOCK_SIZE;
	int rc;

	if (buf == NULL || lenp == NULL)
		return (-EINVAL);
	(void) memset(buf, 0, IGFX_EDID_READ_SIZE);
	rc = igfx_gmbus_read_edid_block(st, ddc_pin, 0, buf);
	if (rc != 0) {
		*lenp = 0;
		return (rc);
	}
	if (buf[126] != 0) {
		rc = igfx_gmbus_read_edid_block(st, ddc_pin,
		    IGFX_EDID_BLOCK_SIZE, buf + IGFX_EDID_BLOCK_SIZE);
		if (rc == 0)
			len = IGFX_EDID_READ_SIZE;
	}
	*lenp = len;
	return (0);
}

static const char *
igfx_gmbus_reason(int rc)
{
	switch (rc) {
	case 0:
		return ("ok");
	case -EINVAL:
		return ("no-ddc");
	case -EIO:
		return ("unavailable");
	case -ENXIO:
		return ("nak");
	case -ETIME:
		return ("timeout");
	default:
		return ("error");
	}
}

static boolean_t
igfx_edid_valid(const uint8_t *buf)
{
	static const uint8_t hdr[8] = {
		0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00
	};
	uint32_t sum = 0;
	uint32_t i;

	if (memcmp(buf, hdr, sizeof (hdr)) != 0)
		return (B_FALSE);
	for (i = 0; i < IGFX_EDID_BLOCK_SIZE; i++)
		sum += buf[i];
	return ((sum & 0xff) == 0);
}

static uint32_t
igfx_display_connector_type(const igfx_vbt_child_t *child)
{
	switch (child->ivc_dvo_port) {
	case 0:
	case 1:
	case 2:
	case 3:
		return (GDI_DISPLAY_CONNECTOR_HDMI);
	case 4:
		return (GDI_DISPLAY_CONNECTOR_DISPLAYPORT);
	case 5:
		return (GDI_DISPLAY_CONNECTOR_HDMI);
	case 6:
		return (GDI_DISPLAY_CONNECTOR_VGA);
	case 7:
	case 8:
	case 9:
	case 10:
	case 11:
	case 12:
		return (GDI_DISPLAY_CONNECTOR_DISPLAYPORT);
	default:
		return (0);
	}
}

static void
igfx_display_regs_read(igfx_state_t *st, igfx_display_regs_t *r)
{
	uint32_t i;
	uint32_t pipe = st->is_active_pipe;
	uint32_t trans = st->is_active_trans;
	uint32_t ddi = st->is_active_ddi;
	uint32_t pll = st->is_active_pll;

	r->idr_dspcntr = igfx_mmio_read32(st, igfx_pipe_dspcntr(pipe));
	r->idr_dspstride = igfx_mmio_read32(st, igfx_pipe_dspstride(pipe));
	r->idr_dspsize = igfx_mmio_read32(st, igfx_pipe_dspsize(pipe));
	r->idr_dsppos = igfx_mmio_read32(st, igfx_pipe_dsppos(pipe));
	r->idr_dspoffset = igfx_mmio_read32(st, igfx_pipe_dspoffset(pipe));
	r->idr_dspaddr = igfx_mmio_read32(st, igfx_pipe_dspaddr(pipe));
	r->idr_dspsurf = igfx_mmio_read32(st, igfx_pipe_dspsurf(pipe));
	r->idr_htotal = igfx_mmio_read32(st, igfx_pipe_htotal(pipe));
	r->idr_hblank = igfx_mmio_read32(st, igfx_pipe_hblank(pipe));
	r->idr_hsync = igfx_mmio_read32(st, igfx_pipe_hsync(pipe));
	r->idr_vtotal = igfx_mmio_read32(st, igfx_pipe_vtotal(pipe));
	r->idr_vblank = igfx_mmio_read32(st, igfx_pipe_vblank(pipe));
	r->idr_vsync = igfx_mmio_read32(st, igfx_pipe_vsync(pipe));
	r->idr_pipesrc = igfx_mmio_read32(st, igfx_pipe_pipesrc(pipe));
	r->idr_pipeconf = igfx_mmio_read32(st, igfx_pipe_pipeconf(pipe));
	r->idr_gamma_mode = igfx_mmio_read32(st, igfx_pipe_gamma(pipe));
	r->idr_trans_clk_sel = igfx_mmio_read32(st,
	    IGFX_TRANS_CLK_SEL(trans));
	r->idr_trans_ddi = igfx_mmio_read32(st,
	    IGFX_TRANS_DDI_FUNC_CTL(trans));
	r->idr_ddi_buf = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));
	r->idr_dpll_ctrl1 = igfx_mmio_read32(st, IGFX_DPLL_CTRL1);
	r->idr_dpll_ctrl2 = igfx_mmio_read32(st, IGFX_DPLL_CTRL2);
	r->idr_lcpll2 = igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
	r->idr_dpll1_cfgcr1 = igfx_mmio_read32(st,
	    IGFX_DPLL_CFGCR1(pll));
	r->idr_dpll1_cfgcr2 = igfx_mmio_read32(st,
	    IGFX_DPLL_CFGCR2(pll));
	r->idr_chicken_trans = igfx_mmio_read32(st,
	    IGFX_CHICKEN_TRANS(trans));
	r->idr_ddi_trans_lo = igfx_mmio_read32(st,
	    IGFX_DDI_BUF_TRANS_LO(ddi, 9));
	r->idr_ddi_trans_hi = igfx_mmio_read32(st,
	    IGFX_DDI_BUF_TRANS_HI(ddi, 9));
	r->idr_balance_leg = igfx_mmio_read32(st, IGFX_DISPIO_CR_TX_BMU_CR0);
	r->idr_dip_ctl = igfx_mmio_read32(st,
	    IGFX_HSW_VIDEO_DIP_CTL(trans));
	for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
		r->idr_dip_avi[i] = igfx_mmio_read32(st,
		    IGFX_HSW_VIDEO_DIP_AVI_DATA(trans) + i * 4U);
	}
	r->idr_dip_gcp = igfx_mmio_read32(st,
	    IGFX_HSW_VIDEO_DIP_GCP(trans));
	if (st->is_bringup_audio) {
		r->idr_aud_cfg = igfx_mmio_read32(st, IGFX_HSW_AUD_CFG_A);
		r->idr_aud_m_cts = igfx_mmio_read32(st,
		    IGFX_HSW_AUD_M_CTS_ENABLE_A);
		r->idr_aud_pin_eld = igfx_mmio_read32(st,
		    IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	} else {
		r->idr_aud_cfg = 0;
		r->idr_aud_m_cts = 0;
		r->idr_aud_pin_eld = 0;
	}
}

static uint32_t
igfx_hdmi_audio_clock_code(uint32_t pixel_clock_khz)
{
	static const uint32_t clocks[] = {
		25175, 25200, 27000, 27027, 54000, 54054, 74176, 74250,
		148352, 148500, 296703, 297000, 593407, 594000
	};
	uint32_t i;

	for (i = 0; i < sizeof (clocks) / sizeof (clocks[0]); i++) {
		if (clocks[i] == pixel_clock_khz)
			return (i);
	}
	/* Gen9.5 falls back to the 25.2 MHz default for unknown clocks. */
	return (1);
}

typedef struct igfx_hdmi_audio_n {
	uint32_t	ihan_rate_hz;
	uint32_t	ihan_clock_khz;
	uint32_t	ihan_n;
} igfx_hdmi_audio_n_t;

static uint32_t
igfx_hdmi_audio_n(uint32_t rate_hz, uint32_t pixel_clock_khz)
{
	static const igfx_hdmi_audio_n_t table[] = {
		{ 32000, 296703, 5824 }, { 32000, 297000, 3072 },
		{ 32000, 593407, 5824 }, { 32000, 594000, 3072 },
		{ 44100, 296703, 4459 }, { 44100, 297000, 4704 },
		{ 44100, 593407, 8918 }, { 44100, 594000, 9408 },
		{ 88200, 296703, 8918 }, { 88200, 297000, 9408 },
		{ 88200, 593407, 17836 }, { 88200, 594000, 18816 },
		{ 176400, 296703, 17836 }, { 176400, 297000, 18816 },
		{ 176400, 593407, 35672 }, { 176400, 594000, 37632 },
		{ 48000, 296703, 5824 }, { 48000, 297000, 5120 },
		{ 48000, 593407, 5824 }, { 48000, 594000, 6144 },
		{ 96000, 296703, 11648 }, { 96000, 297000, 10240 },
		{ 96000, 593407, 11648 }, { 96000, 594000, 12288 },
		{ 192000, 296703, 23296 }, { 192000, 297000, 20480 },
		{ 192000, 593407, 23296 }, { 192000, 594000, 24576 }
	};
	uint32_t i;

	for (i = 0; i < sizeof (table) / sizeof (table[0]); i++) {
		if (table[i].ihan_rate_hz == rate_hz &&
		    table[i].ihan_clock_khz == pixel_clock_khz)
			return (table[i].ihan_n);
	}
	return (0);
}

static void
igfx_display_audio_quiesce(igfx_state_t *st, boolean_t wait)
{
	uint32_t cfg;
	uint32_t pin;

	if (!st->is_bringup_audio)
		return;
	cfg = igfx_mmio_read32(st, IGFX_HSW_AUD_CFG_A);
	cfg &= ~(IGFX_AUD_CFG_N_VALUE_INDEX |
	    IGFX_AUD_CFG_N_PROG_ENABLE | IGFX_AUD_CFG_N_MASK);
	igfx_mmio_write32(st, IGFX_HSW_AUD_CFG_A, cfg);
	pin = igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	pin &= ~IGFX_AUDIO_ELD_VALID(IGFX_AUDIO_TRANS_A);
	igfx_mmio_write32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD, pin);
	if (wait && st->is_scanout_frame_usecs != 0) {
		drv_usecwait(st->is_scanout_frame_usecs);
		drv_usecwait(st->is_scanout_frame_usecs);
	}
	pin = igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	pin &= ~IGFX_AUDIO_OUTPUT_ENABLE(IGFX_AUDIO_TRANS_A);
	igfx_mmio_write32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD, pin);
	(void) igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
}

static int
igfx_display_audio_enable_locked(igfx_state_t *st,
    const gdi_audio_config_t *config)
{
	const gdi_display_audio_desc_t *desc;
	uint32_t pin;
	uint32_t cfg;
	uint32_t mcts;
	uint32_t n;
	uint32_t clock_code;
	uint32_t connector;

	if (st == NULL || config == NULL || !st->is_bringup_audio)
		return (ENOTSUP);
	if (config->gac_format != GDI_AUDIO_FORMAT_LPCM ||
	    config->gac_sample_rate_hz == 0 || config->gac_channels == 0)
		return (EINVAL);
	if (!st->is_scanout_active || st->is_selected_connector < 0 ||
	    st->is_selected_connector >= (int)st->is_connector_count ||
	    st->is_selected_ddi != 1 || !st->is_display_path_ready)
		return (ENXIO);
	connector = (uint32_t)st->is_selected_connector;
	if (st->is_connectors[connector].gdcd_status !=
	    GDI_DISPLAY_CONNECTOR_CONNECTED)
		return (ENXIO);
	desc = &st->is_connector_audio[connector];
	if ((desc->gdad_flags & GDI_DISPLAY_AUDIO_FLAG_ELD_VALID) == 0)
		return (ENOTSUP);
	if (st->is_audio_enabled)
		return (EBUSY);
	st->is_audio_regs_dirty = B_TRUE;
	/* Enable audio presence detect. */
	pin = igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	pin |= IGFX_AUDIO_OUTPUT_ENABLE(IGFX_AUDIO_TRANS_A);
	igfx_mmio_write32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD, pin);
	(void) igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	if (st->is_scanout_frame_usecs != 0)
		drv_usecwait(st->is_scanout_frame_usecs);

	/* ELD is conveyed by the core endpoint, not the hardware ELD buffer. */
	pin = igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	pin &= ~IGFX_AUDIO_ELD_VALID(IGFX_AUDIO_TRANS_A);
	igfx_mmio_write32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD, pin);

	clock_code = igfx_hdmi_audio_clock_code(st->is_scanout_pixel_clock_khz);
	cfg = igfx_mmio_read32(st, IGFX_HSW_AUD_CFG_A);
	cfg &= ~(IGFX_AUD_CFG_N_VALUE_INDEX | IGFX_AUD_CFG_N_PROG_ENABLE |
	    IGFX_AUD_CFG_N_MASK | IGFX_AUD_CFG_PIXEL_CLOCK_MASK);
	cfg |= IGFX_AUD_CFG_PIXEL_CLOCK(clock_code);
	n = igfx_hdmi_audio_n(config->gac_sample_rate_hz,
	    st->is_scanout_pixel_clock_khz);
	if (n != 0) {
		cfg &= ~IGFX_AUD_CFG_N_MASK;
		cfg |= IGFX_AUD_CFG_N(n) | IGFX_AUD_CFG_N_PROG_ENABLE;
	}
	igfx_mmio_write32(st, IGFX_HSW_AUD_CFG_A, cfg);
	mcts = igfx_mmio_read32(st, IGFX_HSW_AUD_M_CTS_ENABLE_A);
	mcts &= ~(IGFX_AUD_M_CTS_M_PROG_ENABLE |
	    IGFX_AUD_M_CTS_M_VALUE_INDEX);
	igfx_mmio_write32(st, IGFX_HSW_AUD_M_CTS_ENABLE_A, mcts);
	(void) igfx_mmio_read32(st, IGFX_HSW_AUD_CFG_A);
	(void) igfx_mmio_read32(st, IGFX_HSW_AUD_M_CTS_ENABLE_A);
	pin = igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	if (pin == 0xffffffffU ||
	    (pin & IGFX_AUDIO_OUTPUT_ENABLE(IGFX_AUDIO_TRANS_A)) == 0) {
		cmn_err(CE_WARN, "igfx: audio enable readback failed pin=0x%x",
		    pin);
		igfx_display_audio_quiesce(st, B_FALSE);
		return (EIO);
	}
	st->is_audio_enabled = B_TRUE;
	st->is_audio_config = *config;
	st->is_audio_enable_count++;
	cmn_err(CE_NOTE,
	    "igfx: audio enable count=%u rate=%u channels=%u "
	    "aud_cfg=0x%x mcts=0x%x pin=0x%x",
	    st->is_audio_enable_count, config->gac_sample_rate_hz,
	    config->gac_channels, igfx_mmio_read32(st, IGFX_HSW_AUD_CFG_A),
	    igfx_mmio_read32(st, IGFX_HSW_AUD_M_CTS_ENABLE_A), pin);
	return (0);
}

static int
igfx_display_audio_disable_locked(igfx_state_t *st, boolean_t wait)
{
	uint32_t pin;

	if (st == NULL || !st->is_bringup_audio)
		return (ENOTSUP);
	if (!st->is_audio_enabled)
		return (0);
	igfx_display_audio_quiesce(st, wait);
	pin = igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	if (pin == 0xffffffffU ||
	    (pin & IGFX_AUDIO_OUTPUT_ENABLE(IGFX_AUDIO_TRANS_A)) != 0) {
		cmn_err(CE_WARN, "igfx: audio disable readback failed pin=0x%x",
		    pin);
		return (EIO);
	}
	st->is_audio_enabled = B_FALSE;
	(void) memset(&st->is_audio_config, 0, sizeof (st->is_audio_config));
	st->is_audio_disable_count++;
	cmn_err(CE_NOTE,
	    "igfx: audio disable count=%u aud_cfg=0x%x pin=0x%x",
	    st->is_audio_disable_count,
	    igfx_mmio_read32(st, IGFX_HSW_AUD_CFG_A), pin);
	return (0);
}

static int
igfx_display_audio_enable(void *priv, uint32_t connector_id,
    const gdi_audio_config_t *config)
{
	igfx_state_t *st = priv;
	int rc;

	if (st == NULL || config == NULL)
		return (EINVAL);
	mutex_enter(&st->is_display_lock);
	if (!st->is_bringup_audio) {
		mutex_exit(&st->is_display_lock);
		return (ENOTSUP);
	}
	if (st->is_selected_connector < 0 ||
	    connector_id != (uint32_t)st->is_selected_connector) {
		mutex_exit(&st->is_display_lock);
		return (ENOENT);
	}
	rc = igfx_display_audio_enable_locked(st, config);
	mutex_exit(&st->is_display_lock);
	return (rc);
}

static int
igfx_display_audio_disable(void *priv, uint32_t connector_id, uint32_t flags)
{
	igfx_state_t *st = priv;
	int rc;

	(void) flags;
	if (st == NULL)
		return (EINVAL);
	mutex_enter(&st->is_display_lock);
	if (!st->is_bringup_audio) {
		mutex_exit(&st->is_display_lock);
		return (ENOTSUP);
	}
	if (st->is_selected_connector < 0 ||
	    connector_id != (uint32_t)st->is_selected_connector) {
		mutex_exit(&st->is_display_lock);
		return (ENOENT);
	}
	rc = igfx_display_audio_disable_locked(st, B_TRUE);
	mutex_exit(&st->is_display_lock);
	return (rc);
}

static void
igfx_display_audio_selftest_locked(igfx_state_t *st)
{
	gdi_audio_config_t cfg;
	int rc;

	if (st == NULL || !st->is_bringup_audio || !st->is_audio_selftest ||
	    st->is_audio_selftest_done)
		return;
	st->is_audio_selftest_done = B_TRUE;
	(void) memset(&cfg, 0, sizeof (cfg));
	cfg.gac_size = sizeof (cfg);
	cfg.gac_version = GDI_AUDIO_CONFIG_VERSION;
	cfg.gac_sample_rate_hz = 48000;
	cfg.gac_channels = 2;
	cfg.gac_format = GDI_AUDIO_FORMAT_LPCM;
	rc = igfx_display_audio_enable_locked(st, &cfg);
	if (rc != 0) {
		st->is_audio_selftest_fail_count++;
		cmn_err(CE_WARN, "igfx: audio selftest enable failed rc=%d",
		    rc);
		return;
	}
	rc = igfx_display_audio_disable_locked(st, B_TRUE);
	if (rc != 0) {
		st->is_audio_selftest_fail_count++;
		cmn_err(CE_WARN, "igfx: audio selftest disable failed rc=%d",
		    rc);
		return;
	}
	st->is_audio_selftest_count++;
	cmn_err(CE_NOTE, "igfx: audio selftest ok count=%u",
	    st->is_audio_selftest_count);
}

/*
 * Restore a complete register snapshot without sleeping.  This is used both
 * for firmware-state recovery (from display-provider callbacks under the core
 * lock) and for rollback of a failed modeset in the display taskq.
 */
static void
igfx_display_regs_write(igfx_state_t *st, const igfx_display_regs_t *r,
    boolean_t wait)
{
	uint32_t v;
	uint32_t i;
	uint32_t pipe = st->is_active_pipe;
	uint32_t trans = st->is_active_trans;
	uint32_t ddi = st->is_active_ddi;
	uint32_t pll = st->is_active_pll;

	if (st->is_audio_enabled)
		igfx_display_audio_quiesce(st, wait);
	igfx_mmio_write32(st, igfx_pipe_dspcntr(pipe), 0);
	(void) igfx_mmio_read32(st, igfx_pipe_dspcntr(pipe));
	(void) igfx_display_pipe_off(st, wait);
	v = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));
	if ((v & IGFX_DDI_BUF_CTL_ENABLE) != 0) {
		igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(ddi),
		    v & ~IGFX_DDI_BUF_CTL_ENABLE);
		(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));
	}
	igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(trans), 0);
	igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(trans),
	    IGFX_TRANS_CLK_SEL_DISABLED);

	igfx_mmio_write32(st, IGFX_LCPLL2_CTL,
	    r->idr_lcpll2 & ~IGFX_DPLL_PLL_ENABLE);
	igfx_mmio_write32(st, IGFX_DPLL_CFGCR1(pll), r->idr_dpll1_cfgcr1);
	igfx_mmio_write32(st, IGFX_DPLL_CFGCR2(pll), r->idr_dpll1_cfgcr2);
	igfx_mmio_write32(st, IGFX_DPLL_CTRL1, r->idr_dpll_ctrl1);
	igfx_mmio_write32(st, IGFX_DPLL_CTRL2, r->idr_dpll_ctrl2);
	igfx_mmio_write32(st, IGFX_LCPLL2_CTL, r->idr_lcpll2);
	(void) igfx_mmio_read32(st, IGFX_LCPLL2_CTL);

	igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_LO(ddi, 9),
	    r->idr_ddi_trans_lo);
	igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_HI(ddi, 9),
	    r->idr_ddi_trans_hi);
	igfx_mmio_write32(st, IGFX_DISPIO_CR_TX_BMU_CR0,
	    r->idr_balance_leg);
	igfx_mmio_write32(st, IGFX_CHICKEN_TRANS(trans),
	    r->idr_chicken_trans);

	igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(trans),
	    r->idr_dip_ctl & ~(IGFX_VIDEO_DIP_ENABLE_AVI |
	    IGFX_VIDEO_DIP_ENABLE_GCP));
	for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
		igfx_mmio_write32(st,
		    IGFX_HSW_VIDEO_DIP_AVI_DATA(trans) + i * 4U,
		    r->idr_dip_avi[i]);
	}
	igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_GCP(trans), r->idr_dip_gcp);
	igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(trans), r->idr_dip_ctl);

	igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(trans),
	    r->idr_trans_clk_sel);
	igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(trans),
	    r->idr_trans_ddi);
	igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(ddi), r->idr_ddi_buf);
	(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));
	igfx_mmio_write32(st, igfx_pipe_htotal(pipe), r->idr_htotal);
	igfx_mmio_write32(st, igfx_pipe_hblank(pipe), r->idr_hblank);
	igfx_mmio_write32(st, igfx_pipe_hsync(pipe), r->idr_hsync);
	igfx_mmio_write32(st, igfx_pipe_vtotal(pipe), r->idr_vtotal);
	igfx_mmio_write32(st, igfx_pipe_vblank(pipe), r->idr_vblank);
	igfx_mmio_write32(st, igfx_pipe_vsync(pipe), r->idr_vsync);
	igfx_mmio_write32(st, igfx_pipe_pipesrc(pipe), r->idr_pipesrc);
	igfx_mmio_write32(st, igfx_pipe_gamma(pipe), r->idr_gamma_mode);
	igfx_mmio_write32(st, igfx_pipe_pipeconf(pipe), r->idr_pipeconf);
	igfx_mmio_write32(st, igfx_pipe_dspstride(pipe),
	    r->idr_dspstride);
	igfx_mmio_write32(st, igfx_pipe_dspsize(pipe), r->idr_dspsize);
	igfx_mmio_write32(st, igfx_pipe_dsppos(pipe), r->idr_dsppos);
	igfx_mmio_write32(st, igfx_pipe_dspoffset(pipe), r->idr_dspoffset);
	igfx_mmio_write32(st, igfx_pipe_dspaddr(pipe), r->idr_dspaddr);
	igfx_mmio_write32(st, igfx_pipe_dspsurf(pipe), r->idr_dspsurf);
	igfx_mmio_write32(st, igfx_pipe_dspcntr(pipe), r->idr_dspcntr);
	(void) igfx_mmio_read32(st, igfx_pipe_dspcntr(pipe));
	if (st->is_bringup_audio && st->is_audio_regs_dirty) {
		igfx_mmio_write32(st, IGFX_HSW_AUD_CFG_A, r->idr_aud_cfg);
		igfx_mmio_write32(st, IGFX_HSW_AUD_M_CTS_ENABLE_A,
		    r->idr_aud_m_cts);
		igfx_mmio_write32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD,
		    r->idr_aud_pin_eld);
		(void) igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	}
}

static void
igfx_display_saved_regs(igfx_state_t *st, igfx_display_regs_t *r)
{
	uint32_t i;

	r->idr_dspcntr = st->is_display_dspcntr;
	r->idr_dspstride = st->is_display_dsp_stride;
	r->idr_dspsize = st->is_display_dsp_size;
	r->idr_dsppos = st->is_display_dsp_pos;
	r->idr_dspoffset = st->is_display_dsp_offset;
	r->idr_dspaddr = st->is_display_dsp_addr;
	r->idr_dspsurf = st->is_display_surf;
	r->idr_htotal = st->is_display_htotal;
	r->idr_hblank = st->is_display_hblank;
	r->idr_hsync = st->is_display_hsync;
	r->idr_vtotal = st->is_display_vtotal;
	r->idr_vblank = st->is_display_vblank;
	r->idr_vsync = st->is_display_vsync;
	r->idr_pipesrc = st->is_display_pipesrc;
	r->idr_pipeconf = st->is_display_pipeconf;
	r->idr_gamma_mode = st->is_display_gamma_mode;
	r->idr_trans_clk_sel = st->is_display_trans_clk_sel;
	r->idr_trans_ddi = st->is_display_trans_ddi;
	r->idr_ddi_buf = st->is_display_ddi_buf;
	r->idr_dpll_ctrl1 = st->is_display_dpll_ctrl1;
	r->idr_dpll_ctrl2 = st->is_display_dpll_ctrl2;
	r->idr_lcpll2 = st->is_display_lcpll2;
	r->idr_dpll1_cfgcr1 = st->is_display_dpll1_cfgcr1;
	r->idr_dpll1_cfgcr2 = st->is_display_dpll1_cfgcr2;
	r->idr_chicken_trans = st->is_display_chicken_trans;
	r->idr_ddi_trans_lo = st->is_display_ddi_trans_lo;
	r->idr_ddi_trans_hi = st->is_display_ddi_trans_hi;
	r->idr_balance_leg = st->is_display_balance_leg;
	r->idr_dip_ctl = st->is_display_dip_ctl;
	for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++)
		r->idr_dip_avi[i] = st->is_display_dip_avi[i];
	r->idr_dip_gcp = st->is_display_dip_gcp;
	r->idr_aud_cfg = st->is_display_aud_cfg;
	r->idr_aud_m_cts = st->is_display_aud_m_cts;
	r->idr_aud_pin_eld = st->is_display_aud_pin_eld;
}

static void
igfx_display_store_regs(igfx_state_t *st, const igfx_display_regs_t *r)
{
	uint32_t i;

	st->is_display_dspcntr = r->idr_dspcntr;
	st->is_display_dsp_stride = r->idr_dspstride;
	st->is_display_dsp_size = r->idr_dspsize;
	st->is_display_dsp_pos = r->idr_dsppos;
	st->is_display_dsp_offset = r->idr_dspoffset;
	st->is_display_dsp_addr = r->idr_dspaddr;
	st->is_display_surf = r->idr_dspsurf;
	st->is_display_htotal = r->idr_htotal;
	st->is_display_hblank = r->idr_hblank;
	st->is_display_hsync = r->idr_hsync;
	st->is_display_vtotal = r->idr_vtotal;
	st->is_display_vblank = r->idr_vblank;
	st->is_display_vsync = r->idr_vsync;
	st->is_display_pipesrc = r->idr_pipesrc;
	st->is_display_pipeconf = r->idr_pipeconf;
	st->is_display_gamma_mode = r->idr_gamma_mode;
	st->is_display_trans_clk_sel = r->idr_trans_clk_sel;
	st->is_display_trans_ddi = r->idr_trans_ddi;
	st->is_display_ddi_buf = r->idr_ddi_buf;
	st->is_display_dpll_ctrl1 = r->idr_dpll_ctrl1;
	st->is_display_dpll_ctrl2 = r->idr_dpll_ctrl2;
	st->is_display_lcpll2 = r->idr_lcpll2;
	st->is_display_dpll1_cfgcr1 = r->idr_dpll1_cfgcr1;
	st->is_display_dpll1_cfgcr2 = r->idr_dpll1_cfgcr2;
	st->is_display_chicken_trans = r->idr_chicken_trans;
	st->is_display_ddi_trans_lo = r->idr_ddi_trans_lo;
	st->is_display_ddi_trans_hi = r->idr_ddi_trans_hi;
	st->is_display_balance_leg = r->idr_balance_leg;
	st->is_display_dip_ctl = r->idr_dip_ctl;
	for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++)
		st->is_display_dip_avi[i] = r->idr_dip_avi[i];
	st->is_display_dip_gcp = r->idr_dip_gcp;
	st->is_display_aud_cfg = r->idr_aud_cfg;
	st->is_display_aud_m_cts = r->idr_aud_m_cts;
	st->is_display_aud_pin_eld = r->idr_aud_pin_eld;
}

static int
igfx_display_restore_orig_locked(igfx_state_t *st)
{
	uint32_t base_page;
	uint32_t i;
	uint32_t mismatch = 0;
	uint32_t bad_page = 0;
	uint64_t got = 0;
	uint64_t want = 0;
	uint64_t bad_got = 0;
	uint64_t bad_want = 0;

	if (st->is_display_orig_ptes == NULL ||
	    st->is_display_surf_pages == 0)
		return (0);
	base_page = st->is_display_surf / PAGESIZE;
	mutex_enter(&st->is_ggtt_lock);
	for (i = 0; i < st->is_display_surf_pages; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    (base_page + i) * (uint32_t)sizeof (uint64_t);

		igfx_ggtt_write64(st, off, st->is_display_orig_ptes[i]);
	}
	igfx_ggtt_invalidate(st);
	for (i = 0; i < st->is_display_surf_pages; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    (base_page + i) * (uint32_t)sizeof (uint64_t);

		got = igfx_ggtt_read64(st, off);
		want = st->is_display_orig_ptes[i];
		if (got == want)
			continue;
		if (mismatch == 0) {
			bad_page = base_page + i;
			bad_got = got;
			bad_want = want;
		}
		mismatch++;
	}
	mutex_exit(&st->is_ggtt_lock);
	if (mismatch != 0) {
		cmn_err(CE_WARN,
		    "igfx: display PTE restore mismatch count=%u page=%u "
		    "got=0x%llx want=0x%llx", mismatch, bad_page,
		    (u_longlong_t)bad_got, (u_longlong_t)bad_want);
		return (EIO);
	}
	return (0);
}

static int
igfx_display_check_reg(igfx_state_t *st, const char *name, uint32_t reg,
    uint32_t want, uint32_t mask)
{
	uint32_t got = igfx_mmio_read32(st, reg);

	if ((got & mask) != (want & mask)) {
		cmn_err(CE_WARN,
		    "igfx: display restore mismatch %s got=0x%x want=0x%x",
		    name, got, want);
		return (EIO);
	}
	return (0);
}

static int
igfx_display_restore_state_locked(igfx_state_t *st)
{
	igfx_display_regs_t r;
	uint32_t i;
	int rc = 0;

	igfx_display_saved_regs(st, &r);
	igfx_display_regs_write(st, &r, B_FALSE);
	if (igfx_display_restore_orig_locked(st) != 0)
		rc = EIO;

	if (igfx_display_check_reg(st, "TRANS_CLK_SEL",
	    IGFX_TRANS_CLK_SEL(st->is_active_trans),
	    st->is_display_trans_clk_sel, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "TRANS_DDI_FUNC_CTL",
	    IGFX_TRANS_DDI_FUNC_CTL(st->is_active_trans),
	    st->is_display_trans_ddi, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DDI_BUF_CTL",
	    IGFX_DDI_BUF_CTL(st->is_active_ddi), st->is_display_ddi_buf,
	    ~IGFX_DDI_BUF_IS_IDLE) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DPLL_CTRL1", IGFX_DPLL_CTRL1,
	    st->is_display_dpll_ctrl1,
	    0x3fU << (st->is_active_pll * 6U)) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DPLL_CTRL2", IGFX_DPLL_CTRL2,
	    st->is_display_dpll_ctrl2,
	    IGFX_DPLL_CTRL2_DDI_CLK_OFF(st->is_active_ddi) |
	    IGFX_DPLL_CTRL2_DDI_CLK_SEL_MASK(st->is_active_ddi) |
	    IGFX_DPLL_CTRL2_DDI_SEL_OVERRIDE(st->is_active_ddi)) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "LCPLL2_CTL", IGFX_LCPLL2_CTL,
	    st->is_display_lcpll2, IGFX_DPLL_PLL_ENABLE) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DPLL1_CFGCR1",
	    IGFX_DPLL_CFGCR1(st->is_active_pll),
	    st->is_display_dpll1_cfgcr1, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DPLL1_CFGCR2",
	    IGFX_DPLL_CFGCR2(st->is_active_pll),
	    st->is_display_dpll1_cfgcr2, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "CHICKEN_TRANS",
	    IGFX_CHICKEN_TRANS(st->is_active_trans),
	    st->is_display_chicken_trans,
	    IGFX_CHICKEN_TRANS_A_ENABLE |
	    IGFX_CHICKEN_TRANS_A_VALUE) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DDI_BUF_TRANS_LO",
	    IGFX_DDI_BUF_TRANS_LO(st->is_active_ddi, 9),
	    st->is_display_ddi_trans_lo, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DDI_BUF_TRANS_HI",
	    IGFX_DDI_BUF_TRANS_HI(st->is_active_ddi, 9),
	    st->is_display_ddi_trans_hi, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "BALANCE_LEG",
	    IGFX_DISPIO_CR_TX_BMU_CR0, st->is_display_balance_leg,
	    IGFX_BALANCE_LEG_MASK(st->is_active_ddi) |
	    IGFX_BALANCE_LEG_DISABLE(st->is_active_ddi)) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DIP_CTL",
	    IGFX_HSW_VIDEO_DIP_CTL(st->is_active_trans),
	    st->is_display_dip_ctl, IGFX_VIDEO_DIP_ENABLE_AVI |
	    IGFX_VIDEO_DIP_ENABLE_GCP) != 0)
		rc = EIO;
	for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
		if (igfx_display_check_reg(st, "DIP_AVI_DATA",
		    IGFX_HSW_VIDEO_DIP_AVI_DATA(st->is_active_trans) + i * 4U,
		    st->is_display_dip_avi[i], 0xffffffffU) != 0)
			rc = EIO;
	}
	if (igfx_display_check_reg(st, "DIP_GCP",
	    IGFX_HSW_VIDEO_DIP_GCP(st->is_active_trans),
	    st->is_display_dip_gcp, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "PIPECONF",
	    igfx_pipe_pipeconf(st->is_active_pipe), st->is_display_pipeconf,
	    0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "GAMMA_MODE_A",
	    igfx_pipe_gamma(st->is_active_pipe),
	    st->is_display_gamma_mode, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DSPSTRIDE_A",
	    igfx_pipe_dspstride(st->is_active_pipe),
	    st->is_display_dsp_stride, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DSPSURF_A",
	    igfx_pipe_dspsurf(st->is_active_pipe),
	    st->is_display_surf, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DSPCNTR_A",
	    igfx_pipe_dspcntr(st->is_active_pipe),
	    st->is_display_dspcntr, 0xffffffffU) != 0)
		rc = EIO;
	if (st->is_bringup_audio) {
		if (igfx_display_check_reg(st, "AUD_CFG_A",
		    IGFX_HSW_AUD_CFG_A, st->is_display_aud_cfg,
		    IGFX_AUD_CFG_N_VALUE_INDEX | IGFX_AUD_CFG_N_PROG_ENABLE |
		    IGFX_AUD_CFG_N_MASK | IGFX_AUD_CFG_PIXEL_CLOCK_MASK) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "AUD_M_CTS_ENABLE_A",
		    IGFX_HSW_AUD_M_CTS_ENABLE_A, st->is_display_aud_m_cts,
		    IGFX_AUD_M_CTS_M_PROG_ENABLE |
		    IGFX_AUD_M_CTS_M_VALUE_INDEX |
		    IGFX_AUD_M_CTS_M_MASK) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "AUD_PIN_ELD_CP_VLD",
		    IGFX_HSW_AUD_PIN_ELD_CP_VLD, st->is_display_aud_pin_eld,
		    0x0fU) != 0)
			rc = EIO;
	}

	if (rc == 0) {
		st->is_audio_regs_dirty = B_FALSE;
		st->is_display_restore_count++;
		cmn_err(CE_NOTE,
		    "igfx: display restore ok count=%u dspcntr=0x%x "
		    "surf=0x%x ptes=%u", st->is_display_restore_count,
		    st->is_display_dspcntr, st->is_display_surf,
		    st->is_display_surf_pages);
	} else {
		st->is_display_restore_fail_count++;
		cmn_err(CE_WARN, "igfx: display restore failed count=%u",
		    st->is_display_restore_fail_count);
	}
	return (rc);
}

static int
igfx_display_disable_locked(igfx_state_t *st)
{
	int rc;

	if (!st->is_scanout_active)
		return (0);
	if (st->is_audio_enabled) {
		rc = igfx_display_audio_disable_locked(st, B_TRUE);
		if (rc != 0)
			return (rc);
	}
	rc = igfx_display_restore_state_locked(st);
	if (rc != 0)
		return (rc);
	st->is_scanout_active = B_FALSE;
	st->is_scanout_commit = 0;
	return (0);
}

static int
igfx_display_format_bits(uint32_t format, uint32_t *bitsp)
{
	switch (format) {
	case GDI_FORMAT_XRGB8888:
	case GDI_FORMAT_ARGB8888:
		*bitsp = IGFX_DSPCNTR_FORMAT_XRGB8888;
		return (0);
	case GDI_FORMAT_XBGR8888:
		*bitsp = IGFX_DSPCNTR_FORMAT_XBGR8888;
		return (0);
	case GDI_FORMAT_XRGB2101010:
	case GDI_FORMAT_ARGB2101010:
		*bitsp = IGFX_DSPCNTR_FORMAT_XRGB2101010;
		return (0);
	default:
		return (-1);
	}
}

static const gdi_display_mode_desc_t *
igfx_display_find_mode(igfx_state_t *st,
    const gdi_display_state_plane_t *plane)
{
	const gdi_display_mode_desc_t *mode;
	uint32_t connector;

	if (st->is_selected_connector < 0)
		return (NULL);
	connector = (uint32_t)st->is_selected_connector;
	if (plane->gdsp_mode_id >= st->is_connector_mode_counts[connector])
		return (NULL);
	mode = &st->is_connector_modes[connector][plane->gdsp_mode_id];
	if (mode->gdmd_width != plane->gdsp_width ||
	    mode->gdmd_height != plane->gdsp_height ||
	    (mode->gdmd_flags & GDI_DISPLAY_MODE_FLAG_INTERLACED) != 0)
		return (NULL);
	return (mode);
}

static uint32_t
igfx_display_mode_pages(uint32_t width, uint32_t height, uint64_t stride)
{
	uint64_t bytes;

	if (width == 0 || height == 0 || stride < (uint64_t)width * 4ULL ||
	    (stride & 63ULL) != 0)
		return (0);
	bytes = stride * height;
	if (bytes / height != stride || bytes >
	    (uint64_t)IGFX_DISPLAY_MAX_PAGES * PAGESIZE)
		return (0);
	return ((uint32_t)((bytes + PAGESIZE - 1) / PAGESIZE));
}

static int
igfx_display_wrpll_params(uint32_t pixel_clock_khz,
    igfx_wrpll_params_t *params)
{
	static const uint64_t central[] = {
		8400000000ULL, 9000000000ULL, 9600000000ULL
	};
	static const uint8_t even[] = {
		4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36,
		40, 42, 44, 48, 52, 54, 56, 60, 64, 66, 68, 70, 72, 76,
		78, 80, 84, 88, 90, 92, 96, 98
	};
	static const uint8_t odd[] = { 3, 5, 7, 9, 15, 21, 35 };
	uint64_t afe_clock;
	uint64_t best_deviation = UINT64_MAX;
	uint64_t best_central = 0;
	uint64_t best_dco = 0;
	uint32_t best_p = 0;
	uint32_t p0 = 0, p1 = 0, p2 = 0;
	uint32_t pass;
	uint32_t ci;
	uint32_t i;
	uint64_t scaled;

	if (pixel_clock_khz == 0 || params == NULL)
		return (-1);
	afe_clock = (uint64_t)pixel_clock_khz * 1000ULL * 5ULL;
	for (pass = 0; pass < 2; pass++) {
		const uint8_t *dividers = pass == 0 ? even : odd;
		uint32_t count = pass == 0 ? sizeof (even) : sizeof (odd);

		for (ci = 0; ci < sizeof (central) / sizeof (central[0]);
		    ci++) {
			for (i = 0; i < count; i++) {
				uint32_t p = dividers[i];
				uint64_t dco = afe_clock * p;
				uint64_t diff = dco >= central[ci] ?
				    dco - central[ci] : central[ci] - dco;
				uint64_t deviation = (10000ULL * diff) /
				    central[ci];
				boolean_t valid = dco >= central[ci] ?
				    deviation < 100ULL : deviation < 600ULL;

				if (valid && deviation < best_deviation) {
					best_deviation = deviation;
					best_central = central[ci];
					best_dco = dco;
					best_p = p;
				}
			}
		}
		if (pass == 0 && best_p != 0)
			break;
	}
	if (best_p == 0)
		return (-1);

	if ((best_p & 1U) == 0) {
		uint32_t half = best_p / 2U;

		if (half == 1 || half == 2 || half == 3 || half == 5) {
			p0 = 2;
			p1 = 1;
			p2 = half;
		} else if ((half & 1U) == 0) {
			p0 = 2;
			p1 = half / 2U;
			p2 = 2;
		} else if (half % 3U == 0) {
			p0 = 3;
			p1 = half / 3U;
			p2 = 2;
		} else if (half % 7U == 0) {
			p0 = 7;
			p1 = half / 7U;
			p2 = 2;
		}
	} else {
		switch (best_p) {
		case 3:
		case 9:
			p0 = 3;
			p1 = 1;
			p2 = best_p / 3U;
			break;
		case 5:
		case 7:
			p0 = best_p;
			p1 = 1;
			p2 = 1;
			break;
		case 15:
			p0 = 3;
			p1 = 1;
			p2 = 5;
			break;
		case 21:
			p0 = 7;
			p1 = 1;
			p2 = 3;
			break;
		case 35:
			p0 = 7;
			p1 = 1;
			p2 = 5;
			break;
		default:
			break;
		}
	}
	if (p0 == 0 || p1 == 0 || p2 == 0)
		return (-1);

	switch (best_central) {
	case 8400000000ULL:
		params->iwp_central_freq = 3;
		break;
	case 9000000000ULL:
		params->iwp_central_freq = 1;
		break;
	case 9600000000ULL:
		params->iwp_central_freq = 0;
		break;
	default:
		return (-1);
	}
	switch (p0) {
	case 1:
		params->iwp_pdiv = IGFX_DPLL_CFGCR2_PDIV_1;
		break;
	case 2:
		params->iwp_pdiv = IGFX_DPLL_CFGCR2_PDIV_2;
		break;
	case 3:
		params->iwp_pdiv = IGFX_DPLL_CFGCR2_PDIV_3;
		break;
	case 7:
		params->iwp_pdiv = IGFX_DPLL_CFGCR2_PDIV_7;
		break;
	default:
		return (-1);
	}
	switch (p2) {
	case 5:
		params->iwp_kdiv = IGFX_DPLL_CFGCR2_KDIV_5;
		break;
	case 2:
		params->iwp_kdiv = IGFX_DPLL_CFGCR2_KDIV_2;
		break;
	case 3:
		params->iwp_kdiv = IGFX_DPLL_CFGCR2_KDIV_3;
		break;
	case 1:
		params->iwp_kdiv = IGFX_DPLL_CFGCR2_KDIV_1;
		break;
	default:
		return (-1);
	}
	params->iwp_qdiv_ratio = p1;
	params->iwp_qdiv_mode = p1 == 1 ? 0 : 1;
	params->iwp_dco_integer = (uint32_t)(best_dco /
	    ((uint64_t)IGFX_HDMI_REF_CLOCK_KHZ * 1000ULL));
	scaled = best_dco / (IGFX_HDMI_REF_CLOCK_KHZ / 1000U);
	params->iwp_dco_fraction = (uint32_t)(((scaled -
	    (uint64_t)params->iwp_dco_integer * 1000000ULL) * 0x8000ULL) /
	    1000000ULL);
	if (params->iwp_dco_integer == 0 ||
	    params->iwp_dco_integer > IGFX_DPLL_CFGCR1_DCO_INTEGER_MASK ||
	    params->iwp_dco_fraction >
	    (IGFX_DPLL_CFGCR1_DCO_FRACTION_MASK >>
	    IGFX_DPLL_CFGCR1_DCO_FRACTION_SHIFT))
		return (-1);
	return (0);
}

static void
igfx_display_build_avi(igfx_display_work_t *work,
    const gdi_display_mode_desc_t *mode)
{
	uint8_t *b = work->idw_avi_data;
	uint32_t sum = 0;
	uint32_t i;
	uint8_t vic = 0;
	uint8_t picture_aspect = 0;

	(void) memset(b, 0, IGFX_HDMI_DIP_FIELDS * 4U);
	/*
	 * Hardware DIP layout inserts a reserved byte at index 3:
	 * b[0..2] = InfoFrame type/version/length, b[3] = hole,
	 * b[4] = checksum, b[5..17] = 13 AVI data bytes, and b[18..31]
	 * are zero padding written to force the hardware ECC calculation.
	 */
	b[0] = 0x82;
	b[1] = 2;
	b[2] = 13;
	if (mode->gdmd_width == 1920 && mode->gdmd_height == 1080 &&
	    mode->gdmd_refresh_hz == 60) {
		vic = 16;
		picture_aspect = 2;	/* 16:9 */
	} else if (mode->gdmd_width == 1366 && mode->gdmd_height == 768 &&
	    mode->gdmd_refresh_hz == 60) {
		vic = 0x51;
		picture_aspect = 2;	/* 16:9 */
	}
	/* RGB, underscan; active aspect = picture aspect. */
	b[5] = 0x02;
	b[6] = (uint8_t)((picture_aspect << 4) | 0x08);
	b[7] = 0;
	b[8] = vic;
	for (i = 0; i < 3; i++)
		sum += b[i];
	for (i = 5; i < 18; i++)
		sum += b[i];
	b[4] = (uint8_t)(0U - (sum & 0xffU));
}

static int
igfx_display_program_locked(igfx_state_t *st,
    const igfx_display_work_t *work)
{
	igfx_wrpll_params_t pll;
	uint32_t cfgcr1;
	uint32_t cfgcr2;
	uint32_t ctrl1;
	uint32_t ctrl2;
	uint32_t lcpll2;
	uint32_t ddi_buf;
	uint32_t dspcntr;
	uint32_t format;
	uint32_t trans;
	uint32_t dip;
	uint32_t balance;
	uint32_t chicken;
	uint32_t v;
	uint32_t i;

	if (igfx_display_format_bits(work->idw_format, &format) != 0 ||
	    !st->is_display_path_ready || st->is_selected_connector < 0 ||
	    st->is_display_orig_ptes == NULL ||
	    st->is_display_surf_pages == 0 || work->idw_surf_pages == 0 ||
	    work->idw_surf_pages > st->is_display_surf_pages)
		return (-1);
	if (igfx_display_wrpll_params(work->idw_pixel_clock_khz, &pll) != 0)
		return (-1);
	if (st->is_audio_enabled) {
		cmn_err(CE_WARN,
		    "igfx: scanout commit rejected while audio active");
		return (-1);
	}

	cfgcr1 = IGFX_DPLL_CFGCR1_FREQ_ENABLE |
	    (pll.iwp_dco_fraction << IGFX_DPLL_CFGCR1_DCO_FRACTION_SHIFT) |
	    pll.iwp_dco_integer;
	cfgcr2 = (pll.iwp_qdiv_ratio << IGFX_DPLL_CFGCR2_QDIV_RATIO_SHIFT) |
	    (pll.iwp_qdiv_mode != 0 ? IGFX_DPLL_CFGCR2_QDIV_MODE : 0) |
	    pll.iwp_kdiv | pll.iwp_pdiv | pll.iwp_central_freq;
	ctrl1 = igfx_mmio_read32(st, IGFX_DPLL_CTRL1);
	ctrl1 &= ~(0x3fU << (work->idw_pll * 6U));
	ctrl1 |= IGFX_DPLL_CTRL1_OVERRIDE(work->idw_pll) |
	    IGFX_DPLL_CTRL1_HDMI_MODE(work->idw_pll);
	ctrl2 = igfx_mmio_read32(st, IGFX_DPLL_CTRL2);
	ctrl2 &= ~(IGFX_DPLL_CTRL2_DDI_CLK_OFF(work->idw_ddi) |
	    IGFX_DPLL_CTRL2_DDI_CLK_SEL_MASK(work->idw_ddi) |
	    IGFX_DPLL_CTRL2_DDI_SEL_OVERRIDE(work->idw_ddi));
	ctrl2 |= IGFX_DPLL_CTRL2_DDI_CLK_SEL(work->idw_pll, work->idw_ddi) |
	    IGFX_DPLL_CTRL2_DDI_SEL_OVERRIDE(work->idw_ddi);

	/* Stop the old stream before changing its shared DPLL/DDI clock. */
	igfx_mmio_write32(st, igfx_pipe_dspcntr(work->idw_pipe), 0);
	(void) igfx_mmio_read32(st, igfx_pipe_dspcntr(work->idw_pipe));
	if (igfx_display_pipe_off(st, B_TRUE) != 0)
		return (-1);
	ddi_buf = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(work->idw_ddi));
	if (ddi_buf == 0xffffffffU)
		return (-1);
	if ((ddi_buf & IGFX_DDI_BUF_CTL_ENABLE) != 0) {
		igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(work->idw_ddi),
		    ddi_buf & ~IGFX_DDI_BUF_CTL_ENABLE);
		(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(work->idw_ddi));
	}
	igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(work->idw_trans), 0);
	igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(work->idw_trans),
	    IGFX_TRANS_CLK_SEL_DISABLED);

	lcpll2 = igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
	igfx_mmio_write32(st, IGFX_LCPLL2_CTL,
	    lcpll2 & ~IGFX_DPLL_PLL_ENABLE);
	igfx_mmio_write32(st, IGFX_DPLL_CTRL1, ctrl1);
	igfx_mmio_write32(st, IGFX_DPLL_CFGCR1(work->idw_pll), cfgcr1);
	igfx_mmio_write32(st, IGFX_DPLL_CFGCR2(work->idw_pll), cfgcr2);
	igfx_mmio_write32(st, IGFX_DPLL_CTRL2, ctrl2);
	igfx_mmio_write32(st, IGFX_LCPLL2_CTL, lcpll2 | IGFX_DPLL_PLL_ENABLE);
	(void) igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
	for (i = 0; i < IGFX_HDMI_PLL_POLL_COUNT; i++) {
		if ((igfx_mmio_read32(st, IGFX_DPLL_STATUS) &
		    IGFX_DPLL_STATUS_LOCK(work->idw_pll)) != 0)
			break;
		drv_usecwait(IGFX_HDMI_PLL_POLL_USECS);
	}
	if (i == IGFX_HDMI_PLL_POLL_COUNT) {
		cmn_err(CE_WARN,
		    "igfx: HDMI DPLL1 lock timeout status=0x%x",
		    igfx_mmio_read32(st, IGFX_DPLL_STATUS));
		return (-1);
	}

	/* KBL HDMI default buffer translation entry, written at slot 9. */
	igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_LO(work->idw_ddi, 9),
	    0x80003015U);
	igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_HI(work->idw_ddi, 9),
	    0x000000cdU);
	balance = igfx_mmio_read32(st, IGFX_DISPIO_CR_TX_BMU_CR0);
	balance &= ~(IGFX_BALANCE_LEG_MASK(work->idw_ddi) |
	    IGFX_BALANCE_LEG_DISABLE(work->idw_ddi));
	balance |= 1U << IGFX_BALANCE_LEG_SHIFT(work->idw_ddi);
	igfx_mmio_write32(st, IGFX_DISPIO_CR_TX_BMU_CR0, balance);

	chicken = igfx_mmio_read32(st, IGFX_CHICKEN_TRANS(work->idw_trans));
	igfx_mmio_write32(st, IGFX_CHICKEN_TRANS(work->idw_trans),
	    chicken | IGFX_CHICKEN_TRANS_A_ENABLE |
	    IGFX_CHICKEN_TRANS_A_VALUE);
	(void) igfx_mmio_read32(st, IGFX_CHICKEN_TRANS(work->idw_trans));
	drv_usecwait(1);
	igfx_mmio_write32(st, IGFX_CHICKEN_TRANS(work->idw_trans), chicken);

	igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(work->idw_trans),
	    IGFX_TRANS_CLK_SEL_PORT(work->idw_ddi));
	trans = IGFX_TRANS_DDI_FUNC_ENABLE |
	    IGFX_TRANS_DDI_SELECT_PORT(work->idw_ddi) |
	    IGFX_TRANS_DDI_MODE_SELECT_HDMI | IGFX_TRANS_DDI_BPC_8;
	if ((work->idw_sync_flags & GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE) != 0)
		trans |= IGFX_TRANS_DDI_PVSYNC;
	if ((work->idw_sync_flags & GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE) != 0)
		trans |= IGFX_TRANS_DDI_PHSYNC;

	dip = igfx_mmio_read32(st, IGFX_HSW_VIDEO_DIP_CTL(work->idw_trans));
	igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(work->idw_trans),
	    dip & ~(IGFX_VIDEO_DIP_ENABLE_AVI | IGFX_VIDEO_DIP_ENABLE_GCP));
	for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
		const uint8_t *b = &work->idw_avi_data[i * 4U];

		igfx_mmio_write32(st,
		    IGFX_HSW_VIDEO_DIP_AVI_DATA(work->idw_trans) + i * 4U,
		    (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
		    ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24));
	}
	igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_GCP(work->idw_trans), 0);
	igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(work->idw_trans),
	    dip | IGFX_VIDEO_DIP_ENABLE_AVI | IGFX_VIDEO_DIP_ENABLE_GCP);
	(void) igfx_mmio_read32(st, IGFX_HSW_VIDEO_DIP_CTL(work->idw_trans));

	igfx_mmio_write32(st, igfx_pipe_htotal(work->idw_pipe),
	    ((work->idw_htotal - 1) << 16) | (work->idw_width - 1));
	igfx_mmio_write32(st, igfx_pipe_hblank(work->idw_pipe),
	    ((work->idw_htotal - 1) << 16) | (work->idw_width - 1));
	igfx_mmio_write32(st, igfx_pipe_hsync(work->idw_pipe),
	    ((work->idw_hsync_end - 1) << 16) |
	    (work->idw_hsync_start - 1));
	igfx_mmio_write32(st, igfx_pipe_vtotal(work->idw_pipe),
	    ((work->idw_vtotal - 1) << 16) | (work->idw_height - 1));
	igfx_mmio_write32(st, igfx_pipe_vblank(work->idw_pipe),
	    ((work->idw_vtotal - 1) << 16) | (work->idw_height - 1));
	igfx_mmio_write32(st, igfx_pipe_vsync(work->idw_pipe),
	    ((work->idw_vsync_end - 1) << 16) |
	    (work->idw_vsync_start - 1));
	igfx_mmio_write32(st, igfx_pipe_pipesrc(work->idw_pipe),
	    ((work->idw_width - 1) << 16) | (work->idw_height - 1));
	igfx_mmio_write32(st, igfx_pipe_gamma(work->idw_pipe), 0);
	igfx_mmio_write32(st, igfx_pipe_pipeconf(work->idw_pipe),
	    st->is_display_pipeconf & ~(IGFX_PIPECONF_ENABLE |
	    IGFX_PIPECONF_STATE_ENABLE));
	igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(work->idw_trans), trans);
	igfx_mmio_write32(st, igfx_pipe_pipeconf(work->idw_pipe),
	    (st->is_display_pipeconf & ~IGFX_PIPECONF_STATE_ENABLE) |
	    IGFX_PIPECONF_ENABLE);
	(void) igfx_mmio_read32(st, igfx_pipe_pipeconf(work->idw_pipe));

	dspcntr = IGFX_DSPCNTR_ENABLE | format;
	igfx_mmio_write32(st, igfx_pipe_dspstride(work->idw_pipe),
	    (uint32_t)(work->idw_stride >> IGFX_DSPSTRIDE_SHIFT));
	igfx_mmio_write32(st, igfx_pipe_dspsize(work->idw_pipe),
	    ((work->idw_height - 1) << 16) | (work->idw_width - 1));
	igfx_mmio_write32(st, igfx_pipe_dsppos(work->idw_pipe), 0);
	igfx_mmio_write32(st, igfx_pipe_dspoffset(work->idw_pipe), 0);
	igfx_mmio_write32(st, igfx_pipe_dspaddr(work->idw_pipe), 0);
	igfx_mmio_write32(st, igfx_pipe_dspsurf(work->idw_pipe),
	    st->is_display_surf);
	igfx_mmio_write32(st, igfx_pipe_dspcntr(work->idw_pipe), dspcntr);
	(void) igfx_mmio_read32(st, igfx_pipe_dspcntr(work->idw_pipe));

	ddi_buf = (igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(work->idw_ddi)) &
	    ~IGFX_DDI_BUF_EMP_MASK) | IGFX_DDI_BUF_TRANS_SELECT(9) |
	    IGFX_DDI_BUF_CTL_ENABLE;
	igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(work->idw_ddi), ddi_buf);
	(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(work->idw_ddi));
	for (i = 0; i < IGFX_HDMI_DDI_POLL_COUNT; i++) {
		v = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(work->idw_ddi));
		if (v != 0xffffffffU && (v & IGFX_DDI_BUF_IS_IDLE) == 0)
			break;
		drv_usecwait(IGFX_HDMI_DDI_POLL_USECS);
	}
	if (i == IGFX_HDMI_DDI_POLL_COUNT) {
		cmn_err(CE_WARN, "igfx: HDMI DDI B activation timeout buf=0x%x",
		    igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(work->idw_ddi)));
		return (-1);
	}
	cmn_err(CE_NOTE,
	    "igfx: scanout commit %llu mode=%ux%u@%u stride=0x%llx "
	    "clock=%ukHz pll=0x%x/0x%x ctrl=0x%x/0x%x dspcntr=0x%x "
	    "surflive=0x%x ddi_buf=0x%x trans=0x%x",
	    (u_longlong_t)work->idw_commit_id, work->idw_width,
	    work->idw_height, work->idw_refresh_hz,
	    (u_longlong_t)work->idw_stride, work->idw_pixel_clock_khz,
	    cfgcr1, cfgcr2, igfx_mmio_read32(st, IGFX_DPLL_CTRL1),
	    igfx_mmio_read32(st, IGFX_DPLL_CTRL2),
	    igfx_mmio_read32(st, igfx_pipe_dspcntr(work->idw_pipe)),
	    igfx_mmio_read32(st, igfx_pipe_dspsurflive(work->idw_pipe)),
	    igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(work->idw_ddi)),
	    igfx_mmio_read32(st, IGFX_TRANS_DDI_FUNC_CTL(work->idw_trans)));
	return (0);
}

static void
igfx_display_commit_worker(void *arg)
{
	igfx_display_work_t *work = arg;
	igfx_state_t *st = work->idw_state;
	igfx_dma_map_t dma_map;
	igfx_display_regs_t saved_regs;
	uint64_t *pages;
	uint64_t *saved;
	uint64_t map_bytes;
	uint32_t page_count;
	uint32_t base_page;
	uint32_t i;
	boolean_t canceled;
	boolean_t active = B_FALSE;
	boolean_t programmed = B_FALSE;
	boolean_t was_active;
	int rc = -1;

	(void) memset(&dma_map, 0, sizeof (dma_map));
	page_count = work->idw_surf_pages;
	if (page_count == 0 || page_count > st->is_display_surf_pages ||
	    page_count > IGFX_DISPLAY_MAX_PAGES) {
		cmn_err(CE_WARN, "igfx: scanout invalid page count %u",
		    page_count);
		goto out;
	}
	map_bytes = (uint64_t)page_count * PAGESIZE;
	pages = kmem_alloc(page_count * sizeof (uint64_t), KM_SLEEP);
	saved = kmem_alloc(page_count * sizeof (uint64_t), KM_SLEEP);
	if (pages == NULL || saved == NULL) {
		if (pages != NULL)
			kmem_free(pages, page_count * sizeof (uint64_t));
		if (saved != NULL)
			kmem_free(saved, page_count * sizeof (uint64_t));
		goto out;
	}
	if (igfx_dma_bind_pages_flags_max(st,
	    work->idw_bo_kvaddr + work->idw_offset, map_bytes,
	    &dma_map, pages, &page_count, B_TRUE,
	    IGFX_DISPLAY_MAX_PAGES) != 0) {
		kmem_free(pages, page_count * sizeof (uint64_t));
		kmem_free(saved, page_count * sizeof (uint64_t));
		cmn_err(CE_WARN,
		    "igfx: scanout BO DMA bind failed offset=0x%llx "
		    "size=0x%llx", (u_longlong_t)work->idw_offset,
		    (u_longlong_t)map_bytes);
		goto out;
	}
	igfx_dma_map_free(&dma_map);
	if (page_count != work->idw_surf_pages) {
		kmem_free(pages, page_count * sizeof (uint64_t));
		kmem_free(saved, page_count * sizeof (uint64_t));
		cmn_err(CE_WARN, "igfx: scanout page count changed %u",
		    page_count);
		goto out;
	}

	base_page = st->is_display_surf / PAGESIZE;
	mutex_enter(&st->is_display_lock);
	was_active = st->is_scanout_active;
	if (work->idw_canceled) {
		mutex_exit(&st->is_display_lock);
		kmem_free(pages, page_count * sizeof (uint64_t));
		kmem_free(saved, page_count * sizeof (uint64_t));
		goto out;
	}
	st->is_active_pipe = work->idw_pipe;
	st->is_active_trans = work->idw_trans;
	st->is_active_ddi = work->idw_ddi;
	st->is_active_pll = work->idw_pll;
	igfx_display_regs_read(st, &saved_regs);
	mutex_enter(&st->is_ggtt_lock);
	for (i = 0; i < page_count; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    (base_page + i) * (uint32_t)sizeof (uint64_t);

		saved[i] = igfx_ggtt_read64(st, off);
		igfx_ggtt_write64(st, off,
		    pages[i] | IGFX_GGTT_PAGE_PRESENT);
	}
	igfx_ggtt_invalidate(st);
	mutex_exit(&st->is_ggtt_lock);
	kmem_free(pages, page_count * sizeof (uint64_t));

	if ((work->idw_flags & GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL) != 0) {
		cmn_err(CE_NOTE,
		    "igfx: scanout commit %llu injected failure",
		    (u_longlong_t)work->idw_commit_id);
		rc = -1;
	} else {
		programmed = B_TRUE;
		rc = igfx_display_program_locked(st, work);
	}
	if (rc == 0) {
		if (!was_active) {
			igfx_display_store_regs(st, &saved_regs);
			st->is_active_connector = (int)work->idw_connector;
		}
		st->is_scanout_active = B_TRUE;
		st->is_scanout_commit = work->idw_commit_id;
		st->is_scanout_pixel_clock_khz =
		    work->idw_pixel_clock_khz;
		st->is_scanout_htotal = work->idw_htotal;
		st->is_scanout_vtotal = work->idw_vtotal;
		if (work->idw_pixel_clock_khz != 0) {
			uint64_t usecs = ((uint64_t)work->idw_htotal *
			    work->idw_vtotal * 1000ULL +
			    work->idw_pixel_clock_khz / 2U) /
			    work->idw_pixel_clock_khz;

			if (usecs < 1000)
				usecs = 1000;
			if (usecs > 100000)
				usecs = 100000;
			st->is_scanout_frame_usecs = (uint32_t)usecs;
		} else {
			st->is_scanout_frame_usecs = 0;
		}
		active = B_TRUE;
		igfx_display_audio_selftest_locked(st);
	} else {
		if (programmed)
			igfx_display_regs_write(st, &saved_regs, B_TRUE);
		mutex_enter(&st->is_ggtt_lock);
		for (i = 0; i < page_count; i++) {
			uint32_t off = IGFX_GGTT_PTE_OFFSET +
			    (base_page + i) * (uint32_t)sizeof (uint64_t);

			igfx_ggtt_write64(st, off, saved[i]);
		}
		igfx_ggtt_invalidate(st);
		mutex_exit(&st->is_ggtt_lock);
	}
	kmem_free(saved, page_count * sizeof (uint64_t));
	mutex_exit(&st->is_display_lock);

out:
	mutex_enter(&st->is_display_lock);
	if (st->is_display_pending == work)
		st->is_display_pending = NULL;
	canceled = work->idw_canceled;
	mutex_exit(&st->is_display_lock);
	if (!canceled) {
		(void) gdi_display_commit_complete(
		    &st->is_display_provider, work->idw_commit_id,
		    (rc == 0 && active) ? GDI_DISPLAY_COMPLETE_OK :
		    GDI_DISPLAY_COMPLETE_ERROR);
	}
	kmem_free(work, sizeof (*work));
}

static int
igfx_display_get_modes(void *priv, uint32_t connector_id,
    gdi_display_mode_desc_t *modes, uint32_t max_modes, uint32_t *countp)
{
	igfx_state_t *st = priv;
	uint32_t count;

	if (st == NULL || modes == NULL || countp == NULL)
		return (EINVAL);
	if (connector_id >= st->is_connector_count)
		return (ENOENT);
	count = st->is_connector_mode_counts[connector_id];
	if (count > max_modes)
		count = max_modes;
	if (count != 0) {
		(void) memcpy(modes, st->is_connector_modes[connector_id],
		    count * sizeof (*modes));
	}
	*countp = count;
	return (0);
}

static int
igfx_display_get_modes_v2(void *priv, uint32_t connector_id,
    uint32_t offset, gdi_display_mode_v2_desc_t *modes, uint32_t max_modes,
    uint32_t *totalp)
{
	igfx_state_t *st = priv;
	uint32_t total;
	uint32_t n;

	if (st == NULL || totalp == NULL)
		return (EINVAL);
	if (connector_id >= st->is_connector_count_v2)
		return (ENOENT);
	total = st->is_connector_mode_counts_v2[connector_id];
	*totalp = total;
	if (modes == NULL || max_modes == 0)
		return (0);
	if (offset >= total)
		return (0);
	n = total - offset;
	if (n > max_modes)
		n = max_modes;
	(void) memcpy(modes,
	    &st->is_connector_modes_v2[connector_id][offset],
	    n * sizeof (*modes));
	return (0);
}

static int
igfx_display_get_audio(void *priv, uint32_t connector_id,
    gdi_display_audio_desc_t *desc)
{
	igfx_state_t *st = priv;

	if (st == NULL || desc == NULL)
		return (EINVAL);
	mutex_enter(&st->is_display_lock);
	if (connector_id >= st->is_connector_count) {
		mutex_exit(&st->is_display_lock);
		return (ENOENT);
	}
	(void) memcpy(desc, &st->is_connector_audio[connector_id],
	    sizeof (*desc));
	mutex_exit(&st->is_display_lock);
	return (0);
}

static int
igfx_display_submit_work(igfx_state_t *st, igfx_display_work_t *work)
{
	mutex_enter(&st->is_display_lock);
	if (st->is_display_pending != NULL) {
		mutex_exit(&st->is_display_lock);
		kmem_free(work, sizeof (*work));
		return (EBUSY);
	}
	st->is_display_pending = work;
	mutex_exit(&st->is_display_lock);
	if (ddi_taskq_dispatch(st->is_display_taskq,
	    igfx_display_commit_worker, work, DDI_NOSLEEP) != DDI_SUCCESS) {
		mutex_enter(&st->is_display_lock);
		if (st->is_display_pending == work)
			st->is_display_pending = NULL;
		mutex_exit(&st->is_display_lock);
		kmem_free(work, sizeof (*work));
		return (ENOMEM);
	}
	return (0);
}

static int
igfx_display_validate_plane(igfx_state_t *st,
    const gdi_display_state_plane_t *plane)
{
	const gdi_display_mode_desc_t *mode;
	uint32_t format;
	uint32_t pages;
	uint64_t map_bytes;

	if (st == NULL || plane == NULL || !st->is_display_path_ready ||
	    st->is_selected_connector < 0 ||
	    st->is_selected_connector >= (int)st->is_connector_count ||
	    st->is_selected_ddi != 1 ||
	    st->is_display_orig_ptes == NULL ||
	    st->is_display_surf_pages == 0)
		return (ENOTSUP);
	if (st->is_connectors[st->is_selected_connector].gdcd_status !=
	    GDI_DISPLAY_CONNECTOR_CONNECTED)
		return (ENXIO);
	if (plane->gdsp_plane_id != (uint32_t)st->is_selected_connector ||
	    plane->gdsp_head_id != (uint32_t)st->is_selected_connector)
		return (ENOTSUP);
	if (igfx_display_format_bits(plane->gdsp_format, &format) != 0)
		return (ENOTSUP);
	mode = igfx_display_find_mode(st, plane);
	if (mode == NULL)
		return (ENOSPC);
	pages = igfx_display_mode_pages(plane->gdsp_width,
	    plane->gdsp_height, plane->gdsp_stride);
	if (pages == 0 || pages > st->is_display_surf_pages)
		return (ENOSPC);
	if ((plane->gdsp_offset & (PAGESIZE - 1)) != 0)
		return (EINVAL);
	if (plane->gdsp_bo_kvaddr == NULL ||
	    ((uintptr_t)plane->gdsp_bo_kvaddr & (PAGESIZE - 1)) != 0)
		return (EINVAL);
	map_bytes = (uint64_t)pages * PAGESIZE;
	if (plane->gdsp_offset > plane->gdsp_bo_size ||
	    map_bytes > plane->gdsp_bo_size - plane->gdsp_offset)
		return (ENOSPC);
	return (0);
}

static int
igfx_display_validate(void *priv, const gdi_display_state_t *state)
{
	igfx_state_t *st = priv;

	if (st == NULL || state == NULL || state->gds_plane_count == 0 ||
	    state->gds_plane_count > st->is_plane_count)
		return (EINVAL);
	if (state->gds_plane_count != 1)
		return (ENOTSUP);
	return (igfx_display_validate_plane(st, &state->gds_planes[0]));
}

static int
igfx_display_commit(void *priv, uint64_t commit_id,
    const gdi_display_state_t *state, uint32_t flags, uint64_t delay_ns)
{
	igfx_state_t *st = priv;
	const gdi_display_state_plane_t *plane;
	const gdi_display_mode_desc_t *mode;
	igfx_display_work_t *work;
	int error;

	(void) delay_ns;
	if (st == NULL || state == NULL || state->gds_plane_count != 1)
		return (EINVAL);
	if ((flags & GDI_DISPLAY_COMMIT_FLAG_TEST_MASK) != 0 &&
	    (flags & GDI_DISPLAY_COMMIT_FLAG_TEST_MASK) !=
	    GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL)
		return (ENOTSUP);
	plane = &state->gds_planes[0];
	error = igfx_display_validate_plane(st, plane);
	if (error != 0)
		return (error);
	mode = igfx_display_find_mode(st, plane);
	if (mode == NULL)
		return (ENOSPC);
	if (st->is_display_taskq == NULL)
		return (ENXIO);
	work = kmem_zalloc(sizeof (*work), KM_NOSLEEP);
	if (work == NULL)
		return (ENOMEM);
	work->idw_state = st;
	work->idw_commit_id = commit_id;
	work->idw_pipe = 0;
	work->idw_trans = 0;
	work->idw_ddi = 1;
	work->idw_pll = 1;
	work->idw_connector = (uint32_t)st->is_selected_connector;
	work->idw_plane_id = state->gds_planes[0].gdsp_plane_id;
	work->idw_head_id = state->gds_planes[0].gdsp_head_id;
	work->idw_format = state->gds_planes[0].gdsp_format;
	work->idw_bo_id = state->gds_planes[0].gdsp_bo_id;
	work->idw_bo_size = state->gds_planes[0].gdsp_bo_size;
	work->idw_bo_kvaddr = state->gds_planes[0].gdsp_bo_kvaddr;
	work->idw_width = state->gds_planes[0].gdsp_width;
	work->idw_height = state->gds_planes[0].gdsp_height;
	work->idw_stride = state->gds_planes[0].gdsp_stride;
	work->idw_offset = state->gds_planes[0].gdsp_offset;
	work->idw_flags = flags;
	work->idw_mode_id = plane->gdsp_mode_id;
	work->idw_pixel_clock_khz = mode->gdmd_pixel_clock_khz;
	work->idw_refresh_hz = mode->gdmd_refresh_hz;
	work->idw_htotal = mode->gdmd_htotal;
	work->idw_hblank = mode->gdmd_hblank;
	work->idw_hsync_start = mode->gdmd_hsync_start;
	work->idw_hsync_end = mode->gdmd_hsync_end;
	work->idw_vtotal = mode->gdmd_vtotal;
	work->idw_vblank = mode->gdmd_vblank;
	work->idw_vsync_start = mode->gdmd_vsync_start;
	work->idw_vsync_end = mode->gdmd_vsync_end;
	work->idw_sync_flags = mode->gdmd_flags;
	work->idw_surf_pages = igfx_display_mode_pages(plane->gdsp_width,
	    plane->gdsp_height, plane->gdsp_stride);
	igfx_display_build_avi(work, mode);

	return (igfx_display_submit_work(st, work));
}

static int
igfx_display_validate_v2(void *priv, const gdi_display_state_v2_t *state)
{
	igfx_state_t *st = priv;
	const gdi_display_head_v2_state_t *hs;
	const gdi_display_state_plane_v2_t *ps;
	const gdi_display_plane_v2_desc_t *pd;
	const gdi_display_head_v2_desc_t *hd;
	const gdi_display_connector_v2_desc_t *cd;
	const gdi_display_mode_v2_desc_t *mode;
	uint32_t connector;
	uint32_t format;
	uint32_t pages;
	uint64_t map_bytes;
	uint32_t i;

	if (st == NULL || state == NULL || state->gds2_head_count != 1 ||
	    state->gds2_plane_count != 1)
		return (ENOTSUP);
	hs = &state->gds2_heads[0];
	ps = &state->gds2_planes[0];
	connector = hs->gdhs2_connector_id;
	if (connector >= st->is_connector_count_v2 ||
	    hs->gdhs2_head_id >= st->is_head_count_v2 ||
	    ps->gdsp2_head_id != hs->gdhs2_head_id ||
	    ps->gdsp2_plane_id >= st->is_plane_count_v2)
		return (ENOENT);
	cd = &st->is_connectors_v2[connector];
	hd = &st->is_heads_v2[hs->gdhs2_head_id];
	pd = &st->is_planes_v2[ps->gdsp2_plane_id];
	if (cd->gdcd2_status != GDI_DISPLAY_CONNECTOR_CONNECTED)
		return (ENXIO);
	if (hd->gdhd2_connector_id != connector ||
	    st->is_connector_ddi[connector] > 1 ||
	    cd->gdcd2_type != GDI_DISPLAY_CONNECTOR_HDMI)
		return (ENOTSUP);
	if (st->is_display_orig_ptes == NULL ||
	    st->is_display_surf_pages == 0)
		return (ENOTSUP);
	if (st->is_scanout_active &&
	    st->is_active_connector != (int)connector)
		return (EBUSY);
	if (hs->gdhs2_flags != 0 ||
	    (hs->gdhs2_color_space != GDI_COLOR_SPACE_RGB &&
	    hs->gdhs2_color_space != 0) ||
	    (hs->gdhs2_colorimetry != GDI_COLORIMETRY_BT709 &&
	    hs->gdhs2_colorimetry != 0) ||
	    (hs->gdhs2_transfer != GDI_TRANSFER_SDR &&
	    hs->gdhs2_transfer != 0) ||
	    (hs->gdhs2_bpc != 0 && hs->gdhs2_bpc != 8) ||
	    hs->gdhs2_hdr.gdhm_flags != 0)
		return (ENOTSUP);
	if (ps->gdsp2_mode_id >=
	    st->is_connector_mode_counts_v2[connector])
		return (ENOSPC);
	mode = &st->is_connector_modes_v2[connector][ps->gdsp2_mode_id];
	if (mode->gdmd2_width != ps->gdsp2_src_width ||
	    mode->gdmd2_height != ps->gdsp2_src_height ||
	    mode->gdmd2_width != ps->gdsp2_dst_width ||
	    mode->gdmd2_height != ps->gdsp2_dst_height ||
	    (mode->gdmd2_flags & GDI_DISPLAY_MODE_V2_FLAG_INTERLACED) != 0)
		return (ENOSPC);
	if (ps->gdsp2_src_width != ps->gdsp2_dst_width ||
	    ps->gdsp2_src_height != ps->gdsp2_dst_height ||
	    ps->gdsp2_rotation != GDI_ROTATION_NONE)
		return (ENOTSUP);
	if ((ps->gdsp2_flags & ~GDI_DISPLAY_PLANE_FLAGS_MASK) != 0 ||
	    (ps->gdsp2_flags & (GDI_DISPLAY_PLANE_FLAG_CURSOR |
	    GDI_DISPLAY_PLANE_FLAG_OVERLAY)) != 0)
		return (ENOTSUP);
	if ((ps->gdsp2_color_space != GDI_COLOR_SPACE_RGB &&
	    ps->gdsp2_color_space != 0) ||
	    (ps->gdsp2_colorimetry != GDI_COLORIMETRY_BT709 &&
	    ps->gdsp2_colorimetry != 0) ||
	    (ps->gdsp2_transfer != GDI_TRANSFER_SDR &&
	    ps->gdsp2_transfer != 0) ||
	    (ps->gdsp2_bpc != 0 && ps->gdsp2_bpc != 8))
		return (ENOTSUP);
	if (ps->gdsp2_zorder > pd->gdpd2_max_zorder)
		return (ENOSPC);
	for (i = 0; i < pd->gdpd2_format_count; i++) {
		if (pd->gdpd2_formats[i] == ps->gdsp2_format)
			break;
	}
	if (i == pd->gdpd2_format_count ||
	    igfx_display_format_bits(ps->gdsp2_format, &format) != 0)
		return (ENOTSUP);
	if (ps->gdsp2_stride <
	    (uint64_t)ps->gdsp2_src_width * 4ULL ||
	    (ps->gdsp2_stride & 63ULL) != 0)
		return (ENOSPC);
	pages = igfx_display_mode_pages(ps->gdsp2_src_width,
	    ps->gdsp2_src_height, ps->gdsp2_stride);
	if (pages == 0 || pages > st->is_display_surf_pages)
		return (ENOSPC);
	if ((ps->gdsp2_offset & (PAGESIZE - 1)) != 0)
		return (EINVAL);
	if (ps->gdsp2_bo_kvaddr == NULL ||
	    ((uintptr_t)ps->gdsp2_bo_kvaddr & (PAGESIZE - 1)) != 0)
		return (EINVAL);
	map_bytes = (uint64_t)pages * PAGESIZE;
	if (ps->gdsp2_offset > ps->gdsp2_bo_size ||
	    map_bytes > ps->gdsp2_bo_size - ps->gdsp2_offset)
		return (ENOSPC);
	return (0);
}

static int
igfx_display_commit_v2(void *priv, uint64_t commit_id,
    const gdi_display_state_v2_t *state, uint32_t flags, uint64_t delay_ns)
{
	igfx_state_t *st = priv;
	const gdi_display_state_plane_v2_t *plane;
	const gdi_display_head_v2_state_t *head;
	const gdi_display_mode_v2_desc_t *mode;
	gdi_display_mode_desc_t legacy_mode;
	igfx_display_work_t *work;
	uint32_t connector;
	uint32_t ddi;
	int error;

	(void) delay_ns;
	if (st == NULL || state == NULL)
		return (EINVAL);
	if ((flags & GDI_DISPLAY_COMMIT_FLAG_TEST_MASK) != 0 &&
	    (flags & GDI_DISPLAY_COMMIT_FLAG_TEST_MASK) !=
	    GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL)
		return (ENOTSUP);
	error = igfx_display_validate_v2(st, state);
	if (error != 0)
		return (error);
	head = &state->gds2_heads[0];
	plane = &state->gds2_planes[0];
	connector = head->gdhs2_connector_id;
	ddi = st->is_connector_ddi[connector];
	mode = &st->is_connector_modes_v2[connector][plane->gdsp2_mode_id];
	if (st->is_display_taskq == NULL)
		return (ENXIO);
	work = kmem_zalloc(sizeof (*work), KM_NOSLEEP);
	if (work == NULL)
		return (ENOMEM);
	work->idw_state = st;
	work->idw_commit_id = commit_id;
	work->idw_pipe = 0;
	work->idw_trans = 0;
	work->idw_ddi = ddi;
	work->idw_pll = 1;
	work->idw_connector = connector;
	work->idw_plane_id = plane->gdsp2_plane_id;
	work->idw_head_id = plane->gdsp2_head_id;
	work->idw_format = plane->gdsp2_format;
	work->idw_bo_id = plane->gdsp2_bo_id;
	work->idw_bo_size = plane->gdsp2_bo_size;
	work->idw_bo_kvaddr = plane->gdsp2_bo_kvaddr;
	work->idw_width = plane->gdsp2_src_width;
	work->idw_height = plane->gdsp2_src_height;
	work->idw_stride = plane->gdsp2_stride;
	work->idw_offset = plane->gdsp2_offset;
	work->idw_flags = flags;
	work->idw_mode_id = plane->gdsp2_mode_id;
	work->idw_pixel_clock_khz = mode->gdmd2_pixel_clock_khz;
	work->idw_refresh_hz = mode->gdmd2_refresh_hz;
	work->idw_htotal = mode->gdmd2_htotal;
	work->idw_hblank = mode->gdmd2_hblank;
	work->idw_hsync_start = mode->gdmd2_hsync_start;
	work->idw_hsync_end = mode->gdmd2_hsync_end;
	work->idw_vtotal = mode->gdmd2_vtotal;
	work->idw_vblank = mode->gdmd2_vblank;
	work->idw_vsync_start = mode->gdmd2_vsync_start;
	work->idw_vsync_end = mode->gdmd2_vsync_end;
	work->idw_sync_flags = mode->gdmd2_flags &
	    (GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE |
	    GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE);
	work->idw_surf_pages = igfx_display_mode_pages(plane->gdsp2_src_width,
	    plane->gdsp2_src_height, plane->gdsp2_stride);
	(void) memset(&legacy_mode, 0, sizeof (legacy_mode));
	legacy_mode.gdmd_width = mode->gdmd2_width;
	legacy_mode.gdmd_height = mode->gdmd2_height;
	legacy_mode.gdmd_refresh_hz = mode->gdmd2_refresh_hz;
	legacy_mode.gdmd_flags = work->idw_sync_flags;
	igfx_display_build_avi(work, &legacy_mode);
	return (igfx_display_submit_work(st, work));
}

static void
igfx_display_cancel(void *priv, uint64_t commit_id)
{
	igfx_state_t *st = priv;

	if (st == NULL)
		return;
	mutex_enter(&st->is_display_lock);
	if (st->is_display_pending != NULL &&
	    st->is_display_pending->idw_commit_id == commit_id)
		st->is_display_pending->idw_canceled = B_TRUE;
	if (st->is_scanout_active && st->is_scanout_commit == commit_id)
		(void) igfx_display_disable_locked(st);
	mutex_exit(&st->is_display_lock);
}

static int
igfx_display_disable_scanout(void *priv)
{
	igfx_state_t *st = priv;
	int rc;

	if (st == NULL)
		return (EINVAL);
	mutex_enter(&st->is_display_lock);
	rc = igfx_display_disable_locked(st);
	mutex_exit(&st->is_display_lock);
	return (rc);
}

static int
igfx_display_set_power(void *priv, uint32_t on)
{
	igfx_state_t *st = priv;
	int rc = 0;

	if (st == NULL)
		return (EINVAL);
	if (!on) {
		mutex_enter(&st->is_display_lock);
		rc = igfx_display_disable_locked(st);
		mutex_exit(&st->is_display_lock);
	}
	return (rc);
}

static int
igfx_display_reset(void *priv)
{
	igfx_state_t *st = priv;
	int rc;

	if (st == NULL)
		return (EINVAL);
	mutex_enter(&st->is_display_lock);
	rc = igfx_display_disable_locked(st);
	mutex_exit(&st->is_display_lock);
	return (rc);
}

static int
igfx_display_ddi_index(uint8_t port)
{
	switch (port) {
	case 0:
	case 10:
		return (0);
	case 1:
	case 7:
		return (1);
	case 2:
	case 8:
		return (2);
	case 3:
	case 9:
		return (3);
	case 11:
		return (4);
	case 12:
		return (5);
	default:
		return (-1);
	}
}

static uint32_t
igfx_display_mode_flags(uint32_t edid_flags)
{
	uint32_t flags = 0;

	if ((edid_flags & IGFX_EDID_MODE_INTERLACED) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_INTERLACED;
	if ((edid_flags & IGFX_EDID_MODE_HSYNC_POSITIVE) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE;
	if ((edid_flags & IGFX_EDID_MODE_VSYNC_POSITIVE) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE;
	if ((edid_flags & IGFX_EDID_MODE_PREFERRED) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_PREFERRED;
	return (flags);
}

static void
igfx_display_store_edid_modes(igfx_state_t *st, uint32_t connector_id,
    const uint8_t *edid, uint32_t edid_len)
{
	igfx_edid_info_t info;
	uint32_t i;

	st->is_connector_mode_counts[connector_id] = 0;
	if (connector_id < GDI_DISPLAY_V2_MAX_CONNECTORS)
		st->is_connector_mode_counts_v2[connector_id] = 0;
	if (igfx_edid_parse(edid, edid_len, &info) != 0)
		return;
	for (i = 0; i < info.iei_mode_count &&
	    i < GDI_DISPLAY_MAX_MODES; i++) {
		const igfx_edid_mode_t *em = &info.iei_modes[i];
		gdi_display_mode_desc_t *dm =
		    &st->is_connector_modes[connector_id]
		    [st->is_connector_mode_counts[connector_id]];
		gdi_display_mode_v2_desc_t *dm2;
		uint32_t mi = st->is_connector_mode_counts[connector_id];

		dm->gdmd_id = mi;
		dm->gdmd_connector_id = connector_id;
		dm->gdmd_flags = igfx_display_mode_flags(em->iem_flags);
		dm->gdmd_width = em->iem_width;
		dm->gdmd_height = em->iem_height;
		dm->gdmd_refresh_hz = em->iem_refresh_hz;
		dm->gdmd_pixel_clock_khz = em->iem_pixel_clock_khz;
		dm->gdmd_htotal = em->iem_htotal;
		dm->gdmd_hblank = em->iem_hblank;
		dm->gdmd_hsync_start = em->iem_hsync_start;
		dm->gdmd_hsync_end = em->iem_hsync_end;
		dm->gdmd_vtotal = em->iem_vtotal;
		dm->gdmd_vblank = em->iem_vblank;
		dm->gdmd_vsync_start = em->iem_vsync_start;
		dm->gdmd_vsync_end = em->iem_vsync_end;
		dm->gdmd_reserved0 = 0;
		dm->gdmd_reserved1 = 0;
		if (connector_id < GDI_DISPLAY_V2_MAX_CONNECTORS &&
		    mi < GDI_DISPLAY_V2_MAX_MODES) {
			dm2 = &st->is_connector_modes_v2[connector_id][mi];
			(void) memset(dm2, 0, sizeof (*dm2));
			dm2->gdmd2_id = mi;
			dm2->gdmd2_connector_id = connector_id;
			dm2->gdmd2_flags = dm->gdmd_flags;
			dm2->gdmd2_width = dm->gdmd_width;
			dm2->gdmd2_height = dm->gdmd_height;
			dm2->gdmd2_refresh_hz = dm->gdmd_refresh_hz;
			dm2->gdmd2_pixel_clock_khz =
			    dm->gdmd_pixel_clock_khz;
			dm2->gdmd2_htotal = dm->gdmd_htotal;
			dm2->gdmd2_hblank = dm->gdmd_hblank;
			dm2->gdmd2_hsync_start = dm->gdmd_hsync_start;
			dm2->gdmd2_hsync_end = dm->gdmd_hsync_end;
			dm2->gdmd2_vtotal = dm->gdmd_vtotal;
			dm2->gdmd2_vblank = dm->gdmd_vblank;
			dm2->gdmd2_vsync_start = dm->gdmd_vsync_start;
			dm2->gdmd2_vsync_end = dm->gdmd_vsync_end;
			dm2->gdmd2_bpc = 8;
			dm2->gdmd2_color_space = GDI_COLOR_SPACE_RGB;
			dm2->gdmd2_colorimetry = GDI_COLORIMETRY_BT709;
			st->is_connector_mode_counts_v2[connector_id]++;
		}
		st->is_connector_mode_counts[connector_id]++;
	}
}

static void
igfx_display_store_edid_audio(igfx_state_t *st, uint32_t connector_id,
    const uint8_t *edid, uint32_t edid_len)
{
	igfx_edid_audio_t audio;
	gdi_display_audio_desc_t *desc =
	    &st->is_connector_audio[connector_id];

	(void) memset(desc, 0, sizeof (*desc));
	if (igfx_edid_parse_audio(edid, edid_len, &audio) != 0 ||
	    !audio.iea_present)
		return;
	desc->gdad_flags = GDI_DISPLAY_AUDIO_FLAG_PRESENT;
	if (audio.iea_eld_valid) {
		desc->gdad_flags |= GDI_DISPLAY_AUDIO_FLAG_ELD_VALID;
		desc->gdad_eld_size = audio.iea_eld_size;
		desc->gdad_sad_count = audio.iea_sad_count;
		desc->gdad_speaker_mask = audio.iea_speaker_mask;
		desc->gdad_max_channels = audio.iea_max_channels;
		desc->gdad_sample_rates = audio.iea_sample_rates;
		desc->gdad_formats = audio.iea_formats;
		(void) memcpy(desc->gdad_eld, audio.iea_eld,
		    audio.iea_eld_size);
	}
}

static int
igfx_display_setup(igfx_state_t *st, const igfx_vbt_info_t *vbt)
{
	uint32_t i;
	uint32_t count = 0;
	uint32_t skipped = 0;

	st->is_selected_connector = -1;
	st->is_selected_ddi = -1;
	st->is_display_path_ready = B_FALSE;
	(void) memset(st->is_connectors, 0, sizeof (st->is_connectors));
	(void) memset(st->is_heads, 0, sizeof (st->is_heads));
	(void) memset(st->is_planes, 0, sizeof (st->is_planes));
	(void) memset(st->is_connector_modes, 0,
	    sizeof (st->is_connector_modes));
	(void) memset(st->is_connector_mode_counts, 0,
	    sizeof (st->is_connector_mode_counts));
	(void) memset(st->is_connector_ddc, 0,
	    sizeof (st->is_connector_ddc));
	(void) memset(st->is_connector_audio, 0,
	    sizeof (st->is_connector_audio));
	(void) memset(st->is_connector_ddi, 0,
	    sizeof (st->is_connector_ddi));
	(void) memset(st->is_connectors_v2, 0,
	    sizeof (st->is_connectors_v2));
	(void) memset(st->is_encoders_v2, 0,
	    sizeof (st->is_encoders_v2));
	(void) memset(st->is_heads_v2, 0, sizeof (st->is_heads_v2));
	(void) memset(st->is_planes_v2, 0, sizeof (st->is_planes_v2));
	(void) memset(st->is_connector_modes_v2, 0,
	    sizeof (st->is_connector_modes_v2));
	(void) memset(st->is_connector_mode_counts_v2, 0,
	    sizeof (st->is_connector_mode_counts_v2));
	if (vbt == NULL || !vbt->ivi_found || !vbt->ivi_bdb_found)
		return (-1);
	for (i = 0; i < vbt->ivi_child_count; i++) {
		const igfx_vbt_child_t *child = &vbt->ivi_children[i];
		gdi_display_connector_desc_t *conn;
		gdi_display_head_desc_t *head;
		gdi_display_plane_desc_t *plane;
		uint8_t edid[IGFX_EDID_READ_SIZE];
		uint32_t edid_len = 0;
		uint32_t ddi_buf;
		uint32_t ddi_tp;
		uint32_t type;
		uint32_t mode_i;
		int ddi;
		int edid_rc;

		if (child->ivc_handle == 0 && child->ivc_device_type == 0)
			continue;
		type = igfx_display_connector_type(child);
		if (type == 0)
			continue;
		if (count >= GDI_DISPLAY_MAX_CONNECTORS) {
			skipped++;
			continue;
		}
		conn = &st->is_connectors[count];
		st->is_connector_ddc[count] = child->ivc_ddc_pin;
		conn->gdcd_id = count;
		conn->gdcd_type = type;
		conn->gdcd_status = GDI_DISPLAY_CONNECTOR_UNKNOWN;
		conn->gdcd_reserved = 0;
		(void) snprintf(conn->gdcd_name, sizeof (conn->gdcd_name),
		    "igfx-%s", igfx_vbt_port_name(child->ivc_dvo_port));
		(void) memset(edid, 0, sizeof (edid));
		edid_rc = igfx_gmbus_read_edid(st, child->ivc_ddc_pin,
		    edid, &edid_len);
		if (edid_rc == 0 && igfx_edid_valid(edid)) {
			conn->gdcd_status = GDI_DISPLAY_CONNECTOR_CONNECTED;
			igfx_display_store_edid_modes(st, count, edid,
			    edid_len);
			igfx_display_store_edid_audio(st, count, edid,
			    edid_len);
			cmn_err(CE_NOTE,
			    "igfx: connector %s port=%s ddc=%u edid=present "
			    "modes=%u audio=%s sads=%u eld=%u",
			    conn->gdcd_name,
			    igfx_vbt_port_name(child->ivc_dvo_port),
			    child->ivc_ddc_pin,
			    st->is_connector_mode_counts[count],
			    (st->is_connector_audio[count].gdad_flags &
			    GDI_DISPLAY_AUDIO_FLAG_PRESENT) != 0 ?
			    "present" : "absent",
			    st->is_connector_audio[count].gdad_sad_count,
			    st->is_connector_audio[count].gdad_eld_size);
			for (mode_i = 0; mode_i <
			    st->is_connector_mode_counts[count]; mode_i++) {
				const gdi_display_mode_desc_t *dm =
				    &st->is_connector_modes[count][mode_i];

				cmn_err(CE_NOTE,
				    "igfx: connector %s mode %u: %ux%u@%u "
				    "clock=%ukHz htotal=%u vtotal=%u "
				    "flags=0x%x", conn->gdcd_name, dm->gdmd_id,
				    dm->gdmd_width, dm->gdmd_height,
				    dm->gdmd_refresh_hz,
				    dm->gdmd_pixel_clock_khz, dm->gdmd_htotal,
				    dm->gdmd_vtotal, dm->gdmd_flags);
			}
		} else {
			cmn_err(CE_NOTE,
			    "igfx: connector %s port=%s ddc=%u edid=absent "
			    "reason=%s", conn->gdcd_name,
			    igfx_vbt_port_name(child->ivc_dvo_port),
			    child->ivc_ddc_pin,
			    edid_rc == 0 ? "invalid" :
			    igfx_gmbus_reason(edid_rc));
		}
		ddi = igfx_display_ddi_index(child->ivc_dvo_port);
		if (ddi >= 0) {
			ddi_buf = igfx_mmio_read32(st,
			    IGFX_DDI_BUF_CTL(ddi));
			ddi_tp = igfx_mmio_read32(st,
			    IGFX_DP_TP_CTL(ddi));
			cmn_err(CE_NOTE,
			    "igfx: connector %s ddi=%c buf=0x%x tp=0x%x",
			    conn->gdcd_name, 'A' + ddi, ddi_buf, ddi_tp);
			if (conn->gdcd_status ==
			    GDI_DISPLAY_CONNECTOR_CONNECTED &&
			    st->is_selected_connector < 0) {
				st->is_selected_connector = (int)count;
				st->is_selected_ddi = ddi;
				cmn_err(CE_NOTE,
				    "igfx: selected display connector %s "
				    "ddi=%c trans_a=0x%x trans_b=0x%x",
				    conn->gdcd_name, 'A' + ddi,
				    igfx_mmio_read32(st,
				    IGFX_TRANS_DDI_FUNC_CTL_A),
				    igfx_mmio_read32(st,
				    IGFX_TRANS_DDI_FUNC_CTL_B));
			}
		}
		st->is_connector_ddi[count] = ddi >= 0 ? (uint32_t)ddi :
		    0xffU;
		{
			gdi_display_connector_v2_desc_t *c2 =
			    &st->is_connectors_v2[count];
			gdi_display_encoder_v2_desc_t *e2 =
			    &st->is_encoders_v2[count];
			gdi_display_head_v2_desc_t *h2 =
			    &st->is_heads_v2[count];
			gdi_display_plane_v2_desc_t *p2 =
			    &st->is_planes_v2[count];
			static const uint32_t igfx_v2_formats[] = {
				GDI_FORMAT_XRGB8888, GDI_FORMAT_ARGB8888,
				GDI_FORMAT_XBGR8888, GDI_FORMAT_XRGB2101010,
				GDI_FORMAT_ARGB2101010
			};
			uint32_t fi;

			(void) memset(c2, 0, sizeof (*c2));
			(void) memset(e2, 0, sizeof (*e2));
			(void) memset(h2, 0, sizeof (*h2));
			(void) memset(p2, 0, sizeof (*p2));
			c2->gdcd2_id = count;
			c2->gdcd2_type = type;
			c2->gdcd2_status = conn->gdcd_status;
			c2->gdcd2_capabilities = GDI_CONNECTOR_CAP_HOTPLUG;
			if (type == GDI_DISPLAY_CONNECTOR_HDMI)
				c2->gdcd2_capabilities |=
				    GDI_CONNECTOR_CAP_AUDIO;
			else if (type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT)
				c2->gdcd2_capabilities |=
				    GDI_CONNECTOR_CAP_AUDIO |
				    GDI_CONNECTOR_CAP_DP;
			(void) strlcpy(c2->gdcd2_name, conn->gdcd_name,
			    sizeof (c2->gdcd2_name));
			e2->gdde2_id = count;
			e2->gdde2_connector_id = count;
			e2->gdde2_capabilities = c2->gdcd2_capabilities;
			switch (type) {
			case GDI_DISPLAY_CONNECTOR_HDMI:
				e2->gdde2_type = GDI_ENCODER_TYPE_HDMI;
				break;
			case GDI_DISPLAY_CONNECTOR_DISPLAYPORT:
				e2->gdde2_type = GDI_ENCODER_TYPE_DP;
				break;
			case GDI_DISPLAY_CONNECTOR_VGA:
				e2->gdde2_type = GDI_ENCODER_TYPE_VGA;
				break;
			default:
				e2->gdde2_type = GDI_ENCODER_TYPE_VIRTUAL;
				break;
			}
			h2->gdhd2_id = count;
			h2->gdhd2_connector_id = count;
			h2->gdhd2_encoder_id = count;
			h2->gdhd2_capabilities = 0;
			h2->gdhd2_max_width = 4096;
			h2->gdhd2_max_height = 2160;
			h2->gdhd2_max_pixel_clock_khz = 600000;
			h2->gdhd2_max_planes = 1;
			p2->gdpd2_id = count;
			p2->gdpd2_head_id = count;
			p2->gdpd2_head_mask = 1U << count;
			p2->gdpd2_flags = GDI_DISPLAY_PLANE_FLAG_PRIMARY;
			p2->gdpd2_capabilities = GDI_PLANE_CAP_PRIMARY;
			p2->gdpd2_format_count =
			    sizeof (igfx_v2_formats) /
			    sizeof (igfx_v2_formats[0]);
			for (fi = 0; fi < p2->gdpd2_format_count; fi++)
				p2->gdpd2_formats[fi] = igfx_v2_formats[fi];
			p2->gdpd2_max_width = 4096;
			p2->gdpd2_max_height = 2160;
			p2->gdpd2_stride_align = 64;
			p2->gdpd2_scale_max_num = 1;
			p2->gdpd2_scale_max_den = 1;
			p2->gdpd2_rotation_mask = 1U;
			p2->gdpd2_max_zorder = 1;
		}
		head = &st->is_heads[count];
		head->gdhd_id = count;
		head->gdhd_connector_id = count;
		head->gdhd_max_width = 4096;
		head->gdhd_max_height = 2160;
		head->gdhd_capabilities = 0;
		plane = &st->is_planes[count];
		plane->gdpd_id = count;
		plane->gdpd_head_id = count;
		plane->gdpd_formats = GDI_FORMAT_XRGB8888 |
		    GDI_FORMAT_ARGB8888 | GDI_FORMAT_XBGR8888;
		plane->gdpd_max_width = 4096;
		plane->gdpd_max_height = 2160;
		plane->gdpd_stride_align = 64;
		count++;
	}
	{
		uint32_t pipeconf;
		uint32_t pipesrc;
		uint32_t htotal;
		uint32_t hblank;
		uint32_t hsync;
		uint32_t vtotal;
		uint32_t vblank;
		uint32_t vsync;
		uint32_t trans_a;
		uint32_t ddi_buf;
		uint32_t port_clk;
		uint32_t trans_clk;
		uint32_t lcpll;
		uint32_t gamma_mode;
		uint32_t dspcntr;
		uint32_t dspstride;
		uint32_t dsp_size;
		uint32_t dsp_pos;
		uint32_t dsp_offset;
		uint32_t dsp_addr;
		uint32_t dspsurf;
		uint32_t surf_pages;
		uint32_t total_pages;
		uint32_t base_page;
		uint32_t width;
		uint32_t height;
		uint64_t *orig_ptes;
		uint32_t i;

		pipeconf = igfx_mmio_read32(st, IGFX_PIPE_A_PIPECONF);
		pipesrc = igfx_mmio_read32(st, IGFX_PIPE_A_PIPESRC);
		htotal = igfx_mmio_read32(st, IGFX_PIPE_A_HTOTAL);
		hblank = igfx_mmio_read32(st, IGFX_PIPE_A_HBLANK);
		hsync = igfx_mmio_read32(st, IGFX_PIPE_A_HSYNC);
		vtotal = igfx_mmio_read32(st, IGFX_PIPE_A_VTOTAL);
		vblank = igfx_mmio_read32(st, IGFX_PIPE_A_VBLANK);
		vsync = igfx_mmio_read32(st, IGFX_PIPE_A_VSYNC);
		trans_a = igfx_mmio_read32(st,
		    IGFX_TRANS_DDI_FUNC_CTL_A);
		ddi_buf = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(1));
		port_clk = igfx_mmio_read32(st, IGFX_PORT_CLK_SEL_B);
		trans_clk = igfx_mmio_read32(st, IGFX_TRANS_CLK_SEL_A);
		lcpll = igfx_mmio_read32(st, IGFX_LCPLL_CTL);
		gamma_mode = igfx_mmio_read32(st, IGFX_GAMMA_MODE_A);
		dspcntr = igfx_mmio_read32(st, IGFX_DSPCNTR_A);
		dspstride = igfx_mmio_read32(st, IGFX_DSPSTRIDE_A);
		dsp_size = igfx_mmio_read32(st, IGFX_DSPSIZE_A);
		dsp_pos = igfx_mmio_read32(st, IGFX_DSPPOS_A);
		dsp_offset = igfx_mmio_read32(st, IGFX_DSPOFFSET_A);
		dsp_addr = igfx_mmio_read32(st, IGFX_DSPADDR_A);
		dspsurf = igfx_mmio_read32(st, IGFX_DSPSURF_A);
		width = ((pipesrc >> 16) & 0xffffU) + 1U;
		height = (pipesrc & 0xffffU) + 1U;
		if (pipesrc == 0 || pipesrc == 0xffffffffU) {
			width = 0;
			height = 0;
		}
		st->is_display_width = width;
		st->is_display_height = height;
		st->is_display_htotal = htotal;
		st->is_display_hblank = hblank;
		st->is_display_hsync = hsync;
		st->is_display_vtotal = vtotal;
		st->is_display_vblank = vblank;
		st->is_display_vsync = vsync;
		st->is_display_pipesrc = pipesrc;
		st->is_display_pipeconf = pipeconf;
		st->is_display_dspcntr = dspcntr;
		st->is_display_ddi_buf = ddi_buf;
		st->is_display_port_clk_sel = port_clk;
		st->is_display_gamma_mode = gamma_mode;
		st->is_display_trans_clk_sel = trans_clk;
		st->is_display_trans_ddi = trans_a;
		st->is_display_dsp_stride = dspstride;
		st->is_display_dsp_size = dsp_size;
		st->is_display_dsp_pos = dsp_pos;
		st->is_display_dsp_offset = dsp_offset;
		st->is_display_dsp_addr = dsp_addr;
		st->is_display_dpll_ctrl1 = igfx_mmio_read32(st,
		    IGFX_DPLL_CTRL1);
		st->is_display_dpll_ctrl2 = igfx_mmio_read32(st,
		    IGFX_DPLL_CTRL2);
		st->is_display_lcpll2 = igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
		st->is_display_dpll1_cfgcr1 = igfx_mmio_read32(st,
		    IGFX_DPLL1_CFGCR1);
		st->is_display_dpll1_cfgcr2 = igfx_mmio_read32(st,
		    IGFX_DPLL1_CFGCR2);
		st->is_display_chicken_trans = igfx_mmio_read32(st,
		    IGFX_CHICKEN_TRANS_A);
		st->is_display_ddi_trans_lo = igfx_mmio_read32(st,
		    IGFX_DDI_BUF_TRANS_LO(1, 9));
		st->is_display_ddi_trans_hi = igfx_mmio_read32(st,
		    IGFX_DDI_BUF_TRANS_HI(1, 9));
		st->is_display_balance_leg = igfx_mmio_read32(st,
		    IGFX_DISPIO_CR_TX_BMU_CR0);
		st->is_display_dip_ctl = igfx_mmio_read32(st,
		    IGFX_HSW_VIDEO_DIP_CTL_A);
		for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
			st->is_display_dip_avi[i] = igfx_mmio_read32(st,
			    IGFX_HSW_VIDEO_DIP_AVI_DATA_A + i * 4U);
		}
		st->is_display_dip_gcp = igfx_mmio_read32(st,
		    IGFX_HSW_VIDEO_DIP_GCP_A);
		if (st->is_bringup_audio) {
			st->is_display_aud_cfg = igfx_mmio_read32(st,
			    IGFX_HSW_AUD_CFG_A);
			st->is_display_aud_m_cts = igfx_mmio_read32(st,
			    IGFX_HSW_AUD_M_CTS_ENABLE_A);
			st->is_display_aud_pin_eld = igfx_mmio_read32(st,
			    IGFX_HSW_AUD_PIN_ELD_CP_VLD);
			cmn_err(CE_NOTE,
			    "igfx: display audio regs cfg=0x%x mcts=0x%x "
			    "pin=0x%x", st->is_display_aud_cfg,
			    st->is_display_aud_m_cts,
			    st->is_display_aud_pin_eld);
		}
		cmn_err(CE_NOTE,
		    "igfx: display clocks ctrl1=0x%x ctrl2=0x%x lcpll2=0x%x "
		    "cfgcr=0x%x/0x%x chicken=0x%x dip=0x%x trans=0x%x/0x%x "
		    "balance=0x%x", st->is_display_dpll_ctrl1,
		    st->is_display_dpll_ctrl2, st->is_display_lcpll2,
		    st->is_display_dpll1_cfgcr1, st->is_display_dpll1_cfgcr2,
		    st->is_display_chicken_trans, st->is_display_dip_ctl,
		    st->is_display_ddi_trans_lo, st->is_display_ddi_trans_hi,
		    st->is_display_balance_leg);
		cmn_err(CE_NOTE,
		    "igfx: display pipe A pipeconf=0x%x pipesrc=0x%x "
		    "htotal=0x%x hblank=0x%x hsync=0x%x vtotal=0x%x "
		    "vblank=0x%x vsync=0x%x port_clk=0x%x trans_clk=0x%x "
		    "lcpll=0x%x dspcntr=0x%x dspstride=0x%x dspsize=0x%x "
		    "dsppos=0x%x dspoffset=0x%x dspaddr=0x%x dspsurf=0x%x "
		    "gamma=0x%x trans_ddi=0x%x ddi_buf=0x%x",
		    pipeconf, pipesrc, htotal, hblank, hsync, vtotal,
		    vblank, vsync, port_clk, trans_clk, lcpll, dspcntr,
		    dspstride, dsp_size, dsp_pos, dsp_offset, dsp_addr,
		    dspsurf, gamma_mode, trans_a, ddi_buf);
		surf_pages = 0;
		total_pages = igfx_ggtt_total_pages(st);
		if (height > 0 && dspstride != 0 &&
		    dspstride <= 0xffffffffU / 64U) {
			uint32_t stride_bytes = dspstride <<
			    IGFX_DSPSTRIDE_SHIFT;

			if ((stride_bytes & 63U) == 0 &&
			    stride_bytes <= 0xffffffffU / height) {
				surf_pages = (uint32_t)(((uint64_t)
				    stride_bytes * height + PAGESIZE - 1) /
				    PAGESIZE);
			}
		}
		/*
		 * A disabled firmware plane may leave DSPSTRIDE at a stale or
		 * reset default value.  Derive the minimum aligned stride from
		 * PIPESRC so the existing firmware GGTT surface range can still
		 * be captured for restricted scanout takeover.
		 */
		if ((dspcntr & IGFX_DSPCNTR_ENABLE) == 0 && width > 0 &&
		    width <= 4096 && height > 0 && height <= 2160 &&
		    width <= 0xffffffffU / 4U) {
			uint32_t min_stride = (width * 4U + 63U) & ~63U;

			if (min_stride != 0 &&
			    min_stride <= 0xffffffffU / height) {
				uint32_t min_pages = (uint32_t)(((uint64_t)
				    min_stride * height + PAGESIZE - 1) /
				    PAGESIZE);

				if (surf_pages == 0 ||
				    surf_pages > IGFX_DISPLAY_MAX_PAGES) {
					surf_pages = min_pages;
					dspstride = min_stride >>
					    IGFX_DSPSTRIDE_SHIFT;
					cmn_err(CE_NOTE,
					    "igfx: display plane disabled; "
					    "using minimum stride=0x%x",
					    min_stride);
				}
			}
		}
		orig_ptes = NULL;
		if (st->is_selected_connector >= 0 &&
		    st->is_selected_ddi == 1 &&
		    (pipeconf & IGFX_PIPECONF_ENABLE) != 0 &&
		    (trans_a & IGFX_TRANS_DDI_FUNC_ENABLE) != 0 &&
		    (trans_a & IGFX_TRANS_DDI_PORT_MASK) ==
		    IGFX_TRANS_DDI_SELECT_PORT(1) &&
		    ((trans_a & IGFX_TRANS_DDI_MODE_SELECT_MASK) ==
		    IGFX_TRANS_DDI_MODE_SELECT_HDMI ||
		    (trans_a & IGFX_TRANS_DDI_MODE_SELECT_MASK) ==
		    IGFX_TRANS_DDI_MODE_SELECT_DVI) &&
		    (ddi_buf & IGFX_DDI_BUF_CTL_ENABLE) != 0 &&
		    ddi_buf != 0xffffffffU && width >= 1 && width <= 4096 &&
		    height >= 1 && height <= 2160 && htotal != 0 &&
		    vtotal != 0 &&
		    (port_clk & IGFX_PORT_CLK_SEL_MASK) !=
		    IGFX_PORT_CLK_SEL_NONE &&
		    dspsurf != 0xffffffffU &&
		    (dspsurf & (PAGESIZE - 1)) == 0 &&
		    surf_pages > 0 && surf_pages <= IGFX_DISPLAY_MAX_PAGES &&
		    total_pages > surf_pages) {
			base_page = dspsurf / PAGESIZE;
			if (base_page <= total_pages - surf_pages) {
				orig_ptes = kmem_alloc(surf_pages *
				    sizeof (uint64_t), KM_SLEEP);
				if (orig_ptes != NULL) {
					for (i = 0; i < surf_pages; i++) {
						uint32_t off =
						    IGFX_GGTT_PTE_OFFSET +
						    (base_page + i) *
						    (uint32_t)sizeof (uint64_t);

						orig_ptes[i] =
						    igfx_ggtt_read64(st, off);
					}
					st->is_display_orig_ptes = orig_ptes;
					st->is_display_stride =
					    dspstride <<
					    IGFX_DSPSTRIDE_SHIFT;
					st->is_display_surf = dspsurf;
					st->is_display_surf_pages = surf_pages;
					st->is_display_path_ready = B_TRUE;
				}
			}
		}
		if (st->is_display_path_ready) {
			cmn_err(CE_NOTE,
			    "igfx: display path HDMIB/DDI B/transcoder A "
			    "ready mode=%ux%u stride=0x%x surf=0x%x "
			    "pages=%u trans_ddi=0x%x ddi_buf=0x%x",
			    width, height, st->is_display_stride,
			    st->is_display_surf, st->is_display_surf_pages,
			    trans_a, ddi_buf);
		} else {
			cmn_err(CE_WARN,
			    "igfx: display path HDMIB/DDI B/transcoder A "
			    "not ready; scanout commits disabled");
		}
	}
	if (skipped != 0) {
		cmn_err(CE_WARN,
		    "igfx: display topology truncated: %u VBT connector(s) "
		    "skipped", skipped);
	}
	if (count == 0)
		return (-1);
	st->is_connector_count = count;
	st->is_head_count = count;
	st->is_plane_count = count;
	st->is_connector_count_v2 = count;
	st->is_head_count_v2 = count;
	st->is_plane_count_v2 = count;
	st->is_active_pipe = 0;
	st->is_active_trans = 0;
	st->is_active_ddi = 1;
	st->is_active_pll = 1;
	st->is_active_connector = -1;
	(void) memset(&st->is_display_ops, 0, sizeof (st->is_display_ops));
	st->is_display_ops.gdo_size = sizeof (gdi_display_ops_t);
	st->is_display_ops.gdo_version = GDI_DISPLAY_OPS_VERSION;
	st->is_display_ops.gdo_validate = igfx_display_validate;
	st->is_display_ops.gdo_commit = igfx_display_commit;
	st->is_display_ops.gdo_cancel = igfx_display_cancel;
	st->is_display_ops.gdo_disable_scanout = igfx_display_disable_scanout;
	st->is_display_ops.gdo_set_power = igfx_display_set_power;
	st->is_display_ops.gdo_reset = igfx_display_reset;
	st->is_display_ops.gdo_get_modes = igfx_display_get_modes;
	st->is_display_ops.gdo_get_modes_v2 = igfx_display_get_modes_v2;
	st->is_display_ops.gdo_validate_v2 = igfx_display_validate_v2;
	st->is_display_ops.gdo_commit_v2 = igfx_display_commit_v2;
	st->is_display_ops.gdo_get_audio = igfx_display_get_audio;
	if (st->is_bringup_audio) {
		st->is_display_ops.gdo_audio_enable =
		    igfx_display_audio_enable;
		st->is_display_ops.gdo_audio_disable =
		    igfx_display_audio_disable;
	}
	(void) memset(&st->is_display_provider, 0,
	    sizeof (st->is_display_provider));
	st->is_display_provider.gdp_size = sizeof (gdi_display_provider_t);
	st->is_display_provider.gdp_version = GDI_DISPLAY_PROVIDER_VERSION;
	st->is_display_provider.gdp_name = st->is_name;
	st->is_display_provider.gdp_capabilities = GDI_CAP_DISPLAY;
	st->is_display_provider.gdp_connectors = st->is_connectors;
	st->is_display_provider.gdp_connector_count = count;
	st->is_display_provider.gdp_heads = st->is_heads;
	st->is_display_provider.gdp_head_count = count;
	st->is_display_provider.gdp_planes = st->is_planes;
	st->is_display_provider.gdp_plane_count = count;
	st->is_display_provider.gdp_ops = &st->is_display_ops;
	st->is_display_provider.gdp_priv = st;
	st->is_display_provider.gdp_connectors_v2 = st->is_connectors_v2;
	st->is_display_provider.gdp_connector_count_v2 = count;
	st->is_display_provider.gdp_encoders_v2 = st->is_encoders_v2;
	st->is_display_provider.gdp_encoder_count_v2 = count;
	st->is_display_provider.gdp_heads_v2 = st->is_heads_v2;
	st->is_display_provider.gdp_head_count_v2 = count;
	st->is_display_provider.gdp_planes_v2 = st->is_planes_v2;
	st->is_display_provider.gdp_plane_count_v2 = count;
	st->is_display_provider.gdp_display_flags =
	    GDI_DISPLAY_CAP_HOTPLUG;
	return (0);
}

static int
igfx_display_register(igfx_state_t *st)
{
	if (gdi_display_provider_register(&st->is_display_provider) != 0)
		return (-1);
	st->is_display_registered = B_TRUE;
	return (0);
}

static void
igfx_display_hotplug_poll(igfx_state_t *st)
{
	uint8_t edid[IGFX_EDID_READ_SIZE];
	uint32_t edid_len = 0;
	uint32_t selected;
	uint32_t ddc;
	uint32_t old_status;
	uint32_t new_status;
	int rc;

	mutex_enter(&st->is_display_lock);
	if (!st->is_display_registered || st->is_selected_connector < 0 ||
	    st->is_selected_connector >= (int)st->is_connector_count) {
		mutex_exit(&st->is_display_lock);
		return;
	}
	selected = (uint32_t)st->is_selected_connector;
	if (selected >= GDI_DISPLAY_MAX_CONNECTORS) {
		mutex_exit(&st->is_display_lock);
		return;
	}
	ddc = st->is_connector_ddc[selected];
	mutex_exit(&st->is_display_lock);

	(void) memset(edid, 0, sizeof (edid));
	rc = igfx_gmbus_read_edid(st, ddc, edid, &edid_len);
	new_status = (rc == 0 && igfx_edid_valid(edid)) ?
	    GDI_DISPLAY_CONNECTOR_CONNECTED :
	    GDI_DISPLAY_CONNECTOR_DISCONNECTED;

	mutex_enter(&st->is_display_lock);
	if (!st->is_display_registered || st->is_selected_connector < 0 ||
	    (uint32_t)st->is_selected_connector != selected ||
	    selected >= GDI_DISPLAY_MAX_CONNECTORS) {
		mutex_exit(&st->is_display_lock);
		return;
	}
	old_status = st->is_connectors[selected].gdcd_status;
	if (old_status == new_status && !st->is_hotplug_retry) {
		mutex_exit(&st->is_display_lock);
		return;
	}
	if (old_status != new_status) {
		st->is_hotplug_retry = B_FALSE;
		st->is_connectors[selected].gdcd_status = new_status;
		if (selected < GDI_DISPLAY_V2_MAX_CONNECTORS)
			st->is_connectors_v2[selected].gdcd2_status =
			    new_status;
		if (new_status == GDI_DISPLAY_CONNECTOR_CONNECTED) {
			igfx_display_store_edid_modes(st, selected, edid,
			    edid_len);
			igfx_display_store_edid_audio(st, selected, edid,
			    edid_len);
			cmn_err(CE_NOTE,
			    "igfx: connector %s hotplug connected modes=%u "
			    "audio=%s sads=%u eld=%u",
			    st->is_connectors[selected].gdcd_name,
			    st->is_connector_mode_counts[selected],
			    (st->is_connector_audio[selected].gdad_flags &
			    GDI_DISPLAY_AUDIO_FLAG_PRESENT) != 0 ?
			    "present" : "absent",
			    st->is_connector_audio[selected].gdad_sad_count,
			    st->is_connector_audio[selected].gdad_eld_size);
		} else {
			st->is_connector_mode_counts[selected] = 0;
			if (selected < GDI_DISPLAY_V2_MAX_CONNECTORS)
				st->is_connector_mode_counts_v2[selected] = 0;
			(void) memset(&st->is_connector_audio[selected], 0,
			    sizeof (st->is_connector_audio[selected]));
			cmn_err(CE_NOTE,
			    "igfx: connector %s hotplug disconnected "
			    "reason=%s",
			    st->is_connectors[selected].gdcd_name,
			    rc == 0 ? "invalid" : igfx_gmbus_reason(rc));
		}
	}
	mutex_exit(&st->is_display_lock);
	rc = gdi_display_provider_connector_changed(
	    &st->is_display_provider, selected, new_status);
	mutex_enter(&st->is_display_lock);
	if (st->is_display_registered && st->is_selected_connector >= 0 &&
	    (uint32_t)st->is_selected_connector == selected) {
		st->is_hotplug_retry = (rc != 0);
		if (rc != 0) {
			cmn_err(CE_WARN,
			    "igfx: connector %s hotplug notify failed "
			    "status=%u rc=%d",
			    st->is_connectors[selected].gdcd_name,
			    new_status, rc);
		}
	}
	mutex_exit(&st->is_display_lock);
}

static void
igfx_display_hotplug_worker(void *arg)
{
	igfx_state_t *st = arg;

	for (;;) {
		mutex_enter(&st->is_display_lock);
		if (st->is_hotplug_stop) {
			mutex_exit(&st->is_display_lock);
			break;
		}
		(void) cv_reltimedwait(&st->is_hotplug_cv,
		    &st->is_display_lock,
		    drv_usectohz(IGFX_HOTPLUG_POLL_USECS), TR_CLOCK_TICK);
		if (st->is_hotplug_stop) {
			mutex_exit(&st->is_display_lock);
			break;
		}
		mutex_exit(&st->is_display_lock);
		igfx_display_hotplug_poll(st);
	}
}

static void
igfx_init_provider(igfx_state_t *st, int instance)
{
	(void) snprintf(st->is_name, sizeof (st->is_name), "igfx%u",
	    instance);
	(void) snprintf(st->is_mem_name, sizeof (st->is_mem_name),
	    "%s-mem", st->is_name);
	(void) snprintf(st->is_display_mem_name,
	    sizeof (st->is_display_mem_name), "%s-display-mem",
	    st->is_name);

	(void) memset(&st->is_engine, 0, sizeof (st->is_engine));
	st->is_engine.ged_size = sizeof (gdi_engine_desc_t);
	st->is_engine.ged_version = GDI_ENGINE_DESC_VERSION;
	st->is_engine.ged_id = 0;
	st->is_engine.ged_capabilities = GDI_ENGINE_CAP_SOFTWARE_SCHED;
	st->is_engine.ged_priorities = 1;
	st->is_engine.ged_max_queue_depth = 16;
	st->is_engine.ged_max_active = 1;
	(void) strlcpy(st->is_engine.ged_name, "igfx-bcs0",
	    sizeof (st->is_engine.ged_name));

	(void) memset(&st->is_accel_ops, 0, sizeof (st->is_accel_ops));
	st->is_accel_ops.gao_size = sizeof (gdi_accel_ops_t);
	st->is_accel_ops.gao_version = GDI_ACCEL_OPS_VERSION;
	st->is_accel_ops.gao_submit_job = igfx_accel_submit_job;
	st->is_accel_ops.gao_cancel = igfx_accel_cancel;
	st->is_accel_ops.gao_vm_create = igfx_accel_vm_create;
	st->is_accel_ops.gao_vm_destroy = igfx_accel_vm_destroy;
	st->is_accel_ops.gao_vm_bind = igfx_accel_vm_bind;
	st->is_accel_ops.gao_vm_unbind = igfx_accel_vm_unbind;
	st->is_accel_ops.gao_reset = igfx_accel_reset;

	(void) memset(&st->is_accel_provider, 0,
	    sizeof (st->is_accel_provider));
	st->is_accel_provider.gac_size = sizeof (gdi_accel_provider_t);
	st->is_accel_provider.gac_version = GDI_ACCEL_PROVIDER_VERSION;
	st->is_accel_provider.gac_name = st->is_name;
	st->is_accel_provider.gac_capabilities = GDI_CAP_RENDER;
	st->is_accel_provider.gac_flags =
	    GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT;
	st->is_accel_provider.gac_engine_count = 1;
	st->is_accel_provider.gac_engines = &st->is_engine;
	st->is_accel_provider.gac_ops = &st->is_accel_ops;
	st->is_accel_provider.gac_priv = st;

	(void) memset(&st->is_memory_domain, 0,
	    sizeof (st->is_memory_domain));
	st->is_memory_domain.gmd_size = sizeof (gdi_memory_domain_t);
	st->is_memory_domain.gmd_version = GDI_MEMORY_DOMAIN_VERSION;
	st->is_memory_domain.gmd_owner = GDI_MEMORY_OWNER_ACCEL;
	st->is_memory_domain.gmd_capabilities = GDI_MEMORY_CAP_SYSTEM |
	    GDI_MEMORY_CAP_CPU_MAPPABLE | GDI_MEMORY_CAP_COHERENT;
	st->is_memory_domain.gmd_name = st->is_mem_name;
	st->is_memory_domain.gmd_provider = st->is_name;
	st->is_memory_domain.gmd_import_capabilities =
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL |
	    GDI_MEMORY_CAP_DEVICE_LOCAL;
	st->is_memory_domain.gmd_alignment = PAGESIZE;
	st->is_memory_domain.gmd_max_bytes = GDI_BO_MAX_BYTES;
	st->is_memory_domain.gmd_max_address = GDI_BO_MAX_BYTES;
	st->is_memory_domain.gmd_segment_limit = GDI_BO_MAX_BYTES;
	st->is_memory_domain.gmd_iommu_capabilities =
	    GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED |
	    GDI_MEMORY_IOMMU_COHERENT;
	st->is_memory_domain.gmd_iommu_requirements =
	    GDI_MEMORY_IOMMU_IDENTITY;
	st->is_memory_domain.gmd_failure_flags = GDI_MEMORY_FAIL_NONE;

	(void) memset(&st->is_display_memory_domain, 0,
	    sizeof (st->is_display_memory_domain));
	st->is_display_memory_domain.gmd_size =
	    sizeof (gdi_memory_domain_t);
	st->is_display_memory_domain.gmd_version =
	    GDI_MEMORY_DOMAIN_VERSION;
	st->is_display_memory_domain.gmd_owner = GDI_MEMORY_OWNER_DISPLAY;
	st->is_display_memory_domain.gmd_capabilities =
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_CPU_MAPPABLE |
	    GDI_MEMORY_CAP_COHERENT;
	st->is_display_memory_domain.gmd_name = st->is_display_mem_name;
	st->is_display_memory_domain.gmd_provider = st->is_name;
	st->is_display_memory_domain.gmd_import_capabilities =
	    GDI_MEMORY_CAP_SYSTEM | GDI_MEMORY_CAP_DISPLAY_LOCAL |
	    GDI_MEMORY_CAP_DEVICE_LOCAL;
	st->is_display_memory_domain.gmd_alignment = PAGESIZE;
	st->is_display_memory_domain.gmd_max_bytes = GDI_BO_MAX_BYTES;
	st->is_display_memory_domain.gmd_max_address = GDI_BO_MAX_BYTES;
	st->is_display_memory_domain.gmd_segment_limit = GDI_BO_MAX_BYTES;
	st->is_display_memory_domain.gmd_iommu_capabilities =
	    GDI_MEMORY_IOMMU_IDENTITY | GDI_MEMORY_IOMMU_SHARED |
	    GDI_MEMORY_IOMMU_COHERENT;
	st->is_display_memory_domain.gmd_iommu_requirements =
	    GDI_MEMORY_IOMMU_IDENTITY;
	st->is_display_memory_domain.gmd_failure_flags =
	    GDI_MEMORY_FAIL_NONE;
}

static void
igfx_display_shutdown(igfx_state_t *st)
{
	if (st->is_hotplug_taskq != NULL) {
		mutex_enter(&st->is_display_lock);
		st->is_hotplug_stop = B_TRUE;
		cv_signal(&st->is_hotplug_cv);
		mutex_exit(&st->is_display_lock);
		ddi_taskq_wait(st->is_hotplug_taskq);
		ddi_taskq_destroy(st->is_hotplug_taskq);
		st->is_hotplug_taskq = NULL;
	}
	if (st->is_display_taskq != NULL) {
		ddi_taskq_wait(st->is_display_taskq);
		ddi_taskq_destroy(st->is_display_taskq);
		st->is_display_taskq = NULL;
	}
	mutex_enter(&st->is_display_lock);
	if ((st->is_display_registered || st->is_scanout_active) &&
	    igfx_display_disable_locked(st) != 0) {
		cmn_err(CE_WARN,
		    "igfx: display shutdown restore failed");
	}
	if (st->is_display_orig_ptes != NULL) {
		kmem_free(st->is_display_orig_ptes,
		    (size_t)st->is_display_surf_pages *
		    sizeof (uint64_t));
		st->is_display_orig_ptes = NULL;
		st->is_display_surf_pages = 0;
	}
	mutex_exit(&st->is_display_lock);
}

static void
igfx_cleanup_registration(igfx_state_t *st)
{
	igfx_display_shutdown(st);
	if (st->is_display_registered) {
		(void) gdi_display_provider_unregister(
		    &st->is_display_provider);
		st->is_display_registered = B_FALSE;
	}
	if (st->is_provider_registered) {
		(void) gdi_accel_provider_unregister(&st->is_accel_provider);
		st->is_provider_registered = B_FALSE;
	}
	igfx_irq_teardown(st);
	if (st->is_irq_taskq != NULL) {
		ddi_taskq_wait(st->is_irq_taskq);
		ddi_taskq_destroy(st->is_irq_taskq);
		st->is_irq_taskq = NULL;
	}
	if (st->is_taskq != NULL) {
		ddi_taskq_wait(st->is_taskq);
		ddi_taskq_destroy(st->is_taskq);
		st->is_taskq = NULL;
	}
	if (st->is_memory_registered) {
		(void) gdi_memory_domain_unregister(&st->is_memory_domain);
		st->is_memory_registered = B_FALSE;
	}
	if (st->is_display_memory_registered) {
		(void) gdi_memory_domain_unregister(
		    &st->is_display_memory_domain);
		st->is_display_memory_registered = B_FALSE;
	}
}

static int
igfx_register_provider(igfx_state_t *st)
{
	if (gdi_memory_domain_register(&st->is_memory_domain) != 0)
		return (-1);
	st->is_memory_registered = B_TRUE;

	if (gdi_accel_provider_register(&st->is_accel_provider) != 0) {
		st->is_memory_registered = B_FALSE;
		(void) gdi_memory_domain_unregister(&st->is_memory_domain);
		return (-1);
	}
	st->is_provider_registered = B_TRUE;
	return (0);
}

static void
igfx_release(igfx_state_t *st)
{
	int i;

	igfx_fw_release_all(st);
	mutex_destroy(&st->is_fw_lock);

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

	/*
	 * Bring-up properties may perform hardware access or display/VBT
	 * probing.  Refuse them during early boot so a stale temporary driver
	 * alias/configuration left by a crashed validation run cannot cause a
	 * boot loop; normal runtime binding happens well after this window.
	 */
	if (gethrtime() < (hrtime_t)60 * 1000000000LL &&
	    (ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_selftest", 0) != 0 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_provider", 0) != 0 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_display", 0) != 0 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_audio", 0) != 0 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_audio_selftest", 0) != 0)) {
		cmn_err(CE_WARN,
		    "igfx: refusing bring-up attach during early boot");
		return (DDI_FAILURE);
	}

	instance = ddi_get_instance(dip);
	if (ddi_soft_state_zalloc(igfx_state, instance) != DDI_SUCCESS)
		return (DDI_FAILURE);
	st = ddi_get_soft_state(igfx_state, instance);
	if (st == NULL) {
		ddi_soft_state_free(igfx_state, instance);
		return (DDI_FAILURE);
	}
	st->is_dip = dip;
	igfx_init_provider(st, instance);
	igfx_init_jobs(st);
	st->is_bringup_audio = ddi_prop_get_int(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "bringup_audio", 0) != 0;
	st->is_audio_selftest = st->is_bringup_audio &&
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_audio_selftest", 0) != 0;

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
		if (i == IGFX_BAR_GTTMMADR)
			map_len = size;
		else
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

	/*
	 * Sanity-check MMIO and exercise the Gen9 forcewake handshake before
	 * reading GT state.  This is read-only with respect to GPU/display
	 * execution state; forcewake is released again before returning.
	 */
	if (igfx_mmio_read32(st, IGFX_FW_SET_GT) == 0xffffffffU) {
		cmn_err(CE_WARN, "igfx: MMIO access returned all ones");
		goto fail;
	}
	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0)
			goto fail;
	}
	{
		uint16_t gmch = pci_config_get16(st->is_cfg,
		    IGFX_PCI_GMCH_CTRL);
		uint32_t ggms = (gmch >> IGFX_GMCH_GGMS_SHIFT) &
		    IGFX_GMCH_GGMS_MASK;
		uint64_t gtt_table = ggms == 0 ? 0 :
		    ((uint64_t)1 << ggms) << 20;
		uint64_t ggtt_bytes = (gtt_table / 8) * 4096;
		uint32_t thread = igfx_mmio_read32(st,
		    IGFX_GT_THREAD_STATUS);
		uint32_t core = igfx_mmio_read32(st,
		    IGFX_GT_CORE_STATUS);
		uint32_t pwrgt = igfx_mmio_read32(st,
		    IGFX_PWRGT_DOMAIN_STATUS);
		uint32_t stolen = igfx_mmio_read32(st,
		    IGFX_STOLEN_RESERVED);
		uint16_t ggc = igfx_mmio_read16(st, IGFX_GGC);

		cmn_err(CE_NOTE,
		    "igfx: gmch=0x%x ggtt=0x%llx thread=0x%x "
		    "core=0x%x pwrgt=0x%x stolen_res=0x%x ggc=0x%x",
		    gmch, (u_longlong_t)ggtt_bytes, thread, core, pwrgt,
		    stolen, ggc);
	}
	igfx_fw_release_all(st);

	if (ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_display", 0) != 0) {
		igfx_vbt_info_t vbt;
		char dtqname[32];
		int vbt_rc;

		(void) snprintf(dtqname, sizeof (dtqname), "igfx%u_display",
		    instance);
		st->is_display_taskq = ddi_taskq_create(dip, dtqname, 1,
		    TASKQ_DEFAULTPRI, 0);
		if (st->is_display_taskq == NULL) {
			cmn_err(CE_WARN, "igfx: cannot create display taskq");
			goto fail;
		}
		if (ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
		    "bringup_hotplug", 0) != 0) {
			char htqname[32];

			(void) snprintf(htqname, sizeof (htqname),
			    "igfx%u_hotplug", instance);
			st->is_hotplug_stop = B_FALSE;
			st->is_hotplug_taskq = ddi_taskq_create(dip, htqname,
			    1, TASKQ_DEFAULTPRI, 0);
			if (st->is_hotplug_taskq == NULL) {
				cmn_err(CE_WARN,
				    "igfx: cannot create hotplug taskq");
				goto fail;
			}
			if (ddi_taskq_dispatch(st->is_hotplug_taskq,
			    igfx_display_hotplug_worker, st,
			    DDI_NOSLEEP) != DDI_SUCCESS) {
				cmn_err(CE_WARN,
				    "igfx: cannot start hotplug worker");
				goto fail;
			}
		}
		if (gdi_memory_domain_register(
		    &st->is_display_memory_domain) != 0) {
			cmn_err(CE_WARN,
			    "igfx: display memory domain registration failed");
			goto fail;
		}
		st->is_display_memory_registered = B_TRUE;
		vbt_rc = igfx_vbt_probe(dip, st->is_cfg, &vbt);
		igfx_vbt_log(&vbt);
		if (vbt_rc == 0 && igfx_display_setup(st, &vbt) == 0) {
			if (igfx_display_register(st) == 0) {
				cmn_err(CE_NOTE,
				    "igfx: restricted display provider "
				    "registered; connectors=%u",
				    st->is_connector_count);
			} else {
				cmn_err(CE_WARN,
				    "igfx: display provider registration "
				    "failed");
			}
		} else {
			cmn_err(CE_WARN,
			    "igfx: display topology unavailable");
		}
	}

	if (ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_selftest", 0) != 0) {
		if (igfx_selftest(st) != 0)
			goto fail;
	}

	if (ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_provider", 0) != 0) {
		char tqname[32];
		char irqname[32];

		(void) snprintf(tqname, sizeof (tqname), "igfx%u_jobs",
		    instance);
		st->is_taskq = ddi_taskq_create(dip, tqname, 1,
		    TASKQ_DEFAULTPRI, 0);
		if (st->is_taskq == NULL) {
			cmn_err(CE_WARN, "igfx: cannot create job taskq");
			goto fail;
		}
		(void) snprintf(irqname, sizeof (irqname), "igfx%u_irq",
		    instance);
		st->is_irq_taskq = ddi_taskq_create(dip, irqname, 1,
		    TASKQ_DEFAULTPRI, 0);
		if (st->is_irq_taskq == NULL) {
			cmn_err(CE_WARN, "igfx: cannot create irq taskq");
			goto fail;
		}
		if (igfx_irq_setup(st) != 0) {
			cmn_err(CE_WARN, "igfx: interrupt setup failed");
			goto fail;
		}
		if (igfx_register_provider(st) != 0) {
			cmn_err(CE_WARN,
			    "igfx: accelerator provider registration failed");
			goto fail;
		}
		cmn_err(CE_NOTE,
		    "igfx: accelerator provider registered; restricted "
		    "core BO job execution enabled");
	}

	return (DDI_SUCCESS);

fail:
	igfx_cleanup_registration(st);
	igfx_cleanup_jobs(st);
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

	igfx_cleanup_registration(st);
	igfx_cleanup_jobs(st);
	igfx_release(st);
	ddi_soft_state_free(igfx_state, instance);
	return (DDI_SUCCESS);
}
