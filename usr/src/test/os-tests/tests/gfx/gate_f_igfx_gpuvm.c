/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx GPUVM isolation and security matrix: independent processes
 * mapping BOs at the same VA, cross-open handle rejection, read-only mapping
 * write rejection, active-job mapping mutation rejection, VM handle teardown
 * with an active job, provider allocation-failure rollback, and per-client
 * VM admission limits.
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
#include <sys/wait.h>
#include <unistd.h>
#include <libgfx.h>

#define	IGFX_VM_TEST_BO_BYTES	8192ULL
#define	IGFX_VM_TEST_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	IGFX_VM_TEST_VA		0x00200000ULL
#define	IGFX_VM_TEST_VA2	0x00300000ULL
#define	IGFX_VM_TEST_VA3	0x001ff000ULL
#define	IGFX_VM_TEST_MAGIC	0x1f2e3d4cU
#define	IGFX_VM_TEST_TIMEOUT_NS	(10ULL * 1000000000ULL)

typedef struct vm_fixture {
	int vf_fd;
	gdi_ioc_bo_create_t vf_bo;
	volatile uint32_t *vf_words;
	uint32_t vf_vm;
	uint32_t vf_map;
} vm_fixture_t;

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
fixture_init(vm_fixture_t *f, const char *path)
{
	(void) memset(f, 0, sizeof (*f));
	f->vf_fd = open_node(path);
	if (f->vf_fd < 0)
		return (-1);
	if (expect_ok(gfx_bo_create(f->vf_fd, IGFX_VM_TEST_BO_BYTES, NULL, 0,
	    &f->vf_bo), "bo create") != 0)
		return (-1);
	f->vf_words = mmap(NULL, (size_t)f->vf_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, f->vf_fd,
	    (off_t)f->vf_bo.gbc_mmap_offset);
	if (f->vf_words == MAP_FAILED) {
		f->vf_words = NULL;
		(void) fprintf(stderr, "mmap: %s\n", strerror(errno));
		return (-1);
	}
	{
		gdi_ioc_vm_create_t vmc;

		(void) memset(&vmc, 0, sizeof (vmc));
		if (expect_ok(gfx_vm_create(f->vf_fd, IGFX_VM_TEST_VM_BYTES,
		    &vmc), "vm create") != 0)
			return (-1);
		f->vf_vm = vmc.gvc_handle;
	}
	if (expect_ok(gfx_vm_bind(f->vf_fd, f->vf_vm, f->vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA, IGFX_VM_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &f->vf_map),
	    "vm bind") != 0)
		return (-1);
	return (0);
}

static void
fixture_fini(vm_fixture_t *f)
{
	if (f->vf_words != NULL)
		(void) munmap((void *)f->vf_words,
		    (size_t)f->vf_bo.gbc_alloc_size);
	if (f->vf_vm != 0)
		(void) gfx_vm_destroy(f->vf_fd, f->vf_vm);
	if (f->vf_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(f->vf_fd, f->vf_bo.gbc_handle);
	if (f->vf_fd >= 0)
		(void) close(f->vf_fd);
	(void) memset(f, 0, sizeof (*f));
	f->vf_fd = -1;
}

static int
run_job(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    uint64_t timeout_ns, gdi_ioc_job_submit_t *out, int expect_error)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_flags = flags;
	js.gjs_token = token;
	js.gjs_timeout_ns = timeout_ns;
	if (expect_ok(gfx_job_submit(fd, &js), "job submit") != 0)
		return (-1);
	if (out != NULL)
		*out = js;
	if (expect_error) {
		if (expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
		    IGFX_VM_TEST_TIMEOUT_NS), EIO, "error job fence") != 0)
			goto done;
	} else if (expect_ok(gfx_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_VM_TEST_TIMEOUT_NS), "job fence") != 0) {
		goto done;
	}
	if (expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
	    "job query") != 0)
		goto done;
	if (expect_error) {
		if (jq.gjq_state != GDI_JOB_STATE_ERROR) {
			(void) fprintf(stderr, "error job state %u\n",
			    jq.gjq_state);
			goto done;
		}
	} else if (jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "job state %u\n", jq.gjq_state);
		goto done;
	}
	rc = 0;
done:
	if (out == NULL) {
		(void) gfx_job_destroy(fd, js.gjs_job_handle);
		(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	}
	return (rc);
}

static int
multiclient_child(const char *path, int ready_fd, int go_fd)
{
	vm_fixture_t f;
	char byte;
	uint32_t i;
	int rc = EXIT_FAILURE;

	if (fixture_init(&f, path) != 0)
		return (EXIT_FAILURE);
	/* Recreate the fixture mapping at the same VA as the parent. */
	if (expect_ok(gfx_vm_unbind(f.vf_fd, f.vf_vm, IGFX_VM_TEST_VA,
	    IGFX_VM_TEST_BO_BYTES), "child unbind") != 0 ||
	    expect_ok(gfx_vm_bind(f.vf_fd, f.vf_vm, f.vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA, IGFX_VM_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &f.vf_map),
	    "child rebind") != 0)
		goto out;
	byte = 'R';
	if (write(ready_fd, &byte, 1) != 1)
		goto out;
	if (read(go_fd, &byte, 1) != 1)
		goto out;
	for (i = 0; i < 8; i++) {
		uint32_t pat = 0xc0000000U + i;

		f.vf_words[0] = pat;
		f.vf_words[1] = 0;
		__sync_synchronize();
		if (run_job(f.vf_fd, f.vf_vm, f.vf_bo.gbc_handle,
		    GDI_JOB_FLAG_NONE, 0x300 + i, 0, NULL, 0) != 0 ||
		    f.vf_words[1] != pat) {
			(void) fprintf(stderr,
			    "child job %u readback 0x%x expected 0x%x\n",
			    i, f.vf_words[1], pat);
			goto out;
		}
	}
	rc = EXIT_SUCCESS;
out:
	fixture_fini(&f);
	return (rc);
}

static int
test_multiclient(const char *path)
{
	vm_fixture_t f;
	int ready_pipe[2] = { -1, -1 };
	int go_pipe[2] = { -1, -1 };
	pid_t pid;
	char byte;
	uint32_t i;
	int status;
	int rc = -1;

	if (fixture_init(&f, path) != 0)
		return (-1);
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
		(void) close(f.vf_fd);
		_exit(multiclient_child(path, ready_pipe[1], go_pipe[0]));
	}
	(void) close(ready_pipe[1]);
	(void) close(go_pipe[0]);
	if (read(ready_pipe[0], &byte, 1) != 1) {
		(void) fprintf(stderr, "child readiness failed\n");
		goto wait_child;
	}
	byte = 'G';
	if (write(go_pipe[1], &byte, 1) != 1) {
		(void) fprintf(stderr, "child go failed\n");
		goto wait_child;
	}
	for (i = 0; i < 8; i++) {
		uint32_t pat = 0xd0000000U + i;

		f.vf_words[0] = pat;
		f.vf_words[1] = 0;
		__sync_synchronize();
		if (run_job(f.vf_fd, f.vf_vm, f.vf_bo.gbc_handle,
		    GDI_JOB_FLAG_NONE, 0x400 + i, 0, NULL, 0) != 0 ||
		    f.vf_words[1] != pat) {
			(void) fprintf(stderr,
			    "parent job %u readback 0x%x expected 0x%x\n",
			    i, f.vf_words[1], pat);
			goto wait_child;
		}
	}
wait_child:
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "multiclient child failed\n");
		goto out;
	}
	rc = 0;
out:
	if (ready_pipe[0] >= 0)
		(void) close(ready_pipe[0]);
	if (ready_pipe[1] >= 0)
		(void) close(ready_pipe[1]);
	if (go_pipe[0] >= 0)
		(void) close(go_pipe[0]);
	if (go_pipe[1] >= 0)
		(void) close(go_pipe[1]);
	fixture_fini(&f);
	return (rc);
}

static int
test_alias(const char *path)
{
	vm_fixture_t f;
	gdi_ioc_vm_create_t vmc;
	uint32_t vm2 = 0;
	uint32_t map2 = 0;
	int rc = -1;

	if (fixture_init(&f, path) != 0)
		return (-1);
	(void) memset(&vmc, 0, sizeof (vmc));
	if (expect_ok(gfx_vm_create(f.vf_fd, IGFX_VM_TEST_VM_BYTES, &vmc),
	    "alias vm create") != 0)
		goto out;
	vm2 = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(f.vf_fd, vm2, f.vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA2, IGFX_VM_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map2),
	    "alias bind") != 0)
		goto out;
	f.vf_words[0] = 0x0badf00dU;
	f.vf_words[1] = 0;
	__sync_synchronize();
	if (run_job(f.vf_fd, vm2, f.vf_bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x500, 0, NULL, 0) != 0 ||
	    f.vf_words[1] != 0x0badf00dU) {
		(void) fprintf(stderr, "alias readback 0x%x\n",
		    f.vf_words[1]);
		goto out;
	}
	rc = 0;
out:
	if (vm2 != 0)
		(void) gfx_vm_destroy(f.vf_fd, vm2);
	fixture_fini(&f);
	return (rc);
}

static int
test_readonly(const char *path)
{
	vm_fixture_t f;
	gdi_ioc_vm_create_t vmc;
	uint32_t vm = 0;
	uint32_t map = 0;
	int rc = -1;

	if (fixture_init(&f, path) != 0)
		return (-1);
	(void) memset(&vmc, 0, sizeof (vmc));
	if (expect_ok(gfx_vm_create(f.vf_fd, IGFX_VM_TEST_VM_BYTES, &vmc),
	    "ro vm create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_vm_bind(f.vf_fd, vm, f.vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA, IGFX_VM_TEST_BO_BYTES, GDI_VM_PROT_READ, 0,
	    &map), "ro bind") != 0)
		goto out;
	f.vf_words[0] = 0x12345678U;
	f.vf_words[1] = 0xfeedfaceU;
	__sync_synchronize();
	if (run_job(f.vf_fd, vm, f.vf_bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x600, 0, NULL, 1) != 0 ||
	    f.vf_words[1] != 0xfeedfaceU) {
		(void) fprintf(stderr, "read-only job changed BO 0x%x\n",
		    f.vf_words[1]);
		goto out;
	}
	rc = 0;
out:
	if (vm != 0)
		(void) gfx_vm_destroy(f.vf_fd, vm);
	fixture_fini(&f);
	return (rc);
}

static int
test_active_busy(const char *path)
{
	vm_fixture_t f;
	gdi_ioc_bo_create_t alt;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	uint32_t map = 0;
	uint32_t i;
	int rc = -1;

	(void) memset(&alt, 0, sizeof (alt));
	(void) memset(&vmc, 0, sizeof (vmc));
	if (fixture_init(&f, path) != 0)
		return (-1);
	if (expect_ok(gfx_bo_create(f.vf_fd, IGFX_VM_TEST_BO_BYTES, NULL, 0,
	    &alt), "alt bo") != 0)
		goto out;
	if (expect_ok(gfx_vm_create(f.vf_fd, IGFX_VM_TEST_VM_BYTES, &vmc),
	    "busy vm") != 0)
		goto out;
	/* Bind alt into a separate VM and test active mutation on f.vf_vm. */
	if (expect_ok(gfx_vm_bind(f.vf_fd, f.vf_vm, alt.gbc_handle,
	    IGFX_VM_TEST_VA2, IGFX_VM_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "pre-busy bind") != 0 ||
	    expect_ok(gfx_vm_unbind(f.vf_fd, f.vf_vm, IGFX_VM_TEST_VA2,
	    IGFX_VM_TEST_BO_BYTES), "pre-busy unbind") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_vm_handle = f.vf_vm;
	js.gjs_bo_handle = f.vf_bo.gbc_handle;
	js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js.gjs_token = 0x701;
	if (expect_ok(gfx_job_submit(f.vf_fd, &js), "stuck submit") != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "stuck job setup failed\n");
		goto out;
	}
	if (expect_errno(gfx_vm_bind(f.vf_fd, f.vf_vm, alt.gbc_handle,
	    IGFX_VM_TEST_VA2, IGFX_VM_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map), EBUSY,
	    "bind while active") != 0 ||
	    expect_errno(gfx_vm_unbind(f.vf_fd, f.vf_vm, IGFX_VM_TEST_VA,
	    IGFX_VM_TEST_BO_BYTES), EBUSY, "unbind while active") != 0 ||
	    expect_ok(gfx_job_cancel(f.vf_fd, js.gjs_job_handle),
	    "cancel stuck") != 0) {
		goto out_job;
	}
	for (i = 0; i < 100; i++) {
		if (gfx_vm_unbind(f.vf_fd, f.vf_vm, IGFX_VM_TEST_VA,
		    IGFX_VM_TEST_BO_BYTES) == 0)
			break;
		if (errno != EBUSY) {
			(void) fprintf(stderr, "post-cancel unbind: %s\n",
			    strerror(errno));
			goto out_job;
		}
		(void) usleep(10000);
	}
	if (i == 100) {
		(void) fprintf(stderr, "post-cancel unbind remained EBUSY\n");
		goto out_job;
	}
	/* VM handle teardown with an active job keeps storage stable. */
	if (expect_ok(gfx_vm_bind(f.vf_fd, f.vf_vm, f.vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA, IGFX_VM_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "rebind for destroy") != 0)
		goto out_job;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_vm_handle = f.vf_vm;
	js.gjs_bo_handle = f.vf_bo.gbc_handle;
	js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js.gjs_token = 0x702;
	if (expect_ok(gfx_job_submit(f.vf_fd, &js), "destroy stuck submit") !=
	    0 || js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "destroy stuck setup failed\n");
		goto out_job;
	}
	if (expect_ok(gfx_vm_destroy(f.vf_fd, f.vf_vm),
	    "destroy VM handle active") != 0) {
		goto out_job;
	}
	f.vf_vm = 0;
	if (expect_ok(gfx_job_cancel(f.vf_fd, js.gjs_job_handle),
	    "cancel destroy stuck") != 0 ||
	    expect_errno(gfx_sync_wait_one(f.vf_fd, js.gjs_fence_handle, 0,
	    IGFX_VM_TEST_TIMEOUT_NS), EIO, "destroy stuck fence") != 0)
		goto out_job;
	(void) gfx_job_destroy(f.vf_fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(f.vf_fd, js.gjs_fence_handle);
	js.gjs_job_handle = 0;
	js.gjs_fence_handle = 0;
	rc = 0;
	goto out;
out_job:
	if (js.gjs_job_handle != 0)
		(void) gfx_job_destroy(f.vf_fd, js.gjs_job_handle);
	if (js.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(f.vf_fd, js.gjs_fence_handle);
out:
	if (vmc.gvc_handle != 0)
		(void) gfx_vm_destroy(f.vf_fd, vmc.gvc_handle);
	if (alt.gbc_handle != 0)
		(void) gfx_bo_destroy(f.vf_fd, alt.gbc_handle);
	fixture_fini(&f);
	return (rc);
}

static int
test_cross_open(const char *path)
{
	vm_fixture_t f;
	gdi_ioc_job_submit_t js;
	gdi_ioc_vm_query_t vmq;
	int other = -1;
	uint32_t map = 0;
	uint32_t job_handle = 0;
	int rc = -1;

	if (fixture_init(&f, path) != 0)
		return (-1);
	other = open_node(path);
	if (other < 0)
		goto out;
	if (expect_errno(gfx_vm_query(other, f.vf_vm, &vmq), EBADF,
	    "cross query vm") != 0 ||
	    expect_errno(gfx_vm_bind(other, f.vf_vm, f.vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA, IGFX_VM_TEST_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map), EBADF,
	    "cross bind") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_vm_handle = f.vf_vm;
	js.gjs_bo_handle = f.vf_bo.gbc_handle;
	js.gjs_token = 0x800;
	if (expect_errno(gfx_job_submit(other, &js), EBADF,
	    "cross job submit") != 0)
		goto out;
	f.vf_words[0] = 0x11112222U;
	f.vf_words[1] = 0;
	__sync_synchronize();
	if (expect_ok(gfx_job_submit(f.vf_fd, &js), "own job submit") != 0)
		goto out;
	job_handle = js.gjs_job_handle;
	if (expect_errno(gfx_job_cancel(other, job_handle), EBADF,
	    "cross job cancel") != 0 ||
	    expect_ok(gfx_sync_wait_one(f.vf_fd, js.gjs_fence_handle, 0,
	    IGFX_VM_TEST_TIMEOUT_NS), "own job wait") != 0 ||
	    f.vf_words[1] != 0x11112222U) {
		(void) fprintf(stderr, "cross-open own job failed\n");
		goto out_job;
	}
	rc = 0;
out_job:
	if (job_handle != 0)
		(void) gfx_job_destroy(f.vf_fd, job_handle);
	if (js.gjs_fence_handle != 0)
		(void) gfx_sync_destroy(f.vf_fd, js.gjs_fence_handle);
out:
	if (other >= 0)
		(void) close(other);
	fixture_fini(&f);
	return (rc);
}

static int
test_fault_inject(const char *path)
{
	vm_fixture_t f;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_vm_query_t vmq;
	uint32_t vm = 0;
	uint32_t map = 0;
	int rc = -1;

	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&vmq, 0, sizeof (vmq));
	if (fixture_init(&f, path) != 0)
		return (-1);
	/* Use a fresh VM and a two-page mapping crossing a PDE boundary. */
	if (expect_ok(gfx_vm_create(f.vf_fd, IGFX_VM_TEST_VM_BYTES, &vmc),
	    "fault vm create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	f.vf_words[0] = IGFX_VM_TEST_MAGIC;
	__sync_synchronize();
	if (expect_errno(gfx_vm_bind(f.vf_fd, vm, f.vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA3, 2ULL * 4096ULL,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map), ENOMEM,
	    "fault bind") != 0 ||
	    expect_ok(gfx_vm_query(f.vf_fd, vm, &vmq),
	    "fault vm query") != 0 ||
	    vmq.gvq_mappings != 0 || vmq.gvq_bound_bytes != 0) {
		(void) fprintf(stderr, "fault bind altered core mapping\n");
		goto out;
	}
	f.vf_words[0] = 0x0f0f0f0fU;
	__sync_synchronize();
	if (expect_ok(gfx_vm_bind(f.vf_fd, vm, f.vf_bo.gbc_handle,
	    IGFX_VM_TEST_VA3, 2ULL * 4096ULL,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &map),
	    "fault retry bind") != 0 ||
	    expect_ok(gfx_vm_query(f.vf_fd, vm, &vmq),
	    "fault retry query") != 0 || vmq.gvq_mappings != 1) {
		(void) fprintf(stderr, "fault retry bind failed\n");
		goto out;
	}
	rc = 0;
out:
	if (vm != 0)
		(void) gfx_vm_destroy(f.vf_fd, vm);
	fixture_fini(&f);
	return (rc);
}

static int
test_vm_limit(const char *path)
{
	vm_fixture_t f;
	gdi_ioc_vm_create_t vmc;
	uint32_t vms[GDI_VM_MAX_PER_CLIENT];
	uint32_t i;
	uint32_t n = 0;
	int rc = -1;

	if (fixture_init(&f, path) != 0)
		return (-1);
	for (i = 0; i < GDI_VM_MAX_PER_CLIENT - 1; i++) {
		(void) memset(&vmc, 0, sizeof (vmc));
		if (expect_ok(gfx_vm_create(f.vf_fd, 4096ULL, &vmc),
		    "limit vm create") != 0)
			goto out;
		vms[n++] = vmc.gvc_handle;
	}
	(void) memset(&vmc, 0, sizeof (vmc));
	if (expect_errno(gfx_vm_create(f.vf_fd, 4096ULL, &vmc), ENOSPC,
	    "vm per-client limit") != 0)
		goto out;
	rc = 0;
out:
	for (i = 0; i < n; i++)
		(void) gfx_vm_destroy(f.vf_fd, vms[i]);
	fixture_fini(&f);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";

	if (test_multiclient(render_path) != 0 ||
	    test_alias(render_path) != 0 ||
	    test_readonly(render_path) != 0 ||
	    test_active_busy(render_path) != 0 ||
	    test_cross_open(render_path) != 0 ||
	    test_fault_inject(render_path) != 0 ||
	    test_vm_limit(render_path) != 0) {
		(void) fprintf(stderr, "gate-f-igfx-gpuvm subtest failed\n");
		return (EXIT_FAILURE);
	}
	(void) printf("gate-f-igfx-gpuvm: ok multiclient alias readonly busy "
	    "fault limit\n");
	return (EXIT_SUCCESS);
}
