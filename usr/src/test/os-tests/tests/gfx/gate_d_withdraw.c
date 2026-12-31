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
	gfx_ioc_bo_accounting_t acct;
	gfx_ioc_vm_create_t vmc;
	gfx_ioc_vm_query_t vmq;
	gfx_ioc_bo_create_t bo;
	gfx_ioc_job_submit_t js;
	gfx_ioc_job_submit_t jd;
	gfx_ioc_job_query_t jq;
	long page_size;
	uint64_t base = 0;
	uint64_t cur = 0;
	uint32_t vm = 0;
	uint32_t map = 0;
	uint32_t job = 0;
	uint32_t job_fence = 0;
	uint32_t delayed_job = 0;
	uint32_t delayed_fence = 0;
	uint32_t newvm = 0;
	uint32_t fence = 0;
	uint32_t objid = 0;
	uint32_t imported = 0;
	uint32_t rights = 0;
	uint32_t childobj = 0;
	int display = -1;
	int render = -1;
	int newrender = -1;
	int export_fd = -1;
	int job_fence_fd = -1;
	int pid = -1;
	int pid2 = -1;
	int status;
	int rc = EXIT_FAILURE;

	(void) memset(&cre, 0, sizeof (cre));
	(void) memset(&vmc, 0, sizeof (vmc));
	(void) memset(&bo, 0, sizeof (bo));
	(void) memset(&js, 0, sizeof (js));
	(void) memset(&jd, 0, sizeof (jd));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return (EXIT_FAILURE);

	display = open_node(display_path);
	render = open_node(render_path);
	if (display < 0 || render < 0)
		goto out;
	if (gfx_bo_accounting(render, "vgfx-core0", &acct) != 0)
		goto out;
	base = acct.gbz_client_bytes;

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

	/* Job and VM bound to the same provider for quarantine checks. */
	if (gfx_bo_create(render, (uint64_t)page_size * 2, "vgfx-core0",
	    GFX_EXPORT_BO_RIGHTS, &bo) != 0 ||
	    gfx_vm_create(render, (uint64_t)page_size * 16, &vmc) != 0) {
		(void) fprintf(stderr, "vm/job setup: %s\n", strerror(errno));
		goto out;
	}
	vm = vmc.gvc_handle;
	if (gfx_vm_bind(render, vm, bo.gbc_handle, 0,
	    (uint64_t)page_size * 2, GFX_VM_PROT_READ, 0, &map) != 0) {
		(void) fprintf(stderr, "vm bind: %s\n", strerror(errno));
		goto out;
	}
	js.gjs_flags = GFX_JOB_FLAG_TEST_STUCK;
	js.gjs_vm_handle = vm;
	js.gjs_bo_handle = bo.gbc_handle;
	js.gjs_token = 77;
	if (gfx_job_submit(render, &js) != 0 ||
	    js.gjs_state != GFX_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "job submit: %s\n", strerror(errno));
		goto out;
	}
	job = js.gjs_job_handle;
	job_fence = js.gjs_fence_handle;
	jd.gjs_flags = GFX_JOB_FLAG_TEST_DELAYED;
	jd.gjs_signal_delay_ns = 300ULL * 1000ULL * 1000ULL;
	jd.gjs_token = 79;
	if (gfx_job_submit(render, &jd) != 0 ||
	    jd.gjs_state != GFX_JOB_STATE_ACTIVE) {
		(void) fprintf(stderr, "delayed job submit: %s\n",
		    strerror(errno));
		goto out;
	}
	delayed_job = jd.gjs_job_handle;
	delayed_fence = jd.gjs_fence_handle;
	if (gfx_sync_export(render, job_fence, GFX_EXPORT_FENCE_RIGHTS,
	    &objid, &job_fence_fd) != 0) {
		(void) fprintf(stderr, "export job fence: %s\n",
		    strerror(errno));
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
	pid2 = fork();
	if (pid2 == -1) {
		(void) fprintf(stderr, "fork: %s\n", strerror(errno));
		goto out;
	}
	if (pid2 == 0) {
		uint32_t h;

		if (gfx_sync_import(display, 0, job_fence_fd, &childobj,
		    &rights, &h) != 0)
			_exit(EXIT_FAILURE);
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
	if (waitpid(pid2, &status, 0) < 0 || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 42) {
		(void) fprintf(stderr,
		    "job fence waiter did not fail with EIO on withdrawal\n");
		goto out;
	}
	pid2 = -1;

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

	/* Active job terminalized; fence errored; storage still pinned. */
	if (gfx_job_query(render, job, &jq) != 0 ||
	    jq.gjq_state != GFX_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "withdrawn job was not terminalized\n");
		goto out;
	}
	if (gfx_sync_query(render, job_fence, &query) != 0 ||
	    query.gsq_status != GFX_SYNC_STATUS_ERROR) {
		(void) fprintf(stderr,
		    "withdrawn job fence did not report ERROR\n");
		goto out;
	}
	if (gfx_job_query(render, delayed_job, &jq) != 0 ||
	    jq.gjq_state != GFX_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "withdrawn delayed job was not terminalized\n");
		goto out;
	}
	if (gfx_vm_query(render, vm, &vmq) != 0 ||
	    vmq.gvq_mappings != 1 ||
	    vmq.gvq_bound_bytes != (uint64_t)page_size * 2) {
		(void) fprintf(stderr,
		    "quarantined VM query failed or lost binding\n");
		goto out;
	}
	if (gfx_vm_create(render, (uint64_t)page_size * 16, &vmc) == 0 ||
	    errno != ENXIO) {
		(void) fprintf(stderr,
		    "withdrawn role accepted a new VM\n");
		goto out;
	}
	if (gfx_vm_bind(render, vm, bo.gbc_handle,
	    (uint64_t)page_size * 4, page_size, GFX_VM_PROT_READ, 0,
	    &map) == 0 || errno != ENXIO) {
		(void) fprintf(stderr,
		    "withdrawn role accepted a new VM bind\n");
		goto out;
	}
	if (gfx_accel_reset(render, GFX_RESET_FLAG_NONE) == 0 ||
	    errno != ENXIO) {
		(void) fprintf(stderr,
		    "withdrawn role accepted a reset\n");
		goto out;
	}
	js.gjs_size = sizeof (js);
	js.gjs_version = GFX_JOB_VERSION;
	js.gjs_token = 78;
	if (ioctl(render, GFX_IOC_JOB_SUBMIT, &js) == 0 || errno != ENXIO) {
		(void) fprintf(stderr,
		    "withdrawn role accepted a new job\n");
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
	if (gfx_vm_create(newrender, (uint64_t)page_size * 16, &vmc) != 0) {
		(void) fprintf(stderr, "new provider VM create failed\n");
		goto out;
	}
	newvm = vmc.gvc_handle;
	if (gfx_vm_destroy(newrender, newvm) != 0) {
		(void) fprintf(stderr, "new provider VM destroy failed\n");
		goto out;
	}
	newvm = 0;

	/* Quarantine teardown on the old handles and accounting baseline. */
	if (gfx_vm_unbind(render, vm, 0, (uint64_t)page_size * 2) != 0 ||
	    gfx_vm_destroy(render, vm) != 0) {
		(void) fprintf(stderr, "quarantined VM teardown failed\n");
		goto out;
	}
	vm = 0;
	if (gfx_job_destroy(render, job) != 0 ||
	    gfx_sync_destroy(render, job_fence) != 0) {
		(void) fprintf(stderr, "quarantined job teardown failed\n");
		goto out;
	}
	job = 0;
	job_fence = 0;
	/* Give any stale provider timer a chance to fire and be ignored. */
	(void) usleep(400 * 1000);
	if (gfx_job_query(render, delayed_job, &jq) != 0 ||
	    jq.gjq_state != GFX_JOB_STATE_ERROR) {
		(void) fprintf(stderr,
		    "late provider timer altered withdrawn job\n");
		goto out;
	}
	if (gfx_job_destroy(render, delayed_job) != 0 ||
	    gfx_sync_destroy(render, delayed_fence) != 0) {
		(void) fprintf(stderr, "delayed job teardown failed\n");
		goto out;
	}
	delayed_job = 0;
	delayed_fence = 0;
	if (gfx_bo_destroy(render, bo.gbc_handle) != 0) {
		(void) fprintf(stderr, "quarantined BO destroy failed\n");
		goto out;
	}
	bo.gbc_handle = 0;
	if (gfx_bo_accounting(render, "vgfx-core0", &acct) != 0)
		goto out;
	cur = acct.gbz_client_bytes;
	if (cur != base) {
		(void) fprintf(stderr,
		    "withdrawn job/vm storage did not drain\n");
		goto out;
	}

	(void) printf("gate-d-withdraw: ok object=%u\n", fence);
	rc = EXIT_SUCCESS;

out:
	if (pid > 0)
		(void) waitpid(pid, &status, 0);
	if (pid2 > 0)
		(void) waitpid(pid2, &status, 0);
	if (job_fence_fd >= 0)
		(void) close(job_fence_fd);
	if (export_fd >= 0)
		(void) close(export_fd);
	if (newvm != 0)
		(void) gfx_vm_destroy(newrender, newvm);
	if (job != 0)
		(void) gfx_job_destroy(render, job);
	if (job_fence != 0)
		(void) gfx_sync_destroy(render, job_fence);
	if (delayed_job != 0)
		(void) gfx_job_destroy(render, delayed_job);
	if (delayed_fence != 0)
		(void) gfx_sync_destroy(render, delayed_fence);
	if (vm != 0)
		(void) gfx_vm_destroy(render, vm);
	if (bo.gbc_handle != 0)
		(void) gfx_bo_destroy(render, bo.gbc_handle);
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
