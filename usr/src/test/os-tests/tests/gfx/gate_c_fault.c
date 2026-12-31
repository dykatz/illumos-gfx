/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate C constraints and fault injection: exercise synthetic address, segment
 * and IOMMU constraints plus deterministic allocation, attachment and mapping
 * failure paths.  Every injected failure must return the documented error and
 * leave no references or accounting behind.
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
#include <sys/mman.h>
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

static int
create_bo(int fd, uint64_t bytes, const char *domain,
    gfx_ioc_bo_create_t *bo)
{
	(void) memset(bo, 0, sizeof (*bo));
	if (gfx_bo_create(fd, bytes, domain, GFX_EXPORT_BO_RIGHTS, bo) != 0)
		return (-1);
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gfx_ioc_bo_create_t bo;
	gfx_ioc_bo_create_t local;
	gfx_ioc_bo_create_t fail_attach_bo;
	gfx_ioc_bo_create_t fail_map_bo;
	gfx_ioc_bo_query_t query;
	uint32_t object_id;
	uint32_t rights;
	uint32_t imported = 0;
	uint32_t attachment = 0;
	void *map = MAP_FAILED;
	int display = -1;
	int render = -1;
	int export_fd = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&local, 0, sizeof (local));
	(void) memset(&fail_attach_bo, 0, sizeof (fail_attach_bo));
	(void) memset(&fail_map_bo, 0, sizeof (fail_map_bo));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;

	/*
	 * Address constraint: the display domain has a 16 MB address limit.
	 */
	if (create_bo(display, 32ULL * 1024ULL * 1024ULL, "vgfx-display0",
	    &local) == 0 || errno != ENOSPC) {
		(void) fprintf(stderr, "address-limit BO create was allowed\n");
		goto out;
	}
	if (create_bo(display, (uint64_t)page_size * 2, "vgfx-display0",
	    &local) != 0) {
		(void) fprintf(stderr, "display BO create: %s\n",
		    strerror(errno));
		goto out;
	}

	/*
	 * Segment constraint: display mappings are limited to one page.
	 */
	map = mmap(NULL, (size_t)page_size * 2, PROT_READ | PROT_WRITE,
	    MAP_SHARED, display, (off_t)local.gbc_mmap_offset);
	if (map != MAP_FAILED || errno != ENXIO) {
		(void) fprintf(stderr,
		    "segment-limit mapping map=%p errno=%d (%s)\n",
		    map, errno, strerror(errno));
		goto out;
	}
	map = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE,
	    MAP_SHARED, display, (off_t)local.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		(void) fprintf(stderr, "one-page display mapping failed: %s\n",
		    strerror(errno));
		goto out;
	}
	if (((unsigned char *)map)[0] != 0) {
		(void) fprintf(stderr, "display mapping was not zeroed\n");
		goto out;
	}
	(void) munmap(map, (size_t)page_size);
	map = MAP_FAILED;
	(void) gfx_bo_destroy(display, local.gbc_handle);
	local.gbc_handle = 0;

	/*
	 * IOMMU constraint: vgfx-iommu0 accepts the import capabilities but
	 * requires identity-mappable storage, which display-local BOs lack.
	 */
	if (create_bo(display, (uint64_t)page_size, "vgfx-display0",
	    &local) != 0 ||
	    gfx_bo_export(display, local.gbc_handle, GFX_EXPORT_BO_RIGHTS,
	    &object_id, &export_fd) != 0 ||
	    gfx_bo_import(render, 0, export_fd, &object_id, &rights,
	    &imported) != 0) {
		(void) fprintf(stderr, "IOMMU test setup: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gfx_bo_attach(render, imported, "vgfx-iommu0", &attachment,
	    &object_id) == 0 || errno != ENOTSUP) {
		(void) fprintf(stderr, "IOMMU constraint was not enforced\n");
		goto out;
	}
	(void) gfx_bo_destroy(render, imported);
	imported = 0;
	(void) close(export_fd);
	export_fd = -1;
	(void) gfx_bo_destroy(display, local.gbc_handle);
	local.gbc_handle = 0;

	/*
	 * Allocation failure injection must roll back charges and reservations.
	 */
	if (create_bo(display, (uint64_t)page_size, "vgfx-fail-alloc0",
	    &bo) == 0 || errno != ENOMEM) {
		(void) fprintf(stderr, "injected allocation failure missing\n");
		goto out;
	}
	if (create_bo(display, (uint64_t)page_size, "vgfx-core0",
	    &bo) != 0) {
		(void) fprintf(stderr, "post-failure BO create failed: %s\n",
		    strerror(errno));
		goto out;
	}
	(void) gfx_bo_destroy(display, bo.gbc_handle);
	bo.gbc_handle = 0;

	/*
	 * Attachment failure injection must not leave an attachment count.
	 */
	if (create_bo(display, (uint64_t)page_size, "vgfx-core0",
	    &fail_attach_bo) != 0) {
		(void) fprintf(stderr, "attach-failure BO create: %s\n",
		    strerror(errno));
		goto out;
	}
	if (gfx_bo_attach(display, fail_attach_bo.gbc_handle,
	    "vgfx-fail-attach0", &attachment, &object_id) == 0 ||
	    errno != ENOMEM) {
		(void) fprintf(stderr, "injected attach failure missing\n");
		goto out;
	}
	if (gfx_bo_query(display, fail_attach_bo.gbc_handle, &query) != 0 ||
	    query.gbq_attachments != 0) {
		(void) fprintf(stderr, "attach failure left state behind\n");
		goto out;
	}
	if (gfx_bo_attach(display, fail_attach_bo.gbc_handle,
	    "vgfx-display0", &attachment, &object_id) != 0 ||
	    gfx_bo_detach(display, attachment) != 0) {
		(void) fprintf(stderr, "attach after injection failed: %s\n",
		    strerror(errno));
		goto out;
	}
	attachment = 0;
	(void) gfx_bo_destroy(display, fail_attach_bo.gbc_handle);
	fail_attach_bo.gbc_handle = 0;

	/*
	 * Mapping failure injection must release the temporary mapping ref.
	 */
	if (create_bo(display, (uint64_t)page_size, "vgfx-fail-map0",
	    &fail_map_bo) != 0) {
		(void) fprintf(stderr, "map-failure BO create: %s\n",
		    strerror(errno));
		goto out;
	}
	map = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE,
	    MAP_SHARED, display, (off_t)fail_map_bo.gbc_mmap_offset);
	if (map != MAP_FAILED || errno != ENXIO) {
		(void) fprintf(stderr,
		    "injected mapping failure map=%p errno=%d (%s)\n",
		    map, errno, strerror(errno));
		goto out;
	}
	if (gfx_bo_query(display, fail_map_bo.gbc_handle, &query) != 0 ||
	    query.gbq_mappings != 0) {
		(void) fprintf(stderr,
		    "map failure left mapping state behind\n");
		goto out;
	}
	(void) gfx_bo_destroy(display, fail_map_bo.gbc_handle);
	fail_map_bo.gbc_handle = 0;

	(void) printf("gate-c-fault: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (map != MAP_FAILED)
		(void) munmap(map, (size_t)page_size * 2);
	if (attachment != 0)
		(void) gfx_bo_detach(display, attachment);
	if (imported != 0)
		(void) gfx_bo_destroy(render, imported);
	if (export_fd >= 0)
		(void) close(export_fd);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	if (local.gbc_handle != 0)
		(void) gfx_bo_destroy(display, local.gbc_handle);
	if (fail_attach_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, fail_attach_bo.gbc_handle);
	if (fail_map_bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, fail_map_bo.gbc_handle);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
