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
 * that missing-BO and oversized-BO jobs fail closed, and exercises persistent
 * per-VM PPGTT mappings (multiple mappings, replace, unbind/reuse, read-only
 * rejection, unmap while a job is pending, role-scoped reset failure,
 * wedged-role rejection and reset recovery, plus VM hardening coverage
 * (aliasing, multi-VM lifetime, rejected oversized mapping rollback and VM
 * handle destruction while a dependent job is pending).
 *
 * Requires the igfx driver attached with bringup_provider=1.  This is
 * restricted hardware-execution evidence, not unprivileged submission or
 * full GPUVM isolation/fault-containment evidence.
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
#define	IGFX_TEST_VM_VA2	0x00300000ULL
#define	IGFX_TEST_VM_VA3	0x00100000ULL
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
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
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
	if (jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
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
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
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
	if (jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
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
run_vm_job_error(int fd, uint32_t vm_handle, uint32_t bo_handle,
    uint64_t token)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_vm_handle = vm_handle;
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), "error vm job submit") != 0)
		return (-1);
	if (gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_TEST_TIMEOUT_NS) != -1 || errno != EIO) {
		(void) fprintf(stderr, "error vm job fence did not fail EIO\n");
		goto out;
	}
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "error vm job query") != 0)
		goto out;
	if (jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "error vm job state %u, expected ERROR\n",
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
run_pending_unbind_job(int fd, uint32_t vm_handle, uint32_t bo_handle,
    uint64_t token, uint64_t va, uint64_t length)
{
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	uint32_t dep = 0;
	int rc = -1;

	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(&js, 0, sizeof (js));
	if (expect_ok(gfx_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "create pending job dependency") != 0)
		return (-1);
	dep = sc.gsc_handle;
	js.gjs_vm_handle = vm_handle;
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = token;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = dep;
	if (expect_ok(gfx_job_submit(fd, &js), "pending vm job submit") != 0)
		goto out;
	if (js.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "pending vm job state %u\n",
		    js.gjs_state);
		goto out_job;
	}
	if (expect_ok(gfx_vm_unbind(fd, vm_handle, va, length),
	    "unbind while job pending") != 0)
		goto out_job;
	if (expect_ok(gfx_sync_signal(fd, dep, 0), "signal pending dep") != 0)
		goto out_job;
	if (gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_TEST_TIMEOUT_NS) != -1 || errno != EIO) {
		(void) fprintf(stderr,
		    "pending vm job after unbind did not fail EIO\n");
		goto out_job;
	}
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "pending vm job query") != 0)
		goto out_job;
	if (jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "pending vm job state %u, expected ERROR\n",
		    jq.gjq_state);
		goto out_job;
	}
	rc = 0;
out_job:
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
out:
	if (dep != 0)
		(void) gfx_sync_destroy(fd, dep);
	return (rc);
}

static int run_rejected_job(int, uint32_t, uint64_t);

static int
run_vm_hardening_test(int fd, uint32_t bo_handle, uint32_t minbo_handle,
    volatile uint32_t *bomap, volatile uint32_t *minmap)
{
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_submit_t pj;
	gdi_ioc_job_query_t jq;
	gdi_ioc_bo_create_t rejectbo;
	uint32_t vma = 0;
	uint32_t vmb = 0;
	uint32_t vmap = 0;
	uint32_t dep = 0;
	int rc = -1;

	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&vmq, 0, sizeof (vmq));
	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(&pj, 0, sizeof (pj));
	(void) memset(&jq, 0, sizeof (jq));
	(void) memset(&rejectbo, 0, sizeof (rejectbo));

	if (expect_ok(gfx_vm_create(fd, IGFX_TEST_VM_BYTES, &vmc),
	    "hardening vm A create") != 0)
		return (-1);
	vma = vmc.gvc_handle;
	if (expect_ok(gfx_vm_create(fd, IGFX_TEST_VM_BYTES, &vmc),
	    "hardening vm B create") != 0)
		goto out;
	vmb = vmc.gvc_handle;

	/* Alias one BO at two VAs; unbind one and use the other. */
	if (expect_ok(gfx_vm_bind(fd, vma, bo_handle, IGFX_TEST_VM_VA,
	    IGFX_TEST_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &vmap), "alias bind 1") != 0 ||
	    expect_ok(gfx_vm_bind(fd, vma, bo_handle, IGFX_TEST_VM_VA3,
	    IGFX_TEST_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &vmap), "alias bind 2") != 0 ||
	    expect_ok(gfx_vm_query(fd, vma, &vmq), "alias query") != 0 ||
	    vmq.gvq_mappings != 2) {
		(void) fprintf(stderr, "alias mapping count mismatch\n");
		goto out;
	}
	bomap[0] = 0x1234abcdU;
	bomap[1] = 0;
	__sync_synchronize();
	if (run_vm_job(fd, vma, bo_handle, 30) != 0)
		goto out;
	if (bomap[1] != 0x1234abcdU) {
		(void) fprintf(stderr,
		    "alias job readback 0x%x, expected 0x1234abcd\n",
		    bomap[1]);
		goto out;
	}
	if (expect_ok(gfx_vm_unbind(fd, vma, IGFX_TEST_VM_VA,
	    IGFX_TEST_BO_BYTES), "alias unbind 1") != 0 ||
	    expect_ok(gfx_vm_query(fd, vma, &vmq), "alias query 2") != 0 ||
	    vmq.gvq_mappings != 1) {
		(void) fprintf(stderr, "alias unbind count mismatch\n");
		goto out;
	}
	bomap[0] = 0x5678ef01U;
	bomap[1] = 0;
	__sync_synchronize();
	if (run_vm_job(fd, vma, bo_handle, 31) != 0)
		goto out;
	if (bomap[1] != 0x5678ef01U) {
		(void) fprintf(stderr,
		    "remaining alias readback 0x%x, expected 0x5678ef01\n",
		    bomap[1]);
		goto out;
	}

	/*
	 * Oversized provider mapping must fail and leave core mapping intact.
	 */
	if (expect_ok(gfx_bo_create(fd, IGFX_TEST_BIG_BO_BYTES, NULL, 0,
	    &rejectbo), "reject bo create") != 0)
		goto out;
	if (gfx_vm_bind(fd, vma, rejectbo.gbc_handle, IGFX_TEST_VM_VA2,
	    IGFX_TEST_BIG_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &vmap) != -1 || errno != EINVAL) {
		(void) fprintf(stderr,
		    "oversized vm bind did not fail EINVAL\n");
		goto out;
	}
	if (expect_ok(gfx_vm_query(fd, vma, &vmq),
	    "query after reject") != 0 || vmq.gvq_mappings != 1) {
		(void) fprintf(stderr,
		    "rejected vm bind altered core mappings\n");
		goto out;
	}
	(void) gfx_bo_destroy(fd, rejectbo.gbc_handle);
	rejectbo.gbc_handle = 0;

	/* Independent VM B works and can be destroyed while VM A remains. */
	if (expect_ok(gfx_vm_bind(fd, vmb, minbo_handle, IGFX_TEST_VM_VA2,
	    IGFX_TEST_MIN_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &vmap), "vm B bind") != 0)
		goto out;
	minmap[0] = 0x24681357U;
	minmap[1] = 0;
	__sync_synchronize();
	if (run_vm_job(fd, vmb, minbo_handle, 32) != 0)
		goto out;
	if (minmap[1] != 0x24681357U) {
		(void) fprintf(stderr,
		    "vm B readback 0x%x, expected 0x24681357\n",
		    minmap[1]);
		goto out;
	}
	if (expect_ok(gfx_vm_destroy(fd, vmb), "vm B destroy") != 0)
		goto out;
	vmb = 0;
	if (expect_ok(gfx_vm_query(fd, vma, &vmq),
	    "query vm A after vm B destroy") != 0 ||
	    vmq.gvq_mappings != 1) {
		(void) fprintf(stderr, "vm B destroy affected vm A\n");
		goto out;
	}

	/*
	 * Destroy the VM handle while a dependent job is pending.  The core
	 * job retains the VM/mapping, so the job must still execute after the
	 * dependency is signaled and only then release the provider VM.
	 */
	if (expect_ok(gfx_vm_bind(fd, vma, minbo_handle, IGFX_TEST_VM_VA2,
	    IGFX_TEST_MIN_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &vmap), "pending lifetime bind") != 0 ||
	    expect_ok(gfx_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "pending lifetime dep") != 0)
		goto out;
	dep = sc.gsc_handle;
	pj.gjs_vm_handle = vma;
	pj.gjs_bo_handle = minbo_handle;
	pj.gjs_token = 33;
	pj.gjs_dep_count = 1;
	pj.gjs_dep_handles[0] = dep;
	if (expect_ok(gfx_job_submit(fd, &pj), "pending lifetime job") != 0)
		goto out;
	if (pj.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr,
		    "pending lifetime job state %u\n", pj.gjs_state);
		goto out;
	}
	if (expect_ok(gfx_vm_destroy(fd, vma),
	    "destroy vm while job pending") != 0)
		goto out;
	vma = 0;
	minmap[0] = 0x7f7f6e6eU;
	minmap[1] = 0;
	__sync_synchronize();
	if (expect_ok(gfx_sync_signal(fd, dep, 0),
	    "signal pending lifetime dep") != 0 ||
	    expect_ok(gfx_sync_wait_one(fd, pj.gjs_fence_handle, 0,
	    IGFX_TEST_TIMEOUT_NS), "pending lifetime fence") != 0 ||
	    expect_ok(gfx_job_query(fd, pj.gjs_job_handle, &jq),
	    "pending lifetime query") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr,
		    "pending lifetime job did not complete\n");
		goto out;
	}
	if (minmap[1] != 0x7f7f6e6eU) {
		(void) fprintf(stderr,
		    "pending lifetime readback 0x%x, expected 0x7f7f6e6e\n",
		    minmap[1]);
		goto out;
	}
	(void) gfx_job_destroy(fd, pj.gjs_job_handle);
	(void) gfx_sync_destroy(fd, pj.gjs_fence_handle);
	pj.gjs_job_handle = 0;
	pj.gjs_fence_handle = 0;
	(void) gfx_sync_destroy(fd, dep);
	dep = 0;
	rc = 0;
out:
	if (pj.gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, pj.gjs_job_handle);
	if (pj.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, pj.gjs_fence_handle);
	if (dep != 0)
		(void) gfx_sync_destroy(fd, dep);
	if (rejectbo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, rejectbo.gbc_handle);
	if (vmb != 0)
		(void) gfx_vm_destroy(fd, vmb);
	if (vma != 0)
		(void) gfx_vm_destroy(fd, vma);
	return (rc);
}

static int
run_reset_test(int fd, uint32_t bo_handle, volatile uint32_t *words)
{
	gdi_ioc_delegation_t dlg;
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_submit_t pj;
	gdi_ioc_job_query_t jq;
	uint32_t dep = 0;
	int rc = -1;

	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(&pj, 0, sizeof (pj));

	if (gfx_accel_reset(fd, GDI_RESET_FLAG_NONE) != -1 ||
	    errno != EACCES) {
		(void) fprintf(stderr,
		    "reset without delegation did not fail EACCES\n");
		return (-1);
	}
	if (expect_ok(gfx_accel_delegation_create(fd,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0)
		return (-1);
	if (expect_ok(gfx_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "create reset dependency") != 0)
		goto out;
	dep = sc.gsc_handle;
	pj.gjs_bo_handle = bo_handle;
	pj.gjs_token = 20;
	pj.gjs_dep_count = 1;
	pj.gjs_dep_handles[0] = dep;
	if (expect_ok(gfx_job_submit(fd, &pj), "pending reset job") != 0)
		goto out;
	if (pj.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "reset pending job state %u\n",
		    pj.gjs_state);
		goto out_job;
	}
	if (gfx_accel_reset(fd, GDI_RESET_FLAG_TEST_FAIL) != -1 ||
	    errno != EIO) {
		(void) fprintf(stderr,
		    "simulated failed reset did not fail EIO\n");
		goto out_job;
	}
	if (expect_ok(gfx_job_query(fd, pj.gjs_job_handle, &jq),
	    "query pending job after failed reset") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr,
		    "failed reset did not preserve pending job\n");
		goto out_job;
	}
	if (run_rejected_job(fd, bo_handle, 21) != 0) {
		(void) fprintf(stderr,
		    "wedged provider accepted a new job\n");
		goto out_job;
	}
	if (expect_ok(gfx_accel_reset(fd, GDI_RESET_FLAG_NONE),
	    "reset recovery") != 0)
		goto out_job;
	if (gfx_sync_wait_one(fd, pj.gjs_fence_handle, 0,
	    IGFX_TEST_TIMEOUT_NS) != -1 || errno != EIO) {
		(void) fprintf(stderr,
		    "successful reset did not terminalize job\n");
		goto out_job;
	}
	if (expect_ok(gfx_job_query(fd, pj.gjs_job_handle, &jq),
	    "query reset job") != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "reset job state %u, expected ERROR\n", jq.gjq_state);
		goto out_job;
	}
	words[0] = 0x0f1e2d3cU;
	words[1] = 0;
	__sync_synchronize();
	if (run_job(fd, bo_handle, 22) != 0)
		goto out_job;
	if (words[1] != 0x0f1e2d3cU) {
		(void) fprintf(stderr,
		    "post-reset readback 0x%x, expected 0x0f1e2d3c\n",
		    words[1]);
		goto out_job;
	}
	rc = 0;
out_job:
	if (pj.gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, pj.gjs_job_handle);
	if (pj.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, pj.gjs_fence_handle);
out:
	if (dep != 0)
		(void) gfx_sync_destroy(fd, dep);
	if (dlg.gdlg_handle != 0)
		(void) gfx_accel_delegation_destroy(fd, dlg.gdlg_handle);
	return (rc);
}

static int
run_rejected_job(int fd, uint32_t bo_handle, uint64_t token)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_bo_handle = bo_handle;
	js.gjs_token = token;
	if (expect_ok(gfx_job_submit(fd, &js), "rejected job submit") != 0)
		return (-1);
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "rejected job query") != 0)
		goto out;
	if (jq.gjq_state != GDI_JOB_STATE_ERROR) {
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
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_create_t minbo;
	gdi_ioc_bo_create_t maxbo;
	gdi_ioc_bo_create_t big;
	gdi_ioc_bo_create_t robo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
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
	(void) memset(&robo, 0, sizeof (robo));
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
	 * Persistent PPGTT VM path: multiple mappings, a 2-page mapping
	 * crossing a 2 MiB boundary, replace, unbind/VA reuse, read-only
	 * rejection and unmap while a job is pending.
	 */
	if (expect_ok(gfx_vm_create(render, IGFX_TEST_VM_BYTES, &vmc),
	    "vm create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle,
	    IGFX_TEST_VM_VA, IGFX_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &vmap),
	    "vm bind") != 0)
		goto out;
	if (expect_ok(gfx_vm_bind(render, vm, minbo.gbc_handle,
	    IGFX_TEST_VM_VA2, IGFX_TEST_MIN_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &vmap),
	    "second vm bind") != 0)
		goto out;
	if (expect_ok(gfx_vm_query(render, vm, &vmq), "query vm") != 0 ||
	    vmq.gvq_mappings != 2) {
		(void) fprintf(stderr,
		    "persistent vm mapping count mismatch\n");
		goto out;
	}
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
	words = (volatile uint32_t *)minmap;
	words[0] = 0x11223344U;
	words[1] = 0;
	__sync_synchronize();
	if (run_vm_job(render, vm, minbo.gbc_handle, 9) != 0)
		goto out;
	if (words[1] != 0x11223344U) {
		(void) fprintf(stderr,
		    "second vm job readback 0x%x, expected 0x11223344\n",
		    words[1]);
		goto out;
	}
	/*
	 * Replace the 2-page bo mapping with a 1-page minbo mapping at the
	 * same VA; the old mapping must be gone and the new one usable.
	 */
	if (expect_ok(gfx_vm_bind(render, vm, minbo.gbc_handle,
	    IGFX_TEST_VM_VA, IGFX_TEST_MIN_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE,
	    GDI_VM_BIND_REPLACE, &vmap), "replace vm bind") != 0)
		goto out;
	if (expect_ok(gfx_vm_unbind(render, vm, IGFX_TEST_VM_VA2,
	    IGFX_TEST_MIN_BO_BYTES), "unbind second vm") != 0 ||
	    expect_ok(gfx_vm_query(render, vm, &vmq), "query replaced vm") !=
	    0 || vmq.gvq_mappings != 1) {
		(void) fprintf(stderr, "replace vm mapping count mismatch\n");
		goto out;
	}
	words = (volatile uint32_t *)minmap;
	words[0] = 0x55667788U;
	words[1] = 0;
	__sync_synchronize();
	if (run_vm_job(render, vm, minbo.gbc_handle, 10) != 0)
		goto out;
	if (words[1] != 0x55667788U) {
		(void) fprintf(stderr,
		    "replaced vm job readback 0x%x, expected 0x55667788\n",
		    words[1]);
		goto out;
	}
	{
		gdi_ioc_job_submit_t js;

		(void) memset(&js, 0, sizeof (js));
		js.gjs_vm_handle = vm;
		js.gjs_bo_handle = bo.gbc_handle;
		js.gjs_token = 11;
		if (gfx_job_submit(render, &js) != -1 ||
		    errno != ENOENT) {
			(void) fprintf(stderr,
			    "replaced old vm mapping did not fail ENOENT\n");
			goto out;
		}
	}
	/* Unbind and reuse the VA for the original 2-page BO. */
	if (expect_ok(gfx_vm_unbind(render, vm, IGFX_TEST_VM_VA,
	    IGFX_TEST_MIN_BO_BYTES), "unbind replaced vm") != 0)
		goto out;
	if (expect_ok(gfx_vm_bind(render, vm, bo.gbc_handle,
	    IGFX_TEST_VM_VA, IGFX_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &vmap),
	    "reuse vm va") != 0)
		goto out;
	words = (volatile uint32_t *)map;
	words[0] = 0x99aabbccU;
	words[1] = 0;
	__sync_synchronize();
	if (run_vm_job(render, vm, bo.gbc_handle, 12) != 0)
		goto out;
	if (words[1] != 0x99aabbccU) {
		(void) fprintf(stderr,
		    "reused vm job readback 0x%x, expected 0x99aabbcc\n",
		    words[1]);
		goto out;
	}
	/* Read-only VM mapping is accepted but a write job fails closed. */
	if (expect_ok(gfx_bo_create(render, IGFX_TEST_MIN_BO_BYTES,
	    NULL, GDI_EXPORT_RIGHT_READ, &robo), "ro bo create") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, robo.gbc_handle,
	    IGFX_TEST_VM_VA3, IGFX_TEST_MIN_BO_BYTES, GDI_VM_PROT_READ,
	    0, &vmap), "read-only vm bind") != 0 ||
	    run_vm_job_error(render, vm, robo.gbc_handle, 13) != 0 ||
	    expect_ok(gfx_vm_unbind(render, vm, IGFX_TEST_VM_VA3,
	    IGFX_TEST_MIN_BO_BYTES), "unbind ro vm") != 0 ||
	    expect_ok(gfx_bo_destroy(render, robo.gbc_handle),
	    "ro bo destroy") != 0) {
		goto out;
	}
	robo.gbc_handle = 0;
	/* Unmap while a dependent VM job is still pending. */
	if (run_pending_unbind_job(render, vm, bo.gbc_handle, 14,
	    IGFX_TEST_VM_VA, IGFX_TEST_BO_BYTES) != 0)
		goto out;
	if (expect_ok(gfx_vm_query(render, vm, &vmq), "query after unbind") !=
	    0 || vmq.gvq_mappings != 0) {
		(void) fprintf(stderr,
		    "pending unbind mapping count mismatch\n");
		goto out;
	}
	vmap = 0;
	{
		gdi_ioc_job_submit_t js;
		uint32_t dead_vm = vm;

		if (expect_ok(gfx_vm_destroy(render, vm),
		    "vm destroy") != 0)
			goto out;
		vm = 0;
		(void) memset(&js, 0, sizeof (js));
		js.gjs_vm_handle = dead_vm;
		js.gjs_bo_handle = minbo.gbc_handle;
		js.gjs_token = 8;
		if (gfx_job_submit(render, &js) != -1 ||
		    errno != EBADF) {
			(void) fprintf(stderr,
			    "destroyed vm job did not fail EBADF\n");
			goto out;
		}
	}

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

	/* Role-scoped reset failure, wedged rejection and recovery. */
	if (run_reset_test(render, bo.gbc_handle,
	    (volatile uint32_t *)map) != 0)
		goto out;

	/* Persistent VM hardening: aliases, multi-VM, rollback and lifetime. */
	if (run_vm_hardening_test(render, bo.gbc_handle, minbo.gbc_handle,
	    (volatile uint32_t *)map, (volatile uint32_t *)minmap) != 0)
		goto out;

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
	if (robo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, robo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
