/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx concurrent multi-engine execution: verifies all four engines
 * can be active simultaneously, cancellation/timeout/fault/reset on one
 * engine does not stall or abort active work on another engine, provider-wide
 * reset terminalizes all four active jobs and recovers every engine, and
 * validated command jobs execute concurrently on all four engines.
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

#define	CONC_ENGINES		4U
#define	CONC_BO_BYTES		8192ULL
#define	CONC_VM_BYTES		(4ULL * 1024ULL * 1024ULL)
#define	CONC_CMD_VA		0x00200000ULL
#define	CONC_DATA_VA		0x00300000ULL
#define	CONC_TIMEOUT_NS		(10ULL * 1000000000ULL)
#define	CONC_SHORT_NS		(50ULL * 1000000ULL)

#define	CONC_MI_NOOP			0x00000000U
#define	CONC_MI_USER_INTERRUPT		0x01000000U
#define	CONC_MI_STORE_DWORD_IMM_GEN4	0x10000002U
#define	CONC_MI_BATCH_BUFFER_END	0x05000000U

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

static void
finish_job(int fd, gdi_ioc_job_submit_t *js)
{
	if (js->gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, js->gjs_job_handle);
	if (js->gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, js->gjs_fence_handle);
	(void) memset(js, 0, sizeof (*js));
}

static int
submit_fixed(int fd, uint32_t queue, uint32_t bo, uint32_t flags,
    uint64_t token, uint64_t timeout_ns, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_queue_handle = queue;
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	js->gjs_timeout_ns = timeout_ns;
	return (gfx_job_submit(fd, js));
}

static int
wait_job(int fd, gdi_ioc_job_submit_t *js, uint32_t expect_state)
{
	gdi_ioc_job_query_t jq;

	if (expect_state == GDI_JOB_STATE_COMPLETED) {
		if (expect_ok(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
		    CONC_TIMEOUT_NS), "job fence") != 0)
			return (-1);
	} else if (expect_errno(gfx_sync_wait_one(fd, js->gjs_fence_handle,
	    0, CONC_TIMEOUT_NS), EIO, "error job fence") != 0) {
		return (-1);
	}
	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq),
	    "job query") != 0 || jq.gjq_state != expect_state) {
		(void) fprintf(stderr, "job state=%u expected=%u\n",
		    jq.gjq_state, expect_state);
		return (-1);
	}
	return (0);
}

static int
job_state(int fd, uint32_t handle, uint32_t *state)
{
	gdi_ioc_job_query_t jq;

	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gfx_job_query(fd, handle, &jq), "job state query") != 0)
		return (-1);
	*state = jq.gjq_state;
	return (0);
}

static int
cancel_job(int fd, gdi_ioc_job_submit_t *js)
{
	if (expect_ok(gfx_job_cancel(fd, js->gjs_job_handle),
	    "job cancel") != 0 ||
	    wait_job(fd, js, GDI_JOB_STATE_CANCELED) != 0)
		return (-1);
	finish_job(fd, js);
	return (0);
}

static int
run_normal(int fd, uint32_t queue, uint32_t bo, uint64_t token,
    volatile uint32_t *words, uint32_t pattern)
{
	gdi_ioc_job_submit_t js;
	int rc = -1;

	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	if (expect_ok(submit_fixed(fd, queue, bo, 0, token, 0, &js),
	    "normal submit") != 0)
		return (-1);
	if (wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
	    words[1] != pattern) {
		(void) fprintf(stderr,
		    "normal readback=0x%x expected=0x%x\n", words[1],
		    pattern);
		goto out;
	}
	rc = 0;
out:
	finish_job(fd, &js);
	return (rc);
}

static int
test_simultaneous_and_cancel(int fd, const uint32_t *q, uint32_t bo)
{
	gdi_ioc_job_submit_t js[CONC_ENGINES];
	uint32_t state;
	uint32_t e;
	int rc = -1;

	(void) memset(js, 0, sizeof (js));
	for (e = 0; e < CONC_ENGINES; e++) {
		if (expect_ok(submit_fixed(fd, q[e], bo,
		    GDI_JOB_FLAG_TEST_STUCK, 0x100 + e, 0, &js[e]),
		    "simultaneous stuck submit") != 0 ||
		    js[e].gjs_state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u stuck state=%u expected ACTIVE\n",
			    e, js[e].gjs_state);
			goto out;
		}
	}
	for (e = 0; e < CONC_ENGINES; e++) {
		if (job_state(fd, js[e].gjs_job_handle, &state) != 0 ||
		    state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u active state=%u\n", e, state);
			goto out;
		}
	}
	for (e = 0; e < CONC_ENGINES; e++) {
		if (cancel_job(fd, &js[e]) != 0)
			goto out;
	}
	rc = 0;
out:
	for (e = 0; e < CONC_ENGINES; e++)
		finish_job(fd, &js[e]);
	return (rc);
}

static int
test_independent_progress(int fd, const uint32_t *q, uint32_t bo,
    volatile uint32_t *words)
{
	gdi_ioc_job_submit_t stuck;
	gdi_ioc_job_submit_t normal;
	uint32_t state;
	uint32_t e;
	uint32_t other;
	int rc = -1;

	(void) memset(&stuck, 0, sizeof (stuck));
	(void) memset(&normal, 0, sizeof (normal));
	for (e = 0; e < CONC_ENGINES; e++) {
		other = (e + 1) % CONC_ENGINES;
		if (expect_ok(submit_fixed(fd, q[e], bo,
		    GDI_JOB_FLAG_TEST_STUCK, 0x200 + e, 0, &stuck),
		    "stuck submit") != 0 ||
		    stuck.gjs_state != GDI_JOB_STATE_ACTIVE)
			goto out;
		if (run_normal(fd, q[other], bo, 0x210 + e, words,
		    0x40000000U + e) != 0)
			goto out;
		if (job_state(fd, stuck.gjs_job_handle, &state) != 0 ||
		    state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u stuck changed state=%u\n", e, state);
			goto out;
		}
		if (cancel_job(fd, &stuck) != 0)
			goto out;
	}
	rc = 0;
out:
	finish_job(fd, &normal);
	finish_job(fd, &stuck);
	return (rc);
}

static int
test_timeout_isolation(int fd, const uint32_t *q, uint32_t bo,
    volatile uint32_t *words)
{
	gdi_ioc_job_submit_t stuck;
	gdi_ioc_job_submit_t normal;
	uint32_t e;
	uint32_t other;
	int rc = -1;

	(void) memset(&stuck, 0, sizeof (stuck));
	(void) memset(&normal, 0, sizeof (normal));
	for (e = 0; e < CONC_ENGINES; e++) {
		other = (e + 1) % CONC_ENGINES;
		if (expect_ok(submit_fixed(fd, q[e], bo,
		    GDI_JOB_FLAG_TEST_STUCK, 0x300 + e, CONC_SHORT_NS,
		    &stuck), "timeout stuck submit") != 0 ||
		    stuck.gjs_state != GDI_JOB_STATE_ACTIVE)
			goto out;
		if (run_normal(fd, q[other], bo, 0x310 + e, words,
		    0x50000000U + e) != 0 ||
		    wait_job(fd, &stuck, GDI_JOB_STATE_ERROR) != 0)
			goto out;
		finish_job(fd, &stuck);
	}
	rc = 0;
out:
	finish_job(fd, &normal);
	finish_job(fd, &stuck);
	return (rc);
}

static int
test_fault_isolation(int fd, const uint32_t *q, uint32_t bo,
    volatile uint32_t *words)
{
	gdi_ioc_job_submit_t stuck;
	gdi_ioc_job_submit_t fault;
	uint32_t state;
	uint32_t e;
	uint32_t other;
	int rc = -1;

	(void) memset(&stuck, 0, sizeof (stuck));
	(void) memset(&fault, 0, sizeof (fault));
	for (e = 0; e < CONC_ENGINES; e++) {
		other = (e + 1) % CONC_ENGINES;
		if (expect_ok(submit_fixed(fd, q[e], bo,
		    GDI_JOB_FLAG_TEST_STUCK, 0x400 + e, 0, &stuck),
		    "fault isolation stuck submit") != 0 ||
		    stuck.gjs_state != GDI_JOB_STATE_ACTIVE)
			goto out;
		if (expect_ok(submit_fixed(fd, q[other], bo,
		    GDI_JOB_FLAG_TEST_FAULT, 0x410 + e, 0, &fault),
		    "fault submit") != 0 ||
		    wait_job(fd, &fault, GDI_JOB_STATE_ERROR) != 0)
			goto out;
		finish_job(fd, &fault);
		if (job_state(fd, stuck.gjs_job_handle, &state) != 0 ||
		    state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u stuck changed after fault on %u: "
			    "state=%u\n", e, other, state);
			goto out;
		}
		if (run_normal(fd, q[other], bo, 0x420 + e, words,
		    0x60000000U + e) != 0)
			goto out;
		if (cancel_job(fd, &stuck) != 0)
			goto out;
	}
	rc = 0;
out:
	finish_job(fd, &fault);
	finish_job(fd, &stuck);
	return (rc);
}

static int
test_provider_reset(int fd, const uint32_t *q, uint32_t bo,
    volatile uint32_t *words)
{
	gdi_ioc_delegation_t dlg;
	gdi_ioc_job_submit_t js[CONC_ENGINES];
	uint32_t e;
	int rc = -1;

	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(js, 0, sizeof (js));
	if (expect_ok(gfx_accel_delegation_create(fd,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0)
		return (-1);
	for (e = 0; e < CONC_ENGINES; e++) {
		if (expect_ok(submit_fixed(fd, q[e], bo,
		    GDI_JOB_FLAG_TEST_STUCK, 0x500 + e, 0, &js[e]),
		    "reset stuck submit") != 0 ||
		    js[e].gjs_state != GDI_JOB_STATE_ACTIVE) {
			(void) fprintf(stderr,
			    "engine %u reset stuck state=%u\n", e,
			    js[e].gjs_state);
			goto out;
		}
	}
	if (expect_ok(gfx_accel_reset(fd, GDI_RESET_FLAG_NONE),
	    "provider reset") != 0)
		goto out;
	for (e = 0; e < CONC_ENGINES; e++) {
		if (wait_job(fd, &js[e], GDI_JOB_STATE_ERROR) != 0)
			goto out;
		finish_job(fd, &js[e]);
	}
	for (e = 0; e < CONC_ENGINES; e++) {
		if (run_normal(fd, q[e], bo, 0x510 + e, words,
		    0x70000000U + e) != 0)
			goto out;
	}
	rc = 0;
out:
	for (e = 0; e < CONC_ENGINES; e++)
		finish_job(fd, &js[e]);
	if (dlg.gdlg_handle != 0)
		(void) gfx_accel_delegation_destroy(fd, dlg.gdlg_handle);
	return (rc);
}

static int
test_close_reset(const char *render_path)
{
	gdi_ioc_queue_create_t qc;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_job_submit_t js[CONC_ENGINES];
	gdi_ioc_delegation_t dlg;
	volatile uint32_t *words = NULL;
	uint32_t q[CONC_ENGINES];
	uint32_t e;
	int fd = -1;
	int fd2 = -1;
	int rc = -1;

	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(js, 0, sizeof (js));
	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(q, 0, sizeof (q));
	fd = open_node(render_path);
	if (fd < 0)
		return (-1);
	for (e = 0; e < CONC_ENGINES; e++) {
		(void) memset(&qc, 0, sizeof (qc));
		if (expect_ok(gfx_queue_create(fd, e, 0, 4, &qc),
		    "close queue") != 0)
			goto out;
		q[e] = qc.gqc_handle;
	}
	if (expect_ok(gfx_bo_create(fd, CONC_BO_BYTES, NULL, 0, &bo),
	    "close BO") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}
	for (e = 0; e < CONC_ENGINES; e++) {
		if (expect_ok(submit_fixed(fd, q[e], bo.gbc_handle,
		    GDI_JOB_FLAG_TEST_STUCK, 0x700 + e, 0, &js[e]),
		    "close stuck submit") != 0 ||
		    js[e].gjs_state != GDI_JOB_STATE_ACTIVE)
			goto out;
	}
	(void) close(fd);
	fd = -1;
	if (words != NULL) {
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
		words = NULL;
	}
	fd2 = open_node(render_path);
	if (fd2 < 0 ||
	    expect_ok(gfx_accel_delegation_create(fd2,
	    GDI_DELEGATION_CAP_RESET, &dlg), "close reset delegation") != 0 ||
	    expect_ok(gfx_accel_reset(fd2, GDI_RESET_FLAG_NONE),
	    "close reset") != 0)
		goto out;
	if (dlg.gdlg_handle != 0) {
		(void) gfx_accel_delegation_destroy(fd2, dlg.gdlg_handle);
		dlg.gdlg_handle = 0;
	}
	(void) memset(&bo, 0, sizeof (bo));
	if (expect_ok(gfx_bo_create(fd2, CONC_BO_BYTES, NULL, 0, &bo),
	    "close recovery BO") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd2,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}
	(void) memset(&qc, 0, sizeof (qc));
	if (expect_ok(gfx_queue_create(fd2, 0, 0, 4, &qc),
	    "close recovery queue") != 0)
		goto out;
	if (run_normal(fd2, qc.gqc_handle, bo.gbc_handle, 0x710, words,
	    0x71007100U) != 0) {
		(void) gfx_queue_destroy(fd2, qc.gqc_handle);
		goto out;
	}
	(void) gfx_queue_destroy(fd2, qc.gqc_handle);
	rc = 0;
out:
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (dlg.gdlg_handle != 0 && fd2 >= 0)
		(void) gfx_accel_delegation_destroy(fd2, dlg.gdlg_handle);
	if (fd2 >= 0 && bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd2, bo.gbc_handle);
	if (fd2 >= 0)
		(void) close(fd2);
	if (fd >= 0)
		(void) close(fd);
	return (rc);
}

static void
build_store_cmd(volatile uint32_t *words, uint64_t dest, uint32_t pattern)
{
	words[0] = CONC_MI_NOOP;
	words[1] = CONC_MI_STORE_DWORD_IMM_GEN4;
	words[2] = (uint32_t)dest;
	words[3] = (uint32_t)(dest >> 32);
	words[4] = pattern;
	words[5] = CONC_MI_USER_INTERRUPT;
	words[6] = CONC_MI_BATCH_BUFFER_END;
	__sync_synchronize();
}

static int
test_concurrent_commands(int fd, const uint32_t *q)
{
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_bo_create_t cmd_bo;
	gdi_ioc_bo_create_t data_bo;
	gdi_ioc_job_submit_t js[CONC_ENGINES];
	gfx_command_desc_t cmd;
	volatile uint32_t *cmd_words = NULL;
	volatile uint32_t *data_words = NULL;
	uint32_t vm = 0;
	uint32_t cmd_map = 0;
	uint32_t data_map = 0;
	uint32_t pattern;
	uint32_t e;
	int rc = -1;

	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&cmd_bo, 0, sizeof (cmd_bo));
	(void) memset(&data_bo, 0, sizeof (data_bo));
	(void) memset(js, 0, sizeof (js));
	if (expect_ok(gfx_vm_create(fd, CONC_VM_BYTES, &vmc),
	    "command VM create") != 0)
		return (-1);
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_bo_create(fd, CONC_BO_BYTES, NULL, 0, &cmd_bo),
	    "command BO create") != 0 ||
	    expect_ok(gfx_bo_create(fd, CONC_BO_BYTES, NULL, 0, &data_bo),
	    "data BO create") != 0)
		goto out;
	cmd_words = mmap(NULL, (size_t)cmd_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)cmd_bo.gbc_mmap_offset);
	data_words = mmap(NULL, (size_t)data_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)data_bo.gbc_mmap_offset);
	if (cmd_words == MAP_FAILED || data_words == MAP_FAILED) {
		cmd_words = NULL;
		data_words = NULL;
		goto out;
	}
	if (expect_ok(gfx_vm_bind(fd, vm, cmd_bo.gbc_handle, CONC_CMD_VA,
	    CONC_BO_BYTES, GDI_VM_PROT_READ, 0, &cmd_map),
	    "command VM bind") != 0 ||
	    expect_ok(gfx_vm_bind(fd, vm, data_bo.gbc_handle,
	    CONC_DATA_VA, CONC_BO_BYTES,
	    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &data_map),
	    "data VM bind") != 0)
		goto out;
	for (e = 0; e < CONC_ENGINES; e++) {
		pattern = 0x1111a1a1U + e;
		data_words[e] = 0;
		build_store_cmd(cmd_words + e * 8, CONC_DATA_VA +
		    (uint64_t)e * sizeof (uint32_t), pattern);
		(void) memset(&js[e], 0, sizeof (js[e]));
		(void) memset(&cmd, 0, sizeof (cmd));
		js[e].gjs_queue_handle = q[e];
		js[e].gjs_vm_handle = vm;
		js[e].gjs_token = 0x600 + e;
		js[e].gjs_timeout_ns = CONC_TIMEOUT_NS;
		cmd.gcd_bo_handle = cmd_bo.gbc_handle;
		cmd.gcd_flags = 0;
		cmd.gcd_va = CONC_CMD_VA + (uint64_t)e * 32;
		cmd.gcd_length = 7U * sizeof (uint32_t);
		if (expect_ok(gfx_job_submit_command(fd, &cmd, &js[e]),
		    "command submit") != 0)
			goto out;
	}
	for (e = 0; e < CONC_ENGINES; e++) {
		pattern = 0x1111a1a1U + e;
		if (wait_job(fd, &js[e], GDI_JOB_STATE_COMPLETED) != 0 ||
		    data_words[e] != pattern) {
			(void) fprintf(stderr,
			    "engine %u command readback=0x%x expected=0x%x\n",
			    e, data_words[e], pattern);
			goto out;
		}
		finish_job(fd, &js[e]);
	}
	rc = 0;
out:
	for (e = 0; e < CONC_ENGINES; e++)
		finish_job(fd, &js[e]);
	if (cmd_words != NULL)
		(void) munmap((void *)cmd_words, (size_t)cmd_bo.gbc_alloc_size);
	if (data_words != NULL)
		(void) munmap((void *)data_words,
		    (size_t)data_bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(fd, vm);
	if (cmd_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, cmd_bo.gbc_handle);
	if (data_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(fd, data_bo.gbc_handle);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_bo_create_t bo;
	volatile uint32_t *words = NULL;
	uint32_t q[CONC_ENGINES];
	uint32_t e;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(q, 0, sizeof (q));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_engine_query(render, &eq), "engine query") != 0 ||
	    eq.geq_count != CONC_ENGINES) {
		(void) fprintf(stderr, "unexpected engine count %u\n",
		    eq.geq_count);
		goto out;
	}
	for (e = 0; e < CONC_ENGINES; e++) {
		(void) memset(&qc, 0, sizeof (qc));
		if (expect_ok(gfx_queue_create(render, e, 0, 4, &qc),
		    "engine queue") != 0)
			goto out;
		q[e] = qc.gqc_handle;
	}
	if (expect_ok(gfx_bo_create(render, CONC_BO_BYTES, NULL, 0, &bo),
	    "BO create") != 0)
		goto out;
	words = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo.gbc_mmap_offset);
	if (words == MAP_FAILED) {
		words = NULL;
		goto out;
	}
	if (test_simultaneous_and_cancel(render, q, bo.gbc_handle) != 0 ||
	    test_independent_progress(render, q, bo.gbc_handle,
	    words) != 0 ||
	    test_timeout_isolation(render, q, bo.gbc_handle, words) != 0 ||
	    test_fault_isolation(render, q, bo.gbc_handle, words) != 0 ||
	    test_provider_reset(render, q, bo.gbc_handle, words) != 0 ||
	    test_close_reset(render_path) != 0 ||
	    test_concurrent_commands(render, q) != 0)
		goto out;
	(void) printf("gate-f-igfx-concurrent: ok active cancel timeout "
	    "fault reset command\n");
	rc = EXIT_SUCCESS;
out:
	if (words != NULL)
		(void) munmap((void *)words, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	for (e = 0; e < CONC_ENGINES; e++) {
		if (q[e] != 0)
			(void) gfx_queue_destroy(render, q[e]);
	}
	if (render >= 0)
		(void) close(render);
	return (rc);
}
