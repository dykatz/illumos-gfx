/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx restricted scanout recovery: exercise disable, reset,
 * power-off and repeated enable/disable restoration of the captured firmware
 * display state, verify replacement failure rollback with controlled TEST_FAIL
 * injection and display BO accounting baseline, then (when given a ready-file
 * path) leave scanout active for the harness to detach and unload igfx while
 * scanout is live.
 *
 * The igfx provider verifies GGTT PTE and register readback during restore;
 * failures are logged and cause disable/reset/power-off ioctls to fail.
 * Visual console/panel observation is a separate manual check.
 *
 * Requires the igfx driver attached with bringup_display=1 on hardware with
 * an active HDMIB/DDI B/transcoder A path.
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

#define	IGFX_RECOVERY_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	IGFX_RECOVERY_MAX_COMMITS	32U

typedef struct igfx_mode {
	uint32_t width;
	uint32_t height;
} igfx_mode_t;

typedef struct recovery_ctx {
	int display;
	uint32_t commits[IGFX_RECOVERY_MAX_COMMITS];
	uint32_t cfences[IGFX_RECOVERY_MAX_COMMITS];
	uint32_t rfences[IGFX_RECOVERY_MAX_COMMITS];
	uint32_t count;
} recovery_ctx_t;

static const igfx_mode_t igfx_modes[] = {
	{ 1920, 1080 },
	{ 1280, 720 },
	{ 1024, 768 },
	{ 800, 600 },
	{ 640, 480 }
};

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

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static void
set_plane(gdi_ioc_display_commit_t *c, uint32_t plane_id,
    uint32_t head_id, uint32_t bo_handle, uint32_t width, uint32_t height,
    uint64_t stride, uint64_t offset, uint32_t format)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	c->gdc_plane_count = 1;
	c->gdc_planes[0].gdps_plane_id = plane_id;
	c->gdc_planes[0].gdps_head_id = head_id;
	c->gdc_planes[0].gdps_format = format;
	c->gdc_planes[0].gdps_bo_handle = bo_handle;
	c->gdc_planes[0].gdps_width = width;
	c->gdc_planes[0].gdps_height = height;
	c->gdc_planes[0].gdps_stride = stride;
	c->gdc_planes[0].gdps_offset = offset;
	c->gdc_head_count = 1;
	c->gdc_heads[0].gdhs_head_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_connector_id = c->gdc_planes[0].gdps_head_id;
	c->gdc_heads[0].gdhs_mode_id = c->gdc_planes[0].gdps_mode_id;
	c->gdc_heads[0].gdhs_bpc = 8;
	c->gdc_heads[0].gdhs_color_space = GDI_COLOR_SPACE_RGB;
	c->gdc_heads[0].gdhs_colorimetry = GDI_COLORIMETRY_BT709;

}

static int
query_fence(int fd, uint32_t fence_handle, uint32_t expect,
    const char *what)
{
	gdi_ioc_sync_query_t sq;

	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gfx_sync_query(fd, fence_handle, &sq), what) != 0)
		return (-1);
	if (sq.gsq_status != expect) {
		(void) fprintf(stderr, "%s: status %u, expected %u\n",
		    what, sq.gsq_status, expect);
		return (-1);
	}
	return (0);
}

static int
do_commit(recovery_ctx_t *ctx, uint32_t selected, uint32_t bo_handle,
    uint32_t width, uint32_t height, uint64_t stride, uint32_t *rfencep)
{
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_owner_t owner;
	uint32_t idx;

	if (ctx->count >= IGFX_RECOVERY_MAX_COMMITS) {
		(void) fprintf(stderr, "too many recovery commits\n");
		return (-1);
	}
	set_plane(&c, selected, selected, bo_handle, width, height, stride, 0,
	    GDI_FORMAT_XRGB8888);
	if (expect_ok(gfx_display_commit(ctx->display, &c),
	    "scanout commit") != 0)
		return (-1);
	idx = ctx->count++;
	ctx->commits[idx] = c.gdc_handle;
	ctx->cfences[idx] = c.gdc_completion_fence_handle;
	ctx->rfences[idx] = c.gdc_release_fence_handle;
	*rfencep = c.gdc_release_fence_handle;

	if (expect_ok(gfx_sync_wait_one(ctx->display,
	    c.gdc_completion_fence_handle, 0,
	    IGFX_RECOVERY_TIMEOUT_NS), "scanout completion") != 0)
		return (-1);
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gfx_display_commit_query(ctx->display,
	    c.gdc_handle, &cq), "commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED) {
		(void) fprintf(stderr, "scanout commit state mismatch\n");
		return (-1);
	}
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gfx_display_owner_query(ctx->display, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "active scanout count mismatch\n");
		return (-1);
	}
	if (query_fence(ctx->display, c.gdc_release_fence_handle,
	    GDI_SYNC_STATUS_UNSIGNALED, "active release fence") != 0)
		return (-1);
	return (0);
}

static int
do_failed_commit(recovery_ctx_t *ctx, uint32_t selected,
    uint32_t bo_handle, uint32_t width, uint32_t height, uint64_t stride,
    uint32_t active_rfence)
{
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_display_owner_t owner;
	uint32_t idx;

	if (ctx->count >= IGFX_RECOVERY_MAX_COMMITS) {
		(void) fprintf(stderr, "too many recovery commits\n");
		return (-1);
	}
	set_plane(&c, selected, selected, bo_handle, width, height, stride, 0,
	    GDI_FORMAT_XRGB8888);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL;
	if (expect_ok(gfx_display_commit(ctx->display, &c),
	    "injected failing commit") != 0)
		return (-1);
	idx = ctx->count++;
	ctx->commits[idx] = c.gdc_handle;
	ctx->cfences[idx] = c.gdc_completion_fence_handle;
	ctx->rfences[idx] = c.gdc_release_fence_handle;

	if (expect_errno(gfx_sync_wait_one(ctx->display,
	    c.gdc_completion_fence_handle, 0, IGFX_RECOVERY_TIMEOUT_NS),
	    EIO, "injected commit completion") != 0)
		return (-1);
	(void) memset(&cq, 0, sizeof (cq));
	if (expect_ok(gfx_display_commit_query(ctx->display,
	    c.gdc_handle, &cq), "injected commit query") != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_ERROR) {
		(void) fprintf(stderr, "injected commit state mismatch\n");
		return (-1);
	}
	if (query_fence(ctx->display, c.gdc_release_fence_handle,
	    GDI_SYNC_STATUS_ERROR, "injected release fence") != 0 ||
	    query_fence(ctx->display, active_rfence,
	    GDI_SYNC_STATUS_UNSIGNALED,
	    "preserved active release fence") != 0)
		return (-1);
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gfx_display_owner_query(ctx->display, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr,
		    "failed replacement changed active scanout\n");
		return (-1);
	}
	return (0);
}

static void
cleanup_ctx(recovery_ctx_t *ctx)
{
	uint32_t i;

	for (i = 0; i < ctx->count; i++) {
		if (ctx->commits[i] != 0) {
			(void) gfx_display_commit_destroy(ctx->display,
			    ctx->commits[i]);
			ctx->commits[i] = 0;
		}
		if (ctx->cfences[i] != 0) {
			(void) gfx_sync_destroy(ctx->display,
			    ctx->cfences[i]);
			ctx->cfences[i] = 0;
		}
		if (ctx->rfences[i] != 0) {
			(void) gfx_sync_destroy(ctx->display,
			    ctx->rfences[i]);
			ctx->rfences[i] = 0;
		}
	}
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

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	const char *ready_path = argc > 2 ? argv[2] : NULL;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_t c;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_accounting_t acct_base;
	gdi_ioc_bo_accounting_t acct_now;
	recovery_ctx_t ctx;
	volatile uint32_t *map = NULL;
	uint32_t selected = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	uint64_t stride = 0;
	uint64_t max_bytes = 0;
	uint32_t rfence = 0;
	uint32_t reset_before = 0;
	uint32_t i;
	int have_selected = 0;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&acct_base, 0, sizeof (acct_base));
	(void) memset(&acct_now, 0, sizeof (acct_now));
	(void) memset(&ctx, 0, sizeof (ctx));

	display = open_node(display_path);
	if (display < 0)
		goto out;
	ctx.display = display;
	if (expect_ok(gfx_display_topology(display, &topo),
	    "display topology") != 0)
		goto out;
	for (i = 0; i < topo.gdt_connector_count; i++) {
		if (topo.gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			selected = topo.gdt_connectors[i].gdcd_id;
			have_selected = 1;
			break;
		}
	}
	if (!have_selected) {
		(void) fprintf(stderr, "no connected display connector\n");
		goto out;
	}
	if (expect_ok(gfx_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "owner acquire") != 0)
		goto out;
	if (expect_ok(gfx_bo_accounting(display, "", &acct_base),
	    "BO accounting baseline") != 0)
		goto out;

	for (i = 0; i < sizeof (igfx_modes) / sizeof (igfx_modes[0]); i++) {
		uint64_t bytes = mode_stride(igfx_modes[i].width) *
		    igfx_modes[i].height;

		if (bytes > max_bytes)
			max_bytes = bytes;
	}
	max_bytes = ((max_bytes + 4095ULL) & ~4095ULL) + 4096ULL;
	if (expect_ok(gfx_bo_create(display, max_bytes, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "display BO create") != 0)
		goto out;
	map = mmap(NULL, (size_t)bo.gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, display,
	    (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		map = NULL;
		(void) fprintf(stderr, "display BO mmap: %s\n",
		    strerror(errno));
		goto out;
	}
	for (i = 0; i < bo.gbc_alloc_size / sizeof (uint32_t); i++)
		map[i] = 0x00112233U;

	for (i = 0; i < sizeof (igfx_modes) / sizeof (igfx_modes[0]); i++) {
		uint32_t w = igfx_modes[i].width;
		uint32_t h = igfx_modes[i].height;
		uint64_t s = mode_stride(w);

		set_plane(&c, selected, selected, bo.gbc_handle, w, h, s,
		    0, GDI_FORMAT_XRGB8888);
		c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
		if (gfx_display_commit(display, &c) == 0) {
			width = w;
			height = h;
			stride = s;
			break;
		}
	}
	if (width == 0) {
		(void) fprintf(stderr,
		    "no supported active HDMIB scanout mode found\n");
		goto out;
	}

	if (ready_path != NULL) {
		if (do_commit(&ctx, selected, bo.gbc_handle, width, height,
		    stride, &rfence) != 0)
			goto out;
		if (write_ready_file(ready_path) != 0)
			goto out;
		if (expect_ok(gfx_sync_wait_one(display, rfence, 0,
		    IGFX_RECOVERY_TIMEOUT_NS), "withdrawal release") != 0)
			goto out;
		(void) printf("gate-f-igfx-recovery: ok withdrawal\n");
		rc = EXIT_SUCCESS;
		goto out;
	}

	/* Disable restoration. */
	if (do_commit(&ctx, selected, bo.gbc_handle, width, height, stride,
	    &rfence) != 0)
		goto out;
	if (expect_ok(gfx_display_disable(display), "display disable") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 0 ||
	    query_fence(display, rfence, GDI_SYNC_STATUS_SIGNALED,
	    "disabled release fence") != 0) {
		(void) fprintf(stderr, "disable recovery mismatch\n");
		goto out;
	}

	/* Reset restoration. */
	if (do_commit(&ctx, selected, bo.gbc_handle, width, height, stride,
	    &rfence) != 0)
		goto out;
	(void) memset(&owner, 0, sizeof (owner));
	if (expect_ok(gfx_display_owner_query(display, &owner),
	    "owner query") != 0) {
		(void) fprintf(stderr, "reset owner query failed\n");
		goto out;
	}
	reset_before = owner.gdo_reset_count;
	if (expect_ok(gfx_display_reset(display,
	    GDI_DISPLAY_RESET_FLAG_NONE), "display reset") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "owner query") != 0 ||
	    owner.gdo_reset_count != reset_before + 1 ||
	    owner.gdo_active_scanouts != 0 ||
	    query_fence(display, rfence, GDI_SYNC_STATUS_SIGNALED,
	    "reset release fence") != 0) {
		(void) fprintf(stderr, "reset recovery mismatch\n");
		goto out;
	}

	/* Power-off restoration and power-on re-enable. */
	if (do_commit(&ctx, selected, bo.gbc_handle, width, height, stride,
	    &rfence) != 0)
		goto out;
	if (expect_ok(gfx_display_set_power(display,
	    GDI_DISPLAY_POWER_OFF), "power off") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "owner query") != 0 || owner.gdo_powered != 0 ||
	    owner.gdo_active_scanouts != 0 ||
	    query_fence(display, rfence, GDI_SYNC_STATUS_SIGNALED,
	    "power-off release fence") != 0) {
		(void) fprintf(stderr, "power-off recovery mismatch\n");
		goto out;
	}
	if (expect_ok(gfx_display_set_power(display,
	    GDI_DISPLAY_POWER_ON), "power on") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "owner query") != 0 || owner.gdo_powered != 1) {
		(void) fprintf(stderr, "power-on recovery mismatch\n");
		goto out;
	}
	if (do_commit(&ctx, selected, bo.gbc_handle, width, height, stride,
	    &rfence) != 0 ||
	    expect_ok(gfx_display_disable(display), "final disable") != 0) {
		(void) fprintf(stderr, "post-power-on recovery mismatch\n");
		goto out;
	}

	/* Replacement failure must leave the previous scanout intact. */
	if (do_commit(&ctx, selected, bo.gbc_handle, width, height, stride,
	    &rfence) != 0 ||
	    do_failed_commit(&ctx, selected, bo.gbc_handle, width, height,
	    stride, rfence) != 0)
		goto out;
	if (expect_ok(gfx_display_disable(display),
	    "disable after failed replacement") != 0 ||
	    expect_ok(gfx_display_owner_query(display, &owner),
	    "owner query") != 0 || owner.gdo_active_scanouts != 0 ||
	    query_fence(display, rfence, GDI_SYNC_STATUS_SIGNALED,
	    "preserved scanout release fence") != 0) {
		(void) fprintf(stderr,
		    "failed replacement rollback mismatch\n");
		goto out;
	}

	/* Repeated enable/disable cycles must release scanout each time. */
	for (i = 0; i < 8; i++) {
		if (do_commit(&ctx, selected, bo.gbc_handle, width, height,
		    stride, &rfence) != 0 ||
		    expect_ok(gfx_display_disable(display),
		    "cycle disable") != 0 ||
		    expect_ok(gfx_display_owner_query(display, &owner),
		    "owner query") != 0 || owner.gdo_active_scanouts != 0 ||
		    query_fence(display, rfence, GDI_SYNC_STATUS_SIGNALED,
		    "cycle release fence") != 0) {
			(void) fprintf(stderr,
			    "repeated cycle mismatch at %u\n", i);
			goto out;
		}
	}

	/* Release every object and confirm no display BO references leaked. */
	cleanup_ctx(&ctx);
	if (map != NULL) {
		(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
		map = NULL;
	}
	if (bo.gbc_handle != 0) {
		(void) gfx_bo_destroy(display, bo.gbc_handle);
		bo.gbc_handle = 0;
	}
	if (expect_ok(gfx_bo_accounting(display, "", &acct_now),
	    "BO accounting final") != 0 ||
	    acct_now.gbz_client_bytes != acct_base.gbz_client_bytes ||
	    acct_now.gbz_domain_bytes != acct_base.gbz_domain_bytes ||
	    acct_now.gbz_global_bytes != acct_base.gbz_global_bytes ||
	    acct_now.gbz_client_handles != acct_base.gbz_client_handles ||
	    acct_now.gbz_domain_bos != acct_base.gbz_domain_bos) {
		(void) fprintf(stderr,
		    "display BO accounting leak client=%llu/%llu "
		    "domain=%llu/%llu global=%llu/%llu\n",
		    (unsigned long long)acct_now.gbz_client_bytes,
		    (unsigned long long)acct_base.gbz_client_bytes,
		    (unsigned long long)acct_now.gbz_domain_bytes,
		    (unsigned long long)acct_base.gbz_domain_bytes,
		    (unsigned long long)acct_now.gbz_global_bytes,
		    (unsigned long long)acct_base.gbz_global_bytes);
		goto out;
	}

	(void) printf("gate-f-igfx-recovery: ok disable reset power\n");
	rc = EXIT_SUCCESS;
out:
	cleanup_ctx(&ctx);
	if (map != NULL)
		(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	if (display >= 0) {
		(void) gfx_display_owner_release(display, &owner);
		(void) close(display);
	}
	return (rc);
}
