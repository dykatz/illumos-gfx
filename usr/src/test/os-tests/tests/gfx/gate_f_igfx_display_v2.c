/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx full display contract v2 query and primary-plane commit path.
 * Validates the capability-driven topology/modes v2 query and a v2 commit
 * using dynamic connector/DDI selection instead of the legacy selected
 * connector path.  Requires igfx attached with bringup_display=1.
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

#define	IGFX_V2_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	IGFX_V2_BO_BYTES	(10ULL * 1024ULL * 1024ULL)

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

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static void
init_commit(gdi_ioc_display_commit_v2_t *c)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc2_size = sizeof (*c);
	c->gdc2_version = GDI_DISPLAY_V2_VERSION;
	c->gdc2_head_count = 1;
	c->gdc2_plane_count = 1;
}

static void
set_primary(gdi_ioc_display_commit_v2_t *c, uint32_t id, uint32_t mode_id,
    uint32_t bo, const gdi_display_mode_v2_desc_t *m)
{
	gdi_display_head_v2_state_t *h = &c->gdc2_heads[0];
	gdi_display_plane_v2_state_t *p = &c->gdc2_planes[0];

	h->gdhs2_head_id = id;
	h->gdhs2_connector_id = id;
	h->gdhs2_mode_id = mode_id;
	h->gdhs2_bpc = 8;
	h->gdhs2_color_space = GDI_COLOR_SPACE_RGB;
	h->gdhs2_colorimetry = GDI_COLORIMETRY_BT709;
	p->gdps2_plane_id = id;
	p->gdps2_head_id = id;
	p->gdps2_format = GDI_FORMAT_XRGB8888;
	p->gdps2_flags = GDI_DISPLAY_PLANE_FLAG_PRIMARY;
	p->gdps2_bo_handle = bo;
	p->gdps2_mode_id = mode_id;
	p->gdps2_src_width = m->gdmd2_width;
	p->gdps2_src_height = m->gdmd2_height;
	p->gdps2_dst_width = m->gdmd2_width;
	p->gdps2_dst_height = m->gdmd2_height;
	p->gdps2_stride = mode_stride(m->gdmd2_width);
	p->gdps2_bpc = 8;
	p->gdps2_color_space = GDI_COLOR_SPACE_RGB;
	p->gdps2_colorimetry = GDI_COLORIMETRY_BT709;
}

static int
query_fence(int fd, uint32_t fence, uint32_t expect, const char *what)
{
	gdi_ioc_sync_query_t sq;

	(void) memset(&sq, 0, sizeof (sq));
	if (expect_ok(gdi_sync_query(fd, fence, &sq), what) != 0)
		return (-1);
	if (sq.gsq_status != expect) {
		(void) fprintf(stderr, "%s: status %u expected %u\n", what,
		    sq.gsq_status, expect);
		return (-1);
	}
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	gdi_ioc_display_topology_v2_t topo;
	gdi_ioc_display_modes_v2_t modes;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_v2_t c;
	gdi_ioc_display_commit_query_v2_t q;
	gdi_ioc_bo_create_t bo;
	gdi_display_mode_v2_desc_t selected;
	uint32_t connector = 0;
	uint32_t commit = 0, cfence = 0, rfence = 0;
	uint32_t i;
	int have_connected = 0;
	int d = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&selected, 0, sizeof (selected));

	d = open(display_path, O_RDWR);
	if (d < 0) {
		(void) fprintf(stderr, "open %s: %s\n", display_path,
		    strerror(errno));
		goto out;
	}
	if (expect_ok(gdi_display_topology_v2(d, &topo),
	    "igfx topology v2") != 0)
		goto out;
	if (topo.gdt2_connector_count == 0 ||
	    topo.gdt2_connector_count != topo.gdt2_head_count ||
	    topo.gdt2_connector_count != topo.gdt2_plane_count ||
	    topo.gdt2_encoder_count != topo.gdt2_connector_count ||
	    (topo.gdt2_flags & GDI_DISPLAY_CAP_HOTPLUG) == 0) {
		(void) fprintf(stderr, "igfx v2 topology mismatch\n");
		goto out;
	}
	for (i = 0; i < topo.gdt2_connector_count; i++) {
		const gdi_display_connector_v2_desc_t *cd =
		    &topo.gdt2_connectors[i];
		const gdi_display_head_v2_desc_t *hd =
		    &topo.gdt2_heads[i];
		const gdi_display_plane_v2_desc_t *pd =
		    &topo.gdt2_planes[i];

		if (cd->gdcd2_id != i || hd->gdhd2_id != i ||
		    hd->gdhd2_connector_id != i ||
		    pd->gdpd2_id != i || pd->gdpd2_format_count == 0) {
			(void) fprintf(stderr,
			    "igfx v2 descriptor mismatch %u\n", i);
			goto out;
		}
		if (cd->gdcd2_status == GDI_DISPLAY_CONNECTOR_CONNECTED &&
		    cd->gdcd2_type == GDI_DISPLAY_CONNECTOR_HDMI) {
			(void) memset(&modes, 0, sizeof (modes));
			if (expect_ok(gdi_display_modes_v2(d, i, 0, 2,
			    &modes), "igfx modes v2") != 0 ||
			    modes.gdm2_total_count == 0) {
				(void) fprintf(stderr,
				    "connected connector %u has no v2 modes\n",
				    i);
				goto out;
			}
			if (!have_connected) {
				connector = i;
				selected = modes.gdm2_modes[0];
				have_connected = 1;
			}
		}
	}
	if (!have_connected) {
		(void) fprintf(stderr, "no connected HDMI connector\n");
		goto out;
	}
	if (expect_ok(gdi_display_owner_acquire(d,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "igfx owner") != 0 ||
	    expect_ok(gdi_bo_create(d, IGFX_V2_BO_BYTES, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "igfx BO") != 0)
		goto out;

	init_commit(&c);
	set_primary(&c, connector, selected.gdmd2_id, bo.gbc_handle,
	    &selected);
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit_v2(d, &c),
	    "igfx v2 validate") != 0)
		goto out;
	init_commit(&c);
	set_primary(&c, connector, selected.gdmd2_id + 1000, bo.gbc_handle,
	    &selected);
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), ENOSPC,
	    "igfx v2 invalid mode") != 0)
		goto out;
	init_commit(&c);
	set_primary(&c, connector, selected.gdmd2_id, bo.gbc_handle,
	    &selected);
	c.gdc2_planes[0].gdps2_format = GDI_FORMAT_XRGB16161616;
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), ENOTSUP,
	    "igfx v2 unsupported format") != 0)
		goto out;
	init_commit(&c);
	set_primary(&c, connector, selected.gdmd2_id, bo.gbc_handle,
	    &selected);
	c.gdc2_planes[0].gdps2_src_width = selected.gdmd2_width - 1;
	c.gdc2_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_errno(gdi_display_commit_v2(d, &c), ENOSPC,
	    "igfx v2 scaling/mode mismatch") != 0)
		goto out;

	init_commit(&c);
	set_primary(&c, connector, selected.gdmd2_id, bo.gbc_handle,
	    &selected);
	if (expect_ok(gdi_display_commit_v2(d, &c), "igfx v2 commit") != 0)
		goto out;
	commit = c.gdc2_handle;
	cfence = c.gdc2_completion_fence_handle;
	rfence = c.gdc2_release_fence_handle;
	if (expect_ok(gdi_sync_wait_one(d, cfence, 0, IGFX_V2_TIMEOUT_NS),
	    "igfx v2 completion") != 0 ||
	    expect_ok(gdi_display_commit_query_v2(d, commit, &q),
	    "igfx v2 query") != 0 ||
	    q.gdcq2_state != GDI_DISPLAY_STATE_COMPLETED ||
	    q.gdcq2_plane_count != 1 || q.gdcq2_head_count != 1 ||
	    expect_ok(gdi_display_owner_query(d, &owner),
	    "igfx v2 owner") != 0 || owner.gdo_active_scanouts != 1 ||
	    query_fence(d, rfence, GDI_SYNC_STATUS_UNSIGNALED,
	    "igfx v2 release") != 0 ||
	    expect_ok(gdi_display_disable(d), "igfx v2 disable") != 0 ||
	    query_fence(d, rfence, GDI_SYNC_STATUS_SIGNALED,
	    "igfx v2 disabled release") != 0)
		goto out;

	(void) printf("gate-f-igfx-display-v2: ok connectors=%u modes=%u "
	    "commit=%ux%u\n", topo.gdt2_connector_count,
	    modes.gdm2_total_count, selected.gdmd2_width,
	    selected.gdmd2_height);
	rc = EXIT_SUCCESS;

out:
	if (d >= 0) {
		(void) gdi_display_disable(d);
		if (owner.gdo_caller_owner)
			(void) gdi_display_owner_release(d, &owner);
	}
	if (commit != 0)
		(void) gdi_display_commit_destroy(d, commit);
	if (cfence != 0)
		(void) gdi_sync_destroy(d, cfence);
	if (rfence != 0)
		(void) gdi_sync_destroy(d, rfence);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(d, bo.gbc_handle);
	if (d >= 0)
		(void) close(d);
	return (rc);
}
