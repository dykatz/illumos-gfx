/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D accelerator VM transactions: create/bind/unbind/replace/query/
 * destroy, validation and negative cases, rights, aliased BOs, VA reuse,
 * mapping limits, provider-role rejection on display nodes, lifetime and
 * accounting baselines, and concurrent bind/unbind contention.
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
#include <libgfx.h>

static long page_size;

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
accounting(int fd, uint64_t *client, uint64_t *global)
{
	gfx_ioc_bo_accounting_t acct;

	if (gfx_bo_accounting(fd, "vgfx-core0", &acct) != 0)
		return (-1);
	if (client != NULL)
		*client = acct.gbz_client_bytes;
	if (global != NULL)
		*global = acct.gbz_global_bytes;
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gfx_ioc_vm_create_t vmc;
	gfx_ioc_vm_query_t vmq;
	gfx_ioc_bo_create_t bo1;
	gfx_ioc_bo_create_t bo2;
	gfx_ioc_bo_create_t bo_ro;
	gfx_ioc_bo_create_t bo_small;
	gfx_ioc_bo_create_t bo;
	gfx_ioc_bo_create_t bo_alt;
	uint32_t vm = 0;
	uint32_t vm2 = 0;
	uint32_t vm3 = 0;
	uint32_t vm_big = 0;
	uint32_t vm_c = 0;
	uint32_t map = 0;
	uint32_t i;
	uint64_t base = 0;
	uint64_t before8 = 0;
	uint64_t cur = 0;
	uint64_t global_base = 0;
	uint64_t global_cur = 0;
	int display = -1;
	int render = -1;
	int render2 = -1;
	int pid1 = -1;
	int pid2 = -1;
	int status;
	int rc = EXIT_FAILURE;

	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&bo1, 0, sizeof (bo1));
	(void) memset(&bo2, 0, sizeof (bo2));
	(void) memset(&bo_ro, 0, sizeof (bo_ro));
	(void) memset(&bo_small, 0, sizeof (bo_small));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&bo_alt, 0, sizeof (bo_alt));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (accounting(render, &base, &global_base) != 0)
		goto out;

	/* 1. Accelerator-only role gating on display nodes. */
	if (expect_errno(gfx_vm_create(display, (uint64_t)page_size * 16,
	    &vmc), ENOTTY, "display VM create") != 0)
		goto out;
	{
		gfx_ioc_vm_bind_t vb;
		gfx_ioc_vm_unbind_t vu;
		gfx_ioc_vm_query_t vq;
		gfx_ioc_vm_destroy_t vd;

		(void) memset(&vb, 0, sizeof (vb));
		vb.gvb_size = sizeof (vb);
		vb.gvb_version = GFX_VM_VERSION;
		vb.gvb_prot = GFX_VM_PROT_READ;
		vb.gvb_length = page_size;
		(void) memset(&vu, 0, sizeof (vu));
		vu.gvu_size = sizeof (vu);
		vu.gvu_version = GFX_VM_VERSION;
		vu.gvu_length = page_size;
		(void) memset(&vq, 0, sizeof (vq));
		vq.gvq_size = sizeof (vq);
		vq.gvq_version = GFX_VM_VERSION;
		(void) memset(&vd, 0, sizeof (vd));
		vd.gvd_size = sizeof (vd);
		vd.gvd_version = GFX_VM_VERSION;
		if (expect_errno(ioctl(display, GFX_IOC_VM_BIND, &vb),
		    ENOTTY, "display VM bind") != 0 ||
		    expect_errno(ioctl(display, GFX_IOC_VM_UNBIND, &vu),
		    ENOTTY, "display VM unbind") != 0 ||
		    expect_errno(ioctl(display, GFX_IOC_VM_QUERY, &vq),
		    ENOTTY, "display VM query") != 0 ||
		    expect_errno(ioctl(display, GFX_IOC_VM_DESTROY, &vd),
		    ENOTTY, "display VM destroy") != 0)
			goto out;
	}

	/* 2. VM create validation. */
	if (expect_errno(gfx_vm_create(render, 0, &vmc), EINVAL,
	    "zero VA size") != 0 ||
	    expect_errno(gfx_vm_create(render, (uint64_t)page_size + 1, &vmc),
	    EINVAL, "unaligned VA size") != 0 ||
	    expect_errno(gfx_vm_create(render, GFX_VM_MAX_VA_SIZE * 2, &vmc),
	    EINVAL, "oversized VA size") != 0)
		goto out;

	/* 3. Bind, overlap, replace and unbind. */
	if (expect_ok(gfx_bo_create(render, (uint64_t)page_size * 2,
	    "vgfx-core0", GFX_EXPORT_BO_RIGHTS, &bo1), "create bo1") != 0 ||
	    expect_ok(gfx_bo_create(render, (uint64_t)page_size * 2,
	    "vgfx-core0", GFX_EXPORT_BO_RIGHTS, &bo2), "create bo2") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 64, &vmc),
	    "create VM") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo1.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
	    GFX_VM_PROT_READ | GFX_VM_PROT_WRITE, 0, &map), "bind bo1") != 0 ||
	    expect_ok(gfx_vm_query(render, vm, &vmq), "query VM") != 0) {
		goto out;
	}
	if (vmq.gvq_mappings != 1 ||
	    vmq.gvq_bound_bytes != (uint64_t)page_size * 2 ||
	    vmq.gvq_va_size != (uint64_t)page_size * 64) {
		(void) fprintf(stderr, "VM bind accounting mismatch\n");
		goto out;
	}
	if (expect_errno(gfx_vm_bind(render, vm, bo1.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
	    GFX_VM_PROT_READ, 0, &map), EEXIST, "duplicate bind") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 5, (uint64_t)page_size,
	    GFX_VM_PROT_READ, 0, &map), EEXIST, "partial overlap") != 0)
		goto out;
	if (expect_ok(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
	    GFX_VM_PROT_READ | GFX_VM_PROT_WRITE, GFX_VM_BIND_REPLACE,
	    &map), "replace bind") != 0 ||
	    expect_ok(gfx_vm_query(render, vm, &vmq), "query VM") != 0 ||
	    vmq.gvq_mappings != 1) {
		(void) fprintf(stderr, "replace bind accounting mismatch\n");
		goto out;
	}

	/* 4. Validation failures. */
	if (expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 4 + 1, (uint64_t)page_size,
	    GFX_VM_PROT_READ, 0, &map), EINVAL, "unaligned VA") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size + 1,
	    GFX_VM_PROT_READ, 0, &map), EINVAL, "unaligned length") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size,
	    GFX_VM_PROT_NONE, 0, &map), EINVAL, "zero prot") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 4, 0, GFX_VM_PROT_READ, 0, &map), EINVAL,
	    "zero length") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 16, (uint64_t)page_size * 3,
	    GFX_VM_PROT_READ, 0, &map), EINVAL, "length beyond BO") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 64, (uint64_t)page_size,
	    GFX_VM_PROT_READ, 0, &map), EINVAL, "VA beyond VM") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm + 100, bo2.gbc_handle,
	    (uint64_t)page_size * 16, (uint64_t)page_size,
	    GFX_VM_PROT_READ, 0, &map), EBADF, "bad VM handle") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo2.gbc_handle + 100,
	    (uint64_t)page_size * 16, (uint64_t)page_size,
	    GFX_VM_PROT_READ, 0, &map), EBADF, "bad BO handle") != 0)
		goto out;

	/* Read-only BO rejects writable bind; read bind succeeds. */
	if (expect_ok(gfx_bo_create(render, page_size, "vgfx-core0",
	    GFX_EXPORT_RIGHT_READ, &bo_ro), "create ro BO") != 0 ||
	    expect_errno(gfx_vm_bind(render, vm, bo_ro.gbc_handle,
	    (uint64_t)page_size * 16, page_size, GFX_VM_PROT_WRITE, 0, &map),
	    EACCES, "write bind to read-only BO") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, bo_ro.gbc_handle,
	    (uint64_t)page_size * 16, page_size, GFX_VM_PROT_READ, 0, &map),
	    "read bind to read-only BO") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, (uint64_t)page_size * 16,
	    page_size), "unbind ro BO") != 0)
		goto out;

	/* Replace with partial overlap removes the whole overlapped mapping. */
	if (expect_ok(gfx_vm_bind(render, vm, bo1.gbc_handle,
	    (uint64_t)page_size * 8, (uint64_t)page_size * 2,
	    GFX_VM_PROT_READ, 0, &map), "bind at 8") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 9, page_size, GFX_VM_PROT_READ,
	    GFX_VM_BIND_REPLACE, &map), "partial replace") != 0 ||
	    expect_ok(gfx_vm_query(render, vm, &vmq), "query VM") != 0 ||
	    vmq.gvq_mappings != 2 ||
	    vmq.gvq_bound_bytes != (uint64_t)page_size * 3) {
		(void) fprintf(stderr, "partial replace accounting mismatch\n");
		goto out;
	}
	if (expect_errno(gfx_vm_unbind(render, vm, (uint64_t)page_size * 10,
	    page_size), ENOENT, "unbind absent range") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, (uint64_t)page_size * 4,
	    (uint64_t)page_size * 2), "unbind first") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, (uint64_t)page_size * 9,
	    page_size), "unbind replaced") != 0 ||
	    expect_ok(gfx_vm_query(render, vm, &vmq), "query VM") != 0 ||
	    vmq.gvq_mappings != 0 || vmq.gvq_bound_bytes != 0) {
		(void) fprintf(stderr, "unbind accounting mismatch\n");
		goto out;
	}

	/* 5. VA reuse: unbind permits rebinding the same VA to another BO. */
	if (expect_ok(gfx_vm_bind(render, vm, bo1.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
	    GFX_VM_PROT_READ, 0, &map), "bind bo1") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, (uint64_t)page_size * 4,
	    (uint64_t)page_size * 2), "unbind bo1") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, bo2.gbc_handle,
	    (uint64_t)page_size * 4, (uint64_t)page_size * 2,
	    GFX_VM_PROT_WRITE, 0, &map), "rebind bo2 at same VA") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, (uint64_t)page_size * 4,
	    (uint64_t)page_size * 2), "unbind bo2") != 0)
		goto out;

	/* 6. Aliased BOs bound at distinct VAs. */
	if (expect_ok(gfx_vm_bind(render, vm, bo1.gbc_handle, 0,
	    (uint64_t)page_size * 2, GFX_VM_PROT_READ, 0, &map), "alias 1") !=
	    0 ||
	    expect_ok(gfx_vm_bind(render, vm, bo1.gbc_handle,
	    (uint64_t)page_size * 16, (uint64_t)page_size * 2,
	    GFX_VM_PROT_READ, 0, &map), "alias 2") != 0 ||
	    expect_ok(gfx_vm_query(render, vm, &vmq), "query VM") != 0 ||
	    vmq.gvq_mappings != 2 ||
	    vmq.gvq_bound_bytes != (uint64_t)page_size * 4) {
		(void) fprintf(stderr, "alias accounting mismatch\n");
		goto out;
	}
	if (expect_ok(gfx_vm_unbind(render, vm, 0, (uint64_t)page_size * 2),
	    "unbind alias 1") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, (uint64_t)page_size * 16,
	    (uint64_t)page_size * 2), "unbind alias 2") != 0)
		goto out;

	/* 7. Mapping limit: 64 mappings, 65th fails ENOSPC. */
	if (expect_ok(gfx_bo_create(render, page_size, "vgfx-core0",
	    GFX_EXPORT_BO_RIGHTS, &bo_small), "create small BO") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 128, &vmc),
	    "create big VM") != 0)
		goto out;
	vm_big = vmc.gvc_handle;
	for (i = 0; i < GFX_VM_MAX_MAPPINGS; i++) {
		if (expect_ok(gfx_vm_bind(render, vm_big, bo_small.gbc_handle,
		    (uint64_t)i * page_size, page_size, GFX_VM_PROT_READ, 0,
		    &map), "fill mapping") != 0)
			goto out;
	}
	if (expect_errno(gfx_vm_bind(render, vm_big, bo_small.gbc_handle,
	    (uint64_t)GFX_VM_MAX_MAPPINGS * page_size, page_size,
	    GFX_VM_PROT_READ, 0, &map), ENOSPC, "mapping limit") != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm_big, 0,
	    (uint64_t)GFX_VM_MAX_MAPPINGS * page_size), "unbind all") != 0 ||
	    expect_ok(gfx_vm_query(render, vm_big, &vmq), "query big VM") !=
	    0 || vmq.gvq_mappings != 0) {
		goto out;
	}
	(void) gfx_vm_destroy(render, vm_big);
	vm_big = 0;

	/* 8. Lifetime: VM binding pins BO storage until VM release. */
	if (accounting(render, &before8, NULL) != 0 ||
	    expect_ok(gfx_bo_create(render, (uint64_t)page_size * 2,
	    "vgfx-core0", GFX_EXPORT_BO_RIGHTS, &bo), "create bo") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 16, &vmc),
	    "create vm2") != 0)
		goto out;
	vm2 = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm2, bo.gbc_handle, 0,
	    (uint64_t)page_size * 2, GFX_VM_PROT_READ, 0, &map), "bind") != 0 ||
	    expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
	    "destroy bo handle") != 0)
		goto out;
	bo.gbc_handle = 0;
	if (accounting(render, &cur, NULL) != 0 ||
	    cur != before8 + (uint64_t)page_size * 2) {
		(void) fprintf(stderr,
		    "VM binding did not pin BO accounting\n");
		goto out;
	}
	if (expect_ok(gfx_vm_destroy(render, vm2), "destroy vm2") != 0)
		goto out;
	vm2 = 0;
	if (accounting(render, &cur, NULL) != 0 || cur != before8) {
		(void) fprintf(stderr, "VM release did not drop BO charge\n");
		goto out;
	}

	/* 9. Open close releases VM bindings and BO charges. */
	render2 = open_node(render_path);
	if (render2 < 0)
		goto out;
	if (accounting(render, NULL, &global_base) != 0 ||
	    expect_ok(gfx_bo_create(render2, (uint64_t)page_size * 2,
	    "vgfx-core0", GFX_EXPORT_BO_RIGHTS, &bo), "create bo2") != 0 ||
	    expect_ok(gfx_vm_create(render2, (uint64_t)page_size * 16, &vmc),
	    "create vm3") != 0 ||
	    expect_ok(gfx_vm_bind(render2, vmc.gvc_handle, bo.gbc_handle, 0,
	    (uint64_t)page_size * 2, GFX_VM_PROT_READ, 0, &map), "bind") != 0)
		goto out;
	vm3 = vmc.gvc_handle;
	(void) close(render2);
	render2 = -1;
	vm3 = 0;
	bo.gbc_handle = 0;
	if (accounting(render, NULL, &global_cur) != 0 ||
	    global_cur != global_base) {
		(void) fprintf(stderr,
		    "open close did not release VM/BO charges\n");
		goto out;
	}

	/* 10. Concurrent bind/unbind contention on one VM and BO. */
	if (expect_ok(gfx_bo_create(render, page_size, "vgfx-core0",
	    GFX_EXPORT_BO_RIGHTS, &bo), "create contention BO") != 0 ||
	    expect_ok(gfx_vm_create(render, (uint64_t)page_size * 64, &vmc),
	    "create contention VM") != 0)
		goto out;
	vm_c = vmc.gvc_handle;
	pid1 = fork();
	if (pid1 == -1) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid1 == 0) {
		uint32_t iter;
		uint32_t m;

		for (iter = 0; iter < 200; iter++) {
			uint64_t va = (uint64_t)(iter % 16) * page_size;

			if (gfx_vm_bind(render, vm_c, bo.gbc_handle, va,
			    page_size, GFX_VM_PROT_READ, 0, &m) != 0 ||
			    gfx_vm_unbind(render, vm_c, va, page_size) != 0)
				_exit(EXIT_FAILURE);
		}
		_exit(EXIT_SUCCESS);
	}
	pid2 = fork();
	if (pid2 == -1) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid2 == 0) {
		uint32_t iter;
		uint32_t m;

		for (iter = 0; iter < 200; iter++) {
			uint64_t va = (uint64_t)(32 + (iter % 16)) * page_size;

			if (gfx_vm_bind(render, vm_c, bo.gbc_handle, va,
			    page_size, GFX_VM_PROT_READ, 0, &m) != 0 ||
			    gfx_vm_unbind(render, vm_c, va, page_size) != 0)
				_exit(EXIT_FAILURE);
		}
		_exit(EXIT_SUCCESS);
	}
	if (waitpid(pid1, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != EXIT_SUCCESS) {
		(void) fprintf(stderr, "bind/unbind child 1 failed\n");
		goto out;
	}
	pid1 = -1;
	if (waitpid(pid2, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != EXIT_SUCCESS) {
		(void) fprintf(stderr, "bind/unbind child 2 failed\n");
		goto out;
	}
	pid2 = -1;
	if (expect_ok(gfx_vm_query(render, vm_c, &vmq),
	    "query contention VM") != 0 || vmq.gvq_mappings != 0) {
		(void) fprintf(stderr, "contention left mappings behind\n");
		goto out;
	}
	if (expect_ok(gfx_vm_destroy(render, vm_c), "destroy contention VM") !=
	    0)
		goto out;
	vm_c = 0;
	if (expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
	    "destroy contention BO") != 0)
		goto out;
	bo.gbc_handle = 0;

	/* Cleanup remaining handles and verify accounting baseline. */
	if (expect_ok(gfx_vm_destroy(render, vm), "destroy VM") != 0)
		goto out;
	vm = 0;
	if (expect_ok(gfx_bo_destroy(render, bo1.gbc_handle), "destroy bo1") !=
	    0 || expect_ok(gfx_bo_destroy(render, bo2.gbc_handle),
	    "destroy bo2") != 0 ||
	    expect_ok(gfx_bo_destroy(render, bo_ro.gbc_handle),
	    "destroy bo_ro") != 0 ||
	    expect_ok(gfx_bo_destroy(render, bo_small.gbc_handle),
	    "destroy bo_small") != 0)
		goto out;
	bo1.gbc_handle = 0;
	bo2.gbc_handle = 0;
	bo_ro.gbc_handle = 0;
	bo_small.gbc_handle = 0;
	if (accounting(render, &cur, NULL) != 0 || cur != base) {
		(void) fprintf(stderr,
		    "accounting did not return to baseline\n");
		goto out;
	}

	(void) printf("gate-d-vm: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (pid1 > 0)
		(void) waitpid(pid1, &status, 0);
	if (pid2 > 0)
		(void) waitpid(pid2, &status, 0);
	if (vm_c != 0)
		(void) gfx_vm_destroy(render, vm_c);
	if (vm_big != 0)
		(void) gfx_vm_destroy(render, vm_big);
	if (vm3 != 0)
		(void) gfx_vm_destroy(render, vm3);
	if (vm2 != 0)
		(void) gfx_vm_destroy(render, vm2);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo_alt.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo_alt.gbc_handle);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (bo_small.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo_small.gbc_handle);
	if (bo_ro.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo_ro.gbc_handle);
	if (bo2.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo2.gbc_handle);
	if (bo1.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo1.gbc_handle);
	if (render2 >= 0)
		(void) close(render2);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
