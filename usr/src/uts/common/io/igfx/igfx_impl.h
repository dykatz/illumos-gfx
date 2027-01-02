/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Private igfx state layouts shared by the driver and the read-only igfx
 * mdb/kmdb walkers.  This header is not part of the UAPI.
 */

#ifndef _IGFX_IMPL_H
#define	_IGFX_IMPL_H

#include <sys/types.h>
#include <sys/stddef.h>
#include <sys/time.h>
#include <sys/list.h>
#include <sys/kstat.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/ddi_intr.h>
#include <sys/gdi/gdi.h>
#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_display_provider.h>
#include <sys/gdi/gdi_accel_provider.h>
#include <sys/gdi/gdi_memory_provider.h>
#include <sys/gdi/gdi_bo.h>

#include "igfx_reg.h"
#include "igfx_firmware.h"

#define	IGFX_BAR_COUNT		3
#define	IGFX_BAR_GTTMMADR	0
#define	IGFX_FW_MAX_DOMAINS	3
#define	IGFX_HDMI_DIP_FIELDS	8U
#define	IGFX_DISPLAY_MAX_PIPES	3U
#define	IGFX_CONSOLE_MAX_DDI	6U
#define	IGFX_CONSOLE_MAX_PLL	3U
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
	boolean_t	is_accel_role_suspended;
	boolean_t	is_display_role_suspended;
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

#endif /* _IGFX_IMPL_H */
