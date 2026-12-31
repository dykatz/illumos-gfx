/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License (CDDL), version 1.0.
 * You may only use this file in accordance with the terms of version 1.0 of
 * the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate C accounting baseline: use the observable core accounting counters to
 * prove that BO storage remains charged for every export, attachment and CPU
 * mapping reference, and that all charges and counts return to their baseline
 * after those references are released.  A subsequent full client-limit
 * allocation proves the baseline was really reached.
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
get_accounting(int fd, const char *domain, gdi_ioc_bo_accounting_t *out)
{
	if (gdi_bo_accounting(fd, domain, out) != 0) {
		(void) fprintf(stderr, "BO accounting %s: %s\n", domain,
		    strerror(errno));
		return (-1);
	}
	return (0);
}

static int
same_accounting(const gdi_ioc_bo_accounting_t *a,
    const gdi_ioc_bo_accounting_t *b)
{
	return (a->gbz_client_bytes == b->gbz_client_bytes &&
	    a->gbz_domain_bytes == b->gbz_domain_bytes &&
	    a->gbz_global_bytes == b->gbz_global_bytes &&
	    a->gbz_client_handles == b->gbz_client_handles &&
	    a->gbz_client_attachments == b->gbz_client_attachments &&
	    a->gbz_domain_bos == b->gbz_domain_bos &&
	    a->gbz_domain_attachments == b->gbz_domain_attachments &&
	    a->gbz_domain_mappings == b->gbz_domain_mappings &&
	    a->gbz_global_bos == b->gbz_global_bos);
}

static void
print_accounting(const char *what, const gdi_ioc_bo_accounting_t *a)
{
	(void) fprintf(stderr,
	    "%s accounting: client-bytes=%llu domain-bytes=%llu "
	    "global-bytes=%llu handles=%u attachments=%u domain-bos=%u "
	    "domain-attachments=%u mappings=%u global-bos=%u\n",
	    what,
	    (unsigned long long)a->gbz_client_bytes,
	    (unsigned long long)a->gbz_domain_bytes,
	    (unsigned long long)a->gbz_global_bytes,
	    a->gbz_client_handles, a->gbz_client_attachments,
	    a->gbz_domain_bos, a->gbz_domain_attachments,
	    a->gbz_domain_mappings, a->gbz_global_bos);
}

static int
expect_accounting(int fd, const gdi_ioc_bo_accounting_t *want,
    const char *what)
{
	gdi_ioc_bo_accounting_t got;

	if (get_accounting(fd, want->gbz_domain, &got) != 0)
		return (-1);
	if (!same_accounting(&got, want)) {
		print_accounting(what, &got);
		return (-1);
	}
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	gdi_ioc_bo_accounting_t base;
	gdi_ioc_bo_accounting_t want;
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_create_t limit;
	void *map = MAP_FAILED;
	int display = -1;
	int export_fd = -1;
	uint32_t object_id = 0;
	uint32_t attachment = 0;
	int rc = EXIT_FAILURE;

	(void) memset(&base, 0, sizeof (base));
	(void) memset(&want, 0, sizeof (want));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&limit, 0, sizeof (limit));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	display = open_node(display_path);
	if (display < 0)
		goto out;
	if (get_accounting(display, "vgfx-core0", &base) != 0)
		goto out;

	if (gdi_bo_create(display, (uint64_t)page_size, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &bo) != 0) {
		(void) fprintf(stderr, "baseline BO create: %s\n",
		    strerror(errno));
		goto out;
	}
	want = base;
	want.gbz_client_bytes += bo.gbc_alloc_size;
	want.gbz_domain_bytes += bo.gbc_alloc_size;
	want.gbz_global_bytes += bo.gbc_alloc_size;
	want.gbz_client_handles++;
	want.gbz_domain_bos++;
	want.gbz_global_bos++;
	if (expect_accounting(display, &want, "BO create") != 0)
		goto out;

	map = mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE,
	    MAP_SHARED, display, (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		(void) fprintf(stderr, "baseline BO map: %s\n",
		    strerror(errno));
		goto out;
	}
	want.gbz_domain_mappings++;
	if (expect_accounting(display, &want, "BO map") != 0)
		goto out;

	if (gdi_bo_attach(display, bo.gbc_handle, "vgfx-core0", &attachment,
	    &object_id) != 0) {
		(void) fprintf(stderr, "baseline BO attach: %s\n",
		    strerror(errno));
		goto out;
	}
	want.gbz_client_attachments++;
	want.gbz_domain_attachments++;
	if (expect_accounting(display, &want, "BO attach") != 0)
		goto out;

	if (gdi_bo_export(display, bo.gbc_handle, GDI_EXPORT_BO_RIGHTS,
	    &object_id, &export_fd) != 0) {
		(void) fprintf(stderr, "baseline BO export: %s\n",
		    strerror(errno));
		goto out;
	}

	/*
	 * Dropping the creating handle does not release the charge while the
	 * exported FD, attachment and mapping still reference the BO.
	 */
	(void) gdi_bo_destroy(display, bo.gbc_handle);
	bo.gbc_handle = 0;
	want.gbz_client_handles--;
	if (expect_accounting(display, &want, "handle release") != 0)
		goto out;

	if (gdi_bo_detach(display, attachment) != 0) {
		(void) fprintf(stderr, "baseline BO detach: %s\n",
		    strerror(errno));
		goto out;
	}
	attachment = 0;
	want.gbz_client_attachments--;
	want.gbz_domain_attachments--;
	if (expect_accounting(display, &want, "attachment release") != 0)
		goto out;

	(void) close(export_fd);
	export_fd = -1;
	if (expect_accounting(display, &want, "export release") != 0)
		goto out;

	(void) munmap(map, (size_t)page_size);
	map = MAP_FAILED;
	if (expect_accounting(display, &base, "mapping release") != 0)
		goto out;

	/*
	 * The baseline is now proven.  A second full client-limit allocation
	 * must also succeed without hitting per-client or global limits.
	 */
	if (gdi_bo_create(display, GDI_BO_CLIENT_MAX_BYTES, "vgfx-core0",
	    GDI_EXPORT_BO_RIGHTS, &limit) != 0) {
		(void) fprintf(stderr, "full-limit BO create: %s\n",
		    strerror(errno));
		goto out;
	}
	if (limit.gbc_alloc_size != GDI_BO_CLIENT_MAX_BYTES) {
		(void) fprintf(stderr, "full-limit allocation size mismatch\n");
		goto out;
	}
	want = base;
	want.gbz_client_bytes += limit.gbc_alloc_size;
	want.gbz_domain_bytes += limit.gbc_alloc_size;
	want.gbz_global_bytes += limit.gbc_alloc_size;
	want.gbz_client_handles++;
	want.gbz_domain_bos++;
	want.gbz_global_bos++;
	if (expect_accounting(display, &want, "full-limit BO create") != 0)
		goto out;
	(void) gdi_bo_destroy(display, limit.gbc_handle);
	limit.gbc_handle = 0;
	if (expect_accounting(display, &base, "full-limit release") != 0)
		goto out;

	(void) printf("gate-c-baseline: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (map != MAP_FAILED)
		(void) munmap(map, (size_t)page_size);
	if (attachment != 0)
		(void) gdi_bo_detach(display, attachment);
	if (export_fd >= 0)
		(void) close(export_fd);
	if (bo.gbc_handle != 0)
		(void) gdi_bo_destroy(display, bo.gbc_handle);
	if (limit.gbc_handle != 0)
		(void) gdi_bo_destroy(display, limit.gbc_handle);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
