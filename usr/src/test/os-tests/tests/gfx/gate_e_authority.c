/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate E authority hardening: render-node delegation is separate from display
 * leases, grants explicit privileged capabilities (reset and high-priority
 * queues), supports export/import within one accelerator provider, rejects
 * wrong-node and cross-provider use, and loses delegated capabilities on
 * revocation, creator death and provider withdrawal while base render access
 * remains.  Cross-zone FD transfer rejection is implemented in core; this
 * test runs in the global zone.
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
priority_queue(int fd, uint32_t priority)
{
	gdi_ioc_queue_create_t qc;
	int rv;
	int saved;

	rv = gfx_queue_create(fd, 0, priority, 2, &qc);
	saved = errno;
	if (rv == 0)
		(void) gfx_queue_destroy(fd, qc.gqc_handle);
	errno = saved;
	return (rv);
}

static int
base_job(int fd, uint64_t token)
{
	gdi_ioc_job_submit_t js;

	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(10);
	js.gjs_token = token;
	if (gfx_job_submit(fd, &js) != 0)
		return (-1);
	if (gfx_sync_wait_one(fd, js.gjs_fence_handle, 0, ms(2000)) != 0) {
		(void) gfx_job_destroy(fd, js.gjs_job_handle);
		(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
		return (-1);
	}
	(void) gfx_job_destroy(fd, js.gjs_job_handle);
	(void) gfx_sync_destroy(fd, js.gjs_fence_handle);
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	const char *render1_path = argc > 3 ? argv[3] : "/dev/gfx/render1";
	gdi_ioc_delegation_t d1, d2, dq;
	uint32_t hp = 0, reset_del = 0, hp_b = 0, reset_b = 0;
	uint32_t rc_del = 0, rw_del = 0, rw_b = 0;
	uint32_t oid, rights, handle;
	int lfd = -1;
	int display = -1, render = -1, rb = -1, r1 = -1;
	int rc = -1;
	int i;

	(void) memset(&d1, 0, sizeof (d1));
	display = open_node(display_path);
	render = open_node(render_path);
	rb = open_node(render_path);
	r1 = open_node(render1_path);
	if (display < 0 || render < 0 || rb < 0 || r1 < 0)
		goto out;

	/* Wrong-node rejection. */
	if (expect_errno(gfx_accel_delegation_create(display,
	    GDI_DELEGATION_CAP_ALL, &d1), ENOTTY,
	    "display delegation create") != 0 ||
	    expect_errno(gfx_accel_delegation_query(display, 1, &dq),
	    ENOTTY, "display delegation query") != 0 ||
	    expect_errno(gfx_accel_delegation_revoke(display, 1, &dq),
	    ENOTTY, "display delegation revoke") != 0 ||
	    expect_errno(gfx_accel_delegation_destroy(display, 1),
	    ENOTTY, "display delegation destroy") != 0)
		goto out;

	/* Validation and capability enforcement. */
	if (expect_errno(gfx_accel_delegation_create(render, 0, &d1), EINVAL,
	    "zero caps") != 0 ||
	    expect_errno(gfx_accel_delegation_create(render,
	    0x80000000U, &d1), EINVAL, "unknown caps") != 0)
		goto out;
	if (expect_errno(priority_queue(rb, 1), EACCES,
	    "priority without delegation") != 0 ||
	    expect_ok(priority_queue(rb, 0), "base priority") != 0)
		goto out;
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_HIGH_PRIORITY, &d1),
	    "create high priority delegation") != 0 ||
	    d1.gdlg_state != GDI_DELEGATION_STATE_ACTIVE ||
	    d1.gdlg_generation != 1 || d1.gdlg_object_id == 0)
		goto out;
	hp = d1.gdlg_handle;
	if (gfx_accel_delegation_query(render, hp, &dq) != 0 ||
	    dq.gdlg_object_id != d1.gdlg_object_id ||
	    dq.gdlg_caps != GDI_DELEGATION_CAP_HIGH_PRIORITY ||
	    dq.gdlg_state != GDI_DELEGATION_STATE_ACTIVE) {
		(void) fprintf(stderr, "delegation query mismatch\n");
		goto out;
	}
	if (expect_ok(priority_queue(render, 1), "creator priority") != 0)
		goto out;

	/* Export/import separation. */
	if (expect_ok(gfx_accel_delegation_export(render, hp,
	    GDI_EXPORT_DELEGATION_RIGHTS, &oid, &lfd), "delegation export")
	    != 0 || oid != d1.gdlg_object_id)
		goto out;
	if (expect_errno(gfx_accel_delegation_import(display,
	    GDI_EXPORT_DELEGATION_RIGHTS, lfd, &oid, &rights, &handle),
	    ENOTTY, "display delegation import") != 0 ||
	    expect_errno(gfx_accel_delegation_import(r1,
	    GDI_EXPORT_DELEGATION_RIGHTS, lfd, &oid, &rights, &handle),
	    EINVAL, "cross-provider delegation import") != 0 ||
	    expect_ok(gfx_accel_delegation_import(rb,
	    GDI_EXPORT_DELEGATION_RIGHTS, lfd, &oid, &rights, &hp_b),
	    "delegation import") != 0)
		goto out;
	(void) close(lfd);
	lfd = -1;
	if (expect_ok(priority_queue(rb, 1), "imported priority") != 0)
		goto out;
	if (expect_errno(gfx_accel_reset(rb, GDI_RESET_FLAG_NONE), EACCES,
	    "reset without delegation") != 0)
		goto out;

	/* Reset requires a separate RESET capability. */
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_RESET, &d2), "reset delegation") != 0)
		goto out;
	reset_del = d2.gdlg_handle;
	if (expect_ok(gfx_accel_delegation_export(render, reset_del,
	    GDI_EXPORT_DELEGATION_RIGHTS, &oid, &lfd), "reset export") != 0 ||
	    expect_ok(gfx_accel_delegation_import(rb,
	    GDI_EXPORT_DELEGATION_RIGHTS, lfd, &oid, &rights, &reset_b),
	    "reset import") != 0)
		goto out;
	(void) close(lfd);
	lfd = -1;
	if (expect_errno(gfx_accel_reset(rb, GDI_RESET_FLAG_TEST_FAIL), EIO,
	    "delegated failed reset") != 0 ||
	    expect_ok(gfx_accel_reset(rb, GDI_RESET_FLAG_NONE),
	    "delegated reset") != 0)
		goto out;

	/* Revocation removes capabilities but keeps base render access. */
	if (expect_errno(gfx_accel_delegation_revoke(rb, hp_b, &dq), EACCES,
	    "non-creator revoke") != 0 ||
	    expect_ok(gfx_accel_delegation_revoke(render, hp, &dq),
	    "revoke high priority delegation") != 0 ||
	    dq.gdlg_state != GDI_DELEGATION_STATE_REVOKED ||
	    dq.gdlg_generation <= 1)
		goto out;
	if (gfx_accel_delegation_query(rb, hp_b, &dq) != 0 ||
	    dq.gdlg_state != GDI_DELEGATION_STATE_REVOKED) {
		(void) fprintf(stderr, "imported delegation not revoked\n");
		goto out;
	}
	if (expect_errno(priority_queue(rb, 1), EACCES,
	    "revoked priority") != 0 ||
	    expect_ok(priority_queue(rb, 0), "base priority after revoke")
	    != 0 ||
	    expect_ok(gfx_accel_reset(rb, GDI_RESET_FLAG_NONE),
	    "separate reset delegation survives") != 0 ||
	    expect_ok(base_job(rb, 1), "base job after revoke") != 0)
		goto out;
	if (expect_ok(gfx_accel_delegation_revoke(render, reset_del, &dq),
	    "revoke reset delegation") != 0 ||
	    expect_errno(gfx_accel_reset(rb, GDI_RESET_FLAG_NONE), EACCES,
	    "revoked reset") != 0)
		goto out;
	(void) gfx_accel_delegation_destroy(render, hp);
	(void) gfx_accel_delegation_destroy(rb, hp_b);
	(void) gfx_accel_delegation_destroy(render, reset_del);
	(void) gfx_accel_delegation_destroy(rb, reset_b);
	hp = hp_b = reset_del = reset_b = 0;

	/* Creator close revokes delegation; base render access remains. */
	{
		int creator = open_node(render_path);

		if (creator < 0 ||
		    expect_ok(gfx_accel_delegation_create(creator,
		    GDI_DELEGATION_CAP_ALL, &d1), "creator delegation") != 0)
			goto out;
		if (expect_ok(gfx_accel_delegation_export(creator,
		    d1.gdlg_handle, GDI_EXPORT_DELEGATION_RIGHTS, &oid,
		    &lfd), "creator export") != 0 ||
		    expect_ok(gfx_accel_delegation_import(rb,
		    GDI_EXPORT_DELEGATION_RIGHTS, lfd, &oid, &rights, &rc_del),
		    "creator import") != 0)
			goto out;
		(void) close(lfd);
		lfd = -1;
		if (expect_ok(priority_queue(rb, 1),
		    "imported priority before creator close") != 0)
			goto out;
		(void) close(creator);
		if (gfx_accel_delegation_query(rb, rc_del, &dq) != 0 ||
		    dq.gdlg_state != GDI_DELEGATION_STATE_REVOKED) {
			(void) fprintf(stderr,
			    "creator close did not revoke delegation\n");
			goto out;
		}
		if (expect_errno(priority_queue(rb, 1), EACCES,
		    "priority after creator close") != 0 ||
		    expect_ok(base_job(rb, 2),
		    "base job after creator close") != 0)
			goto out;
		(void) gfx_accel_delegation_destroy(rb, rc_del);
		rc_del = 0;
	}

	/* Per-client delegation admission limit. */
	{
		int creator = open_node(render_path);
		uint32_t handles[GDI_DELEGATION_MAX_PER_CLIENT];

		if (creator < 0)
			goto out;
		for (i = 0; i < (int)GDI_DELEGATION_MAX_PER_CLIENT;
		    i++) {
			if (gfx_accel_delegation_create(creator,
			    GDI_DELEGATION_CAP_ALL, &d1) != 0) {
				(void) fprintf(stderr,
				    "delegation limit create %d: %s\n", i,
				    strerror(errno));
				goto out;
			}
			handles[i] = d1.gdlg_handle;
		}
		if (expect_errno(gfx_accel_delegation_create(creator,
		    GDI_DELEGATION_CAP_ALL, &d1), ENOSPC,
		    "delegation limit") != 0)
			goto out;
		for (i = 0; i < (int)GDI_DELEGATION_MAX_PER_CLIENT; i++)
			(void) gfx_accel_delegation_destroy(creator,
			    handles[i]);
		(void) close(creator);
	}

	/* Provider withdrawal revokes delegations; reload restores service. */
	{
		int rw = open_node(render_path);

		if (rw < 0 ||
		    expect_ok(gfx_accel_delegation_create(rw,
		    GDI_DELEGATION_CAP_ALL, &d1), "withdraw delegation") != 0)
			goto out;
		rw_del = d1.gdlg_handle;
		if (expect_ok(gfx_accel_delegation_export(rw, rw_del,
		    GDI_EXPORT_DELEGATION_RIGHTS, &oid, &lfd),
		    "withdraw export") != 0 ||
		    expect_ok(gfx_accel_delegation_import(rb,
		    GDI_EXPORT_DELEGATION_RIGHTS, lfd, &oid, &rights,
		    &rw_b), "withdraw import") != 0)
			goto out;
		(void) close(lfd);
		lfd = -1;
		if (expect_ok(priority_queue(rb, 1),
		    "priority before withdrawal") != 0)
			goto out;
		if (unload_vgfx() != 0) {
			(void) fprintf(stderr, "vgfx unload failed\n");
			(void) close(rw);
			goto out;
		}
		if (gfx_accel_delegation_query(rb, rw_b, &dq) != 0 ||
		    dq.gdlg_state != GDI_DELEGATION_STATE_REVOKED ||
		    expect_errno(gfx_accel_delegation_create(rw,
		    GDI_DELEGATION_CAP_ALL, &d1), ENXIO,
		    "withdrawn delegation create") != 0 ||
		    expect_errno(priority_queue(rb, 1), ENXIO,
		    "withdrawn priority") != 0 ||
		    expect_errno(gfx_accel_reset(rb, GDI_RESET_FLAG_NONE),
		    ENXIO, "withdrawn reset") != 0) {
			(void) fprintf(stderr,
			    "withdrawal delegation state mismatch\n");
			(void) close(rw);
			goto out;
		}
		(void) close(rw);
		(void) close(display);
		(void) close(render);
		(void) close(rb);
		(void) close(r1);
		display = render = rb = r1 = -1;
		if (reload_vgfx() != 0) {
			(void) fprintf(stderr, "vgfx reload failed\n");
			goto out;
		}
		render = open_node(render_path);
		if (render < 0 ||
		    expect_ok(gfx_accel_delegation_create(render,
		    GDI_DELEGATION_CAP_ALL, &d1),
		    "reloaded delegation") != 0 ||
		    expect_ok(priority_queue(render, 1),
		    "reloaded priority") != 0)
			goto out;
		(void) gfx_accel_delegation_destroy(render,
		    d1.gdlg_handle);
	}

	(void) printf("gate-e-authority: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (lfd >= 0)
		(void) close(lfd);
	if (display >= 0)
		(void) close(display);
	if (render >= 0)
		(void) close(render);
	if (rb >= 0)
		(void) close(rb);
	if (r1 >= 0)
		(void) close(r1);
	return (rc);
}
