/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate E cross-zone FD transfer rejection: exported BO, fence, display lease
 * and accelerator delegation FDs from a global-zone open must fail EACCES
 * when imported by an open created inside a non-global zone.  The same FDs
 * must remain importable in the exporting zone afterward, and base render and
 * display operations must remain usable from inside the zone.
 *
 * This test is driven by run-tests.sh --zones (or --igfx --zones), which
 * creates a temporary native zone, exposes the gfx device nodes to it, and
 * invokes this binary with the zone name and both global and zone-visible
 * node paths.  It requires root/pfexec authority and zone support.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zone.h>
#include <libcontract.h>
#include <sys/contract/process.h>
#include <libgfx.h>

#define	ZONE_BO_BYTES		8192ULL
#define	ZONE_VM_BYTES		(4ULL * 1024ULL * 1024ULL)
#define	ZONE_VA			0x00200000ULL
#define	ZONE_TIMEOUT_NS		(5ULL * 1000000000ULL)
#define	ZONE_SENTINEL		0xdeadbeefU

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
zone_local_access(int display, int render)
{
	gdi_ioc_display_topology_t topo;
	gfx_device_info_t info;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	uint32_t vm = 0;
	uint32_t map = 0;
	int rc = -1;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&info, 0, sizeof (info));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gfx_display_topology(display, &topo),
	    "zone display topology") != 0 ||
	    expect_ok(gfx_accel_query(render, &info),
	    "zone accel query") != 0 ||
	    info.gdi_node_type != GDI_NODE_RENDER ||
	    expect_ok(gfx_bo_create(render, ZONE_BO_BYTES, NULL, 0, &bo),
	    "zone BO create") != 0 ||
	    expect_ok(gfx_vm_create(render, ZONE_VM_BYTES, &vmc),
	    "zone VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, ZONE_VA,
	    ZONE_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "zone VM bind") != 0)
		goto out;
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo.gbc_handle;
	js.gjs_token = 1;
	if (expect_ok(gfx_job_submit(render, &js), "zone job submit") != 0 ||
	    expect_ok(gfx_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ZONE_TIMEOUT_NS), "zone job fence") != 0 ||
	    expect_ok(gfx_job_query(render, js.gjs_job_handle, &jq),
	    "zone job query") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "zone job state=%u\n", jq.gjq_state);
		goto out;
	}
	rc = 0;
out:
	if (js.gjs_job_handle != 0)
		(void) gfx_job_destroy(render, js.gjs_job_handle);
	if (js.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(render, js.gjs_fence_handle);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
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
		(void) fprintf(stderr, "configure process contract template "
		    "failed: %s\n", strerror(errno));
		(void) close(fd);
		return (-1);
	}
	return (fd);
}

static int
zone_child(const char *zone_display_path, const char *zone_render_path,
    zoneid_t zoneid, int bo_fd, int sync_fd, int lease_fd, int delegation_fd,
    int result_fd, int global_display, int global_render)
{
	gdi_ioc_bo_query_t bq;
	gdi_ioc_sync_query_t sq;
	gdi_ioc_display_lease_t lq;
	gdi_ioc_delegation_t dq;
	uint32_t oid = ZONE_SENTINEL;
	uint32_t rights = ZONE_SENTINEL;
	uint32_t handle = ZONE_SENTINEL;
	int display = -1;
	int render = -1;
	char result = 'F';

	(void) memset(&bq, 0, sizeof (bq));
	(void) memset(&sq, 0, sizeof (sq));
	(void) memset(&lq, 0, sizeof (lq));
	(void) memset(&dq, 0, sizeof (dq));
	(void) close(global_display);
	(void) close(global_render);
	if (chdir("/") != 0) {
		(void) fprintf(stderr, "chdir /: %s\n", strerror(errno));
		goto out;
	}

	if (zone_enter(zoneid) != 0) {
		(void) fprintf(stderr, "zone_enter: %s\n", strerror(errno));
		goto out;
	}
	if (chdir("/") != 0) {
		(void) fprintf(stderr, "zone chdir /: %s\n", strerror(errno));
		goto out;
	}
	if (getzoneid() != zoneid) {
		(void) fprintf(stderr, "zone_enter zoneid mismatch: %u\n",
		    (unsigned)getzoneid());
		goto out;
	}
	display = open_node(zone_display_path);
	render = open_node(zone_render_path);
	if (display < 0 || render < 0)
		goto out;

	/* Cross-zone imports must fail EACCES and create no handles. */
	if (expect_errno(gfx_bo_import(render, GDI_EXPORT_BO_RIGHTS, bo_fd,
	    &oid, &rights, &handle), EACCES, "zone BO import render") != 0 ||
	    handle != ZONE_SENTINEL ||
	    expect_errno(gfx_bo_import(display, GDI_EXPORT_BO_RIGHTS, bo_fd,
	    &oid, &rights, &handle), EACCES, "zone BO import display") != 0 ||
	    handle != ZONE_SENTINEL ||
	    expect_errno(gfx_sync_import(render, GDI_EXPORT_FENCE_RIGHTS,
	    sync_fd, &oid, &rights, &handle), EACCES,
	    "zone fence import render") != 0 ||
	    handle != ZONE_SENTINEL ||
	    expect_errno(gfx_sync_import(display, GDI_EXPORT_FENCE_RIGHTS,
	    sync_fd, &oid, &rights, &handle), EACCES,
	    "zone fence import display") != 0 ||
	    handle != ZONE_SENTINEL ||
	    expect_errno(gfx_display_lease_import(display,
	    GDI_EXPORT_LEASE_RIGHTS, lease_fd, &oid, &rights, &handle),
	    EACCES, "zone lease import") != 0 ||
	    handle != ZONE_SENTINEL ||
	    expect_errno(gfx_accel_delegation_import(render,
	    GDI_EXPORT_DELEGATION_RIGHTS, delegation_fd, &oid, &rights,
	    &handle), EACCES, "zone delegation import") != 0 ||
	    handle != ZONE_SENTINEL) {
		goto out;
	}
	/* Verify no failed import left a usable handle behind. */
	if (expect_errno(gfx_bo_query(render, 1, &bq), EBADF,
	    "zone stale BO query") != 0 ||
	    expect_errno(gfx_sync_query(render, 1, &sq), EBADF,
	    "zone stale sync query") != 0 ||
	    expect_errno(gfx_display_lease_query(display, 1, &lq), EBADF,
	    "zone stale lease query") != 0 ||
	    expect_errno(gfx_accel_delegation_query(render, 1, &dq),
	    EBADF, "zone stale delegation query") != 0)
		goto out;

	if (zone_local_access(display, render) != 0)
		goto out;
	result = 'O';
out:
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	(void) write(result_fd, &result, 1);
	(void) close(result_fd);
	return (result == 'O' ? 0 : 1);
}

static int
same_zone_imports(int display, int render, int bo_fd, int sync_fd,
    int lease_fd, int delegation_fd)
{
	gdi_ioc_bo_query_t bq;
	gdi_ioc_sync_query_t sq;
	gdi_ioc_display_lease_t lq;
	gdi_ioc_delegation_t dq;
	uint32_t oid = 0;
	uint32_t rights = 0;
	uint32_t bo_handle = 0;
	uint32_t sync_handle = 0;
	uint32_t lease_handle = 0;
	uint32_t delegation_handle = 0;
	int rc = -1;

	(void) memset(&bq, 0, sizeof (bq));
	(void) memset(&sq, 0, sizeof (sq));
	(void) memset(&lq, 0, sizeof (lq));
	(void) memset(&dq, 0, sizeof (dq));
	if (expect_ok(gfx_bo_import(render, GDI_EXPORT_BO_RIGHTS, bo_fd,
	    &oid, &rights, &bo_handle), "global BO import") != 0 ||
	    expect_ok(gfx_bo_query(render, bo_handle, &bq),
	    "global BO query") != 0 ||
	    expect_ok(gfx_bo_destroy(render, bo_handle),
	    "global BO import destroy") != 0)
		goto out;
	bo_handle = 0;
	if (expect_ok(gfx_sync_import(render, GDI_EXPORT_FENCE_RIGHTS, sync_fd,
	    &oid, &rights, &sync_handle), "global fence import") != 0 ||
	    expect_ok(gfx_sync_query(render, sync_handle, &sq),
	    "global fence query") != 0 ||
	    expect_ok(gfx_sync_destroy(render, sync_handle),
	    "global fence import destroy") != 0)
		goto out;
	sync_handle = 0;
	if (expect_ok(gfx_display_lease_import(display, GDI_EXPORT_LEASE_RIGHTS,
	    lease_fd, &oid, &rights, &lease_handle),
	    "global lease import") != 0 ||
	    expect_ok(gfx_display_lease_query(display, lease_handle, &lq),
	    "global lease query") != 0 ||
	    expect_ok(gfx_display_lease_destroy(display, lease_handle),
	    "global lease import destroy") != 0)
		goto out;
	lease_handle = 0;
	if (expect_ok(gfx_accel_delegation_import(render,
	    GDI_EXPORT_DELEGATION_RIGHTS, delegation_fd, &oid, &rights,
	    &delegation_handle), "global delegation import") != 0 ||
	    expect_ok(gfx_accel_delegation_query(render, delegation_handle,
	    &dq), "global delegation query") != 0 ||
	    expect_ok(gfx_accel_delegation_destroy(render,
	    delegation_handle), "global delegation import destroy") != 0)
		goto out;
	delegation_handle = 0;
	rc = 0;
out:
	if (bo_handle != 0)
		(void) gfx_bo_destroy(render, bo_handle);
	if (sync_handle != 0)
		(void) gfx_sync_destroy(render, sync_handle);
	if (lease_handle != 0)
		(void) gfx_display_lease_destroy(display, lease_handle);
	if (delegation_handle != 0)
		(void) gfx_accel_delegation_destroy(render,
		    delegation_handle);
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
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_lease_t lease;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_sync_create_t sc;
	zoneid_t zoneid = GLOBAL_ZONEID;
	uint32_t oid = 0;
	uint32_t lease_handle = 0;
	uint32_t delegation_handle = 0;
	int bo_fd = -1;
	int sync_fd = -1;
	int lease_fd = -1;
	int delegation_fd = -1;
	int result_pipe[2] = { -1, -1 };
	int tmpl_fd = -1;
	int display = -1;
	int render = -1;
	pid_t pid;
	char result = 'F';
	int status;
	int rc = EXIT_FAILURE;

	if (zone_name == NULL || zone_name[0] == '\0') {
		(void) fprintf(stderr,
		    "usage: %s <zone-name> <global-display> <global-render> "
		    "<zone-display> <zone-render> [label]\n", argv[0]);
		return (EXIT_FAILURE);
	}
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&lease, 0, sizeof (lease));
	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&sc, 0, sizeof (sc));
	if (zone_get_id(zone_name, &zoneid) != 0 || zoneid == GLOBAL_ZONEID) {
		(void) fprintf(stderr, "zone_get_id %s: %s\n", zone_name,
		    strerror(errno));
		goto out;
	}
	display = open_node(global_display_path);
	render = open_node(global_render_path);
	if (display < 0 || render < 0)
		goto out;

	if (expect_ok(gfx_bo_create(render, ZONE_BO_BYTES, NULL, 0, &bo),
	    "global BO create") != 0 ||
	    expect_ok(gfx_bo_export(render, bo.gbc_handle,
	    GDI_EXPORT_BO_RIGHTS, &oid, &bo_fd), "global BO export") != 0 ||
	    expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "global sync create") != 0 ||
	    expect_ok(gfx_sync_export(render, sc.gsc_handle,
	    GDI_EXPORT_FENCE_RIGHTS, &oid, &sync_fd),
	    "global sync export") != 0 ||
	    expect_ok(gfx_display_owner_acquire(display, 0, &owner),
	    "global display owner acquire") != 0 ||
	    expect_ok(gfx_display_lease_create(display, 0, &lease),
	    "global lease create") != 0)
		goto out;
	lease_handle = lease.gdl_handle;
	if (expect_ok(gfx_display_lease_export(display, lease.gdl_handle,
	    GDI_EXPORT_LEASE_RIGHTS, &oid, &lease_fd),
	    "global lease export") != 0 ||
	    expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "global delegation create") != 0)
		goto out;
	delegation_handle = dlg.gdlg_handle;
	if (expect_ok(gfx_accel_delegation_export(render, dlg.gdlg_handle,
	    GDI_EXPORT_DELEGATION_RIGHTS, &oid, &delegation_fd),
	    "global delegation export") != 0)
		goto out;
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
		(void) ct_tmpl_clear(tmpl_fd);
		(void) close(tmpl_fd);
		tmpl_fd = -1;
		goto out;
	}
	if (pid == 0) {
		(void) close(result_pipe[0]);
		(void) ct_tmpl_clear(tmpl_fd);
		(void) close(tmpl_fd);
		_exit(zone_child(zone_display_path, zone_render_path, zoneid,
		    bo_fd, sync_fd, lease_fd, delegation_fd, result_pipe[1],
		    display, render));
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
		    "cross-zone child failed status=0x%x result=%c\n",
		    status, result);
		goto out;
	}
	if (same_zone_imports(display, render, bo_fd, sync_fd, lease_fd,
	    delegation_fd) != 0)
		goto out;
	(void) printf("gate-e-zone: ok %s bo fence lease delegation "
	    "crosszone samezone\n", label);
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
	if (bo_fd >= 0)
		(void) close(bo_fd);
	if (sync_fd >= 0)
		(void) close(sync_fd);
	if (lease_fd >= 0)
		(void) close(lease_fd);
	if (delegation_fd >= 0)
		(void) close(delegation_fd);
	if (lease_handle != 0 && display >= 0)
		(void) gfx_display_lease_destroy(display, lease_handle);
	if (owner.gdo_present && display >= 0)
		(void) gfx_display_owner_release(display, &owner);
	if (delegation_handle != 0 && render >= 0)
		(void) gfx_accel_delegation_destroy(render,
		    delegation_handle);
	if (sc.gsc_handle != 0 && render >= 0)
		(void) gfx_sync_destroy(render, sc.gsc_handle);
	if (bo.gbc_handle != 0 && render >= 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
