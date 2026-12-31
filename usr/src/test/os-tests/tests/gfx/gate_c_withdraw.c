/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate C provider withdrawal: withdraw the synthetic provider while a BO is
 * mapped and pinned by synthetic scanout and job references.  Storage, mapping
 * and attachment references must remain valid; new operations on the withdrawn
 * role must fail safely.  The provider module is reloaded while the old
 * quarantined objects are still live, then the old references are drained.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <libgfx.h>

static long page_size;

static int
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
}

static void *
map_bo(int fd, uint64_t offset, size_t len)
{
	void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)offset);

	if (p == MAP_FAILED)
		(void) fprintf(stderr, "mmap offset 0x%llx: %s\n",
		    (unsigned long long)offset, strerror(errno));
	return (p);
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
	char cmd[512];

	if (geteuid() == 0)
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/sbin/modload /kernel/drv/amd64/vgfx && "
		    "/usr/sbin/devfsadm -i vgfx");
	else
		(void) snprintf(cmd, sizeof (cmd),
		    "/usr/bin/pfexec /usr/sbin/modload "
		    "/kernel/drv/amd64/vgfx && "
		    "/usr/bin/pfexec /usr/sbin/devfsadm -i vgfx");
	return (run_cmd(cmd));
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_device_info_t info;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_create_t newbo;
	gdi_ioc_bo_query_t query;
	unsigned char *map = MAP_FAILED;
	unsigned char *newmap = MAP_FAILED;
	uint32_t attachment = 0;
	uint32_t object_id = 0;
	uint32_t imported = 0;
	uint32_t job_attachment = 0;
	uint32_t rights = 0;
	int display = -1;
	int render = -1;
	int newdisplay = -1;
	int newrender = -1;
	int export_fd = -1;
	uint32_t export_id = 0;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&newbo, 0, sizeof (newbo));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;

	if (gdi_bo_create(display, (uint64_t)page_size * 2, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &bo) != 0) {
		(void) fprintf(stderr, "create BO: %s\n", strerror(errno));
		goto out;
	}
	if (gdi_bo_attach_flags(display, bo.gbc_handle, "vgfx-display0",
	    GDI_BO_ATTACH_SYNTHETIC_SCANOUT, &attachment, &object_id) != 0) {
		(void) fprintf(stderr, "synthetic scanout attach: %s\n",
		    strerror(errno));
		goto out;
	}
	map = map_bo(display, bo.gbc_mmap_offset, (size_t)page_size * 2);
	if (map == MAP_FAILED)
		goto out;
	map[21] = 0x77;

	if (gdi_bo_export(display, bo.gbc_handle, GDI_EXPORT_BO_RIGHTS,
	    &export_id, &export_fd) != 0 ||
	    gdi_bo_import(render, 0, export_fd, &object_id, &rights,
	    &imported) != 0 ||
	    gdi_bo_attach_flags(render, imported, "vgfx-accel0",
	    GDI_BO_ATTACH_SYNTHETIC_JOB, &job_attachment,
	    &object_id) != 0 ||
	    (rights & GDI_EXPORT_RIGHT_MAP) == 0) {
		(void) fprintf(stderr, "synthetic job reference setup: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gdi_bo_query(display, bo.gbc_handle, &query) != 0 ||
	    query.gbq_attachments != 2) {
		(void) fprintf(stderr,
		    "synthetic references were not pinned\n");
		goto out;
	}

	if (unload_vgfx() != 0) {
		(void) fprintf(stderr, "vgfx provider withdrawal failed\n");
		goto out;
	}

	if (map[21] != 0x77) {
		(void) fprintf(stderr, "mapping did not survive withdrawal\n");
		goto out;
	}
	map[page_size + 19] = 0x3d;
	if (map[page_size + 19] != 0x3d) {
		(void) fprintf(stderr, "withdrawn mapping is not writable\n");
		goto out;
	}
	if (gdi_device_query(display, &info) == 0 || errno != ENXIO) {
		(void) fprintf(stderr, "withdrawn query did not fail ENXIO\n");
		goto out;
	}
	(void) open_node(display_path);
	if (gdi_bo_create(display, (uint64_t)page_size, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &newbo) == 0 || errno != ENXIO) {
		(void) fprintf(stderr, "withdrawn BO create was allowed\n");
		goto out;
	}
	if (gdi_bo_attach(display, bo.gbc_handle, "vgfx-display0", &attachment,
	    &object_id) == 0 || errno != ENXIO) {
		(void) fprintf(stderr, "withdrawn attach was allowed\n");
		goto out;
	}
	if (gdi_bo_export(display, bo.gbc_handle, GDI_EXPORT_BO_RIGHTS,
	    &export_id, &export_fd) == 0 || errno != ENXIO) {
		(void) fprintf(stderr, "withdrawn export did not fail ENXIO\n");
		goto out;
	}
	if (gdi_bo_query(display, bo.gbc_handle, &query) != 0 ||
	    query.gbq_attachments != 2) {
		(void) fprintf(stderr,
		    "quarantined BO query or synthetic refs failed\n");
		goto out;
	}

	if (reload_vgfx() != 0) {
		(void) fprintf(stderr, "vgfx reload failed\n");
		goto out;
	}
	newdisplay = open_node(display_path);
	newrender = open_node(render_path);
	if (newdisplay < 0 || newrender < 0)
		goto out;
	if (gdi_device_query(newdisplay, &info) != 0) {
		(void) fprintf(stderr, "new provider query failed: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gdi_bo_create(newdisplay, (uint64_t)page_size, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &newbo) != 0) {
		(void) fprintf(stderr, "new provider BO create failed: %s\n",
		    strerror(errno));
		goto out;
	}
	newmap = map_bo(newdisplay, newbo.gbc_mmap_offset,
	    (size_t)page_size);
	if (newmap == MAP_FAILED)
		goto out;
	if (newmap[0] != 0) {
		(void) fprintf(stderr, "new provider BO is not zero-filled\n");
		goto out;
	}
	(void) munmap(newmap, (size_t)page_size);
	newmap = MAP_FAILED;
	(void) gdi_bo_destroy(newdisplay, newbo.gbc_handle);
	(void) close(newrender);
	newrender = -1;
	(void) close(newdisplay);
	newdisplay = -1;

	if (gdi_bo_detach(render, job_attachment) != 0) {
		(void) fprintf(stderr,
		    "quarantined job detach failed: %s\n", strerror(errno));
		goto out;
	}
	job_attachment = 0;
	(void) gdi_bo_destroy(render, imported);
	imported = 0;
	if (map[21] != 0x77 || map[page_size + 19] != 0x3d) {
		(void) fprintf(stderr, "old mapping was damaged\n");
		goto out;
	}
	if (gdi_bo_detach(display, attachment) != 0) {
		(void) fprintf(stderr, "quarantined detach failed: %s\n",
		    strerror(errno));
		goto out;
	}
	attachment = 0;
	if (map[21] != 0x77) {
		(void) fprintf(stderr, "mapping did not survive detach\n");
		goto out;
	}
	(void) gdi_bo_destroy(display, bo.gbc_handle);
	bo.gbc_handle = 0;
	if (map[21] != 0x77) {
		(void) fprintf(stderr,
		    "mapping did not survive handle close\n");
		goto out;
	}
	(void) munmap(map, (size_t)page_size * 2);
	map = MAP_FAILED;

	(void) printf("gate-c-withdraw: ok object=%u\n", bo.gbc_object_id);
	rc = EXIT_SUCCESS;

out:
	if (newmap != MAP_FAILED)
		(void) munmap(newmap, (size_t)page_size);
	if (map != MAP_FAILED)
		(void) munmap(map, (size_t)page_size * 2);
	if (job_attachment != 0)
		(void) gdi_bo_detach(render, job_attachment);
	if (imported != 0)
		(void) gdi_bo_destroy(render, imported);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(display, bo.gbc_handle);
	if (attachment != 0)
		(void) gdi_bo_detach(display, attachment);
	if (export_fd >= 0)
		(void) close(export_fd);
	if (newdisplay >= 0)
		(void) close(newdisplay);
	if (newrender >= 0)
		(void) close(newrender);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
