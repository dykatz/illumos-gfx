/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx user command-buffer submission: both fixed engines advertise
 * GDI_ENGINE_CAP_USER_COMMAND, execute a validated command buffer that
 * stores into the caller's VM mapping, reject invalid/out-of-VM/read-only
 * writes fail-closed, and preserve core mapping validation.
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

#define	CMD_BO_BYTES	8192ULL
#define	CMD_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	CMD_VA		0x00200000ULL
#define	DATA_VA		0x00300000ULL
#define	RO_VA		0x00380000ULL
#define	CMD_TIMEOUT_NS	(10ULL * 1000000000ULL)

#define	CMD_MI_NOOP			0x00000000U
#define	CMD_MI_USER_INTERRUPT		0x01000000U
#define	CMD_MI_STORE_DWORD_IMM_GEN4	0x10000002U
#define	CMD_MI_BATCH_BUFFER_END		0x05000000U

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
wait_job(int fd, gdi_ioc_job_submit_t *js, uint32_t expect_state)
{
	gdi_ioc_job_query_t jq;

	if (expect_state == GDI_JOB_STATE_COMPLETED) {
		if (expect_ok(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
		    CMD_TIMEOUT_NS), "command job fence") != 0)
			return (-1);
	} else if (expect_errno(gfx_sync_wait_one(fd, js->gjs_fence_handle,
	    0, CMD_TIMEOUT_NS), EIO, "command error fence") != 0) {
		return (-1);
	}
	if (expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq),
	    "command job query") != 0 || jq.gjq_state != expect_state) {
		(void) fprintf(stderr, "command job state=%u expected=%u\n",
		    jq.gjq_state, expect_state);
		return (-1);
	}
	return (0);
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

static void
build_store_cmd(volatile uint32_t *words, uint64_t dest, uint32_t pattern)
{
	words[0] = CMD_MI_NOOP;
	words[1] = CMD_MI_STORE_DWORD_IMM_GEN4;
	words[2] = (uint32_t)dest;
	words[3] = (uint32_t)(dest >> 32);
	words[4] = pattern;
	words[5] = CMD_MI_USER_INTERRUPT;
	words[6] = CMD_MI_BATCH_BUFFER_END;
	__sync_synchronize();
}

static int
submit_command(int fd, uint32_t queue, uint32_t vm, uint32_t cmd_bo,
    uint64_t cmd_va, uint64_t cmd_len, uint64_t token,
    gdi_ioc_job_submit_t *js)
{
	gfx_command_desc_t cmd;

	(void) memset(js, 0, sizeof (*js));
	(void) memset(&cmd, 0, sizeof (cmd));
	js->gjs_queue_handle = queue;
	js->gjs_vm_handle = vm;
	js->gjs_token = token;
	js->gjs_timeout_ns = CMD_TIMEOUT_NS;
	cmd.gcd_bo_handle = cmd_bo;
	cmd.gcd_flags = 0;
	cmd.gcd_va = cmd_va;
	cmd.gcd_length = cmd_len;
	return (gfx_job_submit_command(fd, &cmd, js));
}

static int
test_engines(int fd, uint32_t q0, uint32_t q1, uint32_t vm, uint32_t cmd_bo,
    uint32_t data_bo, volatile uint32_t *cmd_words,
    volatile uint32_t *data_words)
{
	gdi_ioc_job_submit_t js;
	uint32_t q[2];
	uint32_t pattern[2];
	uint32_t e;
	int rc = -1;

	q[0] = q0;
	q[1] = q1;
	pattern[0] = 0x1111a1a1U;
	pattern[1] = 0x2222b2b2U;
	for (e = 0; e < 2; e++) {
		build_store_cmd(cmd_words, DATA_VA, pattern[e]);
		data_words[0] = 0;
		__sync_synchronize();
		if (expect_ok(submit_command(fd, q[e], vm, cmd_bo, CMD_VA,
		    7U * sizeof (uint32_t), 0x3000 + e, &js),
		    "command submit") != 0 ||
		    wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0 ||
		    data_words[0] != pattern[e]) {
			(void) fprintf(stderr,
			    "engine %u command result=0x%x expected=0x%x\n",
			    e, data_words[0], pattern[e]);
			finish_job(fd, &js);
			return (-1);
		}
		finish_job(fd, &js);
	}
	rc = 0;
	(void) data_bo;
	return (rc);
}

static int
test_rejections(int fd, uint32_t q0, uint32_t vm, uint32_t cmd_bo,
    uint32_t ro_bo, volatile uint32_t *cmd_words,
    volatile uint32_t *data_words)
{
	gdi_ioc_job_submit_t js;
	gfx_command_desc_t cmd;
	uint32_t saved;
	int rc = -1;

	/* Invalid command word must fail the job without touching memory. */
	build_store_cmd(cmd_words, DATA_VA, 0x3333c3c3U);
	data_words[0] = 0x5a5a5a5aU;
	cmd_words[0] = 0xffffffffU;
	__sync_synchronize();
	if (expect_ok(submit_command(fd, q0, vm, cmd_bo, CMD_VA,
	    7U * sizeof (uint32_t), 0x3101, &js),
	    "invalid command submit") != 0)
		return (-1);
	if (wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0 ||
	    data_words[0] != 0x5a5a5a5aU) {
		finish_job(fd, &js);
		return (-1);
	}
	finish_job(fd, &js);

	/* Store outside any VM mapping must be rejected by validation. */
	build_store_cmd(cmd_words, DATA_VA + CMD_VM_BYTES,
	    0x4444d4d4U);
	data_words[0] = 0x5a5a5a5aU;
	__sync_synchronize();
	if (expect_ok(submit_command(fd, q0, vm, cmd_bo, CMD_VA,
	    7U * sizeof (uint32_t), 0x3102, &js),
	    "unmapped store submit") != 0)
		return (-1);
	if (wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0 ||
	    data_words[0] != 0x5a5a5a5aU) {
		finish_job(fd, &js);
		return (-1);
	}
	finish_job(fd, &js);

	/* Store to a read-only mapping must be rejected by validation. */
	build_store_cmd(cmd_words, RO_VA, 0x5555e5e5U);
	__sync_synchronize();
	if (expect_ok(submit_command(fd, q0, vm, cmd_bo, CMD_VA,
	    7U * sizeof (uint32_t), 0x3103, &js),
	    "readonly store submit") != 0)
		return (-1);
	if (wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0) {
		finish_job(fd, &js);
		return (-1);
	}
	finish_job(fd, &js);

	/* Core rejects unmapped command VA and invalid command flags. */
	build_store_cmd(cmd_words, DATA_VA, 0x6666f6f6U);
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&cmd, 0, sizeof (cmd));
	js.gjs_queue_handle = q0;
	js.gjs_vm_handle = vm;
	js.gjs_token = 0x3104;
	cmd.gcd_bo_handle = cmd_bo;
	cmd.gcd_va = CMD_VA + 0x100000ULL;
	cmd.gcd_length = 7U * sizeof (uint32_t);
	if (expect_errno(gfx_job_submit_command(fd, &cmd, &js), ENOENT,
	    "unmapped command VA") != 0)
		return (-1);
	js.gjs_token = 0x3105;
	cmd.gcd_va = CMD_VA;
	cmd.gcd_flags = 1;
	if (expect_errno(gfx_job_submit_command(fd, &cmd, &js), EINVAL,
	    "invalid command flags") != 0)
		return (-1);
	(void) ro_bo;
	(void) saved;
	rc = 0;
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc0;
	gdi_ioc_queue_create_t qc1;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_bo_create_t cmd_bo;
	gdi_ioc_bo_create_t data_bo;
	gdi_ioc_bo_create_t ro_bo;
	volatile uint32_t *cmd_words = NULL;
	volatile uint32_t *data_words = NULL;
	volatile uint32_t *ro_words = NULL;
	uint32_t q0 = 0;
	uint32_t q1 = 0;
	uint32_t vm = 0;
	uint32_t cmd_map = 0;
	uint32_t data_map = 0;
	uint32_t ro_map = 0;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&qc0, 0, sizeof (qc0));
	(void) memset(&qc1, 0, sizeof (qc1));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&cmd_bo, 0, sizeof (cmd_bo));
	(void) memset(&data_bo, 0, sizeof (data_bo));
	(void) memset(&ro_bo, 0, sizeof (ro_bo));
	render = open_node(render_path);
	if (render < 0)
		goto out;
	if (expect_ok(gfx_engine_query(render, &eq), "engine query") != 0 ||
	    eq.geq_count != 2 ||
	    (eq.geq_engines[0].gei_capabilities &
	    GDI_ENGINE_CAP_USER_COMMAND) == 0 ||
	    (eq.geq_engines[1].gei_capabilities &
	    GDI_ENGINE_CAP_USER_COMMAND) == 0) {
		(void) fprintf(stderr,
		    "igfx engines lack command capability\n");
		goto out;
	}
	if (expect_ok(gfx_queue_create(render, 0, 0, 4, &qc0),
	    "engine 0 queue") != 0 ||
	    expect_ok(gfx_queue_create(render, 1, 0, 4, &qc1),
	    "engine 1 queue") != 0)
		goto out;
	q0 = qc0.gqc_handle;
	q1 = qc1.gqc_handle;
	if (expect_ok(gfx_vm_create(render, CMD_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_bo_create(render, CMD_BO_BYTES, NULL, 0,
	    &cmd_bo), "command BO create") != 0 ||
	    expect_ok(gfx_bo_create(render, CMD_BO_BYTES, NULL, 0,
	    &data_bo), "data BO create") != 0 ||
	    expect_ok(gfx_bo_create(render, CMD_BO_BYTES, NULL, 0,
	    &ro_bo), "readonly BO create") != 0)
		goto out;
	cmd_words = mmap(NULL, (size_t)cmd_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)cmd_bo.gbc_mmap_offset);
	data_words = mmap(NULL, (size_t)data_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)data_bo.gbc_mmap_offset);
	ro_words = mmap(NULL, (size_t)ro_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)ro_bo.gbc_mmap_offset);
	if (cmd_words == MAP_FAILED || data_words == MAP_FAILED ||
	    ro_words == MAP_FAILED) {
		cmd_words = NULL;
		data_words = NULL;
		ro_words = NULL;
		goto out;
	}
	if (expect_ok(gfx_vm_bind(render, vm, cmd_bo.gbc_handle, CMD_VA,
	    CMD_BO_BYTES, GDI_VM_PROT_READ, 0, &cmd_map),
	    "command VM bind") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, data_bo.gbc_handle, DATA_VA,
	    CMD_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &data_map), "data VM bind") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, ro_bo.gbc_handle, RO_VA,
	    CMD_BO_BYTES, GDI_VM_PROT_READ, 0, &ro_map),
	    "readonly VM bind") != 0)
		goto out;
	if (test_engines(render, q0, q1, vm, cmd_bo.gbc_handle,
	    data_bo.gbc_handle, cmd_words, data_words) != 0 ||
	    test_rejections(render, q0, vm, cmd_bo.gbc_handle,
	    ro_bo.gbc_handle, cmd_words, data_words) != 0)
		goto out;
	(void) printf("gate-f-igfx-command: ok bcs rcs store reject "
	    "readonly unmapped\n");
	rc = EXIT_SUCCESS;
out:
	if (cmd_words != NULL)
		(void) munmap((void *)cmd_words, (size_t)cmd_bo.gbc_alloc_size);
	if (data_words != NULL)
		(void) munmap((void *)data_words,
		    (size_t)data_bo.gbc_alloc_size);
	if (ro_words != NULL)
		(void) munmap((void *)ro_words, (size_t)ro_bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (cmd_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, cmd_bo.gbc_handle);
	if (data_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, data_bo.gbc_handle);
	if (ro_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, ro_bo.gbc_handle);
	if (q1 != 0)
		(void) gfx_queue_destroy(render, q1);
	if (q0 != 0)
		(void) gfx_queue_destroy(render, q0);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
