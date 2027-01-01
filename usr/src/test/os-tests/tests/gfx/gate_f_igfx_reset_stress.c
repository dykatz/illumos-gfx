/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx accelerator reset/fault stress: repeated injected engine
 * faults, job timeouts and explicit resets, concurrent client jobs during
 * reset, and open-close teardown with an active stuck job.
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

#define	RS_CYCLES	10U
#define	RS_CHILD_JOBS	16U
#define	RS_BO_BYTES	8192ULL
#define	RS_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	RS_TIMEOUT_NS	(10ULL * 1000000000ULL)

typedef struct rs_fixture {
	int rf_fd;
	gdi_ioc_bo_create_t rf_bo;
	volatile uint32_t *rf_words;
	uint32_t rf_vm;
	uint32_t rf_map;
} rs_fixture_t;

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

static uint64_t
ms(uint64_t millis)
{
	return (millis * 1000000ULL);
}

static int
fixture_init(rs_fixture_t *f, const char *path)
{
	gdi_ioc_vm_create_t vmc;

	(void) memset(f, 0, sizeof (*f));
	(void) memset(&vmc, 0, sizeof (vmc));
	f->rf_fd = open_node(path);
	if (f->rf_fd < 0)
		return (-1);
	if (expect_ok(gdi_bo_create(f->rf_fd, RS_BO_BYTES, NULL, 0,
	    &f->rf_bo), "bo create") != 0)
		return (-1);
	f->rf_words = mmap(NULL, (size_t)f->rf_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, f->rf_fd,
	    (off_t)f->rf_bo.gbc_mmap_offset);
	if (f->rf_words == MAP_FAILED) {
		f->rf_words = NULL;
		return (-1);
	}
	if (expect_ok(gdi_vm_create(f->rf_fd, RS_VM_BYTES, &vmc),
	    "vm create") != 0)
		return (-1);
	f->rf_vm = vmc.gvc_handle;
	if (expect_ok(gdi_vm_bind(f->rf_fd, f->rf_vm, f->rf_bo.gbc_handle, 0,
	    RS_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &f->rf_map), "vm bind") != 0)
		return (-1);
	return (0);
}

static void
fixture_fini(rs_fixture_t *f)
{
	if (f->rf_words != NULL)
		(void) munmap((void *)f->rf_words,
		    (size_t)f->rf_bo.gbc_alloc_size);
	if (f->rf_vm != 0)
		(void) gdi_vm_destroy(f->rf_fd, f->rf_vm);
	if (f->rf_bo.gbc_handle != 0)
		(void) gdi_bo_destroy(f->rf_fd, f->rf_bo.gbc_handle);
	if (f->rf_fd >= 0)
		(void) close(f->rf_fd);
	(void) memset(f, 0, sizeof (*f));
	f->rf_fd = -1;
}

static int
submit_job(int fd, uint32_t vm, uint32_t bo, uint32_t flags, uint64_t token,
    uint64_t timeout_ns, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_vm_handle = vm;
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	js->gjs_timeout_ns = timeout_ns;
	return (expect_ok(gdi_job_submit(fd, js), "job submit"));
}

static void
finish_job(int fd, gdi_ioc_job_submit_t *js)
{
	if (js->gjs_job_handle != 0)
		(void) gdi_job_destroy(fd, js->gjs_job_handle);
	if (js->gjs_fence_handle != 0)
		(void) gdi_sync_destroy(fd, js->gjs_fence_handle);
	(void) memset(js, 0, sizeof (*js));
}

static int
run_job(rs_fixture_t *f, uint32_t flags, uint64_t token, uint64_t timeout_ns,
    uint32_t pattern, int expect_error)
{
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	int rc = -1;

	f->rf_words[0] = pattern;
	f->rf_words[1] = 0;
	__sync_synchronize();
	if (submit_job(f->rf_fd, f->rf_vm, f->rf_bo.gbc_handle, flags, token,
	    timeout_ns, &js) != 0)
		return (-1);
	if (expect_error) {
		if (expect_errno(gdi_sync_wait_one(f->rf_fd,
		    js.gjs_fence_handle, 0, RS_TIMEOUT_NS), EIO,
		    "error job fence") != 0)
			goto out;
	} else if (expect_ok(gdi_sync_wait_one(f->rf_fd,
	    js.gjs_fence_handle, 0, RS_TIMEOUT_NS), "job fence") != 0) {
		goto out;
	}
	if (expect_ok(gdi_job_query(f->rf_fd, js.gjs_job_handle, &jq),
	    "job query") != 0)
		goto out;
	if (expect_error) {
		if (jq.gjq_state != GDI_JOB_STATE_ERROR)
			goto out;
	} else if (jq.gjq_state != GDI_JOB_STATE_COMPLETED ||
	    f->rf_words[1] != pattern) {
		goto out;
	}
	rc = 0;
out:
	finish_job(f->rf_fd, &js);
	return (rc);
}

static int
child_worker(const char *path)
{
	rs_fixture_t f;
	uint32_t i;
	int rc = EXIT_FAILURE;

	if (fixture_init(&f, path) != 0)
		return (EXIT_FAILURE);
	for (i = 0; i < RS_CHILD_JOBS; i++) {
		gdi_ioc_job_submit_t js;

		f.rf_words[0] = 0xaa000000U + i;
		f.rf_words[1] = 0;
		__sync_synchronize();
		(void) memset(&js, 0, sizeof (js));
		js.gjs_vm_handle = f.rf_vm;
		js.gjs_bo_handle = f.rf_bo.gbc_handle;
		js.gjs_token = 0xbb00 + i;
		js.gjs_timeout_ns = ms(200);
		if (gdi_job_submit(f.rf_fd, &js) != 0)
			continue;
		if (gdi_sync_wait_one(f.rf_fd, js.gjs_fence_handle, 0,
		    RS_TIMEOUT_NS) == 0) {
			if (f.rf_words[1] != 0xaa000000U + i) {
				finish_job(f.rf_fd, &js);
				goto out;
			}
		}
		finish_job(f.rf_fd, &js);
		(void) usleep(2000);
	}
	rc = EXIT_SUCCESS;
out:
	fixture_fini(&f);
	return (rc);
}

static int
test_reset_race(const char *path)
{
	rs_fixture_t f;
	gdi_ioc_delegation_t dlg;
	pid_t pid;
	int status;
	uint32_t i;
	int rc = -1;

	(void) memset(&dlg, 0, sizeof (dlg));
	if (fixture_init(&f, path) != 0)
		return (-1);
	if (expect_ok(gdi_accel_delegation_create(f.rf_fd,
	    GDI_DELEGATION_CAP_RESET, &dlg), "race delegation") != 0)
		goto out;
	pid = fork();
	if (pid < 0)
		goto out;
	if (pid == 0) {
		(void) close(f.rf_fd);
		_exit(child_worker(path));
	}
	for (i = 0; i < 5; i++) {
		(void) usleep(5000);
		(void) gdi_accel_reset(f.rf_fd, GDI_RESET_FLAG_NONE);
	}
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "reset race child failed\n");
		goto out;
	}
	if (gdi_accel_reset(f.rf_fd, GDI_RESET_FLAG_NONE) != 0 ||
	    run_job(&f, GDI_JOB_FLAG_NONE, 0xbeef, 0, 0x55667788U, 0) != 0)
		goto out;
	rc = 0;
out:
	if (dlg.gdlg_handle != 0 && f.rf_fd >= 0)
		(void) gdi_accel_delegation_destroy(f.rf_fd,
		    dlg.gdlg_handle);
	fixture_fini(&f);
	return (rc);
}

static int
test_close_active(const char *path)
{
	rs_fixture_t f;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_job_submit_t js;
	int rc = -1;

	(void) memset(&dlg, 0, sizeof (dlg));
	if (fixture_init(&f, path) != 0)
		return (-1);
	if (submit_job(f.rf_fd, f.rf_vm, f.rf_bo.gbc_handle,
	    GDI_JOB_FLAG_TEST_STUCK, 0xcafe, 0, &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "close active setup failed\n");
		goto out;
	}
	/* Close the open with an active job handle; job stays pinned. */
	(void) close(f.rf_fd);
	f.rf_fd = -1;
	(void) usleep(20000);
	/* Reopen and reset the provider to terminalize the orphaned job. */
	{
		rs_fixture_t f2;

		if (fixture_init(&f2, path) != 0)
			goto out;
		if (expect_ok(gdi_accel_delegation_create(f2.rf_fd,
		    GDI_DELEGATION_CAP_RESET, &dlg),
		    "close reset delegation") != 0) {
			fixture_fini(&f2);
			goto out;
		}
		if (expect_ok(gdi_accel_reset(f2.rf_fd, GDI_RESET_FLAG_NONE),
		    "reset after close") != 0 ||
		    run_job(&f2, GDI_JOB_FLAG_NONE, 0xd00d, 0,
		    0x99aabbccU, 0) != 0) {
			if (dlg.gdlg_handle != 0)
				(void) gdi_accel_delegation_destroy(f2.rf_fd,
				    dlg.gdlg_handle);
			fixture_fini(&f2);
			goto out;
		}
		if (dlg.gdlg_handle != 0)
			(void) gdi_accel_delegation_destroy(f2.rf_fd,
			    dlg.gdlg_handle);
		fixture_fini(&f2);
	}
	rc = 0;
out:
	/* Avoid double close/destroy; f.rf_fd may already be -1. */
	if (f.rf_fd >= 0)
		fixture_fini(&f);
	else if (f.rf_words != NULL)
		(void) munmap((void *)f.rf_words,
		    (size_t)f.rf_bo.gbc_alloc_size);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	rs_fixture_t f;
	gdi_ioc_delegation_t dlg;
	uint32_t i;
	uint32_t faults = 0;
	uint32_t timeouts = 0;
	int rc = EXIT_FAILURE;

	(void) memset(&dlg, 0, sizeof (dlg));
	if (fixture_init(&f, render_path) != 0)
		return (EXIT_FAILURE);
	if (expect_ok(gdi_accel_delegation_create(f.rf_fd,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0)
		goto out;
	for (i = 0; i < RS_CYCLES; i++) {
		if (run_job(&f, GDI_JOB_FLAG_NONE, 0x1000 + i, 0,
		    0x10000000U + i, 0) != 0 ||
		    run_job(&f, GDI_JOB_FLAG_TEST_FAULT, 0x2000 + i, 0,
		    0, 1) != 0 ||
		    expect_ok(gdi_accel_reset(f.rf_fd,
		    GDI_RESET_FLAG_NONE), "fault reset") != 0 ||
		    run_job(&f, GDI_JOB_FLAG_TEST_STUCK, 0x3000 + i,
		    ms(50), 0, 1) != 0 ||
		    expect_ok(gdi_accel_reset(f.rf_fd,
		    GDI_RESET_FLAG_NONE), "timeout reset") != 0 ||
		    run_job(&f, GDI_JOB_FLAG_NONE, 0x4000 + i, 0,
		    0x20000000U + i, 0) != 0) {
			(void) fprintf(stderr, "reset stress cycle %u failed\n",
			    i);
			goto out;
		}
		faults++;
		timeouts++;
	}
	if (dlg.gdlg_handle != 0) {
		(void) gdi_accel_delegation_destroy(f.rf_fd,
		    dlg.gdlg_handle);
		dlg.gdlg_handle = 0;
	}
	if (test_reset_race(render_path) != 0 ||
	    test_close_active(render_path) != 0) {
		(void) fprintf(stderr, "reset stress race failed\n");
		goto out;
	}
	(void) printf("gate-f-igfx-reset-stress: ok cycles=%u faults=%u "
	    "timeouts=%u\n", RS_CYCLES, faults, timeouts);
	rc = EXIT_SUCCESS;
out:
	if (dlg.gdlg_handle != 0)
		(void) gdi_accel_delegation_destroy(f.rf_fd,
		    dlg.gdlg_handle);
	fixture_fini(&f);
	return (rc);
}
