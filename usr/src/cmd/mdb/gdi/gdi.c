/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Read-only mdb/kmdb walkers and dcmds for the gdi core.  All access uses
 * mdb_readsym()/mdb_vread(); the module never writes kernel memory.  Stable
 * IDs, states and counters are printed by default; raw kernel addresses are
 * printed only with -v.
 */

#include <sys/mdb_modapi.h>
#include "gdi_impl.h"

#define	GDI_WALK_LIMIT	1000000U

typedef struct gdi_list_desc {
	const char	*gld_symbol;
	size_t		gld_size;
	size_t		gld_offset;
} gdi_list_desc_t;

static const gdi_list_desc_t gdi_display_provider_desc = {
	"gdi_display_providers", sizeof (gdi_provider_inst_t),
	offsetof(gdi_provider_inst_t, gpi_link)
};
static const gdi_list_desc_t gdi_accel_provider_desc = {
	"gdi_accel_providers", sizeof (gdi_provider_inst_t),
	offsetof(gdi_provider_inst_t, gpi_link)
};
static const gdi_list_desc_t gdi_domain_desc = {
	"gdi_memory_domains", sizeof (gdi_memory_domain_entry_t),
	offsetof(gdi_memory_domain_entry_t, gmde_link)
};
static const gdi_list_desc_t gdi_export_desc = {
	"gdi_export_objects", sizeof (gdi_export_obj_t),
	offsetof(gdi_export_obj_t, geo_link)
};
static const gdi_list_desc_t gdi_bo_desc = {
	"gdi_bos", sizeof (gdi_bo_t), offsetof(gdi_bo_t, gbo_link)
};
static const gdi_list_desc_t gdi_open_desc = {
	"gdi_opens", sizeof (gdi_open_t), offsetof(gdi_open_t, go_link)
};
static const gdi_list_desc_t gdi_sync_desc = {
	"gdi_syncs", sizeof (gdi_sync_t), offsetof(gdi_sync_t, gsy_link)
};
static const gdi_list_desc_t gdi_vm_desc = {
	"gdi_vms", sizeof (gdi_vm_t), offsetof(gdi_vm_t, gvm_link)
};
static const gdi_list_desc_t gdi_job_desc = {
	"gdi_jobs", sizeof (gdi_job_t), offsetof(gdi_job_t, gjb_link)
};
static const gdi_list_desc_t gdi_queue_desc = {
	"gdi_queues", sizeof (gdi_queue_t), offsetof(gdi_queue_t, gqu_link)
};
static const gdi_list_desc_t gdi_display_desc = {
	"gdi_display_commits", sizeof (gdi_display_commit_t),
	offsetof(gdi_display_commit_t, gdc_link)
};
static const gdi_list_desc_t gdi_lease_desc = {
	"gdi_display_leases", sizeof (gdi_display_lease_t),
	offsetof(gdi_display_lease_t, gdl_link)
};
static const gdi_list_desc_t gdi_delegation_desc = {
	"gdi_delegations", sizeof (gdi_accel_delegation_t),
	offsetof(gdi_accel_delegation_t, gdlg_link)
};

static const char *
gdi_role_name(uint32_t role)
{
	switch (role) {
	case GDI_PROVIDER_ROLE_DISPLAY:
		return ("display");
	case GDI_PROVIDER_ROLE_ACCEL:
		return ("accel");
	default:
		return ("none");
	}
}

static const char *
gdi_role_state_name(uint32_t state)
{
	switch (state) {
	case GDI_ROLE_STATE_NONE:
		return ("NONE");
	case GDI_ROLE_STATE_INITIALIZING:
		return ("INITIALIZING");
	case GDI_ROLE_STATE_ONLINE:
		return ("ONLINE");
	case GDI_ROLE_STATE_SUSPENDED:
		return ("SUSPENDED");
	case GDI_ROLE_STATE_RESETTING:
		return ("RESETTING");
	case GDI_ROLE_STATE_WEDGED:
		return ("WEDGED");
	case GDI_ROLE_STATE_WITHDRAWN:
		return ("WITHDRAWN");
	case GDI_ROLE_STATE_RESUMING:
		return ("RESUMING");
	case GDI_ROLE_STATE_DEAD:
		return ("DEAD");
	default:
		return ("?");
	}
}

static const char *
gdi_job_state_name(uint32_t state)
{
	switch (state) {
	case GDI_JOB_STATE_PENDING:
		return ("PENDING");
	case GDI_JOB_STATE_ACTIVE:
		return ("ACTIVE");
	case GDI_JOB_STATE_COMPLETED:
		return ("COMPLETED");
	case GDI_JOB_STATE_ERROR:
		return ("ERROR");
	case GDI_JOB_STATE_CANCELED:
		return ("CANCELED");
	default:
		return ("?");
	}
}

static const char *
gdi_sync_kind_name(uint32_t kind)
{
	switch (kind) {
	case GDI_SYNC_KIND_FENCE:
		return ("FENCE");
	case GDI_SYNC_KIND_BINARY:
		return ("BINARY");
	case GDI_SYNC_KIND_TIMELINE:
		return ("TIMELINE");
	default:
		return ("?");
	}
}

static const char *
gdi_display_state_name(uint32_t state)
{
	switch (state) {
	case GDI_DISPLAY_STATE_PENDING:
		return ("PENDING");
	case GDI_DISPLAY_STATE_ACTIVE:
		return ("ACTIVE");
	case GDI_DISPLAY_STATE_COMPLETED:
		return ("COMPLETED");
	case GDI_DISPLAY_STATE_ERROR:
		return ("ERROR");
	default:
		return ("?");
	}
}

static const char *
gdi_lease_state_name(uint32_t state)
{
	switch (state) {
	case GDI_DISPLAY_LEASE_STATE_ACTIVE:
		return ("ACTIVE");
	case GDI_DISPLAY_LEASE_STATE_REVOKED:
		return ("REVOKED");
	default:
		return ("?");
	}
}

static const char *
gdi_delegation_state_name(uint32_t state)
{
	switch (state) {
	case GDI_DELEGATION_STATE_ACTIVE:
		return ("ACTIVE");
	case GDI_DELEGATION_STATE_REVOKED:
		return ("REVOKED");
	default:
		return ("?");
	}
}

static int
gdi_read_list(const char *symbol, list_t *list, uintptr_t *head)
{
	GElf_Sym sym;

	if (mdb_lookup_by_name(symbol, &sym) == -1) {
		mdb_warn("failed to resolve %s (is gdi loaded?)", symbol);
		return (-1);
	}
	if (mdb_vread(list, sizeof (*list), (uintptr_t)sym.st_value) == -1) {
		mdb_warn("failed to read %s (is gdi loaded?)", symbol);
		return (-1);
	}
	if (head != NULL)
		*head = (uintptr_t)sym.st_value + offsetof(list_t, list_head);
	return (0);
}

static void
gdi_provider_label(const gdi_provider_inst_t *p, char *name, size_t namelen,
    const char **role, uint32_t *instance)
{
	gdi_provider_inst_t tmp;

	if (p == NULL) {
		(void) mdb_snprintf(name, namelen, "-");
		*role = "none";
		*instance = 0;
		return;
	}
	if (mdb_vread(&tmp, sizeof (tmp), (uintptr_t)p) == -1) {
		(void) mdb_snprintf(name, namelen, "<unreadable>");
		*role = "?";
		*instance = 0;
		return;
	}
	(void) mdb_snprintf(name, namelen, "%s", tmp.gpi_name);
	*role = gdi_role_name(tmp.gpi_role);
	*instance = tmp.gpi_instance;
}

static uint32_t
gdi_domain_id(const gdi_memory_domain_entry_t *p)
{
	gdi_memory_domain_entry_t tmp;

	if (p == NULL ||
	    mdb_vread(&tmp, sizeof (tmp), (uintptr_t)p) == -1)
		return (0);
	return (tmp.gmde_id);
}

static uint32_t
gdi_bo_id(const gdi_bo_t *p)
{
	gdi_bo_t tmp;

	if (p == NULL || mdb_vread(&tmp, sizeof (tmp), (uintptr_t)p) == -1)
		return (0);
	return (tmp.gbo_id);
}

static uint32_t
gdi_sync_id(const gdi_sync_t *p)
{
	gdi_sync_t tmp;

	if (p == NULL ||
	    mdb_vread(&tmp, sizeof (tmp), (uintptr_t)p) == -1)
		return (0);
	return (tmp.gsy_id);
}

static uint32_t
gdi_vm_id(const gdi_vm_t *p)
{
	gdi_vm_t tmp;

	if (p == NULL || mdb_vread(&tmp, sizeof (tmp), (uintptr_t)p) == -1)
		return (0);
	return (tmp.gvm_id);
}

static uint32_t
gdi_queue_id(const gdi_queue_t *p, uint32_t *engine)
{
	gdi_queue_t tmp;

	if (p == NULL ||
	    mdb_vread(&tmp, sizeof (tmp), (uintptr_t)p) == -1) {
		*engine = 0;
		return (0);
	}
	*engine = tmp.gqu_engine;
	return (tmp.gqu_id);
}

static uint32_t
gdi_open_clone_id(const gdi_open_t *p)
{
	gdi_open_t tmp;

	if (p == NULL || mdb_vread(&tmp, sizeof (tmp), (uintptr_t)p) == -1)
		return (0);
	return (tmp.go_clone_id);
}

static int
gdi_list_foreach(const gdi_list_desc_t *desc,
    int (*print)(uintptr_t, const void *, uint_t), uint_t verbose)
{
	list_t list;
	uintptr_t head, next;
	uint32_t seen = 0;

	if (gdi_read_list(desc->gld_symbol, &list, &head) != 0)
		return (DCMD_ERR);
	next = (uintptr_t)list.list_head.list_next;
	while (next != 0 && next != head) {
		uintptr_t addr = next - desc->gld_offset;
		void *buf = mdb_alloc(desc->gld_size, UM_SLEEP);
		list_node_t *node;
		int rv;

		if (buf == NULL) {
			mdb_warn("failed to allocate walk buffer");
			return (DCMD_ERR);
		}
		if (mdb_vread(buf, desc->gld_size, addr) == -1) {
			mdb_warn("failed to read %s object at %p",
			    desc->gld_symbol, (void *)addr);
			mdb_free(buf, desc->gld_size);
			return (DCMD_ERR);
		}
		rv = print(addr, buf, verbose);
		node = (list_node_t *)((char *)buf + desc->gld_offset);
		next = (uintptr_t)node->list_next;
		mdb_free(buf, desc->gld_size);
		if (rv != DCMD_OK)
			return (rv);
		if (++seen > GDI_WALK_LIMIT) {
			mdb_warn("list %s exceeds walk limit",
			    desc->gld_symbol);
			return (DCMD_ERR);
		}
	}
	return (DCMD_OK);
}

typedef struct gdi_list_walk_state {
	const gdi_list_desc_t	*glws_desc;
	uintptr_t		glws_head;
} gdi_list_walk_state_t;

static int
gdi_list_walk_init(mdb_walk_state_t *wsp)
{
	const gdi_list_desc_t *desc = wsp->walk_arg;
	gdi_list_walk_state_t *ws;
	list_t list;
	uintptr_t head;

	if (desc == NULL)
		return (WALK_ERR);
	if (wsp->walk_addr != 0) {
		head = wsp->walk_addr + offsetof(list_t, list_head);
		if (mdb_vread(&list, sizeof (list), wsp->walk_addr) == -1) {
			mdb_warn("failed to read list at %p",
			    (void *)wsp->walk_addr);
			return (WALK_ERR);
		}
	} else if (gdi_read_list(desc->gld_symbol, &list, &head) != 0) {
		return (WALK_ERR);
	}
	if (list.list_head.list_next == NULL ||
	    (uintptr_t)list.list_head.list_next == head)
		return (WALK_DONE);
	ws = mdb_alloc(sizeof (*ws), UM_SLEEP);
	if (ws == NULL)
		return (WALK_ERR);
	ws->glws_desc = desc;
	ws->glws_head = head;
	wsp->walk_arg = ws;
	wsp->walk_data = mdb_alloc(desc->gld_size, UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(ws, sizeof (*ws));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = (uintptr_t)list.list_head.list_next -
	    desc->gld_offset;
	return (WALK_NEXT);
}

static int
gdi_list_walk_step(mdb_walk_state_t *wsp)
{
	gdi_list_walk_state_t *ws = wsp->walk_arg;
	const gdi_list_desc_t *desc;
	list_node_t *node;
	int status;

	if (wsp->walk_addr == 0 || ws == NULL)
		return (WALK_DONE);
	desc = ws->glws_desc;
	if (mdb_vread(wsp->walk_data, desc->gld_size, wsp->walk_addr) == -1) {
		mdb_warn("failed to read %s object at %p", desc->gld_symbol,
		    (void *)wsp->walk_addr);
		return (WALK_ERR);
	}
	status = wsp->walk_callback(wsp->walk_addr, wsp->walk_data,
	    wsp->walk_cbdata);
	if (status != WALK_NEXT)
		return (status);
	node = (list_node_t *)((char *)wsp->walk_data + desc->gld_offset);
	if (node->list_next == NULL ||
	    (uintptr_t)node->list_next == ws->glws_head) {
		wsp->walk_addr = 0;
		return (WALK_DONE);
	}
	wsp->walk_addr = (uintptr_t)node->list_next - desc->gld_offset;
	return (WALK_NEXT);
}

static void
gdi_list_walk_fini(mdb_walk_state_t *wsp)
{
	gdi_list_walk_state_t *ws = wsp->walk_arg;

	if (wsp->walk_data != NULL && ws != NULL)
		mdb_free(wsp->walk_data, ws->glws_desc->gld_size);
	if (ws != NULL)
		mdb_free(ws, sizeof (*ws));
}

typedef struct gdi_role_walk {
	list_t		grw_display;
	list_t		grw_accel;
	uintptr_t	grw_display_head;
	uintptr_t	grw_accel_head;
	uint32_t	grw_phase;
	uintptr_t	grw_next;
} gdi_role_walk_t;

static int
gdi_role_walk_init(mdb_walk_state_t *wsp)
{
	gdi_role_walk_t *rw;

	rw = mdb_alloc(sizeof (*rw), UM_SLEEP);
	if (rw == NULL)
		return (WALK_ERR);
	if (gdi_read_list("gdi_display_providers", &rw->grw_display,
	    &rw->grw_display_head) != 0 ||
	    gdi_read_list("gdi_accel_providers", &rw->grw_accel,
	    &rw->grw_accel_head) != 0) {
		mdb_free(rw, sizeof (*rw));
		return (WALK_ERR);
	}
	rw->grw_phase = 0;
	rw->grw_next = (uintptr_t)rw->grw_display.list_head.list_next;
	if (rw->grw_next == 0 || rw->grw_next == rw->grw_display_head) {
		rw->grw_phase = 1;
		rw->grw_next = (uintptr_t)rw->grw_accel.list_head.list_next;
	}
	if (rw->grw_next == 0 || rw->grw_next == rw->grw_accel_head) {
		mdb_free(rw, sizeof (*rw));
		return (WALK_DONE);
	}
	wsp->walk_arg = rw;
	wsp->walk_data = mdb_alloc(sizeof (gdi_provider_inst_t), UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(rw, sizeof (*rw));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = rw->grw_next -
	    offsetof(gdi_provider_inst_t, gpi_link);
	return (WALK_NEXT);
}

static int
gdi_role_walk_step(mdb_walk_state_t *wsp)
{
	gdi_role_walk_t *rw = wsp->walk_arg;
	gdi_provider_inst_t *p;
	list_node_t *node;
	int status;

	if (wsp->walk_addr == 0 || rw == NULL)
		return (WALK_DONE);
	if (mdb_vread(wsp->walk_data, sizeof (gdi_provider_inst_t),
	    wsp->walk_addr) == -1) {
		mdb_warn("failed to read gdi provider at %p",
		    (void *)wsp->walk_addr);
		return (WALK_ERR);
	}
	status = wsp->walk_callback(wsp->walk_addr, wsp->walk_data,
	    wsp->walk_cbdata);
	if (status != WALK_NEXT)
		return (status);
	p = (gdi_provider_inst_t *)wsp->walk_data;
	node = &p->gpi_link;
	if (node->list_next != NULL &&
	    (rw->grw_phase == 0 ?
	    (uintptr_t)node->list_next != rw->grw_display_head :
	    (uintptr_t)node->list_next != rw->grw_accel_head)) {
		wsp->walk_addr = (uintptr_t)node->list_next -
		    offsetof(gdi_provider_inst_t, gpi_link);
		return (WALK_NEXT);
	}
	if (rw->grw_phase == 0) {
		rw->grw_phase = 1;
		rw->grw_next = (uintptr_t)rw->grw_accel.list_head.list_next;
		if (rw->grw_next != 0 &&
		    rw->grw_next != rw->grw_accel_head) {
			wsp->walk_addr = rw->grw_next -
			    offsetof(gdi_provider_inst_t, gpi_link);
			return (WALK_NEXT);
		}
	}
	wsp->walk_addr = 0;
	return (WALK_DONE);
}

static void
gdi_role_walk_fini(mdb_walk_state_t *wsp)
{
	if (wsp->walk_data != NULL)
		mdb_free(wsp->walk_data, sizeof (gdi_provider_inst_t));
	if (wsp->walk_arg != NULL)
		mdb_free(wsp->walk_arg, sizeof (gdi_role_walk_t));
}

typedef struct gdi_zone_walk {
	gdi_zone_accounting_t	gzw_entries[GDI_ZONE_ACCOUNTING_MAX];
	uint32_t		gzw_index;
} gdi_zone_walk_t;

static int
gdi_zone_walk_init(mdb_walk_state_t *wsp)
{
	gdi_zone_walk_t *zw;

	zw = mdb_alloc(sizeof (*zw), UM_SLEEP);
	if (zw == NULL)
		return (WALK_ERR);
	if (mdb_readsym(zw->gzw_entries, sizeof (zw->gzw_entries),
	    "gdi_zone_accounting") == -1) {
		mdb_warn("failed to read gdi_zone_accounting (is gdi loaded?)");
		mdb_free(zw, sizeof (*zw));
		return (WALK_ERR);
	}
	zw->gzw_index = 0;
	wsp->walk_arg = zw;
	wsp->walk_data = NULL;
	wsp->walk_addr = 0;
	return (WALK_NEXT);
}

static int
gdi_zone_walk_step(mdb_walk_state_t *wsp)
{
	gdi_zone_walk_t *zw = wsp->walk_arg;
	int status;

	if (zw == NULL)
		return (WALK_DONE);
	while (zw->gzw_index < GDI_ZONE_ACCOUNTING_MAX) {
		uint32_t idx = zw->gzw_index++;
		if (!zw->gzw_entries[idx].gza_used)
			continue;
		wsp->walk_data = &zw->gzw_entries[idx];
		wsp->walk_addr = (uintptr_t)idx;
		status = wsp->walk_callback(wsp->walk_addr, wsp->walk_data,
		    wsp->walk_cbdata);
		return (status);
	}
	return (WALK_DONE);
}

static void
gdi_zone_walk_fini(mdb_walk_state_t *wsp)
{
	if (wsp->walk_arg != NULL)
		mdb_free(wsp->walk_arg, sizeof (gdi_zone_walk_t));
}

static int
gdi_dependency_walk_init(mdb_walk_state_t *wsp)
{
	const gdi_list_desc_t *desc = &gdi_job_desc;
	gdi_list_walk_state_t *ws;
	list_t list;
	uintptr_t head;

	if (gdi_read_list(desc->gld_symbol, &list, &head) != 0)
		return (WALK_ERR);
	if (list.list_head.list_next == NULL ||
	    (uintptr_t)list.list_head.list_next == head)
		return (WALK_DONE);
	ws = mdb_alloc(sizeof (*ws), UM_SLEEP);
	if (ws == NULL)
		return (WALK_ERR);
	ws->glws_desc = desc;
	ws->glws_head = head;
	wsp->walk_arg = ws;
	wsp->walk_data = mdb_alloc(desc->gld_size, UM_SLEEP);
	if (wsp->walk_data == NULL) {
		mdb_free(ws, sizeof (*ws));
		wsp->walk_arg = NULL;
		return (WALK_ERR);
	}
	wsp->walk_addr = (uintptr_t)list.list_head.list_next -
	    desc->gld_offset;
	return (WALK_NEXT);
}

static int
gdi_dependency_walk_step(mdb_walk_state_t *wsp)
{
	gdi_list_walk_state_t *ws = wsp->walk_arg;
	const gdi_list_desc_t *desc;
	gdi_job_t *job;

	if (wsp->walk_addr == 0 || ws == NULL)
		return (WALK_DONE);
	desc = ws->glws_desc;
	while (wsp->walk_addr != 0) {
		list_node_t *node;
		int status;

		if (mdb_vread(wsp->walk_data, desc->gld_size,
		    wsp->walk_addr) == -1) {
			mdb_warn("failed to read gdi job at %p",
			    (void *)wsp->walk_addr);
			return (WALK_ERR);
		}
		job = (gdi_job_t *)wsp->walk_data;
		node = &job->gjb_link;
		if (job->gjb_dep_count > 0) {
			status = wsp->walk_callback(wsp->walk_addr,
			    wsp->walk_data, wsp->walk_cbdata);
			if (status != WALK_NEXT)
				return (status);
		}
		if (node->list_next == NULL ||
		    (uintptr_t)node->list_next == ws->glws_head) {
			wsp->walk_addr = 0;
			return (WALK_DONE);
		}
		wsp->walk_addr = (uintptr_t)node->list_next - desc->gld_offset;
	}
	return (WALK_DONE);
}

static int
gdi_provider_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_provider_inst_t *p = data;

	mdb_printf("provider instance=%u role=%s name=%s node=%s "
	    "state=%s(%u) reason=%u engine=%u gen=%llu "
	    "reset=%llu fault=%llu wedged=%llu recovered=%llu "
	    "quarantined_bytes=%llu opens=%u bos=%u exports=%u "
	    "attachments=%u syncs=%u published=%u withdrawn=%u\n",
	    p->gpi_instance, gdi_role_name(p->gpi_role), p->gpi_name,
	    p->gpi_node_name, gdi_role_state_name(p->gpi_role_state),
	    p->gpi_role_state, p->gpi_role_reason, p->gpi_role_engine,
	    (u_longlong_t)p->gpi_role_generation,
	    (u_longlong_t)p->gpi_role_reset_count,
	    (u_longlong_t)p->gpi_role_fault_count,
	    (u_longlong_t)p->gpi_role_wedged_count,
	    (u_longlong_t)p->gpi_role_recovered_count,
	    (u_longlong_t)p->gpi_role_quarantined_bytes,
	    p->gpi_open_count, p->gpi_bo_count, p->gpi_export_count,
	    p->gpi_attachment_count, p->gpi_sync_count,
	    p->gpi_published ? 1U : 0U, p->gpi_withdrawn ? 1U : 0U);
	if (verbose)
		mdb_printf("  addr=%p desc=%p priv=%p kstat=%p\n",
		    (void *)addr, (void *)p->gpi_desc, p->gpi_priv,
		    (void *)p->gpi_kstat);
	return (DCMD_OK);
}

static int
gdi_opens_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_open_t *op = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(op->go_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("open clone=%u minor=%u provider=%s role=%s "
	    "instance=%u zone=%d refs=%u bo_bytes=%llu flags=0x%x "
	    "closed=%u events=%u dropped=%u\n",
	    op->go_clone_id, (uint32_t)op->go_node_minor, pname, prole,
	    pinst, (int)op->go_zoneid, op->go_refcount,
	    (u_longlong_t)op->go_bo_bytes, op->go_flags,
	    op->go_closed ? 1U : 0U, op->go_event_count,
	    op->go_event_dropped);
	if (verbose)
		mdb_printf("  addr=%p provider=%p seq=%llu\n", (void *)addr,
		    (void *)op->go_provider,
		    (u_longlong_t)op->go_event_seq);
	return (DCMD_OK);
}

static int
gdi_domains_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_memory_domain_entry_t *d = data;

	mdb_printf("domain id=%u name=%s provider=%s owner=%u "
	    "caps=0x%x bytes=%llu bos=%u attachments=%u max_bytes=%llu "
	    "segment_limit=%llu withdrawn=%u\n",
	    d->gmde_id, d->gmde_name, d->gmde_provider, d->gmde_owner,
	    d->gmde_capabilities, (u_longlong_t)d->gmde_bytes,
	    d->gmde_bo_count, d->gmde_attachment_count,
	    (u_longlong_t)d->gmde_max_bytes,
	    (u_longlong_t)d->gmde_segment_limit,
	    d->gmde_withdrawn ? 1U : 0U);
	if (verbose)
		mdb_printf("  addr=%p desc=%p kstat=%p\n", (void *)addr,
		    (void *)d->gmde_desc, (void *)d->gmde_kstat);
	return (DCMD_OK);
}

static int
gdi_bos_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_bo_t *bo = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(bo->gbo_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("bo id=%u size=%llu requested=%llu flags=0x%x "
	    "refs=%u handles=%u exports=%u mappings=%u attachments=%u "
	    "scanout=%u domain=%u provider=%s role=%s client_clone=%u\n",
	    bo->gbo_id, (u_longlong_t)bo->gbo_size,
	    (u_longlong_t)bo->gbo_requested, bo->gbo_flags,
	    bo->gbo_refcount, bo->gbo_handle_count, bo->gbo_export_count,
	    bo->gbo_mapping_count, bo->gbo_attachment_count,
	    bo->gbo_scanout_count, gdi_domain_id(bo->gbo_domain),
	    pname, prole, gdi_open_clone_id(bo->gbo_client));
	if (verbose)
		mdb_printf("  addr=%p provider=%p client=%p domain=%p "
		    "kvaddr=%p cookie=%p\n", (void *)addr,
		    (void *)bo->gbo_provider, (void *)bo->gbo_client,
		    (void *)bo->gbo_domain, bo->gbo_kvaddr,
		    (void *)bo->gbo_cookie);
	return (DCMD_OK);
}

static int
gdi_vms_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_vm_t *vm = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(vm->gvm_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("vm id=%u provider=%s role=%s refs=%u handles=%u "
	    "mappings=%u va_size=%llu bound_bytes=%llu destroyed=%u\n",
	    vm->gvm_id, pname, prole,
	    vm->gvm_refcount, vm->gvm_handle_count, vm->gvm_mapping_count,
	    (u_longlong_t)vm->gvm_va_size,
	    (u_longlong_t)vm->gvm_bound_bytes,
	    vm->gvm_provider_destroyed ? 1U : 0U);
	if (verbose)
		mdb_printf("  addr=%p provider=%p mappings_list=%p\n",
		    (void *)addr, (void *)vm->gvm_provider,
		    (void *)&vm->gvm_mappings);
	return (DCMD_OK);
}

static int
gdi_jobs_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_job_t *job = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst, engine, queue_id;

	gdi_provider_label(job->gjb_provider, pname, sizeof (pname),
	    &prole, &pinst);
	queue_id = gdi_queue_id(job->gjb_queue, &engine);
	mdb_printf("job id=%u seq=%llu state=%s(%u) flags=0x%x refs=%u "
	    "handles=%u provider=%s role=%s queue=%u engine=%u "
	    "fence=%u vm=%u bo=%u cmd_bo=%u deps=%u active=%u "
	    "timer=%u timeout=%u\n",
	    job->gjb_id, (u_longlong_t)job->gjb_seq,
	    gdi_job_state_name(job->gjb_state), job->gjb_state,
	    job->gjb_flags, job->gjb_refcount, job->gjb_handle_count,
	    pname, prole, queue_id, engine, gdi_sync_id(job->gjb_fence),
	    gdi_vm_id(job->gjb_vm), gdi_bo_id(job->gjb_bo),
	    gdi_bo_id(job->gjb_cmd_bo),
	    job->gjb_dep_count, job->gjb_provider_active ? 1U : 0U,
	    job->gjb_timer_pending ? 1U : 0U,
	    job->gjb_timeout_pending ? 1U : 0U);
	if (verbose)
		mdb_printf("  addr=%p provider=%p token=0x%llx "
		    "delay_ns=%llu timeout_ns=%llu\n", (void *)addr,
		    (void *)job->gjb_provider,
		    (u_longlong_t)job->gjb_token,
		    (u_longlong_t)job->gjb_delay_ns,
		    (u_longlong_t)job->gjb_timeout_ns);
	return (DCMD_OK);
}

static int
gdi_dependencies_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_job_t *job = data;
	uint32_t i;

	for (i = 0; i < job->gjb_dep_count && i < GDI_JOB_MAX_DEPS; i++) {
		const gdi_sync_t *dep = job->gjb_deps[i];
		gdi_sync_t dtmp;
		boolean_t ok = B_FALSE;

		if (dep != NULL &&
		    mdb_vread(&dtmp, sizeof (dtmp), (uintptr_t)dep) == 0)
			ok = B_TRUE;
		mdb_printf("dependency job=%u seq=%llu index=%u sync=%u "
		    "point=%llu signaled=%u error=%u\n",
		    job->gjb_id, (u_longlong_t)job->gjb_seq, i,
		    ok ? dtmp.gsy_id : 0U,
		    (u_longlong_t)job->gjb_dep_points[i],
		    ok && dtmp.gsy_signaled ? 1U : 0U,
		    ok && dtmp.gsy_error ? 1U : 0U);
	}
	if (verbose)
		mdb_printf("  job_addr=%p\n", (void *)addr);
	return (DCMD_OK);
}

static int
gdi_queues_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_queue_t *q = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(q->gqu_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("queue id=%u provider=%s role=%s engine=%u "
	    "priority=%u depth=%u refs=%u handles=%u detached=%u "
	    "skips=%llu\n", q->gqu_id, pname, prole,
	    q->gqu_engine, q->gqu_priority, q->gqu_depth, q->gqu_refcount,
	    q->gqu_handle_count, q->gqu_detached ? 1U : 0U,
	    (u_longlong_t)q->gqu_skips);
	if (verbose)
		mdb_printf("  addr=%p provider=%p last_dispatch=%llu\n",
		    (void *)addr, (void *)q->gqu_provider,
		    (u_longlong_t)q->gqu_last_dispatch);
	return (DCMD_OK);
}

static int
gdi_syncs_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_sync_t *s = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(s->gsy_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("sync id=%u kind=%s flags=0x%x refs=%u handles=%u "
	    "exports=%u signaled=%u error=%u last=%llu pending=%llu "
	    "delay_ns=%llu timer=%u provider=%s role=%s\n",
	    s->gsy_id, gdi_sync_kind_name(s->gsy_kind), s->gsy_flags,
	    s->gsy_refcount, s->gsy_handle_count, s->gsy_export_count,
	    s->gsy_signaled ? 1U : 0U, s->gsy_error ? 1U : 0U,
	    (u_longlong_t)s->gsy_last_signaled,
	    (u_longlong_t)s->gsy_pending,
	    (u_longlong_t)s->gsy_delay_ns,
	    s->gsy_timer_pending ? 1U : 0U, pname, prole);
	if (verbose)
		mdb_printf("  addr=%p provider=%p timer_id=%p\n",
		    (void *)addr, (void *)s->gsy_provider,
		    (void *)s->gsy_timer_id);
	return (DCMD_OK);
}

static int
gdi_displays_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_display_commit_t *c = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(c->gdc_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("display commit id=%u state=%s(%u) flags=0x%x "
	    "refs=%u handles=%u provider=%s role=%s planes=%u heads=%u "
	    "deps=%u active=%u owner_gen=%llu delay_ns=%llu\n",
	    c->gdc_id, gdi_display_state_name(c->gdc_state),
	    c->gdc_state, c->gdc_flags, c->gdc_refcount,
	    c->gdc_handle_count, pname, prole,
	    c->gdc_plane_count, c->gdc_head_count, c->gdc_dep_count,
	    c->gdc_provider_active ? 1U : 0U,
	    (u_longlong_t)c->gdc_owner_gen,
	    (u_longlong_t)c->gdc_delay_ns);
	if (verbose)
		mdb_printf("  addr=%p provider=%p completion_fence=%p "
		    "release_fence=%p\n", (void *)addr,
		    (void *)c->gdc_provider,
		    (void *)c->gdc_completion_fence,
		    (void *)c->gdc_release_fence);
	return (DCMD_OK);
}

static int
gdi_leases_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_display_lease_t *l = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(l->gdl_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("lease id=%u state=%s(%u) flags=0x%x refs=%u "
	    "handles=%u exports=%u provider=%s role=%s creator_clone=%u "
	    "generation=%llu\n",
	    l->gdl_id, gdi_lease_state_name(l->gdl_state), l->gdl_state,
	    l->gdl_flags, l->gdl_refcount, l->gdl_handle_count,
	    l->gdl_export_count, pname, prole,
	    gdi_open_clone_id(l->gdl_creator),
	    (u_longlong_t)l->gdl_generation);
	if (verbose)
		mdb_printf("  addr=%p provider=%p creator=%p\n",
		    (void *)addr, (void *)l->gdl_provider,
		    (void *)l->gdl_creator);
	return (DCMD_OK);
}

static int
gdi_delegations_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_accel_delegation_t *d = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(d->gdlg_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("delegation id=%u state=%s(%u) caps=0x%x refs=%u "
	    "handles=%u exports=%u provider=%s role=%s creator_clone=%u "
	    "generation=%llu\n",
	    d->gdlg_id, gdi_delegation_state_name(d->gdlg_state),
	    d->gdlg_state, d->gdlg_caps, d->gdlg_refcount,
	    d->gdlg_handle_count, d->gdlg_export_count, pname, prole,
	    gdi_open_clone_id(d->gdlg_creator),
	    (u_longlong_t)d->gdlg_generation);
	if (verbose)
		mdb_printf("  addr=%p provider=%p creator=%p\n",
		    (void *)addr, (void *)d->gdlg_provider,
		    (void *)d->gdlg_creator);
	return (DCMD_OK);
}

static int
gdi_exports_print(uintptr_t addr, const void *data, uint_t verbose)
{
	const gdi_export_obj_t *e = data;
	char pname[GDI_PROVIDER_NAME_MAX];
	const char *prole;
	uint32_t pinst;

	gdi_provider_label(e->geo_provider, pname, sizeof (pname), &prole,
	    &pinst);
	mdb_printf("export id=%u type=%u rights=0x%x refs=%u zone=%d "
	    "withdrawn=%u provider=%s role=%s\n",
	    e->geo_id, e->geo_type, e->geo_rights, e->geo_refcount,
	    (int)e->geo_zoneid, e->geo_withdrawn ? 1U : 0U, pname, prole);
	if (verbose)
		mdb_printf("  addr=%p vnode=%p provider=%p bo=%p sync=%p "
		    "lease=%p delegation=%p\n", (void *)addr,
		    (void *)e->geo_vnode, (void *)e->geo_provider,
		    (void *)e->geo_bo, (void *)e->geo_sync,
		    (void *)e->geo_lease, (void *)e->geo_delegation);
	return (DCMD_OK);
}

static uint_t
gdi_dcmd_opts(int argc, const mdb_arg_t *argv, uint_t *verbose)
{
	*verbose = FALSE;
	if (mdb_getopts(argc, argv, 'v', MDB_OPT_SETBITS, TRUE, verbose,
	    NULL) != argc)
		return (FALSE);
	return (TRUE);
}

static int
gdi_dcmd_list(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv,
    const gdi_list_desc_t *desc, int (*print)(uintptr_t, const void *, uint_t))
{
	uint_t verbose;

	if (!gdi_dcmd_opts(argc, argv, &verbose))
		return (DCMD_USAGE);
	if (flags & DCMD_ADDRSPEC) {
		void *buf = mdb_alloc(desc->gld_size, UM_SLEEP);
		int rv;

		if (buf == NULL)
			return (DCMD_ERR);
		if (mdb_vread(buf, desc->gld_size, addr) == -1) {
			mdb_warn("failed to read object at %p", (void *)addr);
			mdb_free(buf, desc->gld_size);
			return (DCMD_ERR);
		}
		rv = print(addr, buf, verbose);
		mdb_free(buf, desc->gld_size);
		return (rv);
	}
	return (gdi_list_foreach(desc, print, verbose));
}

/* ARGSUSED */
static int
gdi_providers(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	uint_t verbose;
	int rv;

	if (!gdi_dcmd_opts(argc, argv, &verbose))
		return (DCMD_USAGE);
	if (flags & DCMD_ADDRSPEC) {
		gdi_provider_inst_t p;
		int rv;

		if (mdb_vread(&p, sizeof (p), addr) == -1) {
			mdb_warn("failed to read provider at %p",
			    (void *)addr);
			return (DCMD_ERR);
		}
		rv = gdi_provider_print(addr, &p, verbose);
		return (rv);
	}
	rv = gdi_list_foreach(&gdi_display_provider_desc, gdi_provider_print,
	    verbose);
	if (rv != DCMD_OK)
		return (rv);
	return (gdi_list_foreach(&gdi_accel_provider_desc, gdi_provider_print,
	    verbose));
}

/* ARGSUSED */
static int
gdi_opens(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_open_desc,
	    gdi_opens_print));
}

/* ARGSUSED */
static int
gdi_domains(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_domain_desc,
	    gdi_domains_print));
}

/* ARGSUSED */
static int
gdi_bos(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_bo_desc,
	    gdi_bos_print));
}

/* ARGSUSED */
static int
gdi_vms(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_vm_desc,
	    gdi_vms_print));
}

/* ARGSUSED */
static int
gdi_jobs(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_job_desc,
	    gdi_jobs_print));
}

/* ARGSUSED */
static int
gdi_dependencies(uintptr_t addr, uint_t flags, int argc,
    const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_job_desc,
	    gdi_dependencies_print));
}

/* ARGSUSED */
static int
gdi_queues(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_queue_desc,
	    gdi_queues_print));
}

/* ARGSUSED */
static int
gdi_syncs(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_sync_desc,
	    gdi_syncs_print));
}

/* ARGSUSED */
static int
gdi_displays(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_display_desc,
	    gdi_displays_print));
}

/* ARGSUSED */
static int
gdi_leases(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_lease_desc,
	    gdi_leases_print));
}

/* ARGSUSED */
static int
gdi_delegations(uintptr_t addr, uint_t flags, int argc,
    const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_delegation_desc,
	    gdi_delegations_print));
}

/* ARGSUSED */
static int
gdi_exports(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	return (gdi_dcmd_list(addr, flags, argc, argv, &gdi_export_desc,
	    gdi_exports_print));
}

/* ARGSUSED */
static int
gdi_zones(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	uint_t verbose;
	gdi_zone_accounting_t entries[GDI_ZONE_ACCOUNTING_MAX];
	uint64_t dropped = 0;
	uint32_t i;
	uint32_t used = 0;

	if (!gdi_dcmd_opts(argc, argv, &verbose))
		return (DCMD_USAGE);
	if (mdb_readsym(entries, sizeof (entries),
	    "gdi_zone_accounting") == -1) {
		mdb_warn("failed to read gdi_zone_accounting "
		    "(is gdi loaded?)");
		return (DCMD_ERR);
	}
	if (mdb_readsym(&dropped, sizeof (dropped),
	    "gdi_zone_accounting_dropped") == -1)
		dropped = 0;
	for (i = 0; i < GDI_ZONE_ACCOUNTING_MAX; i++) {
		if (!entries[i].gza_used)
			continue;
		used++;
		if (flags & DCMD_ADDRSPEC) {
			if (addr != (uintptr_t)i)
				continue;
		}
		mdb_printf("zone=%d bo_bytes=%llu bo_count=%u "
		    "display_bytes=%llu display_count=%u "
		    "accel_bytes=%llu accel_count=%u delegations=%u "
		    "denied_bo=%llu denied_delegation=%llu dropped=%llu\n",
		    (int)entries[i].gza_zoneid,
		    (u_longlong_t)entries[i].gza_bo_bytes,
		    entries[i].gza_bo_count,
		    (u_longlong_t)entries[i].gza_display_bo_bytes,
		    entries[i].gza_display_bo_count,
		    (u_longlong_t)entries[i].gza_accel_bo_bytes,
		    entries[i].gza_accel_bo_count,
		    entries[i].gza_delegation_count,
		    (u_longlong_t)entries[i].gza_denied_bo,
		    (u_longlong_t)entries[i].gza_denied_delegation,
		    (u_longlong_t)dropped);
		if (verbose)
			mdb_printf("  slot=%u\n", i);
	}
	if ((flags & DCMD_ADDRSPEC) == 0)
		mdb_printf("zones used=%u max=%u dropped=%llu\n", used,
		    GDI_ZONE_ACCOUNTING_MAX, (u_longlong_t)dropped);
	return (DCMD_OK);
}

static int
gdi_read_u64(const char *symbol, uint64_t *val)
{
	if (mdb_readsym(val, sizeof (*val), symbol) == -1) {
		mdb_warn("failed to read %s (is gdi loaded?)", symbol);
		return (-1);
	}
	return (0);
}

/* ARGSUSED */
static int
gdi_summary(uintptr_t addr, uint_t flags, int argc, const mdb_arg_t *argv)
{
	uint32_t opens, syncs, vms, jobs, queues, commits, leases, delegs;
	uint64_t bo_bytes, dropped, zdropped;
	uint64_t denials[GDI_DENY_MAX + 1];
	uint32_t nbo = 0, ndisplay = 0, naccel = 0, ndomain = 0;
	list_t list;
	uintptr_t head, next;

	(void) addr;
	(void) flags;
	if (argc != 0)
		return (DCMD_USAGE);
	if (mdb_readsym(&opens, sizeof (opens), "gdi_open_count") == -1 ||
	    mdb_readsym(&syncs, sizeof (syncs), "gdi_sync_count") == -1 ||
	    mdb_readsym(&vms, sizeof (vms), "gdi_vm_count") == -1 ||
	    mdb_readsym(&jobs, sizeof (jobs), "gdi_job_count") == -1 ||
	    mdb_readsym(&queues, sizeof (queues), "gdi_queue_count") == -1 ||
	    mdb_readsym(&commits, sizeof (commits),
	    "gdi_display_commit_count") == -1 ||
	    mdb_readsym(&leases, sizeof (leases),
	    "gdi_display_lease_count") == -1 ||
	    mdb_readsym(&delegs, sizeof (delegs),
	    "gdi_delegation_count") == -1 ||
	    gdi_read_u64("gdi_bo_bytes", &bo_bytes) != 0 ||
	    gdi_read_u64("gdi_display_events_dropped_total", &dropped) != 0 ||
	    gdi_read_u64("gdi_zone_accounting_dropped", &zdropped) != 0)
		return (DCMD_ERR);
	if (mdb_readsym(denials, sizeof (denials), "gdi_denial_count") == -1) {
		mdb_warn("failed to read gdi_denial_count");
		return (DCMD_ERR);
	}
	if (gdi_read_list("gdi_display_providers", &list, &head) == 0) {
		next = (uintptr_t)list.list_head.list_next;
		while (next != 0 && next != head) {
			gdi_provider_inst_t p;
			if (mdb_vread(&p, sizeof (p), next -
			    offsetof(gdi_provider_inst_t, gpi_link)) == -1)
				break;
			ndisplay++;
			next = (uintptr_t)p.gpi_link.list_next;
		}
	}
	if (gdi_read_list("gdi_accel_providers", &list, &head) == 0) {
		next = (uintptr_t)list.list_head.list_next;
		while (next != 0 && next != head) {
			gdi_provider_inst_t p;
			if (mdb_vread(&p, sizeof (p), next -
			    offsetof(gdi_provider_inst_t, gpi_link)) == -1)
				break;
			naccel++;
			next = (uintptr_t)p.gpi_link.list_next;
		}
	}
	if (gdi_read_list("gdi_memory_domains", &list, &head) == 0) {
		next = (uintptr_t)list.list_head.list_next;
		while (next != 0 && next != head) {
			gdi_memory_domain_entry_t d;
			if (mdb_vread(&d, sizeof (d), next -
			    offsetof(gdi_memory_domain_entry_t,
			    gmde_link)) == -1)
				break;
			ndomain++;
			next = (uintptr_t)d.gmde_link.list_next;
		}
	}
	if (gdi_read_list("gdi_bos", &list, &head) == 0) {
		next = (uintptr_t)list.list_head.list_next;
		while (next != 0 && next != head) {
			gdi_bo_t b;
			if (mdb_vread(&b, sizeof (b), next -
			    offsetof(gdi_bo_t, gbo_link)) == -1)
				break;
			nbo++;
			next = (uintptr_t)b.gbo_link.list_next;
		}
	}
	mdb_printf("gdi summary opens=%u display_providers=%u "
	    "accel_providers=%u domains=%u bos=%u bo_bytes=%llu "
	    "syncs=%u vms=%u jobs=%u queues=%u display_commits=%u "
	    "display_leases=%u delegations=%u events_dropped=%llu "
	    "zone_dropped=%llu\n", opens, ndisplay, naccel, ndomain, nbo,
	    (u_longlong_t)bo_bytes, syncs, vms, jobs, queues, commits,
	    leases, delegs, (u_longlong_t)dropped,
	    (u_longlong_t)zdropped);
	mdb_printf("gdi denials bo=%llu sync=%llu vm=%llu queue=%llu "
	    "job=%llu lease=%llu delegation=%llu display_commit=%llu\n",
	    (u_longlong_t)denials[GDI_DENY_BO],
	    (u_longlong_t)denials[GDI_DENY_SYNC],
	    (u_longlong_t)denials[GDI_DENY_VM],
	    (u_longlong_t)denials[GDI_DENY_QUEUE],
	    (u_longlong_t)denials[GDI_DENY_JOB],
	    (u_longlong_t)denials[GDI_DENY_LEASE],
	    (u_longlong_t)denials[GDI_DENY_DELEGATION],
	    (u_longlong_t)denials[GDI_DENY_DISPLAY_COMMIT]);
	return (DCMD_OK);
}

static const mdb_dcmd_t dcmds[] = {
	{ "gdi_summary", "", "print gdi core summary", gdi_summary, NULL },
	{ "gdi_providers", "[-v]", "print gdi providers and roles",
	    gdi_providers, NULL },
	{ "gdi_roles", "[-v]", "print gdi providers and roles",
	    gdi_providers, NULL },
	{ "gdi_opens", "[-v]", "print gdi open instances", gdi_opens, NULL },
	{ "gdi_domains", "[-v]", "print gdi memory domains", gdi_domains,
	    NULL },
	{ "gdi_bos", "[-v]", "print gdi buffer objects", gdi_bos, NULL },
	{ "gdi_vms", "[-v]", "print gdi GPU virtual machines", gdi_vms,
	    NULL },
	{ "gdi_jobs", "[-v]", "print gdi accelerator jobs", gdi_jobs, NULL },
	{ "gdi_dependencies", "[-v]", "print gdi job dependencies",
	    gdi_dependencies, NULL },
	{ "gdi_queues", "[-v]", "print gdi queues", gdi_queues, NULL },
	{ "gdi_syncs", "[-v]", "print gdi synchronization objects",
	    gdi_syncs, NULL },
	{ "gdi_displays", "[-v]", "print gdi display commits",
	    gdi_displays, NULL },
	{ "gdi_leases", "[-v]", "print gdi display leases", gdi_leases,
	    NULL },
	{ "gdi_delegations", "[-v]", "print gdi render delegations",
	    gdi_delegations, NULL },
	{ "gdi_exports", "[-v]", "print gdi exported objects", gdi_exports,
	    NULL },
	{ "gdi_zones", "[-v]", "print gdi bounded zone accounting",
	    gdi_zones, NULL },
	{ NULL }
};

static const mdb_walker_t walkers[] = {
	{ "gdi_role", "walk all display and accelerator provider roles",
	    gdi_role_walk_init, gdi_role_walk_step, gdi_role_walk_fini,
	    NULL },
	{ "gdi_provider", "walk display provider roles",
	    gdi_list_walk_init, gdi_list_walk_step, gdi_list_walk_fini,
	    (void *)&gdi_display_provider_desc },
	{ "gdi_accel_provider", "walk accelerator provider roles",
	    gdi_list_walk_init, gdi_list_walk_step, gdi_list_walk_fini,
	    (void *)&gdi_accel_provider_desc },
	{ "gdi_open", "walk gdi open instances", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_open_desc },
	{ "gdi_domain", "walk gdi memory domains", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_domain_desc },
	{ "gdi_bo", "walk gdi buffer objects", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_bo_desc },
	{ "gdi_vm", "walk gdi GPU virtual machines", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_vm_desc },
	{ "gdi_job", "walk gdi accelerator jobs", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_job_desc },
	{ "gdi_queue", "walk gdi queues", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_queue_desc },
	{ "gdi_sync", "walk gdi synchronization objects", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_sync_desc },
	{ "gdi_display", "walk gdi display commits", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini,
	    (void *)&gdi_display_desc },
	{ "gdi_lease", "walk gdi display leases", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini, (void *)&gdi_lease_desc },
	{ "gdi_delegation", "walk gdi render delegations", gdi_list_walk_init,
	    gdi_list_walk_step, gdi_list_walk_fini,
	    (void *)&gdi_delegation_desc },
	{ "gdi_zone", "walk gdi bounded zone accounting entries",
	    gdi_zone_walk_init, gdi_zone_walk_step, gdi_zone_walk_fini, NULL },
	{ "gdi_dependency", "walk gdi jobs with dependencies",
	    gdi_dependency_walk_init, gdi_dependency_walk_step,
	    gdi_list_walk_fini, NULL },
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
