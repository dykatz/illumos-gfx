# GDI user command-buffer submission

This document defines the standard `gdi`/`libgfx` contract for submitting a
user-supplied GPU command buffer and the initial `igfx` adapter.  The existing
fixed kernel-built job paths remain unchanged; command jobs reuse the same
queue, dependency, fence, timeout, cancellation, reset and withdrawal
lifecycle.

## Status

Implemented, statically validated and hardware runtime-validated for the
`gate_f_igfx_command` test:

- `gdi` UAPI/provider contract (`GDI_JOB_VERSION 4`,
  `GDI_ACCEL_PROVIDER_VERSION 6`, `GDI_ACCEL_JOB_DESC_VERSION 4`).
- Core job validation, VM/BO pinning and provider command metadata.
- `libgfx` `gfx_job_submit_command()` helper.
- `igfx` adapter on `igfx-bcs0`, `igfx-rcs0`, `igfx-vcs0` and `igfx-vecs0`
  with a validated command allowlist.
- Synthetic `gate_d_command` and hardware `gate_f_igfx_command` tests wired
  into the test build and harness.

Runtime validation: an approved `./run-tests.sh --igfx` run passed (`rc=0`),
including the synthetic `gate-d-command: ok capability store reject
validation pending retry` test, the hardware
`gate-f-igfx-command: ok bcs rcs store reject readonly unmapped` test, the
full display/accelerator/combined/repeated-full/display-only cycles, and clean
host teardown.  Both `igfx-bcs0` and `igfx-rcs0` executed validated
command-buffer stores into the caller's VM and rejected invalid, out-of-VM,
read-only and unmapped command submissions.  The command test now covers
`igfx-vcs0` and `igfx-vecs0` as well; those two engines are implemented and
statically validated, with hardware validation pending.

## UAPI

A command job sets `GDI_JOB_FLAG_COMMAND` in `gjs_flags` and supplies:

- `gjs_vm_handle` — VM containing the command buffer (required),
- `gjs_queue_handle` — queue selecting the target engine (required),
- `gjs_cmd_bo_handle` — BO backing the command buffer (required),
- `gjs_cmd_va` — GPU VA where the command buffer starts,
- `gjs_cmd_length` — command byte length,
- `gjs_cmd_flags` — currently zero (`GDI_COMMAND_FLAG_NONE`),
- `gjs_cmd_reserved` — zero.

Limits: `GDI_COMMAND_MAX_LENGTH` is 64 KiB and alignment is 4 bytes.  The
command BO must be bound in the caller's VM with at least
`GDI_VM_PROT_READ`; the mapping must cover
`[gjs_cmd_va, gjs_cmd_va + gjs_cmd_length)`.  `gjs_bo_handle` remains the
optional fixed-job/data BO and may be zero for a command job.  Command jobs
cannot be combined with `GDI_JOB_FLAG_TEST_*` flags.  Non-command jobs must
leave all command fields zero.

`gdi_ioc_job_submit_t` is 160 bytes on both ILP32 and LP64; the new fields
start at offset 128 (`gjs_cmd_va`), 136 (`gjs_cmd_length`), 144
(`gjs_cmd_reserved`), 152 (`gjs_cmd_bo_handle`) and 156 (`gjs_cmd_flags`).
The ioctl command remains `GDI_IOC_JOB_SUBMIT` with size-encoded value
`0xc0a04748` (low 32 bits).

Engines advertise `GDI_ENGINE_CAP_USER_COMMAND` only when their provider path
supports validated user command buffers.  `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND`
is a separate provider opt-in from `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT`;
an unprivileged command submission is rejected with `EACCES` unless both the
engine capability and the command opt-in are present.  The fixed-job flag
never grants unprivileged command submission.

## Core contract

- Command jobs require VM, queue, command BO, nonzero aligned length and
  aligned VA.
- The core validates handle ownership, mapping coverage, read permission and
  the engine command capability before accepting the job.
- The command BO and VM are pinned for the job lifetime; active command jobs
  keep VM mapping mutation `EBUSY` through the existing VM active-job rule.
- Generic descriptor errors return `EINVAL`, bad/foreign handles `EBADF`,
  unmapped command VA/mapping `ENOENT`, missing capability `EOPNOTSUPP`,
  unprivileged denial `EACCES`, and admission exhaustion
  `ENOSPC`/`EMFILE`.
- Provider command-validation rejection terminalizes the accepted job as
  `GDI_JOB_STATE_ERROR` with an error fence; providers must not touch the
  engine before validation succeeds.
- Cancel, timeout, reset, withdrawal, token idempotency, accounting and
  exactly-once completion use the existing job lifecycle.

The provider job descriptor adds command BO id/size/kernel VA, command
mapping id, command VA/length/offset/protection/flags and a reserved field.
`gao_submit_job` remains a non-sleeping core-lock callback; providers may do
fast metadata checks there and must perform content validation before any
engine programming in their worker path.

## `libgfx`

`libgfx.h` adds:

```c
typedef struct gfx_command_desc {
	uint32_t gcd_bo_handle;
	uint32_t gcd_flags;
	uint64_t gcd_va;
	uint64_t gcd_length;
} gfx_command_desc_t;

int gfx_job_submit_command(int fd, const gfx_command_desc_t *cmd,
    gdi_ioc_job_submit_t *ent);
```

The helper fills the command fields, sets `GDI_JOB_FLAG_COMMAND`, sets the
job structure size/version and calls `gfx_job_submit()`.

## `igfx` adapter and validation policy

All four `igfx` engines (`igfx-bcs0`, `igfx-rcs0`, `igfx-vcs0` and
`igfx-vecs0`) advertise `GDI_ENGINE_CAP_USER_COMMAND`.  `igfx` also
advertises
`GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND` for the validated subset.

The initial `igfx` command path copies the validated command stream into
kernel-owned GGTT scratch, binds the caller's VM through PDP0, appends a
kernel completion store and `MI_BATCH_BUFFER_END`, and executes the batch in
the caller's PPGTT context.  It never executes the user stream from user
memory and does not retry a faulting or timing-out command job.

The initial allowlist is deliberately narrow:

- `MI_NOOP`
- `MI_USER_INTERRUPT`
- `MI_ARB_ON_OFF` (enable/disable)
- `MI_ARB_CHECK`
- `MI_STORE_DWORD_IMM_GEN4` without `MI_USE_GGTT`, with the destination
  validated inside a writable mapping of the caller's VM
- `MI_BATCH_BUFFER_END` (required; trailing bytes are ignored)

All other instructions are rejected fail-closed, including register/MMIO
writes, nested batch starts, indirect buffers, register/memory reads, blit
and 3D commands.  Broader instruction support requires extending the
validation policy and tests rather than bypassing it.

## Tests

- `gate_d_command` (synthetic): engine command capability, valid command job
  completion, token retry, command descriptor/mapping validation, provider
  rejection, dependency/cancel lifecycle and libgfx helper.
- `gate_f_igfx_command` (hardware): all four engines execute a
  command-buffer store into the caller's VM, invalid/out-of-VM/read-only
  stores fail closed without modifying memory, and unmapped command VA/flag
  validation is rejected.  BCS/RCS were hardware runtime-validated
  (`gate-f-igfx-command: ok bcs rcs store reject readonly unmapped`);
  VCS/VECS coverage is implemented and statically validated with hardware
  validation pending.

## Deferred

- Full Gen9 instruction allowlist, 3D/blit/indirect command validation.
- Multiple command buffers or explicit relocation lists.
- User-provided context images, preemption and GPU page-fault recovery.
- Concurrent execution across engines (provider still serializes execution).
- GuC-submitted command streams and firmware scheduling.
