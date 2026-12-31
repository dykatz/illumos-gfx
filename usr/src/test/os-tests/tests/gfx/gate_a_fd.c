/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate A prototype: prove that the gfx core can hand out native file
 * descriptors for BO, fence and lease objects and that the exported
 * descriptors survive dup and fork while keeping canonical object identity.
 *
 * This test is intentionally conservative.  It does not attempt to prove BO
 * storage, mapping, submission, provider withdrawal or lease semantics.  It
 * only proves the descriptor mechanism itself.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <libgfx.h>

static int
gfx_gate_a_open(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return (fd);
}

static int
gfx_gate_a_export(int node, uint32_t type, uint32_t rights, int *fdp,
    uint32_t *idp)
{
	if (gfx_export_object(node, type, rights, idp, fdp) != 0) {
		(void) fprintf(stderr, "export type %u: %s\n", type,
		    strerror(errno));
		return (-1);
	}
	return (0);
}

static int
gfx_gate_a_bo_import(int node, int fd, uint32_t *idp)
{
	uint32_t rights;
	uint32_t handle;

	if (gfx_bo_import(node, 0, fd, idp, &rights, &handle) != 0) {
		(void) fprintf(stderr, "import BO: %s\n", strerror(errno));
		return (-1);
	}
	if (gfx_bo_destroy(node, handle) != 0) {
		(void) fprintf(stderr, "destroy imported BO: %s\n",
		    strerror(errno));
		return (-1);
	}
	return (0);
}

static int
gfx_gate_a_cloexec(int fd)
{
	int flags = fcntl(fd, F_GETFD);

	if (flags < 0 || (flags & FD_CLOEXEC) == 0) {
		(void) fprintf(stderr, "fd %d lacks FD_CLOEXEC\n", fd);
		return (-1);
	}
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	int display;
	int render;
	int bo_fd = -1;
	int fence_fd = -1;
	int lease_fd = -1;
	uint32_t bo_id = 0;
	uint32_t fence_id = 0;
	uint32_t lease_id = 0;
	uint32_t dup_id = 0;
	uint32_t child_id = 0;
	int dup_fd = -1;
	int status;
	int rc = EXIT_FAILURE;
	gfx_ioc_bo_create_t bo;

	(void) memset(&bo, 0, sizeof (bo));

	display = gfx_gate_a_open(display_path);
	render = gfx_gate_a_open(render_path);
	if (display < 0 || render < 0)
		goto out;

	if (gfx_bo_create(display, 4096, "vgfx-core0", GFX_EXPORT_BO_RIGHTS,
	    &bo) != 0) {
		(void) fprintf(stderr, "create BO: %s\n", strerror(errno));
		goto out;
	}
	if (gfx_bo_export(display, bo.gbc_handle, GFX_EXPORT_BO_RIGHTS,
	    &bo_id, &bo_fd) != 0 || gfx_gate_a_cloexec(bo_fd) != 0)
		goto out;

	if (gfx_gate_a_export(render, GFX_EXPORT_TYPE_FENCE,
	    GFX_EXPORT_FENCE_RIGHTS, &fence_fd, &fence_id) != 0 ||
	    gfx_gate_a_cloexec(fence_fd) != 0)
		goto out;

	if (gfx_gate_a_export(display, GFX_EXPORT_TYPE_LEASE,
	    GFX_EXPORT_LEASE_RIGHTS, &lease_fd, &lease_id) != 0 ||
	    gfx_gate_a_cloexec(lease_fd) != 0)
		goto out;

	dup_fd = fcntl(bo_fd, F_DUPFD_CLOEXEC, 0);
	if (dup_fd < 0) {
		(void) fprintf(stderr, "dup: %s\n", strerror(errno));
		goto out;
	}
	if (gfx_gate_a_bo_import(render, dup_fd, &dup_id) != 0)
		goto out;
	if (dup_id != bo_id) {
		(void) fprintf(stderr, "dup identity %u != %u\n", dup_id,
		    bo_id);
		goto out;
	}

	switch (fork()) {
	case -1:
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	case 0:
		if (gfx_gate_a_bo_import(render, bo_fd, &child_id) != 0 ||
		    child_id != bo_id)
			_exit(EXIT_FAILURE);
		_exit(EXIT_SUCCESS);
	default:
		break;
	}

	if (wait(&status) < 0) {
		(void) fprintf(stderr, "wait: %s\n", strerror(errno));
		goto out;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "forked import failed\n");
		goto out;
	}

	(void) printf("gate-a-fd: ok bo=%u fence=%u lease=%u\n", bo_id,
	    fence_id, lease_id);
	rc = EXIT_SUCCESS;

out:
	if (dup_fd >= 0)
		(void) close(dup_fd);
	if (lease_fd >= 0)
		(void) close(lease_fd);
	if (fence_fd >= 0)
		(void) close(fence_fd);
	if (bo_fd >= 0)
		(void) close(bo_fd);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
