/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate E display ownership, atomic commits, input/output synchronization,
 * scanout release, power/reset and event queue contract tests.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

static long page_size;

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
	if (rv != 0 && errno == err)
		return (0);
	(void) fprintf(stderr, "%s: expected %s, got %s\n", what,
	    strerror(err), rv == 0 ? "success" : strerror(errno));
	return (-1);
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
accounting(int fd, uint64_t *global)
{
	gdi_ioc_bo_accounting_t acct;

	if (gfx_bo_accounting(fd, "vgfx-core0", &acct) != 0)
		return (-1);
	*global = acct.gbz_global_bytes;
	return (0);
}

static void
set_plane(gdi_ioc_display_commit_t *c, uint32_t handle)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c->gdc_plane_count = 1;
	c->gdc_planes[0].gdps_plane_id = 0;
	c->gdc_planes[0].gdps_head_id = 0;
	c->gdc_planes[0].gdps_format = GDI_FORMAT_XRGB8888;
	c->gdc_planes[0].gdps_bo_handle = handle;
	c->gdc_planes[0].gdps_width = 64;
	c->gdc_planes[0].gdps_height = 64;
	c->gdc_planes[0].gdps_stride = 256;
	c->gdc_planes[0].gdps_offset = 0;
	c->gdc_head_count = 1;
	c->gdc_heads[0].gdhs_head_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_connector_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_mode_id = c->gdc_planes[0].gdps_mode_id;
	c->gdc_heads[0].gdhs_bpc = 8;
	c->gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c->gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;

}

static int
import_bo(int dst, int src, uint32_t src_handle, uint32_t *dst_handle)
{
	uint32_t oid, rights;
	int fd;

	if (gfx_bo_export(src, src_handle, GDI_EXPORT_BO_RIGHTS, &oid,
	    &fd) != 0)
		return (-1);
	if (gfx_bo_import(dst, 0, fd, &oid, &rights, dst_handle) != 0) {
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	return (0);
}

static int
import_fence(int dst, int src, uint32_t src_handle, uint32_t *dst_handle)
{
	uint32_t oid, rights;
	int fd;

	if (gfx_sync_export(src, src_handle, GDI_EXPORT_FENCE_RIGHTS, &oid,
	    &fd) != 0)
		return (-1);
	if (gfx_sync_import(dst, 0, fd, &oid, &rights, dst_handle) != 0) {
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	return (0);
}

static int
event_read_all(int fd, uint32_t *total, uint32_t *dropped, uint64_t *last_seq)
{
	gdi_ioc_display_event_read_t er;
	uint32_t i;

	*total = 0;
	*dropped = 0;
	*last_seq = 0;
	for (;;) {
		if (gfx_display_event_read(fd, &er) != 0)
			return (-1);
		if (er.ger_count == 0) {
			*dropped += er.ger_dropped;
			break;
		}
		*dropped += er.ger_dropped;
		for (i = 0; i < er.ger_count; i++) {
			if (er.ger_events[i].gde_size !=
			    sizeof (gdi_display_event_t) ||
			    er.ger_events[i].gde_version !=
			    GDI_DISPLAY_EVENT_VERSION) {
				(void) fprintf(stderr, "malformed event\n");
				return (-1);
			}
			if (er.ger_events[i].gde_sequence <= *last_seq) {
				(void) fprintf(stderr,
				    "non-monotonic event sequence\n");
				return (-1);
			}
			*last_seq = er.ger_events[i].gde_sequence;
			(*total)++;
		}
	}
	return (0);
}

static int
wait_commit(int fd, uint32_t fence_handle, int expect_error,
    const char *what)
{
	if (expect_error) {
		if (expect_errno(gfx_sync_wait_one(fd, fence_handle, 0,
		    ms(2000)), EIO, what) != 0)
			return (-1);
		return (0);
	}
	if (expect_ok(gfx_sync_wait_one(fd, fence_handle, 0, ms(2000)),
	    what) != 0)
		return (-1);
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_event_read_t er;
	gdi_ioc_display_stats_t st;
	gdi_ioc_sync_query_t sq;
	gdi_ioc_job_submit_t js;
	gdi_ioc_bo_create_t bo_core, bo_disp, bo_accel, bo_r, bo_two;
	uint32_t commit_handle = 0;
	uint32_t cfence = 0, rfence = 0;
	uint32_t prev_rfence = 0;
	uint32_t prev_commit = 0, prev_commit_id = 0;
	uint32_t commit_two = 0, cfence_two = 0, rfence_two = 0;
	uint32_t fail_commit = 0, fail_cfence = 0, fail_rfence = 0;
	uint32_t stuck_commit = 0, stuck_cfence = 0, stuck_rfence = 0;
	uint32_t rel_commit = 0, rel_cfence = 0, rel_rfence = 0;
	uint32_t disp_bo_handle = 0, accel_bo_handle = 0;
	uint32_t job_fence = 0, job_handle = 0;
	uint32_t dep_handle = 0;
	uint32_t total, dropped;
	uint64_t last_seq, base_seq;
	uint64_t global_base = 0, global_now = 0;
	int d = -1, b = -1, r = -1, cl = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&st, 0, sizeof (st));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	d = open_node(display_path);
	b = open_node(display_path);
	r = open_node(render_path);
	if (d < 0 || b < 0 || r < 0)
		goto out;
	if (accounting(d, &global_base) != 0)
		goto out;

	/* Wrong-node rejection for display ioctls. */
	if (expect_errno(gfx_display_topology(r, &topo), ENOTTY,
	    "render topology") != 0 ||
	    expect_errno(gfx_display_owner_query(r, &owner), ENOTTY,
	    "render owner query") != 0 ||
	    expect_errno(gfx_display_event_read(r, &er), ENOTTY,
	    "render event read") != 0 ||
	    expect_errno(gfx_display_stats(r, &st), ENOTTY,
	    "render stats") != 0)
		goto out;
	set_plane(&c, 0);
	if (expect_errno(gfx_display_commit(r, &c), ENOTTY,
	    "render commit") != 0)
		goto out;
	{
		gdi_ioc_display_modes_t dm;

		(void) memset(&dm, 0, sizeof (dm));
		if (expect_errno(gfx_display_modes(r, 0, &dm), ENOTTY,
		    "render modes") != 0)
			goto out;
		dm.gdm_size = sizeof (dm);
		dm.gdm_version = GDI_DISPLAY_MODES_VERSION;
		dm.gdm_connector_id = 0;
		dm.gdm_reserved0[0] = 1;
		if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_MODES, &dm),
		    EINVAL, "modes reserved") != 0)
			goto out;
		dm.gdm_reserved0[0] = 0;
		dm.gdm_version = 0;
		if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_MODES, &dm),
		    EINVAL, "modes version") != 0)
			goto out;
		dm.gdm_version = GDI_DISPLAY_MODES_VERSION;
		dm.gdm_size = 0;
		if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_MODES, &dm),
		    EINVAL, "modes size") != 0)
			goto out;
		if (expect_errno(gfx_display_modes(d, 1000, &dm), ENOENT,
		    "modes invalid connector") != 0)
			goto out;
	}
	{
		gdi_ioc_display_audio_t da;
		gdi_ioc_display_audio_t bad;

		(void) memset(&da, 0, sizeof (da));
		if (expect_errno(gfx_display_audio(r, 0, &da), ENOTTY,
		    "render audio") != 0)
			goto out;
		if (expect_ok(gfx_display_audio(d, 0, &da), "display audio")
		    != 0)
			goto out;
		if (da.gda_size != sizeof (da) ||
		    da.gda_version != GDI_DISPLAY_AUDIO_VERSION ||
		    da.gda_connector_id != 0 ||
		    (da.gda_flags & GDI_DISPLAY_AUDIO_FLAG_PRESENT) == 0 ||
		    (da.gda_flags & GDI_DISPLAY_AUDIO_FLAG_ELD_VALID) == 0 ||
		    da.gda_eld_size != 24 || da.gda_sad_count != 1 ||
		    da.gda_speaker_mask != 1 || da.gda_max_channels != 2 ||
		    da.gda_sample_rates != (GDI_DISPLAY_AUDIO_RATE_32K |
		    GDI_DISPLAY_AUDIO_RATE_44K1 |
		    GDI_DISPLAY_AUDIO_RATE_48K) ||
		    da.gda_formats != GDI_DISPLAY_AUDIO_FORMAT_LPCM ||
		    da.gda_reserved0 != 0 || da.gda_reserved1 != 0 ||
		    da.gda_reserved2 != 0 || da.gda_eld[0] != 0x10 ||
		    da.gda_eld[2] != 5 || da.gda_eld[5] != 0x10 ||
		    da.gda_eld[7] != 1 || da.gda_eld[20] != 0x09 ||
		    da.gda_eld[21] != 0x07 || da.gda_eld[22] != 0x01) {
			(void) fprintf(stderr,
			    "display audio descriptor mismatch "
			    "flags=0x%x eld=%u sads=%u spk=%u ch=%u "
			    "rates=0x%x formats=0x%x\n",
			    da.gda_flags, da.gda_eld_size, da.gda_sad_count,
			    da.gda_speaker_mask, da.gda_max_channels,
			    da.gda_sample_rates, da.gda_formats);
			goto out;
		}
		if (expect_errno(gfx_display_audio(d, 1000, &da), ENOENT,
		    "audio invalid connector") != 0)
			goto out;
		(void) memset(&bad, 0, sizeof (bad));
		bad.gda_size = sizeof (bad);
		bad.gda_version = GDI_DISPLAY_AUDIO_VERSION;
		bad.gda_connector_id = 0;
		bad.gda_reserved0 = 1;
		if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_AUDIO, &bad),
		    EINVAL, "audio reserved") != 0)
			goto out;
		bad.gda_reserved0 = 0;
		bad.gda_version = 0;
		if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_AUDIO, &bad),
		    EINVAL, "audio version") != 0)
			goto out;
		bad.gda_version = GDI_DISPLAY_AUDIO_VERSION;
		bad.gda_size = 0;
		if (expect_errno(ioctl(d, GDI_IOC_DISPLAY_AUDIO, &bad),
		    EINVAL, "audio size") != 0)
			goto out;
	}

	/* Ownership acquisition, exclusion, handoff and release. */
	if (gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_present != 0 || owner.gdo_powered != 1) {
		(void) fprintf(stderr, "initial owner state wrong "
		    "present=%u powered=%u errno=%d\n",
		    owner.gdo_present, owner.gdo_powered, errno);
		goto out;
	}
	if (expect_ok(gfx_display_owner_acquire(b, 0, &owner),
	    "B acquire") != 0 || owner.gdo_caller_owner != 1)
		goto out;
	if (expect_errno(gfx_display_owner_acquire(d, 0, &owner), EBUSY,
	    "D acquire while B owns") != 0)
		goto out;
	if (expect_ok(gfx_display_owner_release(b, &owner),
	    "B release") != 0 || owner.gdo_present != 0)
		goto out;
	if (expect_ok(gfx_display_owner_acquire(d, 0, &owner),
	    "D acquire") != 0 || owner.gdo_caller_owner != 1)
		goto out;
	{
		uint32_t gen = owner.gdo_generation;

		if (expect_ok(gfx_display_owner_acquire(d, 0, &owner),
		    "D reacquire") != 0 ||
		    owner.gdo_generation != gen) {
			(void) fprintf(stderr, "idempotent acquire changed "
			    "generation\n");
			goto out;
		}
	}
	if (expect_errno(gfx_display_owner_release(b, &owner), EACCES,
	    "B release not owner") != 0 ||
	    expect_ok(gfx_display_owner_acquire(b,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner),
	    "B revoke acquire") != 0 || owner.gdo_caller_owner != 1)
		goto out;
	if (gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_present != 1 || owner.gdo_caller_owner != 0) {
		(void) fprintf(stderr, "revoked owner still owner\n");
		goto out;
	}
	if (expect_errno(gfx_display_owner_release(d, &owner), EACCES,
	    "revoked D release") != 0 ||
	    expect_errno(gfx_display_owner_acquire(d, 0, &owner), EBUSY,
	    "D acquire while B revoked owner") != 0 ||
	    expect_ok(gfx_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner),
	    "D revoke acquire") != 0)
		goto out;

	/* Events and poll while ownership changes are pending. */
	{
		struct pollfd pf;

		pf.fd = d;
		pf.events = POLLIN;
		pf.revents = 0;
		if (poll(&pf, 1, 0) != 1 || (pf.revents & POLLIN) == 0) {
			(void) fprintf(stderr, "display poll did not report "
			    "queued events\n");
			goto out;
		}
	}
	if (event_read_all(d, &total, &dropped, &last_seq) != 0 ||
	    total == 0) {
		(void) fprintf(stderr, "no ownership events delivered\n");
		goto out;
	}
	if (event_read_all(b, &total, &dropped, &last_seq) != 0)
		goto out;

	/* Owner close releases ownership automatically. */
	cl = open_node(display_path);
	if (cl < 0 ||
	    expect_ok(gfx_display_owner_acquire(cl,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner), "C acquire") != 0)
		goto out;
	(void) close(cl);
	cl = -1;
	if (gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_present != 0) {
		(void) fprintf(stderr, "owner close did not release "
		    "ownership\n");
		goto out;
	}
	if (expect_ok(gfx_display_owner_acquire(d, 0, &owner),
	    "D reacquire after close") != 0)
		goto out;
	if (event_read_all(d, &total, &dropped, &last_seq) != 0 ||
	    event_read_all(b, &total, &dropped, &last_seq) != 0)
		goto out;

	/* Topology snapshot. */
	if (expect_ok(gfx_display_topology(d, &topo), "topology") != 0 ||
	    topo.gdt_connector_count != 2 || topo.gdt_encoder_count != 2 ||
	    topo.gdt_head_count != 2 || topo.gdt_plane_count != 3 ||
	    topo.gdt_powered != 1 || topo.gdt_generation == 0 ||
	    topo.gdt_connectors[0].gdcd_type !=
	    GDI_DISPLAY_CONNECTOR_HDMI ||
	    topo.gdt_planes[0].gdpd_stride_align != 64 ||
	    topo.gdt_planes[0].gdpd_format_count == 0) {
		(void) fprintf(stderr, "topology snapshot mismatch\n");
		goto out;
	}

	/* BO allocation in both directions and memory domains. */
	if (expect_ok(gfx_bo_create(r, (uint64_t)page_size * 4,
	    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &bo_r), "create renderer BO")
	    != 0 ||
	    expect_ok(gfx_bo_create(d, (uint64_t)page_size * 4,
	    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &bo_core),
	    "create display core BO") != 0 ||
	    expect_ok(gfx_bo_create(d, (uint64_t)page_size * 4,
	    "vgfx-display0", GDI_EXPORT_BO_RIGHTS, &bo_disp),
	    "create display-local BO") != 0 ||
	    expect_ok(gfx_bo_create(r, (uint64_t)page_size * 4,
	    "vgfx-accel0", GDI_EXPORT_BO_RIGHTS, &bo_accel),
	    "create accel-local BO") != 0)
		goto out;
	if (expect_ok(import_bo(d, r, bo_r.gbc_handle, &disp_bo_handle),
	    "import renderer BO to display") != 0 ||
	    expect_ok(import_bo(d, r, bo_accel.gbc_handle,
	    &accel_bo_handle), "import accel BO to display") != 0)
		goto out;

	/* Validation-only commit succeeds without changing scanout. */
	set_plane(&c, disp_bo_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gfx_display_commit(d, &c), "validate-only commit") != 0 ||
	    c.gdc_handle != 0 || c.gdc_commit_id != 0 ||
	    c.gdc_completion_fence_handle != 0 ||
	    c.gdc_release_fence_handle != 0) {
		(void) fprintf(stderr, "validate-only returned handles\n");
		goto out;
	}
	if (gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_active_scanouts != 0) {
		(void) fprintf(stderr, "validate-only changed scanout\n");
		goto out;
	}

	/* Layout and constraint rejection. */
	set_plane(&c, disp_bo_handle);
	c.gdc_planes[0].gdps_format = GDI_FORMAT_XRGB16161616;
	if (expect_errno(gfx_display_commit(d, &c), ENOTSUP,
	    "unsupported format") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_planes[0].gdps_stride = 260;
	if (expect_errno(gfx_display_commit(d, &c), ENOSPC,
	    "unaligned stride") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_planes[0].gdps_width = 5000;
	if (expect_errno(gfx_display_commit(d, &c), ENOSPC,
	    "oversize width") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_planes[0].gdps_height = 100;
	if (expect_errno(gfx_display_commit(d, &c), ENOSPC,
	    "buffer too small") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_planes[0].gdps_plane_id = 7;
	if (expect_errno(gfx_display_commit(d, &c), ENOENT,
	    "unknown plane") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_planes[0].gdps_head_id = 7;
	if (expect_errno(gfx_display_commit(d, &c), ENOENT,
	    "unknown head") != 0)
		goto out;
	set_plane(&c, accel_bo_handle);
	if (expect_errno(gfx_display_commit(d, &c), ENOTSUP,
	    "incompatible accel domain") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	if (expect_errno(gfx_display_commit(b, &c), EACCES,
	    "non-owner commit") != 0)
		goto out;

	/* Renderer BO committed with accelerator job fence as input. */
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(150);
	js.gjs_token = 1;
	if (expect_ok(gfx_job_submit(r, &js), "submit render job") != 0 ||
	    js.gjs_state != GDI_JOB_STATE_ACTIVE)
		goto out;
	job_handle = js.gjs_job_handle;
	job_fence = js.gjs_fence_handle;
	if (expect_ok(import_fence(d, r, job_fence, &dep_handle),
	    "import render fence to display") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_dep_count = 1;
	c.gdc_dep_handles[0] = dep_handle;
	if (expect_ok(gfx_display_commit(d, &c), "commit with dep") != 0 ||
	    c.gdc_state != GDI_DISPLAY_STATE_PENDING) {
		(void) fprintf(stderr, "commit with pending dep not PENDING\n");
		goto out;
	}
	commit_handle = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, cfence, 0, "wait commit completion") != 0 ||
	    gfx_display_commit_query(d, commit_handle, &cq) != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED ||
	    gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    gfx_sync_query(d, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED) {
		gdi_ioc_job_query_t dbg_jq;
		gdi_ioc_sync_query_t dbg_sq;
		gdi_ioc_display_commit_query_t dbg_cq;

		(void) gfx_job_query(r, job_handle, &dbg_jq);
		(void) gfx_sync_query(d, dep_handle, &dbg_sq);
		(void) gfx_display_commit_query(d, commit_handle, &dbg_cq);
		(void) fprintf(stderr, "first commit state mismatch "
		    "job=%u dep=%u commit=%u\n", dbg_jq.gjq_state,
		    dbg_sq.gsq_status, dbg_cq.gdcq_state);
		goto out;
	}
	if (event_read_all(d, &total, &dropped, &last_seq) != 0 ||
	    total == 0)
		goto out;
	prev_commit = commit_handle;
	prev_commit_id = c.gdc_commit_id;
	prev_rfence = rfence;
	commit_handle = cfence = rfence = 0;

	/* Replacement signals the previous scanout release fence. */
	set_plane(&c, disp_bo_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED;
	c.gdc_delay_ns = ms(50);
	if (expect_ok(gfx_display_commit(d, &c), "second commit") != 0)
		goto out;
	commit_two = c.gdc_handle;
	cfence_two = c.gdc_completion_fence_handle;
	rfence_two = c.gdc_release_fence_handle;
	if (wait_commit(d, cfence_two, 0, "wait second commit") != 0 ||
	    gfx_sync_query(d, prev_rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED ||
	    gfx_sync_query(d, rfence_two, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED ||
	    gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "scanout replacement mismatch\n");
		goto out;
	}
	{
		gdi_ioc_display_event_read_t er2;
		uint32_t i;
		int saw_release = 0;
		int saw_complete = 0;

		while (gfx_display_event_read(d, &er2) == 0 &&
		    er2.ger_count > 0) {
			for (i = 0; i < er2.ger_count; i++) {
				if (er2.ger_events[i].gde_type ==
				    GDI_DISPLAY_EVENT_SCANOUT_RELEASE &&
				    er2.ger_events[i].gde_object_id ==
				    prev_commit_id)
					saw_release = 1;
				if (er2.ger_events[i].gde_type ==
				    GDI_DISPLAY_EVENT_COMMIT_COMPLETE &&
				    er2.ger_events[i].gde_object_id ==
				    c.gdc_commit_id)
					saw_complete = 1;
			}
		}
		if (!saw_release || !saw_complete) {
			(void) fprintf(stderr, "missing commit/release events "
			    "release=%d complete=%d\n", saw_release,
			    saw_complete);
			goto out;
		}
	}
	(void) gfx_display_commit_destroy(d, prev_commit);
	(void) gfx_sync_destroy(d, prev_rfence);
	prev_commit = 0;
	prev_rfence = 0;

	/* Failure after programming begins keeps the old scanout. */
	set_plane(&c, disp_bo_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED |
	    GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL;
	c.gdc_delay_ns = ms(30);
	if (expect_ok(gfx_display_commit(d, &c), "failing commit") != 0)
		goto out;
	fail_commit = c.gdc_handle;
	fail_cfence = c.gdc_completion_fence_handle;
	fail_rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, fail_cfence, 1, "wait failing commit") != 0 ||
	    gfx_display_commit_query(d, fail_commit, &cq) != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_ERROR ||
	    gfx_sync_query(d, fail_rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_ERROR ||
	    gfx_sync_query(d, rfence_two, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED ||
	    gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "failed commit state mismatch\n");
		goto out;
	}
	(void) gfx_display_commit_destroy(d, fail_commit);
	(void) gfx_sync_destroy(d, fail_cfence);
	(void) gfx_sync_destroy(d, fail_rfence);
	fail_commit = fail_cfence = fail_rfence = 0;
	(void) gfx_display_commit_destroy(d, commit_two);
	(void) gfx_sync_destroy(d, cfence_two);
	(void) gfx_sync_destroy(d, rfence_two);
	commit_two = cfence_two = rfence_two = 0;

	/* Display scanout release fence consumed by accelerator job. */
	set_plane(&c, disp_bo_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED;
	c.gdc_delay_ns = ms(20);
	if (expect_ok(gfx_display_commit(d, &c), "release fence commit") != 0)
		goto out;
	rel_commit = c.gdc_handle;
	rel_cfence = c.gdc_completion_fence_handle;
	rel_rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, rel_cfence, 0, "wait release commit") != 0)
		goto out;
	if (expect_ok(import_fence(r, d, rel_rfence, &dep_handle),
	    "import display release fence to render") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(20);
	js.gjs_token = 2;
	js.gjs_dep_count = 1;
	js.gjs_dep_handles[0] = dep_handle;
	if (expect_ok(gfx_job_submit(r, &js), "job waiting display release")
	    != 0 || js.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "job waiting release not pending\n");
		goto out;
	}
	job_handle = js.gjs_job_handle;
	job_fence = js.gjs_fence_handle;
	if (expect_errno(gfx_sync_wait_one(r, job_fence, 0, ms(50)), ETIME,
	    "job waits for scanout release") != 0 ||
	    expect_ok(gfx_display_disable(d), "disable scanout") != 0 ||
	    gfx_sync_query(d, rel_rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED ||
	    gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_active_scanouts != 0 ||
	    expect_ok(gfx_sync_wait_one(r, job_fence, 0, ms(2000)),
	    "job after release") != 0) {
		(void) fprintf(stderr, "scanout release to job flow failed\n");
		goto out;
	}
	(void) gfx_job_destroy(r, job_handle);
	(void) gfx_sync_destroy(r, job_fence);
	(void) gfx_sync_destroy(r, dep_handle);
	job_handle = job_fence = dep_handle = 0;
	(void) gfx_display_commit_destroy(d, rel_commit);
	(void) gfx_sync_destroy(d, rel_cfence);
	(void) gfx_sync_destroy(d, rel_rfence);
	rel_commit = rel_cfence = rel_rfence = 0;

	/* Errored input dependency terminalizes a commit. */
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED | GDI_JOB_FLAG_TEST_FAIL;
	js.gjs_signal_delay_ns = ms(20);
	js.gjs_token = 3;
	if (expect_ok(gfx_job_submit(r, &js), "submit failing job") != 0)
		goto out;
	job_handle = js.gjs_job_handle;
	job_fence = js.gjs_fence_handle;
	if (wait_commit(r, job_fence, 1, "wait failing job") != 0 ||
	    expect_ok(import_fence(d, r, job_fence, &dep_handle),
	    "import failed fence") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_dep_count = 1;
	c.gdc_dep_handles[0] = dep_handle;
	if (expect_ok(gfx_display_commit(d, &c),
	    "commit with failed dep") != 0 ||
	    c.gdc_state != GDI_DISPLAY_STATE_ERROR) {
		(void) fprintf(stderr, "commit with failed dep not ERROR\n");
		goto out;
	}
	fail_commit = c.gdc_handle;
	fail_cfence = c.gdc_completion_fence_handle;
	fail_rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, fail_cfence, 1, "failed dep completion") != 0 ||
	    gfx_sync_query(d, fail_rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_ERROR)
		goto out;
	(void) gfx_display_commit_destroy(d, fail_commit);
	(void) gfx_sync_destroy(d, fail_cfence);
	(void) gfx_sync_destroy(d, fail_rfence);
	(void) gfx_job_destroy(r, job_handle);
	(void) gfx_sync_destroy(r, job_fence);
	(void) gfx_sync_destroy(d, dep_handle);
	fail_commit = fail_cfence = fail_rfence = 0;
	job_handle = job_fence = dep_handle = 0;

	/* Blocking commit waits for input dependency; timeout rejects. */
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(120);
	js.gjs_token = 4;
	if (expect_ok(gfx_job_submit(r, &js), "submit blocking dep job")
	    != 0)
		goto out;
	job_handle = js.gjs_job_handle;
	job_fence = js.gjs_fence_handle;
	if (expect_ok(import_fence(d, r, job_fence, &dep_handle),
	    "import blocking fence") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_BLOCKING;
	c.gdc_timeout_ns = ms(2000);
	c.gdc_dep_count = 1;
	c.gdc_dep_handles[0] = dep_handle;
	if (expect_ok(gfx_display_commit(d, &c), "blocking commit") != 0 ||
	    (c.gdc_state != GDI_DISPLAY_STATE_ACTIVE &&
	    c.gdc_state != GDI_DISPLAY_STATE_COMPLETED)) {
		(void) fprintf(stderr, "blocking commit state wrong\n");
		goto out;
	}
	commit_handle = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, cfence, 0, "wait blocking commit") != 0)
		goto out;
	(void) gfx_job_destroy(r, job_handle);
	(void) gfx_sync_destroy(r, job_fence);
	(void) gfx_sync_destroy(d, dep_handle);
	job_handle = job_fence = dep_handle = 0;
	(void) gfx_display_disable(d);
	(void) gfx_display_commit_destroy(d, commit_handle);
	(void) gfx_sync_destroy(d, cfence);
	(void) gfx_sync_destroy(d, rfence);
	commit_handle = cfence = rfence = 0;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(300);
	js.gjs_token = 5;
	if (expect_ok(gfx_job_submit(r, &js), "submit timeout dep job")
	    != 0)
		goto out;
	job_handle = js.gjs_job_handle;
	job_fence = js.gjs_fence_handle;
	if (expect_ok(import_fence(d, r, job_fence, &dep_handle),
	    "import timeout fence") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_BLOCKING;
	c.gdc_timeout_ns = ms(20);
	c.gdc_dep_count = 1;
	c.gdc_dep_handles[0] = dep_handle;
	if (expect_errno(gfx_display_commit(d, &c), ETIME,
	    "blocking commit timeout") != 0 ||
	    expect_ok(gfx_sync_wait_one(r, job_fence, 0, ms(2000)),
	    "timeout dep job") != 0)
		goto out;
	(void) gfx_job_destroy(r, job_handle);
	(void) gfx_sync_destroy(r, job_fence);
	(void) gfx_sync_destroy(d, dep_handle);
	job_handle = job_fence = dep_handle = 0;

	/* Stuck commit survives failed reset and dies on successful reset. */
	set_plane(&c, disp_bo_handle);
	if (expect_ok(gfx_display_commit(d, &c), "reset base commit") != 0)
		goto out;
	commit_handle = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, cfence, 0, "wait reset base commit") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_STUCK;
	if (expect_ok(gfx_display_commit(d, &c), "stuck commit") != 0 ||
	    c.gdc_state != GDI_DISPLAY_STATE_ACTIVE) {
		(void) fprintf(stderr, "stuck commit not ACTIVE\n");
		goto out;
	}
	stuck_commit = c.gdc_handle;
	stuck_cfence = c.gdc_completion_fence_handle;
	stuck_rfence = c.gdc_release_fence_handle;
	if (expect_errno(gfx_display_reset(d,
	    GDI_DISPLAY_RESET_FLAG_TEST_FAIL), EIO, "failed display reset")
	    != 0 ||
	    gfx_display_commit_query(d, stuck_commit, &cq) != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_ACTIVE ||
	    gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    gfx_sync_query(d, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED) {
		(void) fprintf(stderr, "failed reset changed state\n");
		goto out;
	}
	if (expect_ok(gfx_display_reset(d, GDI_DISPLAY_RESET_FLAG_NONE),
	    "display reset") != 0 ||
	    gfx_display_commit_query(d, stuck_commit, &cq) != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_ERROR ||
	    wait_commit(d, stuck_cfence, 1, "stuck commit reset fence")
	    != 0 ||
	    gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_active_scanouts != 0 ||
	    owner.gdo_reset_count == 0 ||
	    gfx_sync_query(d, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "display reset state mismatch\n");
		goto out;
	}
	(void) gfx_display_commit_destroy(d, commit_handle);
	(void) gfx_sync_destroy(d, cfence);
	(void) gfx_sync_destroy(d, rfence);
	commit_handle = cfence = rfence = 0;
	(void) gfx_display_commit_destroy(d, stuck_commit);
	(void) gfx_sync_destroy(d, stuck_cfence);
	(void) gfx_sync_destroy(d, stuck_rfence);
	stuck_commit = stuck_cfence = stuck_rfence = 0;

	/* Power off releases scanout but renderer storage stays usable. */
	if (expect_ok(gfx_bo_create(r, (uint64_t)page_size * 4,
	    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &bo_two), "create BO two")
	    != 0 ||
	    expect_ok(import_bo(d, r, bo_two.gbc_handle,
	    &disp_bo_handle), "import BO two") != 0)
		goto out;
	set_plane(&c, disp_bo_handle);
	if (expect_ok(gfx_display_commit(d, &c), "power test commit") != 0)
		goto out;
	commit_handle = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, cfence, 0, "wait power commit") != 0 ||
	    expect_ok(gfx_display_set_power(d, GDI_DISPLAY_POWER_OFF),
	    "power off") != 0 ||
	    gfx_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_powered != 0 || owner.gdo_active_scanouts != 0 ||
	    gfx_sync_query(d, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "power off state mismatch\n");
		goto out;
	}
	set_plane(&c, disp_bo_handle);
	if (expect_errno(gfx_display_commit(d, &c), EIO,
	    "commit while powered off") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(10);
	js.gjs_token = 6;
	js.gjs_bo_handle = bo_two.gbc_handle;
	if (expect_ok(gfx_job_submit(r, &js), "renderer job while display off")
	    != 0 ||
	    expect_ok(gfx_sync_wait_one(r, js.gjs_fence_handle, 0,
	    ms(2000)), "wait renderer job") != 0) {
		(void) fprintf(stderr, "renderer storage did not survive "
		    "display disable\n");
		goto out;
	}
	(void) gfx_job_destroy(r, js.gjs_job_handle);
	(void) gfx_sync_destroy(r, js.gjs_fence_handle);
	(void) gfx_display_commit_destroy(d, commit_handle);
	(void) gfx_sync_destroy(d, cfence);
	(void) gfx_sync_destroy(d, rfence);
	commit_handle = cfence = rfence = 0;
	if (expect_ok(gfx_display_set_power(d, GDI_DISPLAY_POWER_ON),
	    "power on") != 0) {
		(void) fprintf(stderr, "power on failed\n");
		goto out;
	}
	set_plane(&c, disp_bo_handle);
	if (expect_ok(gfx_display_commit(d, &c), "commit after power on")
	    != 0) {
		(void) fprintf(stderr, "power on commit failed\n");
		goto out;
	}
	commit_handle = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d, cfence, 0, "wait powered commit") != 0 ||
	    expect_ok(gfx_display_disable(d), "disable after power") != 0)
		goto out;
	(void) gfx_display_commit_destroy(d, commit_handle);
	(void) gfx_sync_destroy(d, cfence);
	(void) gfx_sync_destroy(d, rfence);
	commit_handle = cfence = rfence = 0;

	/* Event overflow recovery and poll state. */
	if (event_read_all(d, &total, &dropped, &last_seq) != 0)
		goto out;
	base_seq = last_seq;
	if (event_read_all(b, &total, &dropped, &last_seq) != 0)
		goto out;
	if (expect_ok(gfx_display_owner_acquire(b,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner),
	    "B overflow acquire") != 0)
		goto out;
	{
		uint32_t i;

		for (i = 0; i < 20; i++) {
			if (expect_ok(gfx_display_owner_release(b, &owner),
			    "B overflow release") != 0 ||
			    expect_ok(gfx_display_owner_acquire(b, 0,
			    &owner), "B overflow reacquire") != 0)
				goto out;
		}
	}
	{
		struct pollfd pf;

		pf.fd = d;
		pf.events = POLLIN;
		pf.revents = 0;
		if (poll(&pf, 1, 0) != 1 || (pf.revents & POLLIN) == 0) {
			(void) fprintf(stderr, "overflow queue not pollable\n");
			goto out;
		}
	}
	if (event_read_all(d, &total, &dropped, &last_seq) != 0 ||
	    total != GDI_DISPLAY_EVENT_QUEUE_MAX ||
	    dropped != 9 || last_seq != base_seq +
	    GDI_DISPLAY_EVENT_QUEUE_MAX) {
		(void) fprintf(stderr,
		    "overflow accounting mismatch total=%u dropped=%u "
		    "last=%llu base=%llu\n", total, dropped,
		    (unsigned long long)last_seq,
		    (unsigned long long)base_seq);
		goto out;
	}
	if (expect_ok(gfx_display_owner_release(b, &owner),
	    "B final release") != 0 ||
	    event_read_all(d, &total, &dropped, &last_seq) != 0 ||
	    total != 1 || last_seq != base_seq +
	    GDI_DISPLAY_EVENT_QUEUE_MAX + 10) {
		(void) fprintf(stderr, "post-overflow sequence gap wrong "
		    "total=%u last=%llu\n", total,
		    (unsigned long long)last_seq);
		goto out;
	}
	{
		struct pollfd pf;

		pf.fd = d;
		pf.events = POLLIN;
		pf.revents = 0;
		if (poll(&pf, 1, 0) != 0) {
			(void) fprintf(stderr,
			    "drained queue still pollable\n");
			goto out;
		}
	}
	if (gfx_display_event_read(d, &er) != 0 || er.ger_count != 0) {
		(void) fprintf(stderr, "drained queue not empty\n");
		goto out;
	}
	if (expect_ok(gfx_display_stats(d, &st), "display stats") != 0 ||
	    st.gdst_size != sizeof (st) ||
	    st.gdst_version != GDI_DISPLAY_STATS_VERSION ||
	    st.gdst_topology_generation == 0 ||
	    st.gdst_active_scanouts != 0 ||
	    st.gdst_commits_pending != 0 || st.gdst_commits_active != 0 ||
	    st.gdst_commits_created == 0 ||
	    st.gdst_commits_completed == 0 ||
	    st.gdst_commits_failed == 0 ||
	    st.gdst_power_off_count == 0 ||
	    st.gdst_events_dropped == 0 ||
	    st.gdst_event_queue_peak != GDI_DISPLAY_EVENT_QUEUE_MAX) {
		(void) fprintf(stderr,
		    "display stats mismatch owner=%u powered=%u active=%u "
		    "created=%llu completed=%llu failed=%llu "
		    "poweroff=%llu dropped=%llu peak=%u\n",
		    st.gdst_owner_present, st.gdst_powered,
		    st.gdst_active_scanouts,
		    (unsigned long long)st.gdst_commits_created,
		    (unsigned long long)st.gdst_commits_completed,
		    (unsigned long long)st.gdst_commits_failed,
		    (unsigned long long)st.gdst_power_off_count,
		    (unsigned long long)st.gdst_events_dropped,
		    st.gdst_event_queue_peak);
		goto out;
	}

	/* Cleanup and global accounting baseline. */
	if (disp_bo_handle != 0)
		(void) gfx_bo_destroy(d, disp_bo_handle);
	if (accel_bo_handle != 0)
		(void) gfx_bo_destroy(d, accel_bo_handle);
	(void) gfx_bo_destroy(r, bo_r.gbc_handle);
	(void) gfx_bo_destroy(d, bo_core.gbc_handle);
	(void) gfx_bo_destroy(d, bo_disp.gbc_handle);
	(void) gfx_bo_destroy(r, bo_accel.gbc_handle);
	(void) gfx_bo_destroy(r, bo_two.gbc_handle);
	(void) close(d);
	(void) close(b);
	(void) close(r);
	d = b = r = -1;
	(void) usleep(200 * 1000);
	d = open_node(display_path);
	if (d < 0 || accounting(d, &global_now) != 0 ||
	    global_now != global_base) {
		(void) fprintf(stderr,
		    "Gate E leaked storage: global %llu/%llu\n",
		    (unsigned long long)global_now,
		    (unsigned long long)global_base);
		goto out;
	}
	(void) printf("gate-e-display: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (d >= 0)
		(void) close(d);
	if (b >= 0)
		(void) close(b);
	if (r >= 0)
		(void) close(r);
	if (cl >= 0)
		(void) close(cl);
	return (rc);
}
