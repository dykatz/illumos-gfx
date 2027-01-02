/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Read-only mdb/kmdb walkers and dcmds for the igfx provider.  State is read
 * through the igfx soft-state array with mdb_vread(); the module never writes
 * kernel memory.  Stable IDs, states and counters are printed by default;
 * raw kernel addresses are printed only with -v.
 */

#include <sys/mdb_modapi.h>
#include "igfx_impl.h"
#include <sys/ddi_impldefs.h>

#define	IGFX_WALK_LIMIT	1000000U

typedef struct igfx_mdb_wedged {
	uint32_t	imw_instance;
	uint32_t	imw_wedged;
	uint32_t	imw_engine;
	uint32_t	imw_wedge_count;
	uint32_t	imw_fault_count;
	uint32_t	imw_reset_count;
	uint32_t	imw_busy_mask;
	uint32_t	imw_faulted_mask;
	char		imw_reason[64];
} igfx_mdb_wedged_t;

typedef struct igfx_mdb_ggtt_page {
	uint32_t	img_instance;
	uint32_t	img_page;
	uint32_t	img_pages;
	uint32_t	img_reserved_base;
	uint32_t	img_reserved_pages;
} igfx_mdb_ggtt_page_t;

static int
igfx_soft_read(i_ddi_soft_state *ss)
{
	void *sp;

	if (mdb_readsym(&sp, sizeof (sp), "igfx_state") == -1) {
		mdb_warn("failed to read igfx_state (is igfx loaded?)");
		return (-1);
	}
	if (sp == NULL) {
		mdb_warn("igfx soft state is not initialized");
		return (-1);
	}
	if (mdb_vread(ss, sizeof (*ss), (uintptr_t)sp) == -1) {
		mdb_warn("failed to read igfx soft state at %p", sp);
		return (-1);
	}
	return (0);
}

static int
igfx_instances(uint_t *n)
{
	i_ddi_soft_state ss;

	if (igfx_soft_read(&ss) != 0)
		return (-1);
	*n = (uint_t)ss.n_items;
	return (0);
}

static int
igfx_state_try(uint_t instance, igfx_state_t *st, uintptr_t *staddr)
{
	i_ddi_soft_state ss;
	void *p;

	if (igfx_soft_read(&ss) != 0)
		return (-1);
	if (ss.array == NULL || instance >= ss.n_items)
		return (0);
	if (mdb_vread(&p, sizeof (p), (uintptr_t)ss.array +
	    instance * sizeof (void *)) == -1) {
		mdb_warn("failed to read igfx soft state slot %u", instance);
		return (-1);
	}
	if (p == NULL)
		return (0);
	if (mdb_vread(st, sizeof (*st), (uintptr_t)p) == -1) {
		mdb_warn("failed to read igfx state at %p", p);
		return (-1);
	}
	if (staddr != NULL)
		*staddr = (uintptr_t)p;
	return (1);
}

static int
igfx_find_state(uint_t start, uint_t *instance, igfx_state_t *st,
    uintptr_t *staddr)
{
	uint_t n, i;
	int rv;

	if (igfx_instances(&n) != 0)
		return (-1);
	for (i = start; i < n; i++) {
		rv = igfx_state_try(i, st, staddr);
		if (rv < 0)
			return (-1);
		if (rv > 0) {
			*instance = i;
			return (1);
		}
	}
	return (0);
}

static int
igfx_state_by_addr(uintptr_t addr, uint_t *instance, igfx_state_t *st)
{
	uint_t n, i;
	uintptr_t sa;

	if (igfx_instances(&n) != 0)
		return (-1);
	for (i = 0; i < n; i++) {
		if (igfx_state_try(i, st, &sa) < 0)
			return (-1);
		if (sa == addr) {
			*instance = i;
			return (0);
		}
	}
	if (mdb_vread(st, sizeof (*st), addr) == -1) {
		mdb_warn("failed to read igfx state at %p", (void *)addr);
		return (-1);
	}
	*instance = 0;
	return (0);
}

static int
igfx_state_opts(int argc, const mdb_arg_t *argv, uint_t *verbose)
{
	*verbose = FALSE;
	if (mdb_getopts(argc, argv, 'v', MDB_OPT_SETBITS, TRUE, verbose,
	    NULL) != argc)
		return (FALSE);
	return (TRUE);
}

static int
igfx_foreach_state(uintptr_t addr, uint_t flags, int argc,
    const mdb_arg_t *argv,
    int (*fn)(uint_t, uintptr_t, const igfx_state_t *, uint_t))
{
	uint_t verbose, n, i;
	igfx_state_t st;
	uintptr_t staddr;

	if (!igfx_state_opts(argc, argv, &verbose))
		return (DCMD_USAGE);
	if (flags & DCMD_ADDRSPEC) {
		uint_t instance;

		if (igfx_state_by_addr(addr, &instance, &st) != 0)
			return (DCMD_ERR);
		return (fn(instance, addr, &st, verbose));
	}
	if (igfx_instances(&n) != 0)
		return (DCMD_ERR);
	for (i = 0; i < n; i++) {
		int rv = igfx_state_try(i, &st, &staddr);

		if (rv < 0)
			return (DCMD_ERR);
		if (rv == 0)
			continue;
		rv = fn(i, staddr, &st, verbose);
		if (rv != DCMD_OK)
			return (rv);
	}
	return (DCMD_OK);
}

static uint32_t
igfx_list_count(const list_t *list, size_t link_off, size_t obj_size,
    uintptr_t head)
{
	uintptr_t next = (uintptr_t)list->list_head.list_next;
	uint32_t count = 0;

	while (next != 0 && next != head && count <= IGFX_WALK_LIMIT) {
		char *buf = mdb_alloc(obj_size, UM_SLEEP);
		list_node_t *node;

		if (buf == NULL)
			break;
		if (mdb_vread(buf, obj_size, next - link_off) == -1) {
			mdb_free(buf, obj_size);
			break;
		}
		node = (list_node_t *)(buf + link_off);
		next = (uintptr_t)node->list_next;
		mdb_free(buf, obj_size);
		count++;
	}
	return (count);
}

static uint32_t
igfx_job_count(const igfx_state_t *st, uintptr_t staddr)
{
	uintptr_t head = staddr + offsetof(igfx_state_t, is_jobs) +
	    offsetof(list_t, list_head);

	return (igfx_list_count(&st->is_jobs, offsetof(igfx_job_t, ij_link),
	    sizeof (igfx_job_t), head));
}

static uint32_t
igfx_vm_count(const igfx_state_t *st, uintptr_t staddr)
{
	uintptr_t head = staddr + offsetof(igfx_state_t, is_vms) +
	    offsetof(list_t, list_head);

	return (igfx_list_count(&st->is_vms, offsetof(igfx_vm_t, iv_link),
	    sizeof (igfx_vm_t), head));
}

static uint32_t
igfx_ggtt_used_count(const igfx_state_t *st)
{
	uint32_t pages = st->is_ggtt_pages;
	uint32_t bytes = (pages + 7U) / 8U;
	uint8_t *used;
	uint32_t i, count = 0;

	if (pages == 0 || st->is_ggtt_used == NULL)
		return (0);
	used = mdb_alloc(bytes, UM_SLEEP);
	if (used == NULL)
		return (0);
	if (mdb_vread(used, bytes, (uintptr_t)st->is_ggtt_used) == -1) {
		mdb_free(used, bytes);
		return (0);
	}
	for (i = 0; i < pages; i++) {
		if ((used[i >> 3] & (1U << (i & 7))) != 0)
			count++;
	}
	mdb_free(used, bytes);
	return (count);
}

static void
igfx_print_stage(const char *name, const igfx_fw_stage_t *s, uint_t verbose)
{
	mdb_printf("firmware stage=%s size=%llu mapped=%u ggtt_mapped=%u "
	    "dma_bound=%u\n", name, (u_longlong_t)s->ifs_size,
	    s->ifs_mapped ? 1U : 0U, s->ifs_ggtt.igm_mapped ? 1U : 0U,
	    s->ifs_dma.idm_bound ? 1U : 0U);
	if (verbose)
		mdb_printf("  alloc=%p alloc_size=%llu vaddr=%p "
		    "dma_handle=%p\n", (void *)s->ifs_alloc,
		    (u_longlong_t)s->ifs_alloc_size, (void *)s->ifs_vaddr,
		    (void *)s->ifs_dma.idm_handle);
}

static int
igfx_summary_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	mdb_printf("igfx instance=%u pci=%04x:%04x name=%s "
	    "bars=0x%x provider=%u display=%u memory=%u "
	    "display_memory=%u\n", instance, st->is_vendor, st->is_device,
	    st->is_name, st->is_bar_mapped,
	    st->is_provider_registered ? 1U : 0U,
	    st->is_display_registered ? 1U : 0U,
	    st->is_memory_registered ? 1U : 0U,
	    st->is_display_memory_registered ? 1U : 0U);
	mdb_printf("igfx health wedged=%u engine=%u reason=%s "
	    "wedge_count=%u fault_count=%u reset_count=%u "
	    "busy_mask=0x%x jobs=%u vms=%u ggtt_pages=%u ggtt_used=%u "
	    "ggtt_ready=%u\n", st->is_wedged ? 1U : 0U,
	    st->is_wedged_engine, st->is_wedged_reason,
	    st->is_wedge_count, st->is_fault_count, st->is_reset_count,
	    st->is_engine_busy_mask, igfx_job_count(st, staddr),
	    igfx_vm_count(st, staddr),
	    st->is_ggtt_pages, igfx_ggtt_used_count(st),
	    st->is_ggtt_ready ? 1U : 0U);
	mdb_printf("igfx display enabled=%u path_ready=%u scanout=%u "
	    "active=%ux%u heads=%u planes=%u console_captured=%u "
	    "console_lost=%u console_dirty=%u restore=%u restore_fail=%u "
	    "restore_attempts=%u\n",
	    st->is_display_enabled ? 1U : 0U,
	    st->is_display_path_ready ? 1U : 0U,
	    st->is_scanout_active ? 1U : 0U, st->is_display_width,
	    st->is_display_height, st->is_active_head_count,
	    st->is_active_plane_count,
	    st->is_console_state_captured ? 1U : 0U,
	    st->is_console_lost ? 1U : 0U,
	    st->is_console_dirty ? 1U : 0U, st->is_display_restore_count,
	    st->is_display_restore_fail_count,
	    st->is_console_restore_attempt_count);
	mdb_printf("igfx firmware probe=%u hw_loaded=%u hw_started=%u "
	    "huc_auth=%u degraded=%u guc_status=0x%x dmc=%u "
	    "events=%u dropped=%u max=%u fm_init=%u fm_capable=%d "
	    "fm_degraded=%u\n", st->is_fw_probe_ok ? 1U : 0U,
	    st->is_fw_hw_loaded ? 1U : 0U, st->is_fw_hw_started ? 1U : 0U,
	    st->is_fw_huc_authenticated ? 1U : 0U,
	    st->is_fw_degraded ? 1U : 0U, st->is_fw_guc_status,
	    st->is_dmc_loaded ? 1U : 0U, st->is_event_count,
	    st->is_event_dropped, IGFX_EVENT_QUEUE_MAX,
	    st->is_fm_initialized ? 1U : 0U, st->is_fm_capable,
	    st->is_fm_service_degraded ? 1U : 0U);
	if (verbose)
		mdb_printf("  state=%p dip=%p bar_base0=%p ggtt_used=%p "
		    "display_orig_ptes=%p\n", (void *)staddr,
		    (void *)st->is_dip,
		    (void *)st->is_bar_base[IGFX_BAR_GTTMMADR],
		    (void *)st->is_ggtt_used,
		    (void *)st->is_display_orig_ptes);
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_summary(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_summary_state));
}

static int
igfx_engines_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	uint32_t i;

	(void) staddr;
	for (i = 0; i < IGFX_ENGINE_COUNT; i++) {
		const gdi_engine_desc_t *e = &st->is_engines[i];

		mdb_printf("igfx engine instance=%u id=%u name=%s "
		    "caps=0x%x priorities=%u depth=%u active=%u "
		    "faulted=%u busy=%u irq_seq=%u\n", instance,
		    e->ged_id, e->ged_name, e->ged_capabilities,
		    e->ged_priorities, e->ged_max_queue_depth,
		    e->ged_max_active,
		    st->is_engine_faulted[i] ? 1U : 0U,
		    (st->is_engine_busy_mask & (1U << i)) != 0 ? 1U : 0U,
		    st->is_irq_seq[i]);
		if (verbose)
			mdb_printf("  engine_desc=%p\n",
			    (void *)&st->is_engines[i]);
	}
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_engines(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_engines_state));
}

static int
igfx_jobs_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	uintptr_t next = (uintptr_t)st->is_jobs.list_head.list_next;
	uintptr_t head = staddr + offsetof(igfx_state_t, is_jobs) +
	    offsetof(list_t, list_head);
	uint32_t seen = 0;

	while (next != 0 && next != head) {
		igfx_job_t job;

		if (mdb_vread(&job, sizeof (job), next -
		    offsetof(igfx_job_t, ij_link)) == -1) {
			mdb_warn("failed to read igfx job");
			return (DCMD_ERR);
		}
		mdb_printf("igfx job instance=%u id=%llu bo_id=%llu "
		    "bo_size=%llu vm_id=%llu vm_mapping=%llu engine=%u "
		    "flags=0x%x stage=%u watchdog_stage=%u "
		    "watchdog_ns=%lld canceled=%u suspend_cancel=%u "
		    "cmd_bo=%llu cmd_exec_len=%u\n", instance,
		    (u_longlong_t)job.ij_job_id,
		    (u_longlong_t)job.ij_bo_id,
		    (u_longlong_t)job.ij_bo_size,
		    (u_longlong_t)job.ij_vm_id,
		    (u_longlong_t)job.ij_vm_mapping_id,
		    job.ij_engine, job.ij_flags, job.ij_stage,
		    job.ij_watchdog_stage,
		    (long long)job.ij_watchdog_ns,
		    job.ij_canceled ? 1U : 0U,
		    job.ij_suspend_cancel ? 1U : 0U,
		    (u_longlong_t)job.ij_cmd_bo_id,
		    job.ij_cmd_exec_len);
		if (verbose)
			mdb_printf("  job_addr=%p state=%p kvaddr=%p "
			    "cmd_kvaddr=%p vm=%p mapping=%p\n",
			    (void *)(next - offsetof(igfx_job_t, ij_link)),
			    (void *)job.ij_state, job.ij_bo_kvaddr,
			    job.ij_cmd_kvaddr, (void *)job.ij_vm,
			    (void *)job.ij_mapping);
		next = (uintptr_t)job.ij_link.list_next;
		if (++seen > IGFX_WALK_LIMIT) {
			mdb_warn("igfx job list exceeds walk limit");
			return (DCMD_ERR);
		}
	}
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_jobs(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_jobs_state));
}

static int
igfx_vms_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	uintptr_t next = (uintptr_t)st->is_vms.list_head.list_next;
	uintptr_t head = staddr + offsetof(igfx_state_t, is_vms) +
	    offsetof(list_t, list_head);
	uint32_t seen = 0;

	while (next != 0 && next != head) {
		igfx_vm_t vm;
		uint32_t mappings;
		uintptr_t vm_addr = next - offsetof(igfx_vm_t, iv_link);
		uintptr_t map_head = vm_addr +
		    offsetof(igfx_vm_t, iv_mappings) +
		    offsetof(list_t, list_head);

		if (mdb_vread(&vm, sizeof (vm), vm_addr) == -1) {
			mdb_warn("failed to read igfx vm");
			return (DCMD_ERR);
		}
		mappings = igfx_list_count(&vm.iv_mappings,
		    offsetof(igfx_vm_mapping_t, ivm_link),
		    sizeof (igfx_vm_mapping_t), map_head);
		mdb_printf("igfx vm instance=%u id=%llu va_size=%llu "
		    "refs=%u active_jobs=%u invalidate=%u mappings=%u "
		    "pd_dma=0x%llx\n", instance,
		    (u_longlong_t)vm.iv_id,
		    (u_longlong_t)vm.iv_va_size, vm.iv_refcount,
		    vm.iv_active_jobs, vm.iv_invalidate ? 1U : 0U,
		    mappings, (u_longlong_t)vm.iv_pd_dma);
		if (verbose)
			mdb_printf("  vm_addr=%p pd=%p\n",
			    (void *)(next - offsetof(igfx_vm_t, iv_link)),
			    (void *)vm.iv_pd.idb_vaddr);
		next = (uintptr_t)vm.iv_link.list_next;
		if (++seen > IGFX_WALK_LIMIT) {
			mdb_warn("igfx vm list exceeds walk limit");
			return (DCMD_ERR);
		}
	}
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_vms(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_vms_state));
}

static int
igfx_ggtt_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	uint32_t reserved_base = 0;
	uint32_t reserved_pages = 0;

	(void) staddr;
	if (st->is_console_state_captured && st->is_display_surf_pages != 0) {
		reserved_base = st->is_display_surf / 4096U;
		reserved_pages = st->is_display_surf_pages;
	}
	mdb_printf("igfx ggtt instance=%u pages=%u used=%u ready=%u "
	    "reserved_base=%u reserved_pages=%u console_captured=%u\n",
	    instance, st->is_ggtt_pages, igfx_ggtt_used_count(st),
	    st->is_ggtt_ready ? 1U : 0U, reserved_base, reserved_pages,
	    st->is_console_state_captured ? 1U : 0U);
	if (verbose)
		mdb_printf("  bitmap=%p\n", (void *)st->is_ggtt_used);
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_ggtt(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_ggtt_state));
}

static int
igfx_display_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	uint32_t i;

	mdb_printf("igfx display instance=%u enabled=%u path_ready=%u "
	    "mode=%ux%u htotal=%u vtotal=%u pipe=%u trans=%u ddi=%u "
	    "pll=%u connector=%d scanout=%u commit=%llu "
	    "heads=%u planes=%u console_lost=%u restore=%u "
	    "restore_fail=%u\n", instance,
	    st->is_display_enabled ? 1U : 0U,
	    st->is_display_path_ready ? 1U : 0U,
	    st->is_display_width, st->is_display_height,
	    st->is_display_htotal, st->is_display_vtotal,
	    st->is_active_pipe, st->is_active_trans, st->is_active_ddi,
	    st->is_active_pll, st->is_active_connector,
	    st->is_scanout_active ? 1U : 0U,
	    (u_longlong_t)st->is_scanout_commit, st->is_active_head_count,
	    st->is_active_plane_count, st->is_console_lost ? 1U : 0U,
	    st->is_display_restore_count,
	    st->is_display_restore_fail_count);
	for (i = 0; i < GDI_DISPLAY_MAX_HEADS; i++) {
		const igfx_active_head_t *h = &st->is_active_heads[i];

		if (!h->iah_active)
			continue;
		mdb_printf("igfx head instance=%u head=%u connector=%u "
		    "pipe=%u trans=%u ddi=%u pll=%u mode=%u "
		    "flags=0x%x %ux%u clock=%u refresh=%u\n",
		    instance, h->iah_head_id, h->iah_connector_id,
		    h->iah_pipe, h->iah_trans, h->iah_ddi, h->iah_pll,
		    h->iah_mode_id, h->iah_flags, h->iah_width,
		    h->iah_height, h->iah_pixel_clock_khz,
		    h->iah_refresh_hz);
	}
	for (i = 0; i < GDI_DISPLAY_MAX_PLANES; i++) {
		const igfx_active_plane_t *p = &st->is_active_planes[i];

		if (!p->iap_active)
			continue;
		mdb_printf("igfx plane instance=%u plane=%u head=%u "
		    "hw_plane=%u pipe=%u format=0x%x flags=0x%x "
		    "%ux%u dst=%ux%u stride=%llu offset=%llu "
		    "pages=%u ggtt_base=%u dynamic=%u\n", instance,
		    p->iap_plane_id, p->iap_head_id, p->iap_hw_plane,
		    p->iap_pipe, p->iap_format, p->iap_flags,
		    p->iap_width, p->iap_height, p->iap_dst_width,
		    p->iap_dst_height, (u_longlong_t)p->iap_stride,
		    (u_longlong_t)p->iap_offset, p->iap_pages,
		    p->iap_ggtt_base,
		    p->iap_dynamic_ggtt ? 1U : 0U);
	}
	if (verbose)
		mdb_printf("  state=%p surf=0x%x stride=0x%x "
		    "orig_ptes=%p\n", (void *)staddr, st->is_display_surf,
		    st->is_display_stride, (void *)st->is_display_orig_ptes);
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_display(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_display_state));
}

static int
igfx_firmware_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	(void) staddr;
	mdb_printf("igfx firmware instance=%u probe=%u dmc_loaded=%u "
	    "hw_loaded=%u hw_started=%u huc_auth=%u degraded=%u "
	    "guc_status=0x%x guc_size=%llu huc_size=%llu dmc_size=%llu "
	    "wopcm=0x%x guc_base=0x%x guc_size=0x%x guc_upload=0x%x "
	    "huc_upload=0x%x\n", instance,
	    st->is_fw_probe_ok ? 1U : 0U,
	    st->is_dmc_loaded ? 1U : 0U,
	    st->is_fw_hw_loaded ? 1U : 0U,
	    st->is_fw_hw_started ? 1U : 0U,
	    st->is_fw_huc_authenticated ? 1U : 0U,
	    st->is_fw_degraded ? 1U : 0U, st->is_fw_guc_status,
	    (u_longlong_t)st->is_fw_guc.ifb_size,
	    (u_longlong_t)st->is_fw_huc.ifb_size,
	    (u_longlong_t)st->is_fw_dmc.ifb_size,
	    st->is_fw_wopcm.ifw_wopcm_size,
	    st->is_fw_wopcm.ifw_guc_base,
	    st->is_fw_wopcm.ifw_guc_size,
	    st->is_fw_wopcm.ifw_guc_upload,
	    st->is_fw_wopcm.ifw_huc_upload);
	igfx_print_stage("guc", &st->is_fw_guc_stage, verbose);
	igfx_print_stage("huc", &st->is_fw_huc_stage, verbose);
	igfx_print_stage("huc-rsa", &st->is_fw_huc_rsa_stage, verbose);
	igfx_print_stage("log", &st->is_fw_log_stage, verbose);
	igfx_print_stage("ads", &st->is_fw_ads_stage, verbose);
	igfx_print_stage("ct", &st->is_fw_ct_stage, verbose);
	if (verbose)
		mdb_printf("  dmc_payload_offset=0x%x guc_data=%p "
		    "huc_data=%p\n", st->is_fw_dmc_image.ifd_payload_offset,
		    (void *)st->is_fw_guc.ifb_data,
		    (void *)st->is_fw_huc.ifb_data);
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_firmware(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_firmware_state));
}

static int
igfx_wedged_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	mdb_printf("igfx wedged instance=%u wedged=%u engine=%u "
	    "reason=%s wedge_count=%u fault_count=%u reset_count=%u "
	    "busy_mask=0x%x\n", instance, st->is_wedged ? 1U : 0U,
	    st->is_wedged_engine, st->is_wedged_reason,
	    st->is_wedge_count, st->is_fault_count, st->is_reset_count,
	    st->is_engine_busy_mask);
	if (verbose)
		mdb_printf("  state=%p wedged_ns=%lld\n", (void *)staddr,
		    (long long)st->is_wedged_ns);
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_wedged(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_wedged_state));
}

static int
igfx_watchdog_state(uint_t instance, uintptr_t staddr, const igfx_state_t *st,
    uint_t verbose)
{
	uintptr_t next = (uintptr_t)st->is_jobs.list_head.list_next;
	uintptr_t head = staddr + offsetof(igfx_state_t, is_jobs) +
	    offsetof(list_t, list_head);
	uint32_t count = 0;

	while (next != 0 && next != head) {
		igfx_job_t job;

		if (mdb_vread(&job, sizeof (job), next -
		    offsetof(igfx_job_t, ij_link)) == -1) {
			mdb_warn("failed to read igfx job");
			return (DCMD_ERR);
		}
		if (job.ij_watchdog_ns != 0 || job.ij_watchdog_stage != 0) {
			count++;
			mdb_printf("igfx watchdog job instance=%u id=%llu "
			    "engine=%u stage=%u watchdog_stage=%u "
			    "watchdog_ns=%lld canceled=%u\n", instance,
			    (u_longlong_t)job.ij_job_id, job.ij_engine,
			    job.ij_stage, job.ij_watchdog_stage,
			    (long long)job.ij_watchdog_ns,
			    job.ij_canceled ? 1U : 0U);
			if (verbose)
				mdb_printf("  job_addr=%p\n",
				    (void *)(next - offsetof(igfx_job_t,
				    ij_link)));
		}
		next = (uintptr_t)job.ij_link.list_next;
	}
	mdb_printf("igfx watchdog instance=%u stop=%u wedged=%u "
	    "watchdog_jobs=%u log_ns=%lld\n", instance,
	    st->is_watchdog_stop ? 1U : 0U,
	    st->is_wedged ? 1U : 0U, count,
	    (long long)st->is_watchdog_log_ns);
	return (DCMD_OK);
}

/* ARGSUSED */
static int
igfx_watchdog(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (igfx_foreach_state(addr, flags, argc, argv,
	    igfx_watchdog_state));
}

/* Generic igfx list walker over jobs, watchdog jobs or VMs. */
typedef struct igfx_list_desc {
	size_t		gld_list_off;
	size_t		gld_link_off;
	size_t		gld_size;
	boolean_t	gld_watchdog_only;
} igfx_list_desc_t;

static const igfx_list_desc_t igfx_job_desc = {
	offsetof(igfx_state_t, is_jobs), offsetof(igfx_job_t, ij_link),
	sizeof (igfx_job_t), B_FALSE
};
static const igfx_list_desc_t igfx_watchdog_desc = {
	offsetof(igfx_state_t, is_jobs), offsetof(igfx_job_t, ij_link),
	sizeof (igfx_job_t), B_TRUE
};
static const igfx_list_desc_t igfx_vm_desc = {
	offsetof(igfx_state_t, is_vms), offsetof(igfx_vm_t, iv_link),
	sizeof (igfx_vm_t), B_FALSE
};

typedef struct igfx_list_walk {
	const igfx_list_desc_t	*ilw_desc;
	uint_t			ilw_instance;
	uint_t			ilw_n_instances;
	igfx_state_t		ilw_st;
	uintptr_t		ilw_staddr;
	uintptr_t		ilw_head;
	uintptr_t		ilw_next;
} igfx_list_walk_t;

static int
igfx_list_walk_next_instance(igfx_list_walk_t *lw, uint_t start)
{
	uint_t n, i;

	if (igfx_instances(&n) != 0)
		return (-1);
	lw->ilw_n_instances = n;
	for (i = start; i < n; i++) {
		igfx_state_t st;
		uintptr_t sa, head;
		const list_t *list;
		int rv = igfx_state_try(i, &st, &sa);

		if (rv < 0)
			return (-1);
		if (rv == 0)
			continue;
		list = (const list_t *)((const char *)&st +
		    lw->ilw_desc->gld_list_off);
		head = sa + lw->ilw_desc->gld_list_off +
		    offsetof(list_t, list_head);
		if (list->list_head.list_next == NULL ||
		    (uintptr_t)list->list_head.list_next == head)
			continue;
		lw->ilw_instance = i;
		lw->ilw_st = st;
		lw->ilw_staddr = sa;
		lw->ilw_head = head;
		lw->ilw_next = (uintptr_t)list->list_head.list_next;
		return (1);
	}
	return (0);
}

static int
igfx_list_walk_init(mdb_walk_state_t *wsp)
{
	const igfx_list_desc_t *desc = wsp->walk_arg;
	igfx_list_walk_t *lw;
	int rv;

	if (desc == NULL)
		return (WALK_ERR);
	lw = mdb_alloc(sizeof (*lw), UM_SLEEP);
	if (lw == NULL)
		return (WALK_ERR);
	lw->ilw_desc = desc;
	rv = igfx_list_walk_next_instance(lw, 0);
	if (rv <= 0) {
		mdb_free(lw, sizeof (*lw));
		if (rv < 0)
			return (WALK_ERR);
		return (WALK_DONE);
	}
	wsp->walk_arg = lw;
	wsp->walk_data = mdb_alloc(desc->gld_size, UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(lw, sizeof (*lw));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = lw->ilw_next - desc->gld_link_off;
	return (WALK_NEXT);
}

static int
igfx_list_walk_step(mdb_walk_state_t *wsp)
{
	igfx_list_walk_t *lw = wsp->walk_arg;
	const igfx_list_desc_t *desc;
	uint32_t seen = 0;

	if (wsp->walk_addr == 0 || lw == NULL)
		return (WALK_DONE);
	desc = lw->ilw_desc;
	while (wsp->walk_addr != 0) {
		list_node_t *node;
		int status;
		boolean_t emit = B_TRUE;

		if (mdb_vread(wsp->walk_data, desc->gld_size,
		    wsp->walk_addr) == -1) {
			mdb_warn("failed to read igfx object at %p",
			    (void *)wsp->walk_addr);
			return (WALK_ERR);
		}
		if (desc->gld_watchdog_only) {
			const igfx_job_t *job = wsp->walk_data;
			if (job->ij_watchdog_ns == 0 &&
			    job->ij_watchdog_stage == 0)
				emit = B_FALSE;
		}
		node = (list_node_t *)((char *)wsp->walk_data +
		    desc->gld_link_off);
		if (emit) {
			status = wsp->walk_callback(wsp->walk_addr,
			    wsp->walk_data, wsp->walk_cbdata);
			if (status != WALK_NEXT)
				return (status);
		}
		if (node->list_next != NULL &&
		    (uintptr_t)node->list_next != lw->ilw_head) {
			wsp->walk_addr = (uintptr_t)node->list_next -
			    desc->gld_link_off;
		} else {
			int rv = igfx_list_walk_next_instance(lw,
			    lw->ilw_instance + 1);
			if (rv < 0)
				return (WALK_ERR);
			if (rv == 0) {
				wsp->walk_addr = 0;
				return (WALK_DONE);
			}
			wsp->walk_addr = lw->ilw_next -
			    desc->gld_link_off;
		}
		if (++seen > IGFX_WALK_LIMIT) {
			mdb_warn("igfx list exceeds walk limit");
			return (WALK_ERR);
		}
	}
	return (WALK_DONE);
}

static void
igfx_list_walk_fini(mdb_walk_state_t *wsp)
{
	igfx_list_walk_t *lw = wsp->walk_arg;

	if (wsp->walk_data != NULL && lw != NULL)
		mdb_free(wsp->walk_data, lw->ilw_desc->gld_size);
	if (lw != NULL)
		mdb_free(lw, sizeof (*lw));
}

typedef struct igfx_engine_walk {
	uint_t		iew_instance;
	uint_t		iew_index;
	igfx_state_t	iew_st;
	uintptr_t	iew_staddr;
} igfx_engine_walk_t;

static int
igfx_engine_walk_init(mdb_walk_state_t *wsp)
{
	igfx_engine_walk_t *ew;
	uint_t inst;
	igfx_state_t st;
	uintptr_t sa;
	int rv;

	rv = igfx_find_state(0, &inst, &st, &sa);
	if (rv <= 0)
		return (rv < 0 ? WALK_ERR : WALK_DONE);
	ew = mdb_alloc(sizeof (*ew), UM_SLEEP);
	if (ew == NULL)
		return (WALK_ERR);
	ew->iew_instance = inst;
	ew->iew_index = 0;
	ew->iew_st = st;
	ew->iew_staddr = sa;
	wsp->walk_arg = ew;
	wsp->walk_data = mdb_alloc(sizeof (gdi_engine_desc_t), UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(ew, sizeof (*ew));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = sa + offsetof(igfx_state_t, is_engines) +
	    ew->iew_index * sizeof (gdi_engine_desc_t);
	return (WALK_NEXT);
}

static int
igfx_engine_walk_step(mdb_walk_state_t *wsp)
{
	igfx_engine_walk_t *ew = wsp->walk_arg;
	int status;

	if (wsp->walk_addr == 0 || ew == NULL)
		return (WALK_DONE);
	if (mdb_vread(wsp->walk_data, sizeof (gdi_engine_desc_t),
	    wsp->walk_addr) == -1) {
		mdb_warn("failed to read igfx engine descriptor");
		return (WALK_ERR);
	}
	status = wsp->walk_callback(wsp->walk_addr, wsp->walk_data,
	    wsp->walk_cbdata);
	if (status != WALK_NEXT)
		return (status);
	ew->iew_index++;
	if (ew->iew_index < IGFX_ENGINE_COUNT) {
		wsp->walk_addr = ew->iew_staddr +
		    offsetof(igfx_state_t, is_engines) +
		    ew->iew_index * sizeof (gdi_engine_desc_t);
		return (WALK_NEXT);
	}
	{
		uint_t inst;
		igfx_state_t st;
		uintptr_t sa;
		int rv = igfx_find_state(ew->iew_instance + 1, &inst, &st,
		    &sa);

		if (rv < 0)
			return (WALK_ERR);
		if (rv == 0) {
			wsp->walk_addr = 0;
			return (WALK_DONE);
		}
		ew->iew_instance = inst;
		ew->iew_index = 0;
		ew->iew_st = st;
		ew->iew_staddr = sa;
		wsp->walk_addr = sa + offsetof(igfx_state_t, is_engines);
		return (WALK_NEXT);
	}
}

static void
igfx_engine_walk_fini(mdb_walk_state_t *wsp)
{
	if (wsp->walk_data != NULL)
		mdb_free(wsp->walk_data, sizeof (gdi_engine_desc_t));
	if (wsp->walk_arg != NULL)
		mdb_free(wsp->walk_arg, sizeof (igfx_engine_walk_t));
}

typedef struct igfx_display_walk {
	uint_t		idw_instance;
	uint_t		idw_index;
	igfx_state_t	idw_st;
	uintptr_t	idw_staddr;
} igfx_display_walk_t;

static int
igfx_display_walk_next(igfx_display_walk_t *dw, uint_t start_inst,
    uint_t start_index)
{
	uint_t n, i;
	uint32_t j;

	if (igfx_instances(&n) != 0)
		return (-1);
	for (i = start_inst; i < n; i++) {
		igfx_state_t st;
		uintptr_t sa;
		int rv = igfx_state_try(i, &st, &sa);

		if (rv < 0)
			return (-1);
		if (rv == 0)
			continue;
		for (j = (i == start_inst) ? start_index : 0;
		    j < GDI_DISPLAY_MAX_HEADS; j++) {
			if (!st.is_active_heads[j].iah_active)
				continue;
			dw->idw_instance = i;
			dw->idw_index = j;
			dw->idw_st = st;
			dw->idw_staddr = sa;
			return (1);
		}
	}
	return (0);
}

static int
igfx_display_walk_init(mdb_walk_state_t *wsp)
{
	igfx_display_walk_t *dw;
	int rv;

	dw = mdb_alloc(sizeof (*dw), UM_SLEEP);
	if (dw == NULL)
		return (WALK_ERR);
	rv = igfx_display_walk_next(dw, 0, 0);
	if (rv <= 0) {
		mdb_free(dw, sizeof (*dw));
		return (rv < 0 ? WALK_ERR : WALK_DONE);
	}
	wsp->walk_arg = dw;
	wsp->walk_data = mdb_alloc(sizeof (igfx_active_head_t), UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(dw, sizeof (*dw));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = dw->idw_staddr +
	    offsetof(igfx_state_t, is_active_heads) +
	    dw->idw_index * sizeof (igfx_active_head_t);
	return (WALK_NEXT);
}

static int
igfx_display_walk_step(mdb_walk_state_t *wsp)
{
	igfx_display_walk_t *dw = wsp->walk_arg;
	int status;

	if (wsp->walk_addr == 0 || dw == NULL)
		return (WALK_DONE);
	if (mdb_vread(wsp->walk_data, sizeof (igfx_active_head_t),
	    wsp->walk_addr) == -1) {
		mdb_warn("failed to read igfx active head");
		return (WALK_ERR);
	}
	status = wsp->walk_callback(wsp->walk_addr, wsp->walk_data,
	    wsp->walk_cbdata);
	if (status != WALK_NEXT)
		return (status);
	{
		int rv = igfx_display_walk_next(dw, dw->idw_instance,
		    dw->idw_index + 1);

		if (rv < 0)
			return (WALK_ERR);
		if (rv == 0) {
			wsp->walk_addr = 0;
			return (WALK_DONE);
		}
		wsp->walk_addr = dw->idw_staddr +
		    offsetof(igfx_state_t, is_active_heads) +
		    dw->idw_index * sizeof (igfx_active_head_t);
		return (WALK_NEXT);
	}
}

static void
igfx_display_walk_fini(mdb_walk_state_t *wsp)
{
	if (wsp->walk_data != NULL)
		mdb_free(wsp->walk_data, sizeof (igfx_active_head_t));
	if (wsp->walk_arg != NULL)
		mdb_free(wsp->walk_arg, sizeof (igfx_display_walk_t));
}

typedef struct igfx_ggtt_walk {
	uint_t			igw_instance;
	uint_t			igw_page;
	uint_t			igw_pages;
	uint_t			igw_reserved_base;
	uint_t			igw_reserved_pages;
	uint8_t			*igw_used;
	igfx_state_t		igw_st;
	uintptr_t		igw_staddr;
	igfx_mdb_ggtt_page_t	igw_entry;
} igfx_ggtt_walk_t;

static int
igfx_ggtt_walk_next_instance(igfx_ggtt_walk_t *gw, uint_t start)
{
	uint_t n, i;

	if (igfx_instances(&n) != 0)
		return (-1);
	for (i = start; i < n; i++) {
		igfx_state_t st;
		uintptr_t sa;
		uint32_t bytes;
		uint8_t *used;
		int rv = igfx_state_try(i, &st, &sa);

		if (rv < 0)
			return (-1);
		if (rv == 0)
			continue;
		if (!st.is_ggtt_ready || st.is_ggtt_pages == 0 ||
		    st.is_ggtt_used == NULL)
			continue;
		bytes = (st.is_ggtt_pages + 7U) / 8U;
		used = mdb_alloc(bytes, UM_SLEEP);
		if (used == NULL)
			return (-1);
		if (mdb_vread(used, bytes, (uintptr_t)st.is_ggtt_used) == -1) {
			mdb_free(used, bytes);
			continue;
		}
		if (gw->igw_used != NULL)
			mdb_free(gw->igw_used,
			    (gw->igw_pages + 7U) / 8U);
		gw->igw_used = used;
		gw->igw_instance = i;
		gw->igw_page = 0;
		gw->igw_pages = st.is_ggtt_pages;
		gw->igw_st = st;
		gw->igw_staddr = sa;
		gw->igw_reserved_base = 0;
		gw->igw_reserved_pages = 0;
		if (st.is_console_state_captured &&
		    st.is_display_surf_pages != 0) {
			gw->igw_reserved_base = st.is_display_surf / 4096U;
			gw->igw_reserved_pages = st.is_display_surf_pages;
		}
		return (1);
	}
	return (0);
}

static int
igfx_ggtt_walk_init(mdb_walk_state_t *wsp)
{
	igfx_ggtt_walk_t *gw;
	int rv;

	gw = mdb_zalloc(sizeof (*gw), UM_SLEEP);
	if (gw == NULL)
		return (WALK_ERR);
	rv = igfx_ggtt_walk_next_instance(gw, 0);
	if (rv <= 0) {
		mdb_free(gw, sizeof (*gw));
		return (rv < 0 ? WALK_ERR : WALK_DONE);
	}
	wsp->walk_arg = gw;
	wsp->walk_data = mdb_alloc(sizeof (igfx_mdb_ggtt_page_t), UM_SLEEP);
	if (wsp->walk_data == NULL) {
		if (gw->igw_used != NULL)
			mdb_free(gw->igw_used, (gw->igw_pages + 7U) / 8U);
		mdb_free(gw, sizeof (*gw));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = 1;
	return (WALK_NEXT);
}

static int
igfx_ggtt_walk_step(mdb_walk_state_t *wsp)
{
	igfx_ggtt_walk_t *gw = wsp->walk_arg;
	int status;

	if (gw == NULL)
		return (WALK_DONE);
	while (gw->igw_page < gw->igw_pages) {
		uint32_t page = gw->igw_page++;
		if ((gw->igw_used[page >> 3] &
		    (1U << (page & 7))) == 0)
			continue;
		gw->igw_entry.img_instance = gw->igw_instance;
		gw->igw_entry.img_page = page;
		gw->igw_entry.img_pages = gw->igw_pages;
		gw->igw_entry.img_reserved_base = gw->igw_reserved_base;
		gw->igw_entry.img_reserved_pages =
		    gw->igw_reserved_pages;
		(void) memcpy(wsp->walk_data, &gw->igw_entry,
		    sizeof (igfx_mdb_ggtt_page_t));
		status = wsp->walk_callback((uintptr_t)page,
		    wsp->walk_data, wsp->walk_cbdata);
		if (status != WALK_NEXT)
			return (status);
	}
	{
		int rv = igfx_ggtt_walk_next_instance(gw,
		    gw->igw_instance + 1);
		if (rv < 0)
			return (WALK_ERR);
		if (rv == 0) {
			wsp->walk_addr = 0;
			return (WALK_DONE);
		}
		wsp->walk_addr = 1;
		return (WALK_NEXT);
	}
}

static void
igfx_ggtt_walk_fini(mdb_walk_state_t *wsp)
{
	igfx_ggtt_walk_t *gw = wsp->walk_arg;

	if (wsp->walk_data != NULL)
		mdb_free(wsp->walk_data, sizeof (igfx_mdb_ggtt_page_t));
	if (gw != NULL) {
		if (gw->igw_used != NULL)
			mdb_free(gw->igw_used, (gw->igw_pages + 7U) / 8U);
		mdb_free(gw, sizeof (*gw));
	}
}

typedef struct igfx_fw_walk {
	uint_t		ifw_instance;
	uint_t		ifw_index;
	igfx_state_t	ifw_st;
	uintptr_t	ifw_staddr;
} igfx_fw_walk_t;

static const char *const igfx_fw_stage_names[] = {
	"guc", "huc", "huc-rsa", "log", "ads", "ct"
};
#define	IGFX_FW_STAGE_COUNT	\
	(sizeof (igfx_fw_stage_names) / sizeof (igfx_fw_stage_names[0]))

static int
igfx_fw_walk_init(mdb_walk_state_t *wsp)
{
	igfx_fw_walk_t *fw;
	uint_t inst;
	igfx_state_t st;
	uintptr_t sa;
	int rv = igfx_find_state(0, &inst, &st, &sa);

	if (rv <= 0)
		return (rv < 0 ? WALK_ERR : WALK_DONE);
	fw = mdb_alloc(sizeof (*fw), UM_SLEEP);
	if (fw == NULL)
		return (WALK_ERR);
	fw->ifw_instance = inst;
	fw->ifw_index = 0;
	fw->ifw_st = st;
	fw->ifw_staddr = sa;
	wsp->walk_arg = fw;
	wsp->walk_data = mdb_alloc(sizeof (igfx_fw_stage_t), UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(fw, sizeof (*fw));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = 1;
	return (WALK_NEXT);
}

static const igfx_fw_stage_t *
igfx_fw_stage_ptr(const igfx_state_t *st, uint_t index)
{
	switch (index) {
	case 0:
		return (&st->is_fw_guc_stage);
	case 1:
		return (&st->is_fw_huc_stage);
	case 2:
		return (&st->is_fw_huc_rsa_stage);
	case 3:
		return (&st->is_fw_log_stage);
	case 4:
		return (&st->is_fw_ads_stage);
	case 5:
		return (&st->is_fw_ct_stage);
	default:
		return (NULL);
	}
}

static int
igfx_fw_walk_step(mdb_walk_state_t *wsp)
{
	igfx_fw_walk_t *fw = wsp->walk_arg;
	const igfx_fw_stage_t *src;
	int status;

	if (fw == NULL || fw->ifw_index >= IGFX_FW_STAGE_COUNT)
		return (WALK_DONE);
	src = igfx_fw_stage_ptr(&fw->ifw_st, fw->ifw_index);
	if (src == NULL)
		return (WALK_ERR);
	(void) memcpy(wsp->walk_data, src, sizeof (*src));
	status = wsp->walk_callback(fw->ifw_index, wsp->walk_data,
	    wsp->walk_cbdata);
	if (status != WALK_NEXT)
		return (status);
	fw->ifw_index++;
	if (fw->ifw_index >= IGFX_FW_STAGE_COUNT) {
		uint_t inst;
		igfx_state_t st;
		uintptr_t sa;
		int rv = igfx_find_state(fw->ifw_instance + 1, &inst,
		    &st, &sa);

		if (rv < 0)
			return (WALK_ERR);
		if (rv == 0) {
			wsp->walk_addr = 0;
			return (WALK_DONE);
		}
		fw->ifw_instance = inst;
		fw->ifw_index = 0;
		fw->ifw_st = st;
		fw->ifw_staddr = sa;
	}
	return (WALK_NEXT);
}

static void
igfx_fw_walk_fini(mdb_walk_state_t *wsp)
{
	if (wsp->walk_data != NULL)
		mdb_free(wsp->walk_data, sizeof (igfx_fw_stage_t));
	if (wsp->walk_arg != NULL)
		mdb_free(wsp->walk_arg, sizeof (igfx_fw_walk_t));
}

typedef struct igfx_wedged_walk {
	uint_t			iww_instance;
	uint_t			iww_index;
	uint_t			iww_count;
	uintptr_t		iww_staddr;
	igfx_mdb_wedged_t	iww_entry;
} igfx_wedged_walk_t;

static int
igfx_wedged_walk_init(mdb_walk_state_t *wsp)
{
	igfx_wedged_walk_t *ww;
	uint_t n;

	if (igfx_instances(&n) != 0)
		return (WALK_ERR);
	if (n == 0)
		return (WALK_DONE);
	ww = mdb_zalloc(sizeof (*ww), UM_SLEEP);
	if (ww == NULL)
		return (WALK_ERR);
	ww->iww_count = n;
	wsp->walk_arg = ww;
	wsp->walk_data = mdb_alloc(sizeof (igfx_mdb_wedged_t), UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(ww, sizeof (*ww));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = 1;
	return (WALK_NEXT);
}

static int
igfx_wedged_walk_step(mdb_walk_state_t *wsp)
{
	igfx_wedged_walk_t *ww = wsp->walk_arg;
	igfx_state_t st;
	uintptr_t sa;
	int rv;

	if (ww == NULL || ww->iww_index >= ww->iww_count)
		return (WALK_DONE);
	rv = igfx_state_try(ww->iww_index, &st, &sa);
	if (rv < 0)
		return (WALK_ERR);
	if (rv == 0) {
		ww->iww_index++;
		return (WALK_NEXT);
	}
	ww->iww_entry.imw_instance = ww->iww_index;
	ww->iww_entry.imw_wedged = st.is_wedged ? 1U : 0U;
	ww->iww_entry.imw_engine = st.is_wedged_engine;
	ww->iww_entry.imw_wedge_count = st.is_wedge_count;
	ww->iww_entry.imw_fault_count = st.is_fault_count;
	ww->iww_entry.imw_reset_count = st.is_reset_count;
	ww->iww_entry.imw_busy_mask = st.is_engine_busy_mask;
	ww->iww_entry.imw_faulted_mask = 0;
	for (uint32_t i = 0; i < IGFX_ENGINE_COUNT; i++) {
		if (st.is_engine_faulted[i])
			ww->iww_entry.imw_faulted_mask |= (1U << i);
	}
	(void) mdb_snprintf(ww->iww_entry.imw_reason,
	    sizeof (ww->iww_entry.imw_reason), "%s", st.is_wedged_reason);
	(void) memcpy(wsp->walk_data, &ww->iww_entry,
	    sizeof (ww->iww_entry));
	ww->iww_staddr = sa;
	rv = wsp->walk_callback(sa, wsp->walk_data, wsp->walk_cbdata);
	if (rv != WALK_NEXT)
		return (rv);
	ww->iww_index++;
	if (ww->iww_index >= ww->iww_count) {
		wsp->walk_addr = 0;
		return (WALK_DONE);
	}
	return (WALK_NEXT);
}

static void
igfx_wedged_walk_fini(mdb_walk_state_t *wsp)
{
	if (wsp->walk_data != NULL)
		mdb_free(wsp->walk_data, sizeof (igfx_mdb_wedged_t));
	if (wsp->walk_arg != NULL)
		mdb_free(wsp->walk_arg, sizeof (igfx_wedged_walk_t));
}

static const mdb_dcmd_t dcmds[] = {
	{ "igfx_summary", "[-v]", "print igfx provider summary",
	    igfx_summary, NULL },
	{ "igfx_engines", "[-v]", "print igfx engine state", igfx_engines,
	    NULL },
	{ "igfx_jobs", "[-v]", "print igfx active jobs", igfx_jobs, NULL },
	{ "igfx_vms", "[-v]", "print igfx GPU virtual machines", igfx_vms,
	    NULL },
	{ "igfx_ggtt", "[-v]", "print igfx GGTT state", igfx_ggtt, NULL },
	{ "igfx_display", "[-v]", "print igfx display and console state",
	    igfx_display, NULL },
	{ "igfx_firmware", "[-v]", "print igfx firmware state",
	    igfx_firmware, NULL },
	{ "igfx_wedged", "[-v]", "print igfx wedged state", igfx_wedged,
	    NULL },
	{ "igfx_watchdog", "[-v]", "print igfx watchdog state",
	    igfx_watchdog, NULL },
	{ NULL }
};

static const mdb_walker_t walkers[] = {
	{ "igfx_engine", "walk igfx engine descriptors",
	    igfx_engine_walk_init, igfx_engine_walk_step,
	    igfx_engine_walk_fini, NULL },
	{ "igfx_job", "walk igfx jobs", igfx_list_walk_init,
	    igfx_list_walk_step, igfx_list_walk_fini,
	    (void *)&igfx_job_desc },
	{ "igfx_watchdog", "walk igfx jobs with watchdog state",
	    igfx_list_walk_init, igfx_list_walk_step, igfx_list_walk_fini,
	    (void *)&igfx_watchdog_desc },
	{ "igfx_vm", "walk igfx GPU virtual machines", igfx_list_walk_init,
	    igfx_list_walk_step, igfx_list_walk_fini,
	    (void *)&igfx_vm_desc },
	{ "igfx_ggtt", "walk used igfx GGTT pages",
	    igfx_ggtt_walk_init, igfx_ggtt_walk_step,
	    igfx_ggtt_walk_fini, NULL },
	{ "igfx_display", "walk active igfx display heads",
	    igfx_display_walk_init, igfx_display_walk_step,
	    igfx_display_walk_fini, NULL },
	{ "igfx_firmware", "walk igfx firmware stages",
	    igfx_fw_walk_init, igfx_fw_walk_step, igfx_fw_walk_fini,
	    NULL },
	{ "igfx_wedged", "walk igfx wedged state summaries",
	    igfx_wedged_walk_init, igfx_wedged_walk_step,
	    igfx_wedged_walk_fini, NULL },
	{ NULL }
};

static const mdb_modinfo_t modinfo = {
	MDB_API_VERSION, dcmds, walkers
};

const mdb_modinfo_t *
_mdb_init(void)
{
	return (&modinfo);
}
