/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D provider-death fence terminalization: withdrawing the synthetic
 * provider must terminalize every synchronization object bound to that role
 * with an error so waiters can never hang on completion that can no longer
 * arrive.  A forked waiter blocked on an imported fence returns EIO, a poll
 * waiter sees POLLERR, and the quarantined fence reports ERROR status.  The
 * provider module reloads while the quarantined object is still live.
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
#include <sys/wait.h>
#include <unistd.h>
#include <libgfx.h>

static int
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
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
	gfx_ioc_sync_create_t cre;
	gfx_ioc_sync_query_t query;
	uint32_t fence = 0;
	uint32_t objid = 0;
	uint32_t imported = 0;
	uint32_t rights = 0;
	uint32_t childobj = 0;
	int display = -1;
	int render = -1;
	int newrender = -1;
	int export_fd = -1;
	int pid = -1;
	int status;
	int rc = EXIT_FAILURE;

	(void) memset(&cre, 0, sizeof (cre));

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;

	if (gfx_sync_create(render, GFX_SYNC_KIND_FENCE, 0, 0, 0, &cre) != 0) {
		(void) fprintf(stderr, "create fence: %s\n", strerror(errno));
		goto out;
	}
	fence = cre.gsc_handle;
	if (gfx_sync_export(render, fence, GFX_EXPORT_FENCE_RIGHTS, &objid,
	    &export_fd) != 0) {
		(void) fprintf(stderr, "export fence: %s\n", strerror(errno));
		goto out;
	}

	pid = fork();
	if (pid == -1) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid == 0) {
		uint32_t h;

		if (gfx_sync_import(display, 0, export_fd, &childobj, &rights,
		    &h) != 0)
			_exit(EXIT_FAILURE);
		/*
		 * The wait must end in EIO when the owning provider is
		 * withdrawn; it must never hang.
		 */
		if (gfx_sync_wait_one(display, h, 0, GFX_SYNC_WAIT_INFINITE)
		    != -1 || errno != EIO)
			_exit(EXIT_FAILURE);
		_exit(42);
	}

	(void) usleep(300 * 1000);

	if (unload_vgfx() != 0) {
		(void) fprintf(stderr, "vgfx provider withdrawal failed\n");
		goto out;
	}

	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 42) {
		(void) fprintf(stderr,
		    "waiter did not fail with EIO on withdrawal\n");
		goto out;
	}
	pid = -1;

	{
		struct pollfd pfd;

		pfd.fd = export_fd;
		pfd.events = POLLIN | POLLERR;
		pfd.revents = 0;
		if (poll(&pfd, 1, 1000) < 0 || !(pfd.revents & POLLERR)) {
			(void) fprintf(stderr,
			    "poll on withdrawn fence did not report POLLERR\n");
			goto out;
		}
	}

	if (gfx_sync_query(render, fence, &query) != 0 ||
	    query.gsq_status != GFX_SYNC_STATUS_ERROR) {
		(void) fprintf(stderr,
		    "quarantined fence did not report ERROR\n");
		goto out;
	}
	if (gfx_sync_signal(render, fence, 0) == 0 || errno != ENXIO) {
		(void) fprintf(stderr,
		    "withdrawn role accepted a new signal\n");
		goto out;
	}

	if (reload_vgfx() != 0) {
		(void) fprintf(stderr, "vgfx reload failed\n");
		goto out;
	}
	newrender = open_node(render_path);
	if (newrender < 0)
		goto out;
	if (gfx_sync_create(newrender, GFX_SYNC_KIND_FENCE, 0, 0, 0, &cre) !=
	    0) {
		(void) fprintf(stderr, "new provider fence create failed\n");
		goto out;
	}
	if (gfx_sync_destroy(newrender, cre.gsc_handle) != 0) {
		(void) fprintf(stderr, "new provider fence destroy failed\n");
		goto out;
	}

	(void) printf("gate-d-withdraw: ok object=%u\n", fence);
	rc = EXIT_SUCCESS;

out:
	if (pid > 0)
		(void) waitpid(pid, &status, 0);
	if (export_fd >= 0)
		(void) close(export_fd);
	if (fence != 0)
		(void) gfx_sync_destroy(render, fence);
	if (imported != 0)
		(void) gfx_sync_destroy(display, imported);
	if (newrender >= 0)
		(void) close(newrender);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
