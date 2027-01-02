/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate H performance measurement harness.  Runs the same metric set against
 * the synthetic vgfx providers (--perf) and live igfx hardware (--igfx-perf).
 * It reports raw latency/throughput/CPU/memory observations; synthetic and
 * hardware results are recorded separately in
 * docs/gfx/performance-baselines.md.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <libgfx.h>

#define	PH_BO_SMALL	8192ULL
#define	PH_BO_MEDIUM	(1024ULL * 1024ULL)
#define	PH_BO_BW	8192ULL
#define	PH_VM_BYTES	(4ULL * 1024ULL * 1024ULL)
#define	PH_CMD_VA	0x00200000ULL
#define	PH_DATA_VA	0x00300000ULL
#define	PH_TIMEOUT_NS	(10ULL * 1000000000ULL)
#define	PH_MAX_ENGINES	4U
#define	PH_CMD_BO_BYTES	8192ULL

#define	PH_MI_NOOP			0x00000000U
#define	PH_MI_USER_INTERRUPT		0x01000000U
#define	PH_MI_STORE_DWORD_IMM_GEN4	0x10000002U
#define	PH_MI_BATCH_BUFFER_END		0x05000000U

typedef struct ph_memory {
	uint64_t	pm_zone_peak_bytes;
	uint32_t	pm_zone_peak_bos;
	uint64_t	pm_global_peak_bytes;
	uint64_t	pm_domain_peak_bytes;
	uint64_t	pm_kstat_peak_bo_bytes;
	uint64_t	pm_zone_accounting_dropped;
	uint64_t	pm_display_event_peak;
	uint64_t	pm_display_events_dropped;
} ph_memory_t;

static uint64_t
now_ns(void)
{
	struct timespec ts;

	(void) clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec);
}

static uint64_t
cpu_ns(void)
{
	struct timespec ts;

	(void) clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
	return ((uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec);
}

static int
expect_ok(int rv, const char *what)
{
	if (rv != 0) {
		(void) fprintf(stderr, "gate-h-perf: %s: %s\n", what,
		    strerror(errno));
		return (-1);
	}
	return (0);
}

static int
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "gate-h-perf: open %s: %s\n", path,
		    strerror(errno));
	return (fd);
}

static int
cmp_u64(const void *a, const void *b)
{
	uint64_t va = *(const uint64_t *)a;
	uint64_t vb = *(const uint64_t *)b;

	return (va < vb ? -1 : va > vb ? 1 : 0);
}

static int
record_latency(const char *name, const uint64_t *samples, uint32_t n,
    uint64_t total_ns, uint64_t cpu_delta_ns, uint32_t ops_per_sample)
{
	uint64_t *sorted;
	uint64_t sum = 0;
	uint64_t min, med, p95, p99;
	double mean, throughput;
	uint32_t i;

	if (n == 0 || samples == NULL)
		return (-1);
	sorted = malloc((size_t)n * sizeof (*sorted));
	if (sorted == NULL)
		return (-1);
	for (i = 0; i < n; i++) {
		sorted[i] = samples[i];
		sum += samples[i];
	}
	qsort(sorted, n, sizeof (*sorted), cmp_u64);
	min = sorted[0];
	med = n % 2 == 0 ?
	    (sorted[n / 2 - 1] + sorted[n / 2]) / 2 : sorted[n / 2];
	p95 = sorted[((uint64_t)n * 95ULL) / 100ULL >= n ? n - 1 :
	    ((uint64_t)n * 95ULL) / 100ULL];
	p99 = sorted[((uint64_t)n * 99ULL) / 100ULL >= n ? n - 1 :
	    ((uint64_t)n * 99ULL) / 100ULL];
	mean = (double)sum / (double)n;
	throughput = total_ns > 0 ?
	    ((double)n * (double)ops_per_sample * 1000000000.0) /
	    (double)total_ns : 0.0;
	(void) printf("gate-h-perf: metric=%s n=%u min_ns=%llu median_ns=%llu "
	    "p95_ns=%llu p99_ns=%llu mean_ns=%.1f throughput_ops=%.1f "
	    "cpu_per_op_ns=%.1f\n", name, n,
	    (unsigned long long)min, (unsigned long long)med,
	    (unsigned long long)p95, (unsigned long long)p99, mean,
	    throughput, n > 0 ? (double)cpu_delta_ns /
	    ((double)n * (double)ops_per_sample) : 0.0);
	free(sorted);
	return (0);
}

static void
track_kstat(ph_memory_t *mem)
{
	kstat_ctl_t *kc;
	kstat_t *ks;
	kstat_named_t *kn;
	uint64_t v;

	kc = kstat_open();
	if (kc == NULL)
		return;
	ks = kstat_lookup(kc, "gdi", 0, "core");
	if (ks != NULL && kstat_read(kc, ks, NULL) != -1) {
		kn = kstat_data_lookup(ks, "bo_bytes");
		if (kn != NULL) {
			v = kn->value.ui64;
			if (v > mem->pm_kstat_peak_bo_bytes)
				mem->pm_kstat_peak_bo_bytes = v;
		}
		kn = kstat_data_lookup(ks, "zone_accounting_dropped");
		if (kn != NULL) {
			v = kn->value.ui64;
			if (v > mem->pm_zone_accounting_dropped)
				mem->pm_zone_accounting_dropped = v;
		}
	}
	(void) kstat_close(kc);
}

static void
track_memory(int display, int render, ph_memory_t *mem)
{
	gdi_ioc_zone_accounting_t z;
	gdi_ioc_bo_accounting_t b;

	if (gfx_zone_accounting(render, &z) == 0) {
		if (z.gza_bo_bytes > mem->pm_zone_peak_bytes)
			mem->pm_zone_peak_bytes = z.gza_bo_bytes;
		if (z.gza_bo_count > mem->pm_zone_peak_bos)
			mem->pm_zone_peak_bos = z.gza_bo_count;
	}
	if (gfx_bo_accounting(render, NULL, &b) == 0) {
		if (b.gbz_global_bytes > mem->pm_global_peak_bytes)
			mem->pm_global_peak_bytes = b.gbz_global_bytes;
		if (b.gbz_domain_bytes > mem->pm_domain_peak_bytes)
			mem->pm_domain_peak_bytes = b.gbz_domain_bytes;
	}
	if (display >= 0) {
		gdi_ioc_display_stats_t ds;

		(void) memset(&ds, 0, sizeof (ds));
		if (gfx_display_stats(display, &ds) == 0) {
			if (ds.gdst_event_queue_peak >
			    mem->pm_display_event_peak)
				mem->pm_display_event_peak =
				    ds.gdst_event_queue_peak;
			if (ds.gdst_events_dropped >
			    mem->pm_display_events_dropped)
				mem->pm_display_events_dropped =
				    ds.gdst_events_dropped;
		}
	}
	track_kstat(mem);
}

static int
perf_bo(int display, int render, uint32_t iters, uint64_t *samples,
    ph_memory_t *mem)
{
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_query_t q;
	uint64_t total, cpu_total;
	uint32_t i;
	uint32_t warm = iters / 10;

	if (warm < 1)
		warm = 1;
	if (warm > 10)
		warm = 10;
	for (i = 0; i < warm; i++) {
		if (expect_ok(gfx_bo_create(render, PH_BO_SMALL, NULL, 0,
		    &bo), "warmup BO") != 0)
			return (-1);
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	}

	/* Create latency and throughput (4 KiB, render/default domain). */
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;

		(void) memset(&bo, 0, sizeof (bo));
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_bo_create(render, PH_BO_SMALL, NULL, 0,
		    &bo), "BO create 4k") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
		if (i == 0) {
			(void) memset(&q, 0, sizeof (q));
			if (gfx_bo_query(render, bo.gbc_handle, &q) == 0)
				(void) printf("gate-h-perf: bo_domain=%s\n",
				    q.gbq_domain);
			track_memory(display, render, mem);
		}
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	}
	if (record_latency("bo_create_4k", samples, iters, total, cpu_total,
	    1) != 0)
		return (-1);

	/* Destroy latency (create outside the measured interval). */
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;

		(void) memset(&bo, 0, sizeof (bo));
		if (expect_ok(gfx_bo_create(render, PH_BO_SMALL, NULL, 0,
		    &bo), "BO create for destroy") != 0)
			return (-1);
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
		    "BO destroy 4k") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
	}
	if (record_latency("bo_destroy_4k", samples, iters, total,
	    cpu_total, 1) != 0)
		return (-1);

	/* 1 MiB allocation latency. */
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;

		(void) memset(&bo, 0, sizeof (bo));
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_bo_create(render, PH_BO_MEDIUM, NULL, 0,
		    &bo), "BO create 1m") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
		if (i == 0)
			track_memory(display, render, mem);
		(void) gfx_bo_destroy(render, bo.gbc_handle);
	}
	if (record_latency("bo_create_1m", samples, iters, total, cpu_total,
	    1) != 0)
		return (-1);

	/* Display-role default-domain allocation latency. */
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;

		(void) memset(&bo, 0, sizeof (bo));
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_bo_create(display, PH_BO_SMALL, NULL, 0,
		    &bo), "BO create display 4k") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	}
	if (record_latency("bo_create_display_4k", samples, iters, total,
	    cpu_total, 1) != 0)
		return (-1);

	/* Combined create/destroy cycle. */
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;

		(void) memset(&bo, 0, sizeof (bo));
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_bo_create(render, PH_BO_SMALL, NULL, 0,
		    &bo), "BO cycle create") != 0 ||
		    expect_ok(gfx_bo_destroy(render, bo.gbc_handle),
		    "BO cycle destroy") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
	}
	if (record_latency("bo_create_destroy_4k", samples, iters, total,
	    cpu_total, 1) != 0)
		return (-1);
	return (0);
}

static int
perf_export_attach(int display, int render, uint32_t iters,
    uint64_t *samples, ph_memory_t *mem)
{
	gdi_ioc_bo_create_t bo;
	gdi_ioc_bo_query_t q;
	uint32_t oid, rights, imported, attachment;
	uint64_t total, cpu_total;
	uint32_t i;
	uint32_t warm = iters / 10;

	if (warm < 1)
		warm = 1;
	if (warm > 10)
		warm = 10;
	(void) memset(&bo, 0, sizeof (bo));
	if (expect_ok(gfx_bo_create(render, PH_BO_SMALL, NULL, 0, &bo),
	    "export BO create") != 0)
		return (-1);
	(void) memset(&q, 0, sizeof (q));
	if (expect_ok(gfx_bo_query(render, bo.gbc_handle, &q),
	    "export BO query") != 0) {
		(void) gfx_bo_destroy(render, bo.gbc_handle);
		return (-1);
	}

	/* Export/import cycle latency. */
	for (i = 0; i < warm; i++) {
		int fd = -1;

		if (expect_ok(gfx_bo_export(render, bo.gbc_handle,
		    GDI_EXPORT_BO_RIGHTS, &oid, &fd), "warm export") != 0 ||
		    expect_ok(gfx_bo_import(render, 0, fd, &oid, &rights,
		    &imported), "warm import") != 0 ||
		    expect_ok(gfx_bo_destroy(render, imported),
		    "warm import destroy") != 0)
			return (-1);
		(void) close(fd);
	}
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;
		int fd = -1;

		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_bo_export(render, bo.gbc_handle,
		    GDI_EXPORT_BO_RIGHTS, &oid, &fd), "BO export") != 0 ||
		    expect_ok(gfx_bo_import(render, 0, fd, &oid, &rights,
		    &imported), "BO import") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
		(void) gfx_bo_destroy(render, imported);
		(void) close(fd);
	}
	if (record_latency("bo_export_import", samples, iters, total,
	    cpu_total, 1) != 0)
		return (-1);

	/* Attach/detach cycle latency. */
	for (i = 0; i < warm; i++) {
		if (expect_ok(gfx_bo_attach(render, bo.gbc_handle,
		    q.gbq_domain, &attachment, &oid), "warm attach") != 0 ||
		    expect_ok(gfx_bo_detach(render, attachment),
		    "warm detach") != 0)
			return (-1);
	}
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;

		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_bo_attach(render, bo.gbc_handle,
		    q.gbq_domain, &attachment, &oid), "BO attach") != 0 ||
		    expect_ok(gfx_bo_detach(render, attachment),
		    "BO detach") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
	}
	if (record_latency("bo_attach_detach", samples, iters, total,
	    cpu_total, 1) != 0)
		return (-1);
	(void) gfx_bo_destroy(render, bo.gbc_handle);
	(void) display;
	(void) mem;
	return (0);
}

static int
perf_sync(int render, uint32_t iters, uint64_t *samples,
    ph_memory_t *mem)
{
	gdi_ioc_sync_create_t sc;
	uint64_t total, cpu_total;
	uint32_t i;
	uint32_t warm = iters / 10;
	uint32_t delayed_iters;

	if (warm < 1)
		warm = 1;
	if (warm > 10)
		warm = 10;
	for (i = 0; i < warm; i++) {
		if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY,
		    0, 0, 0, &sc), "warm sync") != 0 ||
		    expect_ok(gfx_sync_signal(render, sc.gsc_handle, 0),
		    "warm sync signal") != 0 ||
		    expect_ok(gfx_sync_wait_one(render, sc.gsc_handle, 0, 0),
		    "warm sync wait") != 0 ||
		    expect_ok(gfx_sync_destroy(render, sc.gsc_handle),
		    "warm sync destroy") != 0)
			return (-1);
	}

	/* Binary sync create/signal/wait/destroy cycle. */
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;

		(void) memset(&sc, 0, sizeof (sc));
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY,
		    0, 0, 0, &sc), "sync create") != 0 ||
		    expect_ok(gfx_sync_signal(render, sc.gsc_handle, 0),
		    "sync signal") != 0 ||
		    expect_ok(gfx_sync_wait_one(render, sc.gsc_handle, 0, 0),
		    "sync wait") != 0 ||
		    expect_ok(gfx_sync_destroy(render, sc.gsc_handle),
		    "sync destroy") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
	}
	if (record_latency("sync_create_signal_wait", samples, iters,
	    total, cpu_total, 1) != 0)
		return (-1);

	/* Delayed fence completion scheduling latency (1 ms source). */
	delayed_iters = iters > 50 ? 50 : iters;
	total = 0;
	cpu_total = 0;
	for (i = 0; i < delayed_iters; i++) {
		uint64_t t0, t1, c0, c1;

		(void) memset(&sc, 0, sizeof (sc));
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_FENCE,
		    GDI_SYNC_FLAG_TEST_DELAYED, 0, 1000000ULL, &sc),
		    "delayed fence create") != 0 ||
		    expect_ok(gfx_sync_wait_one(render, sc.gsc_handle, 0,
		    PH_TIMEOUT_NS), "delayed fence wait") != 0 ||
		    expect_ok(gfx_sync_destroy(render, sc.gsc_handle),
		    "delayed fence destroy") != 0)
			return (-1);
		t1 = now_ns();
		c1 = cpu_ns();
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
	}
	if (record_latency("fence_delayed_1ms", samples, delayed_iters,
	    total, cpu_total, 1) != 0)
		return (-1);
	(void) mem;
	return (0);
}

static int
perf_bandwidth(int display, int render, const char *domain,
    ph_memory_t *mem)
{
	gdi_ioc_bo_create_t bo;
	volatile uint32_t *map;
	uint64_t t0, t1, wtotal = 0, rtotal = 0;
	uint32_t passes = 2000;
	uint32_t p, i;
	uint32_t sink = 0;

	(void) memset(&bo, 0, sizeof (bo));
	if (expect_ok(gfx_bo_create(display, PH_BO_BW, domain, 0, &bo),
	    "bandwidth BO create") != 0)
		return (-1);
	map = mmap(NULL, (size_t)bo.gbc_alloc_size, PROT_READ | PROT_WRITE,
	    MAP_SHARED, display, (off_t)bo.gbc_mmap_offset);
	if (map == MAP_FAILED) {
		(void) fprintf(stderr, "gate-h-perf: bandwidth mmap: %s\n",
		    strerror(errno));
		(void) gfx_bo_destroy(display, bo.gbc_handle);
		return (-1);
	}
	track_memory(display, render, mem);
	for (p = 0; p < passes; p++) {
		t0 = now_ns();
		for (i = 0; i < bo.gbc_alloc_size / sizeof (uint32_t); i++)
			map[i] = (uint32_t)(i ^ (p * 0x9e3779b9U));
		t1 = now_ns();
		wtotal += t1 - t0;
		t0 = now_ns();
		for (i = 0; i < bo.gbc_alloc_size / sizeof (uint32_t); i++)
			sink += map[i];
		t1 = now_ns();
		rtotal += t1 - t0;
	}
	(void) printf("gate-h-perf: bandwidth metric=bo_cpu_write bytes=%llu "
	    "passes=%u total_ns=%llu gbps=%.3f\n",
	    (unsigned long long)bo.gbc_alloc_size, passes,
	    (unsigned long long)wtotal,
	    wtotal > 0 ? (double)bo.gbc_alloc_size * passes / (double)wtotal :
	    0.0);
	(void) printf("gate-h-perf: bandwidth metric=bo_cpu_read bytes=%llu "
	    "passes=%u total_ns=%llu gbps=%.3f checksum=0x%x\n",
	    (unsigned long long)bo.gbc_alloc_size, passes,
	    (unsigned long long)rtotal,
	    rtotal > 0 ? (double)bo.gbc_alloc_size * passes / (double)rtotal :
	    0.0, sink);
	(void) munmap((void *)map, (size_t)bo.gbc_alloc_size);
	(void) gfx_bo_destroy(display, bo.gbc_handle);
	return (0);
}

static void
finish_job(int fd, gdi_ioc_job_submit_t *js)
{
	if (js->gjs_job_handle != 0)
		(void) gfx_job_destroy(fd, js->gjs_job_handle);
	if (js->gjs_fence_handle != 0)
		(void) gfx_sync_destroy(fd, js->gjs_fence_handle);
	(void) memset(js, 0, sizeof (*js));
}

static int
wait_job_done(int fd, gdi_ioc_job_submit_t *js, const char *what)
{
	gdi_ioc_job_query_t jq;

	if (expect_ok(gfx_sync_wait_one(fd, js->gjs_fence_handle, 0,
	    PH_TIMEOUT_NS), what) != 0)
		return (-1);
	(void) memset(&jq, 0, sizeof (jq));
	if (expect_ok(gfx_job_query(fd, js->gjs_job_handle, &jq), what) != 0)
		return (-1);
	if (jq.gjq_state != GDI_JOB_STATE_COMPLETED) {
		(void) fprintf(stderr, "gate-h-perf: %s state=%u\n", what,
		    jq.gjq_state);
		return (-1);
	}
	return (0);
}

static void
build_store_cmd(volatile uint32_t *words, uint64_t dest, uint32_t pattern)
{
	words[0] = PH_MI_NOOP;
	words[1] = PH_MI_STORE_DWORD_IMM_GEN4;
	words[2] = (uint32_t)dest;
	words[3] = (uint32_t)(dest >> 32);
	words[4] = pattern;
	words[5] = PH_MI_USER_INTERRUPT;
	words[6] = PH_MI_BATCH_BUFFER_END;
	__sync_synchronize();
}

static int
perf_jobs(int render, const char *label, uint32_t iters, uint64_t *samples,
    uint64_t *tokenp, uint32_t *qpeakp, ph_memory_t *mem)
{
	gdi_ioc_engine_query_t eq;
	gdi_ioc_queue_create_t qc;
	gdi_ioc_bo_create_t bo[PH_MAX_ENGINES];
	gdi_ioc_job_submit_t js[PH_MAX_ENGINES];
	volatile uint32_t *maps[PH_MAX_ENGINES];
	uint32_t q[PH_MAX_ENGINES];
	uint32_t count, e, i;
	uint64_t total, cpu_total;
	uint32_t warm = iters / 10;
	uint32_t per_iters, batch_iters;
	int rc = -1;

	(void) memset(&eq, 0, sizeof (eq));
	(void) memset(q, 0, sizeof (q));
	(void) memset(bo, 0, sizeof (bo));
	for (e = 0; e < PH_MAX_ENGINES; e++)
		maps[e] = MAP_FAILED;
	if (warm < 1)
		warm = 1;
	if (warm > 10)
		warm = 10;
	if (expect_ok(gfx_engine_query(render, &eq), "engine query") != 0 ||
	    eq.geq_count == 0) {
		(void) fprintf(stderr, "gate-h-perf: no accelerator engines\n");
		return (-1);
	}
	count = eq.geq_count > PH_MAX_ENGINES ? PH_MAX_ENGINES : eq.geq_count;
	for (e = 0; e < count; e++) {
		(void) memset(&qc, 0, sizeof (qc));
		if (expect_ok(gfx_queue_create(render,
		    eq.geq_engines[e].gei_id, 0, 0, &qc),
		    "queue create") != 0)
			goto out;
		q[e] = qc.gqc_handle;
		(void) memset(&bo[e], 0, sizeof (bo[e]));
		if (expect_ok(gfx_bo_create(render, PH_BO_SMALL, NULL, 0,
		    &bo[e]), "job BO create") != 0)
			goto out;
	}
	maps[0] = mmap(NULL, (size_t)bo[0].gbc_alloc_size,
	    PROT_READ | PROT_WRITE, MAP_SHARED, render,
	    (off_t)bo[0].gbc_mmap_offset);
	if (maps[0] == MAP_FAILED) {
		(void) fprintf(stderr, "gate-h-perf: job BO mmap: %s\n",
		    strerror(errno));
		goto out;
	}
	track_memory(-1, render, mem);

	/* Fixed job submit-to-completion latency. */
	for (i = 0; i < warm; i++) {
		(void) memset(&js[0], 0, sizeof (js[0]));
		js[0].gjs_queue_handle = q[0];
		js[0].gjs_bo_handle = bo[0].gbc_handle;
		js[0].gjs_token = (*tokenp)++;
		js[0].gjs_timeout_ns = PH_TIMEOUT_NS;
		if (expect_ok(gfx_job_submit(render, &js[0]),
		    "warm job submit") != 0 ||
		    wait_job_done(render, &js[0], "warm job wait") != 0)
			goto out;
		finish_job(render, &js[0]);
	}
	total = 0;
	cpu_total = 0;
	for (i = 0; i < iters; i++) {
		uint64_t t0, t1, c0, c1;
		uint32_t pattern = 0x51000000U + i;

		(void) memset(&js[0], 0, sizeof (js[0]));
		maps[0][0] = pattern;
		maps[0][1] = 0;
		__sync_synchronize();
		js[0].gjs_queue_handle = q[0];
		js[0].gjs_bo_handle = bo[0].gbc_handle;
		js[0].gjs_token = (*tokenp)++;
		js[0].gjs_timeout_ns = PH_TIMEOUT_NS;
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_job_submit(render, &js[0]),
		    "job submit") != 0 ||
		    wait_job_done(render, &js[0], "job wait") != 0) {
			finish_job(render, &js[0]);
			goto out;
		}
		t1 = now_ns();
		c1 = cpu_ns();
		if (strcmp(label, "igfx") == 0 && maps[0][1] != pattern) {
			(void) fprintf(stderr,
			    "gate-h-perf: fixed readback 0x%x expected 0x%x\n",
			    maps[0][1], pattern);
			finish_job(render, &js[0]);
			goto out;
		}
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
		finish_job(render, &js[0]);
	}
	if (record_latency("job_fixed_submit_wait", samples, iters, total,
	    cpu_total, 1) != 0)
		goto out;

	/* Per-engine fixed job latency. */
	per_iters = iters / count;
	if (per_iters < 1)
		per_iters = 1;
	for (e = 0; e < count; e++) {
		char name[64];

		total = 0;
		cpu_total = 0;
		for (i = 0; i < per_iters; i++) {
			uint64_t t0, t1, c0, c1;

			(void) memset(&js[e], 0, sizeof (js[e]));
			js[e].gjs_queue_handle = q[e];
			js[e].gjs_bo_handle = bo[e].gbc_handle;
			js[e].gjs_token = (*tokenp)++;
			js[e].gjs_timeout_ns = PH_TIMEOUT_NS;
			c0 = cpu_ns();
			t0 = now_ns();
			if (expect_ok(gfx_job_submit(render, &js[e]),
			    "engine job submit") != 0 ||
			    wait_job_done(render, &js[e],
			    "engine job wait") != 0) {
				finish_job(render, &js[e]);
				goto out;
			}
			t1 = now_ns();
			c1 = cpu_ns();
			samples[i] = t1 - t0;
			total += t1 - t0;
			cpu_total += c1 - c0;
			finish_job(render, &js[e]);
		}
		(void) snprintf(name, sizeof (name), "job_engine_%u",
		    eq.geq_engines[e].gei_id);
		if (record_latency(name, samples, per_iters, total,
		    cpu_total, 1) != 0)
			goto out;
	}

	/* Concurrent all-engine job batch. */
	batch_iters = iters > 50 ? 50 : iters;
	total = 0;
	cpu_total = 0;
	for (i = 0; i < batch_iters; i++) {
		uint64_t t0, t1, c0, c1;

		for (e = 0; e < count; e++) {
			(void) memset(&js[e], 0, sizeof (js[e]));
			js[e].gjs_queue_handle = q[e];
			js[e].gjs_bo_handle = bo[e].gbc_handle;
			js[e].gjs_token = (*tokenp)++;
			js[e].gjs_timeout_ns = PH_TIMEOUT_NS;
		}
		c0 = cpu_ns();
		t0 = now_ns();
		for (e = 0; e < count; e++) {
			if (expect_ok(gfx_job_submit(render, &js[e]),
			    "concurrent submit") != 0) {
				uint32_t k;
				for (k = 0; k < count; k++)
					finish_job(render, &js[k]);
				goto out;
			}
		}
		for (e = 0; e < count; e++) {
			gdi_ioc_queue_query_t qq;

			(void) memset(&qq, 0, sizeof (qq));
			if (gfx_queue_query(render, q[e], &qq) == 0 &&
			    qq.gqq_pending > *qpeakp)
				*qpeakp = qq.gqq_pending;
		}
		for (e = 0; e < count; e++) {
			if (wait_job_done(render, &js[e],
			    "concurrent wait") != 0) {
				uint32_t k;
				for (k = 0; k < count; k++)
					finish_job(render, &js[k]);
				goto out;
			}
		}
		t1 = now_ns();
		c1 = cpu_ns();
		for (e = 0; e < count; e++)
			finish_job(render, &js[e]);
		samples[i] = t1 - t0;
		total += t1 - t0;
		cpu_total += c1 - c0;
	}
	if (record_latency(count == 4 ? "job_concurrent_4engine" :
	    "job_concurrent_engines", samples, batch_iters, total, cpu_total,
	    count) != 0)
		goto out;

	/* Validated user command store job readback latency. */
	if ((eq.geq_engines[0].gei_capabilities &
	    GDI_ENGINE_CAP_USER_COMMAND) != 0) {
		gdi_ioc_vm_create_t vmc;
		gdi_ioc_bo_create_t cmd_bo, data_bo;
		volatile uint32_t *cmd_words = MAP_FAILED;
		volatile uint32_t *data_words = MAP_FAILED;
		gfx_command_desc_t cmd;
		uint32_t vm = 0, cmd_map = 0, data_map = 0;
		uint32_t cmd_iters = iters > 50 ? 50 : iters;
		int cmd_ok = 0;

		(void) memset(&vmc, 0, sizeof (vmc));
		(void) memset(&cmd_bo, 0, sizeof (cmd_bo));
		(void) memset(&data_bo, 0, sizeof (data_bo));
		if (expect_ok(gfx_vm_create(render, PH_VM_BYTES, &vmc),
		    "command VM create") != 0)
			goto out;
		vm = vmc.gvc_handle;
		if (expect_ok(gfx_bo_create(render, PH_CMD_BO_BYTES, NULL, 0,
		    &cmd_bo), "command BO create") != 0 ||
		    expect_ok(gfx_bo_create(render, PH_CMD_BO_BYTES, NULL, 0,
		    &data_bo), "data BO create") != 0)
			goto out_cmd;
		cmd_words = mmap(NULL, (size_t)cmd_bo.gbc_alloc_size,
		    PROT_READ | PROT_WRITE, MAP_SHARED, render,
		    (off_t)cmd_bo.gbc_mmap_offset);
		data_words = mmap(NULL, (size_t)data_bo.gbc_alloc_size,
		    PROT_READ | PROT_WRITE, MAP_SHARED, render,
		    (off_t)data_bo.gbc_mmap_offset);
		if (cmd_words == MAP_FAILED || data_words == MAP_FAILED) {
			cmd_words = MAP_FAILED;
			data_words = MAP_FAILED;
			(void) fprintf(stderr,
			    "gate-h-perf: command mmap: %s\n",
			    strerror(errno));
			goto out_cmd;
		}
		if (expect_ok(gfx_vm_bind(render, vm, cmd_bo.gbc_handle,
		    PH_CMD_VA, PH_CMD_BO_BYTES, GDI_VM_PROT_READ, 0,
		    &cmd_map), "command VM bind") != 0 ||
		    expect_ok(gfx_vm_bind(render, vm, data_bo.gbc_handle,
		    PH_DATA_VA, PH_CMD_BO_BYTES,
		    GDI_VM_PROT_READ | GDI_VM_PROT_WRITE, 0, &data_map),
		    "data VM bind") != 0)
			goto out_cmd;
		total = 0;
		cpu_total = 0;
		for (i = 0; i < cmd_iters; i++) {
			uint64_t t0, t1, c0, c1;
			uint32_t pattern = 0x61000000U + i;

			build_store_cmd(cmd_words, PH_DATA_VA, pattern);
			data_words[0] = 0;
			__sync_synchronize();
			(void) memset(&js[0], 0, sizeof (js[0]));
			(void) memset(&cmd, 0, sizeof (cmd));
			js[0].gjs_queue_handle = q[0];
			js[0].gjs_vm_handle = vm;
			js[0].gjs_token = (*tokenp)++;
			js[0].gjs_timeout_ns = PH_TIMEOUT_NS;
			cmd.gcd_bo_handle = cmd_bo.gbc_handle;
			cmd.gcd_flags = 0;
			cmd.gcd_va = PH_CMD_VA;
			cmd.gcd_length = 7U * sizeof (uint32_t);
			c0 = cpu_ns();
			t0 = now_ns();
			if (expect_ok(gfx_job_submit_command(render, &cmd,
			    &js[0]), "command submit") != 0 ||
			    wait_job_done(render, &js[0],
			    "command wait") != 0) {
				finish_job(render, &js[0]);
				goto out_cmd;
			}
			t1 = now_ns();
			c1 = cpu_ns();
			if (strcmp(label, "igfx") == 0 &&
			    data_words[0] != pattern) {
				(void) fprintf(stderr,
				    "gate-h-perf: command readback 0x%x "
				    "expected 0x%x\n", data_words[0], pattern);
				finish_job(render, &js[0]);
				goto out_cmd;
			}
			samples[i] = t1 - t0;
			total += t1 - t0;
			cpu_total += c1 - c0;
			finish_job(render, &js[0]);
		}
		if (record_latency("job_command_store", samples, cmd_iters,
		    total, cpu_total, 1) != 0)
			goto out_cmd;
		cmd_ok = 1;
out_cmd:
		if (cmd_words != MAP_FAILED)
			(void) munmap((void *)cmd_words,
			    (size_t)cmd_bo.gbc_alloc_size);
		if (data_words != MAP_FAILED)
			(void) munmap((void *)data_words,
			    (size_t)data_bo.gbc_alloc_size);
		if (vm != 0)
			(void) gfx_vm_destroy(render, vm);
		if (cmd_bo.gbc_handle != 0)
			(void) gfx_bo_destroy(render, cmd_bo.gbc_handle);
		if (data_bo.gbc_handle != 0)
			(void) gfx_bo_destroy(render, data_bo.gbc_handle);
		if (!cmd_ok)
			goto out;
	}
	rc = 0;
out:
	if (maps[0] != MAP_FAILED)
		(void) munmap((void *)maps[0], (size_t)bo[0].gbc_alloc_size);
	for (e = 0; e < count; e++) {
		if (bo[e].gbc_handle != 0)
			(void) gfx_bo_destroy(render, bo[e].gbc_handle);
		if (q[e] != 0)
			(void) gfx_queue_destroy(render, q[e]);
	}
	return (rc);
}

static uint64_t
mode_stride(uint32_t width)
{
	return (((uint64_t)width * 4ULL + 63ULL) & ~63ULL);
}

static void
init_commit(gdi_ioc_display_commit_t *c)
{
	(void) memset(c, 0, sizeof (*c));
	c->gdc_size = sizeof (*c);
	c->gdc_version = GDI_DISPLAY_VERSION;
	c->gdc_head_count = 1;
	c->gdc_plane_count = 1;
}

static void
set_primary(gdi_ioc_display_commit_t *c, uint32_t id, uint32_t mode_id,
    uint32_t bo, const gdi_display_mode_desc_t *m)
{
	gdi_display_head_state_t *h = &c->gdc_heads[0];
	gdi_display_plane_state_t *p = &c->gdc_planes[0];

	h->gdhs_head_id = id;
	h->gdhs_connector_id = id;
	h->gdhs_mode_id = mode_id;
	h->gdhs_bpc = 8;
	h->gdhs_color_space = GDI_COLOR_SPACE_RGB;
	h->gdhs_colorimetry = GDI_COLORIMETRY_BT709;
	p->gdps_plane_id = id;
	p->gdps_head_id = id;
	p->gdps_format = GDI_FORMAT_XRGB8888;
	p->gdps_flags = GDI_DISPLAY_PLANE_FLAG_PRIMARY;
	p->gdps_bo_handle = bo;
	p->gdps_mode_id = mode_id;
	p->gdps_width = m->gdmd_width;
	p->gdps_height = m->gdmd_height;
	p->gdps_dst_width = m->gdmd_width;
	p->gdps_dst_height = m->gdmd_height;
	p->gdps_stride = mode_stride(m->gdmd_width);
	p->gdps_bpc = 8;
	p->gdps_color_space = GDI_COLOR_SPACE_RGB;
	p->gdps_colorimetry = GDI_COLORIMETRY_BT709;
}

static int
perf_display(int display, int render, uint32_t iters, uint64_t *samples,
    ph_memory_t *mem)
{
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_modes_t modes;
	gdi_ioc_display_owner_t owner;
	gdi_ioc_display_commit_t c;
	gdi_ioc_display_commit_query_t cq;
	gdi_ioc_bo_create_t bo;
	gdi_display_mode_desc_t mode;
	uint32_t connector = 0;
	uint32_t prev_commit = 0, prev_cfence = 0, prev_rfence = 0;
	uint32_t commit_iters;
	uint32_t warm, i;
	uint64_t total = 0, cpu_total = 0;
	uint64_t bytes;
	int have_conn = 0;
	int rc = -1;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&modes, 0, sizeof (modes));
	(void) memset(&owner, 0, sizeof (owner));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&mode, 0, sizeof (mode));
	if (expect_ok(gfx_display_topology(display, &topo),
	    "display topology") != 0)
		return (-1);
	for (i = 0; i < topo.gdt_connector_count; i++) {
		if (topo.gdt_connectors[i].gdcd_status ==
		    GDI_DISPLAY_CONNECTOR_CONNECTED) {
			connector = topo.gdt_connectors[i].gdcd_id;
			have_conn = 1;
			break;
		}
	}
	if (!have_conn) {
		(void) fprintf(stderr, "gate-h-perf: no connected connector\n");
		return (-1);
	}
	if (expect_ok(gfx_display_modes(display, connector, &modes),
	    "display modes") != 0 || modes.gdm_count == 0) {
		(void) fprintf(stderr, "gate-h-perf: no display modes\n");
		return (-1);
	}
	mode = modes.gdm_modes[0];
	for (i = 0; i < modes.gdm_count; i++) {
		if ((modes.gdm_modes[i].gdmd_flags &
		    GDI_DISPLAY_MODE_FLAG_PREFERRED) != 0) {
			mode = modes.gdm_modes[i];
			break;
		}
	}
	bytes = mode_stride(mode.gdmd_width) * mode.gdmd_height;
	bytes = ((bytes + 4095ULL) & ~4095ULL) + 4096ULL;
	if (expect_ok(gfx_display_owner_acquire(display,
	    GDI_DISPLAY_OWNER_FLAG_NONE, &owner), "display owner") != 0)
		goto out;
	if (expect_ok(gfx_bo_create(display, bytes, "",
	    GDI_EXPORT_BO_RIGHTS, &bo), "display BO create") != 0)
		goto out;
	commit_iters = iters > 50 ? 50 : iters;
	warm = commit_iters / 10;
	if (warm < 1)
		warm = 1;
	if (warm > 5)
		warm = 5;

	for (i = 0; i < warm + commit_iters; i++) {
		uint64_t t0, t1, c0, c1;
		uint32_t cur_commit, cur_cfence, cur_rfence;

		init_commit(&c);
		set_primary(&c, connector, mode.gdmd_id, bo.gbc_handle,
		    &mode);
		c0 = cpu_ns();
		t0 = now_ns();
		if (expect_ok(gfx_display_commit(display, &c),
		    "display commit") != 0)
			goto out;
		cur_commit = c.gdc_handle;
		cur_cfence = c.gdc_completion_fence_handle;
		cur_rfence = c.gdc_release_fence_handle;
		if (expect_ok(gfx_sync_wait_one(display, cur_cfence, 0,
		    PH_TIMEOUT_NS), "display completion") != 0) {
			(void) gfx_display_commit_destroy(display, cur_commit);
			(void) gfx_sync_destroy(display, cur_cfence);
			(void) gfx_sync_destroy(display, cur_rfence);
			goto out;
		}
		t1 = now_ns();
		c1 = cpu_ns();
		(void) memset(&cq, 0, sizeof (cq));
		if (expect_ok(gfx_display_commit_query(display, cur_commit,
		    &cq), "display commit query") != 0 ||
		    cq.gdcq_state != GDI_DISPLAY_STATE_COMPLETED) {
			(void) gfx_display_commit_destroy(display, cur_commit);
			(void) gfx_sync_destroy(display, cur_cfence);
			(void) gfx_sync_destroy(display, cur_rfence);
			goto out;
		}
		if (prev_commit != 0) {
			(void) gfx_display_commit_destroy(display, prev_commit);
			(void) gfx_sync_destroy(display, prev_cfence);
			(void) gfx_sync_destroy(display, prev_rfence);
		}
		prev_commit = cur_commit;
		prev_cfence = cur_cfence;
		prev_rfence = cur_rfence;
		if (i >= warm) {
			uint32_t idx = i - warm;

			samples[idx] = t1 - t0;
			total += t1 - t0;
			cpu_total += c1 - c0;
		}
	}
	track_memory(display, render, mem);
	if (record_latency("display_commit_complete", samples, commit_iters,
	    total, cpu_total, 1) != 0)
		goto out;
	if (expect_ok(gfx_display_disable(display), "display disable") != 0)
		goto out;
	if (prev_commit != 0) {
		(void) gfx_display_commit_destroy(display, prev_commit);
		(void) gfx_sync_destroy(display, prev_cfence);
		(void) gfx_sync_destroy(display, prev_rfence);
		prev_commit = prev_cfence = prev_rfence = 0;
	}
	(void) printf("gate-h-perf: display_mode=%ux%u connector=%u\n",
	    mode.gdmd_width, mode.gdmd_height, connector);
	rc = 0;
out:
	if (display >= 0)
		(void) gfx_display_disable(display);
	if (prev_commit != 0)
		(void) gfx_display_commit_destroy(display, prev_commit);
	if (prev_cfence != 0)
		(void) gfx_sync_destroy(display, prev_cfence);
	if (prev_rfence != 0)
		(void) gfx_sync_destroy(display, prev_rfence);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(display, bo.gbc_handle);
	if (owner.gdo_caller_owner)
		(void) gfx_display_owner_release(display, &owner);
	return (rc);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] :
	    "/dev/gfx/render0";
	const char *label = argc > 3 ? argv[3] : "synthetic";
	const char *iters_env = getenv("GFX_PERF_ITERS");
	ph_memory_t mem;
	uint64_t *samples = NULL;
	uint64_t token = 1;
	uint32_t qpeak = 0;
	uint32_t iters = 100;
	uint64_t wall0, wall1, cpu0, cpu1;
	int display = -1, render = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&mem, 0, sizeof (mem));
	if (iters_env != NULL && iters_env[0] != '\0') {
		char *end = NULL;
		unsigned long v = strtoul(iters_env, &end, 10);

		if (end == NULL || *end != '\0' || v == 0 || v > 10000) {
			(void) fprintf(stderr,
			    "gate-h-perf: invalid GFX_PERF_ITERS=%s\n",
			    iters_env);
			return (EXIT_FAILURE);
		}
		iters = (uint32_t)v;
	}
	samples = calloc((size_t)iters, sizeof (*samples));
	if (samples == NULL) {
		(void) fprintf(stderr, "gate-h-perf: out of memory\n");
		return (EXIT_FAILURE);
	}
	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	wall0 = now_ns();
	cpu0 = cpu_ns();
	if (perf_bo(display, render, iters, samples, &mem) != 0 ||
	    perf_export_attach(display, render, iters, samples, &mem) != 0 ||
	    perf_sync(render, iters, samples, &mem) != 0 ||
	    perf_jobs(render, label, iters, samples, &token, &qpeak,
	    &mem) != 0 ||
	    perf_bandwidth(display, render,
	    strcmp(label, "igfx") == 0 ? NULL : "vgfx-core0", &mem) != 0 ||
	    perf_display(display, render, iters, samples, &mem) != 0) {
		(void) fprintf(stderr, "gate-h-perf: metric run failed\n");
		goto out;
	}
	wall1 = now_ns();
	cpu1 = cpu_ns();
	track_memory(display, render, &mem);
	(void) printf("gate-h-perf: summary label=%s iters=%u wall_ns=%llu "
	    "cpu_ns=%llu zone_peak_bytes=%llu zone_peak_bos=%u "
	    "global_peak_bytes=%llu domain_peak_bytes=%llu "
	    "kstat_peak_bo_bytes=%llu zone_accounting_dropped=%llu "
	    "display_event_peak=%llu display_events_dropped=%llu "
	    "queue_peak=%u\n", label, iters,
	    (unsigned long long)(wall1 - wall0),
	    (unsigned long long)(cpu1 - cpu0),
	    (unsigned long long)mem.pm_zone_peak_bytes,
	    mem.pm_zone_peak_bos,
	    (unsigned long long)mem.pm_global_peak_bytes,
	    (unsigned long long)mem.pm_domain_peak_bytes,
	    (unsigned long long)mem.pm_kstat_peak_bo_bytes,
	    (unsigned long long)mem.pm_zone_accounting_dropped,
	    (unsigned long long)mem.pm_display_event_peak,
	    (unsigned long long)mem.pm_display_events_dropped, qpeak);
	(void) printf("gate-h-perf: ok label=%s iters=%u\n", label, iters);
	rc = EXIT_SUCCESS;
out:
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	free(samples);
	return (rc);
}
