/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate E split-provider contract proof: combined and separate display and
 * accelerator provider modules, both attach orders, software rendering with
 * no accelerator, headless accelerator with no display, mismatched memory
 * domains, independent withdrawal/reset/power, scanout surviving accelerator
 * withdrawal/reset, renderer storage surviving display withdrawal, and
 * commit/ownership race stress.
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
unload_provider(const char *name)
{
	char cmd[256];
	int id;

	if (find_mod_id(name, &id) != 0)
		return (0);
	if (geteuid() == 0)
		(void) snprintf(cmd, sizeof (cmd), "/usr/sbin/modunload -i %d",
		    id);
	else
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/bin/pfexec /usr/sbin/modunload -i %d", id);
	return (run_cmd(cmd));
}

static int
reload_provider(const char *name, const char *node)
{
	char cmd[768];
	const char *pfx = geteuid() == 0 ? "" : "/usr/bin/pfexec ";

	(void) snprintf(cmd, sizeof (cmd),
	    "%s/usr/sbin/modload /kernel/drv/amd64/%s && "
	    "%s/usr/sbin/devfsadm -i %s && "
	    "%s/usr/bin/mkdir -p /dev/gfx && "
	    "%s/usr/bin/ln -sf ../../devices/pseudo/gfx@0:%s "
	    "/dev/gfx/%s && "
	    "%s/usr/bin/chmod 0666 /devices/pseudo/gfx@0:%s",
	    pfx, name, pfx, name, pfx, pfx, node, node, pfx, node);
	return (run_cmd(cmd));
}

static int
accounting(int fd, const char *domain, uint64_t *global)
{
	gdi_ioc_bo_accounting_t acct;

	if (gdi_bo_accounting(fd, domain, &acct) != 0)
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

	if (gdi_bo_export(src, src_handle, GDI_EXPORT_BO_RIGHTS, &oid,
	    &fd) != 0)
		return (-1);
	if (gdi_bo_import(dst, 0, fd, &oid, &rights, dst_handle) != 0) {
		(void) close(fd);
		return (-1);
	}
	(void) close(fd);
	return (0);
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

static void
race_submitter(int fd, uint32_t bo_handle)
{
	gdi_ioc_display_commit_t c;
	uint32_t i;

	for (i = 0; i < 20; i++) {
		set_plane(&c, bo_handle);
		c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED;
		c.gdc_delay_ns = ms(5);
		if (gdi_display_commit(fd, &c) != 0) {
			if (errno == EACCES || errno == EBUSY)
				continue;
			_exit(1);
		}
		if (gdi_sync_wait_one(fd, c.gdc_completion_fence_handle, 0,
		    ms(2000)) != 0 && errno != EIO)
			_exit(1);
		if (gdi_display_commit_destroy(fd, c.gdc_handle) != 0 ||
		    gdi_sync_destroy(fd, c.gdc_completion_fence_handle) != 0 ||
		    gdi_sync_destroy(fd, c.gdc_release_fence_handle) != 0)
			_exit(1);
	}
	_exit(0);
}

int
main(int argc, char *argv[])
{
	const char *comb_disp = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *comb_rend = argc > 2 ? argv[2] : "/dev/gfx/render0";
	const char *split_disp = argc > 3 ? argv[3] : "/dev/gfx/display1";
	const char *split_rend = argc > 4 ? argv[4] : "/dev/gfx/render1";
	gdi_device_info_t info;
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_t c;
	gdi_ioc_sync_query_t sq;
	gdi_ioc_bo_create_t bo_disp, bo_accel, bo_core_d, bo_core_r;
	gdi_ioc_bo_create_t bo_survive, bo_power;
	gdi_ioc_bo_create_t bo_def_disp, bo_def_accel;
	gdi_ioc_bo_query_t bq;
	gdi_ioc_vm_create_t vmc;
	gdi_ioc_job_submit_t js;
	gdi_ioc_job_query_t jq;
	gdi_ioc_engine_query_t eq;
	gdi_ioc_delegation_t del;
	uint32_t disp_bo = 0, accel_bo = 0, core_r_bo = 0;
	uint32_t survive_bo = 0;
	uint32_t commit = 0, cfence = 0, rfence = 0;
	uint32_t vm = 0, map = 0;
	uint64_t base = 0, now = 0;
	uint32_t oid;
	uint32_t rights;
	int d0 = -1, r0 = -1, d1 = -1, r1 = -1;
	int old_r1 = -1, old_d1 = -1;
	int status;
	int pid;
	int rc = EXIT_FAILURE;

	(void) memset(&js, 0, sizeof (js));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&bo_def_disp, 0, sizeof (bo_def_disp));
	(void) memset(&bo_def_accel, 0, sizeof (bo_def_accel));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	d0 = open_node(comb_disp);
	r0 = open_node(comb_rend);
	d1 = open_node(split_disp);
	r1 = open_node(split_rend);
	if (d0 < 0 || r0 < 0 || d1 < 0 || r1 < 0)
		goto out;
	if (accounting(d1, "vgfxd-core0", &base) != 0)
		goto out;

	/* Combined vs separate provider identity and role separation. */
	if (gdi_device_query(d0, &info) != 0 ||
	    strcmp(info.gdi_provider, "vgfx") != 0 ||
	    (info.gdi_capabilities & GDI_CAP_DISPLAY) == 0 ||
	    gdi_device_query(r0, &info) != 0 ||
	    strcmp(info.gdi_provider, "vgfx") != 0 ||
	    (info.gdi_capabilities & GDI_CAP_RENDER) == 0 ||
	    gdi_device_query(d1, &info) != 0 ||
	    strcmp(info.gdi_provider, "vgfxd") != 0 ||
	    (info.gdi_capabilities & GDI_CAP_DISPLAY) == 0 ||
	    gdi_device_query(r1, &info) != 0 ||
	    strcmp(info.gdi_provider, "vgfxa") != 0 ||
	    (info.gdi_capabilities & GDI_CAP_RENDER) == 0) {
		(void) fprintf(stderr, "split provider identity mismatch\n");
		goto out;
	}
	if (expect_errno(gdi_display_query(r1, &info), ENOTTY,
	    "split render display query") != 0 ||
	    expect_errno(gdi_accel_query(d1, &info), ENOTTY,
	    "split display accel query") != 0 ||
	    expect_errno(gdi_engine_query(d1, &eq), ENOTTY,
	    "split display engine query") != 0 ||
	    expect_errno(gdi_display_topology(r1, &topo), ENOTTY,
	    "split render topology") != 0)
		goto out;
	if (gdi_display_topology(d1, &topo) != 0 ||
	    topo.gdt_connector_count != 2 || topo.gdt_head_count != 2 ||
	    topo.gdt_plane_count != 3) {
		(void) fprintf(stderr, "split display topology missing\n");
		goto out;
	}
	if (expect_ok(gdi_display_owner_acquire(d1, 0, &owner),
	    "split display acquire") != 0)
		goto out;

	/* Provider-specific default domains on split nodes. */
	if (expect_ok(gdi_bo_create(d1, (uint64_t)page_size, NULL,
	    GDI_EXPORT_BO_RIGHTS, &bo_def_disp), "default display BO") != 0 ||
	    expect_ok(gdi_bo_query(d1, bo_def_disp.gbc_handle, &bq),
	    "default display query") != 0 ||
	    strcmp(bq.gbq_domain, "vgfxd-display0") != 0 ||
	    expect_ok(gdi_bo_create(r1, (uint64_t)page_size, NULL,
	    GDI_EXPORT_BO_RIGHTS, &bo_def_accel), "default accel BO") != 0 ||
	    expect_ok(gdi_bo_query(r1, bo_def_accel.gbc_handle, &bq),
	    "default accel query") != 0 ||
	    strcmp(bq.gbq_domain, "vgfxa-accel0") != 0) {
		(void) fprintf(stderr, "split default domain mismatch\n");
		goto out;
	}
	(void) gdi_bo_destroy(d1, bo_def_disp.gbc_handle);
	bo_def_disp.gbc_handle = 0;
	(void) gdi_bo_destroy(r1, bo_def_accel.gbc_handle);
	bo_def_accel.gbc_handle = 0;

	/* Memory domain ownership and mismatch rejection. */
	if (expect_ok(gdi_bo_create(d1, (uint64_t)page_size * 4,
	    "vgfxd-display0", GDI_EXPORT_BO_RIGHTS, &bo_disp),
	    "display-local BO") != 0 ||
	    expect_ok(gdi_bo_create(r1, (uint64_t)page_size * 4,
	    "vgfxa-accel0", GDI_EXPORT_BO_RIGHTS, &bo_accel),
	    "accel-local BO") != 0 ||
	    expect_ok(gdi_bo_create(d1, (uint64_t)page_size * 4,
	    "vgfxd-core0", GDI_EXPORT_BO_RIGHTS, &bo_core_d),
	    "display core BO") != 0 ||
	    expect_ok(gdi_bo_create(r1, (uint64_t)page_size * 4,
	    "vgfxa-core0", GDI_EXPORT_BO_RIGHTS, &bo_core_r),
	    "accel core BO") != 0)
		goto out;
	if (expect_ok(import_bo(d1, r1, bo_accel.gbc_handle, &accel_bo),
	    "import accel-local BO") != 0)
		goto out;
	if (expect_ok(import_bo(r1, d1, bo_disp.gbc_handle, &disp_bo),
	    "import display-local BO to accel") != 0)
		goto out;
	set_plane(&c, accel_bo);
	if (expect_errno(gdi_display_commit(d1, &c), ENOTSUP,
	    "accel-local scanout rejection") != 0)
		goto out;
	if (expect_errno(gdi_bo_attach(r1, disp_bo, "vgfxa-accel0",
	    &oid, &rights), ENOTSUP, "display-local accel attach") != 0)
		goto out;
	set_plane(&c, bo_disp.gbc_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit(d1, &c), "display-local validate")
	    != 0)
		goto out;
	set_plane(&c, bo_core_d.gbc_handle);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit(d1, &c), "display core validate")
	    != 0)
		goto out;
	if (expect_ok(import_bo(d1, r1, bo_core_r.gbc_handle, &core_r_bo),
	    "import accel core BO") != 0)
		goto out;
	set_plane(&c, core_r_bo);
	c.gdc_flags = GDI_DISPLAY_COMMIT_FLAG_VALIDATE;
	if (expect_ok(gdi_display_commit(d1, &c), "accel core validate")
	    != 0)
		goto out;
	if (gdi_bo_destroy(d1, accel_bo) != 0 ||
	    gdi_bo_destroy(r1, disp_bo) != 0) {
		(void) fprintf(stderr, "mismatch BO teardown failed\n");
		goto out;
	}
	accel_bo = disp_bo = 0;
	(void) gdi_bo_destroy(d1, bo_core_d.gbc_handle);
	(void) gdi_bo_destroy(r1, bo_core_r.gbc_handle);
	bo_core_d.gbc_handle = 0;
	bo_core_r.gbc_handle = 0;

	/* Software rendering with no accelerator provider loaded. */
	old_r1 = r1;
	r1 = -1;
	if (unload_provider("vgfxa") != 0) {
		(void) fprintf(stderr, "vgfxa unload failed\n");
		goto out;
	}
	{
		int gone = open(split_rend, O_RDWR);

		if (gone >= 0) {
			(void) close(gone);
			(void) fprintf(stderr,
			    "render node present after vgfxa unload\n");
			goto out;
		}
	}
	(void) gdi_bo_destroy(old_r1, bo_accel.gbc_handle);
	bo_accel.gbc_handle = 0;
	if (expect_ok(gdi_bo_create(d1, (uint64_t)page_size * 4,
	    "vgfxd-core0", GDI_EXPORT_BO_RIGHTS, &bo_power),
	    "software render BO") != 0)
		goto out;
	set_plane(&c, bo_power.gbc_handle);
	if (expect_ok(gdi_display_commit(d1, &c), "software commit") != 0)
		goto out;
	commit = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d1, cfence, 0, "software commit wait") != 0 ||
	    gdi_display_owner_query(d1, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    expect_ok(gdi_display_disable(d1), "software disable") != 0 ||
	    gdi_sync_query(d1, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "software rendering path failed\n");
		goto out;
	}
	(void) gdi_display_commit_destroy(d1, commit);
	(void) gdi_sync_destroy(d1, cfence);
	(void) gdi_sync_destroy(d1, rfence);
	commit = cfence = rfence = 0;
	(void) gdi_bo_destroy(d1, bo_power.gbc_handle);
	bo_power.gbc_handle = 0;
	(void) close(old_r1);
	old_r1 = -1;

	/* Display attaches before accelerator (accel reload after display). */
	if (reload_provider("vgfxa", "render1") != 0 ||
	    (r1 = open_node(split_rend)) < 0) {
		(void) fprintf(stderr, "vgfxa reload failed\n");
		goto out;
	}
	if (gdi_device_query(r1, &info) != 0 ||
	    strcmp(info.gdi_provider, "vgfxa") != 0) {
		(void) fprintf(stderr, "reloaded accel identity mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_accel_delegation_create(r1,
	    GDI_DELEGATION_CAP_ALL, &del), "split delegation") != 0)
		goto out;

	/* Headless accelerator while display is withdrawn. */
	old_d1 = d1;
	d1 = -1;
	if (unload_provider("vgfxd") != 0) {
		(void) fprintf(stderr, "vgfxd unload failed\n");
		goto out;
	}
	{
		int gone = open(split_disp, O_RDWR);

		if (gone >= 0) {
			(void) close(gone);
			(void) fprintf(stderr,
			    "display node present after vgfxd unload\n");
			goto out;
		}
	}
	if (expect_ok(gdi_bo_create(r1, (uint64_t)page_size * 4,
	    "vgfxa-core0", GDI_EXPORT_BO_RIGHTS, &bo_survive),
	    "surviving renderer BO") != 0 ||
	    expect_ok(gdi_vm_create(r1, (uint64_t)page_size * 16, &vmc),
	    "headless VM") != 0)
		goto out;
	vm = vmc.gvc_handle;
	if (expect_ok(gdi_vm_bind(r1, vm, bo_survive.gbc_handle, 0,
	    (uint64_t)page_size * 4, GDI_VM_PROT_READ | GDI_VM_PROT_WRITE,
	    0, &map), "headless VM bind") != 0)
		goto out;
	js.gjs_flags = GDI_JOB_FLAG_TEST_DELAYED;
	js.gjs_signal_delay_ns = ms(20);
	js.gjs_token = 101;
	js.gjs_bo_handle = bo_survive.gbc_handle;
	js.gjs_vm_handle = vm;
	if (expect_ok(gdi_job_submit(r1, &js), "headless job") != 0 ||
	    expect_ok(gdi_sync_wait_one(r1, js.gjs_fence_handle, 0,
	    ms(2000)), "headless job wait") != 0 ||
	    gdi_job_query(r1, js.gjs_job_handle, &jq) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "headless accelerator path failed\n");
		goto out;
	}
	(void) gdi_job_destroy(r1, js.gjs_job_handle);
	(void) gdi_sync_destroy(r1, js.gjs_fence_handle);
	if (expect_ok(gdi_vm_unbind(r1, vm, 0, (uint64_t)page_size * 4),
	    "headless VM unbind") != 0 ||
	    expect_ok(gdi_vm_destroy(r1, vm), "headless VM destroy") != 0)
		goto out;
	vm = 0;
	(void) close(old_d1);
	old_d1 = -1;

	/* Accelerator attaches before display (display reload after accel). */
	if (reload_provider("vgfxd", "display1") != 0 ||
	    (d1 = open_node(split_disp)) < 0) {
		(void) fprintf(stderr, "vgfxd reload failed\n");
		goto out;
	}
	if (gdi_device_query(d1, &info) != 0 ||
	    strcmp(info.gdi_provider, "vgfxd") != 0) {
		(void) fprintf(stderr, "reloaded display identity mismatch\n");
		goto out;
	}
	if (expect_ok(gdi_display_owner_acquire(d1, 0, &owner),
	    "reloaded display acquire") != 0)
		goto out;
	if (expect_ok(import_bo(d1, r1, bo_survive.gbc_handle,
	    &survive_bo), "import surviving renderer BO") != 0)
		goto out;
	set_plane(&c, survive_bo);
	if (expect_ok(gdi_display_commit(d1, &c), "survivor commit") != 0)
		goto out;
	commit = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d1, cfence, 0, "survivor commit wait") != 0 ||
	    gdi_display_owner_query(d1, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1) {
		(void) fprintf(stderr, "renderer storage did not survive "
		    "display withdrawal\n");
		goto out;
	}
	(void) gdi_display_disable(d1);
	(void) gdi_display_commit_destroy(d1, commit);
	(void) gdi_sync_destroy(d1, cfence);
	(void) gdi_sync_destroy(d1, rfence);
	commit = cfence = rfence = 0;

	/* Accelerator reset and withdrawal preserve active display scanout. */
	set_plane(&c, survive_bo);
	if (expect_ok(gdi_display_commit(d1, &c), "scanout for reset") != 0)
		goto out;
	commit = c.gdc_handle;
	cfence = c.gdc_completion_fence_handle;
	rfence = c.gdc_release_fence_handle;
	if (wait_commit(d1, cfence, 0, "scanout reset wait") != 0)
		goto out;
	(void) memset(&js, 0, sizeof (js));
	js.gjs_flags = GDI_JOB_FLAG_TEST_STUCK;
	js.gjs_token = 102;
	js.gjs_bo_handle = bo_survive.gbc_handle;
	if (expect_ok(gdi_job_submit(r1, &js), "stuck accel job") != 0)
		goto out;
	if (expect_errno(gdi_accel_reset(r1,
	    GDI_RESET_FLAG_TEST_FAIL), EIO, "failed accel reset") != 0 ||
	    gdi_display_owner_query(d1, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    gdi_sync_query(d1, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED ||
	    gdi_job_query(r1, js.gjs_job_handle, &jq) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "failed accel reset affected scanout\n");
		goto out;
	}
	if (expect_ok(gdi_accel_reset(r1, GDI_RESET_FLAG_NONE),
	    "accel reset") != 0 ||
	    gdi_job_query(r1, js.gjs_job_handle, &jq) != 0 ||
	    jq.gjq_state != GDI_JOB_STATE_ERROR ||
	    gdi_display_owner_query(d1, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    gdi_sync_query(d1, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED) {
		(void) fprintf(stderr,
		    "accel reset did not preserve scanout\n");
		goto out;
	}
	(void) gdi_job_destroy(r1, js.gjs_job_handle);
	(void) gdi_sync_destroy(r1, js.gjs_fence_handle);
	old_r1 = r1;
	r1 = -1;
	if (unload_provider("vgfxa") != 0) {
		(void) fprintf(stderr, "second vgfxa unload failed\n");
		goto out;
	}
	if (gdi_display_owner_query(d1, &owner) != 0 ||
	    owner.gdo_active_scanouts != 1 ||
	    gdi_sync_query(d1, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_UNSIGNALED) {
		(void) fprintf(stderr, "accel withdrawal affected scanout\n");
		goto out;
	}
	if (expect_ok(gdi_display_disable(d1), "disable after accel unload")
	    != 0 ||
	    gdi_sync_query(d1, rfence, &sq) != 0 ||
	    sq.gsq_status != GDI_SYNC_STATUS_SIGNALED ||
	    gdi_bo_query(old_r1, bo_survive.gbc_handle, &bq) != 0) {
		(void) fprintf(stderr, "quarantined renderer storage lost\n");
		goto out;
	}
	(void) gdi_display_commit_destroy(d1, commit);
	(void) gdi_sync_destroy(d1, cfence);
	(void) gdi_sync_destroy(d1, rfence);
	commit = cfence = rfence = 0;
	(void) gdi_bo_destroy(d1, survive_bo);
	survive_bo = 0;
	(void) gdi_bo_destroy(old_r1, bo_survive.gbc_handle);
	bo_survive.gbc_handle = 0;
	(void) close(old_r1);
	old_r1 = -1;

	/* Reload accelerator again for the concurrent race stress. */
	if (reload_provider("vgfxa", "render1") != 0 ||
	    (r1 = open_node(split_rend)) < 0) {
		(void) fprintf(stderr, "second vgfxa reload failed\n");
		goto out;
	}

	/* Concurrent commit and ownership race stress. */
	if (expect_ok(gdi_bo_create(d1, (uint64_t)page_size * 4,
	    "vgfxd-core0", GDI_EXPORT_BO_RIGHTS, &bo_power),
	    "race BO") != 0)
		goto out;
	(void) gdi_display_owner_acquire(d1, GDI_DISPLAY_OWNER_FLAG_REVOKE,
	    &owner);
	pid = fork();
	if (pid == 0)
		race_submitter(d1, bo_power.gbc_handle);
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "race submitter 1 failed\n");
		goto out;
	}
	pid = fork();
	if (pid == 0)
		race_submitter(d1, bo_power.gbc_handle);
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "race submitter 2 failed\n");
		goto out;
	}
	if (expect_ok(gdi_display_disable(d1), "race disable") != 0)
		goto out;
	pid = fork();
	if (pid == 0) {
		int fd = open_node(split_disp);
		gdi_ioc_display_owner_t ro;
		uint32_t i;

		if (fd < 0)
			_exit(1);
		for (i = 0; i < 25; i++) {
			if (gdi_display_owner_acquire(fd,
			    GDI_DISPLAY_OWNER_FLAG_REVOKE, &ro) != 0)
				_exit(1);
			(void) usleep(1500);
			if (gdi_display_owner_release(fd, &ro) != 0 &&
			    errno != EACCES)
				_exit(1);
			(void) usleep(500);
		}
		(void) close(fd);
		_exit(0);
	}
	{
		uint32_t i;

		for (i = 0; i < 25; i++) {
			if (gdi_display_owner_acquire(d1,
			    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner) == 0) {
				set_plane(&c, bo_power.gbc_handle);
				c.gdc_flags =
				    GDI_DISPLAY_COMMIT_FLAG_TEST_DELAYED;
				c.gdc_delay_ns = ms(3);
				if (gdi_display_commit(d1, &c) == 0) {
					(void) gdi_sync_wait_one(d1,
					    c.gdc_completion_fence_handle, 0,
					    ms(2000));
					(void) gdi_display_commit_destroy(d1,
					    c.gdc_handle);
					(void) gdi_sync_destroy(d1,
					    c.gdc_completion_fence_handle);
					(void) gdi_sync_destroy(d1,
					    c.gdc_release_fence_handle);
				}
			}
			(void) usleep(500);
		}
	}
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "owner race child failed\n");
		goto out;
	}
	if (expect_ok(gdi_display_owner_acquire(d1,
	    GDI_DISPLAY_OWNER_FLAG_REVOKE, &owner), "post-race acquire") != 0 ||
	    expect_ok(gdi_display_disable(d1), "post-race disable") != 0 ||
	    gdi_display_owner_query(d1, &owner) != 0 ||
	    owner.gdo_active_scanouts != 0) {
		(void) fprintf(stderr, "race stress left scanout state\n");
		goto out;
	}
	(void) gdi_bo_destroy(d1, bo_power.gbc_handle);
	bo_power.gbc_handle = 0;
	if (drain_events(d1) != 0)
		goto out;

	/* Cleanup and global accounting baseline. */
	if (bo_accel.gbc_handle != 0)
		(void) gdi_bo_destroy(r1, bo_accel.gbc_handle);
	(void) close(d0);
	(void) close(r0);
	(void) close(d1);
	(void) close(r1);
	d0 = r0 = d1 = r1 = -1;
	(void) usleep(200 * 1000);
	d1 = open_node(split_disp);
	if (d1 < 0 || accounting(d1, "vgfxd-core0", &now) != 0 ||
	    now != base) {
		(void) fprintf(stderr,
		    "Gate E split leaked storage: global %llu/%llu\n",
		    (unsigned long long)now, (unsigned long long)base);
		goto out;
	}
	(void) printf("gate-e-split: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (bo_def_accel.gbc_handle != 0 && r1 >= 0)
		(void) gdi_bo_destroy(r1, bo_def_accel.gbc_handle);
	if (bo_def_disp.gbc_handle != 0 && d1 >= 0)
		(void) gdi_bo_destroy(d1, bo_def_disp.gbc_handle);
	if (d0 >= 0)
		(void) close(d0);
	if (r0 >= 0)
		(void) close(r0);
	if (d1 >= 0)
		(void) close(d1);
	if (r1 >= 0)
		(void) close(r1);
	if (old_r1 >= 0)
		(void) close(old_r1);
	if (old_d1 >= 0)
		(void) close(old_d1);
	return (rc);
}
