/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_ACCEL_H
#define	_SYS_GDI_GDI_ACCEL_H

#include <sys/types.h>
#include <sys/ioccom.h>
#include <sys/gdi/gdi_sync.h>

/*
 * Accelerator engine capabilities.  A software-scheduled engine is dispatched
 * by the core scheduling helpers; a hardware-scheduled engine relies on
 * provider/firmware scheduling and only advertises its capabilities to
 * userspace.  Not every accelerator must expose a software-scheduled engine.
 */
#define	GDI_ACCEL_MAX_ENGINES		4
#define	GDI_ENGINE_NAME_MAX		16
#define	GDI_ENGINE_CAP_SOFTWARE_SCHED	0x00000001U
#define	GDI_ENGINE_CAP_HARDWARE_SCHED	0x00000002U
#define	GDI_ENGINE_CAP_PREEMPT		0x00000004U
#define	GDI_ENGINE_CAP_USER_COMMAND	0x00000008U
#define	GDI_ENGINE_CAP_MASK		\
	(GDI_ENGINE_CAP_SOFTWARE_SCHED | GDI_ENGINE_CAP_HARDWARE_SCHED | \
	GDI_ENGINE_CAP_PREEMPT | GDI_ENGINE_CAP_USER_COMMAND)
#define	GDI_ENGINE_MAX_PRIORITIES	16U
#define	GDI_ENGINE_MAX_QUEUE_DEPTH	256U
#define	GDI_ENGINE_MAX_ACTIVE		16U

/*
 * Software scheduler aging: a continuously runnable queue gains one effective
 * priority level for every GDI_SCHED_AGING_SKIPS dispatches that pass it over,
 * up to the engine's maximum priority.  Equal effective priorities are served
 * least-recently-dispatched first.
 */
#define	GDI_SCHED_AGING_SKIPS		2U

#define	GDI_QUEUE_VERSION		1
#define	GDI_QUEUE_MAX_PER_CLIENT	16U
#define	GDI_QUEUE_MAX_GLOBAL		64U
#define	GDI_QUEUE_DEPTH_DEFAULT		0U
#define	GDI_QUEUE_FLAG_NONE		0U
#define	GDI_QUEUE_FLAGS_MASK		0U

typedef struct gdi_ioc_engine_info {
	uint32_t gei_id;
	uint32_t gei_capabilities;
	uint32_t gei_priorities;
	uint32_t gei_max_queue_depth;
	uint32_t gei_max_active;
	uint32_t gei_reserved0;
	char gei_name[GDI_ENGINE_NAME_MAX];
} gdi_ioc_engine_info_t;

typedef struct gdi_ioc_engine_query {
	uint32_t geq_size;
	uint32_t geq_version;
	uint32_t geq_count;
	uint32_t geq_reserved0;
	gdi_ioc_engine_info_t geq_engines[GDI_ACCEL_MAX_ENGINES];
	uint64_t geq_reserved1;
} gdi_ioc_engine_query_t;

typedef struct gdi_ioc_queue_create {
	uint32_t gqc_size;
	uint32_t gqc_version;
	uint32_t gqc_engine;
	uint32_t gqc_priority;
	uint32_t gqc_depth;
	uint32_t gqc_flags;
	uint32_t gqc_handle;
	uint32_t gqc_object_id;
	uint32_t gqc_reserved[2];
} gdi_ioc_queue_create_t;

typedef struct gdi_ioc_queue_query {
	uint32_t gqq_size;
	uint32_t gqq_version;
	uint32_t gqq_handle;
	uint32_t gqq_object_id;
	uint32_t gqq_engine;
	uint32_t gqq_priority;
	uint32_t gqq_depth;
	uint32_t gqq_pending;
	uint32_t gqq_reserved[2];
} gdi_ioc_queue_query_t;

typedef struct gdi_ioc_queue_destroy {
	uint32_t gqd_size;
	uint32_t gqd_version;
	uint32_t gqd_handle;
	uint32_t gqd_reserved;
} gdi_ioc_queue_destroy_t;

/*
 * Accelerator-only objects and transactions: GPU virtual address spaces
 * (VMs), jobs and role-scoped reset.  Display nodes reject these ioctls with
 * ENOTTY; display commits never require a VM or submission service.
 */
#define	GDI_VM_VERSION		1
#define	GDI_VM_MAX_VA_SIZE	(1ULL << 30)
#define	GDI_VM_MAX_MAPPINGS	64U
#define	GDI_VM_MAX_PER_CLIENT	16U
#define	GDI_VM_MAX_GLOBAL	64U

#define	GDI_VM_PROT_NONE	0x00000000U
#define	GDI_VM_PROT_READ	0x00000001U
#define	GDI_VM_PROT_WRITE	0x00000002U
#define	GDI_VM_PROT_MASK	(GDI_VM_PROT_READ | GDI_VM_PROT_WRITE)

#define	GDI_VM_BIND_NONE	0x00000000U
#define	GDI_VM_BIND_REPLACE	0x00000001U
#define	GDI_VM_BIND_FLAGS_MASK	GDI_VM_BIND_REPLACE

typedef struct gdi_ioc_vm_create {
	uint32_t gvc_size;
	uint32_t gvc_version;
	uint32_t gvc_flags;
	uint32_t gvc_handle;
	uint32_t gvc_object_id;
	uint32_t gvc_reserved0;
	uint64_t gvc_va_size;
	uint64_t gvc_reserved1;
} gdi_ioc_vm_create_t;

typedef struct gdi_ioc_vm_bind {
	uint32_t gvb_size;
	uint32_t gvb_version;
	uint32_t gvb_vm_handle;
	uint32_t gvb_bo_handle;
	uint32_t gvb_prot;
	uint32_t gvb_flags;
	uint32_t gvb_mapping_id;
	uint32_t gvb_reserved0;
	uint64_t gvb_va;
	uint64_t gvb_length;
	uint64_t gvb_reserved1;
} gdi_ioc_vm_bind_t;

typedef struct gdi_ioc_vm_unbind {
	uint32_t gvu_size;
	uint32_t gvu_version;
	uint32_t gvu_vm_handle;
	uint32_t gvu_reserved0;
	uint64_t gvu_va;
	uint64_t gvu_length;
} gdi_ioc_vm_unbind_t;

typedef struct gdi_ioc_vm_query {
	uint32_t gvq_size;
	uint32_t gvq_version;
	uint32_t gvq_handle;
	uint32_t gvq_object_id;
	uint32_t gvq_mappings;
	uint32_t gvq_reserved0;
	uint64_t gvq_va_size;
	uint64_t gvq_bound_bytes;
	uint64_t gvq_reserved1;
} gdi_ioc_vm_query_t;

typedef struct gdi_ioc_vm_destroy {
	uint32_t gvd_size;
	uint32_t gvd_version;
	uint32_t gvd_handle;
	uint32_t gvd_reserved;
} gdi_ioc_vm_destroy_t;

#define	GDI_JOB_VERSION		4
#define	GDI_JOB_MAX_DEPS	4U
#define	GDI_JOB_MAX_PER_CLIENT	32U
#define	GDI_JOB_MAX_GLOBAL	128U
#define	GDI_JOB_DELAY_MAX_NS	GDI_SYNC_DELAY_MAX_NS
#define	GDI_JOB_TIMEOUT_MAX_NS	GDI_SYNC_DELAY_MAX_NS

/*
 * User-supplied command buffer limits.  A command job identifies a command
 * buffer bound in the caller's VM; the provider validates the command stream
 * and executes it with kernel-owned engine/context setup.  The core enforces
 * the generic length/alignment and VM mapping checks; providers may reject
 * commands they cannot validate safely.
 */
#define	GDI_COMMAND_FLAG_NONE		0x00000000U
#define	GDI_COMMAND_FLAGS_MASK		GDI_COMMAND_FLAG_NONE
#define	GDI_COMMAND_MAX_LENGTH		(64U * 1024U)
#define	GDI_COMMAND_ALIGNMENT		4U

/*
 * GDI_JOB_FLAG_COMMAND marks a job whose execution source is a user-supplied
 * command buffer rather than the provider's fixed kernel-built stream.
 * GDI_JOB_FLAG_TEST_* are Gate D controlled test hooks and are never hardware
 * execution evidence.
 */
#define	GDI_JOB_FLAG_NONE		0x00000000U
#define	GDI_JOB_FLAG_TEST_DELAYED	0x00000001U
#define	GDI_JOB_FLAG_TEST_FAIL		0x00000002U
#define	GDI_JOB_FLAG_TEST_STUCK		0x00000004U
#define	GDI_JOB_FLAG_TEST_FAULT		0x00000008U
#define	GDI_JOB_FLAG_TEST_SUBMIT_FAIL	0x00000010U
#define	GDI_JOB_FLAG_COMMAND		0x00000020U
#define	GDI_JOB_FLAG_TEST_MASK		\
	(GDI_JOB_FLAG_TEST_DELAYED | GDI_JOB_FLAG_TEST_FAIL | \
	GDI_JOB_FLAG_TEST_STUCK | GDI_JOB_FLAG_TEST_FAULT | \
	GDI_JOB_FLAG_TEST_SUBMIT_FAIL)
#define	GDI_JOB_FLAGS_MASK		\
	(GDI_JOB_FLAG_TEST_MASK | GDI_JOB_FLAG_COMMAND)

#define	GDI_JOB_STATE_PENDING		1U
#define	GDI_JOB_STATE_ACTIVE		2U
#define	GDI_JOB_STATE_COMPLETED		3U
#define	GDI_JOB_STATE_ERROR		4U
#define	GDI_JOB_STATE_CANCELED		5U

/*
 * gjs_token is a caller-chosen nonzero idempotency token.  While a job handle
 * for the same open still exists, submitting the same token again returns the
 * existing job instead of accepting duplicate execution; this resolves
 * ambiguous acceptance when result copyout fails.  A destroyed handle
 * releases its token.
 */
typedef struct gdi_ioc_job_submit {
	uint32_t gjs_size;
	uint32_t gjs_version;
	uint32_t gjs_flags;
	uint32_t gjs_vm_handle;
	uint32_t gjs_bo_handle;
	uint32_t gjs_dep_count;
	uint32_t gjs_job_handle;
	uint32_t gjs_job_id;
	uint32_t gjs_fence_handle;
	uint32_t gjs_fence_id;
	uint32_t gjs_state;
	uint32_t gjs_queue_handle;
	uint64_t gjs_token;
	uint64_t gjs_signal_delay_ns;
	uint64_t gjs_timeout_ns;
	uint32_t gjs_dep_handles[GDI_JOB_MAX_DEPS];
	uint64_t gjs_dep_points[GDI_JOB_MAX_DEPS];
	uint64_t gjs_reserved1;
	/*
	 * Command-buffer submission fields (GDI_JOB_FLAG_COMMAND).
	 * The command buffer must be bound in gjs_vm_handle at gjs_cmd_va
	 * with at least read permission; gjs_cmd_bo_handle identifies the
	 * backing BO and
	 * gjs_cmd_length is the command byte length.  Fields are zero for fixed
	 * kernel-built jobs.
	 */
	uint64_t gjs_cmd_va;
	uint64_t gjs_cmd_length;
	uint64_t gjs_cmd_reserved;
	uint32_t gjs_cmd_bo_handle;
	uint32_t gjs_cmd_flags;
} gdi_ioc_job_submit_t;

typedef struct gdi_ioc_job_query {
	uint32_t gjq_size;
	uint32_t gjq_version;
	uint32_t gjq_handle;
	uint32_t gjq_job_id;
	uint32_t gjq_state;
	uint32_t gjq_reserved0;
	uint64_t gjq_token;
	uint64_t gjq_reserved1;
} gdi_ioc_job_query_t;

typedef struct gdi_ioc_job_destroy {
	uint32_t gjd_size;
	uint32_t gjd_version;
	uint32_t gjd_handle;
	uint32_t gjd_reserved;
} gdi_ioc_job_destroy_t;

typedef struct gdi_ioc_job_cancel {
	uint32_t gjc_size;
	uint32_t gjc_version;
	uint32_t gjc_handle;
	uint32_t gjc_reserved;
} gdi_ioc_job_cancel_t;

#define	GDI_RESET_VERSION	1
#define	GDI_RESET_FLAG_NONE	0x00000000U
#define	GDI_RESET_FLAG_TEST_FAIL 0x00000001U
#define	GDI_RESET_FLAGS_MASK	GDI_RESET_FLAG_TEST_FAIL

typedef struct gdi_ioc_accel_reset {
	uint32_t gar_size;
	uint32_t gar_version;
	uint32_t gar_flags;
	uint32_t gar_reserved;
} gdi_ioc_accel_reset_t;

#define	GDI_IOC_VM_CREATE	_IOWR('G', 0x40, gdi_ioc_vm_create_t)
#define	GDI_IOC_VM_BIND		_IOWR('G', 0x41, gdi_ioc_vm_bind_t)
#define	GDI_IOC_VM_UNBIND	_IOW('G', 0x42, gdi_ioc_vm_unbind_t)
#define	GDI_IOC_VM_QUERY	_IOWR('G', 0x43, gdi_ioc_vm_query_t)
#define	GDI_IOC_VM_DESTROY	_IOW('G', 0x44, gdi_ioc_vm_destroy_t)
#define	GDI_IOC_JOB_SUBMIT	_IOWR('G', 0x48, gdi_ioc_job_submit_t)
#define	GDI_IOC_JOB_QUERY	_IOWR('G', 0x49, gdi_ioc_job_query_t)
#define	GDI_IOC_JOB_DESTROY	_IOW('G', 0x4a, gdi_ioc_job_destroy_t)
#define	GDI_IOC_JOB_CANCEL	_IOW('G', 0x4d, gdi_ioc_job_cancel_t)
#define	GDI_IOC_ACCEL_RESET	_IOW('G', 0x4b, gdi_ioc_accel_reset_t)
#define	GDI_IOC_ENGINE_QUERY	_IOWR('G', 0x4c, gdi_ioc_engine_query_t)
#define	GDI_IOC_QUEUE_CREATE	_IOWR('G', 0x45, gdi_ioc_queue_create_t)
#define	GDI_IOC_QUEUE_QUERY	_IOWR('G', 0x46, gdi_ioc_queue_query_t)
#define	GDI_IOC_QUEUE_DESTROY	_IOW('G', 0x47, gdi_ioc_queue_destroy_t)

/*
 * Render-node delegation.  A delegation is a core-owned exportable token bound
 * to one accelerator provider; it is separate from display leases and never
 * grants display authority.  Active delegation handles on a render open grant
 * explicitly enumerated privileged capabilities; revoking the delegation
 * removes those capabilities from imported handles while base render-node
 * access remains.  The TELEMETRY capability is reserved for future telemetry
 * interfaces.
 */
#define	GDI_DELEGATION_VERSION		1
#define	GDI_DELEGATION_MAX_PER_CLIENT	16U
#define	GDI_DELEGATION_MAX_GLOBAL	64U
#define	GDI_DELEGATION_CAP_NONE		0U
#define	GDI_DELEGATION_CAP_RESET	0x00000001U
#define	GDI_DELEGATION_CAP_HIGH_PRIORITY	0x00000002U
#define	GDI_DELEGATION_CAP_TELEMETRY	0x00000004U
#define	GDI_DELEGATION_CAP_ALL		\
	(GDI_DELEGATION_CAP_RESET | GDI_DELEGATION_CAP_HIGH_PRIORITY | \
	GDI_DELEGATION_CAP_TELEMETRY)
#define	GDI_DELEGATION_STATE_ACTIVE	1U
#define	GDI_DELEGATION_STATE_REVOKED	2U

typedef struct gdi_ioc_delegation {
	uint32_t gdlg_size;
	uint32_t gdlg_version;
	uint32_t gdlg_caps;
	uint32_t gdlg_handle;
	uint32_t gdlg_object_id;
	uint32_t gdlg_state;
	uint32_t gdlg_reserved0;
	uint32_t gdlg_reserved1;
	uint64_t gdlg_generation;
	uint64_t gdlg_reserved2;
} gdi_ioc_delegation_t;

#define	GDI_IOC_ACCEL_DELEGATE_CREATE	_IOWR('G', 0x60, \
	    gdi_ioc_delegation_t)
#define	GDI_IOC_ACCEL_DELEGATE_QUERY	_IOWR('G', 0x61, \
	    gdi_ioc_delegation_t)
#define	GDI_IOC_ACCEL_DELEGATE_REVOKE	_IOWR('G', 0x62, \
	    gdi_ioc_delegation_t)
#define	GDI_IOC_ACCEL_DELEGATE_DESTROY	_IOW('G', 0x63, \
	    gdi_ioc_delegation_t)

#endif /* _SYS_GDI_GDI_ACCEL_H */
