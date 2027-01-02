/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Intel Kaby Lake igfx driver (Gate F).
 *
 * Validates the exact PCI allowlist, maps device BAR resources through DDI,
 * exercises Gen9 forcewake/status reads and has a property-gated internal
 * blitter self-test.  With bringup_provider=1 it registers an accelerator
 * provider role and accelerator-owned system-memory domain with gdi, and
 * executes core BO jobs through dynamically allocated GGTT windows or
 * persistent per-VM 3-level PPGTT page tables with interrupt-driven
 * completion.  Accelerator cancellation, timeout, reset, wedged-role
 * rejection, engine-fault recovery, GPUVM mapping validation and controlled
 * fault-injection test hooks are implemented.  The display provider supports
 * multi-connector topology, EDID/CEA/DisplayID mode and capability discovery,
 * multi-plane
 * primary/sprite/cursor commits, scaling/rotation/alpha/z-order, extended
 * RGB/YCbCr formats, HDMI AVI/GCP/HDR DIP programming, capability-gated
 * VRR/DP/eDP/MST/DSC paths, hotplug polling and connector display-audio/ELD
 * queries.  Visual console observation, HDMI audio playback/audiohd
 * integration and broader hardware validation remain incomplete.  An opt-in
 * firmware probe validates pinned Kaby Lake GuC/HuC images and computes the
 * Gen9 WOPCM layout, uploads HuC/GuC through WOPCM DMA, starts GuC with a
 * minimal log/ADS parameter block and authenticates HuC through GuC.  Hardware
 * validation of the positive firmware path, negative-image attach cases and
 * post-reset GuC/HuC health has passed.
 * Extended accelerator hardening and the follow-on hostile-client,
 * conformance and soak tests are hardware-validated for the blitter and
 * render paths.  The fixed engine set also includes video decode (VCS) and
 * video enhancement (VECS) engines; those two engine paths are implemented
 * and statically validated, with hardware validation pending.  Unprivileged
 * submission is advertised for the kernel-built fixed engine command paths
 * (blitter BCS, render RCS, video decode VCS and video enhancement VECS)
 * with validated BO/VM mappings, and separately
 * for validated user command buffers submitted through the standard gdi job
 * contract (narrow MI allowlist and writable VM mappings; command stream
 * copied into kernel-owned GGTT scratch).  Opt-in power management
 * (`bringup_power=1`) adds read-only power-state probing, GT RC6 idle power
 * saving, display power-well/DC5 management with DMC firmware, illumos PM
 * components and suspend/resume entry points.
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
#include <sys/ddifm.h>
#include <sys/fm/protocol.h>
#include <sys/stddef.h>
#include <sys/sunpm.h>
#include <sys/sdt.h>
#include <sys/kstat.h>

#include <sys/gdi/gdi.h>
#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_accel_provider.h>
#include <sys/gdi/gdi_display_provider.h>
#include <sys/gdi/gdi_memory_provider.h>
#include <sys/gdi/gdi_bo.h>

#include "igfx_reg.h"
#include "igfx_vbt.h"
#include "igfx_edid.h"
#include "igfx_firmware.h"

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
#define	IGFX_DISPLAY_MAX_PIPES	3U
#define	IGFX_DISPLAY_MAX_ACTIVE_PLANES	GDI_DISPLAY_MAX_PLANES
#define	IGFX_PLANE_PRIMARY	0U
#define	IGFX_PLANE_SPRITE	1U
#define	IGFX_PLANE_CURSOR	2U
#define	IGFX_VM_FAIL_MAGIC	0x1f2e3d4cU
#define	IGFX_JOB_STOP_FAIL_MAGIC	0x1f2e3d4dU
#define	IGFX_JOB_IRQ_LOSS_MAGIC	0x1f2e3d4eU
#define	IGFX_JOB_RESET_FAIL_MAGIC	0x1f2e3d4fU
#define	IGFX_VM_FAIL_DMA_MAGIC	0x1f2e3d50U
#define	IGFX_VM_FAIL_PTE_MAGIC	0x1f2e3d51U
#define	IGFX_DISPLAY_RESTORE_FAIL_MAGIC	0x1f2e3d52U
#define	IGFX_DISPLAY_RESTORE_PTE_FAIL_MAGIC	0x1f2e3d53U
#define	IGFX_CONSOLE_MAX_DDI	6U
#define	IGFX_CONSOLE_MAX_PLL	3U
#define	IGFX_CONSOLE_RESTORE_ATTEMPTS	3U
#define	IGFX_COMMAND_MAX_BYTES	GDI_COMMAND_MAX_LENGTH
#define	IGFX_COMMAND_PATTERN		0x434d4401U
#define	IGFX_COMMAND_TAIL_DWORDS	6U

#define	IGFX_SDT1(n, a1) \
	DTRACE_PROBE1(igfx__##n, uintptr_t, (uintptr_t)(a1))
#define	IGFX_SDT2(n, a1, a2) \
	DTRACE_PROBE2(igfx__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2))
#define	IGFX_SDT3(n, a1, a2, a3) \
	DTRACE_PROBE3(igfx__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2), uintptr_t, (uintptr_t)(a3))
#define	IGFX_SDT4(n, a1, a2, a3, a4) \
	DTRACE_PROBE4(igfx__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2), uintptr_t, (uintptr_t)(a3), \
	    uintptr_t, (uintptr_t)(a4))
#define	IGFX_SDT5(n, a1, a2, a3, a4, a5) \
	DTRACE_PROBE5(igfx__##n, uintptr_t, (uintptr_t)(a1), \
	    uintptr_t, (uintptr_t)(a2), uintptr_t, (uintptr_t)(a3), \
	    uintptr_t, (uintptr_t)(a4), uintptr_t, (uintptr_t)(a5))

/* Power management, DMC, power-well and RC6 constants. */
#define	IGFX_POWER_WELL_POLL_USECS	10U
#define	IGFX_POWER_WELL_POLL_COUNT	1000U
#define	IGFX_DMC_POLL_USECS		10U
#define	IGFX_DMC_POLL_COUNT		1000U
#define	IGFX_DMC_FW_NAME		"kbl_dmc_ver1_04.bin"
#define	IGFX_DMC_FW_MAJOR		1U
#define	IGFX_DMC_FW_MINOR		4U
#define	IGFX_POWER_PCI_CAP_PTR		0x34U
#define	IGFX_POWER_PCI_CAP_PM		0x01U
#define	IGFX_POWER_PCI_CAP_MAX		48

/* GuC/HuC firmware staging and load constants. */
#define	IGFX_FW_PAGE_ALIGN(x)	\
	(((x) + (PAGESIZE - 1U)) & ~(PAGESIZE - 1U))
#define	IGFX_FW_LOG_CRASH_BYTES	0x2000U
#define	IGFX_FW_LOG_DEBUG_BYTES	0x10000U
#define	IGFX_FW_LOG_CAPTURE_BYTES	0x1000U
#define	IGFX_FW_LOG_SIZE		\
	(PAGESIZE + IGFX_FW_LOG_CRASH_BYTES + IGFX_FW_LOG_DEBUG_BYTES + \
	IGFX_FW_LOG_CAPTURE_BYTES)
#define	IGFX_FW_LOG_CRASH_COUNT	1U
#define	IGFX_FW_LOG_DEBUG_COUNT	15U
#define	IGFX_FW_LOG_CAPTURE_COUNT	0U
#define	IGFX_GUC_LOG_VALID		(1U << 0)
#define	IGFX_GUC_LOG_NOTIFY_ON_HALF_FULL	(1U << 1)
#define	IGFX_GUC_LOG_CRASH_SHIFT	4U
#define	IGFX_GUC_LOG_DEBUG_SHIFT	6U
#define	IGFX_GUC_LOG_CAPTURE_SHIFT	10U
#define	IGFX_GUC_LOG_BUF_ADDR_SHIFT	12U
#define	IGFX_GUC_CTL_LOG_PARAMS		0U
#define	IGFX_GUC_CTL_WA			1U
#define	IGFX_GUC_CTL_FEATURE		2U
#define	IGFX_GUC_CTL_DEBUG		3U
#define	IGFX_GUC_CTL_ADS		4U
#define	IGFX_GUC_CTL_DEVID		5U
#define	IGFX_GUC_CTL_MAX_DWORDS		14U
#define	IGFX_GUC_CTL_DISABLE_SCHEDULER	(1U << 14)
#define	IGFX_GUC_LOG_DISABLED		(1U << 6)
#define	IGFX_GUC_ADS_ADDR_SHIFT		1U
#define	IGFX_FW_ADS_SIZE		0x2000U
#define	IGFX_FW_ADS_POLICIES_OFFSET	0x1200U
#define	IGFX_FW_ADS_INFO_OFFSET		0x1400U
/*
 * The GuC writes its private data area without any size handshake, so the
 * ADS blob must include the full private data size declared by the GuC CSS
 * header (PAGE_ALIGN-ed), placed 4K aligned after the control region.
 */
#define	IGFX_FW_ADS_PRIVATE_OFFSET	0x2000U
#define	IGFX_GUC_ADS_SCHEDULER_POLICIES_OFF	0x1004U
#define	IGFX_GUC_ADS_GT_SYSTEM_INFO_OFF	0x1008U
#define	IGFX_GUC_ADS_PRIVATE_DATA_OFF	0x1094U
#define	IGFX_GUC_POLICIES_DPC_OFF	0x40U
#define	IGFX_GUC_POLICIES_VALID_OFF	0x44U
#define	IGFX_GUC_POLICIES_MAX_WI_OFF	0x48U
#define	IGFX_GUC_POLICIES_FLAGS_OFF	0x4cU
#define	IGFX_GUC_POLICY_DPC_PROMOTE_US	500000U
#define	IGFX_GUC_POLICY_MAX_WI		15U
#define	IGFX_GUC_INFO_MAPPING_SIZE	(16U * 32U)
#define	IGFX_GUC_INFO_MASK_OFF		(16U * 32U)
#define	IGFX_GUC_INFO_GENERIC_OFF	(16U * 32U + 16U * 4U)
#define	IGFX_GUC_MAX_ENGINE_CLASSES	16U
#define	IGFX_GUC_MAX_INSTANCES		32U
#define	IGFX_GUC_BLITTER_CLASS		3U
#define	IGFX_GUC_RENDER_CLASS		0U
#define	IGFX_FW_GUC_DST_OFFSET		0x2000U
#define	IGFX_FW_GUC_RSA_BYTES		256U
#define	IGFX_FW_DMA_TIMEOUT_USECS	100000U
#define	IGFX_FW_DMA_POLL_USECS		100U
#define	IGFX_FW_DMA_POLL_COUNT		\
	(IGFX_FW_DMA_TIMEOUT_USECS / IGFX_FW_DMA_POLL_USECS)
#define	IGFX_FW_GUC_LOAD_RETRIES	3U
#define	IGFX_FW_GUC_POLL_USECS		1000U
#define	IGFX_FW_GUC_POLL_COUNT		1000U
#define	IGFX_FW_HUC_POLL_USECS		100U
#define	IGFX_FW_HUC_POLL_COUNT		5000U
#define	IGFX_FW_MMIO_POLL_USECS		10U
#define	IGFX_FW_MMIO_POLL_COUNT		1000U

/* Minimal GuC CTB communication used for HuC authentication. */
#define	IGFX_FW_CT_DESC_SIZE		0x800U
#define	IGFX_FW_CT_H2G_DESC_OFFSET	0x0000U
#define	IGFX_FW_CT_G2H_DESC_OFFSET	0x0800U
#define	IGFX_FW_CT_H2G_BUF_OFFSET	0x1000U
#define	IGFX_FW_CT_H2G_BUF_SIZE		0x1000U
#define	IGFX_FW_CT_G2H_BUF_OFFSET	0x2000U
#define	IGFX_FW_CT_G2H_BUF_SIZE		0x4000U
#define	IGFX_FW_CT_SIZE			0x6000U
#define	IGFX_FW_CT_H2G_SIZE_DW		(IGFX_FW_CT_H2G_BUF_SIZE / 4U)
#define	IGFX_FW_CT_G2H_SIZE_DW		(IGFX_FW_CT_G2H_BUF_SIZE / 4U)
#define	IGFX_FW_CT_DESC_HEAD		0U
#define	IGFX_FW_CT_DESC_TAIL		4U
#define	IGFX_FW_CT_DESC_STATUS		8U
#define	IGFX_FW_CT_POLL_USECS		1000U
#define	IGFX_FW_CT_POLL_COUNT		1000U
#define	IGFX_GUC_SELF_CFG_ACTION	0x0508U
#define	IGFX_GUC_KLV_G2H_CTB_DESC	0x0906U
#define	IGFX_GUC_KLV_G2H_CTB_ADDR	0x0905U
#define	IGFX_GUC_KLV_G2H_CTB_SIZE	0x0907U
#define	IGFX_GUC_KLV_H2G_CTB_DESC	0x0903U
#define	IGFX_GUC_KLV_H2G_CTB_ADDR	0x0902U
#define	IGFX_GUC_KLV_H2G_CTB_SIZE	0x0904U
#define	IGFX_GUC_CTB_MSG_FENCE		(0xffffU << 16)
#define	IGFX_GUC_CTB_MSG_FORMAT		(0xfU << 12)
#define	IGFX_GUC_CTB_MSG_NUM_DWORDS	0xffU
#define	IGFX_GUC_CTB_MSG_LEN(hdr)	\
	(((hdr) & IGFX_GUC_CTB_MSG_NUM_DWORDS) + 1U)
#define	IGFX_GUC_CTB_FENCE(hdr)		(((hdr) >> 16) & 0xffffU)

#define	IGFX_EVENT_QUEUE_MAX		16U

typedef struct igfx_state igfx_state_t;
typedef struct igfx_vm igfx_vm_t;
typedef struct igfx_vm_mapping igfx_vm_mapping_t;
typedef struct igfx_display_work igfx_display_work_t;
typedef struct igfx_wrpll_params igfx_wrpll_params_t;
typedef struct igfx_engine_info igfx_engine_info_t;
typedef struct igfx_scratch igfx_scratch_t;
typedef struct igfx_irq_work igfx_irq_work_t;

typedef struct igfx_ggtt_map {
	igfx_state_t	*igm_state;
	uint32_t	igm_base;
	uint32_t	igm_pages;
	uint64_t	*igm_saved;
	boolean_t	igm_mapped;
} igfx_ggtt_map_t;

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

typedef struct igfx_dma_map {
	ddi_dma_handle_t idm_handle;
	boolean_t	idm_bound;
} igfx_dma_map_t;

typedef struct igfx_fw_stage {
	uint8_t		*ifs_alloc;
	size_t		ifs_alloc_size;
	uint8_t		*ifs_vaddr;
	size_t		ifs_size;
	igfx_dma_map_t	ifs_dma;
	igfx_ggtt_map_t	ifs_ggtt;
	boolean_t	ifs_mapped;
} igfx_fw_stage_t;

struct igfx_engine_info {
	uint32_t	iei_id;
	const char	*iei_name;
	const char	*iei_label;
	uint32_t	iei_mmio_base;
	uint32_t	iei_irq_bit;
	uint32_t	iei_irq_bank;
	uint32_t	iei_reset_bit;
	uint32_t	iei_scratch_pages;
	uint32_t	iei_hws_off;
	uint32_t	iei_ctx_off;
	uint32_t	iei_ring_off;
	uint32_t	iei_ring_size;
	uint32_t	iei_batch_off;
	uint32_t	iei_dest_off;
	boolean_t	iei_render;
};

typedef struct igfx_scratch {
	uint8_t		*isc_alloc;
	size_t		isc_alloc_size;
	uint8_t		*isc_vaddr;
	size_t		isc_size;
	igfx_dma_map_t	isc_dma;
	igfx_ggtt_map_t	isc_ggtt;
	boolean_t	isc_mapped;
} igfx_scratch_t;

struct igfx_irq_work {
	igfx_state_t	*iiw_state;
	uint32_t	iiw_engine;
};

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
	uint64_t	ij_cmd_bo_id;
	uint64_t	ij_cmd_bo_size;
	caddr_t		ij_cmd_kvaddr;
	uint64_t	ij_cmd_mapping_id;
	uint64_t	ij_cmd_va;
	uint64_t	ij_cmd_length;
	uint32_t	ij_cmd_prot;
	uint32_t	ij_cmd_flags;
	uint32_t	ij_cmd_exec_len;
	boolean_t	ij_canceled;
	boolean_t	ij_suspend_cancel;
	uint32_t	ij_stage;
	hrtime_t	ij_stage_ns;
	hrtime_t	ij_watchdog_ns;
	uint32_t	ij_watchdog_stage;
	igfx_vm_t	*ij_vm;
	igfx_vm_mapping_t *ij_mapping;
	igfx_vm_mapping_t *ij_cmd_mapping;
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

typedef struct igfx_plane_regs {
	uint32_t	ipr_ctl;
	uint32_t	ipr_stride;
	uint32_t	ipr_pos;
	uint32_t	ipr_size;
	uint32_t	ipr_surf;
	uint32_t	ipr_offset;
	uint32_t	ipr_keyval;
	uint32_t	ipr_keymsk;
	uint32_t	ipr_keymax;
	uint32_t	ipr_cur_cntr;
	uint32_t	ipr_cur_base;
	uint32_t	ipr_cur_pos;
	uint32_t	ipr_ps_ctrl;
	uint32_t	ipr_ps_win_pos;
	uint32_t	ipr_ps_win_sz;
	uint32_t	ipr_ps_vscale;
	uint32_t	ipr_ps_hscale;
	uint32_t	ipr_ps_vphase;
	uint32_t	ipr_ps_hphase;
} igfx_plane_regs_t;

typedef struct igfx_active_plane {
	boolean_t	iap_active;
	uint32_t	iap_plane_id;
	uint32_t	iap_head_id;
	uint32_t	iap_hw_plane;
	uint32_t	iap_pipe;
	uint32_t	iap_format;
	uint32_t	iap_flags;
	uint32_t	iap_rotation;
	uint32_t	iap_alpha;
	uint32_t	iap_zorder;
	uint32_t	iap_color_space;
	uint32_t	iap_colorimetry;
	uint32_t	iap_transfer;
	uint32_t	iap_bpc;
	uint32_t	iap_src_x;
	uint32_t	iap_src_y;
	uint32_t	iap_width;
	uint32_t	iap_height;
	uint32_t	iap_dst_x;
	uint32_t	iap_dst_y;
	uint32_t	iap_dst_width;
	uint32_t	iap_dst_height;
	uint64_t	iap_stride;
	uint64_t	iap_offset;
	uint64_t	iap_modifier;
	uint32_t	iap_pages;
	uint32_t	iap_ggtt_base;
	boolean_t	iap_dynamic_ggtt;
	igfx_ggtt_map_t	iap_map;
	igfx_plane_regs_t iap_saved;
} igfx_active_plane_t;


struct igfx_display_work {
	igfx_state_t	*idw_state;
	uint64_t	idw_commit_id;
	uint32_t	idw_flags;
	gdi_display_state_t idw_commit_state;
	uint32_t	idw_plane_pages[GDI_DISPLAY_MAX_PLANES];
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

typedef struct igfx_active_head {
	boolean_t	iah_active;
	uint32_t	iah_head_id;
	uint32_t	iah_connector_id;
	uint32_t	iah_pipe;
	uint32_t	iah_trans;
	uint32_t	iah_ddi;
	uint32_t	iah_pll;
	uint32_t	iah_mode_id;
	uint32_t	iah_flags;
	uint32_t	iah_color_space;
	uint32_t	iah_colorimetry;
	uint32_t	iah_transfer;
	uint32_t	iah_bpc;
	uint32_t	iah_vrr_min_hz;
	uint32_t	iah_vrr_max_hz;
	gdi_display_hdr_metadata_t iah_hdr;
	uint32_t	iah_width;
	uint32_t	iah_height;
	uint32_t	iah_pixel_clock_khz;
	uint32_t	iah_refresh_hz;
	uint32_t	iah_htotal;
	uint32_t	iah_hblank;
	uint32_t	iah_hsync_start;
	uint32_t	iah_hsync_end;
	uint32_t	iah_vtotal;
	uint32_t	iah_vblank;
	uint32_t	iah_vsync_start;
	uint32_t	iah_vsync_end;
	uint32_t	iah_sync_flags;
	igfx_display_regs_t iah_saved;
	boolean_t	iah_saved_valid;
} igfx_active_head_t;

typedef struct igfx_console_state {
	igfx_plane_regs_t ics_planes[IGFX_DISPLAY_MAX_PIPES][3];
	uint32_t	ics_pipe_pipeconf[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_pipesrc[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_htotal[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_hblank[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_hsync[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_vtotal[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_vblank[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_vsync[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_gamma[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_dspcntr[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_dspstride[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_dspsize[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_dsppos[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_dspoffset[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_dspaddr[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_pipe_dspsurf[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_trans_clk_sel[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_trans_ddi_func[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_trans_chicken[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_dip_ctl[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_dip_avi[IGFX_DISPLAY_MAX_PIPES]
	    [IGFX_HDMI_DIP_FIELDS];
	uint32_t	ics_dip_gcp[IGFX_DISPLAY_MAX_PIPES];
	uint32_t	ics_ddi_buf[IGFX_CONSOLE_MAX_DDI];
	uint32_t	ics_ddi_trans_lo[IGFX_CONSOLE_MAX_DDI];
	uint32_t	ics_ddi_trans_hi[IGFX_CONSOLE_MAX_DDI];
	uint32_t	ics_dpll_ctrl1;
	uint32_t	ics_dpll_ctrl2;
	uint32_t	ics_lcpll2;
	uint32_t	ics_dpll_cfgcr1[IGFX_CONSOLE_MAX_PLL];
	uint32_t	ics_dpll_cfgcr2[IGFX_CONSOLE_MAX_PLL];
	uint32_t	ics_balance_leg;
	uint32_t	ics_aud_cfg;
	uint32_t	ics_aud_m_cts;
	uint32_t	ics_aud_pin_eld;
	boolean_t	ics_audio_valid;
} igfx_console_state_t;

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
	gdi_engine_desc_t is_engines[IGFX_ENGINE_COUNT];
	gdi_accel_ops_t	is_accel_ops;
	gdi_accel_provider_t is_accel_provider;
	gdi_display_ops_t is_display_ops;
	gdi_display_provider_t is_display_provider;
	gdi_display_connector_desc_t
	    is_connectors[GDI_DISPLAY_MAX_CONNECTORS];
	gdi_display_encoder_desc_t
	    is_encoders[GDI_DISPLAY_MAX_ENCODERS];
	gdi_display_head_desc_t is_heads[GDI_DISPLAY_MAX_HEADS];
	gdi_display_plane_desc_t is_planes[GDI_DISPLAY_MAX_PLANES];
	gdi_display_mode_desc_t
	    is_connector_modes[GDI_DISPLAY_MAX_CONNECTORS]
	    [GDI_DISPLAY_MAX_MODES];
	uint32_t	is_connector_mode_counts[GDI_DISPLAY_MAX_CONNECTORS];
	gdi_display_audio_desc_t
	    is_connector_audio[GDI_DISPLAY_MAX_CONNECTORS];
	uint8_t		is_connector_ddc[GDI_DISPLAY_MAX_CONNECTORS];
	uint32_t	is_connector_ddi[GDI_DISPLAY_MAX_CONNECTORS];
	uint32_t	is_connector_count;
	uint32_t	is_encoder_count;
	uint32_t	is_head_count;
	uint32_t	is_plane_count;
	uint32_t	is_active_pipe;
	uint32_t	is_active_trans;
	uint32_t	is_active_ddi;
	uint32_t	is_active_pll;
	int		is_active_connector;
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
	igfx_console_state_t is_console;
	boolean_t	is_console_state_captured;
	boolean_t	is_console_touched;
	boolean_t	is_console_dirty;
	boolean_t	is_console_lost;
	boolean_t	is_console_reset_in_progress;
	boolean_t	is_console_fault_inject;
	boolean_t	is_console_fault_inject_pte;
	uint64_t	is_console_epoch;
	uint32_t	is_console_restore_attempt_count;
	kmutex_t	is_display_lock;
	boolean_t	is_scanout_active;
	uint64_t	is_scanout_commit;
	uint32_t	is_scanout_pixel_clock_khz;
	uint32_t	is_scanout_htotal;
	uint32_t	is_scanout_vtotal;
	uint32_t	is_scanout_frame_usecs;
	boolean_t	is_bringup_audio;
	boolean_t	is_bringup_fault_inject;
	boolean_t	is_bringup_firmware;
	boolean_t	is_bringup_power;
	boolean_t	is_display_enabled;
	boolean_t	is_hotplug_enabled;
	boolean_t	is_power_probe_ok;
	boolean_t	is_rc6_enabled;
	boolean_t	is_rc6_armed;
	boolean_t	is_dmc_loaded;
	boolean_t	is_display_power_ready;
	boolean_t	is_display_power_awake;
	boolean_t	is_display_power_pm;
	uint32_t	is_display_power_busy;
	uint32_t	is_display_power_idle_count;
	uint32_t	is_display_power_wake_count;
	uint32_t	is_power_bios_wells;
	boolean_t	is_suspended;
	igfx_fw_blob_t	is_fw_dmc;
	igfx_fw_dmc_t	is_fw_dmc_image;
	boolean_t	is_fw_probe_ok;
	igfx_fw_blob_t	is_fw_guc;
	igfx_fw_blob_t	is_fw_huc;
	igfx_fw_wopcm_t	is_fw_wopcm;
	igfx_fw_stage_t	is_fw_guc_stage;
	igfx_fw_stage_t	is_fw_huc_stage;
	igfx_fw_stage_t	is_fw_huc_rsa_stage;
	igfx_fw_stage_t	is_fw_log_stage;
	igfx_fw_stage_t	is_fw_ads_stage;
	igfx_fw_stage_t	is_fw_ct_stage;
	uint32_t	is_fw_ct_fence;
	boolean_t	is_fw_hw_started;
	boolean_t	is_fw_hw_loaded;
	boolean_t	is_fw_huc_authenticated;
	boolean_t	is_fw_degraded;
	uint32_t	is_fw_guc_status;
	boolean_t	is_fault_reset_once[IGFX_ENGINE_COUNT];
	boolean_t	is_audio_selftest;
	boolean_t	is_audio_selftest_done;
	boolean_t	is_audio_enabled;
	boolean_t	is_audio_regs_dirty;
	gdi_audio_config_t is_audio_config;
	uint32_t	is_audio_enable_count;
	uint32_t	is_audio_disable_count;
	uint32_t	is_audio_selftest_count;
	uint32_t	is_audio_selftest_fail_count;
	igfx_active_head_t
	    is_active_heads[GDI_DISPLAY_MAX_HEADS];
	igfx_active_plane_t
	    is_active_planes[GDI_DISPLAY_MAX_PLANES];
	uint32_t	is_active_head_count;
	uint32_t	is_active_plane_count;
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
	ddi_taskq_t	*is_watchdog_taskq;
	kmutex_t	is_watchdog_lock;
	kmutex_t	is_event_lock;
	gdi_provider_event_t is_event_queue[IGFX_EVENT_QUEUE_MAX];
	uint32_t	is_event_head;
	uint32_t	is_event_tail;
	uint32_t	is_event_count;
	uint32_t	is_event_dropped;
	boolean_t	is_event_draining;
	ddi_taskq_t	*is_event_taskq;
	boolean_t	is_fm_initialized;
	int		is_fm_capable;
	boolean_t	is_fm_service_degraded;
	uint64_t	is_fm_event_seq;
	hrtime_t	is_fm_reset_window_ns;
	uint32_t	is_fm_reset_window_count;
	kstat_t		*is_kstat;
	kcondvar_t	is_watchdog_cv;
	boolean_t	is_watchdog_stop;
	hrtime_t	is_watchdog_log_ns;
	hrtime_t	is_wedged_ns;
	uint32_t	is_wedged_engine;
	char		is_wedged_reason[64];
	kmutex_t	is_job_lock;
	kmutex_t	is_engine_lock[IGFX_ENGINE_COUNT];
	kmutex_t	is_gt_lock;
	kcondvar_t	is_job_cv;
	list_t		is_jobs;
	boolean_t	is_wedged;
	boolean_t	is_engine_faulted[IGFX_ENGINE_COUNT];
	uint32_t	is_engine_busy_mask;
	uint32_t	is_fault_count;
	uint32_t	is_reset_count;
	uint32_t	is_wedge_count;
	kmutex_t	is_vm_lock;
	list_t		is_vms;
	uint32_t	is_irq_seq[IGFX_ENGINE_COUNT];
	igfx_irq_work_t is_irq_work[IGFX_ENGINE_COUNT];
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

/*
 * Pinned Kaby Lake GuC/HuC firmware names and CSS versions.  The unmodified
 * binaries are vendored under usr/src/uts/common/io/igfx/firmware, installed
 * under kernel/firmware/igfx and covered by THIRDPARTYLICENSE.i915.
 */
typedef struct igfx_fw_expected {
	igfx_fw_kind_t	ife_kind;
	const char	*ife_name;
	uint8_t		ife_major;
	uint8_t		ife_minor;
	uint8_t		ife_patch;
} igfx_fw_expected_t;

static const igfx_fw_expected_t igfx_fw_expected[] = {
	{ IGFX_FW_KIND_GUC, "kbl_guc_70.1.1.bin", 70, 1, 1 },
	{ IGFX_FW_KIND_HUC, "kbl_huc_4.0.0.bin", 4, 0, 0 }
};
#define	IGFX_FW_EXPECTED_COUNT	\
	(sizeof (igfx_fw_expected) / sizeof (igfx_fw_expected[0]))

static const igfx_engine_info_t igfx_engine_info_table[IGFX_ENGINE_COUNT] = {
	{
		IGFX_ENGINE_BCS, "igfx-bcs0", "blitter",
		IGFX_BLT_MMIO_BASE, IGFX_GT_BCS_USER_IRQ, 0U,
		IGFX_GEN6_GRDOM_BLT, IGFX_SELFTEST_PAGES,
		IGFX_SELFTEST_HWS_OFF, IGFX_SELFTEST_CTX_OFF,
		IGFX_SELFTEST_RING_OFF, IGFX_SELFTEST_RING_SIZE,
		IGFX_SELFTEST_BATCH_OFF, IGFX_SELFTEST_DEST_OFF, B_FALSE
	},
	{
		IGFX_ENGINE_RCS, "igfx-rcs0", "render",
		IGFX_RENDER_MMIO_BASE, IGFX_GT_RCS_USER_IRQ, 0U,
		IGFX_GEN6_GRDOM_RENDER, IGFX_RCS_SCRATCH_PAGES,
		IGFX_RCS_HWS_OFF, IGFX_RCS_CTX_OFF,
		IGFX_RCS_RING_OFF, IGFX_RCS_RING_SIZE,
		IGFX_RCS_BATCH_OFF, IGFX_RCS_DEST_OFF, B_TRUE
	},
	{
		IGFX_ENGINE_VCS, "igfx-vcs0", "video decode",
		IGFX_VIDEO_DECODE_MMIO_BASE, IGFX_GT_VCS_USER_IRQ, 1U,
		IGFX_GEN6_GRDOM_MEDIA, IGFX_XCS_SCRATCH_PAGES,
		IGFX_XCS_HWS_OFF, IGFX_XCS_CTX_OFF,
		IGFX_XCS_RING_OFF, IGFX_XCS_RING_SIZE,
		IGFX_XCS_BATCH_OFF, IGFX_XCS_DEST_OFF, B_FALSE
	},
	{
		IGFX_ENGINE_VECS, "igfx-vecs0", "video enhancement",
		IGFX_VIDEO_ENHANCE_MMIO_BASE, IGFX_GT_VECS_USER_IRQ, 3U,
		IGFX_GEN6_GRDOM_VECS, IGFX_XCS_SCRATCH_PAGES,
		IGFX_XCS_HWS_OFF, IGFX_XCS_CTX_OFF,
		IGFX_XCS_RING_OFF, IGFX_XCS_RING_SIZE,
		IGFX_XCS_BATCH_OFF, IGFX_XCS_DEST_OFF, B_FALSE
	}
};

static const igfx_engine_info_t *
igfx_engine_info(uint32_t engine)
{
	if (engine >= IGFX_ENGINE_COUNT)
		return (NULL);
	return (&igfx_engine_info_table[engine]);
}

static uint32_t
igfx_gt_irq_bank_mask(uint32_t bank)
{
	uint32_t mask = 0;
	uint32_t e;

	for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
		if (igfx_engine_info_table[e].iei_irq_bank == bank)
			mask |= igfx_engine_info_table[e].iei_irq_bit;
	}
	return (mask);
}

static uint32_t igfx_mmio_read32(igfx_state_t *, uint32_t);
static void igfx_mmio_write32(igfx_state_t *, uint32_t, uint32_t);

static void
igfx_gt_irq_clear_bank(igfx_state_t *st, uint32_t bank)
{
	uint32_t v;

	v = igfx_mmio_read32(st, IGFX_GEN8_GT_IIR(bank));
	if (v != 0)
		igfx_mmio_write32(st, IGFX_GEN8_GT_IIR(bank), v);
}

static int igfx_accel_submit_job(void *, const gdi_accel_job_desc_t *);
static void igfx_accel_cancel(void *, uint64_t);
static int igfx_accel_reset(void *, uint32_t);
static void igfx_job_worker(void *);
static void igfx_irq_worker(void *);
static uint_t igfx_intr_handler(caddr_t, caddr_t);
static void igfx_irq_teardown(igfx_state_t *);
static int igfx_firmware_health(igfx_state_t *);
static int igfx_firmware_hw_load(igfx_state_t *);
static int igfx_power_probe(igfx_state_t *);
static int igfx_power_load_firmware(igfx_state_t *);
static int igfx_power_init_display(igfx_state_t *);
static void igfx_power_enable_rc6(igfx_state_t *);
static void igfx_power_shutdown_hw(igfx_state_t *);
static void igfx_power_fini(igfx_state_t *);
static void igfx_rc6_disarm(igfx_state_t *);
static void igfx_rc6_disarm_locked(igfx_state_t *);
static int igfx_rc6_arm_locked(igfx_state_t *);
static int igfx_fw_hold_all(igfx_state_t *);
static void igfx_irq_mask_engine(igfx_state_t *, uint32_t);
static void igfx_irq_mask_gt(igfx_state_t *);
static void igfx_gt_irq_clear_engine(igfx_state_t *, uint32_t);
static int igfx_engine_reset_locked(igfx_state_t *, uint32_t);
static int igfx_engine_reset_gt_locked(igfx_state_t *, uint32_t,
    boolean_t);
static int igfx_engine_stop_locked(igfx_state_t *, uint32_t);
static int igfx_engine_stop_gt_locked(igfx_state_t *, uint32_t,
    boolean_t);
static void igfx_mark_wedged(igfx_state_t *, uint32_t, const char *);
static void igfx_mark_wedged_flags(igfx_state_t *, uint32_t, const char *,
    uint32_t);
static void igfx_watchdog_start(igfx_state_t *);
static void igfx_watchdog_stop(igfx_state_t *);
static void igfx_event_start(igfx_state_t *);
static void igfx_event_stop(igfx_state_t *);
static void igfx_event_enqueue(igfx_state_t *, uint32_t, uint32_t,
    uint32_t, uint32_t, uint32_t, uint32_t);
static void igfx_event_enqueue_ex(igfx_state_t *, uint32_t, uint32_t,
    uint32_t, uint32_t, uint32_t, uint32_t, uint64_t);
static void igfx_job_stage(igfx_job_t *, uint32_t);
static int igfx_display_power_wake_locked(igfx_state_t *);
static int igfx_display_power_idle_locked(igfx_state_t *);
static void igfx_console_capture(igfx_state_t *);
static int igfx_display_restore_state_locked(igfx_state_t *);
static int igfx_display_disable_locked(igfx_state_t *, boolean_t);
static int igfx_display_preflight_restore(igfx_state_t *);
static int igfx_hotplug_taskq_start(igfx_state_t *);
static int igfx_display_power_get(igfx_state_t *);
static void igfx_display_power_put(igfx_state_t *);
static int igfx_power(dev_info_t *, int, int);
static int igfx_suspend(dev_info_t *);
static int igfx_resume(dev_info_t *);
static int igfx_attach(dev_info_t *, ddi_attach_cmd_t);
static int igfx_detach(dev_info_t *, ddi_detach_cmd_t);

static struct dev_ops igfx_ops = {
	DEVO_REV, 0, ddi_no_info, nulldev, nulldev, igfx_attach, igfx_detach,
	nodev, NULL, NULL, igfx_power, ddi_quiesce_not_needed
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
igfx_display_pipe_off(igfx_state_t *st, uint32_t pipe, boolean_t wait)
{
	uint32_t v;
	uint32_t reg;
	int i;

	reg = igfx_pipe_pipeconf(pipe);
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
	    'A' + pipe, igfx_mmio_read32(st, reg));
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
	igfx_irq_work_t *w = arg;
	igfx_state_t *st = w->iiw_state;
	uint32_t engine = w->iiw_engine;

	mutex_enter(&st->is_job_lock);
	st->is_irq_seq[engine]++;
	cv_broadcast(&st->is_job_cv);
	mutex_exit(&st->is_job_lock);
}

static uint_t
igfx_intr_handler(caddr_t arg1, caddr_t arg2)
{
	igfx_state_t *st = (igfx_state_t *)arg1;
	uint32_t iir[IGFX_GT_IRQ_BANK_COUNT];
	uint32_t e;
	uint32_t bank;
	uint32_t mask;
	uint32_t iter;
	boolean_t claimed = B_FALSE;

	(void) arg2;
	/*
	 * Re-read and clear in a bounded loop.  A new engine interrupt can
	 * assert between the IIR read and the write-to-clear; if that leaves
	 * the master IRQ asserted, the MSI edge has already been consumed and
	 * no second handler invocation arrives.  Re-reading catches those
	 * bits in the same handler.
	 */
	for (iter = 0; iter < 32; iter++) {
		boolean_t any = B_FALSE;

		(void) memset(iir, 0, sizeof (iir));
		for (bank = 0; bank < IGFX_GT_IRQ_BANK_COUNT; bank++) {
			if (igfx_gt_irq_bank_mask(bank) == 0)
				continue;
			iir[bank] = igfx_mmio_read32(st,
			    IGFX_GEN8_GT_IIR(bank));
		}
		for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
			const igfx_engine_info_t *info =
			    &igfx_engine_info_table[e];

			bank = info->iei_irq_bank;
			mask = info->iei_irq_bit;
			if (bank < IGFX_GT_IRQ_BANK_COUNT &&
			    (iir[bank] & mask) != 0) {
				claimed = B_TRUE;
				any = B_TRUE;
			}
		}
		if (!any)
			break;
		/*
		 * Clear status before dispatching the per-engine workers.  A
		 * job waiting for this interrupt cannot complete until a worker
		 * increments its sequence, so clearing first prevents a delayed
		 * status clear from dropping a subsequent job's interrupt.
		 */
		for (bank = 0; bank < IGFX_GT_IRQ_BANK_COUNT; bank++) {
			if (iir[bank] != 0) {
				igfx_mmio_write32(st, IGFX_GEN8_GT_IIR(bank),
				    iir[bank]);
			}
		}
		for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
			const igfx_engine_info_t *info =
			    &igfx_engine_info_table[e];

			bank = info->iei_irq_bank;
			mask = info->iei_irq_bit;
			if (bank >= IGFX_GT_IRQ_BANK_COUNT ||
			    (iir[bank] & mask) == 0)
				continue;
			if (st->is_irq_taskq != NULL) {
				(void) ddi_taskq_dispatch(st->is_irq_taskq,
				    igfx_irq_worker, &st->is_irq_work[e],
				    DDI_NOSLEEP);
			}
		}
	}
	return (claimed ? DDI_INTR_CLAIMED : DDI_INTR_UNCLAIMED);
}

static void
igfx_gt_irq_configure_locked(igfx_state_t *st, boolean_t enable)
{
	uint32_t bank;
	uint32_t mask;

	for (bank = 0; bank < IGFX_GT_IRQ_BANK_COUNT; bank++) {
		mask = igfx_gt_irq_bank_mask(bank);
		if (mask == 0)
			continue;
		if (enable) {
			igfx_gt_irq_clear_bank(st, bank);
			igfx_mmio_write32(st, IGFX_GEN8_GT_IER(bank),
			    mask);
			igfx_mmio_write32(st, IGFX_GEN8_GT_IMR(bank),
			    ~mask);
		} else {
			igfx_mmio_write32(st, IGFX_GEN8_GT_IER(bank), 0);
			igfx_mmio_write32(st, IGFX_GEN8_GT_IMR(bank),
			    0xffffffffU);
			igfx_gt_irq_clear_bank(st, bank);
		}
	}
}

/*
 * Configure interrupt delivery for one engine.  Requires is_gt_lock and
 * forcewake to be held.  Only the target engine's bit is changed so another
 * engine sharing the same GT interrupt bank (BCS and RCS share bank 0) keeps
 * its pending and enabled state intact.
 */
static void
igfx_gt_irq_engine_locked(igfx_state_t *st, uint32_t engine,
    boolean_t enable)
{
	const igfx_engine_info_t *info = igfx_engine_info(engine);
	uint32_t bank;
	uint32_t bit;
	uint32_t ier;
	uint32_t imr;
	uint32_t iir;

	if (info == NULL)
		return;
	bank = info->iei_irq_bank;
	bit = info->iei_irq_bit;
	ier = igfx_mmio_read32(st, IGFX_GEN8_GT_IER(bank));
	imr = igfx_mmio_read32(st, IGFX_GEN8_GT_IMR(bank));
	iir = igfx_mmio_read32(st, IGFX_GEN8_GT_IIR(bank));
	if (enable) {
		if ((iir & bit) != 0)
			igfx_mmio_write32(st, IGFX_GEN8_GT_IIR(bank),
			    iir & bit);
		igfx_mmio_write32(st, IGFX_GEN8_GT_IER(bank), ier | bit);
		igfx_mmio_write32(st, IGFX_GEN8_GT_IMR(bank), imr & ~bit);
	} else {
		igfx_mmio_write32(st, IGFX_GEN8_GT_IER(bank), ier & ~bit);
		igfx_mmio_write32(st, IGFX_GEN8_GT_IMR(bank), imr | bit);
		if ((iir & bit) != 0)
			igfx_mmio_write32(st, IGFX_GEN8_GT_IIR(bank),
			    iir & bit);
	}
	igfx_mmio_write32(st, IGFX_RING_IMR(info->iei_mmio_base),
	    enable ? ~bit : 0xffffffffU);
}

/*
 * Clear the pending GT interrupt bit for one engine.  Requires is_gt_lock
 * and forcewake to be held.
 */
static void
igfx_gt_irq_clear_engine_locked(igfx_state_t *st, uint32_t engine)
{
	const igfx_engine_info_t *info = igfx_engine_info(engine);
	uint32_t iir;

	if (info == NULL)
		return;
	iir = igfx_mmio_read32(st, IGFX_GEN8_GT_IIR(info->iei_irq_bank));
	if ((iir & info->iei_irq_bit) != 0) {
		igfx_mmio_write32(st, IGFX_GEN8_GT_IIR(info->iei_irq_bank),
		    iir & info->iei_irq_bit);
	}
}

static void
igfx_gt_irq_clear_engine(igfx_state_t *st, uint32_t engine)
{
	mutex_enter(&st->is_gt_lock);
	if (igfx_fw_hold_all(st) != 0) {
		mutex_exit(&st->is_gt_lock);
		return;
	}
	igfx_gt_irq_clear_engine_locked(st, engine);
	igfx_fw_release_all(st);
	mutex_exit(&st->is_gt_lock);
}

/* Requires is_gt_lock and forcewake to be held. */
static void
igfx_irq_unmask_gt_locked(igfx_state_t *st)
{
	int i;
	uint32_t bank;

	if (st->is_intr_handle == NULL)
		return;
	for (i = 0; i < (int)IGFX_ENGINE_COUNT; i++) {
		const igfx_engine_info_t *info =
		    &igfx_engine_info_table[i];

		igfx_mmio_write32(st, IGFX_RING_IMR(info->iei_mmio_base),
		    ~info->iei_irq_bit);
	}
	igfx_gt_irq_configure_locked(st, B_TRUE);
	igfx_mmio_write32(st, IGFX_GEN8_MASTER_IRQ,
	    IGFX_GEN8_MASTER_IRQ_CONTROL);
	for (bank = 0; bank < IGFX_GT_IRQ_BANK_COUNT; bank++) {
		if (igfx_gt_irq_bank_mask(bank) != 0)
			(void) igfx_mmio_read32(st,
			    IGFX_GEN8_GT_IIR(bank));
	}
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
	 * Mask and clear display/PCH interrupt sources; only the GT fixed
	 * engine user interrupts are handled by this driver.  A pending
	 * GMBUS/display interrupt would otherwise be delivered as an
	 * unclaimed MSI and can interfere with GT interrupt delivery.
	 */
	igfx_mmio_write32(st, IGFX_DEIMR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_DEIIR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_DEIER, 0);
	igfx_mmio_write32(st, IGFX_SDEIMR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_SDEIIR, 0xffffffffU);
	igfx_mmio_write32(st, IGFX_SDEIER, 0);
	mutex_enter(&st->is_gt_lock);
	igfx_irq_unmask_gt_locked(st);
	mutex_exit(&st->is_gt_lock);
	igfx_fw_release_all(st);
	return (0);
}

static void
igfx_irq_mask_engine(igfx_state_t *st, uint32_t engine)
{
	if (st->is_intr_handle == NULL)
		return;
	mutex_enter(&st->is_gt_lock);
	if (igfx_fw_hold_all(st) != 0) {
		mutex_exit(&st->is_gt_lock);
		return;
	}
	igfx_gt_irq_engine_locked(st, engine, B_FALSE);
	igfx_fw_release_all(st);
	mutex_exit(&st->is_gt_lock);
}

static void
igfx_irq_mask_gt(igfx_state_t *st)
{
	int i;

	if (st->is_intr_handle == NULL)
		return;
	mutex_enter(&st->is_gt_lock);
	if (igfx_fw_hold_all(st) != 0) {
		mutex_exit(&st->is_gt_lock);
		return;
	}
	for (i = 0; i < (int)IGFX_ENGINE_COUNT; i++) {
		const igfx_engine_info_t *info =
		    &igfx_engine_info_table[i];

		igfx_mmio_write32(st, IGFX_RING_IMR(info->iei_mmio_base),
		    0xffffffffU);
	}
	igfx_gt_irq_configure_locked(st, B_FALSE);
	igfx_fw_release_all(st);
	mutex_exit(&st->is_gt_lock);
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
	mutex_enter(&st->is_gt_lock);
	for (i = 0; i < (int)IGFX_ENGINE_COUNT; i++) {
		const igfx_engine_info_t *info =
		    &igfx_engine_info_table[i];

		igfx_mmio_write32(st, IGFX_RING_IMR(info->iei_mmio_base),
		    0xffffffffU);
	}
	igfx_gt_irq_configure_locked(st, B_FALSE);
	mutex_exit(&st->is_gt_lock);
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

static boolean_t
igfx_other_engine_busy(igfx_state_t *st, uint32_t engine)
{
	boolean_t busy;

	mutex_enter(&st->is_job_lock);
	busy = (st->is_engine_busy_mask & ~(1U << engine)) != 0;
	mutex_exit(&st->is_job_lock);
	return (busy);
}

static uint32_t
igfx_event_reason_code(const char *reason)
{
	if (reason == NULL)
		return (GDI_ROLE_REASON_OPERATOR);
	if (strstr(reason, "timeout") != NULL)
		return (GDI_ROLE_REASON_TIMEOUT);
	if (strstr(reason, "stop") != NULL)
		return (GDI_ROLE_REASON_ENGINE_STOP_FAILED);
	if (strstr(reason, "test") != NULL)
		return (GDI_ROLE_REASON_TEST_FAULT);
	if (strstr(reason, "firmware") != NULL)
		return (GDI_ROLE_REASON_FIRMWARE_DEGRADED);
	if (strstr(reason, "reset") != NULL)
		return (GDI_ROLE_REASON_RESET_FAILED);
	return (GDI_ROLE_REASON_OPERATOR);
}

static void
igfx_fm_post(igfx_state_t *st, uint32_t role, uint32_t type,
    uint32_t state, uint32_t reason, uint32_t engine)
{
	const char *class;
	uint32_t role32 = role;
	uint32_t instance = (uint32_t)ddi_get_instance(st->is_dip);
	uint32_t reason32 = reason;
	uint32_t engine32 = engine;
	uint64_t reset64 = st->is_reset_count;
	uint64_t fault64 = st->is_fault_count;
	uint64_t seq;
	boolean_t degraded = B_FALSE;
	boolean_t lost = B_FALSE;

	if (!st->is_fm_initialized || !DDI_FM_EREPORT_CAP(st->is_fm_capable))
		return;
	if (reason == GDI_ROLE_REASON_REPEATED_RESET) {
		class = "device.inval_state";
		degraded = B_TRUE;
	} else if (type == GDI_PROVIDER_EVENT_WEDGED) {
		if (reason == GDI_ROLE_REASON_TIMEOUT ||
		    reason == GDI_ROLE_REASON_ENGINE_STOP_FAILED)
			class = "device.stall";
		else
			class = "device.no_response";
		degraded = B_TRUE;
		if (role == GDI_PROVIDER_ROLE_DISPLAY)
			lost = B_TRUE;
	} else if (type == GDI_PROVIDER_EVENT_CONSOLE_RESTORE_FAILED ||
	    (type == GDI_PROVIDER_EVENT_RESET &&
	    reason == GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED)) {
		class = "device.inval_state";
		reason32 = GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED;
		lost = B_TRUE;
	} else if (type == GDI_PROVIDER_EVENT_FIRMWARE_DEGRADED) {
		class = "device.fw_mismatch";
		degraded = B_TRUE;
	} else if (type == GDI_PROVIDER_EVENT_FIRMWARE_RECOVERED) {
		return;
	} else if (type == GDI_PROVIDER_EVENT_RESET &&
	    state == GDI_ROLE_STATE_ONLINE) {
		if (st->is_fm_service_degraded) {
			st->is_fm_service_degraded = B_FALSE;
			ddi_fm_service_impact(st->is_dip, DDI_SERVICE_RESTORED);
		}
		return;
	} else {
		return;
	}
	seq = ++st->is_fm_event_seq;
	ddi_fm_ereport_post(st->is_dip, class, 0, DDI_NOSLEEP,
	    FM_VERSION, DATA_TYPE_UINT8, FM_EREPORT_VERS0,
	    "gfx-provider-role", DATA_TYPE_UINT32, role32,
	    "gfx-provider-name", DATA_TYPE_STRING, st->is_name,
	    "gfx-provider-instance", DATA_TYPE_UINT32, instance,
	    "gfx-reason", DATA_TYPE_UINT32, reason32,
	    "gfx-engine", DATA_TYPE_UINT32, engine32,
	    "gfx-reset-count", DATA_TYPE_UINT64, reset64,
	    "gfx-fault-count", DATA_TYPE_UINT64, fault64,
	    "gfx-event-sequence", DATA_TYPE_UINT64, seq,
	    NULL);
	if (degraded || lost) {
		st->is_fm_service_degraded = B_TRUE;
		ddi_fm_service_impact(st->is_dip,
		    lost ? DDI_SERVICE_LOST : DDI_SERVICE_DEGRADED);
	}
}

static void
igfx_event_deliver(igfx_state_t *st, const gdi_provider_event_t *ev)
{
	int error;
	hrtime_t now;

	if (ev->gpe_role == GDI_PROVIDER_ROLE_ACCEL) {
		error = gdi_accel_provider_event(&st->is_accel_provider, ev);
	} else if (ev->gpe_role == GDI_PROVIDER_ROLE_DISPLAY) {
		error = gdi_display_provider_event(&st->is_display_provider,
		    ev);
	} else {
		return;
	}
	if (error != 0 && error != ENXIO)
		cmn_err(CE_WARN, "igfx: provider event type=%u failed rc=%d",
		    ev->gpe_type, error);

	if (ev->gpe_type == GDI_PROVIDER_EVENT_RESET) {
		now = gethrtime();
		if (st->is_fm_reset_window_ns == 0 ||
		    now - st->is_fm_reset_window_ns >
		    (hrtime_t)60 * 1000000000LL) {
			st->is_fm_reset_window_ns = now;
			st->is_fm_reset_window_count = 0;
		}
		st->is_fm_reset_window_count++;
		if (st->is_fm_reset_window_count == 3)
			igfx_fm_post(st, ev->gpe_role, ev->gpe_type,
			    ev->gpe_state, GDI_ROLE_REASON_REPEATED_RESET,
			    ev->gpe_engine);
	}
	igfx_fm_post(st, ev->gpe_role, ev->gpe_type, ev->gpe_state,
	    ev->gpe_reason, ev->gpe_engine);
}

static void
igfx_event_worker(void *arg)
{
	igfx_state_t *st = arg;
	gdi_provider_event_t ev;

	for (;;) {
		mutex_enter(&st->is_event_lock);
		if (st->is_event_count == 0) {
			st->is_event_draining = B_FALSE;
			mutex_exit(&st->is_event_lock);
			break;
		}
		ev = st->is_event_queue[st->is_event_head];
		st->is_event_head = (st->is_event_head + 1) %
		    IGFX_EVENT_QUEUE_MAX;
		st->is_event_count--;
		mutex_exit(&st->is_event_lock);
		if (ev.gpe_type == GDI_PROVIDER_EVENT_CONSOLE_RESTORE_FAILED) {
			boolean_t stale;

			mutex_enter(&st->is_display_lock);
			stale = ev.gpe_object_id != st->is_console_epoch;
			mutex_exit(&st->is_display_lock);
			if (stale)
				continue;
		}
		igfx_event_deliver(st, &ev);
	}
}

static void
igfx_event_start(igfx_state_t *st)
{
	char name[32];
	int instance = ddi_get_instance(st->is_dip);

	if (st->is_event_taskq != NULL)
		return;
	(void) snprintf(name, sizeof (name), "igfx%u_events", instance);
	st->is_event_taskq = ddi_taskq_create(st->is_dip, name, 1,
	    TASKQ_DEFAULTPRI, 0);
	if (st->is_event_taskq == NULL)
		cmn_err(CE_WARN, "igfx: cannot create event taskq");
}

static void
igfx_event_stop(igfx_state_t *st)
{
	if (st->is_event_taskq == NULL)
		return;
	ddi_taskq_wait(st->is_event_taskq);
	ddi_taskq_destroy(st->is_event_taskq);
	st->is_event_taskq = NULL;
}

static void
igfx_event_enqueue_ex(igfx_state_t *st, uint32_t type, uint32_t role,
    uint32_t state, uint32_t reason, uint32_t engine, uint32_t flags,
    uint64_t object_id)
{
	gdi_provider_event_t ev;
	boolean_t dispatch = B_FALSE;

	(void) memset(&ev, 0, sizeof (ev));
	ev.gpe_size = sizeof (ev);
	ev.gpe_version = GDI_PROVIDER_EVENT_VERSION;
	ev.gpe_type = type;
	ev.gpe_role = role;
	ev.gpe_state = state;
	ev.gpe_reason = reason;
	ev.gpe_engine = engine;
	ev.gpe_flags = flags;
	ev.gpe_object_id = object_id;
	mutex_enter(&st->is_event_lock);
	if (st->is_event_taskq == NULL ||
	    st->is_event_count >= IGFX_EVENT_QUEUE_MAX) {
		st->is_event_dropped++;
		mutex_exit(&st->is_event_lock);
		return;
	}
	st->is_event_queue[st->is_event_tail] = ev;
	st->is_event_tail = (st->is_event_tail + 1) %
	    IGFX_EVENT_QUEUE_MAX;
	st->is_event_count++;
	if (!st->is_event_draining) {
		st->is_event_draining = B_TRUE;
		dispatch = B_TRUE;
	}
	mutex_exit(&st->is_event_lock);
	if (dispatch && ddi_taskq_dispatch(st->is_event_taskq,
	    igfx_event_worker, st, DDI_NOSLEEP) != DDI_SUCCESS) {
		mutex_enter(&st->is_event_lock);
		st->is_event_draining = B_FALSE;
		st->is_event_dropped++;
		mutex_exit(&st->is_event_lock);
	}
}

static void
igfx_event_enqueue(igfx_state_t *st, uint32_t type, uint32_t role,
    uint32_t state, uint32_t reason, uint32_t engine, uint32_t flags)
{
	igfx_event_enqueue_ex(st, type, role, state, reason, engine, flags, 0);
}

static void
igfx_mark_wedged_flags(igfx_state_t *st, uint32_t engine, const char *reason,
    uint32_t event_flags)
{
	boolean_t was_wedged;
	boolean_t other_busy = B_FALSE;

	mutex_enter(&st->is_job_lock);
	was_wedged = st->is_wedged;
	st->is_wedged = B_TRUE;
	st->is_wedged_ns = gethrtime();
	st->is_wedged_engine = engine;
	(void) strlcpy(st->is_wedged_reason, reason,
	    sizeof (st->is_wedged_reason));
	if (engine < IGFX_ENGINE_COUNT)
		st->is_engine_faulted[engine] = B_TRUE;
	mutex_exit(&st->is_job_lock);
	IGFX_SDT4(engine__fault, engine, igfx_event_reason_code(reason),
	    st->is_fault_count, st->is_reset_count);
	IGFX_SDT5(engine__wedge, engine, igfx_event_reason_code(reason),
	    st->is_fault_count, st->is_reset_count, event_flags);

	if (engine < IGFX_ENGINE_COUNT) {
		other_busy = igfx_other_engine_busy(st, engine);
		/*
		 * Mask only the failed engine's interrupt source so healthy
		 * engines sharing the GT interrupt controller can continue to
		 * complete their active jobs.  Leave RC6 alone while another
		 * engine is active; the provider-wide reset path handles it.
		 */
		igfx_irq_mask_engine(st, engine);
		if (!other_busy)
			igfx_rc6_disarm(st);
	} else {
		/*
		 * Provider-wide failure: mask all engine interrupts so a stuck
		 * source cannot storm the MSI vector during cleanup/recovery,
		 * and disarm RC6 so a wedged engine is not power-gated.
		 */
		igfx_irq_mask_gt(st);
		igfx_rc6_disarm(st);
	}
	if (!was_wedged) {
		mutex_enter(&st->is_job_lock);
		st->is_wedge_count++;
		mutex_exit(&st->is_job_lock);
		cmn_err(CE_WARN, "igfx: accelerator wedged: %s", reason);
	}
	igfx_event_enqueue(st, GDI_PROVIDER_EVENT_WEDGED,
	    GDI_PROVIDER_ROLE_ACCEL, GDI_ROLE_STATE_WEDGED,
	    igfx_event_reason_code(reason), engine, event_flags);
}

static void
igfx_mark_wedged(igfx_state_t *st, uint32_t engine, const char *reason)
{
	igfx_mark_wedged_flags(st, engine, reason,
	    GDI_PROVIDER_EVENT_FLAG_NONE);
}

/* Requires is_gt_lock and forcewake to be held. */
static int
igfx_engine_reset_gt_locked(igfx_state_t *st, uint32_t engine,
    boolean_t global)
{
	const igfx_engine_info_t *info = igfx_engine_info(engine);
	uint32_t base;
	uint32_t val;
	boolean_t fail_once;
	boolean_t other_busy;
	int i;

	if (info == NULL)
		return (-1);
	base = info->iei_mmio_base;
	mutex_enter(&st->is_job_lock);
	fail_once = st->is_fault_reset_once[engine];
	if (fail_once)
		st->is_fault_reset_once[engine] = B_FALSE;
	other_busy = !global &&
	    ((st->is_engine_busy_mask & ~(1U << engine)) != 0);
	mutex_exit(&st->is_job_lock);
	if (fail_once) {
		cmn_err(CE_WARN, "igfx: injected %s reset failure",
		    info->iei_label);
		IGFX_SDT4(engine__reset, engine, 1U, st->is_reset_count,
		    global ? 1U : 0U);
		return (-1);
	}
	if (st->is_rc6_armed && !other_busy)
		igfx_rc6_disarm_locked(st);
	igfx_mmio_write32(st, IGFX_GEN6_GDRST, info->iei_reset_bit);
	for (i = 0; i < 1000; i++) {
		val = igfx_mmio_read32(st, IGFX_GEN6_GDRST);
		if ((val & info->iei_reset_bit) == 0) {
			igfx_mmio_write32(st, IGFX_RING_EIR(base),
			    0xffffffffU);
			igfx_mmio_write32(st, IGFX_RING_EMR(base),
			    ~(uint32_t)1);
			igfx_gt_irq_clear_engine_locked(st, engine);
			if (st->is_rc6_enabled && !other_busy)
				(void) igfx_rc6_arm_locked(st);
			(void) igfx_firmware_health(st);
			IGFX_SDT4(engine__reset, engine, 0U,
			    st->is_reset_count, global ? 1U : 0U);
			return (0);
		}
		drv_usecwait(100);
	}
	cmn_err(CE_WARN, "igfx: %s reset timeout gdrst=0x%x",
	    info->iei_label, igfx_mmio_read32(st, IGFX_GEN6_GDRST));
	IGFX_SDT4(engine__reset, engine, 2U, st->is_reset_count,
	    global ? 1U : 0U);
	return (-1);
}

/* Requires the target engine lock to be held. */
static int
igfx_engine_reset_locked(igfx_state_t *st, uint32_t engine)
{
	int rc;

	mutex_enter(&st->is_gt_lock);
	if (igfx_fw_hold_all(st) != 0) {
		mutex_exit(&st->is_gt_lock);
		return (-1);
	}
	rc = igfx_engine_reset_gt_locked(st, engine, B_FALSE);
	igfx_fw_release_all(st);
	mutex_exit(&st->is_gt_lock);
	return (rc);
}

/* Requires the target engine lock, is_gt_lock and forcewake. */
static int
igfx_engine_stop_gt_locked(igfx_state_t *st, uint32_t engine,
    boolean_t global)
{
	const igfx_engine_info_t *info = igfx_engine_info(engine);
	uint32_t base;
	int i;

	if (info == NULL)
		return (-1);
	base = info->iei_mmio_base;
	igfx_mmio_write32(st, IGFX_RING_MI_MODE(base),
	    IGFX_MASKED_ENABLE(IGFX_RING_STOP));
	for (i = 0; i < 10000; i++) {
		if ((igfx_mmio_read32(st, IGFX_RING_MI_MODE(base)) &
		    IGFX_RING_MODE_IDLE) != 0)
			return (0);
		drv_usecwait(10);
	}
	cmn_err(CE_WARN,
	    "igfx: %s did not stop mi_mode=0x%x head=0x%x tail=0x%x",
	    info->iei_label,
	    igfx_mmio_read32(st, IGFX_RING_MI_MODE(base)),
	    igfx_mmio_read32(st, IGFX_RING_HEAD(base)),
	    igfx_mmio_read32(st, IGFX_RING_TAIL(base)));
	if (igfx_engine_reset_gt_locked(st, engine, global) == 0) {
		cmn_err(CE_WARN, "igfx: %s reset recovered engine",
		    info->iei_label);
		return (0);
	}
	return (-1);
}

/* Requires the target engine lock to be held. */
static int
igfx_engine_stop_locked(igfx_state_t *st, uint32_t engine)
{
	int rc;

	mutex_enter(&st->is_gt_lock);
	if (igfx_fw_hold_all(st) != 0) {
		mutex_exit(&st->is_gt_lock);
		return (-1);
	}
	rc = igfx_engine_stop_gt_locked(st, engine, B_FALSE);
	igfx_fw_release_all(st);
	mutex_exit(&st->is_gt_lock);
	return (rc);
}

#define	IGFX_JOB_STAGE_NONE		0U
#define	IGFX_JOB_STAGE_QUEUED		1U
#define	IGFX_JOB_STAGE_ENGINE_WAIT	2U
#define	IGFX_JOB_STAGE_STUCK_WAIT	3U
#define	IGFX_JOB_STAGE_RUN_PREP		4U
#define	IGFX_JOB_STAGE_SCRATCH_ALLOC	5U
#define	IGFX_JOB_STAGE_BO_BIND		6U
#define	IGFX_JOB_STAGE_FW_HOLD		7U
#define	IGFX_JOB_STAGE_GGTT_MAP		8U
#define	IGFX_JOB_STAGE_ENGINE_STOP_PRE	9U
#define	IGFX_JOB_STAGE_RING_BUILD	10U
#define	IGFX_JOB_STAGE_SUBMIT		11U
#define	IGFX_JOB_STAGE_WAIT_IRQ		12U
#define	IGFX_JOB_STAGE_WAIT_POLL	13U
#define	IGFX_JOB_STAGE_FAULT_DETECT	14U
#define	IGFX_JOB_STAGE_FAULT_RESET	15U
#define	IGFX_JOB_STAGE_TIMEOUT_RESET	16U
#define	IGFX_JOB_STAGE_ENGINE_STOP_POST	17U
#define	IGFX_JOB_STAGE_CLEANUP		18U
#define	IGFX_JOB_STAGE_DONE		19U
static const char *
igfx_job_stage_name(uint32_t stage)
{
	switch (stage) {
	case IGFX_JOB_STAGE_QUEUED:
		return ("queued");
	case IGFX_JOB_STAGE_ENGINE_WAIT:
		return ("engine-wait");
	case IGFX_JOB_STAGE_STUCK_WAIT:
		return ("stuck-wait");
	case IGFX_JOB_STAGE_RUN_PREP:
		return ("run-prep");
	case IGFX_JOB_STAGE_SCRATCH_ALLOC:
		return ("scratch-alloc");
	case IGFX_JOB_STAGE_BO_BIND:
		return ("bo-bind");
	case IGFX_JOB_STAGE_FW_HOLD:
		return ("fw-hold");
	case IGFX_JOB_STAGE_GGTT_MAP:
		return ("ggtt-map");
	case IGFX_JOB_STAGE_ENGINE_STOP_PRE:
		return ("engine-stop-pre");
	case IGFX_JOB_STAGE_RING_BUILD:
		return ("ring-build");
	case IGFX_JOB_STAGE_SUBMIT:
		return ("submit");
	case IGFX_JOB_STAGE_WAIT_IRQ:
		return ("wait-irq");
	case IGFX_JOB_STAGE_WAIT_POLL:
		return ("wait-poll");
	case IGFX_JOB_STAGE_FAULT_DETECT:
		return ("fault-detect");
	case IGFX_JOB_STAGE_FAULT_RESET:
		return ("fault-reset");
	case IGFX_JOB_STAGE_TIMEOUT_RESET:
		return ("timeout-reset");
	case IGFX_JOB_STAGE_ENGINE_STOP_POST:
		return ("engine-stop-post");
	case IGFX_JOB_STAGE_CLEANUP:
		return ("cleanup");
	case IGFX_JOB_STAGE_DONE:
		return ("done");
	default:
		return ("none");
	}
}

static void
igfx_job_stage(igfx_job_t *job, uint32_t stage)
{
	igfx_state_t *st;

	if (job == NULL || job->ij_state == NULL)
		return;
	st = job->ij_state;
	mutex_enter(&st->is_job_lock);
	job->ij_stage = stage;
	job->ij_stage_ns = gethrtime();
	mutex_exit(&st->is_job_lock);
}

typedef struct igfx_watchdog_job {
	uint64_t	wdj_id;
	uint32_t	wdj_engine;
	uint32_t	wdj_flags;
	uint32_t	wdj_stage;
	boolean_t	wdj_canceled;
	boolean_t	wdj_suspend;
	hrtime_t	wdj_stage_ns;
} igfx_watchdog_job_t;

static uint32_t
igfx_watchdog_lock_mask(igfx_state_t *st)
{
	uint32_t mask = 0;
	uint32_t e;

	for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
		if (mutex_tryenter(&st->is_engine_lock[e]))
			mutex_exit(&st->is_engine_lock[e]);
		else
			mask |= 1U << e;
	}
	if (mutex_tryenter(&st->is_gt_lock))
		mutex_exit(&st->is_gt_lock);
	else
		mask |= 1U << 4;
	if (mutex_tryenter(&st->is_fw_lock))
		mutex_exit(&st->is_fw_lock);
	else
		mask |= 1U << 5;
	if (mutex_tryenter(&st->is_vm_lock))
		mutex_exit(&st->is_vm_lock);
	else
		mask |= 1U << 6;
	if (mutex_tryenter(&st->is_ggtt_lock))
		mutex_exit(&st->is_ggtt_lock);
	else
		mask |= 1U << 7;
	return (mask);
}

static void
igfx_watchdog_check(igfx_state_t *st)
{
	igfx_watchdog_job_t jobs[8];
	igfx_job_t *job;
	uint32_t busy_mask = 0;
	uint32_t irq_seq[IGFX_ENGINE_COUNT] = { 0 };
	uint32_t fault_count = 0;
	uint32_t reset_count = 0;
	uint32_t wedged_engine = IGFX_ENGINE_NONE;
	uint32_t njob = 0;
	uint32_t locks;
	uint32_t e;
	boolean_t wedged = B_FALSE;
	boolean_t suspended = B_FALSE;
	boolean_t irq_active = B_FALSE;
	boolean_t job_lock_busy = B_FALSE;
	boolean_t log_wedged = B_FALSE;
	char reason[64] = "";
	hrtime_t now = gethrtime();
	hrtime_t wedged_ns = 0;
	hrtime_t log_ns = 0;

	if (mutex_tryenter(&st->is_job_lock)) {
		busy_mask = st->is_engine_busy_mask;
		for (e = 0; e < IGFX_ENGINE_COUNT; e++)
			irq_seq[e] = st->is_irq_seq[e];
		fault_count = st->is_fault_count;
		reset_count = st->is_reset_count;
		wedged = st->is_wedged;
		wedged_ns = st->is_wedged_ns;
		wedged_engine = st->is_wedged_engine;
		suspended = st->is_suspended;
		irq_active = st->is_irq_active;
		(void) strlcpy(reason, st->is_wedged_reason,
		    sizeof (reason));
		log_ns = st->is_watchdog_log_ns;
		for (job = list_head(&st->is_jobs); job != NULL &&
		    njob < (uint32_t)(sizeof (jobs) / sizeof (jobs[0]));
		    job = list_next(&st->is_jobs, job)) {
			if (job->ij_stage == IGFX_JOB_STAGE_DONE ||
			    now - job->ij_stage_ns <
			    (hrtime_t)3 * 1000000000LL)
				continue;
			if (job->ij_watchdog_stage == job->ij_stage &&
			    now - job->ij_watchdog_ns <
			    (hrtime_t)5 * 1000000000LL)
				continue;
			jobs[njob].wdj_id = job->ij_job_id;
			jobs[njob].wdj_engine = job->ij_engine;
			jobs[njob].wdj_flags = job->ij_flags;
			jobs[njob].wdj_stage = job->ij_stage;
			jobs[njob].wdj_canceled = job->ij_canceled;
			jobs[njob].wdj_suspend = job->ij_suspend_cancel;
			jobs[njob].wdj_stage_ns = job->ij_stage_ns;
			njob++;
			job->ij_watchdog_stage = job->ij_stage;
			job->ij_watchdog_ns = now;
		}
		if (wedged && wedged_ns != 0 &&
		    now - wedged_ns >= (hrtime_t)3 * 1000000000LL &&
		    now - log_ns >= (hrtime_t)5 * 1000000000LL) {
			st->is_watchdog_log_ns = now;
			log_wedged = B_TRUE;
		}
		mutex_exit(&st->is_job_lock);
	} else {
		job_lock_busy = B_TRUE;
	}

	if (!job_lock_busy && njob == 0 && !log_wedged)
		return;

	locks = igfx_watchdog_lock_mask(st);
	if (job_lock_busy) {
		cmn_err(CE_WARN,
		    "igfx: watchdog: job_lock busy locks=0x%x", locks);
	}
	if (log_wedged) {
		cmn_err(CE_WARN,
		    "igfx: watchdog: wedged engine=%u reason=%s busy=0x%x "
		    "irq_seq=%u/%u/%u/%u fault=%u reset=%u suspended=%d "
		    "irq_active=%d locks=0x%x",
		    wedged_engine, reason, busy_mask, irq_seq[0],
		    irq_seq[1], irq_seq[2], irq_seq[3], fault_count,
		    reset_count, suspended, irq_active, locks);
	}
	for (e = 0; e < njob; e++) {
		cmn_err(CE_WARN,
		    "igfx: watchdog: job %llu engine=%u flags=0x%x "
		    "stage=%s(%u) stage_ms=%llu canceled=%d suspend=%d "
		    "busy=0x%x irq_seq=%u/%u/%u/%u wedged=%d suspended=%d "
		    "irq_active=%d fault=%u reset=%u locks=0x%x",
		    (u_longlong_t)jobs[e].wdj_id, jobs[e].wdj_engine,
		    jobs[e].wdj_flags,
		    igfx_job_stage_name(jobs[e].wdj_stage),
		    jobs[e].wdj_stage,
		    (u_longlong_t)((now - jobs[e].wdj_stage_ns) /
		    1000000ULL),
		    jobs[e].wdj_canceled, jobs[e].wdj_suspend,
		    busy_mask, irq_seq[0], irq_seq[1], irq_seq[2],
		    irq_seq[3], wedged, suspended, irq_active,
		    fault_count, reset_count, locks);
	}
}

static void
igfx_watchdog_worker(void *arg)
{
	igfx_state_t *st = arg;

	for (;;) {
		mutex_enter(&st->is_watchdog_lock);
		if (st->is_watchdog_stop) {
			mutex_exit(&st->is_watchdog_lock);
			break;
		}
		(void) cv_reltimedwait(&st->is_watchdog_cv,
		    &st->is_watchdog_lock, drv_usectohz(2000000),
		    TR_CLOCK_TICK);
		if (st->is_watchdog_stop) {
			mutex_exit(&st->is_watchdog_lock);
			break;
		}
		mutex_exit(&st->is_watchdog_lock);
		igfx_watchdog_check(st);
	}
}

static void
igfx_watchdog_start(igfx_state_t *st)
{
	char name[32];
	int instance = ddi_get_instance(st->is_dip);

	if (st->is_watchdog_taskq != NULL)
		return;
	(void) snprintf(name, sizeof (name), "igfx%u_watchdog", instance);
	st->is_watchdog_stop = B_FALSE;
	st->is_watchdog_taskq = ddi_taskq_create(st->is_dip, name, 1,
	    TASKQ_DEFAULTPRI, 0);
	if (st->is_watchdog_taskq == NULL) {
		cmn_err(CE_WARN, "igfx: cannot create watchdog taskq");
		return;
	}
	if (ddi_taskq_dispatch(st->is_watchdog_taskq,
	    igfx_watchdog_worker, st, DDI_NOSLEEP) != DDI_SUCCESS) {
		cmn_err(CE_WARN, "igfx: cannot start watchdog worker");
		ddi_taskq_destroy(st->is_watchdog_taskq);
		st->is_watchdog_taskq = NULL;
	}
}

static void
igfx_watchdog_stop(igfx_state_t *st)
{
	if (st->is_watchdog_taskq == NULL)
		return;
	mutex_enter(&st->is_watchdog_lock);
	st->is_watchdog_stop = B_TRUE;
	cv_signal(&st->is_watchdog_cv);
	mutex_exit(&st->is_watchdog_lock);
	ddi_taskq_wait(st->is_watchdog_taskq);
	ddi_taskq_destroy(st->is_watchdog_taskq);
	st->is_watchdog_taskq = NULL;
}

static int
igfx_accel_reset(void *arg, uint32_t flags)
{
	igfx_state_t *st = arg;
	igfx_job_t *job;
	uint32_t e;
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
		igfx_event_enqueue(st, GDI_PROVIDER_EVENT_RESET,
		    GDI_PROVIDER_ROLE_ACCEL, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_RESET_FAILED, IGFX_ENGINE_NONE,
		    GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
		igfx_mark_wedged_flags(st, IGFX_ENGINE_NONE,
		    "test reset failure", GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
		return (EIO);
	}
	/*
	 * Serialize reset against all job workers.  Cancellation above wakes
	 * active waits so each worker releases its engine lock before this
	 * reset touches the engines.  Acquire engine locks in fixed order.
	 */
	for (e = 0; e < IGFX_ENGINE_COUNT; e++)
		mutex_enter(&st->is_engine_lock[e]);
	mutex_enter(&st->is_gt_lock);
	if (igfx_fw_hold_all(st) != 0) {
		mutex_exit(&st->is_gt_lock);
		for (e = IGFX_ENGINE_COUNT; e > 0; e--)
			mutex_exit(&st->is_engine_lock[e - 1]);
		igfx_event_enqueue(st, GDI_PROVIDER_EVENT_RESET,
		    GDI_PROVIDER_ROLE_ACCEL, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_RESET_FAILED, IGFX_ENGINE_NONE,
		    GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
		igfx_mark_wedged_flags(st, IGFX_ENGINE_NONE,
		    "forcewake failed during reset",
		    GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
		return (EIO);
	}
	rc = 0;
	for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
		rc = igfx_engine_reset_gt_locked(st, e, B_TRUE);
		if (rc != 0)
			break;
	}
	if (rc == 0)
		igfx_irq_unmask_gt_locked(st);
	igfx_fw_release_all(st);
	mutex_exit(&st->is_gt_lock);
	for (e = IGFX_ENGINE_COUNT; e > 0; e--)
		mutex_exit(&st->is_engine_lock[e - 1]);
	if (rc != 0) {
		igfx_event_enqueue(st, GDI_PROVIDER_EVENT_RESET,
		    GDI_PROVIDER_ROLE_ACCEL, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_RESET_FAILED, IGFX_ENGINE_NONE,
		    GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
		igfx_mark_wedged_flags(st, IGFX_ENGINE_NONE,
		    "engine reset failed", GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
		return (EIO);
	}
	mutex_enter(&st->is_job_lock);
	st->is_wedged = B_FALSE;
	st->is_wedged_ns = 0;
	st->is_wedged_engine = IGFX_ENGINE_NONE;
	st->is_wedged_reason[0] = '\0';
	for (e = 0; e < IGFX_ENGINE_COUNT; e++)
		st->is_engine_faulted[e] = B_FALSE;
	st->is_reset_count++;
	cmn_err(CE_NOTE, "igfx: accelerator reset ok count=%u faults=%u",
	    st->is_reset_count, st->is_fault_count);
	mutex_exit(&st->is_job_lock);
	igfx_event_enqueue(st, GDI_PROVIDER_EVENT_RESET,
	    GDI_PROVIDER_ROLE_ACCEL, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, IGFX_ENGINE_NONE,
	    GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
	return (0);
}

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
	/*
	 * Only the first 1 GiB of the GGTT has a decodable PTE table on this
	 * platform; reads and writes beyond that window are unreliable, so
	 * never allocate there.
	 */
	if (pages > (1ULL << 18))
		pages = 1ULL << 18;
	if (pages <= 2 * (uint64_t)IGFX_GGTT_GUARD_PAGES)
		return (0);
	return ((uint32_t)pages);
}

static boolean_t
igfx_ggtt_console_reserved(igfx_state_t *st, uint32_t page)
{
	uint32_t base;
	uint32_t pages;

	if (!st->is_console_state_captured || st->is_display_surf_pages == 0)
		return (B_FALSE);
	base = st->is_display_surf / PAGESIZE;
	pages = st->is_display_surf_pages;
	if (base >= st->is_ggtt_pages || pages > st->is_ggtt_pages - base)
		return (B_FALSE);
	return (page >= base && page < base + pages);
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

#define	IGFX_GGTT_SCAN_BUCKET	8192U

static void
igfx_ggtt_scan(igfx_state_t *st, uint8_t *used, uint32_t total,
    uint32_t *used_count, uint32_t *dense_end_out)
{
	uint32_t i;
	uint32_t count = 0;
	uint32_t dense_end = 0;

	for (i = 0; i < total; i++) {
		uint32_t off = IGFX_GGTT_PTE_OFFSET +
		    i * (uint32_t)sizeof (uint64_t);
		uint64_t pte = igfx_ggtt_read64(st, off);

		if ((pte & IGFX_GGTT_PAGE_PRESENT) != 0) {
			igfx_ggtt_set_used(used, i);
			count++;
		}
	}
	/*
	 * After firmware handoff, PTE slots above the firmware-mapped
	 * region are not guaranteed to read as zero; on this platform the
	 * undecoded table area returns random data whose present bit is
	 * set about half the time.  Real firmware mappings form a dense
	 * prefix at the bottom of the table (the stolen-memory map,
	 * including the console framebuffer surface).  Detect that dense
	 * prefix and treat only it as occupied; the rest of the managed
	 * table is untracked space the firmware left untouched, and prior
	 * validated runs have already used it for job staging.
	 */
	for (i = 0; i + IGFX_GGTT_SCAN_BUCKET <= total;
	    i += IGFX_GGTT_SCAN_BUCKET) {
		uint32_t present = 0;
		uint32_t j;

		for (j = 0; j < IGFX_GGTT_SCAN_BUCKET; j++) {
			if (igfx_ggtt_page_used(used, i + j))
				present++;
		}
		if (present < IGFX_GGTT_SCAN_BUCKET -
		    IGFX_GGTT_SCAN_BUCKET / 16)
			break;
		dense_end = i + IGFX_GGTT_SCAN_BUCKET;
	}
	if (dense_end != 0) {
		for (i = dense_end; i < total; i++) {
			if (igfx_ggtt_page_used(used, i)) {
				igfx_ggtt_clear_used(used, i);
				count--;
			}
		}
	}
	if (st->is_console_state_captured && st->is_display_surf_pages != 0) {
		uint32_t base = st->is_display_surf / PAGESIZE;
		uint32_t end = base + st->is_display_surf_pages;

		if (base < total && end > base) {
			if (end > total)
				end = total;
			for (i = base; i < end; i++) {
				if (!igfx_ggtt_page_used(used, i)) {
					igfx_ggtt_set_used(used, i);
					count++;
				}
			}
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
	*dense_end_out = dense_end;
}

static int
igfx_ggtt_ensure_init(igfx_state_t *st)
{
	uint32_t total;
	uint32_t used_count = 0;
	uint32_t dense_end = 0;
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
	igfx_ggtt_scan(st, used, total, &used_count, &dense_end);

	mutex_enter(&st->is_ggtt_lock);
	if (!st->is_ggtt_ready) {
		st->is_ggtt_used = used;
		st->is_ggtt_pages = total;
		st->is_ggtt_ready = B_TRUE;
		used = NULL;
		cmn_err(CE_NOTE,
		    "igfx: ggtt allocator pages=%u reserved=%u dense=%u",
		    total, used_count, dense_end);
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

		if (igfx_ggtt_page_used(st->is_ggtt_used, i) ||
		    igfx_ggtt_console_reserved(st, i)) {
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

		/*
		 * Saved so the slot can be restored on unmap.  Slots outside
		 * the dense firmware-mapped prefix may hold stale or
		 * undecoded values; the allocator bitmap is authoritative.
		 */
		saved[i] = igfx_ggtt_read64(st, off);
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

static int
igfx_scratch_alloc(igfx_state_t *st, size_t size, igfx_scratch_t *scratch)
{
	uint64_t pages[IGFX_ENGINE_SCRATCH_MAX_PAGES];
	uint32_t count;
	size_t aligned;
	uintptr_t raw;
	int rc;

	(void) memset(scratch, 0, sizeof (*scratch));
	if (size == 0 || (size & (PAGESIZE - 1)) != 0 ||
	    size > (size_t)IGFX_ENGINE_SCRATCH_MAX_PAGES * PAGESIZE)
		return (-1);
	aligned = size;
	scratch->isc_alloc_size = aligned + PAGESIZE;
	scratch->isc_alloc = kmem_zalloc(scratch->isc_alloc_size, KM_SLEEP);
	if (scratch->isc_alloc == NULL) {
		(void) memset(scratch, 0, sizeof (*scratch));
		return (-1);
	}
	raw = (uintptr_t)scratch->isc_alloc;
	raw = (raw + PAGESIZE - 1U) & ~(uintptr_t)(PAGESIZE - 1U);
	scratch->isc_vaddr = (uint8_t *)raw;
	scratch->isc_size = aligned;
	count = (uint32_t)(aligned / PAGESIZE);
	rc = igfx_dma_bind_pages_flags_max(st,
	    (caddr_t)scratch->isc_vaddr, aligned, &scratch->isc_dma,
	    pages, &count, B_TRUE, IGFX_ENGINE_SCRATCH_MAX_PAGES);
	if (rc != 0) {
		kmem_free(scratch->isc_alloc, scratch->isc_alloc_size);
		(void) memset(scratch, 0, sizeof (*scratch));
		return (-1);
	}
	rc = igfx_ggtt_map(st, pages, count, &scratch->isc_ggtt);
	if (rc != 0) {
		igfx_dma_map_free(&scratch->isc_dma);
		kmem_free(scratch->isc_alloc, scratch->isc_alloc_size);
		(void) memset(scratch, 0, sizeof (*scratch));
		return (-1);
	}
	scratch->isc_mapped = B_TRUE;
	return (0);
}

static void
igfx_scratch_free(igfx_state_t *st, igfx_scratch_t *scratch)
{
	if (scratch->isc_mapped) {
		igfx_ggtt_unmap(st, &scratch->isc_ggtt);
		scratch->isc_mapped = B_FALSE;
	}
	igfx_dma_map_free(&scratch->isc_dma);
	if (scratch->isc_alloc != NULL && scratch->isc_alloc_size != 0)
		kmem_free(scratch->isc_alloc, scratch->isc_alloc_size);
	(void) memset(scratch, 0, sizeof (*scratch));
}

static int
igfx_fw_hold_all(igfx_state_t *st)
{
	int i;

	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0) {
			while (--i >= 0)
				igfx_fw_put(st, i);
			return (-1);
		}
	}
	return (0);
}

static void
igfx_fw_stage_unmap(igfx_state_t *st, igfx_fw_stage_t *stage)
{
	if (stage->ifs_mapped) {
		igfx_ggtt_unmap(st, &stage->ifs_ggtt);
		stage->ifs_mapped = B_FALSE;
	}
	igfx_dma_map_free(&stage->ifs_dma);
	if (stage->ifs_alloc != NULL && stage->ifs_alloc_size != 0)
		kmem_free(stage->ifs_alloc, stage->ifs_alloc_size);
	(void) memset(stage, 0, sizeof (*stage));
}

static int
igfx_fw_stage_alloc(igfx_state_t *st, size_t size, igfx_fw_stage_t *stage)
{
	size_t aligned;
	size_t pages_bytes;
	uint64_t *pages;
	uint32_t count;
	uintptr_t raw_addr;
	int rc;

	(void) memset(stage, 0, sizeof (*stage));
	if (size == 0 ||
	    size > (size_t)IGFX_GGTT_MAX_MAP_PAGES * PAGESIZE)
		return (E2BIG);
	aligned = IGFX_FW_PAGE_ALIGN(size);
	if (aligned == 0 ||
	    aligned > (size_t)IGFX_GGTT_MAX_MAP_PAGES * PAGESIZE)
		return (E2BIG);
	stage->ifs_alloc_size = aligned + PAGESIZE;
	stage->ifs_alloc = kmem_zalloc(stage->ifs_alloc_size, KM_SLEEP);
	if (stage->ifs_alloc == NULL) {
		(void) memset(stage, 0, sizeof (*stage));
		return (ENOMEM);
	}
	raw_addr = (uintptr_t)stage->ifs_alloc;
	raw_addr = (raw_addr + PAGESIZE - 1U) & ~(uintptr_t)(PAGESIZE - 1U);
	stage->ifs_vaddr = (uint8_t *)raw_addr;
	stage->ifs_size = aligned;
	count = (uint32_t)(aligned / PAGESIZE);
	pages_bytes = (size_t)count * sizeof (uint64_t);
	pages = kmem_alloc(pages_bytes, KM_SLEEP);
	if (pages == NULL) {
		kmem_free(stage->ifs_alloc, stage->ifs_alloc_size);
		(void) memset(stage, 0, sizeof (*stage));
		return (ENOMEM);
	}
	rc = igfx_dma_bind_pages_flags_max(st, (caddr_t)stage->ifs_vaddr,
	    aligned, &stage->ifs_dma, pages, &count, B_TRUE,
	    IGFX_GGTT_MAX_MAP_PAGES);
	if (rc != 0) {
		kmem_free(pages, pages_bytes);
		kmem_free(stage->ifs_alloc, stage->ifs_alloc_size);
		(void) memset(stage, 0, sizeof (*stage));
		return (ENOMEM);
	}
	rc = igfx_ggtt_map(st, pages, count, &stage->ifs_ggtt);
	kmem_free(pages, pages_bytes);
	if (rc != 0) {
		igfx_dma_map_free(&stage->ifs_dma);
		kmem_free(stage->ifs_alloc, stage->ifs_alloc_size);
		(void) memset(stage, 0, sizeof (*stage));
		return (ENOMEM);
	}
	stage->ifs_mapped = B_TRUE;
	return (0);
}

static int
igfx_fw_stage_load(igfx_state_t *st, const igfx_fw_blob_t *blob,
    igfx_fw_stage_t *stage)
{
	int rc;

	if (blob == NULL || blob->ifb_data == NULL || blob->ifb_size == 0)
		return (EINVAL);
	rc = igfx_fw_stage_alloc(st, blob->ifb_size, stage);
	if (rc != 0)
		return (rc);
	(void) memcpy(stage->ifs_vaddr, blob->ifb_data, blob->ifb_size);
	(void) ddi_dma_sync(stage->ifs_dma.idm_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	return (0);
}

static void
igfx_fw_stage_put32(igfx_fw_stage_t *stage, uint32_t off, uint32_t val)
{
	*(uint32_t *)(void *)(stage->ifs_vaddr + off) = val;
}

static uint32_t
igfx_fw_stage_get32(igfx_fw_stage_t *stage, uint32_t off)
{
	return (*(volatile uint32_t *)(void *)(stage->ifs_vaddr + off));
}

static void
igfx_fw_stage_fill_ads(igfx_state_t *st)
{
	igfx_fw_stage_t *stage = &st->is_fw_ads_stage;
	uint8_t *base = stage->ifs_vaddr;
	uint32_t ggtt = stage->ifs_ggtt.igm_base;
	uint32_t i;

	igfx_fw_stage_put32(stage, IGFX_GUC_ADS_SCHEDULER_POLICIES_OFF,
	    ggtt + IGFX_FW_ADS_POLICIES_OFFSET);
	igfx_fw_stage_put32(stage, IGFX_GUC_ADS_GT_SYSTEM_INFO_OFF,
	    ggtt + IGFX_FW_ADS_INFO_OFFSET);
	igfx_fw_stage_put32(stage, IGFX_GUC_ADS_PRIVATE_DATA_OFF,
	    ggtt + IGFX_FW_ADS_PRIVATE_OFFSET);

	igfx_fw_stage_put32(stage,
	    IGFX_FW_ADS_POLICIES_OFFSET + IGFX_GUC_POLICIES_DPC_OFF,
	    IGFX_GUC_POLICY_DPC_PROMOTE_US);
	igfx_fw_stage_put32(stage,
	    IGFX_FW_ADS_POLICIES_OFFSET + IGFX_GUC_POLICIES_VALID_OFF, 1);
	igfx_fw_stage_put32(stage,
	    IGFX_FW_ADS_POLICIES_OFFSET + IGFX_GUC_POLICIES_MAX_WI_OFF,
	    IGFX_GUC_POLICY_MAX_WI);
	igfx_fw_stage_put32(stage,
	    IGFX_FW_ADS_POLICIES_OFFSET + IGFX_GUC_POLICIES_FLAGS_OFF, 0);

	for (i = 0; i < IGFX_GUC_INFO_MAPPING_SIZE; i++)
		base[IGFX_FW_ADS_INFO_OFFSET + i] =
		    (uint8_t)IGFX_GUC_MAX_INSTANCES;
	base[IGFX_FW_ADS_INFO_OFFSET +
	    IGFX_GUC_RENDER_CLASS * IGFX_GUC_MAX_INSTANCES] = 0;
	base[IGFX_FW_ADS_INFO_OFFSET +
	    IGFX_GUC_BLITTER_CLASS * IGFX_GUC_MAX_INSTANCES] = 0;
	igfx_fw_stage_put32(stage,
	    IGFX_FW_ADS_INFO_OFFSET + IGFX_GUC_INFO_MASK_OFF +
	    IGFX_GUC_RENDER_CLASS * sizeof (uint32_t), 1);
	igfx_fw_stage_put32(stage,
	    IGFX_FW_ADS_INFO_OFFSET + IGFX_GUC_INFO_MASK_OFF +
	    IGFX_GUC_BLITTER_CLASS * sizeof (uint32_t), 1);
	igfx_fw_stage_put32(stage,
	    IGFX_FW_ADS_INFO_OFFSET + IGFX_GUC_INFO_GENERIC_OFF, 1);
	(void) ddi_dma_sync(stage->ifs_dma.idm_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
}

static int
igfx_guc_reset(igfx_state_t *st)
{
	uint32_t val;
	int i;
	int rc = -1;

	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	igfx_mmio_write32(st, IGFX_GEN6_GDRST, IGFX_GEN9_GRDOM_GUC);
	for (i = 0; i < 2000; i++) {
		val = igfx_mmio_read32(st, IGFX_GEN6_GDRST);
		if ((val & IGFX_GEN9_GRDOM_GUC) == 0) {
			drv_usecwait(50);
			rc = 0;
			break;
		}
		drv_usecwait(100);
	}
	igfx_fw_release_all(st);
	if (rc != 0) {
		cmn_err(CE_WARN,
		    "igfx: GuC reset timeout gdrst=0x%x", val);
		return (EIO);
	}
	return (0);
}

static int
igfx_fw_wopcm_init(igfx_state_t *st)
{
	uint32_t expected_base = st->is_fw_wopcm.ifw_guc_base;
	uint32_t expected_size = st->is_fw_wopcm.ifw_guc_size;
	uint32_t reg_base;
	uint32_t reg_size;
	uint32_t val;
	int rc = -1;

	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	reg_size = igfx_mmio_read32(st, IGFX_GUC_WOPCM_SIZE);
	reg_base = igfx_mmio_read32(st, IGFX_GUC_DMA_GUC_WOPCM_OFFSET);
	if ((reg_size & IGFX_GUC_WOPCM_SIZE_LOCKED) != 0 &&
	    (reg_base & IGFX_GUC_WOPCM_OFFSET_VALID) != 0) {
		uint32_t base = reg_base & IGFX_GUC_WOPCM_OFFSET_MASK;
		uint32_t size = reg_size & IGFX_GUC_WOPCM_SIZE_MASK;

		if (base != expected_base || size != expected_size) {
			cmn_err(CE_WARN,
			    "igfx: WOPCM already locked base=0x%x size=0x%x "
			    "expected base=0x%x size=0x%x",
			    base, size, expected_base, expected_size);
			goto out;
		}
		rc = 0;
		goto out;
	}

	igfx_mmio_write32(st, IGFX_GUC_WOPCM_SIZE, expected_size);
	val = igfx_mmio_read32(st, IGFX_GUC_WOPCM_SIZE);
	if ((val & (IGFX_GUC_WOPCM_SIZE_MASK |
	    IGFX_GUC_WOPCM_SIZE_LOCKED)) !=
	    (expected_size | IGFX_GUC_WOPCM_SIZE_LOCKED)) {
		cmn_err(CE_WARN,
		    "igfx: GUC_WOPCM_SIZE verify failed got=0x%x "
		    "want=0x%x", val, expected_size |
		    IGFX_GUC_WOPCM_SIZE_LOCKED);
		goto out;
	}

	val = expected_base | IGFX_GUC_HUC_LOADING_AGENT_GUC;
	igfx_mmio_write32(st, IGFX_GUC_DMA_GUC_WOPCM_OFFSET, val);
	reg_base = igfx_mmio_read32(st, IGFX_GUC_DMA_GUC_WOPCM_OFFSET);
	if ((reg_base & (IGFX_GUC_WOPCM_OFFSET_MASK |
	    IGFX_GUC_WOPCM_OFFSET_VALID |
	    IGFX_GUC_HUC_LOADING_AGENT_GUC)) !=
	    (val | IGFX_GUC_WOPCM_OFFSET_VALID)) {
		cmn_err(CE_WARN,
		    "igfx: DMA_GUC_WOPCM_OFFSET verify failed got=0x%x "
		    "want=0x%x", reg_base,
		    val | IGFX_GUC_WOPCM_OFFSET_VALID);
		goto out;
	}
	rc = 0;
out:
	igfx_fw_release_all(st);
	return (rc == 0 ? 0 : EIO);
}

static int
igfx_guc_prepare_xfer(igfx_state_t *st)
{
	uint32_t val;
	uint32_t shim =
	    IGFX_GUC_DISABLE_SRAM_INIT_TO_ZEROES |
	    IGFX_GUC_ENABLE_READ_CACHE_LOGIC |
	    IGFX_GUC_ENABLE_MIA_CACHING |
	    IGFX_GUC_ENABLE_READ_CACHE_FOR_SRAM_DATA |
	    IGFX_GUC_ENABLE_READ_CACHE_FOR_WOPCM_DATA |
	    IGFX_GUC_ENABLE_MIA_CLOCK_GATING;

	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	igfx_mmio_write32(st, IGFX_GUC_SHIM_CONTROL, shim);
	igfx_mmio_write32(st, IGFX_GEN9_GT_PM_CONFIG,
	    IGFX_GT_DOORBELL_ENABLE);
	val = igfx_mmio_read32(st, IGFX_GEN7_MISCCPCTL);
	igfx_mmio_write32(st, IGFX_GEN7_MISCCPCTL,
	    val | IGFX_GEN8_DOP_CLOCK_GATE_GUC_ENABLE);
	igfx_mmio_write32(st, IGFX_GUC_ARAT_C6DIS, 0x1ffU);
	igfx_fw_release_all(st);
	return (0);
}

static int
igfx_guc_write_params(igfx_state_t *st)
{
	uint32_t params[IGFX_GUC_CTL_MAX_DWORDS];
	uint32_t log_base = st->is_fw_log_stage.ifs_ggtt.igm_base;
	uint32_t ads_base = st->is_fw_ads_stage.ifs_ggtt.igm_base;
	uint32_t log_params;
	uint32_t ads_flags;
	int i;

	if (log_base == 0 || ads_base == 0)
		return (EINVAL);
	(void) memset(params, 0, sizeof (params));
	log_params = IGFX_GUC_LOG_VALID |
	    IGFX_GUC_LOG_NOTIFY_ON_HALF_FULL |
	    (IGFX_FW_LOG_CRASH_COUNT << IGFX_GUC_LOG_CRASH_SHIFT) |
	    (IGFX_FW_LOG_DEBUG_COUNT << IGFX_GUC_LOG_DEBUG_SHIFT) |
	    (IGFX_FW_LOG_CAPTURE_COUNT << IGFX_GUC_LOG_CAPTURE_SHIFT) |
	    ((log_base >> IGFX_GUC_LOG_BUF_ADDR_SHIFT) <<
	    IGFX_GUC_LOG_BUF_ADDR_SHIFT);
	ads_flags = (ads_base >> 12) << IGFX_GUC_ADS_ADDR_SHIFT;
	params[IGFX_GUC_CTL_LOG_PARAMS] = log_params;
	params[IGFX_GUC_CTL_FEATURE] = IGFX_GUC_CTL_DISABLE_SCHEDULER;
	params[IGFX_GUC_CTL_DEBUG] = IGFX_GUC_LOG_DISABLED;
	params[IGFX_GUC_CTL_ADS] = ads_flags;
	params[IGFX_GUC_CTL_DEVID] =
	    ((uint32_t)st->is_device << 16) | (uint32_t)st->is_revision;

	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	igfx_mmio_write32(st, IGFX_GUC_SOFT_SCRATCH(0), 0);
	for (i = 0; i < (int)IGFX_GUC_CTL_MAX_DWORDS; i++) {
		igfx_mmio_write32(st, IGFX_GUC_SOFT_SCRATCH(1 + i),
		    params[i]);
	}
	(void) igfx_mmio_read32(st,
	    IGFX_GUC_SOFT_SCRATCH(IGFX_GUC_CTL_MAX_DWORDS));
	igfx_fw_release_all(st);
	return (0);
}

static uint32_t
igfx_fw_rd32(const uint8_t *p)
{
	return ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static int
igfx_guc_xfer_rsa(igfx_state_t *st)
{
	const igfx_fw_image_t *image = &st->is_fw_guc.ifb_image;
	const uint8_t *data = st->is_fw_guc.ifb_data;
	uint32_t i;
	uint32_t val;

	if (data == NULL || image->ifw_rsa_size == 0)
		return (EINVAL);
	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	if (image->ifw_rsa_size <= IGFX_FW_GUC_RSA_BYTES) {
		for (i = 0; i < IGFX_GUC_UOS_RSA_SCRATCH_COUNT; i++) {
			val = 0;
			if ((i + 1) * 4 <= image->ifw_rsa_size) {
				val = igfx_fw_rd32(data +
				    image->ifw_rsa_offset + i * 4);
			}
			igfx_mmio_write32(st,
			    IGFX_GUC_UOS_RSA_SCRATCH(i), val);
		}
	} else {
		igfx_mmio_write32(st, IGFX_GUC_UOS_RSA_SCRATCH(0),
		    st->is_fw_guc_stage.ifs_ggtt.igm_base +
		    image->ifw_rsa_offset);
	}
	igfx_fw_release_all(st);
	return (0);
}

static int
igfx_fw_dma_xfer(igfx_state_t *st, igfx_fw_stage_t *stage,
    uint32_t dst_offset, uint32_t dma_flags, uint32_t copy_size)
{
	uint32_t addr;
	uint32_t ctrl;
	int i;
	int rc = -1;

	if (!stage->ifs_mapped || stage->ifs_ggtt.igm_base == 0 ||
	    copy_size == 0)
		return (EINVAL);
	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	addr = stage->ifs_ggtt.igm_base;
	igfx_mmio_write32(st, IGFX_GUC_DMA_ADDR_0_LOW, addr);
	igfx_mmio_write32(st, IGFX_GUC_DMA_ADDR_0_HIGH, 0);
	igfx_mmio_write32(st, IGFX_GUC_DMA_ADDR_1_LOW, dst_offset);
	igfx_mmio_write32(st, IGFX_GUC_DMA_ADDR_1_HIGH,
	    IGFX_GUC_DMA_ADDRESS_SPACE_WOPCM);
	igfx_mmio_write32(st, IGFX_GUC_DMA_COPY_SIZE, copy_size);
	igfx_mmio_write32(st, IGFX_GUC_DMA_CTRL,
	    IGFX_MASKED_ENABLE(dma_flags | IGFX_GUC_DMA_START));
	for (i = 0; i < (int)IGFX_FW_DMA_POLL_COUNT; i++) {
		ctrl = igfx_mmio_read32(st, IGFX_GUC_DMA_CTRL);
		if ((ctrl & IGFX_GUC_DMA_START) == 0) {
			rc = 0;
			break;
		}
		drv_usecwait(IGFX_FW_DMA_POLL_USECS);
	}
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: firmware DMA timeout ctrl=0x%x",
		    igfx_mmio_read32(st, IGFX_GUC_DMA_CTRL));
	}
	igfx_mmio_write32(st, IGFX_GUC_DMA_CTRL,
	    IGFX_MASKED_DISABLE(dma_flags));
	igfx_fw_release_all(st);
	return (rc == 0 ? 0 : EIO);
}

static int
igfx_guc_status_error(uint32_t status)
{
	uint32_t uk = (status & IGFX_GUC_STATUS_UKERNEL_MASK) >>
	    IGFX_GUC_STATUS_UKERNEL_SHIFT;
	uint32_t br = (status & IGFX_GUC_STATUS_BOOTROM_MASK) >>
	    IGFX_GUC_STATUS_BOOTROM_SHIFT;

	switch (uk) {
	case 0x02:
	case 0x03:
	case 0x04:
	case 0x07:
	case 0x60:
	case 0x70:
	case 0x71:
	case 0x73:
	case 0x74:
		return (1);
	default:
		break;
	}
	switch (br) {
	case 0x13:
	case 0x2b:
	case 0x50:
	case 0x73:
	case 0x74:
	case 0x75:
	case 0x77:
	case 0x79:
	case 0x7a:
	case 0x7e:
		return (1);
	default:
		return (0);
	}
}

static int
igfx_guc_wait_ready(igfx_state_t *st, uint32_t *status_out)
{
	uint32_t status = 0;
	uint32_t uk;
	int i;
	int rc = -1;

	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	for (i = 0; i < (int)IGFX_FW_GUC_POLL_COUNT; i++) {
		status = igfx_mmio_read32(st, IGFX_GUC_STATUS);
		uk = (status & IGFX_GUC_STATUS_UKERNEL_MASK) >>
		    IGFX_GUC_STATUS_UKERNEL_SHIFT;
		if (uk == IGFX_GUC_STATUS_READY) {
			rc = 0;
			break;
		}
		if (igfx_guc_status_error(status)) {
			cmn_err(CE_WARN,
			    "igfx: GuC load error status=0x%x", status);
			break;
		}
		drv_usecwait(IGFX_FW_GUC_POLL_USECS);
	}
	igfx_fw_release_all(st);
	if (status_out != NULL)
		*status_out = status;
	if (rc != 0) {
		cmn_err(CE_WARN,
		    "igfx: GuC load failed status=0x%x", status);
		return (EIO);
	}
	return (0);
}

static int
igfx_guc_send_mmio(igfx_state_t *st, const uint32_t *req, uint32_t len,
    uint32_t *resp)
{
	uint32_t header = 0;
	uint32_t type;
	uint32_t error;
	uint32_t hint;
	int attempt;
	int i;
	int rc = -1;

	if (req == NULL || len == 0 || len > 4)
		return (EINVAL);
	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	for (attempt = 0; attempt < 3; attempt++) {
		for (i = 0; i < (int)len; i++) {
			igfx_mmio_write32(st,
			    IGFX_GUC_SOFT_SCRATCH(i), req[i]);
		}
		(void) igfx_mmio_read32(st,
		    IGFX_GUC_SOFT_SCRATCH(len - 1));
		igfx_mmio_write32(st, IGFX_GUC_SEND_INTERRUPT,
		    IGFX_GUC_SEND_TRIGGER);
		header = 0;
		for (i = 0; i < (int)IGFX_FW_MMIO_POLL_COUNT; i++) {
			header = igfx_mmio_read32(st,
			    IGFX_GUC_SOFT_SCRATCH(0));
			if ((header & IGFX_GUC_HXG_ORIGIN) != 0)
				break;
			drv_usecwait(IGFX_FW_MMIO_POLL_USECS);
		}
		if ((header & IGFX_GUC_HXG_ORIGIN) == 0) {
			cmn_err(CE_WARN,
			    "igfx: GuC MMIO request 0x%x no reply", req[0]);
			rc = EIO;
			break;
		}
		type = header & IGFX_GUC_HXG_TYPE_MASK;
		if (type == IGFX_GUC_HXG_TYPE_BUSY) {
			for (i = 0; i < (int)IGFX_FW_GUC_POLL_COUNT; i++) {
				header = igfx_mmio_read32(st,
				    IGFX_GUC_SOFT_SCRATCH(0));
				type = header & IGFX_GUC_HXG_TYPE_MASK;
				if ((header & IGFX_GUC_HXG_ORIGIN) != 0 &&
				    type != IGFX_GUC_HXG_TYPE_BUSY)
					break;
				drv_usecwait(IGFX_FW_GUC_POLL_USECS);
			}
			if ((header & IGFX_GUC_HXG_ORIGIN) == 0 ||
			    type == IGFX_GUC_HXG_TYPE_BUSY) {
				cmn_err(CE_WARN,
				    "igfx: GuC MMIO request 0x%x busy "
				    "timeout", req[0]);
				rc = EIO;
				break;
			}
		}
		if (type == IGFX_GUC_HXG_TYPE_RETRY)
			continue;
		if (type == IGFX_GUC_HXG_TYPE_FAILURE) {
			error = header & 0xffffU;
			hint = (header >> 16) & 0xfffU;
			cmn_err(CE_WARN,
			    "igfx: GuC MMIO request 0x%x failed "
			    "error=0x%x hint=0x%x", req[0], error, hint);
			rc = EIO;
			break;
		}
		if (type != IGFX_GUC_HXG_TYPE_SUCCESS) {
			cmn_err(CE_WARN,
			    "igfx: GuC MMIO request 0x%x reply=0x%x",
			    req[0], header);
			rc = EPROTO;
			break;
		}
		if (resp != NULL)
			*resp = header & IGFX_GUC_HXG_DATA0_MASK;
		rc = 0;
		break;
	}
	igfx_fw_release_all(st);
	return (rc == 0 ? 0 : (rc > 0 ? rc : EIO));
}

static int
igfx_guc_self_cfg(igfx_state_t *st, uint16_t key, uint16_t len,
    uint64_t value)
{
	uint32_t req[4];
	uint32_t resp = 0;
	int rc;

	req[0] = IGFX_GUC_SELF_CFG_ACTION;
	req[1] = ((uint32_t)key << 16) | (uint32_t)len;
	req[2] = (uint32_t)value;
	req[3] = (uint32_t)(value >> 32);
	rc = igfx_guc_send_mmio(st, req, 4, &resp);
	if (rc != 0 || resp == 0) {
		cmn_err(CE_WARN,
		    "igfx: GuC self_cfg key=0x%x failed rc=%d resp=%u",
		    key, rc, resp);
		return (rc != 0 ? rc : ENOENT);
	}
	if (resp > 1) {
		cmn_err(CE_WARN, "igfx: GuC self_cfg key=0x%x bad reply=%u",
		    key, resp);
		return (EPROTO);
	}
	return (0);
}

static int
igfx_guc_ct_control(igfx_state_t *st, boolean_t enable)
{
	uint32_t req[2];

	req[0] = IGFX_GUC_ACTION_HOST2GUC_CONTROL_CTB;
	req[1] = enable ? IGFX_GUC_CTB_CONTROL_ENABLE :
	    IGFX_GUC_CTB_CONTROL_DISABLE;
	return (igfx_guc_send_mmio(st, req, 2, NULL));
}

static int
igfx_guc_ct_enable(igfx_state_t *st)
{
	igfx_fw_stage_t *ct = &st->is_fw_ct_stage;
	uint32_t base;
	int rc;

	if (!ct->ifs_mapped || ct->ifs_ggtt.igm_base == 0)
		return (EINVAL);
	base = ct->ifs_ggtt.igm_base;
	rc = igfx_guc_self_cfg(st, IGFX_GUC_KLV_G2H_CTB_DESC, 2,
	    base + IGFX_FW_CT_G2H_DESC_OFFSET);
	if (rc != 0)
		return (rc);
	rc = igfx_guc_self_cfg(st, IGFX_GUC_KLV_G2H_CTB_ADDR, 2,
	    base + IGFX_FW_CT_G2H_BUF_OFFSET);
	if (rc != 0)
		return (rc);
	rc = igfx_guc_self_cfg(st, IGFX_GUC_KLV_G2H_CTB_SIZE, 1,
	    IGFX_FW_CT_G2H_BUF_SIZE);
	if (rc != 0)
		return (rc);
	rc = igfx_guc_self_cfg(st, IGFX_GUC_KLV_H2G_CTB_DESC, 2,
	    base + IGFX_FW_CT_H2G_DESC_OFFSET);
	if (rc != 0)
		return (rc);
	rc = igfx_guc_self_cfg(st, IGFX_GUC_KLV_H2G_CTB_ADDR, 2,
	    base + IGFX_FW_CT_H2G_BUF_OFFSET);
	if (rc != 0)
		return (rc);
	rc = igfx_guc_self_cfg(st, IGFX_GUC_KLV_H2G_CTB_SIZE, 1,
	    IGFX_FW_CT_H2G_BUF_SIZE);
	if (rc != 0)
		return (rc);
	rc = igfx_guc_ct_control(st, B_TRUE);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: GuC CTB enable failed rc=%d", rc);
		return (rc);
	}
	return (0);
}

static int
igfx_guc_notify(igfx_state_t *st)
{
	if (igfx_fw_hold_all(st) != 0)
		return (EIO);
	igfx_mmio_write32(st, IGFX_GUC_SEND_INTERRUPT,
	    IGFX_GUC_SEND_TRIGGER);
	(void) igfx_mmio_read32(st, IGFX_GUC_SEND_INTERRUPT);
	igfx_fw_release_all(st);
	return (0);
}

static int
igfx_guc_ct_send(igfx_state_t *st, const uint32_t *action, uint32_t len,
    uint32_t *resp)
{
	igfx_fw_stage_t *ct = &st->is_fw_ct_stage;
	uint32_t head;
	uint32_t tail;
	uint32_t used;
	uint32_t status;
	uint32_t hdr;
	uint32_t hxg;
	uint32_t fence;
	uint32_t ct_len;
	uint32_t i;
	uint32_t idx;
	int rc = -1;

	if (!ct->ifs_mapped || action == NULL || len == 0 || len > 0xffU)
		return (EINVAL);
	if (len + 1U > IGFX_FW_CT_H2G_SIZE_DW)
		return (EINVAL);
	head = igfx_fw_stage_get32(ct,
	    IGFX_FW_CT_H2G_DESC_OFFSET + IGFX_FW_CT_DESC_HEAD);
	tail = igfx_fw_stage_get32(ct,
	    IGFX_FW_CT_H2G_DESC_OFFSET + IGFX_FW_CT_DESC_TAIL);
	status = igfx_fw_stage_get32(ct,
	    IGFX_FW_CT_H2G_DESC_OFFSET + IGFX_FW_CT_DESC_STATUS);
	if (status != 0 || tail >= IGFX_FW_CT_H2G_SIZE_DW ||
	    head >= IGFX_FW_CT_H2G_SIZE_DW)
		return (EIO);
	used = (tail >= head) ? (tail - head) :
	    (IGFX_FW_CT_H2G_SIZE_DW - head + tail);
	if (IGFX_FW_CT_H2G_SIZE_DW - used < len + 1U)
		return (EBUSY);
	st->is_fw_ct_fence++;
	if ((st->is_fw_ct_fence & 0xffffU) == 0)
		st->is_fw_ct_fence++;
	fence = st->is_fw_ct_fence & 0xffffU;
	hdr = (fence << 16) | (len & IGFX_GUC_CTB_MSG_NUM_DWORDS);
	idx = tail;
	igfx_fw_stage_put32(ct, IGFX_FW_CT_H2G_BUF_OFFSET + idx * 4U,
	    hdr);
	idx = (idx + 1U) % IGFX_FW_CT_H2G_SIZE_DW;
	hxg = action[0];
	igfx_fw_stage_put32(ct, IGFX_FW_CT_H2G_BUF_OFFSET + idx * 4U,
	    hxg);
	idx = (idx + 1U) % IGFX_FW_CT_H2G_SIZE_DW;
	for (i = 1; i < len; i++) {
		igfx_fw_stage_put32(ct,
		    IGFX_FW_CT_H2G_BUF_OFFSET + idx * 4U, action[i]);
		idx = (idx + 1U) % IGFX_FW_CT_H2G_SIZE_DW;
	}
	tail = (tail + 1U + len) % IGFX_FW_CT_H2G_SIZE_DW;
	(void) ddi_dma_sync(ct->ifs_dma.idm_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	igfx_fw_stage_put32(ct, IGFX_FW_CT_H2G_DESC_OFFSET +
	    IGFX_FW_CT_DESC_TAIL, tail);
	(void) ddi_dma_sync(ct->ifs_dma.idm_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	if (igfx_guc_notify(st) != 0)
		return (EIO);

	head = igfx_fw_stage_get32(ct,
	    IGFX_FW_CT_G2H_DESC_OFFSET + IGFX_FW_CT_DESC_HEAD);
	for (i = 0; i < (uint32_t)IGFX_FW_CT_POLL_COUNT; i++) {
		(void) ddi_dma_sync(ct->ifs_dma.idm_handle, 0, 0,
		    DDI_DMA_SYNC_FORKERNEL);
		status = igfx_fw_stage_get32(ct,
		    IGFX_FW_CT_G2H_DESC_OFFSET + IGFX_FW_CT_DESC_STATUS);
		tail = igfx_fw_stage_get32(ct,
		    IGFX_FW_CT_G2H_DESC_OFFSET + IGFX_FW_CT_DESC_TAIL);
		if (status != 0)
			break;
		if (tail != head)
			break;
		drv_usecwait(IGFX_FW_CT_POLL_USECS);
	}
	if (status != 0 || tail == head) {
		cmn_err(CE_WARN,
		    "igfx: GuC CT response timeout head=%u tail=%u "
		    "status=0x%x h2g_head=%u h2g_tail=%u h2g_status=0x%x "
		    "guc_status=0x%x",
		    head, tail, status,
		    igfx_fw_stage_get32(ct, IGFX_FW_CT_H2G_DESC_OFFSET +
		    IGFX_FW_CT_DESC_HEAD),
		    igfx_fw_stage_get32(ct, IGFX_FW_CT_H2G_DESC_OFFSET +
		    IGFX_FW_CT_DESC_TAIL),
		    igfx_fw_stage_get32(ct, IGFX_FW_CT_H2G_DESC_OFFSET +
		    IGFX_FW_CT_DESC_STATUS),
		    igfx_mmio_read32(st, IGFX_GUC_STATUS));
		return (EIO);
	}
	if (tail >= IGFX_FW_CT_G2H_SIZE_DW ||
	    head >= IGFX_FW_CT_G2H_SIZE_DW)
		return (EIO);
	hdr = igfx_fw_stage_get32(ct,
	    IGFX_FW_CT_G2H_BUF_OFFSET + head * 4U);
	ct_len = IGFX_GUC_CTB_MSG_LEN(hdr);
	if (ct_len == 0 || ct_len > IGFX_FW_CT_G2H_SIZE_DW)
		return (EIO);
	if (IGFX_GUC_CTB_FENCE(hdr) != fence) {
		cmn_err(CE_WARN, "igfx: GuC CT fence mismatch got=%u "
		    "want=%u", IGFX_GUC_CTB_FENCE(hdr), fence);
		return (EIO);
	}
	hxg = igfx_fw_stage_get32(ct,
	    IGFX_FW_CT_G2H_BUF_OFFSET +
	    ((head + 1U) % IGFX_FW_CT_G2H_SIZE_DW) * 4U);
	if ((hxg & IGFX_GUC_HXG_ORIGIN) == 0 ||
	    (hxg & IGFX_GUC_HXG_TYPE_MASK) !=
	    IGFX_GUC_HXG_TYPE_SUCCESS) {
		cmn_err(CE_WARN, "igfx: GuC CT bad response=0x%x", hxg);
		return (EIO);
	}
	if (resp != NULL)
		*resp = hxg & IGFX_GUC_HXG_DATA0_MASK;
	head = (head + ct_len) % IGFX_FW_CT_G2H_SIZE_DW;
	igfx_fw_stage_put32(ct, IGFX_FW_CT_G2H_DESC_OFFSET +
	    IGFX_FW_CT_DESC_HEAD, head);
	(void) ddi_dma_sync(ct->ifs_dma.idm_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	rc = 0;
	return (rc);
}

static int
igfx_huc_auth(igfx_state_t *st)
{
	uint32_t req[2];
	uint32_t rsa;
	uint32_t status = 0;
	uint32_t reply = 0;
	uint32_t attempt;
	int i;
	int rc;

	rsa = st->is_fw_huc_rsa_stage.ifs_ggtt.igm_base;
	req[0] = IGFX_GUC_ACTION_AUTHENTICATE_HUC;
	req[1] = rsa;
	/*
	 * The first authentication request after WOPCM programming can
	 * time out without a GuC response; resending the request is safe
	 * and the next attempt is answered.
	 */
	for (attempt = 0; attempt < 3; attempt++) {
		rc = igfx_guc_ct_send(st, req, 2, &reply);
		if (rc != 0) {
			cmn_err(CE_WARN, "igfx: HuC authentication request "
			    "failed rc=%d", rc);
			return (rc);
		}
		if (attempt == 0) {
			cmn_err(CE_NOTE, "igfx: HuC auth action reply=0x%x "
			    "rsa=0x%x", reply, rsa);
		}
		if (igfx_fw_hold_all(st) != 0)
			return (EIO);
		for (i = 0; i < (int)IGFX_FW_HUC_POLL_COUNT; i++) {
			status = igfx_mmio_read32(st, IGFX_HUC_STATUS2);
			if ((status & IGFX_HUC_FW_VERIFIED) != 0) {
				igfx_fw_release_all(st);
				st->is_fw_huc_authenticated = B_TRUE;
				return (0);
			}
			drv_usecwait(IGFX_FW_HUC_POLL_USECS);
		}
		igfx_fw_release_all(st);
	}
	cmn_err(CE_WARN,
	    "igfx: HuC authentication timeout status=0x%x guc_status=0x%x",
	    status, igfx_mmio_read32(st, IGFX_GUC_STATUS));
	return (EIO);
}

static void
igfx_firmware_hw_cleanup(igfx_state_t *st)
{
	if (st->is_fw_hw_started) {
		(void) igfx_guc_reset(st);
		st->is_fw_hw_started = B_FALSE;
	}
	st->is_fw_hw_loaded = B_FALSE;
	st->is_fw_huc_authenticated = B_FALSE;
	st->is_fw_degraded = B_FALSE;
	igfx_fw_stage_unmap(st, &st->is_fw_ads_stage);
	igfx_fw_stage_unmap(st, &st->is_fw_log_stage);
	igfx_fw_stage_unmap(st, &st->is_fw_guc_stage);
	igfx_fw_stage_unmap(st, &st->is_fw_huc_stage);
	igfx_fw_stage_unmap(st, &st->is_fw_huc_rsa_stage);
	igfx_fw_stage_unmap(st, &st->is_fw_ct_stage);
}

/*
 * Verify that the GuC/HuC firmware is still running after an accelerator
 * engine reset.  The fixed kernel-built blitter path does not depend on the
 * GuC, so a degraded GuC does not wedge the accelerator role; the condition
 * is logged and firmware recovery is performed by detach/re-attach (which
 * resets the GuC domain and reloads/authenticates the images).
 */
static int
igfx_firmware_health(igfx_state_t *st)
{
	uint32_t guc;
	uint32_t huc;
	uint32_t uk;

	if (!st->is_fw_hw_loaded)
		return (0);
	if (igfx_fw_hold_all(st) != 0)
		return (-1);
	guc = igfx_mmio_read32(st, IGFX_GUC_STATUS);
	huc = igfx_mmio_read32(st, IGFX_HUC_STATUS2);
	igfx_fw_release_all(st);
	uk = (guc & IGFX_GUC_STATUS_UKERNEL_MASK) >>
	    IGFX_GUC_STATUS_UKERNEL_SHIFT;
	if (uk != IGFX_GUC_STATUS_READY ||
	    (huc & IGFX_HUC_FW_VERIFIED) == 0) {
		if (!st->is_fw_degraded) {
			cmn_err(CE_WARN,
			    "igfx: firmware health degraded "
			    "guc_status=0x%x huc_status=0x%x", guc, huc);
			IGFX_SDT4(firmware__health, 0U, guc, huc, 1U);
			st->is_fw_degraded = B_TRUE;
			igfx_event_enqueue(st,
			    GDI_PROVIDER_EVENT_FIRMWARE_DEGRADED,
			    GDI_PROVIDER_ROLE_ACCEL, GDI_ROLE_STATE_ONLINE,
			    GDI_ROLE_REASON_FIRMWARE_DEGRADED,
			    IGFX_ENGINE_NONE,
			    GDI_PROVIDER_EVENT_FLAG_NONE);
		}
		return (-1);
	}
	if (st->is_fw_degraded) {
		st->is_fw_degraded = B_FALSE;
		cmn_err(CE_NOTE,
		    "igfx: firmware health recovered "
		    "guc_status=0x%x huc_status=0x%x", guc, huc);
		IGFX_SDT4(firmware__health, 1U, guc, huc, 0U);
		igfx_event_enqueue(st,
		    GDI_PROVIDER_EVENT_FIRMWARE_RECOVERED,
		    GDI_PROVIDER_ROLE_ACCEL, GDI_ROLE_STATE_ONLINE,
		    GDI_ROLE_REASON_RECOVERED, IGFX_ENGINE_NONE,
		    GDI_PROVIDER_EVENT_FLAG_NONE);
	}
	cmn_err(CE_NOTE, "igfx: firmware health ok guc_status=0x%x "
	    "huc_status=0x%x", guc, huc);
	IGFX_SDT4(firmware__health, 2U, guc, huc, 0U);
	return (0);
}

/*
 * Power management helpers.
 *
 * `bringup_power=1` enables read-only power-state probing, GT RC6 idle power
 * saving, display power-well/DC5 management with DMC firmware, illumos PM
 * components and suspend/resume entry points.  All hardware writes in this
 * path are gated by the property; with the property off the existing bring-up
 * behavior is unchanged.
 */
static uint32_t
igfx_power_le32(const uint8_t *p)
{
	return ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static uint32_t
igfx_power_managed_mask(void)
{
	return (IGFX_HSW_PWR_WELL_REQ(IGFX_SKL_PW_IDX_MISC_IO) |
	    IGFX_HSW_PWR_WELL_REQ(IGFX_SKL_PW_IDX_DDI_A_E) |
	    IGFX_HSW_PWR_WELL_REQ(IGFX_SKL_PW_IDX_DDI_B) |
	    IGFX_HSW_PWR_WELL_REQ(IGFX_SKL_PW_IDX_DDI_C) |
	    IGFX_HSW_PWR_WELL_REQ(IGFX_SKL_PW_IDX_DDI_D) |
	    IGFX_HSW_PWR_WELL_REQ(IGFX_SKL_PW_IDX_PW_1) |
	    IGFX_HSW_PWR_WELL_REQ(IGFX_SKL_PW_IDX_PW_2));
}

static int
igfx_power_well_wait(igfx_state_t *st, uint32_t idx, boolean_t enable)
{
	uint32_t mask = IGFX_HSW_PWR_WELL_STATE(idx);
	uint32_t i;
	uint32_t v;

	for (i = 0; i < IGFX_POWER_WELL_POLL_COUNT; i++) {
		v = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL2);
		if (((v & mask) != 0) == enable)
			return (0);
		drv_usecwait(IGFX_POWER_WELL_POLL_USECS);
	}
	return (-1);
}

static int
igfx_power_well_fuse_wait(igfx_state_t *st, uint32_t pg)
{
	uint32_t mask = IGFX_SKL_FUSE_PG_DIST_STATUS(pg);
	uint32_t i;

	for (i = 0; i < IGFX_POWER_WELL_POLL_COUNT; i++) {
		if ((igfx_mmio_read32(st, IGFX_SKL_FUSE_STATUS) & mask) !=
		    0)
			return (0);
		drv_usecwait(IGFX_POWER_WELL_POLL_USECS);
	}
	return (-1);
}

static int
igfx_power_well_set(igfx_state_t *st, uint32_t idx, boolean_t enable)
{
	uint32_t req = IGFX_HSW_PWR_WELL_REQ(idx);
	uint32_t v;

	if (enable && idx == IGFX_SKL_PW_IDX_PW_1) {
		(void) igfx_power_well_fuse_wait(st, 0);
	}
	v = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL2);
	if (enable)
		v |= req;
	else
		v &= ~req;
	igfx_mmio_write32(st, IGFX_HSW_PWR_WELL_CTL2, v);
	(void) igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL2);
	if (enable) {
		if (igfx_power_well_wait(st, idx, B_TRUE) != 0) {
			cmn_err(CE_WARN,
			    "igfx: power well %u enable timeout", idx);
			return (-1);
		}
		if (idx == IGFX_SKL_PW_IDX_PW_1 ||
		    idx == IGFX_SKL_PW_IDX_PW_2) {
			uint32_t pg = idx - IGFX_SKL_PW_IDX_PW_1 + 1U;

			if (igfx_power_well_fuse_wait(st, pg) != 0)
				cmn_err(CE_WARN,
				    "igfx: power well %u fuse wait "
				    "timeout", idx);
		}
	} else {
		(void) igfx_power_well_wait(st, idx, B_FALSE);
	}
	return (0);
}

static int
igfx_power_well_takeover(igfx_state_t *st)
{
	uint32_t mask = igfx_power_managed_mask();
	uint32_t ctl1 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL1);
	uint32_t orig2 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL2);
	static const uint32_t idxs[] = {
		IGFX_SKL_PW_IDX_PW_1, IGFX_SKL_PW_IDX_MISC_IO,
		IGFX_SKL_PW_IDX_PW_2, IGFX_SKL_PW_IDX_DDI_A_E,
		IGFX_SKL_PW_IDX_DDI_B, IGFX_SKL_PW_IDX_DDI_C,
		IGFX_SKL_PW_IDX_DDI_D
	};
	uint32_t v;
	uint32_t i;

	st->is_power_bios_wells = ctl1 & mask;
	v = igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	v &= ~IGFX_DC_STATE_EN_MASK;
	igfx_mmio_write32(st, IGFX_DC_STATE_EN, v);
	(void) igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	v = igfx_mmio_read32(st, IGFX_HSW_NDE_RSTWRN_OPT);
	v |= IGFX_RESET_PCH_HANDSHAKE_ENABLE;
	igfx_mmio_write32(st, IGFX_HSW_NDE_RSTWRN_OPT, v);
	(void) igfx_mmio_read32(st, IGFX_HSW_NDE_RSTWRN_OPT);
	for (i = 0; i < sizeof (idxs) / sizeof (idxs[0]); i++) {
		if (igfx_power_well_set(st, idxs[i], B_TRUE) != 0) {
			cmn_err(CE_WARN,
			    "igfx: power well %u takeover timeout", idxs[i]);
			igfx_mmio_write32(st, IGFX_HSW_PWR_WELL_CTL2, orig2);
			igfx_mmio_write32(st, IGFX_HSW_PWR_WELL_CTL1, ctl1);
			(void) igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL1);
			return (-1);
		}
	}
	igfx_mmio_write32(st, IGFX_HSW_PWR_WELL_CTL1, ctl1 & ~mask);
	(void) igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL1);
	st->is_display_power_ready = B_TRUE;
	st->is_display_power_awake = B_TRUE;
	return (0);
}

static void
igfx_power_well_restore_bios(igfx_state_t *st)
{
	uint32_t mask = igfx_power_managed_mask();
	uint32_t ctl1;
	uint32_t ctl2;

	if (!st->is_display_power_ready)
		return;
	ctl2 = igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	ctl2 &= ~IGFX_DC_STATE_EN_MASK;
	igfx_mmio_write32(st, IGFX_DC_STATE_EN, ctl2);
	(void) igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	ctl1 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL1);
	ctl1 |= st->is_power_bios_wells & mask;
	igfx_mmio_write32(st, IGFX_HSW_PWR_WELL_CTL1, ctl1);
	ctl2 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL2);
	ctl2 &= ~mask;
	igfx_mmio_write32(st, IGFX_HSW_PWR_WELL_CTL2, ctl2);
	(void) igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL1);
	st->is_display_power_ready = B_FALSE;
	st->is_display_power_awake = B_FALSE;
	st->is_dmc_loaded = B_FALSE;
}

static int
igfx_dmc_program(igfx_state_t *st)
{
	const igfx_fw_dmc_t *dmc = &st->is_fw_dmc_image;
	const uint8_t *data = st->is_fw_dmc.ifb_data;
	uint32_t dwords;
	uint32_t i;
	uint32_t v;
	boolean_t ok = B_FALSE;

	if (data == NULL || st->is_fw_dmc.ifb_size == 0)
		return (-1);
	dwords = dmc->ifd_payload_size / 4U;
	if (igfx_fw_hold_all(st) != 0)
		return (-1);
	for (i = 0; i < dwords; i++) {
		v = igfx_power_le32(data + dmc->ifd_payload_offset +
		    i * 4U);
		igfx_mmio_write32(st,
		    IGFX_DMC_PROGRAM(dmc->ifd_start_mmioaddr, i), v);
	}
	for (i = 0; i < dmc->ifd_mmio_count; i++)
		igfx_mmio_write32(st, dmc->ifd_mmioaddr[i],
		    dmc->ifd_mmiodata[i]);
	v = igfx_mmio_read32(st, IGFX_DC_STATE_DEBUG);
	v |= IGFX_DC_STATE_DEBUG_MASK_CORES |
	    IGFX_DC_STATE_DEBUG_MASK_MEMORY_UP;
	igfx_mmio_write32(st, IGFX_DC_STATE_DEBUG, v);
	(void) igfx_mmio_read32(st, IGFX_DC_STATE_DEBUG);
	for (i = 0; i < IGFX_DMC_POLL_COUNT; i++) {
		if (igfx_mmio_read32(st,
		    IGFX_DMC_PROGRAM(dmc->ifd_start_mmioaddr, 0)) != 0 &&
		    igfx_mmio_read32(st, IGFX_DMC_SSP_BASE) != 0 &&
		    igfx_mmio_read32(st, IGFX_DMC_HTP_SKL) != 0) {
			ok = B_TRUE;
			break;
		}
		drv_usecwait(IGFX_DMC_POLL_USECS);
	}
	if (!ok) {
		igfx_mmio_write32(st, IGFX_DC_STATE_EN, 0);
		(void) igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	}
	igfx_fw_release_all(st);
	if (!ok)
		return (-1);
	st->is_dmc_loaded = B_TRUE;
	return (0);
}

static int
igfx_power_probe(igfx_state_t *st)
{
	uint32_t ctl1;
	uint32_t ctl2;
	uint32_t ctl3;
	uint32_t ctl4;
	uint32_t fuse;
	uint32_t dc_en;
	uint32_t dc_dbg;
	uint32_t cdclk;
	uint32_t dcpr1;
	uint32_t rc_ctl = 0;
	uint32_t rc_state = 0;
	uint32_t pg = 0;
	uint32_t pwrgt = 0;
	uint32_t rp_ctl = 0;
	uint32_t rp_req = 0;
	uint32_t pmin = 0;
	uint32_t rc6_res = 0;
	uint8_t cap;
	uint8_t id;
	uint8_t next;
	uint16_t pmcsr = 0;
	int found = 0;
	int i;

	ctl1 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL1);
	ctl2 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL2);
	ctl3 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL3);
	ctl4 = igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL4);
	fuse = igfx_mmio_read32(st, IGFX_SKL_FUSE_STATUS);
	dc_en = igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	dc_dbg = igfx_mmio_read32(st, IGFX_DC_STATE_DEBUG);
	cdclk = igfx_mmio_read32(st, IGFX_CDCLK_CTL);
	dcpr1 = igfx_mmio_read32(st, IGFX_GEN8_CHICKEN_DCPR_1);
	cmn_err(CE_NOTE,
	    "igfx: power probe display wells=0x%x/0x%x/0x%x/0x%x "
	    "fuse=0x%x dc_en=0x%x dc_dbg=0x%x cdclk=0x%x dcpr1=0x%x",
	    ctl1, ctl2, ctl3, ctl4, fuse, dc_en, dc_dbg, cdclk, dcpr1);
	if (igfx_fw_hold_all(st) != 0) {
		cmn_err(CE_WARN, "igfx: power probe forcewake failed");
		return (-1);
	}
	rc_ctl = igfx_mmio_read32(st, IGFX_GEN6_RC_CONTROL);
	rc_state = igfx_mmio_read32(st, IGFX_GEN6_RC_STATE);
	pg = igfx_mmio_read32(st, IGFX_GEN9_PG_ENABLE);
	pwrgt = igfx_mmio_read32(st, IGFX_PWRGT_DOMAIN_STATUS);
	rp_ctl = igfx_mmio_read32(st, IGFX_GEN6_RP_CONTROL);
	rp_req = igfx_mmio_read32(st, IGFX_GEN6_RPNSWREQ);
	pmin = igfx_mmio_read32(st, IGFX_GEN6_PMINTRMSK);
	rc6_res = igfx_mmio_read32(st, IGFX_GEN6_GT_GFX_RC6);
	igfx_fw_release_all(st);
	cmn_err(CE_NOTE,
	    "igfx: power probe gt rc_ctl=0x%x rc_state=0x%x pg=0x%x "
	    "pwrgt=0x%x rp_ctl=0x%x rp_req=0x%x pmin=0x%x rc6_res=0x%x",
	    rc_ctl, rc_state, pg, pwrgt, rp_ctl, rp_req, pmin, rc6_res);
	cap = pci_config_get8(st->is_cfg, IGFX_POWER_PCI_CAP_PTR) & 0xfcU;
	for (i = 0; i < IGFX_POWER_PCI_CAP_MAX && cap >= 0x40U; i++) {
		id = pci_config_get8(st->is_cfg, cap);
		if (id == IGFX_POWER_PCI_CAP_PM) {
			pmcsr = pci_config_get16(st->is_cfg, cap + 4U);
			found = 1;
			break;
		}
		next = pci_config_get8(st->is_cfg, cap + 1U) & 0xfcU;
		if (next == cap || next == 0)
			break;
		cap = next;
	}
	cmn_err(CE_NOTE, "igfx: power probe pci pm=%s cap=0x%x pmcsr=0x%x",
	    found ? "present" : "absent", cap, pmcsr);
	st->is_power_probe_ok = B_TRUE;
	return (0);
}

static int
igfx_power_load_firmware(igfx_state_t *st)
{
	int rc;

	if (!st->is_bringup_power)
		return (0);
	if (st->is_fw_dmc.ifb_data != NULL)
		return (0);
	rc = igfx_fw_dmc_load(IGFX_DMC_FW_NAME, IGFX_DMC_FW_MAJOR,
	    IGFX_DMC_FW_MINOR, &st->is_fw_dmc, &st->is_fw_dmc_image);
	if (rc != 0) {
		cmn_err(CE_WARN,
		    "igfx: DMC firmware %s load failed rc=%d; "
		    "display DC states disabled", IGFX_DMC_FW_NAME, rc);
		return (rc);
	}
	cmn_err(CE_NOTE, "igfx: DMC firmware loaded version=%u.%u "
	    "size=%u", st->is_fw_dmc_image.ifd_major,
	    st->is_fw_dmc_image.ifd_minor,
	    st->is_fw_dmc_image.ifd_image_size);
	return (0);
}

/* Requires is_gt_lock to be held. */
static int
igfx_rc6_arm_locked(igfx_state_t *st)
{
	uint32_t ctl = IGFX_GEN6_RC_CTL_HW_ENABLE |
	    IGFX_GEN6_RC_CTL_RC6_ENABLE | IGFX_GEN6_RC_CTL_EI_MODE(1);
	uint32_t v;
	uint32_t i;
	uint32_t base;

	if (!st->is_rc6_enabled)
		return (0);
	if (igfx_fw_hold_all(st) != 0)
		return (-1);
	igfx_mmio_write32(st, IGFX_GEN6_RC6_WAKE_RATE_LIMIT, 54U << 16);
	igfx_mmio_write32(st, IGFX_GEN6_RC_EVALUATION_INTERVAL, 125000U);
	igfx_mmio_write32(st, IGFX_GEN6_RC_IDLE_HYSTERSIS, 25U);
	for (i = 0; i < IGFX_ENGINE_COUNT; i++) {
		base = igfx_engine_info_table[i].iei_mmio_base;
		igfx_mmio_write32(st, IGFX_RING_MAX_IDLE(base), 10U);
	}
	igfx_mmio_write32(st, IGFX_GEN6_RC_SLEEP, 0);
	igfx_mmio_write32(st, IGFX_GEN9_MEDIA_PG_IDLE_HYSTERESIS, 250U);
	igfx_mmio_write32(st, IGFX_GEN9_RENDER_PG_IDLE_HYSTERESIS, 250U);
	igfx_mmio_write32(st, IGFX_GEN6_RC6_THRESHOLD, 37500U);
	igfx_mmio_write32(st, IGFX_GEN9_PG_ENABLE,
	    IGFX_GEN9_RENDER_PG_ENABLE | IGFX_GEN9_MEDIA_PG_ENABLE);
	igfx_mmio_write32(st, IGFX_GEN6_RC_CONTROL, ctl);
	igfx_mmio_write32(st, IGFX_GEN6_RC_STATE, 4U << 16);
	v = igfx_mmio_read32(st, IGFX_GEN6_RC_CONTROL);
	igfx_fw_release_all(st);
	if ((v & ctl) != ctl) {
		cmn_err(CE_WARN, "igfx: RC6 arm readback mismatch 0x%x",
		    v);
		return (-1);
	}
	st->is_rc6_armed = B_TRUE;
	return (0);
}

/* Requires is_gt_lock to be held. */
static void
igfx_rc6_disarm_locked(igfx_state_t *st)
{
	if (!st->is_rc6_armed)
		return;
	if (igfx_fw_hold_all(st) == 0) {
		igfx_mmio_write32(st, IGFX_GEN9_PG_ENABLE, 0);
		igfx_mmio_write32(st, IGFX_GEN6_RC_CONTROL, 0);
		igfx_mmio_write32(st, IGFX_GEN6_RC_STATE, 0);
		(void) igfx_mmio_read32(st, IGFX_GEN6_RC_CONTROL);
		igfx_fw_release_all(st);
	}
	st->is_rc6_armed = B_FALSE;
}

static void
igfx_rc6_disarm(igfx_state_t *st)
{
	mutex_enter(&st->is_gt_lock);
	igfx_rc6_disarm_locked(st);
	mutex_exit(&st->is_gt_lock);
}

static int
igfx_power_init_display(igfx_state_t *st)
{
	if (!st->is_bringup_power)
		return (0);
	if (!st->is_power_probe_ok) {
		cmn_err(CE_WARN,
		    "igfx: power probe unavailable; power management "
		    "disabled");
		return (0);
	}
	if (!st->is_display_enabled || st->is_display_power_ready)
		return (0);
	if (igfx_power_well_takeover(st) != 0) {
		cmn_err(CE_WARN,
		    "igfx: display power wells unavailable; power "
		    "management disabled");
		st->is_display_power_ready = B_FALSE;
		st->is_dmc_loaded = B_FALSE;
		return (0);
	}
	if (st->is_fw_dmc.ifb_data != NULL) {
		if (igfx_dmc_program(st) == 0)
			cmn_err(CE_NOTE,
			    "igfx: DMC load ok version=%u.%u mmio=%u",
			    st->is_fw_dmc_image.ifd_major,
			    st->is_fw_dmc_image.ifd_minor,
			    st->is_fw_dmc_image.ifd_mmio_count);
		else
			cmn_err(CE_WARN,
			    "igfx: DMC firmware program failed; display DC "
			    "states disabled");
	} else {
		cmn_err(CE_WARN,
		    "igfx: DMC firmware unavailable; display DC states "
		    "disabled");
	}
	cmn_err(CE_NOTE,
	    "igfx: display power ready wells=0x%x bios=0x%x dmc=%s",
	    igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL1),
	    igfx_mmio_read32(st, IGFX_HSW_PWR_WELL_CTL2),
	    st->is_dmc_loaded ? "loaded" : "none");
	return (0);
}

static void
igfx_power_enable_rc6(igfx_state_t *st)
{
	if (!st->is_bringup_power || !st->is_power_probe_ok)
		return;
	mutex_enter(&st->is_gt_lock);
	st->is_rc6_enabled = B_TRUE;
	if (igfx_rc6_arm_locked(st) != 0) {
		st->is_rc6_enabled = B_FALSE;
		cmn_err(CE_WARN, "igfx: RC6 enable failed control=0x%x",
		    igfx_mmio_read32(st, IGFX_GEN6_RC_CONTROL));
	} else {
		cmn_err(CE_NOTE, "igfx: RC6 control set control=0x%x",
		    igfx_mmio_read32(st, IGFX_GEN6_RC_CONTROL));
	}
	mutex_exit(&st->is_gt_lock);
}

static void
igfx_power_shutdown_hw(igfx_state_t *st)
{
	uint32_t rc6_res = 0;

	if (st->is_display_power_ready)
		igfx_power_well_restore_bios(st);
	st->is_dmc_loaded = B_FALSE;
	mutex_enter(&st->is_gt_lock);
	if (st->is_rc6_enabled || st->is_rc6_armed) {
		if (igfx_fw_hold_all(st) == 0) {
			rc6_res = igfx_mmio_read32(st, IGFX_GEN6_GT_GFX_RC6);
			igfx_fw_release_all(st);
		}
		igfx_rc6_disarm_locked(st);
		st->is_rc6_enabled = B_FALSE;
		cmn_err(CE_NOTE, "igfx: RC6 disabled residency=0x%x",
		    rc6_res);
	}
	mutex_exit(&st->is_gt_lock);
}

static void
igfx_power_fini(igfx_state_t *st)
{
	if (!st->is_bringup_power)
		return;
	igfx_power_shutdown_hw(st);
	if (st->is_display_power_pm) {
		(void) ddi_prop_remove(DDI_DEV_T_NONE, st->is_dip,
		    "pm-components");
		st->is_display_power_pm = B_FALSE;
	}
	igfx_fw_unload(&st->is_fw_dmc);
}

static int
igfx_display_power_wake_locked(igfx_state_t *st)
{
	uint32_t v;
	static const uint32_t idxs[] = {
		IGFX_SKL_PW_IDX_DDI_A_E, IGFX_SKL_PW_IDX_DDI_B,
		IGFX_SKL_PW_IDX_DDI_C, IGFX_SKL_PW_IDX_DDI_D,
		IGFX_SKL_PW_IDX_PW_2
	};
	uint32_t i;

	if (!st->is_bringup_power || !st->is_display_power_ready)
		return (0);
	if (st->is_display_power_awake)
		return (0);
	st->is_console_touched = B_TRUE;
	st->is_console_dirty = B_TRUE;
	v = igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	if ((v & IGFX_DC_STATE_EN_MASK) != 0) {
		v &= ~IGFX_DC_STATE_EN_MASK;
		igfx_mmio_write32(st, IGFX_DC_STATE_EN, v);
		(void) igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	}
	for (i = 0; i < sizeof (idxs) / sizeof (idxs[0]); i++) {
		if (igfx_power_well_set(st, idxs[i], B_TRUE) != 0) {
			cmn_err(CE_WARN,
			    "igfx: display power wake failed well=%u",
			    idxs[i]);
			return (-1);
		}
	}
	st->is_display_power_awake = B_TRUE;
	st->is_display_power_wake_count++;
	cmn_err(CE_NOTE, "igfx: display power awake count=%u dc=0x%x",
	    st->is_display_power_wake_count,
	    igfx_mmio_read32(st, IGFX_DC_STATE_EN));
	return (0);
}

static int
igfx_display_power_idle_locked(igfx_state_t *st)
{
	uint32_t v;
	static const uint32_t idxs[] = {
		IGFX_SKL_PW_IDX_DDI_A_E, IGFX_SKL_PW_IDX_DDI_B,
		IGFX_SKL_PW_IDX_DDI_C, IGFX_SKL_PW_IDX_DDI_D,
		IGFX_SKL_PW_IDX_PW_2
	};
	uint32_t i;

	if (!st->is_bringup_power || !st->is_display_power_ready ||
	    !st->is_dmc_loaded)
		return (0);
	if (st->is_suspended || st->is_scanout_active ||
	    st->is_audio_enabled || st->is_display_pending != NULL ||
	    st->is_display_power_busy != 0)
		return (0);
	if (!st->is_display_power_awake)
		return (0);
	if ((igfx_mmio_read32(st, igfx_pipe_pipeconf(0)) &
	    IGFX_PIPECONF_ENABLE) != 0)
		return (0);
	st->is_console_touched = B_TRUE;
	st->is_console_dirty = B_TRUE;
	v = igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	if ((v & IGFX_DC_STATE_EN_MASK) != 0) {
		v &= ~IGFX_DC_STATE_EN_MASK;
		igfx_mmio_write32(st, IGFX_DC_STATE_EN, v);
		(void) igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	}
	for (i = 0; i < sizeof (idxs) / sizeof (idxs[0]); i++)
		(void) igfx_power_well_set(st, idxs[i], B_FALSE);
	v = igfx_mmio_read32(st, IGFX_GEN8_CHICKEN_DCPR_1);
	v |= IGFX_SKL_SELECT_ALTERNATE_DC_EXIT;
	igfx_mmio_write32(st, IGFX_GEN8_CHICKEN_DCPR_1, v);
	v = igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	v &= ~IGFX_DC_STATE_EN_MASK;
	v |= IGFX_DC_STATE_EN_UPTO_DC5;
	igfx_mmio_write32(st, IGFX_DC_STATE_EN, v);
	(void) igfx_mmio_read32(st, IGFX_DC_STATE_EN);
	if ((igfx_mmio_read32(st, IGFX_DC_STATE_EN) &
	    IGFX_DC_STATE_EN_MASK) != IGFX_DC_STATE_EN_UPTO_DC5) {
		cmn_err(CE_WARN,
		    "igfx: display DC5 enable readback mismatch dc=0x%x",
		    igfx_mmio_read32(st, IGFX_DC_STATE_EN));
		v = igfx_mmio_read32(st, IGFX_DC_STATE_EN);
		v &= ~IGFX_DC_STATE_EN_MASK;
		igfx_mmio_write32(st, IGFX_DC_STATE_EN, v);
		(void) igfx_mmio_read32(st, IGFX_DC_STATE_EN);
		for (i = 0; i < sizeof (idxs) / sizeof (idxs[0]); i++)
			(void) igfx_power_well_set(st, idxs[i], B_TRUE);
		return (-1);
	}
	st->is_display_power_awake = B_FALSE;
	st->is_display_power_idle_count++;
	cmn_err(CE_NOTE, "igfx: display power idle count=%u dc=0x%x",
	    st->is_display_power_idle_count,
	    igfx_mmio_read32(st, IGFX_DC_STATE_EN));
	return (0);
}

static int
igfx_display_power_get_locked(igfx_state_t *st)
{
	if (st->is_suspended)
		return (-1);
	if (igfx_display_power_wake_locked(st) != 0)
		return (-1);
	st->is_display_power_busy++;
	return (0);
}

static void
igfx_display_power_put_locked(igfx_state_t *st)
{
	if (st->is_display_power_busy > 0)
		st->is_display_power_busy--;
	if (st->is_display_power_busy == 0)
		(void) igfx_display_power_idle_locked(st);
}

static int
igfx_display_power_get(igfx_state_t *st)
{
	int rc;

	mutex_enter(&st->is_display_lock);
	rc = igfx_display_power_get_locked(st);
	mutex_exit(&st->is_display_lock);
	return (rc);
}

static void
igfx_display_power_put(igfx_state_t *st)
{
	mutex_enter(&st->is_display_lock);
	igfx_display_power_put_locked(st);
	mutex_exit(&st->is_display_lock);
}

static int
igfx_power(dev_info_t *dip, int component, int level)
{
	igfx_state_t *st;
	int instance = ddi_get_instance(dip);
	int rc;

	st = ddi_get_soft_state(igfx_state, instance);
	if (st == NULL || !st->is_bringup_power)
		return (DDI_FAILURE);
	if ((component != 0 && component != 1) ||
	    (level != 0 && level != 1))
		return (DDI_FAILURE);
	if (component == 1 && !st->is_display_enabled)
		return (DDI_FAILURE);
	if (st->is_suspended)
		return (DDI_FAILURE);
	if (component == 0) {
		if (level == 0) {
			mutex_enter(&st->is_job_lock);
			if (list_head(&st->is_jobs) != NULL) {
				mutex_exit(&st->is_job_lock);
				return (DDI_FAILURE);
			}
			mutex_exit(&st->is_job_lock);
		}
		mutex_enter(&st->is_gt_lock);
		if (st->is_rc6_enabled && !st->is_rc6_armed) {
			if (igfx_rc6_arm_locked(st) != 0) {
				mutex_exit(&st->is_gt_lock);
				return (DDI_FAILURE);
			}
		}
		mutex_exit(&st->is_gt_lock);
		cmn_err(CE_NOTE, "igfx: power accelerator %s",
		    level != 0 ? "on" : "off");
		return (DDI_SUCCESS);
	}
	mutex_enter(&st->is_display_lock);
	if (level == 0) {
		if (!st->is_display_power_ready || !st->is_dmc_loaded ||
		    st->is_scanout_active ||
		    st->is_display_pending != NULL ||
		    st->is_audio_enabled ||
		    st->is_display_power_busy != 0) {
			mutex_exit(&st->is_display_lock);
			return (DDI_FAILURE);
		}
		rc = igfx_display_power_idle_locked(st);
		if (rc != 0 || st->is_display_power_awake) {
			mutex_exit(&st->is_display_lock);
			return (DDI_FAILURE);
		}
		cmn_err(CE_NOTE, "igfx: power display off dc=0x%x",
		    st->is_display_power_ready ?
		    igfx_mmio_read32(st, IGFX_DC_STATE_EN) : 0);
	} else {
		if (igfx_display_power_wake_locked(st) != 0) {
			mutex_exit(&st->is_display_lock);
			return (DDI_FAILURE);
		}
		cmn_err(CE_NOTE, "igfx: power display on dc=0x%x",
		    st->is_display_power_ready ?
		    igfx_mmio_read32(st, IGFX_DC_STATE_EN) : 0);
	}
	mutex_exit(&st->is_display_lock);
	return (DDI_SUCCESS);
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
igfx_vm_ensure_pt_locked(igfx_state_t *st, igfx_vm_t *vm, uint32_t pde,
    boolean_t *created)
{
	igfx_pt_page_t *pt;
	uint64_t *pd;

	if (created != NULL)
		*created = B_FALSE;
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
	if (created != NULL)
		*created = B_TRUE;
	return (0);
}

static void
igfx_vm_drop_pt_locked(igfx_vm_t *vm, uint32_t pde)
{
	igfx_pt_page_t *pt;
	uint64_t *pd;

	pt = vm->iv_pt[pde];
	if (pt == NULL)
		return;
	vm->iv_pt[pde] = NULL;
	pd = (uint64_t *)vm->iv_pd.idb_vaddr;
	pd[pde] = 0;
	membar_producer();
	(void) ddi_dma_sync(vm->iv_pd.idb_handle, 0, 0,
	    DDI_DMA_SYNC_FORDEV);
	igfx_dma_free(&pt->ipp_dma);
	kmem_free(pt, sizeof (*pt));
	vm->iv_invalidate = B_TRUE;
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
	uint32_t new_pdes[4];
	uint32_t new_pde_count = 0;
	boolean_t fail_inject = B_FALSE;
	boolean_t fail_pte = B_FALSE;
	uint64_t pva;
	uint64_t end;
	int rc = 0;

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
	if (st->is_bringup_fault_inject) {
		uint32_t magic = *(volatile uint32_t *)bo_kvaddr;

		if (magic == IGFX_VM_FAIL_MAGIC)
			fail_inject = B_TRUE;
		else if (magic == IGFX_VM_FAIL_PTE_MAGIC)
			fail_pte = B_TRUE;
		else if (magic == IGFX_VM_FAIL_DMA_MAGIC) {
			mutex_exit(&st->is_vm_lock);
			kmem_free(map, sizeof (*map));
			return (ENOMEM);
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
		boolean_t created = B_FALSE;

		if (igfx_vm_ensure_pt_locked(st, vm, pde, &created) != 0) {
			rc = ENOMEM;
			goto fail_bind;
		}
		if (created && new_pde_count <
		    sizeof (new_pdes) / sizeof (new_pdes[0]))
			new_pdes[new_pde_count++] = pde;
		if (fail_pte) {
			rc = ENOMEM;
			goto fail_bind;
		}
		if (fail_inject && new_pde_count > 0) {
			rc = ENOMEM;
			goto fail_bind;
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

fail_bind:
	while (new_pde_count > 0) {
		new_pde_count--;
		igfx_vm_drop_pt_locked(vm, new_pdes[new_pde_count]);
	}
	igfx_dma_map_free(&map->ivm_dma);
	mutex_exit(&st->is_vm_lock);
	kmem_free(map, sizeof (*map));
	return (rc);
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

static uint32_t
igfx_rcs_rpcs_value(void)
{
	uint32_t rpcs;

	rpcs = IGFX_GEN8_RPCS_ENABLE;
	rpcs |= IGFX_GEN8_RPCS_S_CNT_ENABLE |
	    (IGFX_RCS_RPCS_SLICES << IGFX_GEN8_RPCS_S_CNT_SHIFT);
	rpcs |= IGFX_GEN8_RPCS_SS_CNT_ENABLE |
	    (IGFX_RCS_RPCS_SUBSLICES << IGFX_GEN8_RPCS_SS_CNT_SHIFT);
	rpcs |= IGFX_RCS_RPCS_EUS_PER_SS << IGFX_GEN8_RPCS_EU_MAX_SHIFT;
	rpcs |= IGFX_RCS_RPCS_EUS_PER_SS << IGFX_GEN8_RPCS_EU_MIN_SHIFT;
	return (rpcs);
}

static uint32_t *
igfx_rcs_lri(uint32_t *ctx, uint32_t base, boolean_t posted,
    uint32_t count, const uint32_t *offsets, const uint32_t *values)
{
	uint32_t i;

	if (posted)
		*ctx++ = IGFX_MI_LOAD_REGISTER_IMM(count);
	else
		*ctx++ = IGFX_MI_INSTR(0x22, 2 * count - 1);
	for (i = 0; i < count; i++) {
		*ctx++ = base + offsets[i];
		*ctx++ = values[i];
	}
	return (ctx);
}

static void
igfx_rcs_context_init(uint32_t *ctx, uint32_t base, uint32_t ring_ggtt,
    uint32_t ring_tail, uint32_t ring_size)
{
	static const uint32_t regs1[] = {
		0x244, 0x34, 0x30, 0x38, 0x3c, 0x168, 0x140, 0x110,
		0x11c, 0x114, 0x118, 0x1c0, 0x1c4, 0x1c8
	};
	static const uint32_t regs2[] = {
		0x3a8, 0x28c, 0x288, 0x284, 0x280, 0x27c, 0x278, 0x274,
		0x270
	};
	static const uint32_t regs3[] = {
		0xc8
	};
	static const uint32_t regs4[] = {
		0x28, 0x9c, 0xc0, 0x178, 0x17c, 0x358, 0x170, 0x150,
		0x154, 0x158, 0x41c,
		0x600, 0x604, 0x608, 0x60c, 0x610, 0x614, 0x618, 0x61c,
		0x620, 0x624, 0x628, 0x62c, 0x630, 0x634, 0x638, 0x63c,
		0x640, 0x644, 0x648, 0x64c, 0x650, 0x654, 0x658, 0x65c,
		0x660, 0x664, 0x668, 0x66c, 0x670, 0x674, 0x678, 0x67c,
		0x68
	};
	uint32_t vals1[14];
	uint32_t vals2[9];
	uint32_t vals3[1];
	uint32_t vals4[44];
	uint32_t i;

	(void) memset(vals1, 0, sizeof (vals1));
	(void) memset(vals2, 0, sizeof (vals2));
	(void) memset(vals4, 0, sizeof (vals4));
	vals1[0] = 0x000f0009U;
	vals1[1] = 0;
	vals1[2] = ring_tail;
	vals1[3] = ring_ggtt;
	vals1[4] = (ring_size - PAGESIZE) | IGFX_RING_VALID;
	vals3[0] = igfx_rcs_rpcs_value();
	vals4[1] = IGFX_MASKED_DISABLE(IGFX_RING_STOP);

	/*
	 * Gen9 RCS context-state command stream, matching the Linux Gen9
	 * render register-state initialization order.  The PPHWSP page is
	 * separate; this writes the second page of the 22-page context
	 * image.
	 */
	*ctx++ = IGFX_MI_NOOP;
	ctx = igfx_rcs_lri(ctx, base, B_TRUE, 14, regs1, vals1);
	for (i = 0; i < 3; i++)
		*ctx++ = IGFX_MI_NOOP;
	ctx = igfx_rcs_lri(ctx, base, B_TRUE, 9, regs2, vals2);
	for (i = 0; i < 13; i++)
		*ctx++ = IGFX_MI_NOOP;
	ctx = igfx_rcs_lri(ctx, base, B_FALSE, 1, regs3, vals3);
	for (i = 0; i < 13; i++)
		*ctx++ = IGFX_MI_NOOP;
	ctx = igfx_rcs_lri(ctx, base, B_TRUE, 44, regs4, vals4);
	*ctx++ = IGFX_MI_BATCH_BUFFER_END;
}

static boolean_t
igfx_vm_range_writable(igfx_state_t *st, igfx_vm_t *vm, uint64_t addr,
    uint64_t length)
{
	igfx_vm_mapping_t *m;
	boolean_t ok = B_FALSE;

	if (st == NULL || vm == NULL || length == 0 ||
	    addr > IGFX_PPGTT_MAX_VA - length)
		return (B_FALSE);
	mutex_enter(&st->is_vm_lock);
	for (m = list_head(&vm->iv_mappings); m != NULL;
	    m = list_next(&vm->iv_mappings, m)) {
		uint64_t off;

		if ((m->ivm_prot & GDI_VM_PROT_WRITE) == 0)
			continue;
		if (addr < m->ivm_va)
			continue;
		off = addr - m->ivm_va;
		if (off > m->ivm_length)
			continue;
		if (length > m->ivm_length - off)
			continue;
		ok = B_TRUE;
		break;
	}
	mutex_exit(&st->is_vm_lock);
	return (ok);
}

/*
 * Validate the user-supplied command stream before any engine programming.
 * The supported subset is deliberately small and confined to MI no-ops,
 * user interrupts, arbitration hints and immediate dword stores into
 * writable mappings of the caller's VM.  Register/MMIO writes, nested batch
 * starts, indirect buffers and all other instructions are rejected so a
 * command buffer cannot escape the caller's VM or touch privileged engine
 * state.  The stream must end with MI_BATCH_BUFFER_END; trailing bytes after
 * the end are ignored.
 */
static int
igfx_command_validate(igfx_state_t *st, igfx_job_t *job)
{
	const uint32_t *words;
	uint32_t count;
	uint32_t exec_len = 0;
	uint32_t i;
	uint32_t word;
	uint64_t addr;
	boolean_t found_end = B_FALSE;

	if (st == NULL || job == NULL || job->ij_vm == NULL ||
	    job->ij_cmd_mapping == NULL || job->ij_cmd_kvaddr == NULL ||
	    job->ij_cmd_length == 0 ||
	    job->ij_cmd_length > IGFX_COMMAND_MAX_BYTES ||
	    (job->ij_cmd_length & (GDI_COMMAND_ALIGNMENT - 1)) != 0 ||
	    job->ij_cmd_bo_size == 0 ||
	    job->ij_cmd_length > job->ij_cmd_bo_size ||
	    (job->ij_cmd_prot & GDI_VM_PROT_READ) == 0)
		return (-1);
	words = (const uint32_t *)job->ij_cmd_kvaddr;
	count = (uint32_t)(job->ij_cmd_length / sizeof (uint32_t));
	for (i = 0; i < count; i++) {
		word = words[i];
		if (word == IGFX_MI_NOOP ||
		    word == IGFX_MI_USER_INTERRUPT ||
		    word == IGFX_MI_ARB_ON_OFF ||
		    word == (IGFX_MI_ARB_ON_OFF | IGFX_MI_ARB_ENABLE) ||
		    word == IGFX_MI_ARB_CHECK)
			continue;
		if (word == IGFX_MI_STORE_DWORD_IMM_GEN4) {
			if (i + 3 >= count) {
				cmn_err(CE_WARN,
				    "igfx: command truncated store at word %u",
				    i);
				return (-1);
			}
			addr = (uint64_t)words[i + 1] |
			    ((uint64_t)words[i + 2] << 32);
			if ((addr & (sizeof (uint32_t) - 1)) != 0 ||
			    addr > IGFX_PPGTT_MAX_VA - sizeof (uint32_t) ||
			    !igfx_vm_range_writable(st, job->ij_vm, addr,
			    sizeof (uint32_t))) {
				cmn_err(CE_WARN,
				    "igfx: command store outside writable "
				    "VM range addr=0x%llx",
				    (u_longlong_t)addr);
				return (-1);
			}
			i += 3;
			continue;
		}
		if (word == IGFX_MI_BATCH_BUFFER_END) {
			exec_len = i * (uint32_t)sizeof (uint32_t);
			found_end = B_TRUE;
			break;
		}
		cmn_err(CE_WARN,
		    "igfx: command rejected word[%u]=0x%x", i, word);
		return (-1);
	}
	if (!found_end) {
		cmn_err(CE_WARN, "igfx: command missing batch end");
		return (-1);
	}
	job->ij_cmd_exec_len = exec_len;
	return (0);
}

static int
igfx_blitter_exec(igfx_state_t *st, uint32_t engine,
    igfx_scratch_t *scratch, uint32_t scratch_ggtt, uint64_t dest_addr,
    boolean_t use_ggtt, boolean_t use_ppgtt, uint64_t pd_dma,
    uint32_t ctx_tag, volatile uint32_t *dest_cpu, uint32_t pattern,
    const char *label, igfx_job_t *job, ddi_dma_handle_t dest_dma)
{
	const igfx_engine_info_t *info = igfx_engine_info(engine);
	uint32_t *hws;
	uint32_t *ctx;
	uint32_t *ctx_base;
	uint32_t *ring;
	uint32_t *batch;
	uint32_t base;
	uint32_t ring_ggtt;
	uint32_t ctx_ggtt;
	uint32_t batch_ggtt;
	uint32_t hws_ggtt;
	uint32_t ccid;
	uint32_t ring_tail;
	uint32_t irq_seq = 0;
	uint32_t i;
	hrtime_t deadline;
	clock_t slice;
	uint32_t esr;
	uint32_t eir;
	boolean_t use_irq;
	boolean_t got_irq = B_FALSE;
	boolean_t canceled;
	boolean_t fault_inject;
	boolean_t irq_loss;
	boolean_t reset_fail_once;
	boolean_t command_job;
	uint32_t cmd_off;
	int attempt;

	if (info == NULL || scratch == NULL || scratch->isc_vaddr == NULL)
		return (-1);
	base = info->iei_mmio_base;
	ring_ggtt = scratch_ggtt + info->iei_ring_off;
	ctx_ggtt = scratch_ggtt + info->iei_ctx_off;
	batch_ggtt = scratch_ggtt + info->iei_batch_off;
	hws_ggtt = scratch_ggtt + info->iei_hws_off;
	command_job = (job != NULL &&
	    (job->ij_flags & GDI_JOB_FLAG_COMMAND) != 0);
	cmd_off = info->iei_scratch_pages * PAGESIZE;

	fault_inject = (job != NULL &&
	    (job->ij_flags & GDI_JOB_FLAG_TEST_FAULT) != 0);
	irq_loss = (job != NULL && st->is_bringup_fault_inject &&
	    pattern == IGFX_JOB_IRQ_LOSS_MAGIC);
	reset_fail_once = (job != NULL && st->is_bringup_fault_inject &&
	    pattern == IGFX_JOB_RESET_FAIL_MAGIC);
	if (reset_fail_once) {
		/*
		 * Exercise the injected reset-failure path without submitting
		 * an invalid batch.  A real engine fault followed by a failed
		 * reset can leave the engine unresponsive to a subsequent
		 * reset attempt; the TEST_FAULT path separately covers engine
		 * fault detection and successful reset.
		 */
		mutex_enter(&st->is_job_lock);
		st->is_fault_reset_once[engine] = B_TRUE;
		st->is_fault_count++;
		mutex_exit(&st->is_job_lock);
		igfx_job_stage(job, IGFX_JOB_STAGE_FAULT_RESET);
		if (igfx_engine_reset_locked(st, engine) != 0) {
			igfx_mark_wedged(st, engine,
			    "engine fault reset failed");
			return (-1);
		}
	}
	if (job != NULL && st->is_bringup_fault_inject &&
	    pattern == IGFX_JOB_STOP_FAIL_MAGIC) {
		igfx_mark_wedged(st, engine,
		    "injected engine stop failure");
		return (-1);
	}
	mutex_enter(&st->is_job_lock);
	canceled = (job != NULL && job->ij_canceled);
	mutex_exit(&st->is_job_lock);
	if (canceled)
		return (-1);
	igfx_job_stage(job, IGFX_JOB_STAGE_ENGINE_STOP_PRE);
	if (igfx_engine_stop_locked(st, engine) != 0) {
		igfx_mark_wedged(st, engine,
		    "engine stop failed before submit");
		return (-1);
	}
	esr = igfx_mmio_read32(st, IGFX_RING_ESR(base));
	if ((esr & IGFX_RING_ESR_ERROR_MASK) != 0) {
		cmn_err(CE_WARN, "igfx: %s stale engine fault esr=0x%x",
		    label, esr);
		mutex_enter(&st->is_job_lock);
		st->is_fault_count++;
		mutex_exit(&st->is_job_lock);
		if (igfx_engine_reset_locked(st, engine) != 0) {
			igfx_mark_wedged(st, engine,
			    "stale fault reset failed");
			return (-1);
		}
	}

	for (attempt = 0; attempt < 2; attempt++) {
		igfx_job_stage(job, IGFX_JOB_STAGE_RING_BUILD);
		(void) memset(scratch->isc_vaddr, 0, scratch->isc_size);
		batch_ggtt = scratch_ggtt + (command_job ? cmd_off :
		    info->iei_batch_off);

		hws = (uint32_t *)(scratch->isc_vaddr + info->iei_hws_off);
		for (i = 0; i < 12; i++)
			hws[0x10 + i] = 0xffffffffU;
		hws[0x1f] = 5;

		ring = (uint32_t *)(scratch->isc_vaddr +
		    info->iei_ring_off);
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
		    (uint8_t *)(scratch->isc_vaddr + info->iei_ring_off));

		ctx_base = (uint32_t *)(scratch->isc_vaddr +
		    info->iei_ctx_off + PAGESIZE);
		if (info->iei_render) {
			igfx_rcs_context_init(ctx_base, base, ring_ggtt,
			    ring_tail, info->iei_ring_size);
		} else {
			ctx = ctx_base;
			*ctx++ = IGFX_MI_NOOP;
			*ctx++ = IGFX_MI_LOAD_REGISTER_IMM(6);
			*ctx++ = IGFX_RING_CONTEXT_CONTROL(base);
			*ctx++ = 0x000f0009U;
			*ctx++ = base + 0x034;
			*ctx++ = 0;
			*ctx++ = base + 0x030;
			*ctx++ = ring_tail;
			*ctx++ = base + 0x038;
			*ctx++ = ring_ggtt;
			*ctx++ = base + 0x03c;
			*ctx++ = (info->iei_ring_size - PAGESIZE) |
			    IGFX_RING_VALID;
			*ctx++ = base + 0x09c;
			*ctx++ = IGFX_MASKED_DISABLE(IGFX_RING_STOP);
			*ctx++ = IGFX_MI_BATCH_BUFFER_END;
		}

		if (command_job) {
			uint8_t *cmd_dst = scratch->isc_vaddr + cmd_off;
			uint8_t *batch_dst;

			if (job->ij_cmd_exec_len > 0) {
				(void) memcpy(cmd_dst, job->ij_cmd_kvaddr,
				    job->ij_cmd_exec_len);
			}
			batch_dst = cmd_dst + job->ij_cmd_exec_len;
			batch = (uint32_t *)batch_dst;
			*batch++ = IGFX_MI_STORE_DWORD_IMM_GEN4 |
			    IGFX_MI_USE_GGTT;
			*batch++ = (uint32_t)dest_addr;
			*batch++ = (uint32_t)(dest_addr >> 32);
			*batch++ = pattern;
			*batch++ = IGFX_MI_BATCH_BUFFER_END;
		} else {
			batch = (uint32_t *)(scratch->isc_vaddr +
			    info->iei_batch_off);
			if (fault_inject) {
				/*
				 * Controlled fault-containment hook: an invalid
				 * command must raise an engine fault, be
				 * detected and reset, and fail only this job.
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
		}

		*dest_cpu = 0;
		membar_producer();
		(void) ddi_dma_sync(scratch->isc_dma.idm_handle, 0, 0,
		    DDI_DMA_SYNC_FORDEV);

		igfx_mmio_write32(st, IGFX_RING_EIR(base), 0xffffffffU);
		igfx_mmio_write32(st, IGFX_RING_EMR(base), ~(uint32_t)1);
		/*
		 * Controlled fault-injection jobs deliberately execute an
		 * invalid batch.  Poll ESR instead of waiting for a ring
		 * interrupt so a faulted engine cannot hold an interrupt source
		 * asserted for the full completion timeout before reset.
		 */
		use_irq = st->is_irq_active && !fault_inject;
		if (use_irq) {
			igfx_gt_irq_clear_engine(st, engine);
			mutex_enter(&st->is_job_lock);
			irq_seq = st->is_irq_seq[engine];
			mutex_exit(&st->is_job_lock);
		}
		igfx_mmio_write32(st, IGFX_RING_IMR(base),
		    use_irq ? ~info->iei_irq_bit : 0xffffffffU);
		igfx_mmio_write32(st, IGFX_RING_MODE_GEN7(base),
		    IGFX_MASKED_ENABLE(IGFX_RUN_LIST_ENABLE));
		igfx_mmio_write32(st, IGFX_RING_MI_MODE(base),
		    IGFX_MASKED_DISABLE(IGFX_RING_STOP));
		igfx_mmio_write32(st, IGFX_RING_HWS_PGA(base), hws_ggtt);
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
		igfx_job_stage(job, IGFX_JOB_STAGE_SUBMIT);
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
		igfx_job_stage(job, use_irq ? IGFX_JOB_STAGE_WAIT_IRQ :
		    IGFX_JOB_STAGE_WAIT_POLL);

		if (use_irq) {
			deadline = gethrtime() + 1000000000ULL;
			slice = drv_usectohz(10000);
			if (slice <= 0)
				slice = 1;
			got_irq = B_FALSE;
			canceled = B_FALSE;
			if (irq_loss) {
				drv_usecwait(1000);
				mutex_enter(&st->is_job_lock);
				if (job != NULL && job->ij_canceled)
					canceled = B_TRUE;
				mutex_exit(&st->is_job_lock);
			} else {
				for (;;) {
					esr = igfx_mmio_read32(st,
					    IGFX_RING_ESR(base));
					if ((esr &
					    IGFX_RING_ESR_ERROR_MASK) != 0)
						break;
					mutex_enter(&st->is_job_lock);
					if (st->is_irq_seq[engine] != irq_seq) {
						got_irq = B_TRUE;
						irq_seq =
						    st->is_irq_seq[engine];
					}
					if (job != NULL &&
					    job->ij_canceled)
						canceled = B_TRUE;
					if (canceled ||
					    gethrtime() >= deadline ||
					    (got_irq &&
					    *dest_cpu == pattern)) {
						mutex_exit(&st->is_job_lock);
						break;
					}
					(void) cv_reltimedwait(
					    &st->is_job_cv,
					    &st->is_job_lock, slice,
					    TR_CLOCK_TICK);
					mutex_exit(&st->is_job_lock);
				}
			}
			if (canceled)
				return (-1);
			if (dest_dma != NULL) {
				(void) ddi_dma_sync(dest_dma, 0, 0,
				    DDI_DMA_SYNC_FORKERNEL);
			}
			esr = igfx_mmio_read32(st, IGFX_RING_ESR(base));
			if ((esr & IGFX_RING_ESR_ERROR_MASK) != 0) {
				igfx_job_stage(job,
				    IGFX_JOB_STAGE_FAULT_DETECT);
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
				igfx_job_stage(job,
				    IGFX_JOB_STAGE_FAULT_RESET);
				if (igfx_engine_reset_locked(st, engine) != 0) {
					igfx_mark_wedged(st, engine,
					    "engine fault reset failed");
					return (-1);
				}
				if (fault_inject || command_job)
					return (-1);
				continue;
			}
			if (got_irq && *dest_cpu == pattern)
				break;
		} else {
			for (i = 0; i < 100000; i++) {
				if ((i & 0xf) == 0 &&
				    (igfx_mmio_read32(st, IGFX_RING_ESR(base)) &
				    IGFX_RING_ESR_ERROR_MASK) != 0)
					break;
				if (!fault_inject && *dest_cpu == pattern)
					break;
				drv_usecwait(10);
			}
			esr = igfx_mmio_read32(st, IGFX_RING_ESR(base));
			if ((esr & IGFX_RING_ESR_ERROR_MASK) != 0) {
				igfx_job_stage(job,
				    IGFX_JOB_STAGE_FAULT_DETECT);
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
				igfx_job_stage(job,
				    IGFX_JOB_STAGE_FAULT_RESET);
				if (igfx_engine_reset_locked(st, engine) != 0) {
					igfx_mark_wedged(st, engine,
					    "engine fault reset failed");
					return (-1);
				}
				if (fault_inject || command_job)
					return (-1);
				continue;
			}
			if (!fault_inject && *dest_cpu == pattern)
				break;
		}
		cmn_err(CE_WARN,
		    "igfx: %s attempt %d timeout dest=0x%x "
		    "mi_mode=0x%x head=0x%x tail=0x%x esr=0x%x eir=0x%x "
		    "acthd=0x%x ipeir=0x%x ipehr=0x%x use_irq=%d "
		    "got_irq=%d irq_seq=%u ring_imr=0x%x gt_ier=0x%x "
		    "gt_imr=0x%x gt_iir=0x%x",
		    label, attempt, *dest_cpu,
		    igfx_mmio_read32(st, IGFX_RING_MI_MODE(base)),
		    igfx_mmio_read32(st, IGFX_RING_HEAD(base)),
		    igfx_mmio_read32(st, IGFX_RING_TAIL(base)),
		    igfx_mmio_read32(st, IGFX_RING_ESR(base)),
		    igfx_mmio_read32(st, IGFX_RING_EIR(base)),
		    igfx_mmio_read32(st, IGFX_RING_ACTHD(base)),
		    igfx_mmio_read32(st, IGFX_RING_IPEIR(base)),
		    igfx_mmio_read32(st, IGFX_RING_IPEHR(base)),
		    use_irq, got_irq, st->is_irq_seq[engine],
		    igfx_mmio_read32(st, IGFX_RING_IMR(base)),
		    igfx_mmio_read32(st,
		    IGFX_GEN8_GT_IER(info->iei_irq_bank)),
		    igfx_mmio_read32(st,
		    IGFX_GEN8_GT_IMR(info->iei_irq_bank)),
		    igfx_mmio_read32(st,
		    IGFX_GEN8_GT_IIR(info->iei_irq_bank)));
		mutex_enter(&st->is_job_lock);
		st->is_fault_count++;
		mutex_exit(&st->is_job_lock);
		igfx_job_stage(job, IGFX_JOB_STAGE_TIMEOUT_RESET);
		if (igfx_engine_reset_locked(st, engine) != 0) {
			igfx_mark_wedged(st, engine, "timeout reset failed");
			return (-1);
		}
		if (command_job)
			return (-1);
	}
	if (attempt == 2)
		return (-1);
	igfx_job_stage(job, IGFX_JOB_STAGE_ENGINE_STOP_POST);
	if (igfx_engine_stop_locked(st, engine) != 0) {
		igfx_mark_wedged(st, engine,
		    "engine stop failed after submit");
		return (-1);
	}
	/*
	 * Drain any remaining GT interrupt status from this job.  A command
	 * job may complete via the kernel completion store before its ring
	 * user interrupt is delivered; leaving that status pending would keep
	 * the master IRQ indication asserted and prevent later MSI edges.
	 */
	igfx_gt_irq_clear_engine(st, engine);
	return (0);
}

static int
igfx_selftest(igfx_state_t *st)
{
	igfx_scratch_t scratch;
	volatile uint32_t *dest;
	uint32_t dest_ggtt;
	uint32_t i;
	int fw_held = 0;
	int stopped = 0;
	boolean_t locked = B_FALSE;
	int rc = -1;

	(void) memset(&scratch, 0, sizeof (scratch));
	if (igfx_scratch_alloc(st, IGFX_SELFTEST_SIZE, &scratch) != 0)
		return (-1);

	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0)
			goto out;
		fw_held = 1;
	}

	mutex_enter(&st->is_engine_lock[IGFX_ENGINE_BCS]);
	locked = B_TRUE;
	dest_ggtt = scratch.isc_ggtt.igm_base + IGFX_SELFTEST_DEST_OFF;
	dest = (volatile uint32_t *)(scratch.isc_vaddr +
	    IGFX_SELFTEST_DEST_OFF);
	if (igfx_blitter_exec(st, IGFX_ENGINE_BCS, &scratch,
	    scratch.isc_ggtt.igm_base, dest_ggtt, B_TRUE, B_FALSE, 0, 1,
	    dest, IGFX_SELFTEST_PATTERN, "selftest", NULL, NULL) != 0)
		goto out;

	cmn_err(CE_NOTE,
	    "igfx: blitter selftest ok dest=0x%x head=0x%x tail=0x%x",
	    *dest, igfx_mmio_read32(st, IGFX_RING_HEAD(IGFX_BLT_MMIO_BASE)),
	    igfx_mmio_read32(st, IGFX_RING_TAIL(IGFX_BLT_MMIO_BASE)));
	rc = 0;

out:
	if (fw_held && locked &&
	    igfx_engine_stop_locked(st, IGFX_ENGINE_BCS) == 0)
		stopped = 1;
	if (fw_held) {
		for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++)
			igfx_fw_put(st, i);
	}
	if (!fw_held || stopped) {
		igfx_scratch_free(st, &scratch);
	} else {
		cmn_err(CE_WARN,
		    "igfx: leaving selftest mappings pinned; "
		    "engine stop failed");
	}
	if (locked)
		mutex_exit(&st->is_engine_lock[IGFX_ENGINE_BCS]);
	return (rc);
}

static int
igfx_run_job(igfx_state_t *st, igfx_job_t *job)
{
	const igfx_engine_info_t *info;
	igfx_scratch_t scratch;
	igfx_dma_map_t bo_map;
	igfx_ggtt_map_t bo_ggtt_map;
	volatile uint32_t *dest = NULL;
	uint64_t dest_addr = 0;
	uint64_t pd_dma = 0;
	ddi_dma_handle_t dest_dma = NULL;
	uint64_t bo_pages[IGFX_GGTT_JOB_MAX_PAGES];
	uint32_t bo_page_count = 0;
	uint32_t ctx_tag;
	uint32_t pattern = 0;
	uint32_t i;
	uint32_t cmd_pages = 0;
	size_t scratch_size;
	boolean_t command_job;
	boolean_t use_ppgtt;
	int fw_held = 0;
	int safe;
	int rc = -1;

	info = igfx_engine_info(job->ij_engine);
	if (info == NULL) {
		cmn_err(CE_WARN, "igfx: job invalid engine=%u",
		    job->ij_engine);
		return (-1);
	}
	command_job = (job->ij_flags & GDI_JOB_FLAG_COMMAND) != 0;
	if (command_job) {
		if (job->ij_vm == NULL || job->ij_cmd_mapping == NULL ||
		    job->ij_cmd_kvaddr == NULL || job->ij_cmd_length == 0 ||
		    job->ij_cmd_bo_size == 0 ||
		    job->ij_cmd_length > IGFX_COMMAND_MAX_BYTES ||
		    (job->ij_cmd_length & (GDI_COMMAND_ALIGNMENT - 1)) != 0) {
			cmn_err(CE_WARN,
			    "igfx: job %llu invalid command descriptor",
			    (u_longlong_t)job->ij_job_id);
			return (-1);
		}
		if (igfx_command_validate(st, job) != 0) {
			cmn_err(CE_WARN,
			    "igfx: job %llu command validation failed",
			    (u_longlong_t)job->ij_job_id);
			return (-1);
		}
		use_ppgtt = B_TRUE;
		pd_dma = job->ij_vm->iv_pd_dma;
	} else {
		if (job->ij_bo_kvaddr == NULL ||
		    job->ij_bo_size < 2 * sizeof (uint32_t)) {
			cmn_err(CE_WARN,
			    "igfx: job missing BO kvaddr=%p size=0x%llx",
			    job->ij_bo_kvaddr,
			    (u_longlong_t)job->ij_bo_size);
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
			    job->ij_vm_length >
			    IGFX_PPGTT_MAX_VA - job->ij_vm_va ||
			    (job->ij_vm_prot & GDI_VM_PROT_WRITE) == 0) {
				cmn_err(CE_WARN,
				    "igfx: job invalid VM mapping "
				    "va=0x%llx len=0x%llx prot=0x%x",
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
	}

	(void) memset(&scratch, 0, sizeof (scratch));
	(void) memset(&bo_map, 0, sizeof (bo_map));
	(void) memset(&bo_ggtt_map, 0, sizeof (bo_ggtt_map));
	if (command_job) {
		cmd_pages = (uint32_t)((job->ij_cmd_length +
		    IGFX_COMMAND_TAIL_DWORDS * sizeof (uint32_t) +
		    PAGESIZE - 1) / PAGESIZE);
		scratch_size = ((size_t)info->iei_scratch_pages +
		    cmd_pages) * PAGESIZE;
	} else {
		scratch_size = (size_t)info->iei_scratch_pages * PAGESIZE;
	}
	igfx_job_stage(job, IGFX_JOB_STAGE_SCRATCH_ALLOC);
	if (igfx_scratch_alloc(st, scratch_size, &scratch) != 0) {
		cmn_err(CE_WARN, "igfx: job scratch alloc failed engine=%u",
		    job->ij_engine);
		return (-1);
	}
	if (command_job) {
		pattern = IGFX_COMMAND_PATTERN;
		dest = (volatile uint32_t *)(scratch.isc_vaddr +
		    info->iei_dest_off);
		dest_addr = (uint64_t)scratch.isc_ggtt.igm_base +
		    info->iei_dest_off;
		dest_dma = NULL;
	}
	igfx_job_stage(job, IGFX_JOB_STAGE_BO_BIND);
	if (!use_ppgtt &&
	    igfx_dma_bind_pages(st, job->ij_bo_kvaddr, job->ij_bo_size,
	    &bo_map, bo_pages, &bo_page_count) != 0) {
		cmn_err(CE_WARN,
		    "igfx: job BO DMA bind failed size=0x%llx",
		    (u_longlong_t)job->ij_bo_size);
		goto out;
	}

	igfx_job_stage(job, IGFX_JOB_STAGE_FW_HOLD);
	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0)
			goto out;
		fw_held = 1;
	}

	if (!use_ppgtt) {
		igfx_job_stage(job, IGFX_JOB_STAGE_GGTT_MAP);
		if (igfx_ggtt_map(st, bo_pages, bo_page_count,
		    &bo_ggtt_map) != 0) {
			cmn_err(CE_WARN, "igfx: job BO GGTT map failed");
			goto out;
		}
		dest_addr = bo_ggtt_map.igm_base + sizeof (uint32_t);
		dest_dma = bo_map.idm_handle;
	} else if (!command_job) {
		dest_addr = job->ij_vm_va + sizeof (uint32_t);
	}
	ctx_tag = (uint32_t)(job->ij_job_id & 0x1fffffU);
	if (ctx_tag == 0)
		ctx_tag = 1;
	if (command_job) {
		cmn_err(CE_NOTE,
		    "igfx: job %llu engine=%u command scratch=0x%x "
		    "pd=0x%llx va=0x%llx len=0x%llx pages=%u",
		    (u_longlong_t)job->ij_job_id, job->ij_engine,
		    scratch.isc_ggtt.igm_base,
		    (u_longlong_t)pd_dma,
		    (u_longlong_t)job->ij_cmd_va,
		    (u_longlong_t)job->ij_cmd_length,
		    cmd_pages);
	} else if (use_ppgtt) {
		cmn_err(CE_NOTE,
		    "igfx: job %llu engine=%u ppgtt scratch=0x%x "
		    "pd=0x%llx va=0x%llx pages=%u",
		    (u_longlong_t)job->ij_job_id, job->ij_engine,
		    scratch.isc_ggtt.igm_base,
		    (u_longlong_t)pd_dma,
		    (u_longlong_t)job->ij_vm_va,
		    (uint32_t)(job->ij_vm_length / PAGESIZE));
	} else {
		cmn_err(CE_NOTE,
		    "igfx: job %llu engine=%u ggtt scratch=0x%x "
		    "bo=0x%x pages=%u",
		    (u_longlong_t)job->ij_job_id, job->ij_engine,
		    scratch.isc_ggtt.igm_base,
		    bo_ggtt_map.igm_base, bo_page_count);
	}
	if (igfx_blitter_exec(st, job->ij_engine, &scratch,
	    scratch.isc_ggtt.igm_base, dest_addr,
	    !use_ppgtt, use_ppgtt, pd_dma, ctx_tag, dest,
	    pattern, command_job ? "command" : "job", job, dest_dma) != 0) {
		cmn_err(CE_WARN, "igfx: job engine execution failed");
		goto out;
	}
	rc = 0;

out:
	igfx_job_stage(job, IGFX_JOB_STAGE_ENGINE_STOP_POST);
	safe = 1;
	if (fw_held)
		safe = igfx_engine_stop_locked(st, job->ij_engine) == 0;
	if (safe) {
		if (bo_ggtt_map.igm_mapped)
			igfx_ggtt_unmap(st, &bo_ggtt_map);
		igfx_scratch_free(st, &scratch);
	}
	if (fw_held) {
		for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++)
			igfx_fw_put(st, i);
	}
	if (!safe) {
		igfx_mark_wedged(st, job->ij_engine,
		    "engine stop failed after job");
		cmn_err(CE_WARN,
		    "igfx: leaving job mappings pinned; engine stop failed");
		return (-2);
	}
	if (!command_job && use_ppgtt && job->ij_mapping != NULL) {
		(void) ddi_dma_sync(job->ij_mapping->ivm_dma.idm_handle,
		    0, 0, DDI_DMA_SYNC_FORKERNEL);
	} else if (!command_job && bo_map.idm_bound) {
		(void) ddi_dma_sync(bo_map.idm_handle, 0, 0,
		    DDI_DMA_SYNC_FORKERNEL);
	}
	if (!use_ppgtt)
		igfx_dma_map_free(&bo_map);
	return (rc);
}

static void
igfx_job_worker(void *arg)
{
	igfx_job_t *job = arg;
	igfx_state_t *st = job->ij_state;
	uint32_t engine = job->ij_engine;
	boolean_t canceled;
	int rc = -1;

	mutex_enter(&st->is_job_lock);
	st->is_engine_busy_mask |= 1U << engine;
	mutex_exit(&st->is_job_lock);
	igfx_job_stage(job, IGFX_JOB_STAGE_ENGINE_WAIT);

	if ((job->ij_flags & GDI_JOB_FLAG_TEST_STUCK) != 0) {
		mutex_enter(&st->is_engine_lock[engine]);
		igfx_job_stage(job, IGFX_JOB_STAGE_STUCK_WAIT);
		mutex_enter(&st->is_job_lock);
		while (!job->ij_canceled)
			cv_wait(&st->is_job_cv, &st->is_job_lock);
		mutex_exit(&st->is_job_lock);
		mutex_exit(&st->is_engine_lock[engine]);
		canceled = B_TRUE;
		rc = -1;
	} else {
		mutex_enter(&st->is_job_lock);
		canceled = job->ij_canceled;
		mutex_exit(&st->is_job_lock);
		if (!canceled) {
			mutex_enter(&st->is_engine_lock[engine]);
			mutex_enter(&st->is_job_lock);
			canceled = job->ij_canceled;
			mutex_exit(&st->is_job_lock);
			if (!canceled) {
				igfx_job_stage(job, IGFX_JOB_STAGE_RUN_PREP);
				rc = igfx_run_job(st, job);
			}
			mutex_exit(&st->is_engine_lock[engine]);
			igfx_job_stage(job, IGFX_JOB_STAGE_CLEANUP);
			cmn_err(CE_NOTE, "igfx: job %llu worker rc=%d",
			    (u_longlong_t)job->ij_job_id, rc);
		}
	}

	mutex_enter(&st->is_job_lock);
	canceled = job->ij_canceled;
	job->ij_stage = IGFX_JOB_STAGE_DONE;
	job->ij_stage_ns = gethrtime();
	list_remove(&st->is_jobs, job);
	st->is_engine_busy_mask &= ~(1U << engine);
	mutex_exit(&st->is_job_lock);

	if (job->ij_vm != NULL) {
		mutex_enter(&st->is_vm_lock);
		if (job->ij_vm->iv_active_jobs > 0)
			job->ij_vm->iv_active_jobs--;
		igfx_vm_release_locked(job->ij_vm);
		job->ij_vm = NULL;
		job->ij_mapping = NULL;
		job->ij_cmd_mapping = NULL;
		mutex_exit(&st->is_vm_lock);
	}
	if ((!canceled || job->ij_suspend_cancel) && rc != -2) {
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
	igfx_vm_mapping_t *cmd_mapping = NULL;
	boolean_t command;
	uint32_t allowed_flags;

	if (desc == NULL || desc->gajd_size != sizeof (*desc) ||
	    desc->gajd_version != GDI_ACCEL_JOB_DESC_VERSION ||
	    desc->gajd_reserved != 0 || desc->gajd_reserved0 != 0 ||
	    desc->gajd_cmd_reserved != 0 || desc->gajd_job_id == 0) {
		cmn_err(CE_WARN, "igfx: job submit bad descriptor");
		return (EINVAL);
	}
	command = (desc->gajd_flags & GDI_JOB_FLAG_COMMAND) != 0;
	allowed_flags = GDI_JOB_FLAG_COMMAND | GDI_JOB_FLAG_TEST_FAULT |
	    GDI_JOB_FLAG_TEST_STUCK | GDI_JOB_FLAG_TEST_SUBMIT_FAIL;
	if (igfx_engine_info(desc->gajd_engine) == NULL ||
	    (desc->gajd_flags & ~allowed_flags) != 0 ||
	    ((desc->gajd_flags & GDI_JOB_FLAG_TEST_FAULT) != 0 &&
	    (desc->gajd_flags & GDI_JOB_FLAG_TEST_STUCK) != 0) ||
	    ((desc->gajd_flags & GDI_JOB_FLAG_TEST_SUBMIT_FAIL) != 0 &&
	    (desc->gajd_flags & ~GDI_JOB_FLAG_TEST_SUBMIT_FAIL) != 0) ||
	    (command && (desc->gajd_flags & GDI_JOB_FLAG_TEST_MASK) != 0)) {
		cmn_err(CE_WARN,
		    "igfx: job submit unsupported engine=%u flags=0x%x",
		    desc->gajd_engine, desc->gajd_flags);
		return (EINVAL);
	}
	if (command) {
		if (desc->gajd_vm_id == 0 || desc->gajd_cmd_bo_id == 0 ||
		    desc->gajd_cmd_bo_size == 0 ||
		    desc->gajd_cmd_bo_kvaddr == NULL ||
		    ((uintptr_t)desc->gajd_cmd_bo_kvaddr &
		    (PAGESIZE - 1)) != 0 ||
		    desc->gajd_cmd_mapping_id == 0 ||
		    desc->gajd_cmd_length == 0 ||
		    desc->gajd_cmd_length > IGFX_COMMAND_MAX_BYTES ||
		    (desc->gajd_cmd_length &
		    (GDI_COMMAND_ALIGNMENT - 1)) != 0 ||
		    (desc->gajd_cmd_va &
		    (GDI_COMMAND_ALIGNMENT - 1)) != 0 ||
		    desc->gajd_cmd_va >= IGFX_PPGTT_MAX_VA ||
		    desc->gajd_cmd_length >
		    IGFX_PPGTT_MAX_VA - desc->gajd_cmd_va ||
		    desc->gajd_cmd_offset > desc->gajd_cmd_bo_size ||
		    desc->gajd_cmd_length >
		    desc->gajd_cmd_bo_size - desc->gajd_cmd_offset ||
		    desc->gajd_cmd_prot == 0 ||
		    (desc->gajd_cmd_prot & ~GDI_VM_PROT_MASK) != 0 ||
		    (desc->gajd_cmd_prot & GDI_VM_PROT_READ) == 0 ||
		    desc->gajd_cmd_flags != 0) {
			cmn_err(CE_WARN,
			    "igfx: job submit invalid command descriptor");
			return (EINVAL);
		}
		if (desc->gajd_bo_id == 0) {
			if (desc->gajd_bo_size != 0 ||
			    desc->gajd_bo_kvaddr != NULL ||
			    desc->gajd_vm_mapping_id != 0 ||
			    desc->gajd_vm_va != 0 ||
			    desc->gajd_vm_length != 0 ||
			    desc->gajd_vm_prot != 0) {
				cmn_err(CE_WARN,
				    "igfx: command job bad job BO fields");
				return (EINVAL);
			}
		} else if (desc->gajd_bo_kvaddr == NULL ||
		    desc->gajd_bo_size < 2 * sizeof (uint32_t) ||
		    desc->gajd_bo_size >
		    (uint64_t)IGFX_GGTT_JOB_MAX_PAGES * PAGESIZE ||
		    (desc->gajd_bo_size & (PAGESIZE - 1)) != 0 ||
		    ((uintptr_t)desc->gajd_bo_kvaddr &
		    (PAGESIZE - 1)) != 0 ||
		    desc->gajd_vm_mapping_id == 0 ||
		    desc->gajd_vm_va >= IGFX_PPGTT_MAX_VA ||
		    (desc->gajd_vm_va & (PAGESIZE - 1)) != 0 ||
		    desc->gajd_vm_length == 0 ||
		    (desc->gajd_vm_length & (PAGESIZE - 1)) != 0 ||
		    desc->gajd_vm_length > desc->gajd_bo_size ||
		    desc->gajd_vm_length >
		    IGFX_PPGTT_MAX_VA - desc->gajd_vm_va ||
		    desc->gajd_vm_prot == 0 ||
		    (desc->gajd_vm_prot & ~GDI_VM_PROT_MASK) != 0 ||
		    (desc->gajd_vm_prot & GDI_VM_PROT_WRITE) == 0) {
			cmn_err(CE_WARN,
			    "igfx: command job invalid job BO");
			return (EINVAL);
		}
	} else {
		if (desc->gajd_bo_id == 0 ||
		    desc->gajd_bo_kvaddr == NULL ||
		    desc->gajd_bo_size < 2 * sizeof (uint32_t) ||
		    desc->gajd_bo_size >
		    (uint64_t)IGFX_GGTT_JOB_MAX_PAGES * PAGESIZE ||
		    (desc->gajd_bo_size & (PAGESIZE - 1)) != 0 ||
		    ((uintptr_t)desc->gajd_bo_kvaddr &
		    (PAGESIZE - 1)) != 0) {
			cmn_err(CE_WARN,
			    "igfx: job submit invalid BO kvaddr=%p size=0x%llx",
			    desc->gajd_bo_kvaddr,
			    (u_longlong_t)desc->gajd_bo_size);
			return (EINVAL);
		}
		if (desc->gajd_vm_id == 0) {
			if (desc->gajd_vm_mapping_id != 0 ||
			    desc->gajd_vm_va != 0 ||
			    desc->gajd_vm_length != 0 ||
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
		    desc->gajd_vm_length >
		    IGFX_PPGTT_MAX_VA - desc->gajd_vm_va ||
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
		if (desc->gajd_cmd_bo_id != 0 ||
		    desc->gajd_cmd_bo_size != 0 ||
		    desc->gajd_cmd_bo_kvaddr != NULL ||
		    desc->gajd_cmd_mapping_id != 0 ||
		    desc->gajd_cmd_va != 0 ||
		    desc->gajd_cmd_length != 0 ||
		    desc->gajd_cmd_offset != 0 ||
		    desc->gajd_cmd_prot != 0 ||
		    desc->gajd_cmd_flags != 0) {
			cmn_err(CE_WARN,
			    "igfx: fixed job carries command fields");
			return (EINVAL);
		}
	}
	if ((desc->gajd_flags & GDI_JOB_FLAG_TEST_SUBMIT_FAIL) != 0)
		return (EIO);
	if (st->is_taskq == NULL)
		return (ENXIO);
	mutex_enter(&st->is_job_lock);
	if (st->is_suspended) {
		mutex_exit(&st->is_job_lock);
		cmn_err(CE_WARN,
		    "igfx: job submit rejected: device suspended");
		return (EIO);
	}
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
	job->ij_cmd_bo_id = desc->gajd_cmd_bo_id;
	job->ij_cmd_bo_size = desc->gajd_cmd_bo_size;
	job->ij_cmd_mapping_id = desc->gajd_cmd_mapping_id;
	job->ij_cmd_va = desc->gajd_cmd_va;
	job->ij_cmd_length = desc->gajd_cmd_length;
	job->ij_cmd_prot = desc->gajd_cmd_prot;
	job->ij_cmd_flags = desc->gajd_cmd_flags;

	if (desc->gajd_vm_id != 0) {
		mutex_enter(&st->is_vm_lock);
		vm = igfx_vm_find_locked(st, desc->gajd_vm_id);
		if (vm == NULL) {
			mutex_exit(&st->is_vm_lock);
			kmem_free(job, sizeof (*job));
			return (ENOENT);
		}
		if (desc->gajd_bo_id != 0) {
			mapping = igfx_vm_mapping_find_locked(vm,
			    desc->gajd_vm_mapping_id);
			if (mapping == NULL ||
			    mapping->ivm_bo_id != desc->gajd_bo_id ||
			    mapping->ivm_va != desc->gajd_vm_va ||
			    mapping->ivm_length != desc->gajd_vm_length ||
			    mapping->ivm_prot != desc->gajd_vm_prot) {
				mutex_exit(&st->is_vm_lock);
				kmem_free(job, sizeof (*job));
				return (ENOENT);
			}
		}
		if (command) {
			cmd_mapping = igfx_vm_mapping_find_locked(vm,
			    desc->gajd_cmd_mapping_id);
			if (cmd_mapping == NULL ||
			    cmd_mapping->ivm_bo_id != desc->gajd_cmd_bo_id ||
			    cmd_mapping->ivm_prot != desc->gajd_cmd_prot ||
			    desc->gajd_cmd_va < cmd_mapping->ivm_va ||
			    desc->gajd_cmd_offset !=
			    desc->gajd_cmd_va - cmd_mapping->ivm_va ||
			    desc->gajd_cmd_offset > cmd_mapping->ivm_length ||
			    desc->gajd_cmd_length >
			    cmd_mapping->ivm_length - desc->gajd_cmd_offset ||
			    (cmd_mapping->ivm_prot & GDI_VM_PROT_READ) == 0) {
				mutex_exit(&st->is_vm_lock);
				kmem_free(job, sizeof (*job));
				return (ENOENT);
			}
		}
		vm->iv_active_jobs++;
		vm->iv_refcount++;
		job->ij_vm = vm;
		job->ij_mapping = mapping;
		job->ij_cmd_mapping = cmd_mapping;
		mutex_exit(&st->is_vm_lock);
	}
	if (command) {
		job->ij_cmd_kvaddr = (caddr_t)desc->gajd_cmd_bo_kvaddr +
		    desc->gajd_cmd_offset;
	}

	mutex_enter(&st->is_job_lock);
	job->ij_stage = IGFX_JOB_STAGE_QUEUED;
	job->ij_stage_ns = gethrtime();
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
	uint32_t e;

	mutex_init(&st->is_fw_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&st->is_job_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&st->is_gt_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&st->is_watchdog_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&st->is_event_lock, NULL, MUTEX_DRIVER, NULL);
	st->is_event_head = 0;
	st->is_event_tail = 0;
	st->is_event_count = 0;
	st->is_event_dropped = 0;
	st->is_event_draining = B_FALSE;
	st->is_event_taskq = NULL;
	st->is_fm_initialized = B_FALSE;
	st->is_fm_capable = 0;
	st->is_fm_service_degraded = B_FALSE;
	st->is_fm_event_seq = 0;
	st->is_fm_reset_window_ns = 0;
	st->is_fm_reset_window_count = 0;
	st->is_kstat = NULL;
	cv_init(&st->is_watchdog_cv, NULL, CV_DEFAULT, NULL);
	cv_init(&st->is_job_cv, NULL, CV_DEFAULT, NULL);
	list_create(&st->is_jobs, sizeof (igfx_job_t),
	    offsetof(igfx_job_t, ij_link));
	st->is_wedged = B_FALSE;
	st->is_engine_busy_mask = 0;
	st->is_fault_count = 0;
	st->is_reset_count = 0;
	st->is_wedge_count = 0;
	mutex_init(&st->is_vm_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&st->is_vms, sizeof (igfx_vm_t),
	    offsetof(igfx_vm_t, iv_link));
	st->is_taskq = NULL;
	st->is_irq_taskq = NULL;
	st->is_watchdog_taskq = NULL;
	st->is_watchdog_stop = B_FALSE;
	st->is_watchdog_log_ns = 0;
	st->is_wedged_ns = 0;
	st->is_wedged_engine = IGFX_ENGINE_NONE;
	st->is_wedged_reason[0] = '\0';
	for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
		mutex_init(&st->is_engine_lock[e], NULL, MUTEX_DRIVER, NULL);
		st->is_engine_faulted[e] = B_FALSE;
		st->is_fault_reset_once[e] = B_FALSE;
		st->is_irq_seq[e] = 0;
		st->is_irq_work[e].iiw_state = st;
		st->is_irq_work[e].iiw_engine = e;
	}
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
	st->is_display_path_ready = B_FALSE;
	st->is_scanout_active = B_FALSE;
	st->is_scanout_commit = 0;
	st->is_scanout_pixel_clock_khz = 0;
	st->is_scanout_htotal = 0;
	st->is_scanout_vtotal = 0;
	st->is_scanout_frame_usecs = 0;
	st->is_bringup_audio = B_FALSE;
	st->is_bringup_fault_inject = B_FALSE;
	st->is_bringup_firmware = B_FALSE;
	st->is_bringup_power = B_FALSE;
	st->is_display_enabled = B_FALSE;
	st->is_hotplug_enabled = B_FALSE;
	st->is_power_probe_ok = B_FALSE;
	st->is_rc6_enabled = B_FALSE;
	st->is_rc6_armed = B_FALSE;
	st->is_dmc_loaded = B_FALSE;
	st->is_display_power_ready = B_FALSE;
	st->is_display_power_awake = B_FALSE;
	st->is_display_power_pm = B_FALSE;
	st->is_display_power_busy = 0;
	st->is_display_power_idle_count = 0;
	st->is_display_power_wake_count = 0;
	st->is_power_bios_wells = 0;
	st->is_suspended = B_FALSE;
	st->is_fw_probe_ok = B_FALSE;
	(void) memset(&st->is_fw_dmc, 0, sizeof (st->is_fw_dmc));
	(void) memset(&st->is_fw_dmc_image, 0,
	    sizeof (st->is_fw_dmc_image));
	(void) memset(&st->is_fw_guc, 0, sizeof (st->is_fw_guc));
	(void) memset(&st->is_fw_huc, 0, sizeof (st->is_fw_huc));
	(void) memset(&st->is_fw_wopcm, 0, sizeof (st->is_fw_wopcm));
	(void) memset(&st->is_fw_guc_stage, 0,
	    sizeof (st->is_fw_guc_stage));
	(void) memset(&st->is_fw_huc_stage, 0,
	    sizeof (st->is_fw_huc_stage));
	(void) memset(&st->is_fw_huc_rsa_stage, 0,
	    sizeof (st->is_fw_huc_rsa_stage));
	(void) memset(&st->is_fw_log_stage, 0,
	    sizeof (st->is_fw_log_stage));
	(void) memset(&st->is_fw_ads_stage, 0,
	    sizeof (st->is_fw_ads_stage));
	(void) memset(&st->is_fw_ct_stage, 0,
	    sizeof (st->is_fw_ct_stage));
	st->is_fw_ct_fence = 0;
	st->is_fw_hw_started = B_FALSE;
	st->is_fw_hw_loaded = B_FALSE;
	st->is_fw_huc_authenticated = B_FALSE;
	st->is_fw_guc_status = 0;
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
	(void) memset(&st->is_console, 0, sizeof (st->is_console));
	st->is_console_state_captured = B_FALSE;
	st->is_console_touched = B_FALSE;
	st->is_console_dirty = B_FALSE;
	st->is_console_lost = B_FALSE;
	st->is_console_reset_in_progress = B_FALSE;
	st->is_console_fault_inject = B_FALSE;
	st->is_console_fault_inject_pte = B_FALSE;
	st->is_console_epoch = 0;
	st->is_console_restore_attempt_count = 0;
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
	uint32_t e;

	mutex_enter(&st->is_job_lock);
	while ((job = list_head(&st->is_jobs)) != NULL) {
		list_remove(&st->is_jobs, job);
		if (job->ij_vm != NULL) {
			mutex_enter(&st->is_vm_lock);
			if (job->ij_vm->iv_active_jobs > 0)
				job->ij_vm->iv_active_jobs--;
			igfx_vm_release_locked(job->ij_vm);
			mutex_exit(&st->is_vm_lock);
		}
		kmem_free(job, sizeof (*job));
	}
	mutex_exit(&st->is_job_lock);
	list_destroy(&st->is_jobs);
	cv_destroy(&st->is_job_cv);
	for (e = 0; e < IGFX_ENGINE_COUNT; e++)
		mutex_destroy(&st->is_engine_lock[e]);
	mutex_destroy(&st->is_gt_lock);
	mutex_destroy(&st->is_job_lock);
	cv_destroy(&st->is_watchdog_cv);
	mutex_destroy(&st->is_watchdog_lock);
	mutex_destroy(&st->is_event_lock);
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
	uint32_t extensions;
	uint32_t blocks;
	uint32_t i;
	uint32_t len;
	int rc;

	if (buf == NULL || lenp == NULL)
		return (-EINVAL);
	(void) memset(buf, 0, IGFX_EDID_READ_SIZE);
	rc = igfx_gmbus_read_edid_block(st, ddc_pin, 0, buf);
	if (rc != 0) {
		*lenp = 0;
		return (rc);
	}
	extensions = buf[126];
	blocks = 1U + extensions;
	if (blocks > IGFX_EDID_MAX_BLOCKS)
		blocks = IGFX_EDID_MAX_BLOCKS;
	len = blocks * IGFX_EDID_BLOCK_SIZE;
	for (i = 1; i < blocks; i++) {
		rc = igfx_gmbus_read_edid_block(st, ddc_pin,
		    i * IGFX_EDID_BLOCK_SIZE, buf + i * IGFX_EDID_BLOCK_SIZE);
		if (rc != 0) {
			*lenp = i * IGFX_EDID_BLOCK_SIZE;
			return (0);
		}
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
igfx_display_regs_read(igfx_state_t *st, uint32_t pipe, uint32_t trans,
    uint32_t ddi, uint32_t pll, igfx_display_regs_t *r)
{
	uint32_t i;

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
	if (!st->is_scanout_active || st->is_active_connector < 0 ||
	    st->is_active_connector >= (int)st->is_connector_count ||
	    st->is_active_ddi > 1 || st->is_active_trans != 0 ||
	    !st->is_display_path_ready)
		return (ENXIO);
	connector = (uint32_t)st->is_active_connector;
	if (st->is_connectors[connector].gdcd_status !=
	    GDI_DISPLAY_CONNECTOR_CONNECTED)
		return (ENXIO);
	desc = &st->is_connector_audio[connector];
	if ((desc->gdad_flags & GDI_DISPLAY_AUDIO_FLAG_ELD_VALID) == 0)
		return (ENOTSUP);
	if (st->is_audio_enabled)
		return (EBUSY);
	st->is_audio_regs_dirty = B_TRUE;
	st->is_console_touched = B_TRUE;
	st->is_console_dirty = B_TRUE;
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
	st->is_console_touched = B_TRUE;
	st->is_console_dirty = B_TRUE;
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
	if (st->is_suspended) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	if (st->is_console_lost) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	if (!st->is_bringup_audio) {
		mutex_exit(&st->is_display_lock);
		return (ENOTSUP);
	}
	if (igfx_display_power_wake_locked(st) != 0) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	if (st->is_active_connector < 0 ||
	    connector_id != (uint32_t)st->is_active_connector) {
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
	if (st->is_suspended) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	if (st->is_console_lost) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	if (!st->is_bringup_audio) {
		mutex_exit(&st->is_display_lock);
		return (ENOTSUP);
	}
	if (igfx_display_power_wake_locked(st) != 0) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	if (st->is_active_connector < 0 ||
	    connector_id != (uint32_t)st->is_active_connector) {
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



static void
igfx_display_regs_write(igfx_state_t *st, uint32_t pipe, uint32_t trans,
    uint32_t ddi, uint32_t pll, const igfx_display_regs_t *r,
    boolean_t wait)
{
	uint32_t v;
	uint32_t i;

	igfx_mmio_write32(st, igfx_pipe_dspcntr(pipe), 0);
	(void) igfx_mmio_read32(st, igfx_pipe_dspcntr(pipe));
	(void) igfx_display_pipe_off(st, pipe, wait);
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
	    IGFX_VIDEO_DIP_ENABLE_GCP | IGFX_VIDEO_DIP_ENABLE_VS |
	    IGFX_VIDEO_DIP_ENABLE_GMP | IGFX_VIDEO_DIP_ENABLE_VSC));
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
}

static void
igfx_plane_regs_read(igfx_state_t *st, uint32_t pipe, uint32_t hw_plane,
    igfx_plane_regs_t *r)
{
	uint32_t ps = hw_plane == IGFX_PLANE_SPRITE ? 1U : 0U;

	(void) memset(r, 0, sizeof (*r));
	if (hw_plane == IGFX_PLANE_CURSOR) {
		r->ipr_cur_cntr = igfx_mmio_read32(st, IGFX_CUR_CNTR(pipe));
		r->ipr_cur_base = igfx_mmio_read32(st, IGFX_CUR_BASE(pipe));
		r->ipr_cur_pos = igfx_mmio_read32(st, IGFX_CUR_POS(pipe));
		return;
	}
	r->ipr_ctl = igfx_mmio_read32(st, IGFX_PLANE_CTL(pipe, hw_plane));
	r->ipr_stride = igfx_mmio_read32(st,
	    IGFX_PLANE_STRIDE(pipe, hw_plane));
	r->ipr_pos = igfx_mmio_read32(st, IGFX_PLANE_POS(pipe, hw_plane));
	r->ipr_size = igfx_mmio_read32(st, IGFX_PLANE_SIZE(pipe, hw_plane));
	r->ipr_surf = igfx_mmio_read32(st, IGFX_PLANE_SURF(pipe, hw_plane));
	r->ipr_offset = igfx_mmio_read32(st,
	    IGFX_PLANE_OFFSET(pipe, hw_plane));
	r->ipr_keyval = igfx_mmio_read32(st,
	    IGFX_PLANE_KEYVAL(pipe, hw_plane));
	r->ipr_keymsk = igfx_mmio_read32(st,
	    IGFX_PLANE_KEYMSK(pipe, hw_plane));
	r->ipr_keymax = igfx_mmio_read32(st,
	    IGFX_PLANE_KEYMAX(pipe, hw_plane));
	r->ipr_ps_ctrl = igfx_mmio_read32(st, IGFX_PS_CTRL(pipe, ps));
	r->ipr_ps_win_pos = igfx_mmio_read32(st,
	    IGFX_PS_WIN_POS(pipe, ps));
	r->ipr_ps_win_sz = igfx_mmio_read32(st,
	    IGFX_PS_WIN_SZ(pipe, ps));
	r->ipr_ps_vscale = igfx_mmio_read32(st,
	    IGFX_PS_VSCALE(pipe, ps));
	r->ipr_ps_hscale = igfx_mmio_read32(st,
	    IGFX_PS_HSCALE(pipe, ps));
	r->ipr_ps_vphase = igfx_mmio_read32(st,
	    IGFX_PS_VPHASE(pipe, ps));
	r->ipr_ps_hphase = igfx_mmio_read32(st,
	    IGFX_PS_HPHASE(pipe, ps));
}

static void
igfx_plane_regs_write(igfx_state_t *st, uint32_t pipe, uint32_t hw_plane,
    const igfx_plane_regs_t *r)
{
	uint32_t ps = hw_plane == IGFX_PLANE_SPRITE ? 1U : 0U;

	if (hw_plane == IGFX_PLANE_CURSOR) {
		igfx_mmio_write32(st, IGFX_CUR_CNTR(pipe), r->ipr_cur_cntr);
		igfx_mmio_write32(st, IGFX_CUR_BASE(pipe), r->ipr_cur_base);
		igfx_mmio_write32(st, IGFX_CUR_POS(pipe), r->ipr_cur_pos);
		(void) igfx_mmio_read32(st, IGFX_CUR_CNTR(pipe));
		return;
	}
	igfx_mmio_write32(st, IGFX_PLANE_CTL(pipe, hw_plane), r->ipr_ctl);
	igfx_mmio_write32(st, IGFX_PLANE_STRIDE(pipe, hw_plane),
	    r->ipr_stride);
	igfx_mmio_write32(st, IGFX_PLANE_POS(pipe, hw_plane), r->ipr_pos);
	igfx_mmio_write32(st, IGFX_PLANE_SIZE(pipe, hw_plane), r->ipr_size);
	igfx_mmio_write32(st, IGFX_PLANE_SURF(pipe, hw_plane), r->ipr_surf);
	igfx_mmio_write32(st, IGFX_PLANE_OFFSET(pipe, hw_plane),
	    r->ipr_offset);
	igfx_mmio_write32(st, IGFX_PLANE_KEYVAL(pipe, hw_plane),
	    r->ipr_keyval);
	igfx_mmio_write32(st, IGFX_PLANE_KEYMSK(pipe, hw_plane),
	    r->ipr_keymsk);
	igfx_mmio_write32(st, IGFX_PLANE_KEYMAX(pipe, hw_plane),
	    r->ipr_keymax);
	igfx_mmio_write32(st, IGFX_PS_CTRL(pipe, ps), r->ipr_ps_ctrl);
	igfx_mmio_write32(st, IGFX_PS_WIN_POS(pipe, ps),
	    r->ipr_ps_win_pos);
	igfx_mmio_write32(st, IGFX_PS_WIN_SZ(pipe, ps), r->ipr_ps_win_sz);
	igfx_mmio_write32(st, IGFX_PS_VSCALE(pipe, ps), r->ipr_ps_vscale);
	igfx_mmio_write32(st, IGFX_PS_HSCALE(pipe, ps), r->ipr_ps_hscale);
	igfx_mmio_write32(st, IGFX_PS_VPHASE(pipe, ps), r->ipr_ps_vphase);
	igfx_mmio_write32(st, IGFX_PS_HPHASE(pipe, ps), r->ipr_ps_hphase);
	(void) igfx_mmio_read32(st, IGFX_PLANE_CTL(pipe, hw_plane));
}

static void
igfx_console_capture(igfx_state_t *st)
{
	igfx_console_state_t *cs = &st->is_console;
	uint32_t pipe;
	uint32_t ddi;
	uint32_t hw_plane;
	uint32_t i;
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
	uint32_t dspcntr;
	uint32_t dspstride;
	uint32_t dspsize;
	uint32_t dsppos;
	uint32_t dspoffset;
	uint32_t dspaddr;
	uint32_t dspsurf;
	uint32_t surf_pages;
	uint32_t total_pages;
	uint32_t base_page;
	uint32_t width;
	uint32_t height;
	uint64_t *orig_ptes = NULL;

	if (st == NULL)
		return;
	(void) memset(cs, 0, sizeof (*cs));
	for (pipe = 0; pipe < IGFX_DISPLAY_MAX_PIPES; pipe++) {
		cs->ics_pipe_pipeconf[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_pipeconf(pipe));
		cs->ics_pipe_pipesrc[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_pipesrc(pipe));
		cs->ics_pipe_htotal[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_htotal(pipe));
		cs->ics_pipe_hblank[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_hblank(pipe));
		cs->ics_pipe_hsync[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_hsync(pipe));
		cs->ics_pipe_vtotal[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_vtotal(pipe));
		cs->ics_pipe_vblank[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_vblank(pipe));
		cs->ics_pipe_vsync[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_vsync(pipe));
		cs->ics_pipe_gamma[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_gamma(pipe));
		cs->ics_pipe_dspcntr[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_dspcntr(pipe));
		cs->ics_pipe_dspstride[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_dspstride(pipe));
		cs->ics_pipe_dspsize[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_dspsize(pipe));
		cs->ics_pipe_dsppos[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_dsppos(pipe));
		cs->ics_pipe_dspoffset[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_dspoffset(pipe));
		cs->ics_pipe_dspaddr[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_dspaddr(pipe));
		cs->ics_pipe_dspsurf[pipe] =
		    igfx_mmio_read32(st, igfx_pipe_dspsurf(pipe));
		cs->ics_trans_clk_sel[pipe] =
		    igfx_mmio_read32(st, IGFX_TRANS_CLK_SEL(pipe));
		cs->ics_trans_ddi_func[pipe] =
		    igfx_mmio_read32(st, IGFX_TRANS_DDI_FUNC_CTL(pipe));
		cs->ics_trans_chicken[pipe] =
		    igfx_mmio_read32(st, IGFX_CHICKEN_TRANS(pipe));
		cs->ics_dip_ctl[pipe] =
		    igfx_mmio_read32(st, IGFX_HSW_VIDEO_DIP_CTL(pipe));
		for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
			cs->ics_dip_avi[pipe][i] = igfx_mmio_read32(st,
			    IGFX_HSW_VIDEO_DIP_AVI_DATA(pipe) + i * 4U);
		}
		cs->ics_dip_gcp[pipe] =
		    igfx_mmio_read32(st, IGFX_HSW_VIDEO_DIP_GCP(pipe));
		for (hw_plane = 0; hw_plane < 3U; hw_plane++)
			igfx_plane_regs_read(st, pipe, hw_plane,
			    &cs->ics_planes[pipe][hw_plane]);
	}
	for (ddi = 0; ddi < IGFX_CONSOLE_MAX_DDI; ddi++) {
		cs->ics_ddi_buf[ddi] =
		    igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));
		cs->ics_ddi_trans_lo[ddi] =
		    igfx_mmio_read32(st, IGFX_DDI_BUF_TRANS_LO(ddi, 9));
		cs->ics_ddi_trans_hi[ddi] =
		    igfx_mmio_read32(st, IGFX_DDI_BUF_TRANS_HI(ddi, 9));
	}
	cs->ics_dpll_ctrl1 = igfx_mmio_read32(st, IGFX_DPLL_CTRL1);
	cs->ics_dpll_ctrl2 = igfx_mmio_read32(st, IGFX_DPLL_CTRL2);
	cs->ics_lcpll2 = igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
	for (i = 0; i < IGFX_CONSOLE_MAX_PLL; i++) {
		cs->ics_dpll_cfgcr1[i] =
		    igfx_mmio_read32(st, IGFX_DPLL_CFGCR1(i + 1U));
		cs->ics_dpll_cfgcr2[i] =
		    igfx_mmio_read32(st, IGFX_DPLL_CFGCR2(i + 1U));
	}
	cs->ics_balance_leg = igfx_mmio_read32(st,
	    IGFX_DISPIO_CR_TX_BMU_CR0);
	cs->ics_aud_cfg = igfx_mmio_read32(st, IGFX_HSW_AUD_CFG_A);
	cs->ics_aud_m_cts = igfx_mmio_read32(st,
	    IGFX_HSW_AUD_M_CTS_ENABLE_A);
	cs->ics_aud_pin_eld = igfx_mmio_read32(st,
	    IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	cs->ics_audio_valid = B_TRUE;

	/*
	 * Capture the firmware/console surface mapping before any display
	 * write.  The original PTEs are restored on every console restore.
	 */
	pipeconf = igfx_mmio_read32(st, IGFX_PIPE_A_PIPECONF);
	pipesrc = igfx_mmio_read32(st, IGFX_PIPE_A_PIPESRC);
	htotal = igfx_mmio_read32(st, IGFX_PIPE_A_HTOTAL);
	hblank = igfx_mmio_read32(st, IGFX_PIPE_A_HBLANK);
	hsync = igfx_mmio_read32(st, IGFX_PIPE_A_HSYNC);
	vtotal = igfx_mmio_read32(st, IGFX_PIPE_A_VTOTAL);
	vblank = igfx_mmio_read32(st, IGFX_PIPE_A_VBLANK);
	vsync = igfx_mmio_read32(st, IGFX_PIPE_A_VSYNC);
	trans_a = igfx_mmio_read32(st, IGFX_TRANS_DDI_FUNC_CTL_A);
	ddi_buf = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(1));
	port_clk = igfx_mmio_read32(st, IGFX_PORT_CLK_SEL_B);
	dspcntr = igfx_mmio_read32(st, IGFX_DSPCNTR_A);
	dspstride = igfx_mmio_read32(st, IGFX_DSPSTRIDE_A);
	dspsize = igfx_mmio_read32(st, IGFX_DSPSIZE_A);
	dsppos = igfx_mmio_read32(st, IGFX_DSPPOS_A);
	dspoffset = igfx_mmio_read32(st, IGFX_DSPOFFSET_A);
	dspaddr = igfx_mmio_read32(st, IGFX_DSPADDR_A);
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
	st->is_display_gamma_mode = igfx_mmio_read32(st, IGFX_GAMMA_MODE_A);
	st->is_display_trans_clk_sel = igfx_mmio_read32(st,
	    IGFX_TRANS_CLK_SEL_A);
	st->is_display_trans_ddi = trans_a;
	st->is_display_dsp_stride = dspstride;
	st->is_display_dsp_size = dspsize;
	st->is_display_dsp_pos = dsppos;
	st->is_display_dsp_offset = dspoffset;
	st->is_display_dsp_addr = dspaddr;
	st->is_display_dpll_ctrl1 = cs->ics_dpll_ctrl1;
	st->is_display_dpll_ctrl2 = cs->ics_dpll_ctrl2;
	st->is_display_lcpll2 = cs->ics_lcpll2;
	st->is_display_dpll1_cfgcr1 = cs->ics_dpll_cfgcr1[0];
	st->is_display_dpll1_cfgcr2 = cs->ics_dpll_cfgcr2[0];
	st->is_display_chicken_trans = cs->ics_trans_chicken[0];
	st->is_display_ddi_trans_lo = cs->ics_ddi_trans_lo[1];
	st->is_display_ddi_trans_hi = cs->ics_ddi_trans_hi[1];
	st->is_display_balance_leg = cs->ics_balance_leg;
	st->is_display_dip_ctl = cs->ics_dip_ctl[0];
	for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++)
		st->is_display_dip_avi[i] = cs->ics_dip_avi[0][i];
	st->is_display_dip_gcp = cs->ics_dip_gcp[0];
	st->is_display_aud_cfg = cs->ics_aud_cfg;
	st->is_display_aud_m_cts = cs->ics_aud_m_cts;
	st->is_display_aud_pin_eld = cs->ics_aud_pin_eld;

	surf_pages = 0;
	total_pages = igfx_ggtt_total_pages(st);
	if (height > 0 && dspstride != 0 &&
	    dspstride <= 0xffffffffU / 64U) {
		uint32_t stride_bytes = dspstride << IGFX_DSPSTRIDE_SHIFT;

		if ((stride_bytes & 63U) == 0 &&
		    stride_bytes <= 0xffffffffU / height) {
			surf_pages = (uint32_t)(((uint64_t)stride_bytes *
			    height + PAGESIZE - 1) / PAGESIZE);
		}
	}
	if ((dspcntr & IGFX_DSPCNTR_ENABLE) == 0 && width > 0 &&
	    width <= 4096 && height > 0 && height <= 2160 &&
	    width <= 0xffffffffU / 4U) {
		uint32_t min_stride = (width * 4U + 63U) & ~63U;

		if (min_stride != 0 &&
		    min_stride <= 0xffffffffU / height) {
			uint32_t min_pages = (uint32_t)(((uint64_t)
			    min_stride * height + PAGESIZE - 1) / PAGESIZE);

			if (surf_pages == 0 ||
			    surf_pages > IGFX_DISPLAY_MAX_PAGES) {
				surf_pages = min_pages;
				dspstride = min_stride >>
				    IGFX_DSPSTRIDE_SHIFT;
				cmn_err(CE_NOTE,
				    "igfx: display plane disabled; "
				    "using minimum stride=0x%x", min_stride);
			}
		}
	}
	if ((pipeconf & IGFX_PIPECONF_ENABLE) != 0 &&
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
				mutex_enter(&st->is_ggtt_lock);
				for (i = 0; i < surf_pages; i++) {
					uint32_t off = IGFX_GGTT_PTE_OFFSET +
					    (base_page + i) *
					    (uint32_t)sizeof (uint64_t);
					orig_ptes[i] =
					    igfx_ggtt_read64(st, off);
				}
				mutex_exit(&st->is_ggtt_lock);
				st->is_display_orig_ptes = orig_ptes;
				st->is_display_stride =
				    dspstride << IGFX_DSPSTRIDE_SHIFT;
				st->is_display_surf = dspsurf;
				st->is_display_surf_pages = surf_pages;
				st->is_display_path_ready = B_TRUE;
			}
		}
	}
	st->is_console_state_captured = B_TRUE;
	st->is_console_touched = B_FALSE;
	st->is_console_dirty = B_FALSE;
	if (st->is_display_path_ready) {
		cmn_err(CE_NOTE,
		    "igfx: firmware display window ready "
		    "mode=%ux%u stride=0x%x surf=0x%x pages=%u "
		    "trans_ddi=0x%x ddi_buf=0x%x", width, height,
		    st->is_display_stride, st->is_display_surf,
		    st->is_display_surf_pages, trans_a, ddi_buf);
	} else {
		cmn_err(CE_WARN,
		    "igfx: firmware display window unavailable; "
		    "scanout commits disabled");
	}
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
	if (st->is_console_fault_inject_pte) {
		cmn_err(CE_WARN,
		    "igfx: display PTE restore injected failure");
		return (EIO);
	}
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
igfx_console_restore_regs_once_locked(igfx_state_t *st)
{
	igfx_console_state_t *cs = &st->is_console;
	uint32_t pipe;
	uint32_t ddi;
	uint32_t hw_plane;
	uint32_t i;
	int rc = 0;

	for (pipe = 0; pipe < IGFX_DISPLAY_MAX_PIPES; pipe++) {
		igfx_mmio_write32(st, igfx_pipe_dspcntr(pipe), 0);
		(void) igfx_mmio_read32(st, igfx_pipe_dspcntr(pipe));
		if (igfx_display_pipe_off(st, pipe, B_TRUE) != 0)
			rc = EIO;
	}
	for (ddi = 0; ddi < IGFX_CONSOLE_MAX_DDI; ddi++) {
		uint32_t v = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));

		if ((v & IGFX_DDI_BUF_CTL_ENABLE) != 0) {
			igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(ddi),
			    v & ~IGFX_DDI_BUF_CTL_ENABLE);
			(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));
		}
	}
	for (pipe = 0; pipe < IGFX_DISPLAY_MAX_PIPES; pipe++) {
		igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(pipe), 0);
		igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(pipe),
		    IGFX_TRANS_CLK_SEL_DISABLED);
	}
	igfx_mmio_write32(st, IGFX_LCPLL2_CTL,
	    cs->ics_lcpll2 & ~IGFX_DPLL_PLL_ENABLE);
	for (i = 0; i < IGFX_CONSOLE_MAX_PLL; i++) {
		igfx_mmio_write32(st, IGFX_DPLL_CFGCR1(i + 1U),
		    cs->ics_dpll_cfgcr1[i]);
		igfx_mmio_write32(st, IGFX_DPLL_CFGCR2(i + 1U),
		    cs->ics_dpll_cfgcr2[i]);
	}
	igfx_mmio_write32(st, IGFX_DPLL_CTRL1, cs->ics_dpll_ctrl1);
	igfx_mmio_write32(st, IGFX_DPLL_CTRL2, cs->ics_dpll_ctrl2);
	igfx_mmio_write32(st, IGFX_LCPLL2_CTL, cs->ics_lcpll2);
	(void) igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
	igfx_mmio_write32(st, IGFX_DISPIO_CR_TX_BMU_CR0,
	    cs->ics_balance_leg);
	for (ddi = 0; ddi < IGFX_CONSOLE_MAX_DDI; ddi++) {
		igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_LO(ddi, 9),
		    cs->ics_ddi_trans_lo[ddi]);
		igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_HI(ddi, 9),
		    cs->ics_ddi_trans_hi[ddi]);
	}
	for (pipe = 0; pipe < IGFX_DISPLAY_MAX_PIPES; pipe++) {
		igfx_mmio_write32(st, IGFX_CHICKEN_TRANS(pipe),
		    cs->ics_trans_chicken[pipe]);
		igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(pipe),
		    cs->ics_dip_ctl[pipe] & ~(IGFX_VIDEO_DIP_ENABLE_AVI |
		    IGFX_VIDEO_DIP_ENABLE_GCP |
		    IGFX_VIDEO_DIP_ENABLE_VS |
		    IGFX_VIDEO_DIP_ENABLE_GMP |
		    IGFX_VIDEO_DIP_ENABLE_VSC));
		for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
			igfx_mmio_write32(st,
			    IGFX_HSW_VIDEO_DIP_AVI_DATA(pipe) + i * 4U,
			    cs->ics_dip_avi[pipe][i]);
		}
		igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_GCP(pipe),
		    cs->ics_dip_gcp[pipe]);
		igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(pipe),
		    cs->ics_dip_ctl[pipe]);
		igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(pipe),
		    cs->ics_trans_clk_sel[pipe]);
		igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(pipe),
		    cs->ics_trans_ddi_func[pipe]);
	}
	for (ddi = 0; ddi < IGFX_CONSOLE_MAX_DDI; ddi++) {
		igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(ddi),
		    cs->ics_ddi_buf[ddi]);
		(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(ddi));
	}
	for (pipe = 0; pipe < IGFX_DISPLAY_MAX_PIPES; pipe++) {
		igfx_mmio_write32(st, igfx_pipe_htotal(pipe),
		    cs->ics_pipe_htotal[pipe]);
		igfx_mmio_write32(st, igfx_pipe_hblank(pipe),
		    cs->ics_pipe_hblank[pipe]);
		igfx_mmio_write32(st, igfx_pipe_hsync(pipe),
		    cs->ics_pipe_hsync[pipe]);
		igfx_mmio_write32(st, igfx_pipe_vtotal(pipe),
		    cs->ics_pipe_vtotal[pipe]);
		igfx_mmio_write32(st, igfx_pipe_vblank(pipe),
		    cs->ics_pipe_vblank[pipe]);
		igfx_mmio_write32(st, igfx_pipe_vsync(pipe),
		    cs->ics_pipe_vsync[pipe]);
		igfx_mmio_write32(st, igfx_pipe_pipesrc(pipe),
		    cs->ics_pipe_pipesrc[pipe]);
		igfx_mmio_write32(st, igfx_pipe_gamma(pipe),
		    cs->ics_pipe_gamma[pipe]);
		igfx_mmio_write32(st, igfx_pipe_pipeconf(pipe),
		    cs->ics_pipe_pipeconf[pipe]);
		igfx_mmio_write32(st, igfx_pipe_dspstride(pipe),
		    cs->ics_pipe_dspstride[pipe]);
		igfx_mmio_write32(st, igfx_pipe_dspsize(pipe),
		    cs->ics_pipe_dspsize[pipe]);
		igfx_mmio_write32(st, igfx_pipe_dsppos(pipe),
		    cs->ics_pipe_dsppos[pipe]);
		igfx_mmio_write32(st, igfx_pipe_dspoffset(pipe),
		    cs->ics_pipe_dspoffset[pipe]);
		igfx_mmio_write32(st, igfx_pipe_dspaddr(pipe),
		    cs->ics_pipe_dspaddr[pipe]);
		igfx_mmio_write32(st, igfx_pipe_dspsurf(pipe),
		    cs->ics_pipe_dspsurf[pipe]);
		igfx_mmio_write32(st, igfx_pipe_dspcntr(pipe),
		    cs->ics_pipe_dspcntr[pipe]);
		(void) igfx_mmio_read32(st, igfx_pipe_dspcntr(pipe));
		for (hw_plane = 0; hw_plane < 3U; hw_plane++)
			igfx_plane_regs_write(st, pipe, hw_plane,
			    &cs->ics_planes[pipe][hw_plane]);
	}
	if (cs->ics_audio_valid) {
		igfx_mmio_write32(st, IGFX_HSW_AUD_CFG_A,
		    cs->ics_aud_cfg);
		igfx_mmio_write32(st, IGFX_HSW_AUD_M_CTS_ENABLE_A,
		    cs->ics_aud_m_cts);
		igfx_mmio_write32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD,
		    cs->ics_aud_pin_eld);
		(void) igfx_mmio_read32(st, IGFX_HSW_AUD_PIN_ELD_CP_VLD);
	}
	return (rc);
}

static int
igfx_console_check_regs_locked(igfx_state_t *st)
{
	igfx_console_state_t *cs = &st->is_console;
	uint32_t pipe;
	uint32_t ddi;
	uint32_t hw_plane;
	uint32_t i;
	int rc = 0;

	for (pipe = 0; pipe < IGFX_DISPLAY_MAX_PIPES; pipe++) {
		if (igfx_display_check_reg(st, "PIPECONF",
		    igfx_pipe_pipeconf(pipe), cs->ics_pipe_pipeconf[pipe],
		    0xffffffffU) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "DSPCNTR",
		    igfx_pipe_dspcntr(pipe), cs->ics_pipe_dspcntr[pipe],
		    0xffffffffU) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "DSPSTRIDE",
		    igfx_pipe_dspstride(pipe),
		    cs->ics_pipe_dspstride[pipe], 0xffffffffU) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "DSPSURF",
		    igfx_pipe_dspsurf(pipe), cs->ics_pipe_dspsurf[pipe],
		    0xffffffffU) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "TRANS_CLK_SEL",
		    IGFX_TRANS_CLK_SEL(pipe), cs->ics_trans_clk_sel[pipe],
		    0xffffffffU) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "TRANS_DDI_FUNC_CTL",
		    IGFX_TRANS_DDI_FUNC_CTL(pipe),
		    cs->ics_trans_ddi_func[pipe], 0xffffffffU) != 0)
			rc = EIO;
		for (hw_plane = 0; hw_plane < 3U; hw_plane++) {
			if (hw_plane == IGFX_PLANE_CURSOR) {
				if (igfx_display_check_reg(st, "CUR_CNTR",
				    IGFX_CUR_CNTR(pipe),
				    cs->ics_planes[pipe][hw_plane].ipr_cur_cntr,
				    0xffffffffU) != 0)
					rc = EIO;
			} else {
				if (igfx_display_check_reg(st, "PLANE_CTL",
				    IGFX_PLANE_CTL(pipe, hw_plane),
				    cs->ics_planes[pipe][hw_plane].ipr_ctl,
				    0xffffffffU) != 0)
					rc = EIO;
				if (igfx_display_check_reg(st, "PLANE_SURF",
				    IGFX_PLANE_SURF(pipe, hw_plane),
				    cs->ics_planes[pipe][hw_plane].ipr_surf,
				    0xffffffffU) != 0)
					rc = EIO;
			}
		}
		for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
			if (igfx_display_check_reg(st, "DIP_AVI_DATA",
			    IGFX_HSW_VIDEO_DIP_AVI_DATA(pipe) + i * 4U,
			    cs->ics_dip_avi[pipe][i], 0xffffffffU) != 0)
				rc = EIO;
		}
	}
	for (ddi = 0; ddi < IGFX_CONSOLE_MAX_DDI; ddi++) {
		if (igfx_display_check_reg(st, "DDI_BUF_CTL",
		    IGFX_DDI_BUF_CTL(ddi), cs->ics_ddi_buf[ddi],
		    ~IGFX_DDI_BUF_IS_IDLE) != 0)
			rc = EIO;
	}
	if (igfx_display_check_reg(st, "DPLL_CTRL1", IGFX_DPLL_CTRL1,
	    cs->ics_dpll_ctrl1, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "DPLL_CTRL2", IGFX_DPLL_CTRL2,
	    cs->ics_dpll_ctrl2, 0xffffffffU) != 0)
		rc = EIO;
	if (igfx_display_check_reg(st, "LCPLL2_CTL", IGFX_LCPLL2_CTL,
	    cs->ics_lcpll2, IGFX_DPLL_PLL_ENABLE) != 0)
		rc = EIO;
	for (i = 0; i < IGFX_CONSOLE_MAX_PLL; i++) {
		if (igfx_display_check_reg(st, "DPLL_CFGCR1",
		    IGFX_DPLL_CFGCR1(i + 1U), cs->ics_dpll_cfgcr1[i],
		    0xffffffffU) != 0)
			rc = EIO;
		if (igfx_display_check_reg(st, "DPLL_CFGCR2",
		    IGFX_DPLL_CFGCR2(i + 1U), cs->ics_dpll_cfgcr2[i],
		    0xffffffffU) != 0)
			rc = EIO;
	}
	if (cs->ics_audio_valid &&
	    igfx_display_check_reg(st, "AUD_CFG_A", IGFX_HSW_AUD_CFG_A,
	    cs->ics_aud_cfg, IGFX_AUD_CFG_N_VALUE_INDEX |
	    IGFX_AUD_CFG_N_PROG_ENABLE | IGFX_AUD_CFG_N_MASK |
	    IGFX_AUD_CFG_PIXEL_CLOCK_MASK) != 0)
		rc = EIO;
	return (rc);
}

static int
igfx_display_restore_state_locked(igfx_state_t *st)
{
	boolean_t was_lost;
	uint32_t attempt;
	int rc = EIO;

	if (!st->is_console_state_captured)
		return (0);
	if (st->is_audio_enabled)
		igfx_display_audio_quiesce(st, B_FALSE);
	for (attempt = 1; attempt <= IGFX_CONSOLE_RESTORE_ATTEMPTS;
	    attempt++) {
		st->is_console_restore_attempt_count++;
		rc = igfx_console_restore_regs_once_locked(st);
		if (rc == 0 && st->is_console_fault_inject) {
			cmn_err(CE_WARN,
			    "igfx: display restore injected register failure");
			rc = EIO;
		}
		if (rc == 0)
			rc = igfx_console_check_regs_locked(st);
		if (rc == 0)
			rc = igfx_display_restore_orig_locked(st);
		if (rc == 0)
			break;
	}
	if (rc == 0) {
		st->is_console_dirty = B_FALSE;
		st->is_display_restore_count++;
		IGFX_SDT5(display__restore, 1U, st->is_display_restore_count,
		    st->is_display_restore_fail_count,
		    st->is_console_restore_attempt_count, 0U);
		cmn_err(CE_NOTE,
		    "igfx: display restore ok count=%u dspcntr=0x%x "
		    "surf=0x%x ptes=%u console_lost=0",
		    st->is_display_restore_count,
		    st->is_console.ics_pipe_dspcntr[0], st->is_display_surf,
		    st->is_display_surf_pages);
		return (0);
	}
	st->is_display_restore_fail_count++;
	IGFX_SDT5(display__restore, 0U, st->is_display_restore_count,
	    st->is_display_restore_fail_count,
	    st->is_console_restore_attempt_count, 1U);
	was_lost = st->is_console_lost;
	st->is_console_lost = B_TRUE;
	if (!was_lost) {
		st->is_console_epoch++;
		if (!st->is_console_reset_in_progress) {
			igfx_event_enqueue_ex(st,
			    GDI_PROVIDER_EVENT_CONSOLE_RESTORE_FAILED,
			    GDI_PROVIDER_ROLE_DISPLAY,
			    GDI_ROLE_STATE_WEDGED,
			    GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED,
			    IGFX_ENGINE_NONE, GDI_PROVIDER_EVENT_FLAG_NONE,
			    st->is_console_epoch);
		}
	}
	cmn_err(CE_WARN,
	    "igfx: display restore failed count=%u attempts=%u "
	    "role=display reason=%u console_lost=%u",
	    st->is_display_restore_fail_count,
	    IGFX_CONSOLE_RESTORE_ATTEMPTS,
	    GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED,
	    st->is_console_lost ? 1U : 0U);
	st->is_console_fault_inject = B_FALSE;
	st->is_console_fault_inject_pte = B_FALSE;
	return (EIO);
}

static int
igfx_display_disable_locked(igfx_state_t *st, boolean_t allow_recovery)
{
	int rc;
	uint32_t i;

	if (!st->is_scanout_active && !st->is_console_dirty &&
	    !st->is_console_lost)
		return (0);
	if (st->is_audio_enabled) {
		rc = igfx_display_audio_disable_locked(st, B_TRUE);
		if (rc != 0)
			return (rc);
	}
	rc = igfx_display_restore_state_locked(st);
	if (rc != 0)
		return (rc);
	for (i = 0; i < GDI_DISPLAY_MAX_HEADS; i++)
		st->is_active_heads[i].iah_active = B_FALSE;
	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
		st->is_active_planes[i].iap_active = B_FALSE;
		st->is_active_planes[i].iap_dynamic_ggtt = B_FALSE;
	}
	st->is_active_head_count = 0;
	st->is_active_plane_count = 0;
	st->is_scanout_active = B_FALSE;
	st->is_scanout_commit = 0;
	st->is_active_connector = -1;
	if (allow_recovery && st->is_console_lost) {
		st->is_console_lost = B_FALSE;
		st->is_console_epoch++;
	}
	return (0);
}

static int
igfx_display_format_info(uint32_t format, uint32_t *bitsp, uint32_t *bppp)
{
	switch (format) {
	case GDI_FORMAT_XRGB8888:
	case GDI_FORMAT_ARGB8888:
		*bitsp = IGFX_PLANE_CTL_FORMAT_XRGB8888;
		*bppp = 4;
		return (0);
	case GDI_FORMAT_XBGR8888:
		*bitsp = IGFX_PLANE_CTL_FORMAT_XRGB8888 |
		    IGFX_PLANE_CTL_ORDER_RGBX;
		*bppp = 4;
		return (0);
	case GDI_FORMAT_XRGB2101010:
	case GDI_FORMAT_ARGB2101010:
		*bitsp = IGFX_PLANE_CTL_FORMAT_XRGB2101010;
		*bppp = 4;
		return (0);
	case GDI_FORMAT_XBGR2101010:
		*bitsp = IGFX_PLANE_CTL_FORMAT_XRGB2101010 |
		    IGFX_PLANE_CTL_ORDER_RGBX;
		*bppp = 4;
		return (0);
	case GDI_FORMAT_YUV444_8:
		*bitsp = IGFX_PLANE_CTL_FORMAT_XYUV;
		*bppp = 3;
		return (0);
	case GDI_FORMAT_YUV422_8:
		*bitsp = IGFX_PLANE_CTL_FORMAT_YUV422;
		*bppp = 2;
		return (0);
	default:
		return (-1);
	}
}

static uint32_t
igfx_display_mode_pages(uint32_t width, uint32_t height, uint32_t bpp,
    uint64_t stride, uint32_t src_x, uint32_t src_y)
{
	uint64_t bytes;
	uint64_t row_end;

	if (width == 0 || height == 0 || bpp == 0 ||
	    src_x > UINT32_MAX - width || src_y > UINT32_MAX - height)
		return (0);
	if (stride < (uint64_t)(src_x + width) * bpp ||
	    (stride & 63ULL) != 0)
		return (0);
	row_end = (uint64_t)(src_y + height);
	if (row_end != 0 && stride > (UINT64_MAX / row_end))
		return (0);
	bytes = stride * row_end;
	if (bytes > (uint64_t)IGFX_DISPLAY_MAX_PAGES * PAGESIZE)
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



static uint32_t
igfx_display_hdmi_vic(const gdi_display_mode_desc_t *mode)
{
	if (mode->gdmd_vic != 0)
		return (mode->gdmd_vic);
	if (mode->gdmd_width == 1920 && mode->gdmd_height == 1080 &&
	    mode->gdmd_refresh_hz == 60)
		return (16);
	if (mode->gdmd_width == 1366 && mode->gdmd_height == 768 &&
	    mode->gdmd_refresh_hz == 60)
		return (0x51);
	if (mode->gdmd_width == 1280 && mode->gdmd_height == 720 &&
	    mode->gdmd_refresh_hz == 60)
		return (4);
	if (mode->gdmd_width == 720 && mode->gdmd_height == 576 &&
	    mode->gdmd_refresh_hz == 50)
		return (17);
	return (0);
}

static void
igfx_display_build_avi(const gdi_display_head_state_t *head,
    const gdi_display_mode_desc_t *mode, uint8_t *b)
{
	uint32_t sum = 0;
	uint32_t i;
	uint32_t color = 0;
	uint32_t picture_aspect = 2;

	(void) memset(b, 0, IGFX_HDMI_DIP_FIELDS * 4U);
	b[0] = 0x82;
	b[1] = 2;
	b[2] = 13;
	if (head->gdhs_color_space == GDI_COLOR_SPACE_YCBCR444)
		color = 1;
	else if (head->gdhs_color_space == GDI_COLOR_SPACE_YCBCR422)
		color = 2;
	b[5] = (uint8_t)((color << 5) | 0x02);
	b[6] = (uint8_t)((picture_aspect << 4) | 0x08);
	b[7] = 0;
	b[8] = (uint8_t)igfx_display_hdmi_vic(mode);
	for (i = 0; i < 3; i++)
		sum += b[i];
	for (i = 5; i < 18; i++)
		sum += b[i];
	b[4] = (uint8_t)(0U - (sum & 0xffU));
}

static void
igfx_display_build_hdr(const gdi_display_hdr_metadata_t *hdr, uint8_t *b)
{
	uint32_t sum = 0;
	uint32_t i;

	(void) memset(b, 0, IGFX_HDMI_DIP_FIELDS * 4U);
	if (hdr == NULL || hdr->gdhm_flags == 0)
		return;
	/* HDMI HDR static metadata InfoFrame (type 0x87). */
	b[0] = 0x87;
	b[1] = 1;
	b[2] = 26;
	b[5] = (uint8_t)((hdr->gdhm_eotf & 0x7U) |
	    ((hdr->gdhm_eotf & 0x7U) << 3));
	b[6] = (uint8_t)(hdr->gdhm_colorimetry & 0xffU);
	b[7] = (uint8_t)(hdr->gdhm_max_cll & 0xffU);
	b[8] = (uint8_t)((hdr->gdhm_max_cll >> 8) & 0xffU);
	b[9] = (uint8_t)(hdr->gdhm_max_fall & 0xffU);
	b[10] = (uint8_t)((hdr->gdhm_max_fall >> 8) & 0xffU);
	b[11] = (uint8_t)(hdr->gdhm_mastering_max_luminance & 0xffU);
	b[12] = (uint8_t)((hdr->gdhm_mastering_max_luminance >> 8) & 0xffU);
	b[13] = (uint8_t)(hdr->gdhm_mastering_min_luminance & 0xffU);
	b[14] = (uint8_t)((hdr->gdhm_mastering_min_luminance >> 8) & 0xffU);
	for (i = 0; i < 3; i++) {
		b[15 + i * 2] = (uint8_t)(hdr->gdhm_primaries_x[i] & 0xffU);
		b[16 + i * 2] = (uint8_t)(hdr->gdhm_primaries_y[i] & 0xffU);
	}
	b[21] = (uint8_t)(hdr->gdhm_white_x & 0xffU);
	b[22] = (uint8_t)(hdr->gdhm_white_y & 0xffU);
	for (i = 0; i < 3; i++)
		sum += b[i];
	for (i = 5; i < 26; i++)
		sum += b[i];
	b[4] = (uint8_t)(0U - (sum & 0xffU));
}

static int
igfx_display_dpcd_read(igfx_state_t *st, uint32_t ddi, uint32_t addr,
    uint8_t *buf, uint32_t len)
{
	uint32_t ctl;
	uint32_t i;
	uint32_t j;

	if (buf == NULL || len == 0 || len > 16U || ddi > 5U)
		return (-1);
	ctl = IGFX_DP_AUX_CH_CTL_AUX_IO |
	    (len << IGFX_DP_AUX_CH_CTL_MSG_LEN_SHIFT) |
	    (IGFX_DP_AUX_CH_CTL_CMD_NATIVE << IGFX_DP_AUX_CH_CTL_CMD_SHIFT) |
	    (addr & IGFX_DP_AUX_CH_CTL_ADDR_MASK);
	igfx_mmio_write32(st, IGFX_DP_AUX_CH_CTL(ddi), ctl);
	for (i = 0; i < 500; i++) {
		ctl = igfx_mmio_read32(st, IGFX_DP_AUX_CH_CTL(ddi));
		if ((ctl & IGFX_DP_AUX_CH_CTL_SEND_BUSY) == 0)
			break;
		drv_usecwait(10);
	}
	if (i == 500 || (ctl & IGFX_DP_AUX_CH_CTL_DONE) == 0)
		return (-1);
	for (i = 0; i < len; i++) {
		uint32_t word = igfx_mmio_read32(st,
		    IGFX_DP_AUX_CH_DATA(ddi, i / 4U));
		buf[i] = (uint8_t)((word >> ((i % 4U) * 8U)) & 0xffU);
	}
	for (j = 0; j < 4U; j++)
		(void) igfx_mmio_read32(st, IGFX_DP_AUX_CH_DATA(ddi, j));
	return (0);
}

static int
igfx_display_dpcd_write(igfx_state_t *st, uint32_t ddi, uint32_t addr,
    const uint8_t *buf, uint32_t len)
{
	uint32_t ctl;
	uint32_t i;
	uint32_t word;

	if (buf == NULL || len == 0 || len > 16U || ddi > 5U)
		return (-1);
	for (i = 0; i < len; i += 4U) {
		word = 0;
		if (i < len)
			word |= (uint32_t)buf[i];
		if (i + 1U < len)
			word |= (uint32_t)buf[i + 1U] << 8;
		if (i + 2U < len)
			word |= (uint32_t)buf[i + 2U] << 16;
		if (i + 3U < len)
			word |= (uint32_t)buf[i + 3U] << 24;
		igfx_mmio_write32(st, IGFX_DP_AUX_CH_DATA(ddi, i / 4U),
		    word);
	}
	ctl = IGFX_DP_AUX_CH_CTL_AUX_IO |
	    (len << IGFX_DP_AUX_CH_CTL_MSG_LEN_SHIFT) |
	    (IGFX_DP_AUX_CH_CTL_CMD_NATIVE_WRITE <<
	    IGFX_DP_AUX_CH_CTL_CMD_SHIFT) |
	    (addr & IGFX_DP_AUX_CH_CTL_ADDR_MASK);
	igfx_mmio_write32(st, IGFX_DP_AUX_CH_CTL(ddi), ctl);
	for (i = 0; i < 500; i++) {
		ctl = igfx_mmio_read32(st, IGFX_DP_AUX_CH_CTL(ddi));
		if ((ctl & IGFX_DP_AUX_CH_CTL_SEND_BUSY) == 0)
			break;
		drv_usecwait(10);
	}
	if (i == 500 || (ctl & IGFX_DP_AUX_CH_CTL_DONE) == 0)
		return (-1);
	return (0);
}

static void
igfx_display_dp_probe(igfx_state_t *st, uint32_t connector_id, uint32_t ddi)
{
	uint8_t max_rate = 0;
	uint8_t max_lanes = 0;
	uint8_t mst_cap = 0;
	uint8_t dsc = 0;
	gdi_display_connector_desc_t *conn = &st->is_connectors[connector_id];

	if (igfx_display_dpcd_read(st, ddi, IGFX_DPCD_MAX_LINK_RATE,
	    &max_rate, 1) == 0 && max_rate != 0)
		conn->gdcd_max_link_rate_khz = (uint32_t)max_rate * 270000U;
	if (igfx_display_dpcd_read(st, ddi, IGFX_DPCD_MAX_LANE_COUNT,
	    &max_lanes, 1) == 0 && (max_lanes & 0x1fU) != 0)
		conn->gdcd_max_lanes = max_lanes & 0x1fU;
	if (igfx_display_dpcd_read(st, ddi, IGFX_DPCD_MSTM_CAP,
	    &mst_cap, 1) == 0 && (mst_cap & 0x1U) != 0)
		conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_MST;
	if (igfx_display_dpcd_read(st, ddi, IGFX_DPCD_DSC_SUPPORT,
	    &dsc, 1) == 0 && (dsc & 0x1U) != 0)
		conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_DSC;
}

static void
igfx_display_mst_program_locked(igfx_state_t *st, uint32_t ddi,
    uint32_t stream_id)
{
	uint8_t ctrl = 0x01;
	uint8_t payload[4];

	(void) igfx_display_dpcd_write(st, ddi, IGFX_DPCD_MSTM_CTRL,
	    &ctrl, 1);
	payload[0] = (uint8_t)(stream_id * 4U);
	payload[1] = 0;
	payload[2] = 64;
	payload[3] = 0;
	(void) igfx_display_dpcd_write(st, ddi,
	    IGFX_DPCD_PAYLOAD_ALLOCATE_SET + stream_id, payload, 4);
}

static void
igfx_display_dsc_program_locked(igfx_state_t *st, uint32_t ddi,
    uint32_t bpp, uint32_t width, uint32_t height)
{
	uint8_t enable = 0x01;
	uint8_t pps[8];

	(void) igfx_display_dpcd_write(st, ddi, IGFX_DPCD_DSC_ENABLE,
	    &enable, 1);
	pps[0] = 0x00;
	pps[1] = (uint8_t)(bpp & 0xffU);
	pps[2] = (uint8_t)((bpp >> 8) & 0xffU);
	pps[3] = 0;
	pps[4] = (uint8_t)(width & 0xffU);
	pps[5] = (uint8_t)((width >> 8) & 0xffU);
	pps[6] = (uint8_t)(height & 0xffU);
	pps[7] = (uint8_t)((height >> 8) & 0xffU);
	(void) igfx_display_dpcd_write(st, ddi, IGFX_DPCD_DSC_PPS(0),
	    pps, sizeof (pps));
}

static int
igfx_display_dp_link_train_locked(igfx_state_t *st,
    const igfx_active_head_t *head)
{
	uint8_t rev = 0;
	uint8_t max_rate = 0;
	uint8_t max_lanes = 0;
	uint8_t lane_status[2] = { 0, 0 };
	uint32_t link_bw;
	uint32_t lane_count;
	uint32_t tries;
	uint32_t tp;

	if (head->iah_ddi > 5U)
		return (-1);
	if (igfx_display_dpcd_read(st, head->iah_ddi,
	    IGFX_DPCD_DPCD_REV, &rev, 1) != 0 ||
	    igfx_display_dpcd_read(st, head->iah_ddi,
	    IGFX_DPCD_MAX_LINK_RATE, &max_rate, 1) != 0 ||
	    igfx_display_dpcd_read(st, head->iah_ddi,
	    IGFX_DPCD_MAX_LANE_COUNT, &max_lanes, 1) != 0)
		return (-1);
	link_bw = max_rate;
	lane_count = max_lanes & 0x1fU;
	if (lane_count == 0 || link_bw == 0)
		return (-1);
	if (lane_count > 4)
		lane_count = 4;
	tp = IGFX_DP_TP_CTL(head->iah_ddi);
	igfx_mmio_write32(st, tp, IGFX_DP_TP_CTL_LINK_TRAIN_PATTERN_1 |
	    IGFX_DP_TP_CTL_ENABLE);
	igfx_mmio_write32(st, IGFX_DP_AUX_CH_DATA(head->iah_ddi, 0),
	    link_bw | ((lane_count & 0x1fU) << 8));
	for (tries = 0; tries < 100; tries++) {
		if (igfx_display_dpcd_read(st, head->iah_ddi,
		    IGFX_DPCD_LANE0_1_STATUS, lane_status, 2) == 0 &&
		    (lane_status[0] & 0x1U) != 0)
			break;
		drv_usecwait(100);
	}
	if (tries == 100)
		return (-1);
	igfx_mmio_write32(st, tp, IGFX_DP_TP_CTL_LINK_TRAIN_PATTERN_2 |
	    IGFX_DP_TP_CTL_ENABLE);
	for (tries = 0; tries < 100; tries++) {
		if (igfx_display_dpcd_read(st, head->iah_ddi,
		    IGFX_DPCD_LANE0_1_STATUS, lane_status, 2) == 0 &&
		    (lane_status[0] & 0x1U) != 0 &&
		    (lane_status[1] & 0x1U) != 0)
			break;
		drv_usecwait(100);
	}
	if (tries == 100)
		return (-1);
	igfx_mmio_write32(st, tp, IGFX_DP_TP_CTL_LINK_TRAIN_NORMAL |
	    IGFX_DP_TP_CTL_ENABLE);
	return (0);
}

static uint32_t
igfx_display_plane_hw_plane(igfx_state_t *st, uint32_t plane_id)
{
	if (plane_id < st->is_connector_count)
		return (IGFX_PLANE_PRIMARY);
	if (plane_id < 2U * st->is_connector_count)
		return (IGFX_PLANE_SPRITE);
	return (IGFX_PLANE_CURSOR);
}

static void
igfx_display_program_plane_locked(igfx_state_t *st,
    const igfx_active_plane_t *plane, const igfx_active_head_t *head)
{
	uint32_t format_bits;
	uint32_t bpp;
	uint32_t ctl;
	uint32_t stride_units;
	uint32_t ps = plane->iap_hw_plane == IGFX_PLANE_SPRITE ? 1U : 0U;
	uint32_t scale_num;
	uint32_t scale_den;
	uint32_t vscale;
	uint32_t hscale;
	uint32_t surf = plane->iap_ggtt_base;
	uint32_t cursor_mode;
	uint32_t cursor_format;
	uint32_t cursor_stride;

	(void) head;
	if (igfx_display_format_info(plane->iap_format, &format_bits,
	    &bpp) != 0)
		return;
	if (plane->iap_hw_plane == IGFX_PLANE_CURSOR) {
		if (plane->iap_width == 64 && plane->iap_height == 64)
			cursor_mode = IGFX_CURSOR_MODE_64_ARGB;
		else if (plane->iap_width == 128 &&
		    plane->iap_height == 128)
			cursor_mode = IGFX_CURSOR_MODE_128_ARGB;
		else
			cursor_mode = IGFX_CURSOR_MODE_256_ARGB;
		if (plane->iap_stride == 256)
			cursor_stride = IGFX_CURSOR_STRIDE_256;
		else if (plane->iap_stride == 512)
			cursor_stride = IGFX_CURSOR_STRIDE_512;
		else if (plane->iap_stride == 1024)
			cursor_stride = IGFX_CURSOR_STRIDE_1024;
		else
			cursor_stride = IGFX_CURSOR_STRIDE_2048;
		cursor_format = (plane->iap_format == GDI_FORMAT_XRGB8888) ?
		    IGFX_CURSOR_FORMAT_XRGB : IGFX_CURSOR_FORMAT_ARGB;
		ctl = IGFX_CURSOR_ENABLE | cursor_format |
		    cursor_stride | cursor_mode;
		if (plane->iap_rotation == GDI_ROTATION_180)
			ctl |= IGFX_CURSOR_ROTATE_180;
		igfx_mmio_write32(st, IGFX_CUR_BASE(plane->iap_pipe), surf);
		igfx_mmio_write32(st, IGFX_CUR_POS(plane->iap_pipe),
		    (plane->iap_dst_y << IGFX_CURSOR_POS_Y_SHIFT) |
		    (plane->iap_dst_x & IGFX_CURSOR_POS_X_MASK));
		igfx_mmio_write32(st, IGFX_CUR_CNTR(plane->iap_pipe), ctl);
		(void) igfx_mmio_read32(st, IGFX_CUR_CNTR(plane->iap_pipe));
		return;
	}
	ctl = IGFX_PLANE_CTL_ENABLE | format_bits;
	switch (plane->iap_rotation) {
	case GDI_ROTATION_90:
		ctl |= IGFX_PLANE_CTL_ROTATE_90;
		break;
	case GDI_ROTATION_180:
		ctl |= IGFX_PLANE_CTL_ROTATE_180;
		break;
	case GDI_ROTATION_270:
		ctl |= IGFX_PLANE_CTL_ROTATE_270;
		break;
	case GDI_ROTATION_FLIP_H:
		ctl |= IGFX_PLANE_CTL_FLIP_HORIZONTAL;
		break;
	default:
		ctl |= IGFX_PLANE_CTL_ROTATE_0;
		break;
	}
	if ((plane->iap_flags & GDI_DISPLAY_PLANE_FLAG_PREMULT) != 0)
		ctl |= IGFX_PLANE_CTL_ALPHA_HW_PREMULTIPLY;
	else if ((plane->iap_flags & GDI_DISPLAY_PLANE_FLAG_ALPHA) != 0 ||
	    (plane->iap_alpha != 0 && plane->iap_alpha < 255U))
		ctl |= IGFX_PLANE_CTL_ALPHA_SW_PREMULTIPLY;
	if (plane->iap_color_space == GDI_COLOR_SPACE_YCBCR444 ||
	    plane->iap_color_space == GDI_COLOR_SPACE_YCBCR422)
		ctl |= IGFX_PLANE_CTL_YUV_TO_RGB_CSC_FORMAT_BT709;
	igfx_mmio_write32(st, IGFX_PLANE_KEYVAL(plane->iap_pipe,
	    plane->iap_hw_plane), 0);
	igfx_mmio_write32(st, IGFX_PLANE_KEYMSK(plane->iap_pipe,
	    plane->iap_hw_plane),
	    ((plane->iap_flags & (GDI_DISPLAY_PLANE_FLAG_ALPHA |
	    GDI_DISPLAY_PLANE_FLAG_PREMULT)) != 0 ||
	    (plane->iap_alpha != 0 && plane->iap_alpha < 255U)) ?
	    IGFX_PLANE_KEYMSK_ALPHA_ENABLE : 0);
	igfx_mmio_write32(st, IGFX_PLANE_KEYMAX(plane->iap_pipe,
	    plane->iap_hw_plane),
	    (plane->iap_alpha != 0 ? plane->iap_alpha : 255U) <<
	    IGFX_PLANE_KEYMAX_ALPHA_SHIFT);
	igfx_mmio_write32(st, IGFX_PLANE_OFFSET(plane->iap_pipe,
	    plane->iap_hw_plane),
	    (plane->iap_src_y << IGFX_PLANE_OFFSET_Y_SHIFT) |
	    (plane->iap_src_x & IGFX_PLANE_OFFSET_X_MASK));
	stride_units = (uint32_t)(plane->iap_stride >>
	    IGFX_PLANE_STRIDE_SHIFT);
	igfx_mmio_write32(st, IGFX_PLANE_STRIDE(plane->iap_pipe,
	    plane->iap_hw_plane), stride_units & IGFX_PLANE_STRIDE_MASK);
	igfx_mmio_write32(st, IGFX_PLANE_POS(plane->iap_pipe,
	    plane->iap_hw_plane),
	    (plane->iap_dst_y << IGFX_PLANE_POS_Y_SHIFT) |
	    (plane->iap_dst_x & IGFX_PLANE_POS_X_MASK));
	igfx_mmio_write32(st, IGFX_PLANE_SIZE(plane->iap_pipe,
	    plane->iap_hw_plane),
	    ((plane->iap_height - 1U) << IGFX_PLANE_SIZE_Y_SHIFT) |
	    ((plane->iap_width - 1U) & IGFX_PLANE_SIZE_X_MASK));
	igfx_mmio_write32(st, IGFX_PLANE_SURF(plane->iap_pipe,
	    plane->iap_hw_plane), surf);
	if (plane->iap_width != plane->iap_dst_width ||
	    plane->iap_height != plane->iap_dst_height) {
		scale_num = plane->iap_width;
		scale_den = plane->iap_dst_width;
		hscale = (scale_num << IGFX_PS_SCALE_FRAC_BITS) / scale_den;
		scale_num = plane->iap_height;
		scale_den = plane->iap_dst_height;
		vscale = (scale_num << IGFX_PS_SCALE_FRAC_BITS) / scale_den;
		igfx_mmio_write32(st, IGFX_PS_CTRL(plane->iap_pipe, ps),
		    IGFX_PS_CTRL_ENABLE | IGFX_PS_CTRL_MODE_DYN |
		    IGFX_PS_CTRL_FILTER_BILINEAR |
		    IGFX_PS_CTRL_PIPE_GAMMA_DISABLE);
		igfx_mmio_write32(st, IGFX_PS_WIN_POS(plane->iap_pipe, ps),
		    (plane->iap_dst_x << IGFX_PS_WIN_POS_X_SHIFT) |
		    (plane->iap_dst_y & IGFX_PS_WIN_POS_Y_MASK));
		igfx_mmio_write32(st, IGFX_PS_WIN_SZ(plane->iap_pipe, ps),
		    (plane->iap_dst_width << IGFX_PS_WIN_SZ_X_SHIFT) |
		    (plane->iap_dst_height & IGFX_PS_WIN_SZ_Y_MASK));
		igfx_mmio_write32(st, IGFX_PS_VSCALE(plane->iap_pipe, ps),
		    vscale);
		igfx_mmio_write32(st, IGFX_PS_HSCALE(plane->iap_pipe, ps),
		    hscale);
		igfx_mmio_write32(st, IGFX_PS_VPHASE(plane->iap_pipe, ps), 0);
		igfx_mmio_write32(st, IGFX_PS_HPHASE(plane->iap_pipe, ps), 0);
	} else {
		igfx_mmio_write32(st, IGFX_PS_CTRL(plane->iap_pipe, ps), 0);
	}
	igfx_mmio_write32(st, IGFX_PLANE_CTL(plane->iap_pipe,
	    plane->iap_hw_plane), ctl);
	(void) igfx_mmio_read32(st, IGFX_PLANE_CTL(plane->iap_pipe,
	    plane->iap_hw_plane));
}

static int
igfx_display_program_head_locked(igfx_state_t *st,
    const igfx_active_head_t *head, const igfx_display_regs_t *saved)
{
	igfx_wrpll_params_t pll;
	uint32_t cfgcr1;
	uint32_t cfgcr2;
	uint32_t ctrl1;
	uint32_t ctrl2;
	uint32_t lcpll2;
	uint32_t ddi_buf;
	uint32_t trans;
	uint32_t pipeconf;
	uint32_t dip;
	uint32_t balance;
	uint32_t chicken;
	uint32_t v;
	uint32_t i;
	uint32_t bpc_bits = 0;
	uint32_t mode_sel = IGFX_TRANS_DDI_MODE_SELECT_HDMI;
	const gdi_display_connector_desc_t *cd;
	const gdi_display_mode_desc_t *mode = NULL;
	uint8_t avi[IGFX_HDMI_DIP_FIELDS * 4U];
	uint8_t hdr[IGFX_HDMI_DIP_FIELDS * 4U];

	if (igfx_display_wrpll_params(head->iah_pixel_clock_khz, &pll) != 0)
		return (-1);
	if (head->iah_connector_id < st->is_connector_count)
		cd = &st->is_connectors[head->iah_connector_id];
	else
		return (-1);
	if (head->iah_mode_id <
	    st->is_connector_mode_counts[head->iah_connector_id])
		mode = &st->is_connector_modes[head->iah_connector_id]
		    [head->iah_mode_id];
	if (mode == NULL)
		return (-1);
	cfgcr1 = IGFX_DPLL_CFGCR1_FREQ_ENABLE |
	    (pll.iwp_dco_fraction << IGFX_DPLL_CFGCR1_DCO_FRACTION_SHIFT) |
	    pll.iwp_dco_integer;
	cfgcr2 = (pll.iwp_qdiv_ratio << IGFX_DPLL_CFGCR2_QDIV_RATIO_SHIFT) |
	    (pll.iwp_qdiv_mode != 0 ? IGFX_DPLL_CFGCR2_QDIV_MODE : 0) |
	    pll.iwp_kdiv | pll.iwp_pdiv | pll.iwp_central_freq;
	ctrl1 = igfx_mmio_read32(st, IGFX_DPLL_CTRL1);
	ctrl1 &= ~(0x3fU << (head->iah_pll * 6U));
	ctrl1 |= IGFX_DPLL_CTRL1_OVERRIDE(head->iah_pll) |
	    IGFX_DPLL_CTRL1_HDMI_MODE(head->iah_pll);
	ctrl2 = igfx_mmio_read32(st, IGFX_DPLL_CTRL2);
	ctrl2 &= ~(IGFX_DPLL_CTRL2_DDI_CLK_OFF(head->iah_ddi) |
	    IGFX_DPLL_CTRL2_DDI_CLK_SEL_MASK(head->iah_ddi) |
	    IGFX_DPLL_CTRL2_DDI_SEL_OVERRIDE(head->iah_ddi));
	ctrl2 |= IGFX_DPLL_CTRL2_DDI_CLK_SEL(head->iah_pll, head->iah_ddi) |
	    IGFX_DPLL_CTRL2_DDI_SEL_OVERRIDE(head->iah_ddi);

	igfx_mmio_write32(st, IGFX_PLANE_CTL(head->iah_pipe,
	    IGFX_PLANE_PRIMARY), 0);
	(void) igfx_mmio_read32(st, IGFX_PLANE_CTL(head->iah_pipe,
	    IGFX_PLANE_PRIMARY));
	(void) igfx_display_pipe_off(st, head->iah_pipe, B_TRUE);
	ddi_buf = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(head->iah_ddi));
	if (ddi_buf == 0xffffffffU)
		return (-1);
	if ((ddi_buf & IGFX_DDI_BUF_CTL_ENABLE) != 0) {
		igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(head->iah_ddi),
		    ddi_buf & ~IGFX_DDI_BUF_CTL_ENABLE);
		(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(head->iah_ddi));
	}
	igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(head->iah_trans), 0);
	igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(head->iah_trans),
	    IGFX_TRANS_CLK_SEL_DISABLED);
	lcpll2 = igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
	igfx_mmio_write32(st, IGFX_LCPLL2_CTL,
	    lcpll2 & ~IGFX_DPLL_PLL_ENABLE);
	igfx_mmio_write32(st, IGFX_DPLL_CTRL1, ctrl1);
	igfx_mmio_write32(st, IGFX_DPLL_CFGCR1(head->iah_pll), cfgcr1);
	igfx_mmio_write32(st, IGFX_DPLL_CFGCR2(head->iah_pll), cfgcr2);
	igfx_mmio_write32(st, IGFX_DPLL_CTRL2, ctrl2);
	igfx_mmio_write32(st, IGFX_LCPLL2_CTL, lcpll2 | IGFX_DPLL_PLL_ENABLE);
	(void) igfx_mmio_read32(st, IGFX_LCPLL2_CTL);
	for (i = 0; i < IGFX_HDMI_PLL_POLL_COUNT; i++) {
		if ((igfx_mmio_read32(st, IGFX_DPLL_STATUS) &
		    IGFX_DPLL_STATUS_LOCK(head->iah_pll)) != 0)
			break;
		drv_usecwait(IGFX_HDMI_PLL_POLL_USECS);
	}
	if (i == IGFX_HDMI_PLL_POLL_COUNT) {
		cmn_err(CE_WARN,
		    "igfx: DPLL%u lock timeout status=0x%x",
		    head->iah_pll, igfx_mmio_read32(st, IGFX_DPLL_STATUS));
		return (-1);
	}
	igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_LO(head->iah_ddi, 9),
	    0x80003015U);
	igfx_mmio_write32(st, IGFX_DDI_BUF_TRANS_HI(head->iah_ddi, 9),
	    0x000000cdU);
	balance = igfx_mmio_read32(st, IGFX_DISPIO_CR_TX_BMU_CR0);
	balance &= ~(IGFX_BALANCE_LEG_MASK(head->iah_ddi) |
	    IGFX_BALANCE_LEG_DISABLE(head->iah_ddi));
	balance |= 1U << IGFX_BALANCE_LEG_SHIFT(head->iah_ddi);
	igfx_mmio_write32(st, IGFX_DISPIO_CR_TX_BMU_CR0, balance);
	chicken = igfx_mmio_read32(st, IGFX_CHICKEN_TRANS(head->iah_trans));
	igfx_mmio_write32(st, IGFX_CHICKEN_TRANS(head->iah_trans),
	    chicken | IGFX_CHICKEN_TRANS_A_ENABLE |
	    IGFX_CHICKEN_TRANS_A_VALUE);
	(void) igfx_mmio_read32(st, IGFX_CHICKEN_TRANS(head->iah_trans));
	drv_usecwait(1);
	igfx_mmio_write32(st, IGFX_CHICKEN_TRANS(head->iah_trans), chicken);
	igfx_mmio_write32(st, IGFX_TRANS_CLK_SEL(head->iah_trans),
	    IGFX_TRANS_CLK_SEL_PORT(head->iah_ddi));
	if (head->iah_bpc == 10)
		bpc_bits = IGFX_TRANS_DDI_BPC_10;
	else if (head->iah_bpc == 12)
		bpc_bits = IGFX_TRANS_DDI_BPC_12;
	if (cd->gdcd_type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT) {
		if (igfx_display_dp_link_train_locked(st, head) != 0)
			return (-1);
		if ((cd->gdcd_capabilities & GDI_CONNECTOR_CAP_MST) != 0) {
			mode_sel = IGFX_TRANS_DDI_MODE_SELECT_DP_MST;
			igfx_display_mst_program_locked(st, head->iah_ddi,
			    head->iah_head_id);
		} else {
			mode_sel = IGFX_TRANS_DDI_MODE_SELECT_DP_SST;
		}
		if ((cd->gdcd_capabilities & GDI_CONNECTOR_CAP_DSC) != 0)
			igfx_display_dsc_program_locked(st, head->iah_ddi,
			    8, head->iah_width, head->iah_height);
	}
	trans = IGFX_TRANS_DDI_FUNC_ENABLE |
	    IGFX_TRANS_DDI_SELECT_PORT(head->iah_ddi) | mode_sel |
	    bpc_bits;
	if (head->iah_connector_id < st->is_connector_count &&
	    cd->gdcd_type == GDI_DISPLAY_CONNECTOR_HDMI) {
		if ((head->iah_sync_flags &
		    GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE) != 0)
			trans |= IGFX_TRANS_DDI_PVSYNC;
		if ((head->iah_sync_flags &
		    GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE) != 0)
			trans |= IGFX_TRANS_DDI_PHSYNC;
		if (head->iah_pixel_clock_khz > 340000U)
			trans |= IGFX_TRANS_DDI_HIGH_TMDS_CHAR_RATE |
			    IGFX_TRANS_DDI_HDMI_SCRAMBLING;
	} else if (cd->gdcd_type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT) {
		uint32_t width = cd->gdcd_max_lanes != 0 ?
		    cd->gdcd_max_lanes : 4U;
		trans |= IGFX_TRANS_DDI_PORT_WIDTH(width);
		if (mode_sel == IGFX_TRANS_DDI_MODE_SELECT_DP_MST)
			trans |= IGFX_TRANS_DDI_DP_VC_PAYLOAD_ALLOC;
	}
	dip = igfx_mmio_read32(st, IGFX_HSW_VIDEO_DIP_CTL(head->iah_trans));
	igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(head->iah_trans),
	    dip & ~(IGFX_VIDEO_DIP_ENABLE_AVI | IGFX_VIDEO_DIP_ENABLE_GCP |
	    IGFX_VIDEO_DIP_ENABLE_GMP));
	if (cd->gdcd_type == GDI_DISPLAY_CONNECTOR_HDMI) {
		gdi_display_head_state_t hs;
		(void) memset(&hs, 0, sizeof (hs));
		hs.gdhs_color_space = head->iah_color_space;
		igfx_display_build_avi(&hs, mode, avi);
		for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
			const uint8_t *b = &avi[i * 4U];
			igfx_mmio_write32(st,
			    IGFX_HSW_VIDEO_DIP_AVI_DATA(head->iah_trans) +
			    i * 4U,
			    (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
			    ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24));
		}
		igfx_mmio_write32(st,
		    IGFX_HSW_VIDEO_DIP_GCP(head->iah_trans), 0);
		if ((head->iah_flags & GDI_DISPLAY_HEAD_FLAG_HDR) != 0) {
			igfx_display_build_hdr(&head->iah_hdr, hdr);
			for (i = 0; i < IGFX_HDMI_DIP_FIELDS; i++) {
				const uint8_t *b = &hdr[i * 4U];
				igfx_mmio_write32(st,
				    IGFX_HSW_VIDEO_DIP_GMP_DATA(
				    head->iah_trans) +
				    i * 4U,
				    (uint32_t)b[0] |
				    ((uint32_t)b[1] << 8) |
				    ((uint32_t)b[2] << 16) |
				    ((uint32_t)b[3] << 24));
			}
			dip |= IGFX_VIDEO_DIP_ENABLE_GMP;
		}
		igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(head->iah_trans),
		    dip | IGFX_VIDEO_DIP_ENABLE_AVI |
		    IGFX_VIDEO_DIP_ENABLE_GCP);
	} else if (cd->gdcd_type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT) {
		igfx_mmio_write32(st, IGFX_HSW_VIDEO_DIP_CTL(head->iah_trans),
		    dip);
	}
	(void) igfx_mmio_read32(st, IGFX_HSW_VIDEO_DIP_CTL(head->iah_trans));
	if ((head->iah_flags & GDI_DISPLAY_HEAD_FLAG_VRR) != 0) {
		igfx_mmio_write32(st, IGFX_TRANS_VRR_CTL(head->iah_trans),
		    IGFX_TRANS_VRR_CTL_ENABLE | IGFX_TRANS_VRR_CTL_VBLANK);
	}
	igfx_mmio_write32(st, igfx_pipe_htotal(head->iah_pipe),
	    ((head->iah_htotal - 1U) << 16) | (head->iah_width - 1U));
	igfx_mmio_write32(st, igfx_pipe_hblank(head->iah_pipe),
	    ((head->iah_htotal - 1U) << 16) | (head->iah_width - 1U));
	igfx_mmio_write32(st, igfx_pipe_hsync(head->iah_pipe),
	    ((head->iah_hsync_end - 1U) << 16) |
	    (head->iah_hsync_start - 1U));
	igfx_mmio_write32(st, igfx_pipe_vtotal(head->iah_pipe),
	    ((head->iah_vtotal - 1U) << 16) | (head->iah_height - 1U));
	igfx_mmio_write32(st, igfx_pipe_vblank(head->iah_pipe),
	    ((head->iah_vtotal - 1U) << 16) | (head->iah_height - 1U));
	igfx_mmio_write32(st, igfx_pipe_vsync(head->iah_pipe),
	    ((head->iah_vsync_end - 1U) << 16) |
	    (head->iah_vsync_start - 1U));
	igfx_mmio_write32(st, igfx_pipe_pipesrc(head->iah_pipe),
	    ((head->iah_width - 1U) << 16) | (head->iah_height - 1U));
	igfx_mmio_write32(st, igfx_pipe_gamma(head->iah_pipe), 0);
	pipeconf = saved->idr_pipeconf & ~(IGFX_PIPECONF_ENABLE |
	    IGFX_PIPECONF_STATE_ENABLE | (7U << 5));
	pipeconf |= (head->iah_bpc == 10 ? (1U << 5) :
	    (head->iah_bpc == 12 ? (3U << 5) : 0));
	igfx_mmio_write32(st, igfx_pipe_pipeconf(head->iah_pipe), pipeconf);
	igfx_mmio_write32(st, IGFX_TRANS_DDI_FUNC_CTL(head->iah_trans), trans);
	igfx_mmio_write32(st, igfx_pipe_pipeconf(head->iah_pipe),
	    pipeconf | IGFX_PIPECONF_ENABLE);
	(void) igfx_mmio_read32(st, igfx_pipe_pipeconf(head->iah_pipe));
	ddi_buf = (igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(head->iah_ddi)) &
	    ~IGFX_DDI_BUF_EMP_MASK) | IGFX_DDI_BUF_TRANS_SELECT(9) |
	    IGFX_DDI_BUF_CTL_ENABLE;
	igfx_mmio_write32(st, IGFX_DDI_BUF_CTL(head->iah_ddi), ddi_buf);
	(void) igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(head->iah_ddi));
	for (i = 0; i < IGFX_HDMI_DDI_POLL_COUNT; i++) {
		v = igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(head->iah_ddi));
		if (v != 0xffffffffU && (v & IGFX_DDI_BUF_IS_IDLE) == 0)
			break;
		drv_usecwait(IGFX_HDMI_DDI_POLL_USECS);
	}
	if (i == IGFX_HDMI_DDI_POLL_COUNT) {
		cmn_err(CE_WARN, "igfx: DDI %c activation timeout buf=0x%x",
		    'A' + head->iah_ddi,
		    igfx_mmio_read32(st, IGFX_DDI_BUF_CTL(head->iah_ddi)));
		return (-1);
	}
	return (0);
}
static void
igfx_display_commit_worker(void *arg)
{
	igfx_display_work_t *work = arg;
	igfx_state_t *st = work->idw_state;
	const gdi_display_state_t *state = &work->idw_commit_state;
	igfx_active_head_t *new_heads = NULL;
	igfx_active_plane_t *new_planes = NULL;
	igfx_active_plane_t *old_planes = NULL;
	igfx_display_regs_t *rollback_heads = NULL;
	igfx_plane_regs_t *rollback_planes = NULL;
	boolean_t *head_touched = NULL;
	boolean_t *plane_touched = NULL;
	boolean_t *new_map = NULL;
	boolean_t *old_map = NULL;
	uint64_t *bound_pages[GDI_DISPLAY_MAX_PLANES];
	uint32_t bound_counts[GDI_DISPLAY_MAX_PLANES];
	uint64_t *fw_rollback = NULL;
	uint32_t fw_pages = 0;
	boolean_t fw_captured = B_FALSE;
	uint32_t primary_fw_used = 0;
	uint32_t i;
	uint32_t j;
	uint32_t hi;
	uint32_t pi;
	uint32_t pipe;
	uint32_t trans;
	uint32_t ddi;
	uint32_t pll;
	uint32_t connector;
	uint32_t pages;
	uint32_t head_index;
	uint32_t plane_index;
	uint32_t base_page;
	boolean_t canceled;
	boolean_t active = B_FALSE;
	boolean_t power_held = B_FALSE;
	boolean_t inject_reg = B_FALSE;
	boolean_t inject_pte = B_FALSE;
	int rc = -1;
	igfx_dma_map_t dma_map;

	(void) memset(bound_pages, 0, sizeof (bound_pages));
	(void) memset(bound_counts, 0, sizeof (bound_counts));
	(void) memset(&dma_map, 0, sizeof (dma_map));

	new_heads = kmem_zalloc(sizeof (*new_heads) * GDI_DISPLAY_MAX_HEADS,
	    KM_SLEEP);
	new_planes = kmem_zalloc(sizeof (*new_planes) * GDI_DISPLAY_MAX_PLANES,
	    KM_SLEEP);
	old_planes = kmem_zalloc(sizeof (*old_planes) * GDI_DISPLAY_MAX_PLANES,
	    KM_SLEEP);
	rollback_heads = kmem_zalloc(sizeof (*rollback_heads) *
	    GDI_DISPLAY_MAX_HEADS, KM_SLEEP);
	rollback_planes = kmem_zalloc(sizeof (*rollback_planes) *
	    GDI_DISPLAY_MAX_PLANES, KM_SLEEP);
	head_touched = kmem_zalloc(sizeof (*head_touched) *
	    GDI_DISPLAY_MAX_HEADS, KM_SLEEP);
	plane_touched = kmem_zalloc(sizeof (*plane_touched) *
	    GDI_DISPLAY_MAX_PLANES, KM_SLEEP);
	new_map = kmem_zalloc(sizeof (*new_map) * GDI_DISPLAY_MAX_PLANES,
	    KM_SLEEP);
	old_map = kmem_zalloc(sizeof (*old_map) * GDI_DISPLAY_MAX_PLANES,
	    KM_SLEEP);

	for (i = 0; i < state->gds_plane_count; i++) {
		const gdi_display_state_plane_t *ps = &state->gds_planes[i];

		if (st->is_bringup_fault_inject &&
		    ps->gdsp_bo_kvaddr != NULL &&
		    ps->gdsp_offset <= ps->gdsp_bo_size -
		    sizeof (uint32_t)) {
			uint32_t magic = *(volatile uint32_t *)(uintptr_t)
			    (ps->gdsp_bo_kvaddr + ps->gdsp_offset);

			if (magic == IGFX_DISPLAY_RESTORE_FAIL_MAGIC)
				inject_reg = B_TRUE;
			else if (magic ==
			    IGFX_DISPLAY_RESTORE_PTE_FAIL_MAGIC)
				inject_pte = B_TRUE;
		}
		pages = work->idw_plane_pages[i];
		if (pages == 0 || pages > IGFX_DISPLAY_MAX_PAGES)
			goto out;
		bound_pages[i] = kmem_alloc(pages * sizeof (uint64_t),
		    KM_SLEEP);
		bound_counts[i] = pages;
		if (igfx_dma_bind_pages_flags_max(st,
		    ps->gdsp_bo_kvaddr + ps->gdsp_offset,
		    (uint64_t)pages * PAGESIZE, &dma_map, bound_pages[i],
		    &pages, B_TRUE, IGFX_DISPLAY_MAX_PAGES) != 0) {
			cmn_err(CE_WARN,
			    "igfx: scanout BO DMA bind failed plane=%u "
			    "offset=0x%llx", ps->gdsp_plane_id,
			    (u_longlong_t)ps->gdsp_offset);
			goto out;
		}
		igfx_dma_map_free(&dma_map);
		if (pages != bound_counts[i]) {
			cmn_err(CE_WARN,
			    "igfx: scanout page count changed plane=%u",
			    ps->gdsp_plane_id);
			goto out;
		}
	}

	mutex_enter(&st->is_display_lock);
	if (work->idw_canceled) {
		mutex_exit(&st->is_display_lock);
		goto out;
	}
	if (st->is_suspended || st->is_console_lost ||
	    igfx_display_power_get_locked(st) != 0) {
		mutex_exit(&st->is_display_lock);
		goto out;
	}
	power_held = B_TRUE;
	if (inject_reg)
		st->is_console_fault_inject = B_TRUE;
	if (inject_pte)
		st->is_console_fault_inject_pte = B_TRUE;
	st->is_console_touched = B_TRUE;
	st->is_console_dirty = B_TRUE;
	(void) memcpy(new_heads, st->is_active_heads, sizeof (*new_heads) *
	    GDI_DISPLAY_MAX_HEADS);
	(void) memcpy(new_planes, st->is_active_planes, sizeof (*new_planes) *
	    GDI_DISPLAY_MAX_PLANES);

	/*
	 * Assign resources and capture rollback snapshots for committed
	 * heads.
	 */
	for (i = 0; i < state->gds_head_count; i++) {
		const gdi_display_head_state_t *hs = &state->gds_heads[i];

		head_index = GDI_DISPLAY_MAX_HEADS;
		for (j = 0; j < GDI_DISPLAY_MAX_HEADS; j++) {
			if (new_heads[j].iah_active &&
			    new_heads[j].iah_head_id == hs->gdhs_head_id) {
				head_index = j;
				break;
			}
		}
		if (head_index == GDI_DISPLAY_MAX_HEADS) {
			for (j = 0; j < GDI_DISPLAY_MAX_HEADS; j++) {
				if (!new_heads[j].iah_active) {
					head_index = j;
					break;
				}
			}
		}
		if (head_index == GDI_DISPLAY_MAX_HEADS ||
		    hs->gdhs_connector_id >= st->is_connector_count ||
		    hs->gdhs_head_id >= st->is_head_count)
			goto rollback;
		connector = hs->gdhs_connector_id;
		ddi = st->is_connector_ddi[connector];
		if (ddi > 5U)
			goto rollback;
		if (new_heads[head_index].iah_active) {
			pipe = new_heads[head_index].iah_pipe;
			trans = new_heads[head_index].iah_trans;
			pll = new_heads[head_index].iah_pll;
		} else {
			pipe = GDI_DISPLAY_MAX_HEADS;
			for (j = 0; j < IGFX_DISPLAY_MAX_PIPES; j++) {
				uint32_t k;
				boolean_t used = B_FALSE;

				for (k = 0; k < GDI_DISPLAY_MAX_HEADS; k++) {
					if (new_heads[k].iah_active &&
					    new_heads[k].iah_pipe == j) {
						used = B_TRUE;
						break;
					}
				}
				if (!used) {
					pipe = j;
					break;
				}
			}
			if (pipe == GDI_DISPLAY_MAX_HEADS)
				goto rollback;
			trans = pipe;
			pll = pipe + 1U;
		}
		if (!new_heads[head_index].iah_active) {
			(void) memset(&new_heads[head_index], 0,
			    sizeof (new_heads[head_index]));
			new_heads[head_index].iah_saved_valid = B_FALSE;
		}
		igfx_display_regs_read(st, pipe, trans, ddi, pll,
		    &rollback_heads[head_index]);
		if (!new_heads[head_index].iah_saved_valid) {
			new_heads[head_index].iah_saved =
			    rollback_heads[head_index];
			new_heads[head_index].iah_saved_valid = B_TRUE;
		}
		head_touched[head_index] = B_TRUE;
		new_heads[head_index].iah_active = B_TRUE;
		new_heads[head_index].iah_head_id = hs->gdhs_head_id;
		new_heads[head_index].iah_connector_id = connector;
		new_heads[head_index].iah_pipe = pipe;
		new_heads[head_index].iah_trans = trans;
		new_heads[head_index].iah_ddi = ddi;
		new_heads[head_index].iah_pll = pll;
		new_heads[head_index].iah_mode_id = hs->gdhs_mode_id;
		new_heads[head_index].iah_flags = hs->gdhs_flags;
		new_heads[head_index].iah_color_space = hs->gdhs_color_space;
		new_heads[head_index].iah_colorimetry = hs->gdhs_colorimetry;
		new_heads[head_index].iah_transfer = hs->gdhs_transfer;
		new_heads[head_index].iah_bpc = hs->gdhs_bpc != 0 ?
		    hs->gdhs_bpc : 8U;
		new_heads[head_index].iah_vrr_min_hz = hs->gdhs_vrr_min_hz;
		new_heads[head_index].iah_vrr_max_hz = hs->gdhs_vrr_max_hz;
		new_heads[head_index].iah_hdr = hs->gdhs_hdr;
		if (hs->gdhs_mode_id >=
		    st->is_connector_mode_counts[connector])
			goto rollback;
		{
			const gdi_display_mode_desc_t *m =
			    &st->is_connector_modes[connector]
			    [hs->gdhs_mode_id];
			new_heads[head_index].iah_width = m->gdmd_width;
			new_heads[head_index].iah_height = m->gdmd_height;
			new_heads[head_index].iah_pixel_clock_khz =
			    m->gdmd_pixel_clock_khz;
			new_heads[head_index].iah_refresh_hz =
			    m->gdmd_refresh_hz;
			new_heads[head_index].iah_htotal = m->gdmd_htotal;
			new_heads[head_index].iah_hblank = m->gdmd_hblank;
			new_heads[head_index].iah_hsync_start =
			    m->gdmd_hsync_start;
			new_heads[head_index].iah_hsync_end =
			    m->gdmd_hsync_end;
			new_heads[head_index].iah_vtotal = m->gdmd_vtotal;
			new_heads[head_index].iah_vblank = m->gdmd_vblank;
			new_heads[head_index].iah_vsync_start =
			    m->gdmd_vsync_start;
			new_heads[head_index].iah_vsync_end =
			    m->gdmd_vsync_end;
			new_heads[head_index].iah_sync_flags = m->gdmd_flags &
			    (GDI_DISPLAY_MODE_FLAG_HSYNC_POSITIVE |
			    GDI_DISPLAY_MODE_FLAG_VSYNC_POSITIVE);
		}
	}

	/* Assign plane mappings and capture rollback snapshots. */
	for (i = 0; i < state->gds_plane_count; i++) {
		const gdi_display_state_plane_t *ps = &state->gds_planes[i];
		igfx_active_plane_t *plane;
		igfx_active_head_t *head;
		uint32_t hw_plane;

		plane_index = GDI_DISPLAY_MAX_PLANES;
		for (j = 0; j < GDI_DISPLAY_MAX_PLANES; j++) {
			if (new_planes[j].iap_active &&
			    new_planes[j].iap_plane_id == ps->gdsp_plane_id) {
				plane_index = j;
				break;
			}
		}
		if (plane_index == GDI_DISPLAY_MAX_PLANES) {
			for (j = 0; j < GDI_DISPLAY_MAX_PLANES; j++) {
				if (!new_planes[j].iap_active) {
					plane_index = j;
					break;
				}
			}
		}
		if (plane_index == GDI_DISPLAY_MAX_PLANES)
			goto rollback;
		head_index = GDI_DISPLAY_MAX_HEADS;
		for (j = 0; j < GDI_DISPLAY_MAX_HEADS; j++) {
			if (new_heads[j].iah_active &&
			    new_heads[j].iah_head_id == ps->gdsp_head_id) {
				head_index = j;
				break;
			}
		}
		if (head_index == GDI_DISPLAY_MAX_HEADS)
			goto rollback;
		head = &new_heads[head_index];
		hw_plane = igfx_display_plane_hw_plane(st,
		    ps->gdsp_plane_id);
		if (new_planes[plane_index].iap_active) {
			old_planes[plane_index] = new_planes[plane_index];
			old_map[plane_index] =
			    new_planes[plane_index].iap_dynamic_ggtt;
		} else {
			(void) memset(&new_planes[plane_index], 0,
			    sizeof (new_planes[plane_index]));
		}
		plane = &new_planes[plane_index];
		igfx_plane_regs_read(st, head->iah_pipe, hw_plane,
		    &rollback_planes[plane_index]);
		if (!plane->iap_active || !plane->iap_dynamic_ggtt) {
			if (!plane->iap_active)
				plane->iap_saved = rollback_planes[plane_index];
		}
		if (new_planes[plane_index].iap_active &&
		    old_map[plane_index] && plane->iap_saved.ipr_ctl == 0 &&
		    old_planes[plane_index].iap_active) {
			plane->iap_saved = old_planes[plane_index].iap_saved;
		}
		plane->iap_active = B_TRUE;
		plane->iap_plane_id = ps->gdsp_plane_id;
		plane->iap_head_id = ps->gdsp_head_id;
		plane->iap_hw_plane = hw_plane;
		plane->iap_pipe = head->iah_pipe;
		plane->iap_format = ps->gdsp_format;
		plane->iap_flags = ps->gdsp_flags;
		plane->iap_rotation = ps->gdsp_rotation;
		plane->iap_alpha = ps->gdsp_alpha;
		plane->iap_zorder = ps->gdsp_zorder;
		plane->iap_color_space = ps->gdsp_color_space;
		plane->iap_colorimetry = ps->gdsp_colorimetry;
		plane->iap_transfer = ps->gdsp_transfer;
		plane->iap_bpc = ps->gdsp_bpc;
		plane->iap_src_x = ps->gdsp_src_x;
		plane->iap_src_y = ps->gdsp_src_y;
		plane->iap_width = ps->gdsp_width;
		plane->iap_height = ps->gdsp_height;
		plane->iap_dst_x = ps->gdsp_dst_x;
		plane->iap_dst_y = ps->gdsp_dst_y;
		plane->iap_dst_width = ps->gdsp_dst_width;
		plane->iap_dst_height = ps->gdsp_dst_height;
		plane->iap_stride = ps->gdsp_stride;
		plane->iap_offset = ps->gdsp_offset;
		plane->iap_modifier = ps->gdsp_modifier;
		plane->iap_pages = bound_counts[i];
		plane->iap_dynamic_ggtt = B_FALSE;
		plane->iap_map.igm_mapped = B_FALSE;
		plane_touched[plane_index] = B_TRUE;
		if (hw_plane == IGFX_PLANE_PRIMARY && !primary_fw_used &&
		    st->is_display_orig_ptes != NULL &&
		    bound_counts[i] <= st->is_display_surf_pages) {
			if (!fw_captured) {
				fw_pages = st->is_display_surf_pages;
				fw_rollback = kmem_alloc(fw_pages *
				    sizeof (uint64_t), KM_SLEEP);
				base_page = st->is_display_surf / PAGESIZE;
				mutex_enter(&st->is_ggtt_lock);
				for (j = 0; j < fw_pages; j++) {
					uint32_t off = IGFX_GGTT_PTE_OFFSET +
					    (base_page + j) *
					    (uint32_t)sizeof (uint64_t);
					fw_rollback[j] =
					    igfx_ggtt_read64(st, off);
				}
				mutex_exit(&st->is_ggtt_lock);
				fw_captured = B_TRUE;
			}
			base_page = st->is_display_surf / PAGESIZE;
			mutex_enter(&st->is_ggtt_lock);
			for (j = 0; j < bound_counts[i]; j++) {
				uint32_t off = IGFX_GGTT_PTE_OFFSET +
				    (base_page + j) *
				    (uint32_t)sizeof (uint64_t);
				igfx_ggtt_write64(st, off,
				    bound_pages[i][j] | IGFX_GGTT_PAGE_PRESENT);
			}
			igfx_ggtt_invalidate(st);
			mutex_exit(&st->is_ggtt_lock);
			plane->iap_ggtt_base = st->is_display_surf;
			plane->iap_dynamic_ggtt = B_FALSE;
			primary_fw_used = 1;
		} else {
			if (igfx_ggtt_map(st, bound_pages[i], bound_counts[i],
			    &plane->iap_map) != 0)
				goto rollback;
			plane->iap_ggtt_base = plane->iap_map.igm_base;
			plane->iap_dynamic_ggtt = B_TRUE;
			new_map[plane_index] = B_TRUE;
		}
	}

	if ((work->idw_flags & GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL) != 0) {
		cmn_err(CE_NOTE,
		    "igfx: scanout commit %llu injected failure",
		    (u_longlong_t)work->idw_commit_id);
		goto rollback;
	}
	/* Program all touched heads, then all touched planes. */
	for (hi = 0; hi < GDI_DISPLAY_MAX_HEADS; hi++) {
		if (!head_touched[hi])
			continue;
		if (igfx_display_program_head_locked(st, &new_heads[hi],
		    &new_heads[hi].iah_saved) != 0)
			goto rollback;
	}
	for (pi = 0; pi < GDI_DISPLAY_MAX_PLANES; pi++) {
		uint32_t h;
		if (!plane_touched[pi])
			continue;
		h = GDI_DISPLAY_MAX_HEADS;
		for (hi = 0; hi < GDI_DISPLAY_MAX_HEADS; hi++) {
			if (new_heads[hi].iah_active &&
			    new_heads[hi].iah_head_id ==
			    new_planes[pi].iap_head_id) {
				h = hi;
				break;
			}
		}
		if (h == GDI_DISPLAY_MAX_HEADS)
			goto rollback;
		igfx_display_program_plane_locked(st, &new_planes[pi],
		    &new_heads[h]);
	}

	for (pi = 0; pi < GDI_DISPLAY_MAX_PLANES; pi++) {
		if (old_map[pi] && old_planes[pi].iap_active) {
			igfx_ggtt_unmap(st, &old_planes[pi].iap_map);
		}
	}
	if (fw_captured)
		kmem_free(fw_rollback, fw_pages * sizeof (uint64_t));
	fw_rollback = NULL;
	(void) memcpy(st->is_active_heads, new_heads,
	    sizeof (*new_heads) * GDI_DISPLAY_MAX_HEADS);
	(void) memcpy(st->is_active_planes, new_planes,
	    sizeof (*new_planes) * GDI_DISPLAY_MAX_PLANES);
	st->is_active_head_count = 0;
	for (hi = 0; hi < GDI_DISPLAY_MAX_HEADS; hi++) {
		if (st->is_active_heads[hi].iah_active)
			st->is_active_head_count++;
	}
	st->is_active_plane_count = 0;
	for (pi = 0; pi < GDI_DISPLAY_MAX_PLANES; pi++) {
		if (st->is_active_planes[pi].iap_active)
			st->is_active_plane_count++;
	}
	hi = GDI_DISPLAY_MAX_HEADS;
	for (i = 0; i < GDI_DISPLAY_MAX_HEADS; i++) {
		if (st->is_active_heads[i].iah_active) {
			hi = i;
			break;
		}
	}
	if (hi != GDI_DISPLAY_MAX_HEADS) {
		igfx_active_head_t *h = &st->is_active_heads[hi];
		st->is_active_pipe = h->iah_pipe;
		st->is_active_trans = h->iah_trans;
		st->is_active_ddi = h->iah_ddi;
		st->is_active_pll = h->iah_pll;
		st->is_active_connector = (int)h->iah_connector_id;
		st->is_scanout_pixel_clock_khz = h->iah_pixel_clock_khz;
		st->is_scanout_htotal = h->iah_htotal;
		st->is_scanout_vtotal = h->iah_vtotal;
		if (h->iah_pixel_clock_khz != 0) {
			uint64_t usecs = ((uint64_t)h->iah_htotal *
			    h->iah_vtotal * 1000ULL +
			    h->iah_pixel_clock_khz / 2U) /
			    h->iah_pixel_clock_khz;
			if (usecs < 1000)
				usecs = 1000;
			if (usecs > 100000)
				usecs = 100000;
			st->is_scanout_frame_usecs = (uint32_t)usecs;
		}
	}
	st->is_scanout_active = B_TRUE;
	st->is_scanout_commit = work->idw_commit_id;
	active = B_TRUE;
	rc = 0;
	{
		uint32_t primary_id = 0;
		uint32_t p_hi = GDI_DISPLAY_MAX_HEADS;
		for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
			if (st->is_active_planes[i].iap_active &&
			    st->is_active_planes[i].iap_hw_plane ==
			    IGFX_PLANE_PRIMARY) {
				primary_id =
				    st->is_active_planes[i].iap_plane_id;
				p_hi = i;
				break;
			}
		}
		if (p_hi != GDI_DISPLAY_MAX_HEADS) {
			igfx_active_plane_t *p = &st->is_active_planes[p_hi];
			igfx_active_head_t *h =
			    &st->is_active_heads[hi !=
			    GDI_DISPLAY_MAX_HEADS ? hi : 0];
			uint32_t live_ctl = igfx_mmio_read32(st,
			    IGFX_PLANE_CTL(h->iah_pipe, IGFX_PLANE_PRIMARY));
			uint32_t live_surf = igfx_mmio_read32(st,
			    IGFX_PLANE_SURF(h->iah_pipe, IGFX_PLANE_PRIMARY));
			uint32_t live_live = igfx_mmio_read32(st,
			    igfx_pipe_dspsurflive(h->iah_pipe));
			uint32_t live_ddi = igfx_mmio_read32(st,
			    IGFX_DDI_BUF_CTL(h->iah_ddi));
			uint32_t live_trans = igfx_mmio_read32(st,
			    IGFX_TRANS_DDI_FUNC_CTL(h->iah_trans));
			cmn_err(CE_NOTE,
			    "igfx: scanout commit %llu mode=%ux%u@%u "
			    "stride=0x%llx clock=%ukHz pll=0x%x/0x%x "
			    "ctrl=0x%x/0x%x dspcntr=0x%x surflive=0x%x "
			    "ddi_buf=0x%x trans=0x%x",
			    (u_longlong_t)work->idw_commit_id, h->iah_width,
			    h->iah_height, h->iah_refresh_hz,
			    (u_longlong_t)p->iap_stride,
			    h->iah_pixel_clock_khz,
			    igfx_mmio_read32(st,
			    IGFX_DPLL_CFGCR1(h->iah_pll)),
			    igfx_mmio_read32(st,
			    IGFX_DPLL_CFGCR2(h->iah_pll)),
			    igfx_mmio_read32(st, IGFX_DPLL_CTRL1),
			    igfx_mmio_read32(st, IGFX_DPLL_CTRL2),
			    live_ctl, live_live, live_ddi, live_trans);
			(void) primary_id;
			(void) live_surf;
		}
	}
	igfx_display_audio_selftest_locked(st);
	goto out_unlock;

rollback:
	if (fw_captured) {
		base_page = st->is_display_surf / PAGESIZE;
		mutex_enter(&st->is_ggtt_lock);
		for (j = 0; j < fw_pages; j++) {
			uint32_t off = IGFX_GGTT_PTE_OFFSET +
			    (base_page + j) * (uint32_t)sizeof (uint64_t);
			igfx_ggtt_write64(st, off, fw_rollback[j]);
		}
		igfx_ggtt_invalidate(st);
		mutex_exit(&st->is_ggtt_lock);
		kmem_free(fw_rollback, fw_pages * sizeof (uint64_t));
		fw_rollback = NULL;
	}
	for (hi = 0; hi < GDI_DISPLAY_MAX_HEADS; hi++) {
		if (!head_touched[hi])
			continue;
		if (new_heads[hi].iah_active) {
			igfx_display_regs_write(st, new_heads[hi].iah_pipe,
			    new_heads[hi].iah_trans,
			    new_heads[hi].iah_ddi,
			    new_heads[hi].iah_pll,
			    &rollback_heads[hi], B_TRUE);
		}
	}
	for (pi = 0; pi < GDI_DISPLAY_MAX_PLANES; pi++) {
		if (!plane_touched[pi])
			continue;
		if (new_map[pi] && new_planes[pi].iap_dynamic_ggtt)
			igfx_ggtt_unmap(st, &new_planes[pi].iap_map);
		if (old_map[pi] && old_planes[pi].iap_active) {
			igfx_plane_regs_write(st,
			    old_planes[pi].iap_pipe,
			    old_planes[pi].iap_hw_plane,
			    &rollback_planes[pi]);
		} else {
			igfx_plane_regs_write(st,
			    new_planes[pi].iap_pipe,
			    new_planes[pi].iap_hw_plane,
			    &rollback_planes[pi]);
		}
	}
	rc = -1;
out_unlock:
	mutex_exit(&st->is_display_lock);
out:
	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
		if (bound_pages[i] != NULL)
			kmem_free(bound_pages[i],
			    bound_counts[i] * sizeof (uint64_t));
	}
	if (new_heads != NULL)
		kmem_free(new_heads, sizeof (*new_heads) *
		    GDI_DISPLAY_MAX_HEADS);
	if (new_planes != NULL)
		kmem_free(new_planes, sizeof (*new_planes) *
		    GDI_DISPLAY_MAX_PLANES);
	if (old_planes != NULL)
		kmem_free(old_planes, sizeof (*old_planes) *
		    GDI_DISPLAY_MAX_PLANES);
	if (rollback_heads != NULL)
		kmem_free(rollback_heads, sizeof (*rollback_heads) *
		    GDI_DISPLAY_MAX_HEADS);
	if (rollback_planes != NULL)
		kmem_free(rollback_planes, sizeof (*rollback_planes) *
		    GDI_DISPLAY_MAX_PLANES);
	if (head_touched != NULL)
		kmem_free(head_touched, sizeof (*head_touched) *
		    GDI_DISPLAY_MAX_HEADS);
	if (plane_touched != NULL)
		kmem_free(plane_touched, sizeof (*plane_touched) *
		    GDI_DISPLAY_MAX_PLANES);
	if (new_map != NULL)
		kmem_free(new_map, sizeof (*new_map) *
		    GDI_DISPLAY_MAX_PLANES);
	if (old_map != NULL)
		kmem_free(old_map, sizeof (*old_map) *
		    GDI_DISPLAY_MAX_PLANES);
	mutex_enter(&st->is_display_lock);
	if (st->is_display_pending == work)
		st->is_display_pending = NULL;
	if (power_held) {
		igfx_display_power_put_locked(st);
		power_held = B_FALSE;
	}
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
	uint32_t total;
	uint32_t n;

	if (st == NULL || countp == NULL)
		return (EINVAL);
	mutex_enter(&st->is_display_lock);
	if (connector_id >= st->is_connector_count) {
		mutex_exit(&st->is_display_lock);
		return (ENOENT);
	}
	total = st->is_connector_mode_counts[connector_id];
	if (modes == NULL || max_modes == 0) {
		*countp = total;
		mutex_exit(&st->is_display_lock);
		return (0);
	}
	n = total;
	if (n > max_modes)
		n = max_modes;
	if (n != 0) {
		(void) memcpy(modes, st->is_connector_modes[connector_id],
		    n * sizeof (*modes));
	}
	*countp = n;
	mutex_exit(&st->is_display_lock);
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
igfx_display_validate(void *priv, const gdi_display_state_t *state)
{
	igfx_state_t *st = priv;
	const gdi_display_head_state_t *hs;
	const gdi_display_state_plane_t *ps;
	const gdi_display_plane_desc_t *pd;
	const gdi_display_head_desc_t *hd;
	const gdi_display_connector_desc_t *cd;
	const gdi_display_mode_desc_t *mode;
	uint32_t connector;
	uint32_t head_id;
	uint32_t format;
	uint32_t bpp;
	uint32_t pages;
	uint32_t i;
	uint32_t j;
	uint64_t map_bytes;
	boolean_t have_primary = B_FALSE;

	if (st == NULL || state == NULL || state->gds_head_count == 0 ||
	    state->gds_head_count > GDI_DISPLAY_MAX_HEADS ||
	    state->gds_plane_count == 0 ||
	    state->gds_plane_count > GDI_DISPLAY_MAX_PLANES)
		return (EINVAL);
	if (st->is_suspended)
		return (EIO);
	if (st->is_console_lost)
		return (EIO);
	for (i = 0; i < state->gds_head_count; i++) {
		hs = &state->gds_heads[i];
		connector = hs->gdhs_connector_id;
		head_id = hs->gdhs_head_id;
		if (connector >= st->is_connector_count ||
		    head_id >= st->is_head_count)
			return (ENOENT);
		cd = &st->is_connectors[connector];
		hd = &st->is_heads[head_id];
		if (cd->gdcd_status != GDI_DISPLAY_CONNECTOR_CONNECTED)
			return (ENXIO);
		if (hd->gdhd_connector_id != connector ||
		    st->is_connector_ddi[connector] > 5U ||
		    (cd->gdcd_type != GDI_DISPLAY_CONNECTOR_HDMI &&
		    cd->gdcd_type != GDI_DISPLAY_CONNECTOR_DISPLAYPORT))
			return (ENOTSUP);
		if (st->is_display_orig_ptes == NULL ||
		    st->is_display_surf_pages == 0)
			return (ENOTSUP);
		if ((hs->gdhs_flags & ~GDI_DISPLAY_HEAD_FLAGS_MASK) != 0 ||
		    (hs->gdhs_color_space & ~GDI_COLOR_SPACE_MASK) != 0 ||
		    (hs->gdhs_colorimetry & ~GDI_COLORIMETRY_MASK) != 0 ||
		    (hs->gdhs_transfer & ~GDI_TRANSFER_MASK) != 0 ||
		    (hs->gdhs_bpc != 0 && hs->gdhs_bpc != 8 &&
		    hs->gdhs_bpc != 10 && hs->gdhs_bpc != 12))
			return (EINVAL);
		if (hs->gdhs_mode_id >=
		    st->is_connector_mode_counts[connector])
			return (ENOSPC);
		mode = &st->is_connector_modes[connector][hs->gdhs_mode_id];
		if ((mode->gdmd_flags & GDI_DISPLAY_MODE_FLAG_INTERLACED) != 0)
			return (ENOSPC);
		if ((hs->gdhs_flags & GDI_DISPLAY_HEAD_FLAG_VRR) != 0) {
			if ((hd->gdhd_capabilities & GDI_HEAD_CAP_VRR) == 0 ||
			    (cd->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_VRR) == 0 ||
			    hs->gdhs_vrr_min_hz == 0 ||
			    hs->gdhs_vrr_max_hz < hs->gdhs_vrr_min_hz ||
			    hs->gdhs_vrr_min_hz < hd->gdhd_vrr_min_hz ||
			    hs->gdhs_vrr_max_hz > hd->gdhd_vrr_max_hz)
				return (ENOTSUP);
		} else if (hs->gdhs_vrr_min_hz != 0 ||
		    hs->gdhs_vrr_max_hz != 0) {
			return (EINVAL);
		}
		if ((hs->gdhs_flags & GDI_DISPLAY_HEAD_FLAG_HDR) != 0) {
			if ((hd->gdhd_capabilities & GDI_HEAD_CAP_HDR) == 0 ||
			    (cd->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_HDR_STATIC) == 0 ||
			    (st->is_display_provider.gdp_display_flags &
			    GDI_DISPLAY_CAP_HDR_STATIC) == 0 ||
			    hs->gdhs_hdr.gdhm_flags == 0 ||
			    (hs->gdhs_transfer != GDI_TRANSFER_PQ &&
			    hs->gdhs_transfer != GDI_TRANSFER_HLG) ||
			    hs->gdhs_bpc < 10)
				return (ENOTSUP);
			if ((hs->gdhs_hdr.gdhm_flags &
			    ~GDI_DISPLAY_HDR_FLAGS_MASK) != 0 ||
			    (hs->gdhs_hdr.gdhm_eotf &
			    ~GDI_TRANSFER_MASK) != 0 ||
			    (hs->gdhs_hdr.gdhm_colorimetry &
			    ~GDI_COLORIMETRY_MASK) != 0)
				return (EINVAL);
		} else if (hs->gdhs_hdr.gdhm_flags != 0) {
			return (EINVAL);
		}
		if (hs->gdhs_color_space != GDI_COLOR_SPACE_RGB) {
			if ((st->is_display_provider.gdp_display_flags &
			    GDI_DISPLAY_CAP_YCBCR) == 0 ||
			    (hs->gdhs_color_space == GDI_COLOR_SPACE_YCBCR444 &&
			    (cd->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_YCBCR420) == 0 &&
			    (st->is_display_provider.gdp_display_flags &
			    GDI_DISPLAY_CAP_YCBCR) == 0) ||
			    hs->gdhs_color_space == GDI_COLOR_SPACE_YCBCR420)
				return (ENOTSUP);
		}
		if (hs->gdhs_bpc == 10 &&
		    (st->is_display_provider.gdp_display_flags &
		    GDI_DISPLAY_CAP_10BIT) == 0)
			return (ENOTSUP);
		if (hs->gdhs_bpc >= 12 &&
		    (st->is_display_provider.gdp_display_flags &
		    GDI_DISPLAY_CAP_12BIT) == 0)
			return (ENOTSUP);
	}
	for (i = 0; i < state->gds_plane_count; i++) {
		ps = &state->gds_planes[i];
		if (ps->gdsp_plane_id >= st->is_plane_count)
			return (ENOENT);
		head_id = ps->gdsp_head_id;
		hs = NULL;
		for (j = 0; j < state->gds_head_count; j++) {
			if (state->gds_heads[j].gdhs_head_id == head_id) {
				hs = &state->gds_heads[j];
				break;
			}
		}
		if (hs == NULL)
			return (EINVAL);
		hd = &st->is_heads[head_id];
		pd = &st->is_planes[ps->gdsp_plane_id];
		connector = hs->gdhs_connector_id;
		cd = &st->is_connectors[connector];
		mode = &st->is_connector_modes[connector][hs->gdhs_mode_id];
		if ((pd->gdpd_head_mask & (1U << head_id)) == 0)
			return (ENOTSUP);
		if (ps->gdsp_mode_id != hs->gdhs_mode_id)
			return (EINVAL);
		if (ps->gdsp_width == 0 || ps->gdsp_height == 0 ||
		    ps->gdsp_dst_width == 0 || ps->gdsp_dst_height == 0 ||
		    ps->gdsp_alpha > 255U ||
		    (ps->gdsp_flags & ~GDI_DISPLAY_PLANE_FLAGS_MASK) != 0 ||
		    (ps->gdsp_rotation & ~GDI_ROTATION_MASK) != 0)
			return (EINVAL);
		for (j = 0; j < pd->gdpd_format_count; j++) {
			if (pd->gdpd_formats[j] == ps->gdsp_format)
				break;
		}
		if (j == pd->gdpd_format_count ||
		    igfx_display_format_info(ps->gdsp_format, &format,
		    &bpp) != 0)
			return (ENOTSUP);
		if (ps->gdsp_width > pd->gdpd_max_width ||
		    ps->gdsp_height > pd->gdpd_max_height ||
		    ps->gdsp_dst_x > hd->gdhd_max_width ||
		    ps->gdsp_dst_y > hd->gdhd_max_height ||
		    ps->gdsp_dst_width > hd->gdhd_max_width - ps->gdsp_dst_x ||
		    ps->gdsp_dst_height > hd->gdhd_max_height - ps->gdsp_dst_y)
			return (ENOSPC);
		if ((pd->gdpd_flags & GDI_DISPLAY_PLANE_FLAG_PRIMARY) != 0) {
			have_primary = B_TRUE;
			if (ps->gdsp_width != mode->gdmd_width ||
			    ps->gdsp_height != mode->gdmd_height)
				return (ENOSPC);
		}
		if (ps->gdsp_width != ps->gdsp_dst_width ||
		    ps->gdsp_height != ps->gdsp_dst_height) {
			if ((pd->gdpd_capabilities &
			    GDI_PLANE_CAP_SCALING) == 0 ||
			    (hd->gdhd_capabilities &
			    GDI_HEAD_CAP_SCALING) == 0 ||
			    (uint64_t)ps->gdsp_dst_width *
			    pd->gdpd_scale_max_den >
			    (uint64_t)ps->gdsp_width *
			    pd->gdpd_scale_max_num ||
			    (uint64_t)ps->gdsp_width *
			    pd->gdpd_scale_max_den >
			    (uint64_t)ps->gdsp_dst_width *
			    pd->gdpd_scale_max_num ||
			    (uint64_t)ps->gdsp_dst_height *
			    pd->gdpd_scale_max_den >
			    (uint64_t)ps->gdsp_height *
			    pd->gdpd_scale_max_num ||
			    (uint64_t)ps->gdsp_height *
			    pd->gdpd_scale_max_den >
			    (uint64_t)ps->gdsp_dst_height *
			    pd->gdpd_scale_max_num)
				return (ENOSPC);
		}
		if (ps->gdsp_rotation != GDI_ROTATION_NONE) {
			if ((pd->gdpd_capabilities &
			    GDI_PLANE_CAP_ROTATION) == 0 ||
			    (hd->gdhd_capabilities &
			    GDI_HEAD_CAP_ROTATION) == 0 ||
			    (pd->gdpd_rotation_mask &
			    (1U << ps->gdsp_rotation)) == 0)
				return (ENOTSUP);
		}
		if (((ps->gdsp_flags & GDI_DISPLAY_PLANE_FLAG_CURSOR) != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_CURSOR) == 0) ||
		    ((ps->gdsp_flags & GDI_DISPLAY_PLANE_FLAG_OVERLAY) != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_OVERLAY) == 0))
			return (ENOTSUP);
		if ((ps->gdsp_flags &
		    (GDI_DISPLAY_PLANE_FLAG_ALPHA |
		    GDI_DISPLAY_PLANE_FLAG_PREMULT)) != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_ALPHA) == 0)
			return (ENOTSUP);
		if (ps->gdsp_zorder > pd->gdpd_max_zorder ||
		    (ps->gdsp_zorder != 0 &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_ZORDER) == 0))
			return (ENOSPC);
		if (ps->gdsp_color_space != GDI_COLOR_SPACE_RGB &&
		    (st->is_display_provider.gdp_display_flags &
		    GDI_DISPLAY_CAP_YCBCR) == 0)
			return (ENOTSUP);
		if (ps->gdsp_transfer != GDI_TRANSFER_SDR &&
		    (st->is_display_provider.gdp_display_flags &
		    GDI_DISPLAY_CAP_HDR_STATIC) == 0)
			return (ENOTSUP);
		if (ps->gdsp_bpc == 10 &&
		    (st->is_display_provider.gdp_display_flags &
		    GDI_DISPLAY_CAP_10BIT) == 0)
			return (ENOTSUP);
		if (ps->gdsp_bpc >= 12 &&
		    (st->is_display_provider.gdp_display_flags &
		    GDI_DISPLAY_CAP_12BIT) == 0)
			return (ENOTSUP);
		if ((pd->gdpd_flags & GDI_DISPLAY_PLANE_FLAG_CURSOR) != 0) {
			if (ps->gdsp_width != 64U &&
			    ps->gdsp_width != 128U &&
			    ps->gdsp_width != 256U)
				return (ENOSPC);
			if (ps->gdsp_height != ps->gdsp_width ||
			    ps->gdsp_dst_width != ps->gdsp_width ||
			    ps->gdsp_dst_height != ps->gdsp_height ||
			    ps->gdsp_stride != (uint64_t)ps->gdsp_width * 4ULL)
				return (ENOSPC);
		}
		pages = igfx_display_mode_pages(ps->gdsp_width,
		    ps->gdsp_height, bpp, ps->gdsp_stride,
		    ps->gdsp_src_x, ps->gdsp_src_y);
		if (pages == 0 || pages > IGFX_DISPLAY_MAX_PAGES)
			return (ENOSPC);
		if ((pd->gdpd_flags & GDI_DISPLAY_PLANE_FLAG_PRIMARY) != 0 &&
		    pages > st->is_display_surf_pages)
			return (ENOSPC);
		if ((ps->gdsp_offset & (PAGESIZE - 1)) != 0)
			return (EINVAL);
		if (ps->gdsp_bo_kvaddr == NULL ||
		    ((uintptr_t)ps->gdsp_bo_kvaddr & (PAGESIZE - 1)) != 0)
			return (EINVAL);
		map_bytes = (uint64_t)pages * PAGESIZE;
		if (ps->gdsp_offset > ps->gdsp_bo_size ||
		    map_bytes > ps->gdsp_bo_size - ps->gdsp_offset)
			return (ENOSPC);
		if ((ps->gdsp_modifier != 0) &&
		    (pd->gdpd_capabilities & GDI_PLANE_CAP_TILING) == 0)
			return (ENOTSUP);
	}
	if (!have_primary)
		return (ENOTSUP);
	return (0);
}

static int
igfx_display_commit(void *priv, uint64_t commit_id,
    const gdi_display_state_t *state, uint32_t flags, uint64_t delay_ns)
{
	igfx_state_t *st = priv;
	igfx_display_work_t *work;
	uint32_t i;
	uint32_t bpp;
	uint32_t format;
	int error;

	(void) delay_ns;
	if (st == NULL || state == NULL)
		return (EINVAL);
	if (st->is_suspended)
		return (EIO);
	if (st->is_console_lost)
		return (EIO);
	if ((flags & GDI_DISPLAY_COMMIT_FLAG_TEST_MASK) != 0 &&
	    (flags & GDI_DISPLAY_COMMIT_FLAG_TEST_MASK) !=
	    GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL)
		return (ENOTSUP);
	error = igfx_display_validate(st, state);
	if (error != 0)
		return (error);
	if (st->is_display_taskq == NULL)
		return (ENXIO);
	work = kmem_zalloc(sizeof (*work), KM_NOSLEEP);
	if (work == NULL)
		return (ENOMEM);
	work->idw_state = st;
	work->idw_commit_id = commit_id;
	work->idw_flags = flags;
	work->idw_commit_state = *state;
	for (i = 0; i < state->gds_plane_count; i++) {
		const gdi_display_state_plane_t *ps =
		    &state->gds_planes[i];
		if (igfx_display_format_info(ps->gdsp_format, &format,
		    &bpp) != 0) {
			kmem_free(work, sizeof (*work));
			return (ENOTSUP);
		}
		work->idw_plane_pages[i] = igfx_display_mode_pages(
		    ps->gdsp_width, ps->gdsp_height, bpp, ps->gdsp_stride,
		    ps->gdsp_src_x, ps->gdsp_src_y);
	}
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
	if (st->is_scanout_active && st->is_scanout_commit == commit_id) {
		if (igfx_display_disable_locked(st, B_FALSE) == 0)
			(void) igfx_display_power_idle_locked(st);
	}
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
	rc = igfx_display_disable_locked(st, B_FALSE);
	if (rc == 0)
		(void) igfx_display_power_idle_locked(st);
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
	mutex_enter(&st->is_display_lock);
	if (st->is_suspended) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	if (!on) {
		rc = igfx_display_disable_locked(st, B_FALSE);
		if (rc == 0)
			(void) igfx_display_power_idle_locked(st);
	} else {
		rc = igfx_display_power_wake_locked(st);
	}
	mutex_exit(&st->is_display_lock);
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
	if (st->is_suspended) {
		mutex_exit(&st->is_display_lock);
		return (EIO);
	}
	st->is_console_reset_in_progress = B_TRUE;
	rc = igfx_display_disable_locked(st, B_TRUE);
	st->is_console_reset_in_progress = B_FALSE;
	if (rc == 0)
		(void) igfx_display_power_idle_locked(st);
	mutex_exit(&st->is_display_lock);
	if (rc == 0) {
		igfx_event_enqueue(st, GDI_PROVIDER_EVENT_RESET,
		    GDI_PROVIDER_ROLE_DISPLAY, GDI_ROLE_STATE_ONLINE,
		    GDI_ROLE_REASON_NONE, IGFX_ENGINE_NONE,
		    GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
	} else {
		igfx_event_enqueue(st, GDI_PROVIDER_EVENT_RESET,
		    GDI_PROVIDER_ROLE_DISPLAY, GDI_ROLE_STATE_WEDGED,
		    GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED,
		    IGFX_ENGINE_NONE,
		    GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY);
	}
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
	if ((edid_flags & IGFX_EDID_MODE_REDUCED_BLANKING) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_REDUCED_BLANKING;
	if ((edid_flags & IGFX_EDID_MODE_YCBCR444) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_YCBCR444;
	if ((edid_flags & IGFX_EDID_MODE_YCBCR422) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_YCBCR422;
	if ((edid_flags & IGFX_EDID_MODE_YCBCR420) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_YCBCR420;
	if ((edid_flags & IGFX_EDID_MODE_HDR_STATIC) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_HDR_STATIC;
	if ((edid_flags & IGFX_EDID_MODE_HDR_HLG) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_HDR_HLG;
	if ((edid_flags & IGFX_EDID_MODE_VRR) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_VRR;
	if ((edid_flags & IGFX_EDID_MODE_CEA) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_CEA;
	if ((edid_flags & IGFX_EDID_MODE_DISPLAYID) != 0)
		flags |= GDI_DISPLAY_MODE_FLAG_DISPLAYID;
	return (flags);
}

static void
igfx_display_apply_edid_caps(igfx_state_t *st, uint32_t connector_id,
    const igfx_edid_info_t *info)
{
	gdi_display_connector_desc_t *conn = &st->is_connectors[connector_id];
	gdi_display_head_desc_t *head = &st->is_heads[connector_id];
	const igfx_edid_caps_t *c = &info->iei_caps;

	if (c->iec_ycbcr444 != 0 || c->iec_ycbcr422 != 0)
		conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_YCBCR420;
	if (c->iec_hdr_static != 0)
		conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_HDR_STATIC;
	if (c->iec_scdc != 0)
		conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_SCDC;
	if (c->iec_hdmi20 != 0)
		conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_HDMI20;
	if (c->iec_vrr != 0) {
		conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_VRR;
		conn->gdcd_vrr_min_hz = c->iec_vrr_min_hz != 0 ?
		    c->iec_vrr_min_hz : 48U;
		conn->gdcd_vrr_max_hz = c->iec_vrr_max_hz != 0 ?
		    c->iec_vrr_max_hz : 120U;
	}
	head->gdhd_capabilities |= GDI_HEAD_CAP_MULTI_PLANE |
	    GDI_HEAD_CAP_SCALING | GDI_HEAD_CAP_ROTATION |
	    GDI_HEAD_CAP_COLOR_MGMT;
	if (c->iec_hdr_static != 0)
		head->gdhd_capabilities |= GDI_HEAD_CAP_HDR;
	if (c->iec_vrr != 0) {
		head->gdhd_capabilities |= GDI_HEAD_CAP_VRR;
		head->gdhd_vrr_min_hz = conn->gdcd_vrr_min_hz;
		head->gdhd_vrr_max_hz = conn->gdcd_vrr_max_hz;
	}
}

static void
igfx_display_store_edid_modes(igfx_state_t *st, uint32_t connector_id,
    const uint8_t *edid, uint32_t edid_len)
{
	igfx_edid_info_t info;
	uint32_t i;

	st->is_connector_mode_counts[connector_id] = 0;
	if (igfx_edid_parse(edid, edid_len, &info) != 0)
		return;
	igfx_display_apply_edid_caps(st, connector_id, &info);
	for (i = 0; i < info.iei_mode_count &&
	    i < GDI_DISPLAY_MAX_MODES; i++) {
		const igfx_edid_mode_t *em = &info.iei_modes[i];
		gdi_display_mode_desc_t *dm =
		    &st->is_connector_modes[connector_id]
		    [st->is_connector_mode_counts[connector_id]];

		(void) memset(dm, 0, sizeof (*dm));
		dm->gdmd_id = st->is_connector_mode_counts[connector_id];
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
		dm->gdmd_vic = em->iem_vic;
		dm->gdmd_bpc = em->iem_bpc != 0 ? em->iem_bpc : 8U;
		dm->gdmd_color_space = em->iem_color_space;
		dm->gdmd_colorimetry = em->iem_colorimetry;
		dm->gdmd_vrr_min_hz = em->iem_vrr_min_hz;
		dm->gdmd_vrr_max_hz = em->iem_vrr_max_hz;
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

static void
igfx_display_init_plane_desc(igfx_state_t *st, uint32_t id, uint32_t head_id,
    uint32_t flags, uint32_t caps, const uint32_t *formats,
    uint32_t format_count, uint32_t max_w, uint32_t max_h,
    uint32_t stride_align, uint32_t scale_num, uint32_t scale_den,
    uint32_t rotation_mask, uint32_t max_zorder)
{
	gdi_display_plane_desc_t *plane = &st->is_planes[id];
	uint32_t i;

	(void) memset(plane, 0, sizeof (*plane));
	plane->gdpd_id = id;
	plane->gdpd_head_id = head_id;
	plane->gdpd_head_mask = 1U << head_id;
	plane->gdpd_flags = flags;
	plane->gdpd_capabilities = caps;
	plane->gdpd_format_count = format_count;
	for (i = 0; i < format_count && i < GDI_DISPLAY_MAX_FORMATS; i++)
		plane->gdpd_formats[i] = formats[i];
	plane->gdpd_max_width = max_w;
	plane->gdpd_max_height = max_h;
	plane->gdpd_stride_align = stride_align;
	plane->gdpd_scale_max_num = scale_num;
	plane->gdpd_scale_max_den = scale_den;
	plane->gdpd_rotation_mask = rotation_mask;
	plane->gdpd_max_zorder = max_zorder;
}

static int
igfx_display_setup(igfx_state_t *st, const igfx_vbt_info_t *vbt)
{
	uint32_t i;
	uint32_t count = 0;
	uint32_t skipped = 0;
	uint32_t plane_id;
	static const uint32_t primary_formats[] = {
		GDI_FORMAT_XRGB8888, GDI_FORMAT_ARGB8888,
		GDI_FORMAT_XBGR8888, GDI_FORMAT_XRGB2101010,
		GDI_FORMAT_ARGB2101010, GDI_FORMAT_XBGR2101010,
		GDI_FORMAT_YUV444_8, GDI_FORMAT_YUV422_8
	};
	static const uint32_t cursor_formats[] = {
		GDI_FORMAT_ARGB8888, GDI_FORMAT_XRGB8888
	};
	uint32_t rotation_mask = (1U << GDI_ROTATION_NONE) |
	    (1U << GDI_ROTATION_90) | (1U << GDI_ROTATION_180) |
	    (1U << GDI_ROTATION_270) | (1U << GDI_ROTATION_FLIP_H);

	(void) memset(st->is_connectors, 0, sizeof (st->is_connectors));
	(void) memset(st->is_encoders, 0, sizeof (st->is_encoders));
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
	(void) memset(st->is_active_heads, 0,
	    sizeof (st->is_active_heads));
	(void) memset(st->is_active_planes, 0,
	    sizeof (st->is_active_planes));
	st->is_active_head_count = 0;
	st->is_active_plane_count = 0;
	if (vbt == NULL || !vbt->ivi_found || !vbt->ivi_bdb_found)
		return (-1);
	for (i = 0; i < vbt->ivi_child_count; i++) {
		const igfx_vbt_child_t *child = &vbt->ivi_children[i];
		gdi_display_connector_desc_t *conn;
		gdi_display_encoder_desc_t *enc;
		gdi_display_head_desc_t *head;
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
		conn->gdcd_capabilities = GDI_CONNECTOR_CAP_HOTPLUG;
		if (type == GDI_DISPLAY_CONNECTOR_HDMI)
			conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_AUDIO;
		else if (type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT) {
			conn->gdcd_capabilities |= GDI_CONNECTOR_CAP_AUDIO |
			    GDI_CONNECTOR_CAP_DP;
			conn->gdcd_max_lanes = 4;
			conn->gdcd_max_link_rate_khz = 540000;
		}
		(void) snprintf(conn->gdcd_name, sizeof (conn->gdcd_name),
		    "igfx-%s", igfx_vbt_port_name(child->ivc_dvo_port));
		head = &st->is_heads[count];
		head->gdhd_id = count;
		head->gdhd_connector_id = count;
		head->gdhd_encoder_id = count;
		head->gdhd_capabilities = GDI_HEAD_CAP_MULTI_PLANE |
		    GDI_HEAD_CAP_SCALING | GDI_HEAD_CAP_ROTATION |
		    GDI_HEAD_CAP_COLOR_MGMT;
		head->gdhd_max_width = 4096;
		head->gdhd_max_height = 2160;
		head->gdhd_max_pixel_clock_khz = 600000;
		head->gdhd_max_planes = 3;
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
				    "flags=0x%x vic=%u bpc=%u",
				    conn->gdcd_name, dm->gdmd_id,
				    dm->gdmd_width, dm->gdmd_height,
				    dm->gdmd_refresh_hz,
				    dm->gdmd_pixel_clock_khz,
				    dm->gdmd_htotal, dm->gdmd_vtotal,
				    dm->gdmd_flags, dm->gdmd_vic,
				    dm->gdmd_bpc);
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
		st->is_connector_ddi[count] = ddi >= 0 ? (uint32_t)ddi :
		    0xffU;
		if (ddi >= 0 && type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT)
			igfx_display_dp_probe(st, count, (uint32_t)ddi);
		if (ddi >= 0) {
			ddi_buf = igfx_mmio_read32(st,
			    IGFX_DDI_BUF_CTL(ddi));
			ddi_tp = igfx_mmio_read32(st,
			    IGFX_DP_TP_CTL(ddi));
			cmn_err(CE_NOTE,
			    "igfx: connector %s ddi=%c buf=0x%x tp=0x%x",
			    conn->gdcd_name, 'A' + ddi, ddi_buf, ddi_tp);
		}
		enc = &st->is_encoders[count];
		enc->gdde_id = count;
		enc->gdde_connector_id = count;
		enc->gdde_capabilities = conn->gdcd_capabilities;
		switch (type) {
		case GDI_DISPLAY_CONNECTOR_HDMI:
			enc->gdde_type = GDI_ENCODER_TYPE_HDMI;
			break;
		case GDI_DISPLAY_CONNECTOR_DISPLAYPORT:
			enc->gdde_type = GDI_ENCODER_TYPE_DP;
			break;
		case GDI_DISPLAY_CONNECTOR_VGA:
			enc->gdde_type = GDI_ENCODER_TYPE_VGA;
			break;
		default:
			enc->gdde_type = GDI_ENCODER_TYPE_VIRTUAL;
			break;
		}
		count++;
	}
	/* Primary planes keep connector/head IDs for stable existing users. */
	for (i = 0; i < count; i++) {
		igfx_display_init_plane_desc(st, i, i,
		    GDI_DISPLAY_PLANE_FLAG_PRIMARY,
		    GDI_PLANE_CAP_PRIMARY | GDI_PLANE_CAP_SCALING |
		    GDI_PLANE_CAP_ROTATION | GDI_PLANE_CAP_ALPHA |
		    GDI_PLANE_CAP_ZORDER | GDI_PLANE_CAP_HDR |
		    GDI_PLANE_CAP_COLOR_MGMT,
		    primary_formats,
		    sizeof (primary_formats) / sizeof (primary_formats[0]),
		    4096, 2160, 64, 8, 1, rotation_mask, 1);
	}
	for (i = 0; i < count; i++) {
		plane_id = count + i;
		igfx_display_init_plane_desc(st, plane_id, i,
		    GDI_DISPLAY_PLANE_FLAG_OVERLAY,
		    GDI_PLANE_CAP_OVERLAY | GDI_PLANE_CAP_SCALING |
		    GDI_PLANE_CAP_ROTATION | GDI_PLANE_CAP_ALPHA |
		    GDI_PLANE_CAP_ZORDER | GDI_PLANE_CAP_HDR |
		    GDI_PLANE_CAP_COLOR_MGMT,
		    primary_formats,
		    sizeof (primary_formats) / sizeof (primary_formats[0]),
		    4096, 2160, 64, 8, 1, rotation_mask, 7);
	}
	for (i = 0; i < count; i++) {
		plane_id = 2U * count + i;
		igfx_display_init_plane_desc(st, plane_id, i,
		    GDI_DISPLAY_PLANE_FLAG_CURSOR,
		    GDI_PLANE_CAP_CURSOR | GDI_PLANE_CAP_ALPHA |
		    GDI_PLANE_CAP_ZORDER,
		    cursor_formats,
		    sizeof (cursor_formats) / sizeof (cursor_formats[0]),
		    256, 256, 256, 1, 1,
		    (1U << GDI_ROTATION_NONE) |
		    (1U << GDI_ROTATION_180), 15);
	}
	if (st->is_display_path_ready) {
		cmn_err(CE_NOTE,
		    "igfx: firmware display window ready "
		    "mode=%ux%u stride=0x%x surf=0x%x pages=%u",
		    st->is_display_width, st->is_display_height,
		    st->is_display_stride, st->is_display_surf,
		    st->is_display_surf_pages);
	} else {
		cmn_err(CE_WARN,
		    "igfx: firmware display window unavailable; "
		    "scanout commits disabled");
	}
	if (skipped != 0) {
		cmn_err(CE_WARN,
		    "igfx: display topology truncated: %u VBT connector(s) "
		    "skipped", skipped);
	}
	if (count == 0)
		return (-1);
	st->is_connector_count = count;
	st->is_encoder_count = count;
	st->is_head_count = count;
	st->is_plane_count = 3U * count;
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
	st->is_display_provider.gdp_encoders = st->is_encoders;
	st->is_display_provider.gdp_encoder_count = count;
	st->is_display_provider.gdp_heads = st->is_heads;
	st->is_display_provider.gdp_head_count = count;
	st->is_display_provider.gdp_planes = st->is_planes;
	st->is_display_provider.gdp_plane_count = st->is_plane_count;
	st->is_display_provider.gdp_ops = &st->is_display_ops;
	st->is_display_provider.gdp_priv = st;
	{
		uint32_t flags = GDI_DISPLAY_CAP_HOTPLUG |
		    GDI_DISPLAY_CAP_SCALING | GDI_DISPLAY_CAP_ROTATION |
		    GDI_DISPLAY_CAP_MULTI_PLANE |
		    GDI_DISPLAY_CAP_ALPHA_BLEND | GDI_DISPLAY_CAP_ZORDER |
		    GDI_DISPLAY_CAP_CURSOR | GDI_DISPLAY_CAP_COLOR_MGMT |
		    GDI_DISPLAY_CAP_10BIT |
		    GDI_DISPLAY_CAP_COMPLEX_TOPOLOGY;

		for (i = 0; i < count; i++) {
			const gdi_display_connector_desc_t *c =
			    &st->is_connectors[i];
			const gdi_display_head_desc_t *h = &st->is_heads[i];
			if ((c->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_HDR_STATIC) != 0) {
				flags |= GDI_DISPLAY_CAP_HDR_STATIC;
			}
			if ((c->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_VRR) != 0)
				flags |= GDI_DISPLAY_CAP_VRR;
			if ((c->gdcd_capabilities &
			    GDI_CONNECTOR_CAP_YCBCR420) != 0)
				flags |= GDI_DISPLAY_CAP_YCBCR;
			if ((h->gdhd_capabilities & GDI_HEAD_CAP_HDR) != 0)
				flags |= GDI_DISPLAY_CAP_HDR_STATIC;
		}
		st->is_display_provider.gdp_display_flags = flags;
	}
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
	uint32_t edid_len;
	uint32_t connector;
	uint32_t count;
	uint32_t ddc;
	uint32_t old_status;
	uint32_t new_status;
	int rc;
	boolean_t changed;

	mutex_enter(&st->is_display_lock);
	if (!st->is_display_registered || st->is_suspended) {
		mutex_exit(&st->is_display_lock);
		return;
	}
	count = st->is_connector_count;
	mutex_exit(&st->is_display_lock);
	if (igfx_display_power_get(st) != 0)
		return;
	for (connector = 0; connector < count; connector++) {
		mutex_enter(&st->is_display_lock);
		if (!st->is_display_registered ||
		    connector >= st->is_connector_count) {
			mutex_exit(&st->is_display_lock);
			goto out;
		}
		ddc = st->is_connector_ddc[connector];
		mutex_exit(&st->is_display_lock);

		(void) memset(edid, 0, sizeof (edid));
		edid_len = 0;
		rc = igfx_gmbus_read_edid(st, ddc, edid, &edid_len);
		new_status = (rc == 0 && igfx_edid_valid(edid)) ?
		    GDI_DISPLAY_CONNECTOR_CONNECTED :
		    GDI_DISPLAY_CONNECTOR_DISCONNECTED;

		mutex_enter(&st->is_display_lock);
		if (!st->is_display_registered ||
		    connector >= st->is_connector_count) {
			mutex_exit(&st->is_display_lock);
			goto out;
		}
		old_status = st->is_connectors[connector].gdcd_status;
		changed = old_status != new_status;
		if (!changed && !st->is_hotplug_retry) {
			mutex_exit(&st->is_display_lock);
			continue;
		}
		if (changed) {
			st->is_connectors[connector].gdcd_status =
			    new_status;
			if (new_status == GDI_DISPLAY_CONNECTOR_CONNECTED) {
				igfx_display_store_edid_modes(st, connector,
				    edid, edid_len);
				igfx_display_store_edid_audio(st, connector,
				    edid, edid_len);
				cmn_err(CE_NOTE,
				    "igfx: connector %s hotplug connected "
				    "modes=%u audio=%s sads=%u eld=%u",
				    st->is_connectors[connector].gdcd_name,
				    st->is_connector_mode_counts[connector],
				    (st->is_connector_audio[connector].
				    gdad_flags &
				    GDI_DISPLAY_AUDIO_FLAG_PRESENT) != 0 ?
				    "present" : "absent",
				    st->is_connector_audio[connector].
				    gdad_sad_count,
				    st->is_connector_audio[connector].
				    gdad_eld_size);
			} else {
				st->is_connector_mode_counts[connector] = 0;
				(void) memset(
				    &st->is_connector_audio[connector], 0,
				    sizeof (st->is_connector_audio[connector]));
				cmn_err(CE_NOTE,
				    "igfx: connector %s hotplug disconnected "
				    "reason=%s",
				    st->is_connectors[connector].gdcd_name,
				    rc == 0 ? "invalid" :
				    igfx_gmbus_reason(rc));
			}
		}
		mutex_exit(&st->is_display_lock);
		rc = gdi_display_provider_connector_changed(
		    &st->is_display_provider, connector, new_status);
		mutex_enter(&st->is_display_lock);
		if (st->is_display_registered) {
			st->is_hotplug_retry = (rc != 0);
			if (rc != 0) {
				cmn_err(CE_WARN,
				    "igfx: connector %s hotplug notify failed "
				    "status=%u rc=%d",
				    st->is_connectors[connector].gdcd_name,
				    new_status, rc);
			}
		}
		mutex_exit(&st->is_display_lock);
	}
out:
	igfx_display_power_put(st);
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
		if (st->is_suspended) {
			mutex_exit(&st->is_display_lock);
			continue;
		}
		mutex_exit(&st->is_display_lock);
		igfx_display_hotplug_poll(st);
	}
}

static void
igfx_init_provider(igfx_state_t *st, int instance)
{
	uint32_t e;

	(void) snprintf(st->is_name, sizeof (st->is_name), "igfx%u",
	    instance);
	(void) snprintf(st->is_mem_name, sizeof (st->is_mem_name),
	    "%s-mem", st->is_name);
	(void) snprintf(st->is_display_mem_name,
	    sizeof (st->is_display_mem_name), "%s-display-mem",
	    st->is_name);

	(void) memset(st->is_engines, 0, sizeof (st->is_engines));
	for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
		const igfx_engine_info_t *info =
		    &igfx_engine_info_table[e];

		st->is_engines[e].ged_size = sizeof (gdi_engine_desc_t);
		st->is_engines[e].ged_version = GDI_ENGINE_DESC_VERSION;
		st->is_engines[e].ged_id = info->iei_id;
		st->is_engines[e].ged_capabilities =
		    GDI_ENGINE_CAP_SOFTWARE_SCHED |
		    GDI_ENGINE_CAP_USER_COMMAND;
		st->is_engines[e].ged_priorities = 1;
		st->is_engines[e].ged_max_queue_depth = 16;
		st->is_engines[e].ged_max_active = 1;
		(void) strlcpy(st->is_engines[e].ged_name, info->iei_name,
		    sizeof (st->is_engines[e].ged_name));
	}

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
	    GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT |
	    GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND;
	st->is_accel_provider.gac_engine_count = IGFX_ENGINE_COUNT;
	st->is_accel_provider.gac_engines = st->is_engines;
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
	if ((st->is_scanout_active || st->is_console_dirty) &&
	    igfx_display_disable_locked(st, B_FALSE) != 0) {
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

static int
igfx_display_preflight_restore(igfx_state_t *st)
{
	int rc = 0;

	if (st == NULL)
		return (-1);
	if (st->is_hotplug_taskq != NULL) {
		mutex_enter(&st->is_display_lock);
		st->is_hotplug_stop = B_TRUE;
		cv_signal(&st->is_hotplug_cv);
		mutex_exit(&st->is_display_lock);
		ddi_taskq_wait(st->is_hotplug_taskq);
		ddi_taskq_destroy(st->is_hotplug_taskq);
		st->is_hotplug_taskq = NULL;
	}
	if (st->is_display_taskq != NULL)
		ddi_taskq_wait(st->is_display_taskq);
	mutex_enter(&st->is_display_lock);
	if (st->is_console_state_captured &&
	    (st->is_console_touched || st->is_scanout_active ||
	    st->is_console_dirty || st->is_console_lost)) {
		rc = igfx_display_disable_locked(st, B_FALSE);
		if (rc != 0) {
			cmn_err(CE_WARN,
			    "igfx: detach console restore failed; "
			    "detach refused");
		}
	}
	mutex_exit(&st->is_display_lock);
	if (rc != 0) {
		(void) igfx_hotplug_taskq_start(st);
		return (-1);
	}
	return (0);
}

typedef struct igfx_kstat_desc {
	const char	*ikd_name;
	uchar_t		ikd_type;
} igfx_kstat_desc_t;

static const igfx_kstat_desc_t igfx_kstat_desc[] = {
	{ "engine_faults", KSTAT_DATA_UINT32 },
	{ "resets", KSTAT_DATA_UINT32 },
	{ "wedges", KSTAT_DATA_UINT32 },
	{ "wedged", KSTAT_DATA_UINT32 },
	{ "firmware_degraded", KSTAT_DATA_UINT32 },
	{ "firmware_guc_status", KSTAT_DATA_UINT32 },
	{ "display_restore_count", KSTAT_DATA_UINT32 },
	{ "display_restore_fail_count", KSTAT_DATA_UINT32 },
	{ "display_restore_attempts", KSTAT_DATA_UINT32 },
	{ "console_lost", KSTAT_DATA_UINT32 },
	{ "event_queue_count", KSTAT_DATA_UINT32 },
	{ "event_queue_dropped", KSTAT_DATA_UINT32 },
	{ "event_queue_max", KSTAT_DATA_UINT32 },
	{ "ggtt_pages", KSTAT_DATA_UINT32 },
	{ "jobs", KSTAT_DATA_UINT32 }
};

static int
igfx_kstat_update(kstat_t *ksp, int flag)
{
	kstat_named_t *knp = ksp->ks_data;
	igfx_state_t *st = ksp->ks_private;
	uint32_t jobs = 0;
	igfx_job_t *job;

	if (flag != KSTAT_READ)
		return (EACCES);
	mutex_enter(&st->is_job_lock);
	for (job = list_head(&st->is_jobs); job != NULL;
	    job = list_next(&st->is_jobs, job))
		jobs++;
	knp[0].value.ui32 = st->is_fault_count;
	knp[1].value.ui32 = st->is_reset_count;
	knp[2].value.ui32 = st->is_wedge_count;
	knp[3].value.ui32 = st->is_wedged ? 1U : 0U;
	knp[14].value.ui32 = jobs;
	mutex_exit(&st->is_job_lock);
	knp[4].value.ui32 = st->is_fw_degraded ? 1U : 0U;
	knp[5].value.ui32 = st->is_fw_guc_status;
	knp[6].value.ui32 = st->is_display_restore_count;
	knp[7].value.ui32 = st->is_display_restore_fail_count;
	knp[8].value.ui32 = st->is_console_restore_attempt_count;
	knp[9].value.ui32 = st->is_console_lost ? 1U : 0U;
	mutex_enter(&st->is_event_lock);
	knp[10].value.ui32 = st->is_event_count;
	knp[11].value.ui32 = st->is_event_dropped;
	knp[12].value.ui32 = IGFX_EVENT_QUEUE_MAX;
	mutex_exit(&st->is_event_lock);
	mutex_enter(&st->is_ggtt_lock);
	knp[13].value.ui32 = st->is_ggtt_pages;
	mutex_exit(&st->is_ggtt_lock);
	return (0);
}

static void
igfx_kstat_create(igfx_state_t *st)
{
	kstat_t *ksp;
	uint32_t i;
	kstat_named_t *knp;

	if (st == NULL || st->is_kstat != NULL)
		return;
	ksp = kstat_create("igfx", (int)ddi_get_instance(st->is_dip),
	    "igfx", "gfx", KSTAT_TYPE_NAMED,
	    sizeof (igfx_kstat_desc) / sizeof (igfx_kstat_desc[0]), 0);
	if (ksp == NULL) {
		cmn_err(CE_WARN, "igfx: kstat create failed");
		return;
	}
	ksp->ks_private = st;
	ksp->ks_update = igfx_kstat_update;
	knp = ksp->ks_data;
	for (i = 0; i < sizeof (igfx_kstat_desc) /
	    sizeof (igfx_kstat_desc[0]); i++)
		kstat_named_init(&knp[i], igfx_kstat_desc[i].ikd_name,
		    igfx_kstat_desc[i].ikd_type);
	kstat_install(ksp);
	st->is_kstat = ksp;
}

static void
igfx_kstat_fini(igfx_state_t *st)
{
	kstat_t *ksp;

	if (st == NULL)
		return;
	ksp = st->is_kstat;
	st->is_kstat = NULL;
	if (ksp != NULL)
		kstat_delete(ksp);
}

static void
igfx_cleanup_registration(igfx_state_t *st)
{
	igfx_kstat_fini(st);
	igfx_watchdog_stop(st);
	igfx_display_shutdown(st);
	igfx_event_stop(st);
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
	igfx_power_fini(st);
	igfx_firmware_hw_cleanup(st);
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

static int
igfx_firmware_hw_load(igfx_state_t *st)
{
	const igfx_fw_image_t *guc = &st->is_fw_guc.ifb_image;
	const igfx_fw_image_t *huc = &st->is_fw_huc.ifb_image;
	uint32_t status = 0;
	int attempt;
	int rc;

	rc = igfx_fw_stage_alloc(st, IGFX_FW_LOG_SIZE,
	    &st->is_fw_log_stage);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: firmware log staging failed rc=%d",
		    rc);
		goto fail;
	}
	rc = igfx_fw_stage_alloc(st, IGFX_FW_ADS_SIZE +
	    IGFX_FW_PAGE_ALIGN(guc->ifw_private_data_size),
	    &st->is_fw_ads_stage);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: firmware ADS staging failed rc=%d",
		    rc);
		goto fail;
	}
	igfx_fw_stage_fill_ads(st);
	rc = igfx_fw_stage_alloc(st, IGFX_FW_CT_SIZE, &st->is_fw_ct_stage);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: firmware CT staging failed rc=%d",
		    rc);
		goto fail;
	}
	rc = igfx_fw_stage_load(st, &st->is_fw_huc, &st->is_fw_huc_stage);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: HuC image staging failed rc=%d", rc);
		goto fail;
	}
	rc = igfx_fw_stage_alloc(st, huc->ifw_rsa_size,
	    &st->is_fw_huc_rsa_stage);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: HuC RSA staging failed rc=%d", rc);
		goto fail;
	}
	(void) memcpy(st->is_fw_huc_rsa_stage.ifs_vaddr,
	    st->is_fw_huc.ifb_data + huc->ifw_rsa_offset,
	    huc->ifw_rsa_size);
	(void) ddi_dma_sync(st->is_fw_huc_rsa_stage.ifs_dma.idm_handle,
	    0, 0, DDI_DMA_SYNC_FORDEV);
	rc = igfx_fw_stage_load(st, &st->is_fw_guc, &st->is_fw_guc_stage);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: GuC image staging failed rc=%d", rc);
		goto fail;
	}
	st->is_fw_hw_started = B_TRUE;
	rc = igfx_fw_wopcm_init(st);
	if (rc != 0)
		goto fail;

	for (attempt = 0; attempt < (int)IGFX_FW_GUC_LOAD_RETRIES;
	    attempt++) {
		rc = igfx_guc_reset(st);
		if (rc != 0)
			goto fail;
		rc = igfx_fw_dma_xfer(st, &st->is_fw_huc_stage, 0,
		    IGFX_GUC_DMA_HUC_UKERNEL, huc->ifw_upload_size);
		if (rc != 0)
			goto fail;
		rc = igfx_guc_write_params(st);
		if (rc != 0)
			goto fail;
		rc = igfx_guc_prepare_xfer(st);
		if (rc != 0)
			goto fail;
		rc = igfx_guc_xfer_rsa(st);
		if (rc != 0)
			goto fail;
		rc = igfx_fw_dma_xfer(st, &st->is_fw_guc_stage,
		    IGFX_FW_GUC_DST_OFFSET, IGFX_GUC_DMA_UOS_MOVE,
		    guc->ifw_upload_size);
		if (rc != 0)
			goto fail;
		rc = igfx_guc_wait_ready(st, &status);
		if (rc == 0)
			break;
		cmn_err(CE_WARN,
		    "igfx: GuC load attempt %d failed status=0x%x",
		    attempt + 1, status);
	}
	if (rc != 0)
		goto fail;
	st->is_fw_guc_status = status;
	rc = igfx_guc_ct_enable(st);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: GuC CTB setup failed rc=%d", rc);
		goto fail;
	}
	rc = igfx_huc_auth(st);
	if (rc != 0)
		goto fail;
	st->is_fw_hw_loaded = B_TRUE;
	cmn_err(CE_NOTE,
	    "igfx: firmware load ok guc_status=0x%x huc_status=0x%x",
	    status, igfx_mmio_read32(st, IGFX_HUC_STATUS2));
	return (0);

fail:
	igfx_firmware_hw_cleanup(st);
	return (rc != 0 ? rc : EIO);
}

static int
igfx_firmware_probe(igfx_state_t *st)
{
	const igfx_fw_expected_t *guc = &igfx_fw_expected[0];
	const igfx_fw_expected_t *huc = &igfx_fw_expected[1];
	int rc;

	rc = igfx_fw_load(guc->ife_name, guc->ife_kind, guc->ife_major,
	    guc->ife_minor, guc->ife_patch, &st->is_fw_guc);
	if (rc != 0) {
		cmn_err(CE_WARN,
		    "igfx: firmware %s load failed rc=%d", guc->ife_name,
		    rc);
		return (rc);
	}
	rc = igfx_fw_load(huc->ife_name, huc->ife_kind, huc->ife_major,
	    huc->ife_minor, huc->ife_patch, &st->is_fw_huc);
	if (rc != 0) {
		cmn_err(CE_WARN,
		    "igfx: firmware %s load failed rc=%d", huc->ife_name,
		    rc);
		igfx_fw_unload(&st->is_fw_guc);
		return (rc);
	}
	rc = igfx_fw_wopcm_layout(
	    st->is_fw_guc.ifb_image.ifw_upload_size,
	    st->is_fw_huc.ifb_image.ifw_upload_size, &st->is_fw_wopcm);
	if (rc != 0) {
		cmn_err(CE_WARN,
		    "igfx: firmware WOPCM layout failed rc=%d", rc);
		igfx_fw_unload(&st->is_fw_guc);
		igfx_fw_unload(&st->is_fw_huc);
		return (rc);
	}
	cmn_err(CE_NOTE,
	    "igfx: firmware guc=%s version=%u.%u.%u upload=0x%x "
	    "rsa=0x%x huc=%s version=%u.%u.%u upload=0x%x "
	    "wopcm_base=0x%x wopcm_size=0x%x",
	    guc->ife_name, st->is_fw_guc.ifb_image.ifw_major,
	    st->is_fw_guc.ifb_image.ifw_minor,
	    st->is_fw_guc.ifb_image.ifw_patch,
	    st->is_fw_guc.ifb_image.ifw_upload_size,
	    st->is_fw_guc.ifb_image.ifw_rsa_size,
	    huc->ife_name, st->is_fw_huc.ifb_image.ifw_major,
	    st->is_fw_huc.ifb_image.ifw_minor,
	    st->is_fw_huc.ifb_image.ifw_patch,
	    st->is_fw_huc.ifb_image.ifw_upload_size,
	    st->is_fw_wopcm.ifw_guc_base,
	    st->is_fw_wopcm.ifw_guc_size);
	rc = igfx_firmware_hw_load(st);
	if (rc != 0) {
		cmn_err(CE_WARN,
		    "igfx: firmware hardware load failed rc=%d", rc);
		igfx_fw_unload(&st->is_fw_guc);
		igfx_fw_unload(&st->is_fw_huc);
		return (rc);
	}
	st->is_fw_probe_ok = B_TRUE;
	return (0);
}

static void
igfx_release(igfx_state_t *st)
{
	int i;

	if (st->is_fm_initialized) {
		ddi_fm_fini(st->is_dip);
		st->is_fm_initialized = B_FALSE;
	}
	igfx_fw_unload(&st->is_fw_guc);
	igfx_fw_unload(&st->is_fw_huc);
	igfx_fw_unload(&st->is_fw_dmc);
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

static void
igfx_pm_register(igfx_state_t *st)
{
	static char *comps_display[] = {
		"NAME=Accelerator", "0=Off", "1=On",
		"NAME=Display", "0=Off", "1=On"
	};
	static char *comps_no_display[] = {
		"NAME=Accelerator", "0=Off", "1=On"
	};
	int rc;

	if (!st->is_bringup_power || !st->is_power_probe_ok)
		return;
	if (st->is_display_enabled)
		rc = ddi_prop_update_string_array(DDI_DEV_T_NONE,
		    st->is_dip, "pm-components", comps_display, 6);
	else
		rc = ddi_prop_update_string_array(DDI_DEV_T_NONE,
		    st->is_dip, "pm-components", comps_no_display, 3);
	if (rc != DDI_PROP_SUCCESS) {
		cmn_err(CE_WARN,
		    "igfx: pm-components property failed rc=%d", rc);
		return;
	}
	st->is_display_power_pm = B_TRUE;
	if (pm_raise_power(st->is_dip, 0, 1) != DDI_SUCCESS)
		cmn_err(CE_WARN, "igfx: pm_raise_power accelerator failed");
	if (st->is_display_enabled &&
	    pm_raise_power(st->is_dip, 1, 1) != DDI_SUCCESS)
		cmn_err(CE_WARN, "igfx: pm_raise_power display failed");
	cmn_err(CE_NOTE,
	    "igfx: power management components registered");
}

static int
igfx_hotplug_taskq_start(igfx_state_t *st)
{
	char htqname[32];

	if (!st->is_hotplug_enabled || !st->is_display_registered)
		return (0);
	if (st->is_hotplug_taskq != NULL)
		return (0);
	(void) snprintf(htqname, sizeof (htqname), "igfx%u_hotplug",
	    ddi_get_instance(st->is_dip));
	mutex_enter(&st->is_display_lock);
	st->is_hotplug_stop = B_FALSE;
	st->is_hotplug_retry = B_FALSE;
	mutex_exit(&st->is_display_lock);
	st->is_hotplug_taskq = ddi_taskq_create(st->is_dip, htqname, 1,
	    TASKQ_DEFAULTPRI, 0);
	if (st->is_hotplug_taskq == NULL) {
		cmn_err(CE_WARN, "igfx: cannot create hotplug taskq");
		return (-1);
	}
	if (ddi_taskq_dispatch(st->is_hotplug_taskq,
	    igfx_display_hotplug_worker, st, DDI_NOSLEEP) != DDI_SUCCESS) {
		cmn_err(CE_WARN, "igfx: cannot start hotplug worker");
		ddi_taskq_destroy(st->is_hotplug_taskq);
		st->is_hotplug_taskq = NULL;
		return (-1);
	}
	return (0);
}

static void
igfx_hotplug_taskq_stop(igfx_state_t *st)
{
	if (st->is_hotplug_taskq == NULL)
		return;
	mutex_enter(&st->is_display_lock);
	st->is_hotplug_stop = B_TRUE;
	cv_signal(&st->is_hotplug_cv);
	mutex_exit(&st->is_display_lock);
	ddi_taskq_wait(st->is_hotplug_taskq);
	ddi_taskq_destroy(st->is_hotplug_taskq);
	st->is_hotplug_taskq = NULL;
}

static int
igfx_suspend(dev_info_t *dip)
{
	igfx_state_t *st;
	igfx_job_t *job;
	int instance = ddi_get_instance(dip);
	int i;
	uint32_t count;
	int rc = 0;

	st = ddi_get_soft_state(igfx_state, instance);
	if (st == NULL)
		return (DDI_FAILURE);
	if (st->is_suspended)
		return (DDI_SUCCESS);

	mutex_enter(&st->is_job_lock);
	st->is_suspended = B_TRUE;
	for (job = list_head(&st->is_jobs); job != NULL;
	    job = list_next(&st->is_jobs, job)) {
		job->ij_canceled = B_TRUE;
		job->ij_suspend_cancel = B_TRUE;
	}
	cv_broadcast(&st->is_job_cv);
	mutex_exit(&st->is_job_lock);

	igfx_hotplug_taskq_stop(st);
	if (st->is_display_taskq != NULL)
		ddi_taskq_wait(st->is_display_taskq);
	if (st->is_taskq != NULL)
		ddi_taskq_wait(st->is_taskq);

	if (st->is_provider_registered) {
		uint32_t e;

		for (e = 0; e < IGFX_ENGINE_COUNT; e++)
			mutex_enter(&st->is_engine_lock[e]);
		mutex_enter(&st->is_gt_lock);
		if (igfx_fw_hold_all(st) != 0) {
			rc = -1;
		} else {
			rc = 0;
			for (e = 0; e < IGFX_ENGINE_COUNT; e++) {
				rc = igfx_engine_stop_gt_locked(st, e,
				    B_TRUE);
				if (rc != 0)
					break;
			}
			igfx_fw_release_all(st);
		}
		mutex_exit(&st->is_gt_lock);
		for (e = IGFX_ENGINE_COUNT; e > 0; e--)
			mutex_exit(&st->is_engine_lock[e - 1]);
		if (rc != 0) {
			cmn_err(CE_WARN,
			    "igfx: suspend engine stop failed");
			goto fail;
		}
	}

	mutex_enter(&st->is_display_lock);
	rc = igfx_display_disable_locked(st, B_FALSE);
	mutex_exit(&st->is_display_lock);
	if (rc != 0) {
		cmn_err(CE_WARN, "igfx: suspend display restore failed");
		goto fail;
	}

	if (st->is_display_registered) {
		mutex_enter(&st->is_display_lock);
		count = st->is_connector_count;
		mutex_exit(&st->is_display_lock);
		for (i = 0; i < (int)count &&
		    i < GDI_DISPLAY_MAX_CONNECTORS; i++) {
			mutex_enter(&st->is_display_lock);
			if (i < (int)st->is_connector_count) {
				st->is_connectors[i].gdcd_status =
				    GDI_DISPLAY_CONNECTOR_UNKNOWN;
				st->is_connector_mode_counts[i] = 0;
				(void) memset(&st->is_connector_audio[i], 0,
				    sizeof (st->is_connector_audio[i]));
			}
			mutex_exit(&st->is_display_lock);
			(void) gdi_display_provider_connector_changed(
			    &st->is_display_provider, (uint32_t)i,
			    GDI_DISPLAY_CONNECTOR_DISCONNECTED);
		}
	}

	if (st->is_provider_registered)
		igfx_irq_teardown(st);
	igfx_power_shutdown_hw(st);
	if (st->is_fw_hw_started || st->is_fw_hw_loaded)
		igfx_firmware_hw_cleanup(st);
	cmn_err(CE_NOTE, "igfx: suspend complete");
	return (DDI_SUCCESS);

fail:
	(void) igfx_hotplug_taskq_start(st);
	mutex_enter(&st->is_job_lock);
	st->is_suspended = B_FALSE;
	mutex_exit(&st->is_job_lock);
	return (DDI_FAILURE);
}

static int
igfx_resume(dev_info_t *dip)
{
	igfx_state_t *st;
	igfx_vbt_info_t vbt;
	int instance = ddi_get_instance(dip);
	int i;
	int vbt_rc;
	uint32_t count;

	st = ddi_get_soft_state(igfx_state, instance);
	if (st == NULL)
		return (DDI_FAILURE);
	if (!st->is_suspended)
		return (DDI_SUCCESS);
	if (igfx_mmio_read32(st, IGFX_FW_SET_GT) == 0xffffffffU) {
		cmn_err(CE_WARN, "igfx: MMIO access returned all ones");
		return (DDI_FAILURE);
	}
	for (i = 0; i < (int)IGFX_FW_DOMAIN_COUNT; i++) {
		if (igfx_fw_get(st, i) != 0) {
			igfx_fw_release_all(st);
			cmn_err(CE_WARN, "igfx: resume forcewake failed");
			return (DDI_FAILURE);
		}
	}
	igfx_fw_release_all(st);

	if (st->is_display_enabled) {
		mutex_enter(&st->is_display_lock);
		st->is_console_touched = B_TRUE;
		st->is_console_dirty = B_TRUE;
		mutex_exit(&st->is_display_lock);
	}

	if (st->is_bringup_firmware && st->is_fw_probe_ok) {
		if (igfx_firmware_hw_load(st) != 0) {
			cmn_err(CE_WARN,
			    "igfx: firmware hardware reload failed");
			st->is_fw_hw_loaded = B_FALSE;
		}
	}

	if (st->is_bringup_power) {
		(void) igfx_power_load_firmware(st);
		(void) igfx_power_init_display(st);
	}

	if (st->is_display_enabled && st->is_display_registered) {
		mutex_enter(&st->is_display_lock);
		vbt_rc = igfx_vbt_probe(dip, st->is_cfg, &vbt);
		if (vbt_rc == 0) {
			(void) igfx_display_setup(st, &vbt);
		} else {
			cmn_err(CE_WARN,
			    "igfx: display topology unavailable after resume");
			st->is_display_path_ready = B_FALSE;
		}
		count = st->is_connector_count;
		mutex_exit(&st->is_display_lock);
		for (i = 0; i < (int)count &&
		    i < GDI_DISPLAY_MAX_CONNECTORS; i++) {
			uint32_t status;

			mutex_enter(&st->is_display_lock);
			if (i < (int)st->is_connector_count)
				status = st->is_connectors[i].gdcd_status;
			else
				status = GDI_DISPLAY_CONNECTOR_DISCONNECTED;
			mutex_exit(&st->is_display_lock);
			if (status != GDI_DISPLAY_CONNECTOR_CONNECTED)
				status = GDI_DISPLAY_CONNECTOR_DISCONNECTED;
			(void) gdi_display_provider_connector_changed(
			    &st->is_display_provider, (uint32_t)i, status);
		}
		(void) igfx_hotplug_taskq_start(st);
	}

	if (st->is_bringup_power)
		igfx_power_enable_rc6(st);

	if (st->is_provider_registered) {
		if (igfx_irq_setup(st) != 0) {
			cmn_err(CE_WARN,
			    "igfx: interrupt setup failed after resume");
			return (DDI_FAILURE);
		}
	}

	mutex_enter(&st->is_job_lock);
	st->is_suspended = B_FALSE;
	mutex_exit(&st->is_job_lock);
	if (st->is_display_power_pm) {
		(void) pm_raise_power(dip, 0, 1);
		if (st->is_display_enabled)
			(void) pm_raise_power(dip, 1, 1);
	}
	cmn_err(CE_NOTE, "igfx: resume complete");
	return (DDI_SUCCESS);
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

	if (cmd == DDI_RESUME || cmd == DDI_PM_RESUME)
		return (igfx_resume(dip));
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
	    "bringup_audio_selftest", 0) != 0 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_firmware", 0) != 0 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_power", 0) != 0)) {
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
	igfx_event_start(st);
	if (st->is_event_taskq == NULL)
		goto fail;
	{
		ddi_iblock_cookie_t ibc;
		int fmcap = DDI_FM_EREPORT_CAPABLE;

		ddi_fm_init(dip, &fmcap, &ibc);
		st->is_fm_capable = fmcap;
		st->is_fm_initialized = B_TRUE;
	}
	st->is_bringup_audio = ddi_prop_get_int(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "bringup_audio", 0) != 0;
	st->is_bringup_fault_inject = ddi_prop_get_int(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "bringup_fault_inject", 0) != 0;
	st->is_bringup_firmware = ddi_prop_get_int(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "bringup_firmware", 0) != 0;
	st->is_bringup_power = ddi_prop_get_int(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "bringup_power", 0) != 0;
	st->is_display_enabled = ddi_prop_get_int(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "bringup_display", 0) != 0;
	st->is_hotplug_enabled = st->is_display_enabled &&
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "bringup_hotplug", 0) != 0;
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

	/*
	 * Capture the firmware/console display state before any display
	 * write, including power-well/DMC initialization, GMBUS/DP probing
	 * and scanout commits.
	 */
	if (st->is_display_enabled) {
		igfx_console_capture(st);
		st->is_console_touched = B_TRUE;
		st->is_console_dirty = B_TRUE;
	}

	if (st->is_bringup_power)
		(void) igfx_power_probe(st);

	if (st->is_bringup_firmware && igfx_firmware_probe(st) != 0)
		goto fail;

	if (st->is_bringup_power) {
		(void) igfx_power_load_firmware(st);
		(void) igfx_power_init_display(st);
	}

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
				    "igfx: display provider registered; "
				    "connectors=%u",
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

	if (st->is_bringup_power)
		igfx_power_enable_rc6(st);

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
		st->is_taskq = ddi_taskq_create(dip, tqname,
		    IGFX_ENGINE_COUNT, TASKQ_DEFAULTPRI, 0);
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
		igfx_watchdog_start(st);
		cmn_err(CE_NOTE,
		    "igfx: accelerator provider registered; restricted "
		    "core BO job execution enabled");
	}

	if (st->is_bringup_power)
		igfx_pm_register(st);

	igfx_kstat_create(st);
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

	if (cmd == DDI_SUSPEND || cmd == DDI_PM_SUSPEND)
		return (igfx_suspend(dip));
	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);

	instance = ddi_get_instance(dip);
	st = ddi_get_soft_state(igfx_state, instance);
	if (st == NULL)
		return (DDI_FAILURE);

	if (igfx_display_preflight_restore(st) != 0)
		return (DDI_FAILURE);

	igfx_cleanup_registration(st);
	igfx_cleanup_jobs(st);
	igfx_release(st);
	ddi_soft_state_free(igfx_state, instance);
	return (DDI_SUCCESS);
}
