/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H role-aware zone accounting, quota and delegation binding test.
 * Runs in the global zone and in a temporary non-global zone created by
 * run-tests.sh --zones / --igfx --zones.  Verifies per-role accounting,
 * byte/count quotas, cross-role total quota, charge survival across export/
 * import, per-zone delegation quotas and zone binding, and (for the synthetic
 * vgfx provider) charge survival across provider withdrawal.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zone.h>
#include <libcontract.h>
#include <sys/contract/process.h>
#include <libgfx.h>

#define	ZH_BO_SMALL	8192ULL
#define	ZH_PAGE		4096ULL
#define	ZH_MAX_HOLDS	64

typedef struct zh_bo_hold {
	int		fd;
	uint32_t	handle;
	uint64_t	bytes;
} zh_bo_hold_t;

typedef struct zh_dlg_hold {
	int		fd;
	uint32_t	handle;
} zh_dlg_hold_t;

static int
expect_ok(int rv, const char *what)
{
	if (rv != 0) {
		(void) fprintf(stderr, "%s: %s\n", what, strerror(errno));
		return (-1);
	}
	return (0);
}

static int
expect_errno(int rv, int err, const char *what)
{
	if (rv != 0 && errno == err)
		return (0);
	(void) fprintf(stderr, "%s: expected %s, got %s\n", what,
	    strerror(err), rv == 0 ? "success" : strerror(errno));
	return (-1);
}

static int
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
}

static int
get_acct(int fd, zoneid_t zone, gdi_ioc_zone_accounting_t *out,
    const char *what)
{
	(void) memset(out, 0, sizeof (*out));
	if (expect_ok(gfx_zone_accounting(fd, out), what) != 0)
		return (-1);
	if (out->gza_size != sizeof (*out) ||
	    out->gza_version != GDI_ZONE_ACCOUNTING_VERSION ||
	    out->gza_flags != GDI_ZONE_ACCOUNTING_FLAG_NONE ||
	    out->gza_reserved[0] != 0 || out->gza_reserved[1] != 0 ||
	    out->gza_zoneid != (uint32_t)zone ||
	    out->gza_bo_limit_bytes == 0 ||
	    out->gza_display_bo_limit_bytes == 0 ||
	    out->gza_accel_bo_limit_bytes == 0 ||
	    out->gza_bo_limit_count == 0 ||
	    out->gza_display_bo_limit_count == 0 ||
	    out->gza_accel_bo_limit_count == 0 ||
	    out->gza_delegation_limit_count == 0 ||
	    out->gza_bo_bytes != out->gza_display_bo_bytes +
	    out->gza_accel_bo_bytes ||
	    out->gza_bo_count != out->gza_display_bo_count +
	    out->gza_accel_bo_count ||
	    out->gza_bo_bytes > out->gza_bo_limit_bytes ||
	    out->gza_display_bo_bytes >
	    out->gza_display_bo_limit_bytes ||
	    out->gza_accel_bo_bytes > out->gza_accel_bo_limit_bytes ||
	    out->gza_bo_count > out->gza_bo_limit_count ||
	    out->gza_display_bo_count >
	    out->gza_display_bo_limit_count ||
	    out->gza_accel_bo_count > out->gza_accel_bo_limit_count ||
	    out->gza_delegation_count > out->gza_delegation_limit_count) {
		(void) fprintf(stderr, "%s: malformed accounting\n", what);
		return (-1);
	}
	return (0);
}

static int
same_usage(const gdi_ioc_zone_accounting_t *a,
    const gdi_ioc_zone_accounting_t *b)
{
	return (a->gza_zoneid == b->gza_zoneid &&
	    a->gza_bo_bytes == b->gza_bo_bytes &&
	    a->gza_display_bo_bytes == b->gza_display_bo_bytes &&
	    a->gza_accel_bo_bytes == b->gza_accel_bo_bytes &&
	    a->gza_bo_count == b->gza_bo_count &&
	    a->gza_display_bo_count == b->gza_display_bo_count &&
	    a->gza_accel_bo_count == b->gza_accel_bo_count &&
	    a->gza_delegation_count == b->gza_delegation_count);
}

static void
release_bo_holds(zh_bo_hold_t *holds, int *nholds)
{
	while (*nholds > 0) {
		zh_bo_hold_t *h = &holds[--(*nholds)];

		if (h->handle != 0)
			(void) gfx_bo_destroy(h->fd, h->handle);
		if (h->fd >= 0)
			(void) close(h->fd);
		h->fd = -1;
		h->handle = 0;
	}
}

static void
release_dlg_holds(zh_dlg_hold_t *holds, int *nholds)
{
	while (*nholds > 0) {
		zh_dlg_hold_t *h = &holds[--(*nholds)];

		if (h->handle != 0)
			(void) gfx_accel_delegation_destroy(h->fd,
			    h->handle);
		if (h->fd >= 0)
			(void) close(h->fd);
		h->fd = -1;
		h->handle = 0;
	}
}

static int
fill_bo_holds(const char *path, uint64_t bytes, zh_bo_hold_t *holds,
    int *nholds, int max_holds, const char *what)
{
	while (bytes > 0) {
		uint64_t chunk = bytes;
		gdi_ioc_bo_create_t bo;
		int fd;

		if (chunk > GDI_BO_CLIENT_MAX_BYTES)
			chunk = GDI_BO_CLIENT_MAX_BYTES;
		chunk = (chunk / ZH_PAGE) * ZH_PAGE;
		if (chunk == 0)
			return (0);
		if (*nholds >= max_holds) {
			(void) fprintf(stderr, "%s: too many holds\n", what);
			return (-1);
		}
		fd = open_node(path);
		if (fd < 0)
			return (-1);
		(void) memset(&bo, 0, sizeof (bo));
		if (gfx_bo_create(fd, chunk, NULL, 0, &bo) != 0) {
			(void) fprintf(stderr, "%s: create %llu: %s\n", what,
			    (unsigned long long)chunk, strerror(errno));
			(void) close(fd);
			return (-1);
		}
		holds[*nholds].fd = fd;
		holds[*nholds].handle = bo.gbc_handle;
		holds[*nholds].bytes = bo.gbc_alloc_size;
		(*nholds)++;
		bytes -= bo.gbc_alloc_size;
	}
	return (0);
}

static int
test_role_quota(int display, int render, zoneid_t zone,
    const char *display_path, const char *render_path, int display_role,
    const gdi_ioc_zone_accounting_t *base, const char *what)
{
	gdi_ioc_zone_accounting_t cur, after, end;
	zh_bo_hold_t holds[ZH_MAX_HOLDS];
	int nholds = 0;
	uint64_t free_role, free_total, target;
	int fd = -1;
	gdi_ioc_bo_create_t extra;
	int rc = -1;

	(void) memset(holds, 0, sizeof (holds));
	if (get_acct(display_role ? display : render, zone, &cur,
	    what) != 0)
		return (-1);
	if (display_role) {
		free_role = cur.gza_display_bo_limit_bytes -
		    cur.gza_display_bo_bytes;
	} else {
		free_role = cur.gza_accel_bo_limit_bytes -
		    cur.gza_accel_bo_bytes;
	}
	free_total = cur.gza_bo_limit_bytes - cur.gza_bo_bytes;
	target = free_role < free_total ? free_role : free_total;
	target = (target / ZH_PAGE) * ZH_PAGE;
	if (target > 0 &&
	    fill_bo_holds(display_role ? display_path : render_path, target,
	    holds, &nholds, ZH_MAX_HOLDS, what) != 0)
		goto out;
	if (get_acct(display_role ? display : render, zone, &after,
	    what) != 0)
		goto out;
	if (display_role) {
		if (after.gza_display_bo_bytes !=
		    after.gza_display_bo_limit_bytes) {
			(void) fprintf(stderr, "%s: display quota not filled\n",
			    what);
			goto out;
		}
	} else {
		if (after.gza_accel_bo_bytes !=
		    after.gza_accel_bo_limit_bytes) {
			(void) fprintf(stderr, "%s: accel quota not filled\n",
			    what);
			goto out;
		}
	}
	fd = open_node(display_role ? display_path : render_path);
	if (fd < 0)
		goto out;
	(void) memset(&extra, 0, sizeof (extra));
	if (expect_errno(gfx_bo_create(fd, ZH_PAGE, NULL, 0, &extra),
	    ENOSPC, what) != 0)
		goto out;
	if (get_acct(display_role ? display : render, zone, &after,
	    what) != 0)
		goto out;
	if (after.gza_denied_bo <= base->gza_denied_bo) {
		(void) fprintf(stderr, "%s: zone denial not counted\n", what);
		goto out;
	}
	(void) close(fd);
	fd = -1;
	release_bo_holds(holds, &nholds);
	if (get_acct(display_role ? display : render, zone, &end, what) != 0)
		goto out;
	if (!same_usage(&end, base)) {
		(void) fprintf(stderr, "%s: usage did not return to baseline\n",
		    what);
		goto out;
	}
	rc = 0;
out:
	if (fd >= 0)
		(void) close(fd);
	release_bo_holds(holds, &nholds);
	return (rc);
}

static int
test_total_cross_role(int display, int render, zoneid_t zone,
    const char *display_path, const char *render_path,
    const gdi_ioc_zone_accounting_t *base)
{
	gdi_ioc_zone_accounting_t cur, after, end;
	zh_bo_hold_t holds[ZH_MAX_HOLDS];
	int nholds = 0;
	uint64_t accel_free, total_free, display_free, request;
	gdi_ioc_bo_create_t bo;
	int fd = -1;
	int rc = -1;

	(void) memset(holds, 0, sizeof (holds));
	if (get_acct(render, zone, &cur, "total baseline") != 0)
		return (-1);
	accel_free = cur.gza_accel_bo_limit_bytes - cur.gza_accel_bo_bytes;
	total_free = cur.gza_bo_limit_bytes - cur.gza_bo_bytes;
	if (accel_free > total_free)
		accel_free = total_free;
	accel_free = (accel_free / ZH_PAGE) * ZH_PAGE;
	if (accel_free > 0 &&
	    fill_bo_holds(render_path, accel_free, holds, &nholds,
	    ZH_MAX_HOLDS, "total accel hold") != 0)
		goto out;
	if (get_acct(render, zone, &cur, "total after accel") != 0)
		goto out;
	total_free = cur.gza_bo_limit_bytes - cur.gza_bo_bytes;
	display_free = cur.gza_display_bo_limit_bytes -
	    cur.gza_display_bo_bytes;
	request = ((total_free + ZH_PAGE - 1) / ZH_PAGE + 1) * ZH_PAGE;
	if (request > GDI_BO_CLIENT_MAX_BYTES)
		request = GDI_BO_CLIENT_MAX_BYTES;
	if (request > display_free)
		request = (display_free / ZH_PAGE) * ZH_PAGE;
	if (request == 0 || request <= total_free) {
		(void) fprintf(stderr, "total quota test cannot construct "
		    "cross-role request\n");
		goto out;
	}
	fd = open_node(display_path);
	if (fd < 0)
		goto out;
	(void) memset(&bo, 0, sizeof (bo));
	if (expect_errno(gfx_bo_create(fd, request, NULL, 0, &bo),
	    ENOSPC, "cross-role total quota") != 0)
		goto out;
	if (get_acct(render, zone, &after, "total denial") != 0)
		goto out;
	if (after.gza_denied_bo <= base->gza_denied_bo) {
		(void) fprintf(stderr, "total quota denial not counted\n");
		goto out;
	}
	(void) close(fd);
	fd = -1;
	release_bo_holds(holds, &nholds);
	if (get_acct(render, zone, &end, "total release") != 0)
		goto out;
	if (!same_usage(&end, base)) {
		(void) fprintf(stderr, "total quota usage did not return\n");
		goto out;
	}
	rc = 0;
out:
	if (fd >= 0)
		(void) close(fd);
	release_bo_holds(holds, &nholds);
	return (rc);
}

static int
test_transfer_charge(int display, int render, zoneid_t zone,
    const gdi_ioc_zone_accounting_t *base)
{
	gdi_ioc_zone_accounting_t cur, end;
	gdi_ioc_bo_create_t bo;
	uint32_t oid = 0, rights = 0, imported = 0;
	int export_fd = -1;
	int rc = -1;

	(void) memset(&bo, 0, sizeof (bo));
	if (get_acct(display, zone, &cur, "transfer baseline") != 0 ||
	    expect_ok(gfx_bo_create(display, ZH_BO_SMALL, NULL, 0, &bo),
	    "transfer BO create") != 0 ||
	    get_acct(display, zone, &cur, "transfer create") != 0 ||
	    cur.gza_display_bo_bytes !=
	    base->gza_display_bo_bytes + bo.gbc_alloc_size ||
	    expect_ok(gfx_bo_export(display, bo.gbc_handle,
	    GDI_EXPORT_BO_RIGHTS, &oid, &export_fd),
	    "transfer BO export") != 0 ||
	    expect_ok(gfx_bo_destroy(display, bo.gbc_handle),
	    "transfer BO destroy") != 0)
		goto out;
	bo.gbc_handle = 0;
	if (get_acct(display, zone, &cur, "transfer after destroy") != 0 ||
	    cur.gza_display_bo_bytes !=
	    base->gza_display_bo_bytes + ZH_BO_SMALL ||
	    cur.gza_bo_bytes != base->gza_bo_bytes + ZH_BO_SMALL) {
		(void) fprintf(stderr, "transfer dropped zone charge early\n");
		goto out;
	}
	if (expect_ok(gfx_bo_import(render, 0, export_fd, &oid, &rights,
	    &imported), "transfer BO import") != 0 ||
	    get_acct(render, zone, &cur, "transfer after import") != 0 ||
	    cur.gza_display_bo_bytes !=
	    base->gza_display_bo_bytes + ZH_BO_SMALL ||
	    cur.gza_accel_bo_bytes != base->gza_accel_bo_bytes) {
		(void) fprintf(stderr, "transfer changed zone role charge\n");
		goto out;
	}
	if (expect_ok(gfx_bo_destroy(render, imported),
	    "transfer BO imported destroy") != 0)
		goto out;
	imported = 0;
	(void) close(export_fd);
	export_fd = -1;
	if (get_acct(display, zone, &end, "transfer final") != 0 ||
	    !same_usage(&end, base)) {
		(void) fprintf(stderr, "transfer charge did not release\n");
		goto out;
	}
	rc = 0;
out:
	if (export_fd >= 0)
		(void) close(export_fd);
	if (imported != 0)
		(void) gfx_bo_destroy(render, imported);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	return (rc);
}

static int
test_delegation_quota(int display, int render, zoneid_t zone,
    const char *render_path, const gdi_ioc_zone_accounting_t *base)
{
	gdi_ioc_zone_accounting_t cur, after, end;
	zh_dlg_hold_t holds[ZH_MAX_HOLDS];
	int nholds = 0;
	uint32_t need, i;
	int fd = -1;
	gdi_ioc_delegation_t dlg;
	int rc = -1;

	(void) memset(holds, 0, sizeof (holds));
	if (get_acct(render, zone, &cur, "delegation baseline") != 0)
		return (-1);
	need = cur.gza_delegation_limit_count - cur.gza_delegation_count;
	for (i = 0; i < need; i++) {
		if (nholds >= ZH_MAX_HOLDS) {
			(void) fprintf(stderr, "delegation hold overflow\n");
			goto out;
		}
		fd = open_node(render_path);
		if (fd < 0)
			goto out;
		(void) memset(&dlg, 0, sizeof (dlg));
		if (expect_ok(gfx_accel_delegation_create(fd,
		    GDI_DELEGATION_CAP_RESET, &dlg),
		    "delegation fill") != 0)
			goto out;
		holds[nholds].fd = fd;
		holds[nholds].handle = dlg.gdlg_handle;
		nholds++;
		fd = -1;
	}
	if (get_acct(render, zone, &after, "delegation filled") != 0 ||
	    after.gza_delegation_count !=
	    after.gza_delegation_limit_count) {
		(void) fprintf(stderr, "delegation quota not filled\n");
		goto out;
	}
	fd = open_node(render_path);
	if (fd < 0)
		goto out;
	(void) memset(&dlg, 0, sizeof (dlg));
	if (expect_errno(gfx_accel_delegation_create(fd,
	    GDI_DELEGATION_CAP_RESET, &dlg), ENOSPC,
	    "delegation quota") != 0)
		goto out;
	if (get_acct(render, zone, &after, "delegation denial") != 0 ||
	    after.gza_denied_delegation <= base->gza_denied_delegation) {
		(void) fprintf(stderr, "delegation denial not counted\n");
		goto out;
	}
	(void) close(fd);
	fd = -1;
	release_dlg_holds(holds, &nholds);
	if (get_acct(render, zone, &end, "delegation final") != 0 ||
	    !same_usage(&end, base)) {
		(void) fprintf(stderr, "delegation usage did not return\n");
		goto out;
	}
	rc = 0;
out:
	if (fd >= 0)
		(void) close(fd);
	release_dlg_holds(holds, &nholds);
	return (rc);
}

static int
zone_enter_template(void)
{
	int fd;

	fd = open("/system/contract/process/template", O_RDWR);
	if (fd < 0) {
		(void) fprintf(stderr, "open process contract template: %s\n",
		    strerror(errno));
		return (-1);
	}
	if (ct_tmpl_set_critical(fd, 0) != 0 ||
	    ct_tmpl_set_informative(fd, 0) != 0 ||
	    ct_pr_tmpl_set_fatal(fd, CT_PR_EV_HWERR) != 0 ||
	    ct_pr_tmpl_set_param(fd, CT_PR_PGRPONLY | CT_PR_REGENT) != 0 ||
	    ct_tmpl_activate(fd) != 0) {
		(void) fprintf(stderr,
		    "configure process contract failed: %s\n",
		    strerror(errno));
		(void) close(fd);
		return (-1);
	}
	return (fd);
}

static int
zone_child_checks(const char *display_path, const char *render_path,
    zoneid_t zoneid, int result_fd)
{
	gdi_ioc_zone_accounting_t base, cur, end;
	zh_bo_hold_t bo_holds[ZH_MAX_HOLDS];
	zh_dlg_hold_t dlg_holds[ZH_MAX_HOLDS];
	int nbo = 0, ndlg = 0;
	gdi_ioc_bo_create_t bo, extra;
	gdi_ioc_delegation_t dlg;
	uint32_t oid = 0, rights = 0, imported = 0;
	uint64_t free_accel;
	int display = -1, render = -1, render2 = -1;
	int export_fd = -1;
	int fd = -1;
	char result = 'F';
	int rc = -1;

	(void) memset(bo_holds, 0, sizeof (bo_holds));
	(void) memset(dlg_holds, 0, sizeof (dlg_holds));
	if (chdir("/") != 0 || zone_enter(zoneid) != 0 ||
	    chdir("/") != 0) {
		(void) fprintf(stderr, "zone_enter: %s\n", strerror(errno));
		goto out;
	}
	if (getzoneid() != zoneid) {
		(void) fprintf(stderr, "zone_enter zoneid mismatch\n");
		goto out;
	}
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (get_acct(display, zoneid, &base, "zone baseline") != 0 ||
	    base.gza_bo_bytes != 0 || base.gza_delegation_count != 0) {
		(void) fprintf(stderr, "zone baseline not empty\n");
		goto out;
	}
	/* Wrong-zone query is rejected. */
	(void) memset(&cur, 0, sizeof (cur));
	cur.gza_size = sizeof (cur);
	cur.gza_version = GDI_ZONE_ACCOUNTING_VERSION;
	cur.gza_zoneid = GLOBAL_ZONEID;
	if (expect_errno(ioctl(render, GDI_IOC_ZONE_ACCOUNTING, &cur),
	    EACCES, "zone wrong zone query") != 0)
		goto out;

	/* Fill the zone accelerator quota independently of the global zone. */
	free_accel = base.gza_accel_bo_limit_bytes -
	    base.gza_accel_bo_bytes;
	free_accel = (free_accel / ZH_PAGE) * ZH_PAGE;
	if (free_accel > 0 &&
	    fill_bo_holds(render_path, free_accel, bo_holds, &nbo,
	    ZH_MAX_HOLDS, "zone accel quota") != 0)
		goto out;
	if (get_acct(render, zoneid, &cur, "zone accel filled") != 0 ||
	    cur.gza_accel_bo_bytes != cur.gza_accel_bo_limit_bytes) {
		(void) fprintf(stderr, "zone accel quota not filled\n");
		goto out;
	}
	fd = open_node(render_path);
	if (fd < 0)
		goto out;
	(void) memset(&extra, 0, sizeof (extra));
	if (expect_errno(gfx_bo_create(fd, ZH_PAGE, NULL, 0, &extra),
	    ENOSPC, "zone accel over quota") != 0)
		goto out;
	(void) close(fd);
	fd = -1;
	release_bo_holds(bo_holds, &nbo);
	if (get_acct(render, zoneid, &cur, "zone accel released") != 0 ||
	    cur.gza_bo_bytes != 0)
		goto out;

	/* Role accounting and transfer charge retention inside the zone. */
	if (expect_ok(gfx_bo_create(display, ZH_BO_SMALL, NULL, 0, &bo),
	    "zone display BO") != 0 ||
	    get_acct(display, zoneid, &cur, "zone display charged") != 0 ||
	    cur.gza_display_bo_bytes != ZH_BO_SMALL ||
	    cur.gza_accel_bo_bytes != 0 ||
	    expect_ok(gfx_bo_export(display, bo.gbc_handle,
	    GDI_EXPORT_BO_RIGHTS, &oid, &export_fd),
	    "zone BO export") != 0 ||
	    expect_ok(gfx_bo_destroy(display, bo.gbc_handle),
	    "zone BO destroy") != 0)
		goto out;
	bo.gbc_handle = 0;
	if (get_acct(display, zoneid, &cur, "zone BO export charge") != 0 ||
	    cur.gza_display_bo_bytes != ZH_BO_SMALL) {
		(void) fprintf(stderr, "zone BO charge lost on export\n");
		goto out;
	}
	if (expect_ok(gfx_bo_import(render, 0, export_fd, &oid, &rights,
	    &imported), "zone BO import") != 0 ||
	    get_acct(render, zoneid, &cur, "zone BO import charge") != 0 ||
	    cur.gza_display_bo_bytes != ZH_BO_SMALL ||
	    cur.gza_accel_bo_bytes != 0) {
		(void) fprintf(stderr, "zone BO import changed role charge\n");
		goto out;
	}
	if (expect_ok(gfx_bo_destroy(render, imported),
	    "zone imported BO destroy") != 0)
		goto out;
	imported = 0;
	(void) close(export_fd);
	export_fd = -1;
	if (get_acct(display, zoneid, &end, "zone BO final") != 0 ||
	    !same_usage(&end, &base))
		goto out;

	/* Delegation binding and accounting inside the zone. */
	render2 = open_node(render_path);
	if (render2 < 0)
		goto out;
	(void) memset(&dlg, 0, sizeof (dlg));
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "zone delegation create") != 0 ||
	    get_acct(display, zoneid, &cur, "zone delegation charged") != 0)
		goto out;
	if (cur.gza_delegation_count != 1) {
		(void) fprintf(stderr, "zone delegation not counted\n");
		goto out;
	}
	dlg_holds[ndlg].fd = render;
	dlg_holds[ndlg].handle = dlg.gdlg_handle;
	ndlg++;
	if (expect_ok(gfx_accel_delegation_export(render, dlg.gdlg_handle,
	    GDI_EXPORT_DELEGATION_RIGHTS, &oid, &export_fd),
	    "zone delegation export") != 0 ||
	    expect_ok(gfx_accel_delegation_import(render2,
	    GDI_EXPORT_DELEGATION_RIGHTS, export_fd, &oid, &rights,
	    &imported), "zone delegation import") != 0 ||
	    get_acct(render2, zoneid, &cur, "zone delegation import") != 0 ||
	    cur.gza_delegation_count != 1) {
		(void) fprintf(stderr, "zone delegation binding failed\n");
		goto out;
	}
	(void) close(export_fd);
	export_fd = -1;
	if (expect_ok(gfx_accel_delegation_destroy(render2, imported),
	    "zone imported delegation destroy") != 0)
		goto out;
	imported = 0;
	release_dlg_holds(dlg_holds, &ndlg);
	render = -1;
	if (get_acct(display, zoneid, &end, "zone delegation final") != 0 ||
	    !same_usage(&end, &base))
		goto out;
	result = 'O';
	rc = 0;
out:
	if (export_fd >= 0)
		(void) close(export_fd);
	if (imported != 0 && render2 >= 0)
		(void) gfx_accel_delegation_destroy(render2, imported);
	if (bo.gbc_handle != 0 && display >= 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	/* Do not close render here if it is held by a delegation handle. */
	release_bo_holds(bo_holds, &nbo);
	if (ndlg > 0) {
		release_dlg_holds(dlg_holds, &ndlg);
		render = -1;
	}
	if (fd >= 0)
		(void) close(fd);
	if (render2 >= 0)
		(void) close(render2);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	(void) write(result_fd, &result, 1);
	(void) close(result_fd);
	return (rc == 0 ? 0 : 1);
}

static int
run_cmd(const char *cmd)
{
	int rc = system(cmd);

	if (rc == -1)
		return (-1);
	if (!WIFEXITED(rc) || WEXITSTATUS(rc) != 0)
		return (-1);
	return (0);
}

static int
find_mod_id(const char *name, int *idp)
{
	char line[512];
	char module[64];
	FILE *fp;
	int id;

	fp = popen("/usr/sbin/modinfo", "r");
	if (fp == NULL)
		return (-1);
	while (fgets(line, sizeof (line), fp) != NULL) {
		if (sscanf(line, "%d %*s %*s %*s %*s %63s", &id, module) == 2 &&
		    strcmp(module, name) == 0) {
			(void) pclose(fp);
			*idp = id;
			return (0);
		}
	}
	(void) pclose(fp);
	return (-1);
}

static int
unload_module(const char *name)
{
	char cmd[256];
	int id;

	if (find_mod_id(name, &id) != 0)
		return (-1);
	if (geteuid() == 0)
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/sbin/modunload -i %d", id);
	else
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/bin/pfexec /usr/sbin/modunload -i %d", id);
	return (run_cmd(cmd));
}

static int
reload_vgfx(void)
{
	char cmd[512];

	if (geteuid() == 0)
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/sbin/modload /kernel/drv/amd64/vgfx && "
		    "/usr/sbin/devfsadm -i vgfx");
	else
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/bin/pfexec /usr/sbin/modload "
		    "/kernel/drv/amd64/vgfx && "
		    "/usr/bin/pfexec /usr/sbin/devfsadm -i vgfx");
	return (run_cmd(cmd));
}

static int
test_withdraw_charge(int display, zoneid_t zone,
    const gdi_ioc_zone_accounting_t *base)
{
	gdi_ioc_zone_accounting_t cur, end;
	gdi_ioc_bo_create_t bo;
	uint32_t oid = 0;
	int export_fd = -1;
	int rc = -1;

	(void) memset(&bo, 0, sizeof (bo));
	if (get_acct(display, zone, &cur, "withdraw baseline") != 0 ||
	    expect_ok(gfx_bo_create(display, ZH_BO_SMALL, NULL, 0, &bo),
	    "withdraw BO create") != 0 ||
	    expect_ok(gfx_bo_export(display, bo.gbc_handle,
	    GDI_EXPORT_BO_RIGHTS, &oid, &export_fd),
	    "withdraw BO export") != 0 ||
	    expect_ok(gfx_bo_destroy(display, bo.gbc_handle),
	    "withdraw BO handle destroy") != 0)
		goto out;
	bo.gbc_handle = 0;
	if (unload_module("vgfx") != 0) {
		(void) fprintf(stderr, "vgfx withdrawal failed\n");
		goto out;
	}
	if (get_acct(display, zone, &cur, "withdraw accounting") != 0 ||
	    cur.gza_display_bo_bytes !=
	    base->gza_display_bo_bytes + ZH_BO_SMALL ||
	    cur.gza_bo_bytes != base->gza_bo_bytes + ZH_BO_SMALL) {
		(void) fprintf(stderr, "zone charge lost on withdrawal\n");
		goto out;
	}
	if (reload_vgfx() != 0) {
		(void) fprintf(stderr, "vgfx reload failed\n");
		goto out;
	}
	if (get_acct(display, zone, &cur, "withdraw reload accounting") != 0 ||
	    cur.gza_display_bo_bytes !=
	    base->gza_display_bo_bytes + ZH_BO_SMALL) {
		(void) fprintf(stderr, "zone charge changed on reload\n");
		goto out;
	}
	(void) close(export_fd);
	export_fd = -1;
	if (get_acct(display, zone, &end, "withdraw final") != 0 ||
	    !same_usage(&end, base)) {
		(void) fprintf(stderr, "withdraw charge did not release\n");
		goto out;
	}
	rc = 0;
out:
	if (export_fd >= 0)
		(void) close(export_fd);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *zone_name = argc > 1 ? argv[1] : NULL;
	const char *global_display_path = argc > 2 ? argv[2] :
	    "/dev/gfx/display0";
	const char *global_render_path = argc > 3 ? argv[3] :
	    "/dev/gfx/render0";
	const char *zone_display_path = argc > 4 ? argv[4] :
	    "/dev/gfx/display0";
	const char *zone_render_path = argc > 5 ? argv[5] :
	    "/dev/gfx/render0";
	const char *label = argc > 6 ? argv[6] : "zone";
	gdi_ioc_zone_accounting_t base, cur, end;
	zh_bo_hold_t holds[ZH_MAX_HOLDS];
	int nholds = 0;
	zoneid_t zoneid = GLOBAL_ZONEID;
	int display = -1, render = -1;
	int result_pipe[2] = { -1, -1 };
	int tmpl_fd = -1;
	pid_t pid;
	char result = 'F';
	int status;
	int rc = EXIT_FAILURE;

	(void) memset(holds, 0, sizeof (holds));
	if (zone_name == NULL || zone_name[0] == '\0' ||
	    sizeof (gdi_ioc_zone_accounting_t) != 112) {
		(void) fprintf(stderr,
		    "usage: %s <zone-name> <global-display> <global-render> "
		    "<zone-display> <zone-render> [label]\n", argv[0]);
		return (EXIT_FAILURE);
	}
	if (zone_get_id(zone_name, &zoneid) != 0 || zoneid == GLOBAL_ZONEID) {
		(void) fprintf(stderr, "zone_get_id %s: %s\n", zone_name,
		    strerror(errno));
		goto out;
	}
	display = open_node(global_display_path);
	render = open_node(global_render_path);
	if (display < 0 || render < 0)
		goto out;

	if (get_acct(display, GLOBAL_ZONEID, &base, "global baseline") != 0 ||
	    get_acct(render, GLOBAL_ZONEID, &cur, "global render baseline") !=
	    0 || !same_usage(&base, &cur))
		goto out;
	/* Argument and zone-id validation. */
	(void) memset(&cur, 0, sizeof (cur));
	cur.gza_size = sizeof (cur);
	cur.gza_version = GDI_ZONE_ACCOUNTING_VERSION;
	cur.gza_zoneid = (uint32_t)zoneid;
	if (expect_errno(ioctl(display, GDI_IOC_ZONE_ACCOUNTING, &cur),
	    EACCES, "global wrong zone query") != 0)
		goto out;
	cur.gza_zoneid = 0;
	cur.gza_flags = 1;
	if (expect_errno(ioctl(display, GDI_IOC_ZONE_ACCOUNTING, &cur),
	    EINVAL, "zone accounting bad flags") != 0)
		goto out;
	cur.gza_flags = GDI_ZONE_ACCOUNTING_FLAG_NONE;
	cur.gza_reserved[0] = 1;
	if (expect_errno(ioctl(display, GDI_IOC_ZONE_ACCOUNTING, &cur),
	    EINVAL, "zone accounting bad reserved") != 0)
		goto out;

	if (test_role_quota(display, render, GLOBAL_ZONEID,
	    global_display_path, global_render_path, 1, &base,
	    "global display quota") != 0 ||
	    test_role_quota(display, render, GLOBAL_ZONEID,
	    global_display_path, global_render_path, 0, &base,
	    "global accel quota") != 0 ||
	    test_total_cross_role(display, render, GLOBAL_ZONEID,
	    global_display_path, global_render_path, &base) != 0 ||
	    test_transfer_charge(display, render, GLOBAL_ZONEID, &base) != 0 ||
	    test_delegation_quota(display, render, GLOBAL_ZONEID,
	    global_render_path, &base) != 0)
		goto out;

	/*
	 * Hold the global accelerator quota while the non-global zone fills
	 * its own quota, proving per-zone isolation.
	 */
	{
		uint64_t free_accel = base.gza_accel_bo_limit_bytes -
		    base.gza_accel_bo_bytes;
		free_accel = (free_accel / ZH_PAGE) * ZH_PAGE;
		if (free_accel > 0 &&
		    fill_bo_holds(global_render_path, free_accel, holds,
		    &nholds, ZH_MAX_HOLDS, "global accel hold") != 0)
			goto out;
	}
	if (pipe(result_pipe) != 0) {
		(void) fprintf(stderr, "pipe: %s\n", strerror(errno));
		goto out;
	}
	tmpl_fd = zone_enter_template();
	if (tmpl_fd < 0)
		goto out;
	pid = fork();
	if (pid < 0) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid == 0) {
		(void) close(result_pipe[0]);
		(void) ct_tmpl_clear(tmpl_fd);
		(void) close(tmpl_fd);
		_exit(zone_child_checks(zone_display_path, zone_render_path,
		    zoneid, result_pipe[1]));
	}
	(void) ct_tmpl_clear(tmpl_fd);
	(void) close(tmpl_fd);
	tmpl_fd = -1;
	(void) close(result_pipe[1]);
	result_pipe[1] = -1;
	if (read(result_pipe[0], &result, 1) != 1)
		result = 'F';
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0 || result != 'O') {
		(void) fprintf(stderr,
		    "zone child failed status=0x%x result=%c\n", status,
		    result);
		goto out;
	}
	{
		uint64_t held = 0;
		int i;

		for (i = 0; i < nholds; i++)
			held += holds[i].bytes;
		if (get_acct(render, GLOBAL_ZONEID, &cur,
		    "global after zone child") != 0 ||
		    cur.gza_accel_bo_bytes !=
		    base.gza_accel_bo_bytes + held) {
			(void) fprintf(stderr,
			    "global quota changed by zone child\n");
			goto out;
		}
	}
	release_bo_holds(holds, &nholds);
	if (get_acct(display, GLOBAL_ZONEID, &end, "global final") != 0 ||
	    !same_usage(&end, &base))
		goto out;

	if (strcmp(label, "vgfx") == 0) {
		if (test_withdraw_charge(display, GLOBAL_ZONEID, &base) != 0)
			goto out;
		if (get_acct(display, GLOBAL_ZONEID, &end,
		    "global post-withdraw") != 0 ||
		    !same_usage(&end, &base))
			goto out;
	}

	(void) printf("gate-h-zone: ok %s accounting quotas transfers "
	    "delegations zone%s\n", label,
	    strcmp(label, "vgfx") == 0 ? " withdraw" : "");
	rc = EXIT_SUCCESS;
out:
	if (tmpl_fd >= 0) {
		(void) ct_tmpl_clear(tmpl_fd);
		(void) close(tmpl_fd);
	}
	if (result_pipe[0] >= 0)
		(void) close(result_pipe[0]);
	if (result_pipe[1] >= 0)
		(void) close(result_pipe[1]);
	release_bo_holds(holds, &nholds);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
