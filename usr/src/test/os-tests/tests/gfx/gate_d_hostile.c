/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D hostile-client and credential-boundary matrix: unprivileged render
 * clients cannot create privileged delegations, reset the provider or create
 * elevated-priority queues; base render access remains usable.  Wrong-node
 * ioctls fail closed, malformed requests are rejected, foreign/cross-open
 * handles are rejected, exported BO/delegation handle rights are enforced
 * (including re-export denial), and an explicitly imported delegation grants
 * capabilities until the creator revokes it.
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
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <libgfx.h>

#define	HOSTILE_BO_BYTES	8192ULL
#define	HOSTILE_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	HOSTILE_VA		0x00200000ULL
#define	HOSTILE_VA2		0x00300000ULL
#define	HOSTILE_TIMEOUT_NS	(5ULL * 1000000000ULL)
#define	HOSTILE_BAD_HANDLE	0x7ffffffeU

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
	if (rv != -1 || errno != err) {
		(void) fprintf(stderr, "%s: expected %s, got %s\n", what,
		    strerror(err), rv == 0 ? "success" : strerror(errno));
		return (-1);
	}
	return (0);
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
malformed_tests(int fd)
{
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_bind_t vmb;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_accel_reset_t rst;

	(void) memset(&vmc, 0, sizeof (vmc));
	vmc.gvc_size = sizeof (vmc);
	vmc.gvc_version = GDI_VM_VERSION;
	vmc.gvc_va_size = HOSTILE_VM_BYTES;
	(void) memset(&vmc, 0, sizeof (vmc));
	vmc.gvc_size = sizeof (vmc) - 1;
	vmc.gvc_version = GDI_VM_VERSION;
	vmc.gvc_va_size = HOSTILE_VM_BYTES;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_CREATE, &vmc), EINVAL,
	    "bad vm size") != 0)
		return (-1);
	vmc.gvc_size = sizeof (vmc);
	vmc.gvc_version = GDI_VM_VERSION + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_CREATE, &vmc), EINVAL,
	    "bad vm version") != 0)
		return (-1);
	vmc.gvc_version = GDI_VM_VERSION;
	vmc.gvc_va_size = 0;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_CREATE, &vmc), EINVAL,
	    "zero vm size") != 0)
		return (-1);
	vmc.gvc_va_size = 4096 + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_CREATE, &vmc), EINVAL,
	    "unaligned vm size") != 0)
		return (-1);
	vmc.gvc_va_size = GDI_VM_MAX_VA_SIZE + 4096;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_CREATE, &vmc), EINVAL,
	    "oversized vm") != 0)
		return (-1);

	(void) memset(&vmb, 0, sizeof (vmb));
	vmb.gvb_size = sizeof (vmb);
	vmb.gvb_version = GDI_VM_VERSION;
	vmb.gvb_vm_handle = 1;
	vmb.gvb_bo_handle = 1;
	vmb.gvb_prot = GDI_VM_PROT_READ;
	vmb.gvb_va = HOSTILE_VA;
	vmb.gvb_length = 4096;
	vmb.gvb_size = sizeof (vmb) - 1;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_BIND, &vmb), EINVAL,
	    "bad bind size") != 0)
		return (-1);
	vmb.gvb_size = sizeof (vmb);
	vmb.gvb_prot = GDI_VM_PROT_NONE;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_BIND, &vmb), EINVAL,
	    "zero bind prot") != 0)
		return (-1);
	vmb.gvb_prot = 0x80000000U;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_BIND, &vmb), EINVAL,
	    "unknown bind prot") != 0)
		return (-1);
	vmb.gvb_prot = GDI_VM_PROT_READ;
	vmb.gvb_flags = 0x80000000U;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_BIND, &vmb), EINVAL,
	    "unknown bind flags") != 0)
		return (-1);
	vmb.gvb_flags = 0;
	vmb.gvb_va = HOSTILE_VA + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_BIND, &vmb), EINVAL,
	    "unaligned bind va") != 0)
		return (-1);
	vmb.gvb_va = HOSTILE_VA;
	vmb.gvb_length = 0;
	if (expect_errno(ioctl(fd, GDI_IOC_VM_BIND, &vmb), EINVAL,
	    "zero bind length") != 0)
		return (-1);

	(void) memset(&qc, 0, sizeof (qc));
	qc.gqc_size = sizeof (qc);
	qc.gqc_version = GDI_QUEUE_VERSION;
	qc.gqc_depth = 1;
	qc.gqc_size = sizeof (qc) - 1;
	if (expect_errno(ioctl(fd, GDI_IOC_QUEUE_CREATE, &qc), EINVAL,
	    "bad queue size") != 0)
		return (-1);
	qc.gqc_size = sizeof (qc);
	qc.gqc_version = GDI_QUEUE_VERSION + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_QUEUE_CREATE, &qc), EINVAL,
	    "bad queue version") != 0)
		return (-1);
	qc.gqc_version = GDI_QUEUE_VERSION;
	qc.gqc_flags = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_QUEUE_CREATE, &qc), EINVAL,
	    "bad queue flags") != 0)
		return (-1);
	qc.gqc_flags = 0;
	qc.gqc_engine = 99;
	if (expect_errno(ioctl(fd, GDI_IOC_QUEUE_CREATE, &qc), ENOENT,
	    "unknown queue engine") != 0)
		return (-1);
	qc.gqc_engine = 0;
	qc.gqc_priority = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_QUEUE_CREATE, &qc), EACCES,
	    "unprivileged high priority queue") != 0)
		return (-1);
	qc.gqc_priority = 99;
	if (expect_errno(ioctl(fd, GDI_IOC_QUEUE_CREATE, &qc), EINVAL,
	    "queue priority range") != 0)
		return (-1);
	qc.gqc_priority = 0;
	qc.gqc_reserved[0] = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_QUEUE_CREATE, &qc), EINVAL,
	    "queue reserved") != 0)
		return (-1);

	(void) memset(&js, 0, sizeof (js));
	js.gjs_size = sizeof (js);
	js.gjs_version = GDI_JOB_VERSION;
	js.gjs_token = 1;
	js.gjs_size = sizeof (js) - 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "bad job size") != 0)
		return (-1);
	js.gjs_size = sizeof (js);
	js.gjs_version = GDI_JOB_VERSION + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "bad job version") != 0)
		return (-1);
	js.gjs_version = GDI_JOB_VERSION;
	js.gjs_token = 0;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "zero job token") != 0)
		return (-1);
	js.gjs_token = 1;
	js.gjs_flags = 0x80000000U;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "unknown job flags") != 0)
		return (-1);
	js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK | GDI_JOB_FLAG_TEST_FAULT;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "stuck fault combo") != 0)
		return (-1);
	js.gjs_flags = GDI_JOB_FLAG_TEST_SUBMIT_FAIL |
	    GDI_JOB_FLAG_TEST_FAULT;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "submit fail combo") != 0)
		return (-1);
	js.gjs_flags = 0;
	js.gjs_timeout_ns = GDI_JOB_TIMEOUT_MAX_NS + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "oversized job timeout") != 0)
		return (-1);
	js.gjs_timeout_ns = 0;
	js.gjs_reserved1 = 1;
	if (expect_errno(ioctl(fd, GDI_IOC_JOB_SUBMIT, &js), EINVAL,
	    "job reserved") != 0)
		return (-1);

	(void) memset(&dlg, 0, sizeof (dlg));
	dlg.gdlg_size = sizeof (dlg);
	dlg.gdlg_version = GDI_DELEGATION_VERSION;
	dlg.gdlg_caps = GDI_DELEGATION_CAP_RESET;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_DELEGATE_CREATE, &dlg),
	    EACCES, "unprivileged delegation create") != 0)
		return (-1);
	dlg.gdlg_caps = 0;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_DELEGATE_CREATE, &dlg),
	    EINVAL, "zero delegation caps") != 0)
		return (-1);
	dlg.gdlg_caps = 0x80000000U;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_DELEGATE_CREATE, &dlg),
	    EINVAL, "unknown delegation caps") != 0)
		return (-1);
	dlg.gdlg_caps = GDI_DELEGATION_CAP_RESET;
	dlg.gdlg_size = sizeof (dlg) - 1;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_DELEGATE_CREATE, &dlg),
	    EINVAL, "bad delegation size") != 0)
		return (-1);
	dlg.gdlg_size = sizeof (dlg);
	dlg.gdlg_version = GDI_DELEGATION_VERSION + 1;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_DELEGATE_CREATE, &dlg),
	    EINVAL, "bad delegation version") != 0)
		return (-1);

	(void) memset(&rst, 0, sizeof (rst));
	rst.gar_size = sizeof (rst);
	rst.gar_version = GDI_RESET_VERSION;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_RESET, &rst), EACCES,
	    "unprivileged reset") != 0)
		return (-1);
	rst.gar_size = sizeof (rst) - 1;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_RESET, &rst), EINVAL,
	    "bad reset size") != 0)
		return (-1);
	rst.gar_size = sizeof (rst);
	rst.gar_flags = 0x80000000U;
	if (expect_errno(ioctl(fd, GDI_IOC_ACCEL_RESET, &rst), EINVAL,
	    "unknown reset flags") != 0)
		return (-1);
	return (0);
}

static int
wrong_node_tests(int render, int display)
{
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_stats_t stats;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_lease_t lease;
	gdi_ioc_engine_query_t eq;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_delegation_t dlg;

	(void) memset(&topo, 0, sizeof (topo));
	if (expect_errno(gfx_display_topology(render, &topo), ENOTTY,
	    "render topology") != 0)
		return (-1);
	(void) memset(&stats, 0, sizeof (stats));
	if (expect_errno(gfx_display_stats(render, &stats), ENOTTY,
	    "render stats") != 0)
		return (-1);
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_errno(gfx_display_owner_acquire(render, 0, &owner),
	    ENOTTY, "render owner acquire") != 0)
		return (-1);
	(void) memset(&lease, 0, sizeof (lease));
	if (expect_errno(gfx_display_lease_create(render, 0, &lease),
	    ENOTTY, "render lease create") != 0)
		return (-1);

	(void) memset(&eq, 0, sizeof (eq));
	if (expect_errno(gfx_engine_query(display, &eq), ENOTTY,
	    "display engine query") != 0)
		return (-1);
	(void) memset(&vmc, 0, sizeof (vmc));
	if (expect_errno(gfx_vm_create(display, HOSTILE_VM_BYTES, &vmc),
	    ENOTTY, "display vm create") != 0)
		return (-1);
	(void) memset(&qc, 0, sizeof (qc));
	if (expect_errno(gfx_queue_create(display, 0, 0, 1, &qc), ENOTTY,
	    "display queue create") != 0)
		return (-1);
	(void) memset(&js, 0, sizeof (js));
	js.gjs_token = 1;
	if (expect_errno(gfx_job_submit(display, &js), ENOTTY,
	    "display job submit") != 0)
		return (-1);
	if (expect_errno(gfx_accel_reset(display, GDI_RESET_FLAG_NONE),
	    ENOTTY, "display accel reset") != 0)
		return (-1);
	(void) memset(&dlg, 0, sizeof (dlg));
	if (expect_errno(gfx_accel_delegation_create(display,
	    GDI_DELEGATION_CAP_ALL, &dlg), ENOTTY,
	    "display delegation create") != 0)
		return (-1);
	return (0);
}

static int
child_main(const char *display_path, const char *render_path,
    int bo_fd, int delegation_fd, int ready_fd, int go_fd)
{
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_query_t bq;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_queue_query_t qq;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_delegation_t dq;
	gdi_ioc_sync_query_t sq;
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t queue = 0;
	uint32_t imported_bo = 0;
	uint32_t imported_del = 0;
	uint32_t oid = 0;
	uint32_t rights = 0;
	uint32_t objid = 0;
	int reexport_fd = -1;
	uint32_t map2 = 0;
	char byte;
	int display = -1;
	int render = -1;
	int render2 = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&dlg, 0, sizeof (dlg));
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;

	if (wrong_node_tests(render, display) != 0 ||
	    malformed_tests(render) != 0)
		goto out;

	/* Base unprivileged render operations remain usable. */
	if (expect_ok(gfx_bo_create(render, HOSTILE_BO_BYTES, NULL, 0, &bo),
	    "unpriv BO create") != 0 ||
	    expect_ok(gfx_vm_create(render, HOSTILE_VM_BYTES, &vmc),
	    "unpriv VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle, HOSTILE_VA,
	    HOSTILE_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &map), "unpriv bind") != 0)
		goto out;
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo.gbc_handle;
	js.gjs_token = 1;
	if (expect_ok(gfx_job_submit(render, &js), "unpriv job submit") != 0 ||
	    expect_ok(gfx_sync_wait_one(render, js.gjs_fence_handle, 0,
	    HOSTILE_TIMEOUT_NS), "unpriv job fence") != 0 ||
	    expect_ok(gfx_job_query(render, js.gjs_job_handle, &jq),
	    "unpriv job query") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED)
		goto out;
	(void) gfx_job_destroy(render, js.gjs_job_handle);
	(void) gfx_sync_destroy(render, js.gjs_fence_handle);
	js.gjs_job_handle = 0;
	js.gjs_fence_handle = 0;
	if (expect_ok(gfx_queue_create(render, 0, 0, 1, &qc),
	    "unpriv base queue") != 0)
		goto out;
	queue = qc.gqc_handle;

	/* Cross-open handle rejection. */
	render2 = open_node(render_path);
	if (render2 < 0)
		goto out;
	(void) memset(&vmq, 0, sizeof (vmq));
	if (expect_errno(gfx_vm_query(render2, vm, &vmq), EBADF,
	    "cross-open VM query") != 0 ||
	    expect_errno(gfx_vm_bind(render2, vm, bo.gbc_handle, HOSTILE_VA,
	    HOSTILE_BO_BYTES, GDI_VM_PROT_READ, 0, &map2), EBADF,
	    "cross-open VM bind") != 0 ||
	    expect_errno(gfx_bo_query(render2, bo.gbc_handle, &bq), EBADF,
	    "cross-open BO query") != 0 ||
	    expect_errno(gfx_queue_query(render2, queue, &qq), EBADF,
	    "cross-open queue query") != 0 ||
	    expect_errno(gfx_job_query(render2, js.gjs_job_handle, &jq),
	    EBADF, "cross-open job query") != 0 ||
	    expect_errno(gfx_job_cancel(render2, 0x7fffffffU), EBADF,
	    "foreign job handle") != 0 ||
	    expect_errno(gfx_vm_query(render2, HOSTILE_BAD_HANDLE, &vmq),
	    EBADF, "foreign VM handle") != 0 ||
	    expect_errno(gfx_bo_query(render2, HOSTILE_BAD_HANDLE, &bq),
	    EBADF, "foreign BO handle") != 0 ||
	    expect_errno(gfx_sync_query(render2, HOSTILE_BAD_HANDLE, &sq),
	    EBADF, "foreign sync handle") != 0)
		goto out;

	/* Exported BO rights are enforced on import and handle re-export. */
	if (expect_errno(gfx_bo_import(render,
	    GDI_EXPORT_RIGHT_READ | GDI_EXPORT_RIGHT_WRITE, bo_fd, &oid,
	    &rights, &imported_bo), EACCES, "overbroad BO import") != 0 ||
	    expect_ok(gfx_bo_import(render, GDI_EXPORT_RIGHT_READ, bo_fd,
	    &oid, &rights, &imported_bo), "restricted BO import") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, imported_bo, HOSTILE_VA2,
	    HOSTILE_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &map2), EACCES, "write bind of read-only BO") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, imported_bo, HOSTILE_VA2,
	    HOSTILE_BO_BYTES, GDI_VM_PROT_READ, 0, &map2),
	    "read bind of read-only BO") != 0 ||
	    expect_errno(gfx_bo_export(render, imported_bo,
	    GDI_EXPORT_BO_RIGHTS, &objid, &reexport_fd), EACCES,
	    "re-export without export right") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, HOSTILE_VA2,
	    HOSTILE_BO_BYTES), "read bind unbind") != 0 ||
	    expect_ok(gfx_bo_destroy(render, imported_bo),
	    "destroy imported BO") != 0)
		goto out;
	imported_bo = 0;

	/*
	 * Imported delegation grants capabilities explicitly but cannot be
	 * re-exported without the export right and cannot be revoked by a
	 * non-creator.  The creator revokes it after the ready handshake.
	 */
	if (expect_ok(gfx_accel_delegation_import(render,
	    GDI_EXPORT_RIGHT_DELEGATE | GDI_EXPORT_RIGHT_IMPORT,
	    delegation_fd, &oid, &rights, &imported_del),
	    "delegation import") != 0 ||
	    expect_errno(gfx_accel_delegation_revoke(render, imported_del,
	    &dq), EACCES, "non-creator delegation revoke") != 0 ||
	    expect_errno(gfx_accel_delegation_export(render, imported_del,
	    GDI_EXPORT_DELEGATION_RIGHTS, &objid, &reexport_fd), EACCES,
	    "delegation re-export without export right") != 0 ||
	    expect_ok(gfx_queue_create(render, 0, 1, 2, &qc),
	    "delegated high priority queue") != 0)
		goto out;
	(void) gfx_queue_destroy(render, qc.gqc_handle);
	qc.gqc_handle = 0;
	if (expect_errno(gfx_accel_reset(render, GDI_RESET_FLAG_TEST_FAIL),
	    EIO, "delegated reset capability") != 0 ||
	    expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "delegated reset recovery") != 0)
		goto out;

	byte = 'R';
	if (write(ready_fd, &byte, 1) != 1)
		goto out;
	if (read(go_fd, &byte, 1) != 1)
		goto out;

	if (expect_errno(gfx_queue_create(render, 0, 1, 2, &qc), EACCES,
	    "revoked high priority queue") != 0 ||
	    expect_errno(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    EACCES, "revoked reset") != 0 ||
	    expect_ok(gfx_accel_delegation_destroy(render, imported_del),
	    "destroy imported delegation") != 0)
		goto out;
	imported_del = 0;
	rc = EXIT_SUCCESS;
out:
	if (imported_del != 0 && render >= 0)
		(void) gfx_accel_delegation_destroy(render, imported_del);
	if (imported_bo != 0 && render >= 0)
		(void) gfx_bo_destroy(render, imported_bo);
	if (queue != 0 && render >= 0)
		(void) gfx_queue_destroy(render, queue);
	if (vm != 0 && render >= 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0 && render >= 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (render2 >= 0)
		(void) close(render2);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_bo_create_t bo;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_delegation_t dq;
	uint32_t oid = 0;
	uint32_t objid = 0;
	int bo_fd = -1;
	int delegation_fd = -1;
	int ready_pipe[2] = { -1, -1 };
	int go_pipe[2] = { -1, -1 };
	int display = -1;
	int render = -1;
	pid_t pid;
	char byte;
	int status;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&dq, 0, sizeof (dq));
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;

	if (expect_ok(gfx_bo_create(render, HOSTILE_BO_BYTES, NULL, 0, &bo),
	    "parent BO create") != 0 ||
	    expect_ok(gfx_bo_export(render, bo.gbc_handle,
	    GDI_EXPORT_RIGHT_READ | GDI_EXPORT_RIGHT_IMPORT, &oid,
	    &bo_fd), "parent restricted BO export") != 0 ||
	    expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET | GDI_DELEGATION_CAP_HIGH_PRIORITY,
	    &dlg), "parent delegation create") != 0 ||
	    expect_ok(gfx_accel_delegation_export(render, dlg.gdlg_handle,
	    GDI_EXPORT_RIGHT_DELEGATE | GDI_EXPORT_RIGHT_IMPORT, &objid,
	    &delegation_fd), "parent restricted delegation export") != 0)
		goto out;

	if (pipe(ready_pipe) != 0 || pipe(go_pipe) != 0) {
		(void) fprintf(stderr, "pipe: %s\n", strerror(errno));
		goto out;
	}
	pid = fork();
	if (pid < 0) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid == 0) {
		(void) close(ready_pipe[0]);
		(void) close(go_pipe[1]);
		(void) close(display);
		(void) close(render);
		if (geteuid() == 0) {
			(void) setgid(65534);
			if (setuid(65534) != 0)
				_exit(20);
		}
		_exit(child_main(display_path, render_path, bo_fd,
		    delegation_fd, ready_pipe[1], go_pipe[0]));
	}
	(void) close(ready_pipe[1]);
	ready_pipe[1] = -1;
	(void) close(go_pipe[0]);
	go_pipe[0] = -1;
	if (read(ready_pipe[0], &byte, 1) != 1) {
		(void) fprintf(stderr, "hostile child readiness failed\n");
		goto wait_child;
	}
	if (expect_ok(gfx_accel_delegation_revoke(render, dlg.gdlg_handle,
	    &dq), "parent delegation revoke") != 0)
		goto wait_child;
	byte = 'G';
	if (write(go_pipe[1], &byte, 1) != 1)
		(void) fprintf(stderr, "hostile child go failed\n");
wait_child:
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "hostile child failed status=0x%x\n",
		    status);
		goto out;
	}
	(void) printf("gate-d-hostile: ok unpriv rights crossopen malformed\n");
	rc = EXIT_SUCCESS;
out:
	if (ready_pipe[0] >= 0)
		(void) close(ready_pipe[0]);
	if (ready_pipe[1] >= 0)
		(void) close(ready_pipe[1]);
	if (go_pipe[0] >= 0)
		(void) close(go_pipe[0]);
	if (go_pipe[1] >= 0)
		(void) close(go_pipe[1]);
	if (bo_fd >= 0)
		(void) close(bo_fd);
	if (delegation_fd >= 0)
		(void) close(delegation_fd);
	if (dlg.gdlg_handle != 0 && render >= 0)
		(void) gfx_accel_delegation_destroy(render, dlg.gdlg_handle);
	if (bo.gbc_handle != 0 && render >= 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
