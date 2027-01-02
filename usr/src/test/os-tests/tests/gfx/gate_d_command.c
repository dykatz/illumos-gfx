/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D synthetic command-submission contract: engine command capability,
 * command descriptor validation, VM mapping/read-permission checks,
 * provider command rejection, dependency/cancel lifecycle, idempotent token
 * retry and libgfx command submission helper.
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
		    CMD_TIMEOUT_NS), "job fence") != 0)
			return (-1);
	} else if (expect_errno(gfx_sync_wait_one(fd, js->gjs_fence_handle,
	    0, CMD_TIMEOUT_NS), EIO, "error job fence") != 0) {
		return (-1);
	}
	if (expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq),
	    "job query") != 0 || jq.gjq_state != expect_state) {
		(void) fprintf(stderr, "job state=%u expected=%u\n",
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

static int
test_command_job(int fd, uint32_t q, uint32_t vm, uint32_t cmd_bo,
    uint32_t data_bo, volatile uint32_t *cmd_words, uint64_t token)
{
	gdi_ioc_job_submit_t js;
	gfx_command_desc_t cmd;
	uint32_t data_va = (uint32_t)DATA_VA;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&cmd, 0, sizeof (cmd));
	cmd_words[0] = CMD_MI_NOOP;
	cmd_words[1] = CMD_MI_STORE_DWORD_IMM_GEN4;
	cmd_words[2] = data_va;
	cmd_words[3] = 0;
	cmd_words[4] = 0x12345678U;
	cmd_words[5] = CMD_MI_USER_INTERRUPT;
	cmd_words[6] = CMD_MI_BATCH_BUFFER_END;
	__sync_synchronize();

	js.gjs_queue_handle = q;
	js.gjs_vm_handle = vm;
	js.gjs_token = token;
	js.gjs_timeout_ns = CMD_TIMEOUT_NS;
	cmd.gcd_bo_handle = cmd_bo;
	cmd.gcd_flags = 0;
	cmd.gcd_va = CMD_VA;
	cmd.gcd_length = 7U * sizeof (uint32_t);
	if (expect_ok(gfx_job_submit_command(fd, &cmd, &js),
	    "command job submit") != 0)
		return (-1);
	if (wait_job(fd, &js, GDI_JOB_STATE_COMPLETED) != 0) {
		finish_job(fd, &js);
		return (-1);
	}
	/* Idempotent token retry returns the same handles. */
	{
		gdi_ioc_job_submit_t retry;
		gfx_command_desc_t rcmd;

		(void) memset(&retry, 0, sizeof (retry));
		(void) memset(&rcmd, 0, sizeof (rcmd));
		retry.gjs_queue_handle = q;
		retry.gjs_vm_handle = vm;
		retry.gjs_token = token;
		retry.gjs_timeout_ns = CMD_TIMEOUT_NS;
		rcmd.gcd_bo_handle = cmd_bo;
		rcmd.gcd_va = CMD_VA;
		rcmd.gcd_length = 7U * sizeof (uint32_t);
		if (expect_ok(gfx_job_submit_command(fd, &rcmd, &retry),
		    "command token retry") != 0 ||
		    retry.gjs_job_handle != js.gjs_job_handle ||
		    retry.gjs_fence_handle != js.gjs_fence_handle) {
			(void) fprintf(stderr,
			    "command token retry mismatch\n");
			finish_job(fd, &js);
			return (-1);
		}
	}
	finish_job(fd, &js);
	(void) data_bo;
	return (0);
}

static int
test_command_validation(int fd, uint32_t q, uint32_t vm, uint32_t cmd_bo,
    uint32_t data_bo, volatile uint32_t *cmd_words)
{
	gdi_ioc_job_submit_t js;
	gfx_command_desc_t cmd;
	uint32_t data_va = (uint32_t)DATA_VA;
	int rc = -1;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&cmd, 0, sizeof (cmd));
	/* Core rejects command jobs without VM, queue or command BO. */
	js.gjs_flags = GDI_JOB_FLAG_COMMAND;
	js.gjs_cmd_bo_handle = cmd_bo;
	js.gjs_cmd_va = CMD_VA;
	js.gjs_cmd_length = 8;
	js.gjs_token = 0x2001;
	if (expect_errno(gfx_job_submit(fd, &js), EINVAL,
	    "command without VM/queue") != 0)
		return (-1);
	js.gjs_vm_handle = vm;
	js.gjs_queue_handle = q;
	js.gjs_cmd_length = 0;
	js.gjs_token = 0x2002;
	if (expect_errno(gfx_job_submit(fd, &js), EINVAL,
	    "zero command length") != 0 ||
	    (js.gjs_cmd_length = GDI_COMMAND_MAX_LENGTH + 4U,
	    js.gjs_token = 0x2003,
	    expect_errno(gfx_job_submit(fd, &js), EINVAL,
	    "oversized command") != 0) ||
	    (js.gjs_cmd_length = 8,
	    js.gjs_cmd_va = CMD_VA + 1,
	    js.gjs_token = 0x2004,
	    expect_errno(gfx_job_submit(fd, &js), EINVAL,
	    "unaligned command VA") != 0) ||
	    (js.gjs_cmd_va = CMD_VA,
	    js.gjs_flags = GDI_JOB_FLAG_COMMAND | GDI_JOB_FLAG_TEST_STUCK,
	    js.gjs_token = 0x2005,
	    expect_errno(gfx_job_submit(fd, &js), EINVAL,
	    "command with test flag") != 0) ||
	    (js.gjs_flags = GDI_JOB_FLAG_COMMAND,
	    js.gjs_cmd_bo_handle = 0xffffU,
	    js.gjs_token = 0x2006,
	    expect_errno(gfx_job_submit(fd, &js), EBADF,
	    "bad command BO handle") != 0) ||
	    (js.gjs_cmd_bo_handle = cmd_bo,
	    js.gjs_cmd_va = CMD_VA + 0x100000ULL,
	    js.gjs_token = 0x2007,
	    expect_errno(gfx_job_submit(fd, &js), ENOENT,
	    "unmapped command VA") != 0))
		return (-1);
	/* Non-command job must not carry command fields. */
	(void) memset(&js, 0, sizeof (js));
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = data_bo;
	js.gjs_cmd_va = CMD_VA;
	js.gjs_cmd_length = 8;
	js.gjs_token = 0x2008;
	if (expect_errno(gfx_job_submit(fd, &js), EINVAL,
	    "fixed job with command fields") != 0)
		return (-1);

	/* Provider command rejection terminalizes the job with error fence. */
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&cmd, 0, sizeof (cmd));
	cmd_words[0] = 0xffffffffU;
	__sync_synchronize();
	js.gjs_queue_handle = q;
	js.gjs_vm_handle = vm;
	js.gjs_token = 0x2009;
	js.gjs_timeout_ns = CMD_TIMEOUT_NS;
	cmd.gcd_bo_handle = cmd_bo;
	cmd.gcd_va = CMD_VA;
	cmd.gcd_length = 4U;
	if (expect_ok(gfx_job_submit_command(fd, &cmd, &js),
	    "rejected command submit") != 0)
		return (-1);
	if (wait_job(fd, &js, GDI_JOB_STATE_ERROR) != 0)
		goto out;
	finish_job(fd, &js);

	/* Pending command job can be canceled through the job lifecycle. */
	{
		gdi_ioc_sync_create_t sc;
		gdi_ioc_job_query_t jq;
		uint32_t dep = 0;

		(void) memset(&sc, 0, sizeof (sc));
		if (expect_ok(gfx_sync_create(fd, GDI_SYNC_KIND_BINARY, 0,
		    0, 0, &sc), "command dep create") != 0)
			return (-1);
		dep = sc.gsc_handle;
		cmd_words[0] = CMD_MI_NOOP;
		cmd_words[1] = CMD_MI_BATCH_BUFFER_END;
		__sync_synchronize();
		(void) memset(&js, 0, sizeof (js));
		(void) memset(&cmd, 0, sizeof (cmd));
		js.gjs_queue_handle = q;
		js.gjs_vm_handle = vm;
		js.gjs_dep_count = 1;
		js.gjs_dep_handles[0] = dep;
		js.gjs_token = 0x200a;
		js.gjs_timeout_ns = CMD_TIMEOUT_NS;
		cmd.gcd_bo_handle = cmd_bo;
		cmd.gcd_va = CMD_VA;
		cmd.gcd_length = 8U;
		if (expect_ok(gfx_job_submit_command(fd, &cmd, &js),
		    "pending command submit") != 0 ||
		    js.gjs_state != GDI_JOB_STATE_PENDING ||
		    expect_ok(gfx_job_cancel(fd, js.gjs_job_handle),
		    "cancel pending command") != 0 ||
		    expect_ok(gfx_job_query(fd, js.gjs_job_handle, &jq),
		    "query canceled command") != 0 ||
		    jq.gjq_state != GDI_JOB_STATE_CANCELED ||
		    expect_errno(gfx_sync_wait_one(fd, js.gjs_fence_handle,
		    0, CMD_TIMEOUT_NS), EIO, "canceled command fence") != 0) {
			(void) gfx_sync_destroy(fd, dep);
			goto out;
		}
		finish_job(fd, &js);
		(void) gfx_sync_destroy(fd, dep);
	}
	rc = 0;
out:
	if (js.gjs_job_handle != 0 || js.gjs_fence_handle != 0)
		finish_job(fd, &js);
	(void) data_va;
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_bo_create_t cmd_bo;
	gdi_ioc_bo_create_t data_bo;
	volatile uint32_t *cmd_words = NULL;
	volatile uint32_t *data_words = NULL;
	uint32_t q = 0;
	uint32_t vm = 0;
	uint32_t cmd_map = 0;
	uint32_t data_map = 0;
	int display = -1;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(&qc, 0, sizeof (qc));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&cmd_bo, 0, sizeof (cmd_bo));
	(void) memset(&data_bo, 0, sizeof (data_bo));
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (expect_ok(gfx_engine_query(render, &eq), "engine query") != 0 ||
	    eq.geq_count == 0 ||
	    (eq.geq_engines[0].gei_capabilities &
	    GDI_ENGINE_CAP_USER_COMMAND) == 0) {
		(void) fprintf(stderr, "synthetic engine lacks command cap\n");
		goto out;
	}
	if (expect_ok(gfx_queue_create(render, 0, 0, 4, &qc),
	    "queue create") != 0)
		goto out;
	q = qc.gqc_handle;
	if (expect_ok(gfx_vm_create(render, CMD_VM_BYTES, &vmc),
	    "VM create") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gfx_bo_create(render, CMD_BO_BYTES, NULL, 0,
	    &cmd_bo), "command BO create") != 0 ||
	    expect_ok(gfx_bo_create(render, CMD_BO_BYTES, NULL, 0,
	    &data_bo), "data BO create") != 0)
		goto out;
	cmd_words = mmap(NULL, (size_t)cmd_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)cmd_bo.gbc_mmap_offset);
	data_words = mmap(NULL, (size_t)data_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)data_bo.gbc_mmap_offset);
	if (cmd_words == MAP_FAILED || data_words == MAP_FAILED) {
		cmd_words = NULL;
		data_words = NULL;
		goto out;
	}
	if (expect_ok(gfx_vm_bind(render, vm, cmd_bo.gbc_handle, CMD_VA,
	    CMD_BO_BYTES, GDI_VM_PROT_READ, 0, &cmd_map),
	    "command VM bind") != 0 ||
	    expect_ok(gfx_vm_bind(render, vm, data_bo.gbc_handle, DATA_VA,
	    CMD_BO_BYTES, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0,
	    &data_map), "data VM bind") != 0)
		goto out;
	if (test_command_job(render, q, vm, cmd_bo.gbc_handle,
	    data_bo.gbc_handle, cmd_words, 0x1001) != 0 ||
	    test_command_validation(render, q, vm, cmd_bo.gbc_handle,
	    data_bo.gbc_handle, cmd_words) != 0)
		goto out;
	(void) printf("gate-d-command: ok capability store reject "
	    "validation pending retry\n");
	rc = EXIT_SUCCESS;
out:
	if (cmd_words != NULL)
		(void) munmap((void *)cmd_words, (size_t)cmd_bo.gbc_alloc_size);
	if (data_words != NULL)
		(void) munmap((void *)data_words,
		    (size_t)data_bo.gbc_alloc_size);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (cmd_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, cmd_bo.gbc_handle);
	if (data_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, data_bo.gbc_handle);
	if (q != 0)
		(void) gfx_queue_destroy(render, q);
	if (display >= 0)
		(void) close(display);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
