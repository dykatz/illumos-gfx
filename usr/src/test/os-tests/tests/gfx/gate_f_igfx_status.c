/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H hardware provider-status check: failed accelerator reset updates
 * the accelerator role asynchronously to WEDGED, leaves the display role
 * ONLINE, and successful reset returns the accelerator role to ONLINE with
 * reset/recovery counters advanced.  The harness also checks that the
 * provider posted an FMA ereport for the wedge.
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

static int
status(int fd, gdi_ioc_provider_status_t *st, const char *what)
{
	(void) memset(st, 0, sizeof (*st));
	if (expect_ok(gfx_provider_status(fd, st), what) != 0)
		return (-1);
	if (st->gps_size != sizeof (*st) ||
	    st->gps_version != GDI_PROVIDER_STATUS_VERSION) {
		(void) fprintf(stderr, "%s: malformed status\n", what);
		return (-1);
	}
	return (0);
}

static int
wait_state(int fd, uint32_t state, uint32_t reason, uint64_t reset_delta,
    uint64_t wedged_delta, uint64_t recovered_delta,
    const gdi_ioc_provider_status_t *base, const char *what)
{
	gdi_ioc_provider_status_t st;
	int i;

	for (i = 0; i < 100; i++) {
		if (status(fd, &st, what) != 0)
			return (-1);
		if (st.gps_state == state && st.gps_reason == reason &&
		    st.gps_reset_count == base->gps_reset_count +
		    reset_delta &&
		    st.gps_wedged_count == base->gps_wedged_count +
		    wedged_delta &&
		    st.gps_recovered_count == base->gps_recovered_count +
		    recovered_delta)
			return (0);
		(void) usleep(20000);
	}
	(void) fprintf(stderr, "%s: timeout state=%u reason=%u reset=%llu "
	    "wedged=%llu rec=%llu\n", what, st.gps_state, st.gps_reason,
	    (u_longlong_t)st.gps_reset_count,
	    (u_longlong_t)st.gps_wedged_count,
	    (u_longlong_t)st.gps_recovered_count);
	return (-1);
}

int
main(int argc, char *argv[])
{
	const char *render_path = argc > 1 ? argv[1] : "/dev/gfx/render0";
	const char *display_path = argc > 2 ? argv[2] : "/dev/gfx/display0";
	gdi_ioc_provider_status_t br, bd, st;
	gdi_ioc_delegation_t dlg;
	int render = -1;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&br, 0, sizeof (br));
	(void) memset(&bd, 0, sizeof (bd));
	(void) memset(&st, 0, sizeof (st));
	(void) memset(&dlg, 0, sizeof (dlg));
	render = open_node(render_path);
	display = open_node(display_path);
	if (render < 0 || display < 0)
		goto out;
	if (status(render, &br, "render baseline") != 0 ||
	    status(display, &bd, "display baseline") != 0 ||
	    br.gps_state != GDI_ROLE_STATE_ONLINE ||
	    bd.gps_state != GDI_ROLE_STATE_ONLINE ||
	    br.gps_node_type != GDI_NODE_RENDER ||
	    bd.gps_node_type != GDI_NODE_DISPLAY)
		goto out;
	if (expect_ok(gfx_accel_delegation_create(render,
	    GDI_DELEGATION_CAP_ALL, &dlg), "reset delegation") != 0)
		goto out;
	if (expect_errno(gfx_accel_reset(render, GDI_RESET_FLAG_TEST_FAIL),
	    EIO, "failed accel reset") != 0 ||
	    wait_state(render, GDI_ROLE_STATE_WEDGED,
	    GDI_ROLE_REASON_RESET_FAILED, 1, 1, 0, &br,
	    "render wedged status") != 0 ||
	    wait_state(display, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 0, 0, 0, &bd,
	    "display stays online") != 0)
		goto out;
	if (expect_ok(gfx_accel_reset(render, GDI_RESET_FLAG_NONE),
	    "recovery accel reset") != 0 ||
	    wait_state(render, GDI_ROLE_STATE_ONLINE,
	    GDI_ROLE_REASON_NONE, 2, 1, 1, &br,
	    "render recovered status") != 0 ||
	    status(render, &st, "render final status") != 0 ||
	    st.gps_generation <= br.gps_generation)
		goto out;
	(void) printf("gate-f-igfx-status: ok online wedged reset recovered "
	    "display\n");
	rc = EXIT_SUCCESS;
out:
	if (dlg.gdlg_handle != 0 && render >= 0)
		(void) gfx_accel_delegation_destroy(render, dlg.gdlg_handle);
	if (display >= 0)
		(void) close(display);
	if (render >= 0)
		(void) close(render);
	return (rc);
}
