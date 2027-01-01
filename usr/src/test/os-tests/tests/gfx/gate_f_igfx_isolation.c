/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx accelerator isolation and fault-containment test:
 * - multiple persistent VMs map distinct BOs at the same VA and execute
 *   concurrent jobs without cross-VM writes;
 * - one BO aliased into a second VM remains isolated from the second VM's
 *   own BO;
 * - a controlled engine fault fails only the injected job and the role
 *   recovers for a subsequent normal job;
 * - destroying a pending job handle does not lose completion or storage;
 * - an unprivileged caller can submit the restricted kernel-built job path
 *   only because the provider advertises the isolated-submission flag.
 *
 * Requires the igfx driver attached with bringup_provider=1.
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

#define	IGFX_ISO_VMS		4U
#define	IGFX_ISO_BO_BYTES	8192ULL
#define	IGFX_ISO_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	IGFX_ISO_VA		0x00200000ULL
#define	IGFX_ISO_ALIAS_VA	0x00300000ULL
#define	IGFX_ISO_TIMEOUT_NS	(10ULL * 1000000000ULL)

typedef struct iso_vm {
	gdi_ioc_bo_create_t iv_bo;
	void		*iv_map;
	size_t		iv_map_len;
	volatile uint32_t *iv_words;
	uint32_t	iv_vm;
	uint32_t	iv_mapping;
} iso_vm_t;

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
submit_job(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_vm_handle = vm;
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	return (expect_ok(gdi_job_submit(fd, js), "job submit"));
}

static int
wait_job(int fd, gdi_ioc_job_submit_t *js, int expect_error)
{
	gdi_ioc_job_query_t jq;
	int rv;

	rv = gdi_sync_wait_one(fd, js->gjs_fence_handle, 0,
	    IGFX_ISO_TIMEOUT_NS);
	if (expect_error) {
		if (expect_errno(rv, EIO, "fault job fence") != 0)
			return (-1);
	} else if (expect_ok(rv, "job fence wait") != 0) {
		return (-1);
	}
	if (expect_ok(gdi_job_query(fd, js->gjs_job_handle, &jq),
	    "job query") != 0)
		return (-1);
	if (expect_error) {
		if (jq.gjq_state != GDI_JOB_STATE_ERROR) {
			(void) fprintf(stderr,
			    "fault job state %u, expected ERROR\n",
			    jq.gjq_state);
			return (-1);
		}
	} else if (jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "job state %u, expected COMPLETED\n",
		    jq.gjq_state);
		return (-1);
	}
	return (0);
}

static void
finish_job(int fd, gdi_ioc_job_submit_t *js)
{
	(void) gdi_job_destroy(fd, js->gjs_job_handle);
	(void) gdi_sync_destroy(fd, js->gjs_fence_handle);
}

static int
run_job_check(int fd, uint32_t vm, uint32_t bo, uint32_t flags,
    uint64_t token, volatile uint32_t *words, uint32_t pattern,
    uint32_t *job_count)
{
	gdi_ioc_job_submit_t js;

	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	if (submit_job(fd, vm, bo, flags, token, &js) != 0)
		return (-1);
	if (wait_job(fd, &js, (flags & GDI_JOB_FLAG_TEST_FAULT) != 0) != 0) {
		finish_job(fd, &js);
		return (-1);
	}
	if ((flags & GDI_JOB_FLAG_TEST_FAULT) != 0) {
		if (words[1] != 0) {
			(void) fprintf(stderr,
			    "fault job wrote 0x%x unexpectedly\n", words[1]);
			finish_job(fd, &js);
			return (-1);
		}
	} else if (words[1] != pattern) {
		(void) fprintf(stderr,
		    "job readback 0x%x, expected 0x%x\n", words[1],
		    pattern);
		finish_job(fd, &js);
		return (-1);
	}
	finish_job(fd, &js);
	if (job_count != NULL)
		(*job_count)++;
	return (0);
}

static int
pending_handle_destroy_test(int fd, uint32_t vm, uint32_t bo,
    volatile uint32_t *words, uint64_t token, uint32_t *job_count)
{
	gdi_ioc_sync_create_t sc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	uint32_t dep = 0;
	uint32_t old_handle;
	int rc = -1;

	(void) memset(&sc, 0, sizeof (sc));
	(void) memset(&js, 0, sizeof (js));
	if (expect_ok(gdi_sync_create(fd, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &sc), "create pending dependency") != 0)
		return (-1);
	dep = sc.gsc_handle;
	words[0] = 0x2468ace0U;
	words[1] = 0;
	__sync_synchronize();
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo;
	js.gjs_token = token;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = dep;
	if (expect_ok(gdi_job_submit(fd, &js), "pending job submit") != 0)
		goto out_dep;
	if (js.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "pending job state %u\n",
		    js.gjs_state);
		goto out_job;
	}
	old_handle = js.gjs_job_handle;
	if (expect_ok(gdi_job_destroy(fd, old_handle),
	    "destroy pending job handle") != 0)
		goto out_fence;
	if (expect_errno(gdi_job_query(fd, old_handle, &jq), EBADF,
	    "query destroyed job handle") != 0)
		goto out_fence;
	if (expect_ok(gdi_sync_signal(fd, dep, 0),
	    "signal pending dependency") != 0)
		goto out_fence;
	if (expect_ok(gdi_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_ISO_TIMEOUT_NS), "pending fence wait") != 0)
		goto out_fence;
	if (words[1] != 0x2468ace0U) {
		(void) fprintf(stderr,
		    "pending readback 0x%x, expected 0x2468ace0\n",
		    words[1]);
		goto out_fence;
	}
	if (job_count != NULL)
		(*job_count)++;
	rc = 0;

out_fence:
	(void) gdi_sync_destroy(fd, js.gjs_fence_handle);
out_job:
out_dep:
	(void) gdi_sync_destroy(fd, dep);
	return (rc);
}

static int
unprivileged_child(const char *render_path)
{
	gdi_ioc_bo_create_t bo;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	volatile uint32_t *words;
	void *map = MAP_FAILED;
	int fd = -1;
	int rc = 1;
	uint32_t vmap = 0;
	uint32_t vm = 0;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&js, 0, sizeof (js));

	fd = open_node(render_path);
	if (fd < 0)
		goto out;
	if (expect_ok(gdi_bo_create(fd, IGFX_ISO_BO_BYTES, NULL, 0, &bo),
	    "unpriv bo create") != 0)
		goto out;
	map = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED)
		goto out;
	words = (volatile uint32_t *)map;
	words[0] = 0x5a5a1234U;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(gdi_vm_create(fd, IGFX_ISO_VM_BYTES, &vmc),
	    "unpriv vm create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gdi_vm_bind(fd, vm, bo.gbc_handle, IGFX_ISO_VA,
	    IGFX_ISO_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &vmap), "unpriv vm bind") != 0)
		goto out;
	if (submit_job(fd, vm, bo.gbc_handle, GDI_JOB_FLAG_NONE, 77,
	    &js) != 0)
		goto out;
	if (expect_ok(gdi_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    IGFX_ISO_TIMEOUT_NS), "unpriv fence wait") != 0)
		goto out;
	if (expect_ok(gdi_job_query(fd, js.gjs_job_handle, &jq),
	    "unpriv job query") != 0)
		goto out;
	if (jq.gjq_state != GDI_JOB_STATE_COMPLETED ||
	    words[1] != 0x5a5a1234U) {
		(void) fprintf(stderr,
		    "unpriv job state=%u readback=0x%x\n",
		    jq.gjq_state, words[1]);
		goto out;
	}
	rc = 0;
out:
	if (js.gjs_job_handle != 0)
		(void) gdi_job_destroy(fd, js.gjs_job_handle);
	if (js.gjs_fence_handle != 0)
		(void) gdi_sync_destroy(fd, js.gjs_fence_handle);
	if (vm != 0)
		(void) gdi_vm_destroy(fd, vm);
	if (map != MAP_FAILED)
		(void) munmap(map, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(fd, bo.gbc_handle);
	if (fd >= 0)
		(void) close(fd);
	return (rc);
}

static int
unprivileged_test(const char *render_path)
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid < 0) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		return (-1);
	}
	if (pid == 0) {
		if (geteuid() == 0) {
			(void) setgid(65534);
			if (setuid(65534) != 0)
				_exit(20);
		}
		_exit(unprivileged_child(render_path) == 0 ? 0 : 1);
	}
	if (waitpid(pid, &status, 0) != pid) {
		(void) fprintf(stderr, "waitpid: %s\n", strerror(errno));
		return (-1);
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "unprivileged job test failed "
		    "(status=0x%x)\n", status);
		return (-1);
	}
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	iso_vm_t vms[IGFX_ISO_VMS];
	gdi_ioc_job_submit_t jobs[IGFX_ISO_VMS];
	uint32_t expected[IGFX_ISO_VMS];
	uint32_t i;
	uint32_t round;
	uint32_t job_count = 0;
	uint32_t token = 1;
	uint32_t alias_mapping = 0;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(vms, 0, sizeof (vms));
	render = open_node(render_path);
	if (render < 0)
		goto out;

	for (i = 0; i < IGFX_ISO_VMS; i++) {
		iso_vm_t *iv = &vms[i];
		gdi_ioc_vm_create_t vmc;

		if (expect_ok(gdi_bo_create(render, IGFX_ISO_BO_BYTES,
		    NULL, 0, &iv->iv_bo), "isolation bo create") != 0)
			goto out;
		iv->iv_map = mmap(NULL, (size_t)iv->iv_bo.gbc_alloc_size,
		    PROT_READ | PROT_WRITE, MAP_SHARED, render,
		    (off_t)iv->iv_bo.gbc_mmap_offset);
		if (iv->iv_map == MAP_FAILED) {
			iv->iv_map = NULL;
			(void) fprintf(stderr, "isolation mmap: %s\n",
			    strerror(errno));
			goto out;
		}
		iv->iv_map_len = (size_t)iv->iv_bo.gbc_alloc_size;
		iv->iv_words = (volatile uint32_t *)iv->iv_map;
		iv->iv_words[0] = 0;
		iv->iv_words[1] = 0;
		(void) memset(&vmc, 0, sizeof (vmc));
		if (expect_ok(gdi_vm_create(render, IGFX_ISO_VM_BYTES,
		    &vmc), "isolation vm create") != 0)
			goto out;
		iv->iv_vm = vmc.gvc_handle;
		if (expect_ok(gdi_vm_bind(render, iv->iv_vm,
		    iv->iv_bo.gbc_handle, IGFX_ISO_VA, IGFX_ISO_BO_BYTES,
		    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
		    &iv->iv_mapping), "isolation vm bind") != 0)
			goto out;
	}

	/*
	 * Three concurrent multi-VM rounds.  Every VM maps its own BO at the
	 * same VA; jobs must write only their own VM's BO.
	 */
	for (round = 0; round < 3; round++) {
		for (i = 0; i < IGFX_ISO_VMS; i++) {
			iso_vm_t *iv = &vms[i];

			expected[i] = 0x10000000U + (round << 8) + i;
			iv->iv_words[0] = expected[i];
			iv->iv_words[1] = 0;
			__sync_synchronize();
			if (submit_job(render, iv->iv_vm,
			    iv->iv_bo.gbc_handle, GDI_JOB_FLAG_NONE,
			    token++, &jobs[i]) != 0)
				goto out;
		}
		for (i = 0; i < IGFX_ISO_VMS; i++) {
			if (wait_job(render, &jobs[i], 0) != 0) {
				finish_job(render, &jobs[i]);
				goto out;
			}
			finish_job(render, &jobs[i]);
			job_count++;
		}
		for (i = 0; i < IGFX_ISO_VMS; i++) {
			if (vms[i].iv_words[1] != expected[i]) {
				(void) fprintf(stderr,
				    "vm %u round %u readback 0x%x "
				    "expected 0x%x\n", i, round,
				    vms[i].iv_words[1], expected[i]);
				goto out;
			}
		}
	}

	/*
	 * Alias VM 0's BO into VM 1 at a second VA.  A job through VM 1 must
	 * write only that BO, not VM 1's own BO.
	 */
	if (expect_ok(gdi_vm_bind(render, vms[1].iv_vm,
	    vms[0].iv_bo.gbc_handle, IGFX_ISO_ALIAS_VA, IGFX_ISO_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &alias_mapping), "alias vm bind") != 0)
		goto out;
	if (run_job_check(render, vms[1].iv_vm, vms[0].iv_bo.gbc_handle,
	    GDI_JOB_FLAG_NONE, token++, vms[0].iv_words, 0x0c0ffee0U,
	    &job_count) != 0)
		goto out;
	if (vms[1].iv_words[1] != expected[1]) {
		(void) fprintf(stderr,
		    "alias job corrupted VM 1 BO: 0x%x expected 0x%x\n",
		    vms[1].iv_words[1], expected[1]);
		goto out;
	}
	if (expect_ok(gdi_vm_unbind(render, vms[1].iv_vm,
	    IGFX_ISO_ALIAS_VA, IGFX_ISO_BO_BYTES), "alias vm unbind") != 0)
		goto out;
	alias_mapping = 0;

	/* Controlled engine fault must fail only that job and recover. */
	if (run_job_check(render, vms[0].iv_vm, vms[0].iv_bo.gbc_handle,
	    GDI_JOB_FLAG_TEST_FAULT, token++, vms[0].iv_words,
	    0xdeadbeefU, NULL) != 0)
		goto out;
	if (run_job_check(render, vms[0].iv_vm, vms[0].iv_bo.gbc_handle,
	    GDI_JOB_FLAG_NONE, token++, vms[0].iv_words, 0xfeedfaceU,
	    &job_count) != 0)
		goto out;

	/* Destroy a pending job handle; completion and storage must survive. */
	if (pending_handle_destroy_test(render, vms[0].iv_vm,
	    vms[0].iv_bo.gbc_handle, vms[0].iv_words, token++,
	    &job_count) != 0)
		goto out;

	/* Unprivileged submission through the advertised isolated path. */
	if (unprivileged_test(render_path) != 0)
		goto out;

	(void) printf("gate-f-igfx-isolation: ok vms=%u jobs=%u "
	    "alias fault pending unpriv\n", IGFX_ISO_VMS, job_count);
	rc = EXIT_SUCCESS;

out:
	if (render >= 0 && alias_mapping != 0 && vms[1].iv_vm != 0)
		(void) gdi_vm_unbind(render, vms[1].iv_vm,
		    IGFX_ISO_ALIAS_VA, IGFX_ISO_BO_BYTES);
	for (i = 0; i < IGFX_ISO_VMS; i++) {
		if (render >= 0 && vms[i].iv_vm != 0) {
			if (vms[i].iv_mapping != 0)
				(void) gdi_vm_unbind(render, vms[i].iv_vm,
				    IGFX_ISO_VA, IGFX_ISO_BO_BYTES);
			(void) gdi_vm_destroy(render, vms[i].iv_vm);
		}
		if (vms[i].iv_map != NULL)
			(void) munmap(vms[i].iv_map, vms[i].iv_map_len);
		if (render >= 0 && vms[i].iv_bo.gbc_handle != 0)
			(void) gdi_bo_destroy(render,
			    vms[i].iv_bo.gbc_handle);
	}
	if (render >= 0)
		(void) close(render);
	return (rc);
}
