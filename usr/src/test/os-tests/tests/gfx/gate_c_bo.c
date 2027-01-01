/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate C: storage, CPU mappings, canonical sharing and provider attachments.
 * This test uses only the synthetic vgfx providers and does not require
 * hardware.  It is intentionally a runtime test; cross-compilation is not
 * evidence that the kernel lifetime and devmap contracts work.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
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
wait_child(pid_t pid, const char *what)
{
	int status;

	if (waitpid(pid, &status, 0) < 0) {
		(void) fprintf(stderr, "waitpid %s: %s\n", what,
		    strerror(errno));
		return (-1);
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		(void) fprintf(stderr, "%s child failed\n", what);
		return (-1);
	}
	return (0);
}

static int
send_fd(int sock, int fd, uint32_t object_id)
{
	struct msghdr msg;
	struct iovec iov;
	struct cmsghdr *cmsg;
	char control[CMSG_SPACE(sizeof (int))];
	char buf[1] = { 'G' };

	(void) memset(&msg, 0, sizeof (msg));
	(void) memset(control, 0, sizeof (control));
	iov.iov_base = buf;
	iov.iov_len = sizeof (buf);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof (control);
	cmsg = CMSG_FIRSTHDR(&msg);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(sizeof (int));
	(void) memcpy(CMSG_DATA(cmsg), &fd, sizeof (fd));
	if (object_id == 0)
		return (-1);
	return (sendmsg(sock, &msg, 0) == 1 ? 0 : -1);
}

static int
recv_fd(int sock, int *fdp)
{
	struct msghdr msg;
	struct iovec iov;
	struct cmsghdr *cmsg;
	char control[CMSG_SPACE(sizeof (int))];
	char buf[1];
	ssize_t n;

	(void) memset(&msg, 0, sizeof (msg));
	(void) memset(control, 0, sizeof (control));
	iov.iov_base = buf;
	iov.iov_len = sizeof (buf);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof (control);
	n = recvmsg(sock, &msg, 0);
	if (n != 1)
		return (-1);
	cmsg = CMSG_FIRSTHDR(&msg);
	if (cmsg == NULL || cmsg->cmsg_level != SOL_SOCKET ||
	    cmsg->cmsg_type != SCM_RIGHTS)
		return (-1);
	(void) memcpy(fdp, CMSG_DATA(cmsg), sizeof (*fdp));
	return (0);
}

static int
test_copyout_rollback(int display, uint32_t handle)
{
	gdi_ioc_bo_create_t *create;
	gdi_ioc_export_t *export;
	void *page;
	int rc = -1;

	page = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (page == MAP_FAILED)
		return (-1);
	create = page;
	(void) memset(create, 0, sizeof (*create));
	create->gbc_size = sizeof (*create);
	create->gbc_version = GDI_BO_VERSION;
	create->gbc_bytes = (uint64_t)page_size;
	(void) strlcpy(create->gbc_domain, "vgfx-core0",
	    sizeof (create->gbc_domain));
	if (mprotect(page, (size_t)page_size, PROT_READ) != 0)
		goto out;
	if (ioctl(display, GDI_IOC_BO_CREATE, create) != -1 ||
	    errno != EFAULT) {
		(void) fprintf(stderr,
		    "BO create copyout did not fail EFAULT\n");
		goto out;
	}
	rc = 0;
out:
	(void) munmap(page, (size_t)page_size);
	if (rc != 0)
		return (rc);

	page = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (page == MAP_FAILED)
		return (-1);
	export = page;
	(void) memset(export, 0, sizeof (*export));
	export->gie_size = sizeof (*export);
	export->gie_version = GDI_EXPORT_VERSION;
	export->gie_type = GDI_EXPORT_TYPE_BO;
	export->gie_rights = GDI_EXPORT_BO_RIGHTS;
	export->gie_handle = handle;
	if (mprotect(page, (size_t)page_size, PROT_READ) != 0)
		goto out2;
	if (ioctl(display, GDI_IOC_EXPORT, export) != -1 ||
	    errno != EFAULT) {
		(void) fprintf(stderr,
		    "BO export copyout did not fail EFAULT\n");
		goto out2;
	}
	rc = 0;
out2:
	(void) munmap(page, (size_t)page_size);
	return (rc);
}

static int
test_fd_exhaustion(const char *display_path)
{
	pid_t pid = fork();

	if (pid < 0)
		return (-1);
	if (pid == 0) {
		gdi_ioc_bo_create_t bo;
		struct rlimit rl;
		uint32_t id;
		int fd = -1;
		int display = open_node(display_path);

		if (display < 0)
			_exit(EXIT_FAILURE);
		if (gfx_bo_create(display, (uint64_t)page_size, "vgfx-core0",
		    GDI_EXPORT_BO_RIGHTS, &bo) != 0)
			_exit(EXIT_FAILURE);
		if (getrlimit(RLIMIT_NOFILE, &rl) != 0)
			_exit(EXIT_FAILURE);
		rl.rlim_cur = (rlim_t)display + 1;
		if (rl.rlim_cur > rl.rlim_max)
			rl.rlim_cur = rl.rlim_max;
		if (setrlimit(RLIMIT_NOFILE, &rl) != 0)
			_exit(EXIT_FAILURE);
		if (gfx_bo_export(display, bo.gbc_handle, GDI_EXPORT_BO_RIGHTS,
		    &id, &fd) == 0 || errno != EMFILE)
			_exit(EXIT_FAILURE);
		(void) gfx_bo_destroy(display, bo.gbc_handle);
		(void) close(display);
		_exit(EXIT_SUCCESS);
	}
	return (wait_child(pid, "fd-exhaustion"));
}

static int
test_exporter_exit(const char *display_path, const char *render_path,
    int render)
{
	gdi_ioc_bo_create_t create;
	gdi_ioc_bo_query_t query;
	uint32_t object_id;
	uint32_t rights;
	uint32_t handle;
	unsigned char *map;
	int sv[2];
	int export_fd = -1;
	int passed_fd = -1;
	pid_t pid;
	int rc = -1;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		return (-1);
	pid = fork();
	if (pid < 0)
		goto out;
	if (pid == 0) {
		int display;

		(void) close(sv[0]);
		display = open_node(display_path);
		if (display < 0)
			_exit(EXIT_FAILURE);
		if (gfx_bo_create(display, (uint64_t)page_size, "vgfx-core0",
		    GDI_EXPORT_BO_RIGHTS, &create) != 0)
			_exit(EXIT_FAILURE);
		map = map_bo(display, create.gbc_mmap_offset,
		    (size_t)page_size);
		if (map == MAP_FAILED)
			_exit(EXIT_FAILURE);
		map[17] = 0x5a;
		if (gfx_bo_export(display, create.gbc_handle,
		    GDI_EXPORT_BO_RIGHTS, &object_id, &export_fd) != 0)
			_exit(EXIT_FAILURE);
		if (send_fd(sv[1], export_fd, object_id) != 0)
			_exit(EXIT_FAILURE);
		(void) munmap(map, (size_t)page_size);
		(void) close(export_fd);
		(void) gfx_bo_destroy(display, create.gbc_handle);
		(void) close(display);
		(void) close(sv[1]);
		_exit(EXIT_SUCCESS);
	}

	(void) close(sv[1]);
	sv[1] = -1;
	if (recv_fd(sv[0], &passed_fd) != 0) {
		(void) fprintf(stderr, "recv exported FD failed\n");
		goto out_wait;
	}
	if (wait_child(pid, "exporter-exit") != 0)
		goto out;
	pid = -1;
	if (gfx_bo_import(render, 0, passed_fd, &object_id, &rights,
	    &handle) != 0) {
		(void) fprintf(stderr, "import after exporter exit: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gfx_bo_query(render, handle, &query) != 0)
		goto out;
	map = map_bo(render, query.gbq_mmap_offset, (size_t)page_size);
	if (map == MAP_FAILED)
		goto out_destroy;
	if (map[17] != 0x5a) {
		(void) fprintf(stderr, "exporter-exit data mismatch\n");
		(void) munmap(map, (size_t)page_size);
		goto out_destroy;
	}
	(void) munmap(map, (size_t)page_size);
	rc = 0;
out_destroy:
	(void) gfx_bo_destroy(render, handle);
	goto out;
out_wait:
	(void) wait_child(pid, "exporter-exit");
	pid = -1;
out:
	if (pid > 0)
		(void) wait_child(pid, "exporter-exit");
	if (passed_fd >= 0)
		(void) close(passed_fd);
	if (sv[0] >= 0)
		(void) close(sv[0]);
	if (sv[1] >= 0)
		(void) close(sv[1]);
	(void) render_path;
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_create_t local;
	gdi_ioc_bo_create_t accel;
	gdi_ioc_bo_create_t limit;
	gdi_ioc_bo_create_t def_disp;
	gdi_ioc_bo_create_t def_accel;
	gdi_ioc_bo_query_t query;
	unsigned char *map = MAP_FAILED;
	unsigned char *import_map = MAP_FAILED;
	uint32_t object_id;
	uint32_t rights;
	uint32_t import_handle = 0;
	uint32_t alias_handle = 0;
	uint32_t attachment = 0;
	uint32_t local_attachment = 0;
	uint32_t accel_attachment = 0;
	uint32_t local_import = 0;
	uint32_t accel_import = 0;
	int display = -1;
	int render = -1;
	int export_fd = -1;
	int alias_fd = -1;
	int noimport_fd = -1;
	int local_fd = -1;
	int accel_fd = -1;
	int limit_node = -1;
	pid_t pid;
	size_t i;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&local, 0, sizeof (local));
	(void) memset(&accel, 0, sizeof (accel));
	(void) memset(&limit, 0, sizeof (limit));
	(void) memset(&def_disp, 0, sizeof (def_disp));
	(void) memset(&def_accel, 0, sizeof (def_accel));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;

	if (gfx_bo_create(display, (uint64_t)page_size * 2, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &bo) != 0) {
		(void) fprintf(stderr, "BO create: %s\n", strerror(errno));
		goto out;
	}
	if (bo.gbc_handle == 0 || bo.gbc_object_id == 0 ||
	    bo.gbc_alloc_size != (uint64_t)page_size * 2 ||
	    bo.gbc_mmap_offset != GDI_BO_MMAP_OFFSET(bo.gbc_handle)) {
		(void) fprintf(stderr, "invalid BO create response\n");
		goto out;
	}
	if (gfx_bo_query(display, bo.gbc_handle, &query) != 0 ||
	    query.gbq_object_id != bo.gbc_object_id ||
	    strcmp(query.gbq_domain, "vgfx-core0") != 0) {
		(void) fprintf(stderr, "BO query failed\n");
		goto out;
	}
	if (gfx_bo_create(display, (uint64_t)page_size, NULL,
	    GDI_EXPORT_BO_RIGHTS, &def_disp) != 0 ||
	    gfx_bo_query(display, def_disp.gbc_handle, &query) != 0 ||
	    strcmp(query.gbq_domain, "vgfx-display0") != 0 ||
	    gfx_bo_create(render, (uint64_t)page_size, NULL,
	    GDI_EXPORT_BO_RIGHTS, &def_accel) != 0 ||
	    gfx_bo_query(render, def_accel.gbc_handle, &query) != 0 ||
	    strcmp(query.gbq_domain, "vgfx-accel0") != 0) {
		(void) fprintf(stderr, "default memory domain mismatch\n");
		goto out;
	}
	(void) gfx_bo_destroy(display, def_disp.gbc_handle);
	def_disp.gbc_handle = 0;
	(void) gfx_bo_destroy(render, def_accel.gbc_handle);
	def_accel.gbc_handle = 0;

	map = map_bo(display, bo.gbc_mmap_offset, (size_t)page_size * 2);
	if (map == MAP_FAILED)
		goto out;
	for (i = 0; i < (size_t)page_size * 2; i++) {
		if (map[i] != 0) {
			(void) fprintf(stderr, "BO is not zero-filled\n");
			goto out;
		}
	}
	map[3] = 0xa5;
	pid = fork();
	if (pid < 0)
		goto out;
	if (pid == 0) {
		if (map[3] != 0xa5)
			_exit(EXIT_FAILURE);
		map[page_size + 7] = 0x3c;
		_exit(EXIT_SUCCESS);
	}
	if (wait_child(pid, "mapping-inheritance") != 0)
		goto out;
	if (map[page_size + 7] != 0x3c) {
		(void) fprintf(stderr, "shared mapping data mismatch\n");
		goto out;
	}
	if (munmap(map + page_size, (size_t)page_size) != 0) {
		(void) fprintf(stderr, "partial munmap: %s\n", strerror(errno));
		goto out;
	}
	if (map[3] != 0xa5) {
		(void) fprintf(stderr, "partial unmap damaged first page\n");
		goto out;
	}
	(void) munmap(map, (size_t)page_size);
	map = MAP_FAILED;

	if (gfx_bo_export(display, bo.gbc_handle, GDI_EXPORT_BO_RIGHTS,
	    &object_id, &export_fd) != 0 || object_id != bo.gbc_object_id) {
		(void) fprintf(stderr, "BO export: %s\n", strerror(errno));
		goto out;
	}
	if (gfx_bo_import(render, 0, export_fd, &object_id, &rights,
	    &import_handle) != 0 || object_id != bo.gbc_object_id) {
		(void) fprintf(stderr, "BO import: %s\n", strerror(errno));
		goto out;
	}
	if (gfx_bo_query(render, import_handle, &query) != 0)
		goto out;
	import_map = map_bo(render, query.gbq_mmap_offset, (size_t)page_size);
	if (import_map == MAP_FAILED)
		goto out;
	if (import_map[3] != 0xa5) {
		(void) fprintf(stderr, "imported mapping data mismatch\n");
		goto out;
	}
	(void) munmap(import_map, (size_t)page_size);
	import_map = MAP_FAILED;
	if (gfx_bo_attach(render, import_handle, "vgfx-accel0", &attachment,
	    &object_id) != 0 || object_id != bo.gbc_object_id) {
		(void) fprintf(stderr, "core BO accel attach: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gfx_bo_query(render, import_handle, &query) != 0 ||
	    query.gbq_attachments != 1) {
		(void) fprintf(stderr, "attachment count mismatch\n");
		goto out;
	}
	if (gfx_bo_detach(render, attachment) != 0)
		goto out;
	attachment = 0;

	if (gfx_bo_export(display, bo.gbc_handle, GDI_EXPORT_BO_RIGHTS,
	    &object_id, &alias_fd) != 0 ||
	    gfx_bo_import(render, 0, alias_fd, &object_id, &rights,
	    &alias_handle) != 0 || object_id != bo.gbc_object_id) {
		(void) fprintf(stderr, "BO alias import failed\n");
		goto out;
	}
	(void) gfx_bo_destroy(render, alias_handle);
	alias_handle = 0;
	(void) close(alias_fd);
	alias_fd = -1;

	if (gfx_bo_export(display, bo.gbc_handle,
	    GDI_EXPORT_BO_RIGHTS & ~GDI_EXPORT_RIGHT_IMPORT, &object_id,
	    &noimport_fd) != 0) {
		(void) fprintf(stderr, "non-importable BO export failed\n");
		goto out;
	}
	if (gfx_bo_import(render, 0, noimport_fd, &object_id, &rights,
	    &alias_handle) == 0 || errno != EACCES) {
		(void) fprintf(stderr, "non-importable BO was importable\n");
		goto out;
	}
	(void) close(noimport_fd);
	noimport_fd = -1;
	if (gfx_bo_destroy(display, 0x7ffffffeU) == 0 || errno != EBADF) {
		(void) fprintf(stderr, "invalid BO destroy was not EBADF\n");
		goto out;
	}
	if (mmap(NULL, (size_t)page_size, PROT_READ, MAP_SHARED, display,
	    (off_t)GDI_BO_MMAP_OFFSET(0x7ffffffeU)) != MAP_FAILED) {
		(void) fprintf(stderr, "invalid BO mmap succeeded\n");
		goto out;
	}

	if (test_copyout_rollback(display, bo.gbc_handle) != 0 ||
	    test_fd_exhaustion(display_path) != 0 ||
	    test_exporter_exit(display_path, render_path, render) != 0)
		goto out;

	if (gfx_bo_create(display, (uint64_t)page_size, "vgfx-display0",
	    GDI_EXPORT_BO_RIGHTS, &local) != 0 ||
	    gfx_bo_attach(display, local.gbc_handle, "vgfx-display0",
	    &local_attachment, &object_id) != 0 ||
	    gfx_bo_export(display, local.gbc_handle, GDI_EXPORT_BO_RIGHTS,
	    &object_id, &local_fd) != 0 ||
	    gfx_bo_import(render, 0, local_fd, &object_id, &rights,
	    &local_import) != 0) {
		(void) fprintf(stderr, "display-local sharing setup: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gfx_bo_attach(render, local_import, "vgfx-accel0", &attachment,
	    &object_id) == 0 || errno != ENOTSUP) {
		(void) fprintf(stderr, "incompatible display->accel attach "
		    "was not rejected\n");
		goto out;
	}

	if (gfx_bo_create(render, (uint64_t)page_size, "vgfx-accel0",
	    GDI_EXPORT_BO_RIGHTS, &accel) != 0 ||
	    gfx_bo_export(render, accel.gbc_handle, GDI_EXPORT_BO_RIGHTS,
	    &object_id, &accel_fd) != 0 ||
	    gfx_bo_import(display, 0, accel_fd, &object_id, &rights,
	    &accel_import) != 0) {
		(void) fprintf(stderr, "accel-local sharing setup: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gfx_bo_attach(display, accel_import, "vgfx-display0",
	    &accel_attachment, &object_id) == 0 || errno != ENOTSUP) {
		(void) fprintf(stderr, "incompatible accel->display attach "
		    "was not rejected\n");
		goto out;
	}

	limit_node = open_node(display_path);
	if (limit_node < 0 ||
	    gfx_bo_create(limit_node, GDI_BO_CLIENT_MAX_BYTES,
	    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &limit) != 0) {
		(void) fprintf(stderr, "allocation-limit setup: %s\n",
		    strerror(errno));
		goto out;
	}
	{
		gdi_ioc_bo_create_t extra;
		if (gfx_bo_create(limit_node, (uint64_t)page_size,
		    "vgfx-core0", GDI_EXPORT_BO_RIGHTS, &extra) == 0 ||
		    errno != ENOSPC) {
			(void) fprintf(stderr, "client allocation limit not "
			    "enforced\n");
			goto out;
		}
	}
	(void) gfx_bo_destroy(limit_node, limit.gbc_handle);
	limit.gbc_handle = 0;
	(void) close(limit_node);
	limit_node = -1;

	(void) printf("gate-c-bo: ok object=%u\n", bo.gbc_object_id);
	rc = EXIT_SUCCESS;

out:
	if (accel_attachment != 0)
		(void) gfx_bo_detach(display, accel_attachment);
	if (local_attachment != 0)
		(void) gfx_bo_detach(display, local_attachment);
	if (attachment != 0)
		(void) gfx_bo_detach(render, attachment);
	if (accel_import != 0)
		(void) gfx_bo_destroy(display, accel_import);
	if (local_import != 0)
		(void) gfx_bo_destroy(render, local_import);
	if (import_handle != 0)
		(void) gfx_bo_destroy(render, import_handle);
	if (alias_handle != 0)
		(void) gfx_bo_destroy(render, alias_handle);
	if (accel.gbc_handle != 0)
		(void) gfx_bo_destroy(render, accel.gbc_handle);
	if (local.gbc_handle != 0)
		(void) gfx_bo_destroy(display, local.gbc_handle);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	if (def_accel.gbc_handle != 0)
		(void) gfx_bo_destroy(render, def_accel.gbc_handle);
	if (def_disp.gbc_handle != 0)
		(void) gfx_bo_destroy(display, def_disp.gbc_handle);
	if (import_map != MAP_FAILED)
		(void) munmap(import_map, (size_t)page_size);
	if (map != MAP_FAILED)
		(void) munmap(map, (size_t)page_size * 2);
	if (limit.gbc_handle != 0 && limit_node >= 0)
		(void) gfx_bo_destroy(limit_node, limit.gbc_handle);
	if (limit_node >= 0)
		(void) close(limit_node);
	if (accel_fd >= 0)
		(void) close(accel_fd);
	if (local_fd >= 0)
		(void) close(local_fd);
	if (noimport_fd >= 0)
		(void) close(noimport_fd);
	if (alias_fd >= 0)
		(void) close(alias_fd);
	if (export_fd >= 0)
		(void) close(export_fd);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
