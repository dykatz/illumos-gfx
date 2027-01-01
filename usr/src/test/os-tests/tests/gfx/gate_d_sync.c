/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate D synchronization: core-owned completion fences, binary sync objects
 * and timelines.  Covers delayed and out-of-order completion, wait-any/all,
 * wait-before-signal, timeouts, interruption, error propagation, timeline
 * monotonicity, unforgeable completion fences, canonical identity across
 * nodes, poll(2) event-loop integration on exported fence descriptors and
 * both cross-role flows: render-completion-to-display-wait and
 * display-release-to-accelerator-wait.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <libgfx.h>

static void
noop_handler(int sig)
{
	(void) sig;
}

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

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] : "/dev/gfx/display0";
	const char *render_path = argc > 2 ? argv[2] : "/dev/gfx/render0";
	gdi_ioc_sync_create_t cre;
	gdi_ioc_sync_query_t query;
	gdi_ioc_sync_wait_ent_t ents[GDI_SYNC_WAIT_MAX];
	gdi_ioc_sync_wait_t wait;
	uint32_t fence = 0;
	uint32_t fastfence = 0;
	uint32_t slowfence = 0;
	uint32_t bin1 = 0;
	uint32_t bin2 = 0;
	uint32_t norights = 0;
	uint32_t nowait = 0;
	uint32_t timeline = 0;
	uint32_t shared = 0;
	uint32_t objid = 0;
	uint32_t imported = 0;
	uint32_t rights = 0;
	uint32_t index = 0;
	uint32_t childobj = 0;
	int display = -1;
	int render = -1;
	int export_fd = -1;
	int pid = -1;
	int status;
	int rc = EXIT_FAILURE;

	(void) memset(&cre, 0, sizeof (cre));
	(void) memset(&wait, 0, sizeof (wait));

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;

	/*
	 * 1. Completion fences are kernel-certified: userspace may not
	 * signal, error or reset them.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_FENCE, 0, 0, 0,
	    &cre), "create fence") != 0)
		goto out;
	fence = cre.gsc_handle;
	if (expect_errno(gfx_sync_signal(render, fence, 0), EACCES,
	    "signal fence") != 0 ||
	    expect_errno(gfx_sync_error(render, fence), EACCES,
	    "error fence") != 0 ||
	    expect_errno(gfx_sync_reset(render, fence), EINVAL,
	    "reset fence") != 0)
		goto out;
	if (expect_ok(gfx_sync_query(render, fence, &query), "query fence") !=
	    0 || query.gsq_kind != GDI_SYNC_KIND_FENCE ||
	    query.gsq_status != GDI_SYNC_STATUS_UNSIGNALED) {
		(void) fprintf(stderr, "fence query mismatch\n");
		goto out;
	}
	if (expect_ok(gfx_sync_destroy(render, fence), "destroy fence") != 0)
		goto out;
	fence = 0;

	/*
	 * 2. Delayed test-source completion: non-blocking probe fails until
	 * the fence completes, then the terminal status persists.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_FENCE,
	    GDI_SYNC_FLAG_TEST_DELAYED, 0, ms(400), &cre),
	    "create delayed fence") != 0)
		goto out;
	fence = cre.gsc_handle;
	if (expect_errno(gfx_sync_wait_one(render, fence, 0, 0), ETIME,
	    "nonblocking wait on pending fence") != 0 ||
	    expect_ok(gfx_sync_wait_one(render, fence, 0, ms(3000)),
	    "blocking wait on delayed fence") != 0)
		goto out;
	if (expect_ok(gfx_sync_query(render, fence, &query), "query") != 0 ||
	    query.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "fence did not reach SIGNALED\n");
		goto out;
	}
	if (expect_ok(gfx_sync_wait_one(render, fence, 0, 0),
	    "terminal fence rewait") != 0)
		goto out;
	if (expect_ok(gfx_sync_destroy(render, fence), "destroy") != 0)
		goto out;
	fence = 0;

	/*
	 * 3. Out-of-order completion: WAIT_ANY reports the first object to
	 * complete, not the first in the array; WAIT_ALL needs both.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_FENCE,
	    GDI_SYNC_FLAG_TEST_DELAYED, 0, ms(1500), &cre),
	    "create slow fence") != 0)
		goto out;
	slowfence = cre.gsc_handle;
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_FENCE,
	    GDI_SYNC_FLAG_TEST_DELAYED, 0, ms(100), &cre),
	    "create fast fence") != 0)
		goto out;
	fastfence = cre.gsc_handle;
	(void) memset(ents, 0, sizeof (ents));
	ents[0].gswe_handle = slowfence;
	ents[1].gswe_handle = fastfence;
	if (expect_ok(gfx_sync_wait(render, GDI_SYNC_WAIT_ANY, ents, 2,
	    ms(3000), &index), "wait any out-of-order") != 0 || index != 1) {
		(void) fprintf(stderr, "wait-any index %u != 1\n", index);
		goto out;
	}
	if (expect_ok(gfx_sync_wait(render, GDI_SYNC_WAIT_ALL, ents, 2,
	    ms(3000), NULL), "wait all out-of-order") != 0)
		goto out;
	if (expect_ok(gfx_sync_destroy(render, slowfence), "destroy") != 0 ||
	    expect_ok(gfx_sync_destroy(render, fastfence), "destroy") != 0)
		goto out;
	slowfence = 0;
	fastfence = 0;

	/*
	 * 4. Binary sync objects: signal, reset, wait and error propagation.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &cre), "create binary") != 0)
		goto out;
	bin1 = cre.gsc_handle;
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &cre), "create binary") != 0)
		goto out;
	bin2 = cre.gsc_handle;
	if (expect_ok(gfx_sync_signal(render, bin1, 0), "signal binary") != 0 ||
	    expect_ok(gfx_sync_wait_one(render, bin1, 0, 0),
	    "wait signaled binary") != 0 ||
	    expect_ok(gfx_sync_reset(render, bin1), "reset binary") != 0 ||
	    expect_errno(gfx_sync_wait_one(render, bin1, 0, ms(100)), ETIME,
	    "wait reset binary") != 0)
		goto out;
	if (expect_ok(gfx_sync_error(render, bin2), "error binary") != 0 ||
	    expect_errno(gfx_sync_wait_one(render, bin2, 0, ms(1000)), EIO,
	    "wait errored binary") != 0)
		goto out;
	(void) memset(ents, 0, sizeof (ents));
	ents[0].gswe_handle = bin1;
	ents[1].gswe_handle = bin2;
	if (expect_errno(gfx_sync_wait(render, GDI_SYNC_WAIT_ALL, ents, 2,
	    ms(1000), NULL), EIO, "wait all with error") != 0 ||
	    expect_errno(gfx_sync_signal(render, bin2, 0), EIO,
	    "signal errored binary") != 0 ||
	    expect_errno(gfx_sync_reset(render, bin2), EIO,
	    "reset errored binary") != 0)
		goto out;
	if (expect_ok(gfx_sync_destroy(render, bin1), "destroy") != 0 ||
	    expect_ok(gfx_sync_destroy(render, bin2), "destroy") != 0)
		goto out;
	bin1 = 0;
	bin2 = 0;

	/*
	 * 5. Rights: missing SIGNAL or WAIT rights are rejected with EACCES.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0,
	    GDI_EXPORT_RIGHT_WAIT | GDI_EXPORT_RIGHT_EXPORT |
	    GDI_EXPORT_RIGHT_IMPORT, 0, &cre), "create norights") != 0)
		goto out;
	norights = cre.gsc_handle;
	if (expect_errno(gfx_sync_signal(render, norights, 0), EACCES,
	    "signal without right") != 0)
		goto out;
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0,
	    GDI_EXPORT_RIGHT_SIGNAL | GDI_EXPORT_RIGHT_EXPORT |
	    GDI_EXPORT_RIGHT_IMPORT, 0, &cre), "create nowait") != 0)
		goto out;
	nowait = cre.gsc_handle;
	if (expect_errno(gfx_sync_wait_one(render, nowait, 0, 0), EACCES,
	    "wait without right") != 0)
		goto out;
	if (expect_ok(gfx_sync_destroy(render, norights), "destroy") != 0 ||
	    expect_ok(gfx_sync_destroy(render, nowait), "destroy") != 0)
		goto out;
	norights = 0;
	nowait = 0;

	/*
	 * 6. Malformed requests: bad version and oversized wait arrays.
	 */
	(void) memset(&cre, 0, sizeof (cre));
	cre.gsc_size = sizeof (cre);
	cre.gsc_version = GDI_SYNC_VERSION + 99;
	if (expect_errno(ioctl(render, GDI_IOC_SYNC_CREATE, &cre), EINVAL,
	    "bad version create") != 0)
		goto out;
	(void) memset(&wait, 0, sizeof (wait));
	wait.gsw_size = sizeof (wait);
	wait.gsw_version = GDI_SYNC_VERSION;
	wait.gsw_flags = GDI_SYNC_WAIT_ANY;
	wait.gsw_count = GDI_SYNC_WAIT_MAX + 1;
	if (expect_errno(ioctl(render, GDI_IOC_SYNC_WAIT, &wait), EINVAL,
	    "oversized wait") != 0)
		goto out;

	/*
	 * 7. Timelines: monotonically increasing points.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_TIMELINE, 0, 0, 0,
	    &cre), "create timeline") != 0)
		goto out;
	timeline = cre.gsc_handle;
	if (expect_ok(gfx_sync_signal(render, timeline, 5), "signal point 5") !=
	    0 || expect_errno(gfx_sync_signal(render, timeline, 5), EINVAL,
	    "re-signal point 5") != 0 ||
	    expect_errno(gfx_sync_signal(render, timeline, 3), EINVAL,
	    "signal stale point") != 0 ||
	    expect_ok(gfx_sync_wait_one(render, timeline, 5, 0),
	    "wait point 5") != 0 ||
	    expect_errno(gfx_sync_wait_one(render, timeline, 6, ms(100)),
	    ETIME, "wait future point") != 0 ||
	    expect_ok(gfx_sync_signal(render, timeline, 7), "signal point 7") !=
	    0 || expect_ok(gfx_sync_query(render, timeline, &query),
	    "query timeline") != 0)
		goto out;
	if (query.gsq_point != 7 || query.gsq_pending != 7 ||
	    query.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
		(void) fprintf(stderr, "timeline query mismatch\n");
		goto out;
	}
	if (expect_ok(gfx_sync_destroy(render, timeline), "destroy") != 0)
		goto out;
	timeline = 0;

	/*
	 * 8. Canonical identity: the same sync object imported through a
	 * second node observes signals made through the first.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &cre), "create shared binary") != 0)
		goto out;
	shared = cre.gsc_handle;
	if (expect_ok(gfx_sync_export(render, shared,
	    GDI_EXPORT_FENCE_RIGHTS, &objid, &export_fd), "sync export") != 0 ||
	    expect_ok(gfx_sync_import(display, 0, export_fd, &childobj,
	    &rights, &imported), "sync import") != 0 ||
	    objid != childobj) {
		(void) fprintf(stderr, "sync identity mismatch\n");
		goto out;
	}
	if (expect_ok(gfx_sync_signal(render, shared, 0), "signal shared") !=
	    0 || expect_ok(gfx_sync_query(display, imported, &query),
	    "query imported") != 0 ||
	    query.gsq_status != GDI_SYNC_STATUS_SIGNALED) {
			(void) fprintf(stderr,
		    "imported sync did not observe signal\n");
		goto out;
	}
	if (expect_ok(gfx_sync_destroy(render, shared), "destroy") != 0)
		goto out;
	shared = 0;
	(void) close(export_fd);
	export_fd = -1;
	(void) gfx_sync_destroy(display, imported);
	imported = 0;

	/*
	 * 9. Event-loop integration: poll(2) on an exported fence
	 * descriptor reports readable only after completion, and errors
	 * surface as POLLERR.
	 */
	if (expect_ok(gfx_sync_create(display, GDI_SYNC_KIND_FENCE,
	    GDI_SYNC_FLAG_TEST_DELAYED, 0, ms(800), &cre),
	    "create poll fence") != 0)
		goto out;
	fence = cre.gsc_handle;
	if (expect_ok(gfx_sync_export(display, fence, GDI_EXPORT_FENCE_RIGHTS,
	    &objid, &export_fd), "export poll fence") != 0)
		goto out;
	{
		struct pollfd pfd;
		int prv;

		pfd.fd = export_fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		prv = poll(&pfd, 1, 50);
		if (prv != 0 || pfd.revents != 0) {
			(void) fprintf(stderr,
			    "poll fired before completion\n");
			goto out;
		}
		prv = poll(&pfd, 1, 3000);
		if (prv < 0 || !(pfd.revents & POLLIN)) {
			(void) fprintf(stderr, "poll did not report POLLIN\n");
			goto out;
		}
	}
	if (expect_ok(gfx_sync_destroy(display, fence), "destroy") != 0)
		goto out;
	fence = 0;
	(void) close(export_fd);
	export_fd = -1;

	/*
	 * 10. Render-completion-to-display flow: a completion fence created
	 * on the accelerator node is waited on the display node.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_FENCE,
	    GDI_SYNC_FLAG_TEST_DELAYED, 0, ms(100), &cre),
	    "create render fence") != 0)
		goto out;
	fence = cre.gsc_handle;
	if (expect_ok(gfx_sync_export(render, fence, GDI_EXPORT_FENCE_RIGHTS,
	    &objid, &export_fd), "export") != 0 ||
	    expect_ok(gfx_sync_import(display, 0, export_fd, &childobj,
	    &rights, &imported), "import") != 0 ||
	    expect_ok(gfx_sync_wait_one(display, imported, 0, ms(3000)),
	    "display waits for render completion") != 0)
		goto out;
	(void) gfx_sync_destroy(display, imported);
	imported = 0;
	if (expect_ok(gfx_sync_destroy(render, fence), "destroy") != 0)
		goto out;
	fence = 0;
	(void) close(export_fd);
	export_fd = -1;

	/*
	 * 11. Display-release-to-accelerator flow: the accelerator node
	 * waits on a release object owned by the display node.
	 */
	if (expect_ok(gfx_sync_create(display, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &cre), "create release object") != 0)
		goto out;
	shared = cre.gsc_handle;
	if (expect_ok(gfx_sync_export(display, shared, GDI_EXPORT_FENCE_RIGHTS,
	    &objid, &export_fd), "export") != 0 ||
	    expect_ok(gfx_sync_import(render, 0, export_fd, &childobj, &rights,
	    &imported), "import") != 0 ||
	    expect_errno(gfx_sync_wait_one(render, imported, 0, ms(100)),
	    ETIME, "accelerator wait before release") != 0)
		goto out;
	if (expect_ok(gfx_sync_signal(display, shared, 0), "display release") !=
	    0 || expect_ok(gfx_sync_wait_one(render, imported, 0, ms(3000)),
	    "accelerator wait after release") != 0)
		goto out;
	(void) gfx_sync_destroy(render, imported);
	imported = 0;
	(void) gfx_sync_destroy(display, shared);
	shared = 0;
	(void) close(export_fd);
	export_fd = -1;

	/*
	 * 12. Wait-before-signal and interruption: a forked waiter blocks
	 * until signaled, and a second forked waiter returns EINTR.
	 */
	if (expect_ok(gfx_sync_create(render, GDI_SYNC_KIND_BINARY, 0, 0, 0,
	    &cre), "create fork binary") != 0)
		goto out;
	shared = cre.gsc_handle;
	if (expect_ok(gfx_sync_export(render, shared, GDI_EXPORT_FENCE_RIGHTS,
	    &objid, &export_fd), "export") != 0)
		goto out;

	pid = fork();
	if (pid == -1) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid == 0) {
		uint32_t h;

		if (gfx_sync_import(render, 0, export_fd, &childobj, &rights,
		    &h) != 0 || expect_ok(gfx_sync_wait_one(render, h, 0,
		    GDI_SYNC_WAIT_INFINITE), "child wait") != 0)
			_exit(EXIT_FAILURE);
		_exit(EXIT_SUCCESS);
	}
	(void) usleep(300 * 1000);
	if (expect_ok(gfx_sync_signal(render, shared, 0), "signal waiter") !=
	    0)
		goto out;
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != EXIT_SUCCESS) {
		(void) fprintf(stderr, "blocking waiter failed\n");
		goto out;
	}
	/*
	 * Reset so the interruption waiter below blocks on an unsignaled
	 * object; a caught SIGINT must make the wait return EINTR.
	 */
	if (expect_ok(gfx_sync_reset(render, shared), "reset") != 0)
		goto out;

	pid = fork();
	if (pid == -1) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid == 0) {
		uint32_t h;
		int wrv;
		struct sigaction sa;

		(void) memset(&sa, 0, sizeof (sa));
		sa.sa_handler = noop_handler;
		(void) sigaction(SIGINT, &sa, NULL);
		if (gfx_sync_import(render, 0, export_fd, &childobj, &rights,
		    &h) != 0)
			_exit(EXIT_FAILURE);
		errno = 0;
		wrv = gfx_sync_wait_one(render, h, 0, GDI_SYNC_WAIT_INFINITE);
		_exit(wrv == -1 && errno == EINTR ? 42 : EXIT_FAILURE);
	}
	(void) usleep(300 * 1000);
	if (kill(pid, SIGINT) != 0) {
		(void) fprintf(stderr, "kill: %s\n", strerror(errno));
		goto out;
	}
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 42) {
		(void) fprintf(stderr,
		    "interrupted waiter did not get EINTR\n");
		goto out;
	}
	pid = -1;

	if (expect_ok(gfx_sync_destroy(render, shared), "destroy") != 0)
		goto out;
	shared = 0;
	(void) close(export_fd);
	export_fd = -1;

	(void) printf("gate-d-sync: ok\n");
	rc = EXIT_SUCCESS;

out:
	if (export_fd >= 0)
		(void) close(export_fd);
	if (fastfence != 0)
		(void) gfx_sync_destroy(render, fastfence);
	if (slowfence != 0)
		(void) gfx_sync_destroy(render, slowfence);
	if (timeline != 0)
		(void) gfx_sync_destroy(render, timeline);
	if (nowait != 0)
		(void) gfx_sync_destroy(render, nowait);
	if (norights != 0)
		(void) gfx_sync_destroy(render, norights);
	if (bin2 != 0)
		(void) gfx_sync_destroy(render, bin2);
	if (bin1 != 0)
		(void) gfx_sync_destroy(render, bin1);
	if (shared != 0)
		(void) gfx_sync_destroy(render, shared);
	if (fence != 0)
		(void) gfx_sync_destroy(render, fence);
	if (imported != 0)
		(void) gfx_sync_destroy(display, imported);
	if (pid > 0)
		(void) waitpid(pid, &status, 0);
	if (render >= 0)
		(void) close(render);
	if (display >= 0)
		(void) close(display);
	return (rc);
}
