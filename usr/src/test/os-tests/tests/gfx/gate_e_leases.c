/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H display leases: owner-only creation, FD export/import between display
 * opens, lease-mediated ownership handoff, revocation of ownership and pending
 * commits, creator-death revocation, lessee close, provider withdrawal
 * revocation, wrong-node and cross-provider rejection, and lease limits.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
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
run_cmd(const char *cmd)
{
	int rc = system(cmd);

	if (rc == -1)
		return (-1);
	if (!WIFEXITED(rc) || WEXITSTATUS(rc) != 0)
		return (-1);
	return (0);
}

static int
find_mod_id(const char *name, int *idp)
{
	char line[512];
	char module[64];
	FILE *fp;
	int id;

	fp = popen("/usr/sbin/modinfo", "r");
	if (fp == NULL)
		return (-1);
	while (fgets(line, sizeof (line), fp) != NULL) {
		if (sscanf(line, "%d %*s %*s %*s %*s %63s", &id, module) == 2 &&
		    strcmp(module, name) == 0) {
			(void) pclose(fp);
			*idp = id;
			return (0);
		}
	}
	(void) pclose(fp);
	return (-1);
}

static int
unload_vgfx(void)
{
	char cmd[256];
	int id;

	if (find_mod_id("vgfx", &id) != 0)
		return (-1);
	if (geteuid() == 0)
		(void) snprintf(cmd, sizeof (cmd), "/usr/sbin/modunload -i %d",
		    id);
	else
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/bin/pfexec /usr/sbin/modunload -i %d", id);
	return (run_cmd(cmd));
}

static int
reload_vgfx(void)
{
	char cmd[1024];
	const char *pfx = geteuid() == 0 ? "" : "/usr/bin/pfexec ";

	(void) snprintf(cmd, sizeof (cmd),
	    "%s/usr/sbin/modload /kernel/drv/amd64/vgfx && "
	    "%s/usr/sbin/devfsadm -i vgfx && "
	    "%s/usr/bin/mkdir -p /dev/gfx && "
	    "%s/usr/bin/ln -sf ../../devices/pseudo/gfx@0:display0 "
	    "/dev/gfx/display0 && "
	    "%s/usr/bin/ln -sf ../../devices/pseudo/gfx@0:render0 "
	    "/dev/gfx/render0 && "
	    "%s/usr/bin/chmod 0666 /devices/pseudo/gfx@0:display0 && "
	    "%s/usr/bin/chmod 0666 /devices/pseudo/gfx@0:render0",
	    pfx, pfx, pfx, pfx, pfx, pfx, pfx);
	return (run_cmd(cmd));
}

static int
accounting(int fd, uint64_t *global)
{
	gdi_ioc_bo_accounting_t acct;

	if (gdi_bo_accounting(fd, "vgfx-core0", &acct) != 0)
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
wait_commit(int fd, uint32_t fence, int expect_error, const char *what)
{
	if (expect_error)
		return (expect_errno(gdi_sync_wait_one(fd, fence, 0,
		    ms(2000)), EIO, what));
	return (expect_ok(gdi_sync_wait_one(fd, fence, 0, ms(2000)), what));
}

static int
drain_events(int fd)
{
	gdi_ioc_display_event_read_t er;

	for (;;) {
		if (gdi_display_event_read(fd, &er) != 0)
			return (-1);
		if (er.ger_count == 0)
			return (0);
	}
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	const char *display1_path = argc > 3 ? argv[3] :
	    "/dev/gfx/display1";
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_lease_t lease;
	gdi_ioc_display_lease_t lq;
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_sync_query_t sq;
	gdi_ioc_bo_create_t bo;
	uint32_t lease1 = 0, lease2 = 0, lease3 = 0, lease4 = 0, lease5 = 0;
	uint32_t lease1_b = 0, lease1_c = 0, lease1_ro = 0;
	uint32_t lease2_b = 0, lease3_b = 0, lease4_b = 0, lease5_b = 0;
	uint32_t lease1_id = 0;
	uint32_t commit1 = 0, cfence1 = 0, rfence1 = 0;
	uint32_t stuck = 0, sfence = 0, srfence = 0;
	uint32_t commit3 = 0, cfence3 = 0, rfence3 = 0;
	uint32_t commit5 = 0, cfence5 = 0, rfence5 = 0;
	uint32_t oid, rights, handle;
	uint64_t base = 0, now = 0;
	int lfd = -1;
	int tmpfd = -1;
	int d = -1, d1 = -1, b = -1, cfd = -1, r = -1;
	int rc = EXIT_FAILURE;
	int i;

	(void) memset(&bo, 0, sizeof (bo));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	d = open_node(display_path);
	b = open_node(display_path);
	cfd = open_node(display_path);
	d1 = open_node(display1_path);
	r = open_node(render_path);
	if (d < 0 || b < 0 || cfd < 0 || d1 < 0 || r < 0)
		goto out;
	if (accounting(d, &base) != 0)
		goto out;

	/* Wrong-node rejection. */
	if (expect_errno(gdi_display_lease_create(r, 0, &lease), ENOTTY,
	    "render lease create") != 0 ||
	    expect_errno(gdi_display_owner_acquire(r, 0, &owner), ENOTTY,
	    "render owner acquire") != 0)
		goto out;

	/* Lease creation requires display ownership. */
	if (expect_errno(gdi_display_lease_create(d, 0, &lease), EACCES,
	    "non-owner lease create") != 0)
		goto out;
	if (expect_ok(gdi_display_owner_acquire(d, 0, &owner),
	    "display acquire") != 0)
		goto out;
	if (expect_ok(gdi_display_lease_create(d, 0, &lease),
	    "lease create") != 0 ||
	    lease.gdl_state != GDI_DISPLAY_LEASE_STATE_ACTIVE ||
	    lease.gdl_generation != 1 || lease.gdl_object_id == 0)
		goto out;
	lease1 = lease.gdl_handle;
	lease1_id = lease.gdl_object_id;
	if (gdi_display_lease_query(d, lease1, &lq) != 0 ||
	    lq.gdl_object_id != lease1_id ||
	    lq.gdl_state != GDI_DISPLAY_LEASE_STATE_ACTIVE) {
		(void) fprintf(stderr, "lease query mismatch\n");
		goto out;
	}
	if (expect_errno(gdi_display_owner_release(cfd, &owner), EACCES,
	    "non-owner release") != 0)
		goto out;

	/* Export/import validation, including restricted handle rights. */
	if (expect_ok(gdi_display_lease_export(d, lease1,
	    GDI_EXPORT_RIGHT_LEASE | GDI_EXPORT_RIGHT_IMPORT, &oid, &lfd),
	    "restricted lease export") != 0 ||
	    expect_errno(gdi_display_lease_import(b, GDI_EXPORT_LEASE_RIGHTS,
	    lfd, &oid, &rights, &handle), EACCES,
	    "overbroad lease import") != 0 ||
	    expect_ok(gdi_display_lease_import(b,
	    GDI_EXPORT_RIGHT_LEASE | GDI_EXPORT_RIGHT_IMPORT, lfd, &oid,
	    &rights, &lease1_ro), "restricted lease import") != 0 ||
	    expect_errno(gdi_display_lease_export(b, lease1_ro,
	    GDI_EXPORT_LEASE_RIGHTS, &oid, &tmpfd), EACCES,
	    "lease re-export without export right") != 0 ||
	    expect_ok(gdi_display_lease_destroy(b, lease1_ro),
	    "destroy restricted lease handle") != 0)
		goto out;
	lease1_ro = 0;
	(void) close(lfd);
	lfd = -1;
	if (expect_ok(gdi_display_lease_export(d, lease1,
	    GDI_EXPORT_LEASE_RIGHTS, &oid, &lfd), "lease export") != 0 ||
	    oid != lease1_id)
		goto out;
	if (expect_errno(gdi_display_lease_import(r, GDI_EXPORT_LEASE_RIGHTS,
	    lfd, &oid, &rights, &handle), ENOTTY, "render lease import")
	    != 0)
		goto out;
	if (expect_errno(gdi_display_lease_import(d1,
	    GDI_EXPORT_LEASE_RIGHTS, lfd, &oid, &rights, &handle), EINVAL,
	    "cross-provider lease import") != 0)
		goto out;
	if (expect_ok(gdi_display_lease_import(b, GDI_EXPORT_LEASE_RIGHTS,
	    lfd, &oid, &rights, &lease1_b), "lessee lease import") != 0 ||
	    oid != lease1_id)
		goto out;
	if (expect_ok(gdi_display_lease_import(cfd, GDI_EXPORT_LEASE_RIGHTS,
	    lfd, &oid, &rights, &lease1_c), "observer lease import") != 0)
		goto out;
	(void) close(lfd);
	lfd = -1;
	if (expect_errno(gdi_display_lease_revoke(cfd, lease1_c, &lq),
	    EACCES, "unprivileged lease revoke") != 0)
		goto out;

	/* Lease-mediated ownership handoff. */
	if (expect_errno(gdi_display_owner_acquire_lease(b, 0, lease1_b,
	    &owner), EINVAL, "lease flag without flag") != 0)
		goto out;
	if (expect_errno(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, 0, &owner), EINVAL,
	    "lease flag without handle") != 0)
		goto out;
	if (expect_errno(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE |
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, lease1_b, &owner), EINVAL,
	    "lease and revoke flags") != 0)
		goto out;
	if (expect_errno(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, 0x7ffffffeU, &owner), EBADF,
	    "bogus lease handle") != 0)
		goto out;
	if (expect_ok(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease1_b, &owner),
	    "lease acquire") != 0 || owner.gdo_caller_owner != 1 ||
	    owner.gdo_lease_object_id != lease1_id)
		goto out;
	if (gdi_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_caller_owner != 0 || owner.gdo_present != 1 ||
	    owner.gdo_lease_object_id != lease1_id) {
		(void) fprintf(stderr, "handoff owner query mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_bo_create(b, (uint64_t)page_size * 4,
	    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &bo), "lease BO") != 0)
		goto out;
	set_plane(&c, bo.gbc_handle);
	if (expect_errno(gdi_display_commit(d, &c), EACCES,
	    "old owner commit") != 0)
		goto out;
	set_plane(&c, bo.gbc_handle);
	if (expect_ok(gdi_display_commit(b, &c), "lease owner commit") != 0)
		goto out;
	commit1 = c.gdc_handle;
	cfence1 = c.gdc_completion_fence_handle;
	rfence1 = c.gdc_release_fence_handle;
	if (wait_commit(b, cfence1, 0, "lease commit wait") != 0 ||
	    gdi_display_owner_query(b, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "lease scanout setup failed\n");
		goto out;
	}
	set_plane(&c, bo.gbc_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_STUCK;
	if (expect_ok(gdi_display_commit(b, &c), "stuck lease commit") != 0 ||
	    c.gdc_state != GDI_DISPLAY_STATE_ACTIVE) {
		(void) fprintf(stderr, "stuck lease commit not active\n");
		goto out;
	}
	stuck = c.gdc_handle;
	sfence = c.gdc_completion_fence_handle;
	srfence = c.gdc_release_fence_handle;
	if (drain_events(d) != 0)
		goto out;

	/* Revocation by creator terminalizes commits and releases scanout. */
	if (expect_ok(gdi_display_lease_revoke(d, lease1, &lq),
	    "lease revoke") != 0 ||
	    lq.gdl_state != GDI_DISPLAY_LEASE_STATE_REVOKED ||
	    lq.gdl_generation <= lease.gdl_generation)
		goto out;
	if (gdi_display_commit_query(b, stuck, &cq) != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_ERROR ||
	    wait_commit(b, sfence, 1, "stuck commit revoke fence") != 0 ||
	    gdi_display_owner_query(b, &owner) != 0 ||
	    owner.gdo_caller_owner != 0 || owner.gdo_present != 0 ||
	    owner.gdo_active_scanouts != 0 ||
	    gdi_sync_query(b, rfence1, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "lease revocation state mismatch\n");
		goto out;
	}
	if (expect_errno(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease1_b, &owner), EACCES,
	    "revoked lease acquire") != 0)
		goto out;
	(void) gdi_display_commit_destroy(b, stuck);
	(void) gdi_sync_destroy(b, sfence);
	(void) gdi_sync_destroy(b, srfence);
	(void) gdi_display_commit_destroy(b, commit1);
	(void) gdi_sync_destroy(b, cfence1);
	(void) gdi_sync_destroy(b, rfence1);
	stuck = sfence = srfence = 0;
	commit1 = cfence1 = rfence1 = 0;
	(void) gdi_display_lease_destroy(d, lease1);
	(void) gdi_display_lease_destroy(b, lease1_b);
	(void) gdi_display_lease_destroy(cfd, lease1_c);
	lease1 = lease1_b = lease1_c = 0;
	if (expect_ok(gdi_display_owner_acquire(d, 0, &owner),
	    "creator reacquire") != 0)
		goto out;

	/* Revocation while the lessee is not owner invalidates future use. */
	if (expect_ok(gdi_display_lease_create(d, 0, &lease),
	    "lease2 create") != 0)
		goto out;
	lease2 = lease.gdl_handle;
	(void) gdi_display_lease_export(d, lease2, GDI_EXPORT_LEASE_RIGHTS,
	    &oid, &lfd);
	(void) gdi_display_lease_import(b, GDI_EXPORT_LEASE_RIGHTS, lfd,
	    &oid, &rights, &lease2_b);
	(void) close(lfd);
	lfd = -1;
	if (expect_ok(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease2_b, &owner),
	    "lease2 acquire") != 0 ||
	    expect_ok(gdi_display_owner_release(b, &owner),
	    "lease2 release") != 0 ||
	    expect_ok(gdi_display_owner_acquire(d, 0, &owner),
	    "lease2 creator acquire") != 0 ||
	    expect_ok(gdi_display_lease_revoke(d, lease2, &lq),
	    "lease2 revoke") != 0 ||
	    lq.gdl_state != GDI_DISPLAY_LEASE_STATE_REVOKED ||
	    expect_errno(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease2_b, &owner), EACCES,
	    "lease2 revoked acquire") != 0)
		goto out;
	(void) gdi_display_lease_destroy(d, lease2);
	(void) gdi_display_lease_destroy(b, lease2_b);
	lease2 = lease2_b = 0;

	/* Creator death revokes leases and releases lessee ownership. */
	if (expect_ok(gdi_display_lease_create(d, 0, &lease),
	    "lease3 create") != 0)
		goto out;
	lease3 = lease.gdl_handle;
	(void) gdi_display_lease_export(d, lease3, GDI_EXPORT_LEASE_RIGHTS,
	    &oid, &lfd);
	(void) gdi_display_lease_import(b, GDI_EXPORT_LEASE_RIGHTS, lfd,
	    &oid, &rights, &lease3_b);
	(void) close(lfd);
	lfd = -1;
	if (expect_ok(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease3_b, &owner),
	    "lease3 acquire") != 0)
		goto out;
	set_plane(&c, bo.gbc_handle);
	if (expect_ok(gdi_display_commit(b, &c), "lease3 commit") != 0)
		goto out;
	commit3 = c.gdc_handle;
	cfence3 = c.gdc_completion_fence_handle;
	rfence3 = c.gdc_release_fence_handle;
	if (wait_commit(b, cfence3, 0, "lease3 commit wait") != 0)
		goto out;
	(void) close(d);
	d = -1;
	if (gdi_display_owner_query(b, &owner) != 0 ||
	    owner.gdo_present != 0 || owner.gdo_caller_owner != 0 ||
	    owner.gdo_active_scanouts != 0 ||
	    gdi_display_lease_query(b, lease3_b, &lq) != 0 ||
	    lq.gdl_state != GDI_DISPLAY_LEASE_STATE_REVOKED ||
	    gdi_sync_query(b, rfence3, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "creator death did not revoke lease\n");
		goto out;
	}
	if (expect_errno(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease3_b, &owner), EACCES,
	    "dead creator lease acquire") != 0)
		goto out;
	(void) gdi_display_commit_destroy(b, commit3);
	(void) gdi_sync_destroy(b, cfence3);
	(void) gdi_sync_destroy(b, rfence3);
	(void) gdi_display_lease_destroy(b, lease3_b);
	commit3 = cfence3 = rfence3 = 0;
	lease3 = lease3_b = 0;
	d = open_node(display_path);
	if (d < 0 ||
	    expect_ok(gdi_display_owner_acquire(d, 0, &owner),
	    "post-death acquire") != 0)
		goto out;

	/* Lessee close while owner via lease releases ownership only. */
	if (expect_ok(gdi_display_lease_create(d, 0, &lease),
	    "lease4 create") != 0)
		goto out;
	lease4 = lease.gdl_handle;
	(void) gdi_display_lease_export(d, lease4, GDI_EXPORT_LEASE_RIGHTS,
	    &oid, &lfd);
	(void) gdi_display_lease_import(b, GDI_EXPORT_LEASE_RIGHTS, lfd,
	    &oid, &rights, &lease4_b);
	(void) close(lfd);
	lfd = -1;
	if (expect_ok(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease4_b, &owner),
	    "lease4 acquire") != 0)
		goto out;
	bo.gbc_handle = 0;
	(void) close(b);
	b = -1;
	if (gdi_display_owner_query(d, &owner) != 0 ||
	    owner.gdo_present != 0 ||
	    gdi_display_lease_query(d, lease4, &lq) != 0 ||
	    lq.gdl_state != GDI_DISPLAY_LEASE_STATE_ACTIVE) {
		(void) fprintf(stderr, "lessee close damaged lease\n");
		goto out;
	}
	if (expect_ok(gdi_display_lease_revoke(d, lease4, &lq),
	    "lease4 revoke") != 0 ||
	    lq.gdl_state != GDI_DISPLAY_LEASE_STATE_REVOKED)
		goto out;
	(void) gdi_display_lease_destroy(d, lease4);
	lease4 = lease4_b = 0;
	b = open_node(display_path);
	if (b < 0 ||
	    expect_ok(gdi_bo_create(b, (uint64_t)page_size * 4,
	    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &bo),
	    "withdrawal BO") != 0)
		goto out;

	/* Provider withdrawal revokes leases and releases scanout. */
	if (expect_ok(gdi_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner),
	    "pre-withdraw acquire") != 0 ||
	    expect_ok(gdi_display_lease_create(d, 0, &lease),
	    "lease5 create") != 0)
		goto out;
	lease5 = lease.gdl_handle;
	(void) gdi_display_lease_export(d, lease5, GDI_EXPORT_LEASE_RIGHTS,
	    &oid, &lfd);
	(void) gdi_display_lease_import(b, GDI_EXPORT_LEASE_RIGHTS, lfd,
	    &oid, &rights, &lease5_b);
	(void) close(lfd);
	lfd = -1;
	if (expect_ok(gdi_display_owner_acquire_lease(b,
	    GDI_DISPLAY_OWNER_FLAG_LEASE, lease5_b, &owner),
	    "lease5 acquire") != 0)
		goto out;
	set_plane(&c, bo.gbc_handle);
	if (expect_ok(gdi_display_commit(b, &c), "lease5 commit") != 0)
		goto out;
	commit5 = c.gdc_handle;
	cfence5 = c.gdc_completion_fence_handle;
	rfence5 = c.gdc_release_fence_handle;
	if (wait_commit(b, cfence5, 0, "lease5 commit wait") != 0)
		goto out;
	if (unload_vgfx() != 0) {
		(void) fprintf(stderr, "vgfx unload failed\n");
		goto out;
	}
	if (gdi_display_lease_query(b, lease5_b, &lq) != 0 ||
	    lq.gdl_state != GDI_DISPLAY_LEASE_STATE_REVOKED ||
	    gdi_display_owner_query(b, &owner) != 0 ||
	    owner.gdo_present != 0 || owner.gdo_active_scanouts != 0 ||
	    gdi_display_commit_query(b, commit5, &cq) != 0 ||
	    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED ||
	    gdi_sync_query(b, rfence5, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "withdrawal lease state mismatch\n");
		goto out;
	}
	if (expect_errno(gdi_display_lease_create(d, 0, &lease), ENXIO,
	    "withdrawn lease create") != 0)
		goto out;
	(void) gdi_display_commit_destroy(b, commit5);
	(void) gdi_sync_destroy(b, cfence5);
	(void) gdi_sync_destroy(b, rfence5);
	(void) gdi_display_lease_destroy(d, lease5);
	(void) gdi_display_lease_destroy(b, lease5_b);
	commit5 = cfence5 = rfence5 = 0;
	lease5 = lease5_b = 0;
	bo.gbc_handle = 0;
	(void) close(d);
	(void) close(b);
	d = b = -1;
	if (reload_vgfx() != 0) {
		(void) fprintf(stderr, "vgfx reload failed\n");
		goto out;
	}
	d = open_node(display_path);
	b = open_node(display_path);
	if (d < 0 || b < 0 ||
	    expect_ok(gdi_display_owner_acquire(d, 0, &owner),
	    "reloaded acquire") != 0)
		goto out;

	/* Per-client lease admission limit. */
	{
		uint32_t leases[GDI_DISPLAY_LEASE_MAX_PER_CLIENT];

		for (i = 0; i < (int)GDI_DISPLAY_LEASE_MAX_PER_CLIENT;
		    i++) {
			if (gdi_display_lease_create(d, 0, &lease) != 0) {
				(void) fprintf(stderr,
				    "lease limit create %d failed: %s\n", i,
				    strerror(errno));
				goto out;
			}
			leases[i] = lease.gdl_handle;
		}
		if (expect_errno(gdi_display_lease_create(d, 0, &lease),
		    ENOSPC, "lease limit") != 0)
			goto out;
		for (i = 0; i < (int)GDI_DISPLAY_LEASE_MAX_PER_CLIENT;
		    i++)
			(void) gdi_display_lease_destroy(d, leases[i]);
	}

	/* Cleanup and global accounting baseline. */
	if (lfd >= 0) {
		(void) close(lfd);
		lfd = -1;
	}
	(void) close(d);
	(void) close(b);
	(void) close(cfd);
	(void) close(d1);
	(void) close(r);
	d = b = cfd = d1 = r = -1;
	(void) usleep(200 * 1000);
	d = open_node(display_path);
	if (d < 0 || accounting(d, &now) != 0 || now != base) {
		(void) fprintf(stderr,
		    "Gate H leases leaked storage: global %llu/%llu\n",
		    (unsigned long long)now, (unsigned long long)base);
		goto out;
	}
	(void) printf("gate-e-leases: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (lfd >= 0)
		(void) close(lfd);
	if (d >= 0)
		(void) close(d);
	if (d1 >= 0)
		(void) close(d1);
	if (b >= 0)
		(void) close(b);
	if (cfd >= 0)
		(void) close(cfd);
	if (r >= 0)
		(void) close(r);
	return (rc);
}
