/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx combined display + accelerator lifecycle: exercise both roles
 * of the combined igfx provider through separate display and render opens.
 * Verify cross-role BO sharing in both directions, concurrent active scanout
 * and GPU jobs, render-completion -> display-commit and scanout-release ->
 * accelerator-job fence chains, display reset with a pending accelerator job,
 * accelerator reset with active scanout, display owner close releasing
 * scanout while renderer storage and a pending job survive, and final BO
 * accounting cleanup.
 *
 * With "--withdraw <ready-file>" hold active scanout and a pending
 * accelerator job, then wait for the harness to unload igfx and verify the
 * scanout release fence signals and the pending job fails with EIO.
 *
 * Requires the igfx driver attached with bringup_provider=1 and
 * bringup_display=1 on hardware with an active HDMIB/DDI B/transcoder A path.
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

#define	IGFX_COMBINED_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	IGFX_COMBINED_BO_BYTES		8192ULL
#define	IGFX_COMBINED_MAX_HANDLES	128U

typedef struct combined_commit {
	uint32_t cc_commit;
	uint32_t cc_cfence;
	uint32_t cc_rfence;
} combined_commit_t;

typedef struct combined_tracker {
	int ct_fd;
	uint32_t ct_commits[IGFX_COMBINED_MAX_HANDLES];
	uint32_t ct_ncommits;
	uint32_t ct_jobs[IGFX_COMBINED_MAX_HANDLES];
	uint32_t ct_njobs;
	uint32_t ct_syncs[IGFX_COMBINED_MAX_HANDLES];
	uint32_t ct_nsyncs;
	uint32_t ct_bos[IGFX_COMBINED_MAX_HANDLES];
	uint32_t ct_nbos;
} combined_tracker_t;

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
		(void) fprintf(stderr, "open %s: %s\n", path,
		    strerror(errno));
	return (fd);
}

static void
tracker_init(combined_tracker_t *tr, int fd)
{
	(void) memset(tr, 0, sizeof (*tr));
	tr->ct_fd = fd;
}

static int
track_handle(uint32_t *handles, uint32_t *count, uint32_t handle,
    const char *what)
{
	if (handle == 0) {
		(void) fprintf(stderr, "%s: zero handle\n", what);
		return (-1);
	}
	if (*count >= IGFX_COMBINED_MAX_HANDLES) {
		(void) fprintf(stderr, "%s: too many handles\n", what);
		return (-1);
	}
	handles[(*count)++] = handle;
	return (0);
}

static void
cleanup_tracker(combined_tracker_t *tr)
{
	uint32_t i;

	if (tr->ct_fd < 0)
		return;
	for (i = 0; i < tr->ct_njobs; i++)
		(void) gdi_job_destroy(tr->ct_fd, tr->ct_jobs[i]);
	tr->ct_njobs = 0;
	for (i = 0; i < tr->ct_ncommits; i++)
		(void) gdi_display_commit_destroy(tr->ct_fd,
		    tr->ct_commits[i]);
	tr->ct_ncommits = 0;
	for (i = 0; i < tr->ct_nsyncs; i++)
		(void) gdi_sync_destroy(tr->ct_fd, tr->ct_syncs[i]);
	tr->ct_nsyncs = 0;
	for (i = 0; i < tr->ct_nbos; i++)
		(void) gdi_bo_destroy(tr->ct_fd, tr->ct_bos[i]);
	tr->ct_nbos = 0;
	tr->ct_fd = -1;
}

static int
create_bo(combined_tracker_t *tr, uint64_t bytes, const char *domain,
    gdi_ioc_bo_create_t *bo)
{
	(void) memset(bo, 0, sizeof (*bo));
	if (expect_ok(gdi_bo_create(tr->ct_fd, bytes, domain,
	    GDI_EXPORT_BO_RIGHTS, bo), "BO create") != 0)
		return (-1);
	if (track_handle(tr->ct_bos, &tr->ct_nbos, bo->gbc_handle,
	    "track BO") != 0)
		return (-1);
	return (0);
}

static int
import_bo(combined_tracker_t *dst, int src_fd, uint32_t src_handle,
    uint32_t *dst_handle)
{
	uint32_t oid;
	uint32_t rights;
	int fd;

	if (expect_ok(gdi_bo_export(src_fd, src_handle,
	    GDI_EXPORT_BO_RIGHTS, &oid, &fd), "BO export") != 0)
		return (-1);
	if (gdi_bo_import(dst->ct_fd, 0, fd, &oid, &rights, dst_handle) != 0) {
		(void) fprintf(stderr, "BO import: %s\n", strerror(errno));
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	if (track_handle(dst->ct_bos, &dst->ct_nbos, *dst_handle,
	    "track imported BO") != 0)
		return (-1);
	return (0);
}

static int
import_fence(combined_tracker_t *dst, int src_fd, uint32_t src_handle,
    uint32_t *dst_handle)
{
	uint32_t oid;
	uint32_t rights;
	int fd;

	if (expect_ok(gdi_sync_export(src_fd, src_handle,
	    GDI_EXPORT_FENCE_RIGHTS, &oid, &fd), "fence export") != 0)
		return (-1);
	if (gdi_sync_import(dst->ct_fd, 0, fd, &oid, &rights,
	    dst_handle) != 0) {
		(void) fprintf(stderr, "fence import: %s\n", strerror(errno));
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	if (track_handle(dst->ct_syncs, &dst->ct_nsyncs, *dst_handle,
	    "track imported fence") != 0)
		return (-1);
	return (0);
}

static int
create_binary_sync(combined_tracker_t *tr, uint32_t *handle)
{
	gdi_ioc_sync_create_t sc;

	(void) memset(&sc, 0, sizeof (sc));
	if (expect_ok(gdi_sync_create(tr->ct_fd, GDI_SYNC_KIND_BINARY, 0, 0,
	    0, &sc), "binary sync create") != 0)
		return (-1);
	if (track_handle(tr->ct_syncs, &tr->ct_nsyncs, sc.gsc_handle,
	    "track binary sync") != 0)
		return (-1);
	*handle = sc.gsc_handle;
	return (0);
}

static int
map_bo(int fd, const gdi_ioc_bo_create_t *bo, volatile uint32_t **mapp,
    uint64_t *lenp, const char *what)
{
	void *p;

	p = mmap(NULL, (size_t)bo->gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)bo->gbc_mmap_offset);
	if (p == MAP_FAILED) {
		(void) fprintf(stderr, "%s mmap: %s\n", what,
		    strerror(errno));
		return (-1);
	}
	*mapp = (volatile uint32_t *)p;
	*lenp = bo->gbc_alloc_size;
	return (0);
}

static void
unmap_if(volatile uint32_t **mapp, uint64_t len)
{
	if (*mapp != NULL) {
		(void) munmap((void *)*mapp, (size_t)len);
		*mapp = NULL;
	}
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

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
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
query_fence(int fd, uint32_t fence, uint32_t expect, const char *what)
{
	gdi_ioc_sync_query_t sq;

	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gdi_sync_query(fd, fence, &sq), what) != 0)
		return (-1);
	if (sq.gsq_status != expect) {
		(void) fprintf(stderr, "%s: status %u, expected %u\n",
		    what, sq.gsq_status, expect);
		return (-1);
	}
	return (0);
}

static int
commit_start(combined_tracker_t *disp, uint32_t selected,
    uint32_t bo_handle, const gdi_display_mode_desc_t *mode,
    uint32_t dep_handle, combined_commit_t *out)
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
	c.gdc_planes[0].gdps_bo_handle = bo_handle;
	c.gdc_planes[0].gdps_width = mode->gdmd_width;
	c.gdc_planes[0].gdps_height = mode->gdmd_height;
	c.gdc_planes[0].gdps_mode_id = mode->gdmd_id;
	c.gdc_planes[0].gdps_stride = mode_stride(mode->gdmd_width);
	c.gdc_planes[0].gdps_offset = 0;
	c.gdc_head_count = 1;
	c.gdc_heads[0].gdhs_head_id = c.gdc_planes[0].gdps_head_id;
	c.gdc_heads[0].gdhs_connector_id = c.gdc_planes[0].gdps_head_id;
	c.gdc_heads[0].gdhs_mode_id = c.gdc_planes[0].gdps_mode_id;
	c.gdc_heads[0].gdhs_bpc = 8;
	c.gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c.gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;

	if (dep_handle != 0) {
		c.gdc_dep_count = 1;
		c.gdc_dep_handles[0] = dep_handle;
	}
	if (expect_ok(gdi_display_commit(disp->ct_fd, &c),
	    "display commit") != 0)
		return (-1);
	out->cc_commit = c.gdc_handle;
	out->cc_cfence = c.gdc_completion_fence_handle;
	out->cc_rfence = c.gdc_release_fence_handle;
	if (track_handle(disp->ct_commits, &disp->ct_ncommits,
	    out->cc_commit, "track commit") != 0 ||
	    track_handle(disp->ct_syncs, &disp->ct_nsyncs,
	    out->cc_cfence, "track commit fence") != 0 ||
	    track_handle(disp->ct_syncs, &disp->ct_nsyncs,
	    out->cc_rfence, "track release fence") != 0)
		return (-1);
	return (0);
}

static int
commit_state(combined_tracker_t *disp, uint32_t commit, uint32_t expect,
    const char *what)
{
	gdi_ioc_display_commit_query_t cq;

	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gdi_display_commit_query(disp->ct_fd, commit, &cq),
	    what) != 0)
		return (-1);
	if (cq.gdcq_state != expect) {
		(void) fprintf(stderr, "%s: state %u, expected %u\n",
		    what, cq.gdcq_state, expect);
		return (-1);
	}
	return (0);
}

static int
wait_commit(combined_tracker_t *disp, const combined_commit_t *c,
    const char *what)
{
	gdi_ioc_display_owner_t owner;

	if (expect_ok(gdi_sync_wait_one(disp->ct_fd, c->cc_cfence, 0,
	    IGFX_COMBINED_TIMEOUT_NS), what) != 0)
		return (-1);
	if (commit_state(disp, c->cc_commit, GDI_DISPLAY_STATE_COMPLETED,
	    "commit query") != 0)
		return (-1);
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gdi_display_owner_query(disp->ct_fd, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "active scanout count mismatch\n");
		return (-1);
	}
	return (query_fence(disp->ct_fd, c->cc_rfence,
	    GDI_SYNC_STATUS_UNSIGNALED, "active release fence"));
}

static void
prepare_job(volatile uint32_t *map, uint32_t pattern)
{
	map[0] = pattern;
	map[1] = 0;
	__sync_synchronize();
}

static int
submit_job(combined_tracker_t *rt, uint32_t bo_handle, uint64_t token,
    uint32_t dep_handle, gdi_ioc_job_submit_t *js)
{
	(void) memset(js, 0, sizeof (*js));
	js->gjs_bo_handle = bo_handle;
	js->gjs_token = token;
	if (dep_handle != 0) {
		js->gjs_dep_count = 1;
		js->gjs_dep_handles[0] = dep_handle;
	}
	if (expect_ok(gdi_job_submit(rt->ct_fd, js), "job submit") != 0)
		return (-1);
	if (track_handle(rt->ct_jobs, &rt->ct_njobs, js->gjs_job_handle,
	    "track job") != 0 ||
	    track_handle(rt->ct_syncs, &rt->ct_nsyncs,
	    js->gjs_fence_handle, "track job fence") != 0)
		return (-1);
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
		(void) fprintf(stderr, "%s: state %u, expected %u\n",
		    what, jq.gjq_state, expect);
		return (-1);
	}
	return (0);
}

static int
wait_job_ok(int fd, const gdi_ioc_job_submit_t *js,
    volatile uint32_t *map, uint32_t pattern, const char *what)
{
	if (expect_ok(gdi_sync_wait_one(fd, js->gjs_fence_handle, 0,
	    IGFX_COMBINED_TIMEOUT_NS), what) != 0)
		return (-1);
	if (job_state(fd, js->gjs_job_handle, GDI_JOB_STATE_COMPLETED,
	    "job query") != 0)
		return (-1);
	if (map[1] != pattern) {
		(void) fprintf(stderr, "%s readback 0x%x, expected 0x%x\n",
		    what, map[1], pattern);
		return (-1);
	}
	return (0);
}

static int
expect_job_error(int fd, const gdi_ioc_job_submit_t *js, const char *what)
{
	if (gdi_sync_wait_one(fd, js->gjs_fence_handle, 0,
	    IGFX_COMBINED_TIMEOUT_NS) != -1 || errno != EIO) {
		(void) fprintf(stderr, "%s did not fail EIO\n", what);
		return (-1);
	}
	return (job_state(fd, js->gjs_job_handle, GDI_JOB_STATE_ERROR,
	    "job error query"));
}

static int
write_ready_file(const char *path)
{
	char buf[32];
	int fd;
	int len;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		(void) fprintf(stderr, "open %s: %s\n", path,
		    strerror(errno));
		return (-1);
	}
	len = snprintf(buf, sizeof (buf), "%ld\n", (long)getpid());
	if (len <= 0 || write(fd, buf, (size_t)len) != len) {
		(void) fprintf(stderr, "write %s: %s\n", path,
		    strerror(errno));
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	return (0);
}

static int
run_withdraw(const char *display_path, const char *render_path,
    const char *ready_path)
{
	combined_tracker_t dt;
	combined_tracker_t rt;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_bo_create_t fb_bo;
	gdi_ioc_bo_create_t djob_bo;
	gdi_display_mode_desc_t saved_mode;
	gdi_ioc_job_submit_t js;
	combined_commit_t c;
	volatile uint32_t *djob_map = NULL;
	uint64_t djob_map_len = 0;
	uint64_t max_bytes = 0;
	uint32_t selected = 0;
	uint32_t fb_disp = 0;
	uint32_t djob_rend = 0;
	uint32_t dep = 0;
	uint32_t i;
	boolean_t have_owner = B_FALSE;
	int display = -1;
	int render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&fb_bo, 0, sizeof (fb_bo));
	(void) memset(&djob_bo, 0, sizeof (djob_bo));
	(void) memset(&saved_mode, 0, sizeof (saved_mode));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&c, 0, sizeof (c));
	tracker_init(&dt, -1);
	tracker_init(&rt, -1);

	display = open_node(display_path);
	if (display < 0)
		goto out;
	render = open_node(render_path);
	if (render < 0)
		goto out;
	tracker_init(&dt, display);
	tracker_init(&rt, render);
	if (find_selected(display, &topo, &selected) != 0)
		goto out;
	if (expect_ok(gdi_display_modes(display, selected, &modes),
	    "display modes") != 0 || modes.gdm_count == 0) {
		(void) fprintf(stderr, "no display modes\n");
		goto out;
	}
	saved_mode = *preferred_mode(&modes);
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
	have_owner = B_TRUE;

	if (create_bo(&rt, max_bytes, NULL, &fb_bo) != 0 ||
	    import_bo(&dt, render, fb_bo.gbc_handle, &fb_disp) != 0 ||
	    create_bo(&dt, IGFX_COMBINED_BO_BYTES, NULL, &djob_bo) != 0 ||
	    import_bo(&rt, display, djob_bo.gbc_handle, &djob_rend) != 0 ||
	    map_bo(display, &djob_bo, &djob_map, &djob_map_len,
	    "display job BO") != 0)
		goto out;
	prepare_job(djob_map, 0xdeadbeefU);
	if (commit_start(&dt, selected, fb_disp, &saved_mode, 0, &c) != 0 ||
	    wait_commit(&dt, &c, "withdraw scanout completion") != 0 ||
	    create_binary_sync(&rt, &dep) != 0 ||
	    submit_job(&rt, djob_rend, 101, dep, &js) != 0)
		goto out;
	if (js.gjs_state != GDI_JOB_STATE_PENDING) {
		(void) fprintf(stderr, "withdraw job state %u\n",
		    js.gjs_state);
		goto out;
	}
	if (write_ready_file(ready_path) != 0)
		goto out;
	if (expect_ok(gdi_sync_wait_one(display, c.cc_rfence, 0,
	    IGFX_COMBINED_TIMEOUT_NS), "withdraw release fence") != 0)
		goto out;
	if (expect_job_error(render, &js,
	    "withdraw pending job") != 0)
		goto out;
	(void) printf("gate-f-igfx-combined: ok withdrawal\n");
	rc = EXIT_SUCCESS;

out:
	unmap_if(&djob_map, djob_map_len);
	cleanup_tracker(&dt);
	cleanup_tracker(&rt);
	if (display >= 0) {
		if (have_owner)
			(void) gdi_display_owner_release(display, &owner);
		(void) close(display);
	}
	if (render >= 0)
		(void) close(render);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] :
	    "/dev/gfx/render0";
	combined_tracker_t dt;
	combined_tracker_t rt;
	gdi_device_info_t info;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_bo_create_t fb_bo;
	gdi_ioc_bo_create_t djob_bo;
	gdi_ioc_bo_create_t rjob_bo;
	gdi_ioc_bo_accounting_t base_disp;
	gdi_ioc_bo_accounting_t base_rend;
	gdi_ioc_bo_accounting_t acct;
	gdi_ioc_delegation_t dlg;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_submit_t js2;
	gdi_display_mode_desc_t saved_mode;
	combined_commit_t c1;
	combined_commit_t c2;
	combined_commit_t c3;
	combined_commit_t c4;
	combined_commit_t c5;
	volatile uint32_t *fb_map = NULL;
	volatile uint32_t *djob_map = NULL;
	volatile uint32_t *rjob_map = NULL;
	uint64_t fb_map_len = 0;
	uint64_t djob_map_len = 0;
	uint64_t rjob_map_len = 0;
	uint64_t max_bytes = 0;
	uint32_t selected = 0;
	uint32_t fb_disp = 0;
	uint32_t djob_rend = 0;
	uint32_t dep = 0;
	uint32_t job_fence_disp = 0;
	uint32_t rfence_rend = 0;
	uint32_t reset_before = 0;
	uint32_t dlg_handle = 0;
	uint32_t i;
	boolean_t have_owner = B_FALSE;
	int display = -1;
	int render = -1;
	int check_display = -1;
	int rc = EXIT_FAILURE;

	if (argc > 3) {
		if (strcmp(argv[3], "--withdraw") != 0 || argc < 5) {
			(void) fprintf(stderr, "usage: %s [display-node] "
			    "[render-node] [--withdraw ready-file]\n",
			    argv[0]);
			return (EXIT_FAILURE);
		}
		return (run_withdraw(display_path, render_path, argv[4]));
	}

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&fb_bo, 0, sizeof (fb_bo));
	(void) memset(&djob_bo, 0, sizeof (djob_bo));
	(void) memset(&rjob_bo, 0, sizeof (rjob_bo));
	(void) memset(&base_disp, 0, sizeof (base_disp));
	(void) memset(&base_rend, 0, sizeof (base_rend));
	(void) memset(&acct, 0, sizeof (acct));
	(void) memset(&dlg, 0, sizeof (dlg));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&js2, 0, sizeof (js2));
	(void) memset(&saved_mode, 0, sizeof (saved_mode));
	(void) memset(&c1, 0, sizeof (c1));
	(void) memset(&c2, 0, sizeof (c2));
	(void) memset(&c3, 0, sizeof (c3));
	(void) memset(&c4, 0, sizeof (c4));
	(void) memset(&c5, 0, sizeof (c5));
	tracker_init(&dt, -1);
	tracker_init(&rt, -1);

	display = open_node(display_path);
	if (display < 0)
		goto out;
	render = open_node(render_path);
	if (render < 0)
		goto out;
	tracker_init(&dt, display);
	tracker_init(&rt, render);

	/* Combined provider role identity and wrong-node separation. */
	if (expect_ok(gdi_device_query(display, &info),
	    "display device query") != 0 ||
	    strncmp(info.gdi_provider, "igfx", 4) != 0 ||
	    info.gdi_capabilities != GDI_CAP_DISPLAY ||
	    expect_ok(gdi_device_query(render, &info),
	    "render device query") != 0 ||
	    strncmp(info.gdi_provider, "igfx", 4) != 0 ||
	    info.gdi_capabilities != GDI_CAP_RENDER ||
	    expect_errno(gdi_display_query(render, &info), ENOTTY,
	    "render display query") != 0 ||
	    expect_errno(gdi_accel_query(display, &info), ENOTTY,
	    "display accel query") != 0) {
		(void) fprintf(stderr, "combined provider identity mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_bo_accounting(display, "", &base_disp),
	    "display BO accounting baseline") != 0 ||
	    expect_ok(gdi_bo_accounting(render, "", &base_rend),
	    "render BO accounting baseline") != 0 ||
	    base_disp.gbz_global_bytes != base_rend.gbz_global_bytes ||
	    base_disp.gbz_global_bos != base_rend.gbz_global_bos) {
		(void) fprintf(stderr, "BO accounting baseline mismatch\n");
		goto out;
	}
	if (find_selected(display, &topo, &selected) != 0)
		goto out;
	if (expect_ok(gdi_display_modes(display, selected, &modes),
	    "display modes") != 0 || modes.gdm_count == 0) {
		(void) fprintf(stderr, "connected connector has no modes\n");
		goto out;
	}
	saved_mode = *preferred_mode(&modes);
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
	have_owner = B_TRUE;

	/*
	 * Render-owned scanout BO imported into display, and display-owned
	 * job BO imported into render.  Both are actually consumed by the
	 * opposite role.
	 */
	if (create_bo(&rt, max_bytes, NULL, &fb_bo) != 0 ||
	    import_bo(&dt, render, fb_bo.gbc_handle, &fb_disp) != 0 ||
	    map_bo(render, &fb_bo, &fb_map, &fb_map_len,
	    "scanout BO") != 0 ||
	    create_bo(&dt, IGFX_COMBINED_BO_BYTES, NULL, &djob_bo) != 0 ||
	    import_bo(&rt, display, djob_bo.gbc_handle, &djob_rend) != 0 ||
	    map_bo(display, &djob_bo, &djob_map, &djob_map_len,
	    "display job BO") != 0 ||
	    create_bo(&rt, IGFX_COMBINED_BO_BYTES, NULL, &rjob_bo) != 0 ||
	    map_bo(render, &rjob_bo, &rjob_map, &rjob_map_len,
	    "render job BO") != 0)
		goto out;
	for (i = 0; i < fb_bo.gbc_alloc_size / sizeof (uint32_t); i++)
		fb_map[i] = 0x00112233U;

	/* Active scanout plus concurrent GPU job. */
	if (commit_start(&dt, selected, fb_disp, &saved_mode, 0, &c1) != 0 ||
	    wait_commit(&dt, &c1, "initial scanout completion") != 0)
		goto out;
	prepare_job(djob_map, 0x1111aaaaU);
	if (submit_job(&rt, djob_rend, 1, 0, &js) != 0 ||
	    wait_job_ok(render, &js, djob_map, 0x1111aaaaU,
	    "concurrent job") != 0 ||
	    query_fence(display, c1.cc_rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "scanout after concurrent job") != 0)
		goto out;

	/* Render completion fence -> display commit dependency. */
	prepare_job(djob_map, 0x2222bbbbU);
	if (create_binary_sync(&rt, &dep) != 0 ||
	    submit_job(&rt, djob_rend, 2, dep, &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_PENDING ||
	    import_fence(&dt, render, js.gjs_fence_handle,
	    &job_fence_disp) != 0 ||
	    commit_start(&dt, selected, fb_disp, &saved_mode,
	    job_fence_disp, &c2) != 0 ||
	    commit_state(&dt, c2.cc_commit, GDI_DISPLAY_STATE_PENDING,
	    "dependent commit state") != 0 ||
	    expect_ok(gdi_sync_signal(render, dep, 0),
	    "signal render dependency") != 0 ||
	    wait_job_ok(render, &js, djob_map, 0x2222bbbbU,
	    "render dependency job") != 0 ||
	    wait_commit(&dt, &c2, "dependent scanout completion") != 0 ||
	    query_fence(display, c1.cc_rfence, GDI_SYNC_STATUS_SIGNALED,
	    "replaced scanout release") != 0)
		goto out;

	/* Scanout release fence -> accelerator job dependency. */
	prepare_job(djob_map, 0x3333ccccU);
	if (import_fence(&rt, display, c2.cc_rfence, &rfence_rend) != 0 ||
	    submit_job(&rt, djob_rend, 3, rfence_rend, &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_PENDING ||
	    expect_ok(gdi_display_disable(display),
	    "disable for release dependency") != 0 ||
	    query_fence(display, c2.cc_rfence, GDI_SYNC_STATUS_SIGNALED,
	    "disabled scanout release") != 0 ||
	    wait_job_ok(render, &js, djob_map, 0x3333ccccU,
	    "scanout release job") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "post-disable owner query") != 0 ||
	    owner.gdo_active_scanouts != 0)
		goto out;

	/* Display reset while an accelerator job is pending. */
	if (commit_start(&dt, selected, fb_disp, &saved_mode, 0, &c3) != 0 ||
	    wait_commit(&dt, &c3, "reset scanout completion") != 0 ||
	    create_binary_sync(&rt, &dep) != 0)
		goto out;
	prepare_job(djob_map, 0x4444ddddU);
	if (submit_job(&rt, djob_rend, 4, dep, &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_PENDING ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "pre-reset owner query") != 0)
		goto out;
	reset_before = owner.gdo_reset_count;
	if (expect_ok(gdi_display_reset(display,
	    GDI_DISPLAY_RESET_FLAG_NONE), "display reset") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "post-reset owner query") != 0 ||
	    owner.gdo_reset_count != reset_before + 1 ||
	    owner.gdo_active_scanouts != 0 ||
	    query_fence(display, c3.cc_rfence, GDI_SYNC_STATUS_SIGNALED,
	    "display reset release") != 0 ||
	    job_state(render, js.gjs_job_handle, GDI_JOB_STATE_PENDING,
	    "job after display reset") != 0 ||
	    expect_ok(gdi_sync_signal(render, dep, 0),
	    "signal post-display-reset dependency") != 0 ||
	    wait_job_ok(render, &js, djob_map, 0x4444ddddU,
	    "post-display-reset job") != 0)
		goto out;

	/* Accelerator reset with active scanout preserved. */
	if (commit_start(&dt, selected, fb_disp, &saved_mode, 0, &c4) != 0 ||
	    wait_commit(&dt, &c4, "accel reset scanout completion") != 0 ||
	    expect_ok(gdi_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &dlg), "reset delegation") != 0)
		goto out;
	dlg_handle = dlg.gdlg_handle;
	if (create_binary_sync(&rt, &dep) != 0)
		goto out;
	prepare_job(djob_map, 0x5555eeeeU);
	if (submit_job(&rt, djob_rend, 5, dep, &js) != 0 ||
	    js.gjs_state != GDI_JOB_STATE_PENDING ||
	    expect_errno(gdi_accel_reset(render,
	    GDI_RESET_FLAG_TEST_FAIL), EIO, "failed accel reset") != 0 ||
	    job_state(render, js.gjs_job_handle, GDI_JOB_STATE_PENDING,
	    "job after failed accel reset") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner after failed accel reset") != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    query_fence(display, c4.cc_rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "scanout after failed accel reset") != 0 ||
	    expect_ok(gdi_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "accel reset") != 0 ||
	    expect_job_error(render, &js, "pending accel reset job") != 0 ||
	    expect_ok(gdi_display_owner_query(display, &owner),
	    "owner after accel reset") != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    query_fence(display, c4.cc_rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "scanout after accel reset") != 0)
		goto out;
	if (expect_ok(gdi_accel_delegation_destroy(render,
	    dlg_handle), "delegation destroy") != 0)
		goto out;
	dlg_handle = 0;
	prepare_job(djob_map, 0x6666ffffU);
	if (submit_job(&rt, djob_rend, 6, 0, &js2) != 0 ||
	    wait_job_ok(render, &js2, djob_map, 0x6666ffffU,
	    "post-accel-reset job") != 0 ||
	    query_fence(display, c4.cc_rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "scanout after post-reset job") != 0 ||
	    expect_ok(gdi_display_disable(display),
	    "disable after accel reset") != 0 ||
	    query_fence(display, c4.cc_rfence, GDI_SYNC_STATUS_SIGNALED,
	    "accel reset scanout release") != 0)
		goto out;

	/*
	 * Display owner close releases active scanout, which satisfies a
	 * pending render job using renderer-owned storage.
	 */
	if (commit_start(&dt, selected, fb_disp, &saved_mode, 0, &c5) != 0 ||
	    wait_commit(&dt, &c5, "close scanout completion") != 0 ||
	    import_fence(&rt, display, c5.cc_rfence, &rfence_rend) != 0)
		goto out;
	prepare_job(rjob_map, 0x77770000U);
	if (submit_job(&rt, rjob_bo.gbc_handle, 7, rfence_rend, &js2) != 0 ||
	    js2.gjs_state != GDI_JOB_STATE_PENDING)
		goto out;
	unmap_if(&fb_map, fb_map_len);
	unmap_if(&djob_map, djob_map_len);
	dt.ct_fd = -1;
	(void) close(display);
	display = -1;
	have_owner = B_FALSE;
	if (expect_ok(gdi_sync_wait_one(render, rfence_rend, 0,
	    IGFX_COMBINED_TIMEOUT_NS), "owner close release fence") != 0 ||
	    query_fence(render, rfence_rend, GDI_SYNC_STATUS_SIGNALED,
	    "owner close release status") != 0 ||
	    wait_job_ok(render, &js2, rjob_map, 0x77770000U,
	    "owner close render job") != 0)
		goto out;
	check_display = open_node(display_path);
	if (check_display < 0)
		goto out;
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gdi_display_owner_query(check_display, &owner),
	    "closed owner query") != 0 || owner.gdo_active_scanouts != 0) {
		(void) fprintf(stderr,
		    "display owner close did not release scanout\n");
		goto out;
	}
	(void) close(check_display);
	check_display = -1;
	unmap_if(&rjob_map, rjob_map_len);
	cleanup_tracker(&rt);
	if (expect_ok(gdi_bo_accounting(render, "", &acct),
	    "final BO accounting") != 0 ||
	    acct.gbz_client_handles != 0 || acct.gbz_client_bytes != 0 ||
	    acct.gbz_domain_bytes != base_rend.gbz_domain_bytes ||
	    acct.gbz_domain_bos != base_rend.gbz_domain_bos ||
	    acct.gbz_global_bytes != base_disp.gbz_global_bytes ||
	    acct.gbz_global_bos != base_disp.gbz_global_bos) {
		(void) fprintf(stderr,
		    "combined BO accounting leak client=%llu/%llu "
		    "domain=%llu/%llu global=%llu/%llu\n",
		    (unsigned long long)acct.gbz_client_bytes, 0ULL,
		    (unsigned long long)acct.gbz_domain_bytes,
		    (unsigned long long)base_rend.gbz_domain_bytes,
		    (unsigned long long)acct.gbz_global_bytes,
		    (unsigned long long)base_disp.gbz_global_bytes);
		goto out;
	}
	(void) printf("gate-f-igfx-combined: ok scanout jobs fences reset "
	    "close\n");
	rc = EXIT_SUCCESS;

out:
	if (display >= 0)
		(void) gdi_display_disable(display);
	unmap_if(&fb_map, fb_map_len);
	unmap_if(&djob_map, djob_map_len);
	unmap_if(&rjob_map, rjob_map_len);
	if (dlg_handle != 0 && render >= 0)
		(void) gdi_accel_delegation_destroy(render, dlg_handle);
	cleanup_tracker(&dt);
	cleanup_tracker(&rt);
	if (check_display >= 0)
		(void) close(check_display);
	if (display >= 0) {
		if (have_owner)
			(void) gdi_display_owner_release(display, &owner);
		(void) close(display);
	}
	if (render >= 0)
		(void) close(render);
	return (rc);
}
