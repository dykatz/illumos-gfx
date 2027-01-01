/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx GPUVM boundary and failure matrix: provider DMA/PTE allocation
 * failure rollback, mapping across a 2 MiB PDE boundary, high-VA mapping,
 * per-VM mapping limit and replace-at-limit, stale handle rejection and
 * cross-open handle rejection.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

#define	GM_BO_BYTES	8192ULL
#define	GM_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	GM_VA		0x00200000ULL
#define	GM_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	GM_DMA_FAIL_MAGIC	0x1f2e3d50U
#define	GM_PTE_FAIL_MAGIC	0x1f2e3d51U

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
run_job(int fd, uint32_t vm, uint32_t bo, uint64_t token,
    volatile uint32_t *words, uint32_t pattern)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&jq, 0, sizeof (jq));
	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_token = token;
	if (expect_ok(gdi_job_submit(fd, &js), "job submit") != 0)
		return (-1);
	if (expect_ok(gdi_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    GM_TIMEOUT_NS), "job fence") != 0 ||
	    expect_ok(gdi_job_query(fd, js.gjs_job_handle, &jq),
	    "job query") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED ||
	    words[1] != pattern) {
		(void) fprintf(stderr, "job state=%u readback=0x%x "
		    "expected=0x%x\n", jq.gjq_state, words[1], pattern);
		goto out;
	}
	rc = 0;
out:
	(void) gdi_job_destroy(fd, js.gjs_job_handle);
	(void) gdi_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_create_t bo9;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_create_t vmc_big;
	gdi_ioc_vm_query_t vmq;
	volatile uint32_t *words = NULL;
	volatile uint32_t *words9 = NULL;
	uint32_t vm = 0;
	uint32_t vm_big = 0;
	uint32_t map = 0;
	uint32_t i;
	int render = -1;
	int render2 = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&bo9, 0, sizeof (bo9));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&vmc_big, 0, sizeof (vmc_big));
	(void) memset(&vmq, 0, sizeof (vmq));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gdi_bo_create(render, GM_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		(void) fprintf(stderr, "mmap: %s\n", strerror(errno));
		goto out;
	}
	if (expect_ok(gdi_vm_create(render, GM_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle, GM_VA,
	    GM_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "initial bind") != 0)
		goto out;

	/* Provider DMA allocation failure leaves core state unchanged. */
	words[0] = GM_DMA_FAIL_MAGIC;
	words[1] = 0;
	if (expect_errno(gdi_vm_bind(render, vm, bo.gbc_handle, 0x00300000,
	    GM_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    ENOMEM, "DMA fail bind") != 0 ||
	    expect_ok(gdi_vm_query(render, vm, &vmq),
	    "query after DMA fail") != 0 ||
	    vmq.gvq_mappings != 1)
		goto out;
	words[0] = 0x11111111U;
	words[1] = 0;
	if (expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle, 0x00300000,
	    GM_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "bind after DMA fail") != 0 ||
	    expect_ok(gdi_vm_unbind(render, vm, 0x00300000, GM_BO_BYTES),
	    "unbind after DMA fail") != 0)
		goto out;

	/* Provider PTE allocation failure rolls back newly created PT. */
	words[0] = GM_PTE_FAIL_MAGIC;
	words[1] = 0;
	if (expect_errno(gdi_vm_bind(render, vm, bo.gbc_handle, 0x00100000,
	    GM_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    ENOMEM, "PTE fail bind") != 0 ||
	    expect_ok(gdi_vm_query(render, vm, &vmq),
	    "query after PTE fail") != 0 ||
	    vmq.gvq_mappings != 1)
		goto out;
	words[0] = 0x22222222U;
	words[1] = 0;
	if (expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle, 0x00100000,
	    GM_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "bind after PTE fail") != 0 ||
	    expect_ok(gdi_vm_unbind(render, vm, 0x00100000, GM_BO_BYTES),
	    "unbind after PTE fail") != 0)
		goto out;

	if (expect_ok(gdi_vm_unbind(render, vm, GM_VA, GM_BO_BYTES),
	    "unbind initial mapping") != 0)
		goto out;

	/* 9-page mapping crossing a 2 MiB PDE boundary. */
	if (expect_ok(gdi_bo_create(render, 9ULL * 4096ULL, NULL, 0, &bo9),
	    "9-page BO") != 0)
		goto out;
	words9 = mmap(NULL, (size_t)bo9.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo9.gbc_mmap_offset);
	if (words9 == MAP_FAILED) {
		words9 = NULL;
		(void) fprintf(stderr, "mmap9: %s\n", strerror(errno));
		goto out;
	}
	if (expect_ok(gdi_vm_bind(render, vm, bo9.gbc_handle, 0x001ff000,
	    9ULL * 4096ULL, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "PDE-cross bind") != 0 ||
	    run_job(render, vm, bo9.gbc_handle, 0x7001, words9,
	    0x1234abcdU) != 0 ||
	    expect_ok(gdi_vm_unbind(render, vm, 0x001ff000, 9ULL * 4096ULL),
	    "PDE-cross unbind") != 0)
		goto out;

	/* High-VA mapping near the 1 GiB PPGTT limit. */
	if (expect_ok(gdi_vm_create(render, GDI_VM_MAX_VA_SIZE, &vmc_big),
	    "big VM create") != 0)
		goto out;
	vm_big = vmc_big.gvc_handle;
	if (expect_ok(gdi_vm_bind(render, vm_big, bo.gbc_handle,
	    0x3ff00000ULL, GM_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "high VA bind") != 0 ||
	    run_job(render, vm_big, bo.gbc_handle, 0x7002, words,
	    0x55aa33ccU) != 0 ||
	    expect_ok(gdi_vm_unbind(render, vm_big, 0x3ff00000ULL,
	    GM_BO_BYTES), "high VA unbind") != 0)
		goto out;

	/* Mapping limit and replace-at-limit. */
	for (i = 0; i < GDI_VM_MAX_MAPPINGS; i++) {
		if (expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle,
		    (uint64_t)i * 4096ULL, 4096ULL,
		    GDI_VM_PROT_READ, 0, &map), "fill mapping limit") != 0)
			goto out;
	}
	if (expect_errno(gdi_vm_bind(render, vm, bo.gbc_handle,
	    GDI_VM_MAX_MAPPINGS * 4096ULL, 4096ULL, GDI_VM_PROT_READ, 0,
	    &map), ENOSPC, "mapping limit") != 0 ||
	    expect_ok(gdi_vm_bind(render, vm, bo.gbc_handle, 0, 4096ULL,
	    GDI_VM_PROT_READ, GDI_VM_BIND_REPLACE, &map),
	    "replace at limit") != 0 ||
	    expect_ok(gdi_vm_query(render, vm, &vmq),
	    "query at limit") != 0 ||
	    vmq.gvq_mappings != GDI_VM_MAX_MAPPINGS)
		goto out;

	/* Cross-open handle rejection and stale handle after destroy. */
	render2 = open_node(render_path);
	if (render2 < 0 ||
	    expect_errno(gdi_vm_bind(render2, vm, bo.gbc_handle, 0,
	    4096ULL, GDI_VM_PROT_READ, 0, &map), EBADF,
	    "cross-open VM handle") != 0 ||
	    expect_errno(gdi_vm_destroy(render2, vm), EBADF,
	    "cross-open destroy") != 0)
		goto out;
	if (expect_ok(gdi_vm_destroy(render, vm), "destroy VM") != 0)
		goto out;
	vm = 0;
	if (expect_errno(gdi_vm_query(render, vmc.gvc_handle, &vmq), EBADF,
	    "stale VM handle") != 0)
		goto out;

	(void) printf("gate-f-igfx-gpuvm-matrix: ok boundary fault limit "
	    "stale\n");
	rc = EXIT_SUCCESS;
out:
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (words9 != NULL)
		(void) munmap((void *)words9, (size_t)bo9.gbc_alloc_size);
	if (vm_big != 0)
		(void) gdi_vm_destroy(render, vm_big);
	if (vm != 0)
		(void) gdi_vm_destroy(render, vm);
	if (bo9.gbc_handle != 0)
		(void) gdi_bo_destroy(render, bo9.gbc_handle);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(render, bo.gbc_handle);
	if (render2 >= 0)
		(void) close(render2);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
