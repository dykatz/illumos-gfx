/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F restricted igfx core BO job execution: map a core system-memory BO,
 * submit a job whose BO carries the CPU pattern, wait on the core completion
 * fence, and verify the GPU-written result by CPU readback.  Also verifies
 * that missing-BO and oversized-BO jobs fail closed.
 *
 * Requires the igfx driver attached with bringup_provider=1.  This is
 * restricted hardware-execution evidence, not unprivileged submission or
 * GPUVM isolation evidence.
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

#define	IGFX_TEST_BO_BYTES	8192ULL
#define	IGFX_TEST_MIN_BO_BYTES	4096ULL
#define	IGFX_TEST_MAX_BO_BYTES	(9ULL * 4096ULL)
#define	IGFX_TEST_BIG_BO_BYTES	(10ULL * 4096ULL)
#define	IGFX_TEST_VM_VA		0x001ff000ULL
#define	IGFX_TEST_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	IGFX_TEST_TIMEOUT_NS	(5ULL * 1000000000ULL)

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
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
}

static int
run_job(int fd, uint32_t bo_handle, uint64_t token)
{
	gfx_ioc_job_submit_t js;
	gfx_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), "job submit") != 0)
		return (-1);
	if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_TEST_TIMEOUT_NS), "job fence wait") != 0)
		goto out;
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "job query") != 0)
		goto out;
	if (jq.gjq_state != GFX_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "job state %u, expected COMPLETED\n",
		    jq.gjq_state);
		goto out;
	}
	rc = 0;
out:
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}

static int
run_vm_job(int fd, uint32_t vm_handle, uint32_t bo_handle, uint64_t token)
{
	gfx_ioc_job_submit_t js;
	gfx_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_vm_handle = vm_handle;
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), "vm job submit") != 0)
		return (-1);
	if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_TEST_TIMEOUT_NS), "vm job fence wait") != 0)
		goto out;
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "vm job query") != 0)
		goto out;
	if (jq.gjq_state != GFX_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "vm job state %u, expected COMPLETED\n",
		    jq.gjq_state);
		goto out;
	}
	rc = 0;
out:
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}

static int
run_rejected_job(int fd, uint32_t bo_handle, uint64_t token)
{
	gfx_ioc_job_submit_t js;
	gfx_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), "rejected job submit") != 0)
		return (-1);
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "rejected job query") != 0)
		goto out;
	if (jq.gjq_state != GFX_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "rejected job state %u, expected ERROR\n",
		    jq.gjq_state);
		goto out;
	}
	rc = 0;
out:
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gfx_ioc_bo_create_t bo;
	gfx_ioc_bo_create_t minbo;
	gfx_ioc_bo_create_t maxbo;
	gfx_ioc_bo_create_t big;
	gfx_ioc_vm_create_t vmc;
	uint32_t vm = 0;
	uint32_t vmap = 0;
	volatile uint32_t *words;
	void *map = MAP_FAILED;
	void *minmap = MAP_FAILED;
	void *maxmap = MAP_FAILED;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&minbo, 0, sizeof (minbo));
	(void) memset(&maxbo, 0, sizeof (maxbo));
	(void) memset(&big, 0, sizeof (big));
	(void) memset(&vmc, 0, sizeof (vmc));

	render = open_node(render_path);
	if (render < 0)
		goto out;

	if (expect_ok(gfx_bo_create(render, IGFX_TEST_BO_BYTES, NULL, 0,
	    &bo), "bo create") != 0)
		goto out;
	map = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		(void) fprintf(stderr, "mmap: %s\n", strerror(errno));
		goto out;
	}
	words = (volatile uint32_t *)map;

	words[0] = 0x5a5a1234U;
	words[1] = 0;
	__sync_synchronize();
	if (run_job(render, bo.gbc_handle, 1) != 0)
		goto out;
	if (words[1] != 0x5a5a1234U) {
		(void) fprintf(stderr,
		    "first job readback 0x%x, expected 0x5a5a1234\n",
		    words[1]);
		goto out;
	}

	words[0] = 0x12345678U;
	words[1] = 0;
	__sync_synchronize();
	if (run_job(render, bo.gbc_handle, 2) != 0)
		goto out;
	if (words[1] != 0x12345678U) {
		(void) fprintf(stderr,
		    "second job readback 0x%x, expected 0x12345678\n",
		    words[1]);
		goto out;
	}

	if (run_rejected_job(render, 0, 3) != 0)
		goto out;

	if (expect_ok(gfx_bo_create(render, IGFX_TEST_MIN_BO_BYTES, NULL, 0,
	    &minbo), "min bo create") != 0)
		goto out;
	minmap = mmap(NULL, (size_t)minbo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)minbo.gbc_mmap_offset);
	if (minmap == MAP_FAILED) {
		(void) fprintf(stderr, "min mmap: %s\n", strerror(errno));
		goto out;
	}
	words = (volatile uint32_t *)minmap;
	words[0] = 0x0badf00dU;
	words[1] = 0;
	__sync_synchronize();
	if (run_job(render, minbo.gbc_handle, 5) != 0)
		goto out;
	if (words[1] != 0x0badf00dU) {
		(void) fprintf(stderr,
		    "min bo readback 0x%x, expected 0xbadf00d\n",
		    words[1]);
		goto out;
	}

	/*
	 * PPGTT job path: bind a 2-page BO across a 2 MiB boundary and
	 * execute the batch using the GPU virtual address.
	 */
	if (expect_ok(gfx_vm_create(render, IGFX_TEST_VM_BYTES, &vmc),
	    "vm create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle,
	    IGFX_TEST_VM_VA, IGFX_TEST_BO_BYTES,
	    GFX_VM_PROT_READ | GFX_VM_PROT_WRITE, 0, &vmap),
	    "vm bind") != 0)
		goto out;
	words = (volatile uint32_t *)map;
	words[0] = 0x2468ace0U;
	words[1] = 0;
	__sync_synchronize();
	if (run_vm_job(render, vm, bo.gbc_handle, 7) != 0)
		goto out;
	if (words[1] != 0x2468ace0U) {
		(void) fprintf(stderr,
		    "vm job readback 0x%x, expected 0x2468ace0\n",
		    words[1]);
		goto out;
	}
	{
		gfx_ioc_job_submit_t js;

		(void) memset(&js, 0, sizeof (js));
		js.gjs_vm_handle = vm;
		js.gjs_bo_handle = minbo.gbc_handle;
		js.gjs_token = 8;
		if (gfx_job_submit(render, &js) != -1 ||
		    errno != ENOENT) {
			(void) fprintf(stderr,
			    "unbound vm job did not fail ENOENT\n");
			goto out;
		}
	}
	if (expect_ok(gfx_vm_unbind(render, vm, IGFX_TEST_VM_VA,
	    IGFX_TEST_BO_BYTES), "vm unbind") != 0)
		goto out;
	vmap = 0;
	if (expect_ok(gfx_vm_destroy(render, vm), "vm destroy") != 0)
		goto out;
	vm = 0;

	if (expect_ok(gfx_bo_create(render, IGFX_TEST_MAX_BO_BYTES, NULL, 0,
	    &maxbo), "max bo create") != 0)
		goto out;
	maxmap = mmap(NULL, (size_t)maxbo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)maxbo.gbc_mmap_offset);
	if (maxmap == MAP_FAILED) {
		(void) fprintf(stderr, "max mmap: %s\n", strerror(errno));
		goto out;
	}
	words = (volatile uint32_t *)maxmap;
	words[0] = 0x13579bdfU;
	words[1] = 0;
	__sync_synchronize();
	if (run_job(render, maxbo.gbc_handle, 6) != 0)
		goto out;
	if (words[1] != 0x13579bdfU) {
		(void) fprintf(stderr,
		    "max bo readback 0x%x, expected 0x13579bdf\n",
		    words[1]);
		goto out;
	}

	if (expect_ok(gfx_bo_create(render, IGFX_TEST_BIG_BO_BYTES, NULL, 0,
	    &big), "big bo create") != 0)
		goto out;
	if (run_rejected_job(render, big.gbc_handle, 4) != 0)
		goto out;
	(void) gfx_bo_destroy(render, big.gbc_handle);
	big.gbc_handle = 0;

	rc = EXIT_SUCCESS;
out:
	if (vm != 0 && render >= 0) {
		if (vmap != 0)
			(void) gfx_vm_unbind(render, vm, IGFX_TEST_VM_VA,
			    IGFX_TEST_BO_BYTES);
		(void) gfx_vm_destroy(render, vm);
	}
	if (maxmap != MAP_FAILED)
		(void) munmap(maxmap, (size_t)maxbo.gbc_alloc_size);
	if (minmap != MAP_FAILED)
		(void) munmap(minmap, (size_t)minbo.gbc_alloc_size);
	if (map != MAP_FAILED)
		(void) munmap(map, (size_t)bo.gbc_alloc_size);
	if (maxbo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, maxbo.gbc_handle);
	if (minbo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, minbo.gbc_handle);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	if (big.gbc_handle != 0)
		(void) gfx_bo_destroy(render, big.gbc_handle);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
