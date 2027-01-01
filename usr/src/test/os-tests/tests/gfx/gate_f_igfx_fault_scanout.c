/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx fault containment under active scanout: verify injected
 * engine faults, job timeouts, failed-reset wedging and successful reset
 * recovery do not disturb active scanout, scanout release fences or
 * subsequent display commits.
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

#define	FS_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	FS_JOB_BYTES	8192ULL

typedef struct fs_commit {
	uint32_t fc_commit;
	uint32_t fc_cfence;
	uint32_t fc_rfence;
} fs_commit_t;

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

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static int
find_selected(int fd, gdi_ioc_display_topology_t *topo,
    uint32_t *selectedp)
{
	uint32_t i;

	if (expect_ok(gdi_display_topology(fd, topo),
	    "display topology") != 0)
		return (-1);
	for (i = 0; i < topo->gdt_connector_count; i++) {
		if (topo->gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			*selectedp = topo->gdt_connectors[i].gdcd_id;
			return (0);
		}
	}
	(void) fprintf(stderr, "no connected display connector\n");
	return (-1);
}

static const gdi_display_mode_desc_t *
preferred_mode(const gdi_ioc_display_modes_t *modes)
{
	uint32_t i;

	for (i = 0; i < modes->gdm_count; i++) {
		if ((modes->gdm_modes[i].gdmd_flags &
		    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0)
			return (&modes->gdm_modes[i]);
	}
	return (&modes->gdm_modes[0]);
}

static int
commit_start(int fd, uint32_t selected, uint32_t bo,
    const gdi_display_mode_desc_t *mode, fs_commit_t *out)
{
	gdi_ioc_display_commit_t c;

	(void) memset(out, 0, sizeof (*out));
	(void) memset(&c, 0, sizeof (c));
	c.gdc_size = sizeof (c);
	c.gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c.gdc_plane_count = 1;
	c.gdc_planes[0].gdps_plane_id = selected;
	c.gdc_planes[0].gdps_head_id = selected;
	c.gdc_planes[0].gdps_format = GDI_FORMAT_XRGB8888;
	c.gdc_planes[0].gdps_bo_handle = bo;
	c.gdc_planes[0].gdps_width = mode->gdmd_width;
	c.gdc_planes[0].gdps_height = mode->gdmd_height;
	c.gdc_planes[0].gdps_mode_id = mode->gdmd_id;
	c.gdc_planes[0].gdps_stride = mode_stride(mode->gdmd_width);
	c.gdc_head_count = 1;
	c.gdc_heads[0].gdhs_head_id = selected;
	c.gdc_heads[0].gdhs_connector_id = selected;
	c.gdc_heads[0].gdhs_mode_id = mode->gdmd_id;
	c.gdc_heads[0].gdhs_bpc = 8;
	c.gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c.gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;
	if (expect_ok(gdi_display_commit(fd, &c), "display commit") != 0)
		return (-1);
	out->fc_commit = c.gdc_handle;
	out->fc_cfence = c.gdc_completion_fence_handle;
	out->fc_rfence = c.gdc_release_fence_handle;
	return (0);
}

static int
wait_commit(int fd, const fs_commit_t *c, const char *what)
{
	gdi_ioc_display_owner_t owner;

	if (expect_ok(gdi_sync_wait_one(fd, c->fc_cfence, 0,
	    FS_TIMEOUT_NS), what) != 0)
		return (-1);
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gdi_display_owner_query(fd, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "active scanout count mismatch\n");
		return (-1);
	}
	return (0);
}

static int
query_fence(int fd, uint32_t fence, uint32_t expect, const char *what)
{
	gdi_ioc_sync_query_t sq;

	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gdi_sync_query(fd, fence, &sq), what) != 0)
		return (-1);
	if (sq.gsq_status != expect) {
		(void) fprintf(stderr, "%s: status %u expected %u\n",
		    what, sq.gsq_status, expect);
		return (-1);
	}
	return (0);
}

static int
job_state(int fd, uint32_t job, uint32_t expect, const char *what)
{
	gdi_ioc_job_query_t jq;

	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gdi_job_query(fd, job, &jq), what) != 0)
		return (-1);
	if (jq.gjq_state != expect) {
		(void) fprintf(stderr, "%s: state %u expected %u\n",
		    what, jq.gjq_state, expect);
		return (-1);
	}
	return (0);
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
submit_job(int fd, uint32_t bo, uint32_t flags, uint64_t token,
    uint64_t timeout_ns, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_bo_handle = bo;
	js->gjs_flags = flags;
	js->gjs_token = token;
	js->gjs_timeout_ns = timeout_ns;
	return (expect_ok(gdi_job_submit(fd, js), "job submit"));
}

static int
run_normal(int fd, uint32_t bo, uint64_t token, volatile uint32_t *words,
    uint32_t pattern)
{
	gdi_ioc_job_submit_t js;
	int rc = -1;

	words[0] = pattern;
	words[1] = 0;
	__sync_synchronize();
	if (submit_job(fd, bo, GDI_JOB_FLAG_NONE, token, 0, &js) != 0)
		return (-1);
	if (expect_ok(gdi_sync_wait_one(fd, js.gjs_fence_handle, 0,
	    FS_TIMEOUT_NS), "normal job fence") != 0 ||
	    words[1] != pattern) {
		(void) fprintf(stderr, "normal readback 0x%x expected 0x%x\n",
		    words[1], pattern);
		goto out;
	}
	rc = 0;
out:
	finish_job(fd, &js);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	gdi_display_mode_desc_t mode;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_bo_create_t fb_bo;
	gdi_ioc_bo_create_t job_bo;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_submit_t stuck;
	volatile uint32_t *fb_map = NULL;
	volatile uint32_t *job_map = NULL;
	uint64_t fb_len = 0;
	uint64_t job_len = 0;
	uint64_t max_bytes = 0;
	uint32_t fb_disp = 0;
	uint32_t selected = 0;
	uint32_t i;
	fs_commit_t c1;
	fs_commit_t c2;
	int display = -1;
	int render = -1;
	int have_owner = 0;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&fb_bo, 0, sizeof (fb_bo));
	(void) memset(&job_bo, 0, sizeof (job_bo));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&stuck, 0, sizeof (stuck));
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (find_selected(display, &topo, &selected) != 0 ||
	    expect_ok(gdi_display_modes(display, selected, &modes),
	    "display modes") != 0 || modes.gdm_count == 0)
		goto out;
	mode = *preferred_mode(&modes);
	for (i = 0; i < modes.gdm_count; i++) {
		uint64_t bytes = mode_stride(modes.gdm_modes[i].gdmd_width) *
		    modes.gdm_modes[i].gdmd_height;

		if (bytes > max_bytes)
			max_bytes = bytes;
	}
	max_bytes = ((max_bytes + 4095ULL) & ~4095ULL) + 4096ULL;
	if (expect_ok(gdi_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "owner acquire") != 0)
		goto out;
	have_owner = 1;
	if (expect_ok(gdi_bo_create(render, max_bytes, NULL,
	    GDI_EXPORT_BO_RIGHTS, &fb_bo), "fb bo") != 0)
		goto out;
	{
		uint32_t oid;
		uint32_t rights;
		int fd;

		if (expect_ok(gdi_bo_export(render, fb_bo.gbc_handle,
		    GDI_EXPORT_BO_RIGHTS, &oid, &fd), "fb export") != 0)
			goto out;
		if (gdi_bo_import(display, 0, fd, &oid, &rights,
		    &fb_disp) != 0) {
			(void) close(fd);
			(void) fprintf(stderr, "fb import: %s\n",
			    strerror(errno));
			goto out;
		}
		(void) close(fd);
	}
	fb_map = mmap(NULL, (size_t)fb_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)fb_bo.gbc_mmap_offset);
	if (fb_map == MAP_FAILED) {
		fb_map = NULL;
		goto out;
	}
	fb_len = fb_bo.gbc_alloc_size;
	for (i = 0; i < fb_len / sizeof (uint32_t); i++)
		fb_map[i] = 0x00112233U;
	if (expect_ok(gdi_bo_create(render, FS_JOB_BYTES, NULL, 0,
	    &job_bo), "job bo") != 0)
		goto out;
	job_map = mmap(NULL, (size_t)job_bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)job_bo.gbc_mmap_offset);
	if (job_map == MAP_FAILED) {
		job_map = NULL;
		goto out;
	}
	job_len = job_bo.gbc_alloc_size;
	if (commit_start(display, selected, fb_disp, &mode, &c1) != 0 ||
	    wait_commit(display, &c1, "initial scanout") != 0 ||
	    query_fence(display, c1.fc_rfence,
	    GDI_SYNC_STATUS_UNSIGNALED, "initial release fence") != 0 ||
	    run_normal(render, job_bo.gbc_handle, 0x901, job_map,
	    0x1111aaaaU) != 0)
		goto out;
	/* Injected engine fault while scanout active. */
	if (submit_job(render, job_bo.gbc_handle, GDI_JOB_FLAG_TEST_FAULT,
	    0x902, 0, &js) != 0 ||
	    expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    FS_TIMEOUT_NS), EIO, "fault job fence") != 0 ||
	    job_state(render, js.gjs_job_handle, GDI_JOB_STATE_ERROR,
	    "fault job state") != 0 ||
	    query_fence(display, c1.fc_rfence,
	    GDI_SYNC_STATUS_UNSIGNALED, "scanout after fault") != 0)
		goto out;
	finish_job(render, &js);
	/* Job timeout while scanout active. */
	if (submit_job(render, job_bo.gbc_handle, GDI_JOB_FLAG_TEST_STUCK,
	    0x903, ms(100), &js) != 0 ||
	    expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    FS_TIMEOUT_NS), EIO, "timeout job fence") != 0 ||
	    job_state(render, js.gjs_job_handle, GDI_JOB_STATE_ERROR,
	    "timeout job state") != 0 ||
	    query_fence(display, c1.fc_rfence,
	    GDI_SYNC_STATUS_UNSIGNALED, "scanout after timeout") != 0)
		goto out;
	finish_job(render, &js);
	/* Failed reset wedges accelerator; scanout must remain active. */
	if (expect_ok(gdi_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0 ||
	    submit_job(render, job_bo.gbc_handle, GDI_JOB_FLAG_TEST_STUCK,
	    0x904, 0, &stuck) != 0 ||
	    stuck.gjs_state != GDI_JOB_STATE_ACTIVE ||
	    expect_errno(gdi_accel_reset(render, GDI_RESET_FLAG_TEST_FAIL),
	    EIO, "failed reset") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner after failed reset") != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    query_fence(display, c1.fc_rfence,
	    GDI_SYNC_STATUS_UNSIGNALED, "scanout after failed reset") != 0 ||
	    submit_job(render, job_bo.gbc_handle, GDI_JOB_FLAG_NONE,
	    0x905, 0, &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ERROR ||
	    expect_errno(gdi_sync_wait_one(render, js.gjs_fence_handle, 0,
	    ms(100)), EIO, "wedged rejection fence") != 0)
		goto out;
	finish_job(render, &js);
	if (expect_ok(gdi_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "reset recovery") != 0 ||
	    job_state(render, stuck.gjs_job_handle, GDI_JOB_STATE_ERROR,
	    "stuck after reset") != 0 ||
	    query_fence(display, c1.fc_rfence,
	    GDI_SYNC_STATUS_UNSIGNALED, "scanout after reset") != 0)
		goto out;
	finish_job(render, &stuck);
	if (run_normal(render, job_bo.gbc_handle, 0x906, job_map,
	    0x2222bbbbU) != 0 ||
	    commit_start(display, selected, fb_disp, &mode, &c2) != 0 ||
	    wait_commit(display, &c2, "post-fault scanout") != 0 ||
	    query_fence(display, c1.fc_rfence,
	    GDI_SYNC_STATUS_SIGNALED, "replaced scanout release") != 0 ||
	    expect_ok(gdi_display_disable(display),
	    "disable scanout") != 0 ||
	    query_fence(display, c2.fc_rfence,
	    GDI_SYNC_STATUS_SIGNALED, "disabled scanout release") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "final owner query") != 0 || owner.gdo_active_scanouts != 0)
		goto out;
	(void) printf("gate-f-igfx-fault-scanout: ok fault timeout wedged "
	    "reset scanout\n");
	rc = EXIT_SUCCESS;
out:
	finish_job(render, &js);
	finish_job(render, &stuck);
	if (dlg.gdlg_handle != 0)
		(void) gdi_accel_delegation_destroy(render, dlg.gdlg_handle);
	if (c1.fc_commit != 0)
		(void) gdi_display_commit_destroy(display, c1.fc_commit);
	if (c2.fc_commit != 0)
		(void) gdi_display_commit_destroy(display, c2.fc_commit);
	if (c1.fc_cfence != 0)
		(void) gdi_sync_destroy(display, c1.fc_cfence);
	if (c1.fc_rfence != 0)
		(void) gdi_sync_destroy(display, c1.fc_rfence);
	if (c2.fc_cfence != 0)
		(void) gdi_sync_destroy(display, c2.fc_cfence);
	if (c2.fc_rfence != 0)
		(void) gdi_sync_destroy(display, c2.fc_rfence);
	if (fb_map != NULL)
		(void) munmap((void *)fb_map, (size_t)fb_len);
	if (job_map != NULL)
		(void) munmap((void *)job_map, (size_t)job_len);
	if (fb_disp != 0)
		(void) gdi_bo_destroy(display, fb_disp);
	if (fb_bo.gbc_handle != 0)
		(void) gdi_bo_destroy(render, fb_bo.gbc_handle);
	if (job_bo.gbc_handle != 0)
		(void) gdi_bo_destroy(render, job_bo.gbc_handle);
	if (have_owner)
		(void) gdi_display_owner_release(display, &owner);
	if (display >= 0)
		(void) close(display);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
