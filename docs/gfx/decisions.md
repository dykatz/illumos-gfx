# Gfx implementation decisions

## Status

Gate A, Gate C and Gate D (synchronization, accelerator jobs, VM bind/unbind
transactions, role-scoped reset, scheduler helpers and provider-certified
completion) are implemented and runtime-tested on illumos (`gate_d_sync`,
`gate_d_withdraw`, `gate_d_vm`, `gate_d_job`, `gate_d_sched`, `gate_d_race`).
Gate E objects (display ownership and first-class scanout) remain future work.
Physical hardware profiles are blocked in `docs/gfx/targets.md`.

The full roadmap remains in `illumos-gfx-implementation-handoff.md`. Lifetime
rationale is in `docs/gfx/lifecycle-locking.md`.

## Architecture

- Native illumos DDI/DKI only; Linux DRM is semantic reference material.
- `gfxcore` is a misc module owning provider registries, memory domains, BOs,
  mappings, sharing and accounting. `gfx` is a thin device-node shim.
- Display-controller and accelerator/submission providers are independent
  first-class roles with independent node publication and withdrawal semantics.
- Combined drivers register two role instances against one private context; the
  core still treats the roles independently.
- Cross-role work is core-mediated. No LDI peer transport, raw kernel pointers
  or PID-based identity.
- Memory domains are independently registered by the core, display provider or
  accelerator provider. They carry owner, capabilities, import mask, alignment,
  byte/address/segment limits and IOMMU capability/requirement masks.

## Node and identity rules

- `/dev/gfx/displayN` is display-controller authority; `/dev/gfx/renderN` is
  accelerator/submission authority.
- Per-open identity uses a clone identifier encoded in upper minor bits.
  Independent opens are isolated; `dup`, `fork` and descriptor passing share the
  same open-file description.
- Provider names are unique within a role; memory-domain names are globally
  unique.
- Wrong-node queries return `ENOTTY`; unknown ioctls return `ENOTTY`; missing or
  withdrawn nodes fail open/query/create/attach/export with `ENXIO`.
- The exposed UAPI revision is 4. No stable compatibility is claimed yet.

## Synchronization

- Fences, binary sync objects and timelines are core-owned. Providers report
  completion to the core; userspace never signals completion fences.
- `GFX_SYNC_KIND_FENCE` is one-shot with immutable terminal status
  (`UNSIGNALED`, `SIGNALED`, `ERROR`). `SIGNAL`, `RESET` and `ERROR` ioctls
  fail `EACCES` on fences.
- `GFX_SYNC_KIND_BINARY` is mutable: `SIGNAL` sets, `RESET` clears, `ERROR`
  terminalizes. `GFX_SYNC_KIND_TIMELINE` accepts strictly increasing signal
  points; point 0 is the initial satisfied state and re-signalling an equal or
  lower point fails `EINVAL`.
- `GFX_SYNC_WAIT` takes a bounded array (max 8) of `(handle, point)` entries
  with `WAIT_ANY` or `WAIT_ALL`, relative timeout in nanoseconds, or
  `GFX_SYNC_WAIT_INFINITE`. It is interruptible (`EINTR`), returns `ETIME` on
  timeout and `EIO` when any waited object has error status. Wait-before-signal
  is supported; `gsw_index` reports the first satisfied entry for `WAIT_ANY`.
- Synchronization objects use the same per-open handle namespace and export/
  import path as BOs, under `GFX_EXPORT_TYPE_FENCE` with the fence rights mask.
  A zero export handle retains the Gate A descriptor-only prototype path.
- Exported fence descriptors are pollable: `POLLIN` when signaled, `POLLERR`
  when errored. Event-loop waiters must hold the exported descriptor open.
- The controlled Gate D test source is `GFX_SYNC_FLAG_TEST_DELAYED`: the core
  completes a fence after a bounded delay (max 60s). This is synthetic
  completion only and must not be presented as hardware evidence. The pending
  timer holds a reference, so the fence is released when the timer fires.
- Provider withdrawal terminalizes every sync object bound to the withdrawn
  role with `ERROR`, wakes waiters and pollers, and rejects new mutations on
  that role with `ENXIO`. Quarantined objects still support query, wait and
  destroy.

## Accelerator VMs, jobs and reset

- VM, job and reset ioctls are accelerator-role only. Display nodes reject
  them with `ENOTTY`; display commits never require a VM or scheduler.
- A VM is a bounded VA space (page-aligned size, max `GFX_VM_MAX_VA_SIZE`,
  max `GFX_VM_MAX_MAPPINGS` mappings, per-client and global VM limits). A bind
  attaches a BO range at a page-aligned VA with explicit READ/WRITE rights and
  holds an explicit BO reference. Overlaps fail `EEXIST` unless
  `GFX_VM_BIND_REPLACE` atomically removes overlapped mappings first.
  Unbind removes mappings fully covered by the range (`ENOENT` if none) and
  makes the VA range immediately reusable. VM destroy releases all bindings
  and their BO references; VM handles and mappings are quarantined on
  provider withdrawal (query/unbind/destroy remain allowed, new binds fail
  `ENXIO`).
- A job submission is validated and snapshotted under the core lock: it holds
  explicit references to the optional VM, the explicit command/input BO and
  every input dependency fence (binary or timeline point). Jobs are bounded by
  `GFX_JOB_MAX_DEPS`, per-client and global job limits (`ENOSPC`).
- Each accepted job owns a core completion fence, returned as a sync handle
  and exportable across roles (render-job-completion-to-display-wait). Jobs
  wait for all dependencies before becoming active; a dependency error
  terminalizes the job and its fence with `ERROR`/`EIO`. Userspace wait
  timeouts (`ETIME`) do not reclaim active jobs: storage stays pinned until the
  job reaches a terminal state.
- `gjs_token` is a nonzero per-open idempotency token. Retrying a token while
  its job handle is live returns the existing acceptance (same job handle, job
  id and fence) instead of duplicating execution; this resolves ambiguous
  acceptance when result copyout fails after the job was linked. Destroying the
  job handle releases the token.
- `GFX_IOC_ACCEL_RESET` is role-scoped: successful reset terminalizes all
  pending and active jobs of that provider with `ERROR`; the simulated failed
  reset (`GFX_RESET_FLAG_TEST_FAIL`) returns `EIO` and leaves jobs active and
  storage pinned so failure is never mistaken for reclamation. VM bindings
  remain valid across reset; provider translation invalidation is internal.
- Accelerator provider KPI version 3 adds optional `gfx_accel_ops_t`
  callbacks. `gao_submit(priv, job_id, engine, flags, delay_ns)` is called with
  the core lock held when a job is dispatched; it must not sleep or call any
  gfx core entry point and returns 0 to accept execution or an error to
  terminalize the job with `ERROR`. `gao_cancel(priv, job_id)` is called with
  the core lock held when an active provider-dispatched job is terminalized by
  reset, withdrawal or dependency error. Providers report completion later
  through `gfx_accel_job_complete(provider, job_id, status)`, which is safe
  from thread or high-level interrupt context; late, duplicate or post-reset
  completions are ignored without changing terminal state or reclaiming
  storage early. Providers without callbacks keep the core controlled test
  completion source.
- Job execution is therefore asynchronous under provider-certified completion;
  userspace waits on the job's completion fence or queries job state rather
  than expecting immediate completion from submission.
- Controlled Gate D test execution flags (`GFX_JOB_FLAG_TEST_DELAYED`,
  `TEST_FAIL`, `TEST_STUCK`) are interpreted by the vgfx provider callback to
  stand in for hardware execution and are not hardware evidence.

## Accelerator engines, queues and scheduler helpers

- Accelerator providers register engine descriptors (`gfx_engine_desc_t`,
  provider KPI version 2): engine id/name, capability mask (software-scheduled,
  hardware-scheduled, preemptible), priority levels, max queue depth and max
  active jobs.  The core validates and copies them at registration.  Display
  providers have no engines.  Not every accelerator must expose a
  software-scheduled engine; hardware-scheduled engines advertise capabilities
  and are not serialized by the core helper.
- `GFX_IOC_ENGINE_QUERY` returns the provider's engine descriptors to userspace
  (accelerator nodes only; `ENOTTY` on display).
- `GFX_IOC_QUEUE_CREATE` creates an accelerator queue bound to one engine with
  a priority in `[0, priorities)` and a depth up to the engine maximum (0
  selects the maximum).  Queues are per-open objects with canonical ids,
  bounded per client and globally (`ENOSPC`).  Unknown engines return `ENOENT`;
  out-of-range priority/depth return `EINVAL`.
- Queue ordering is the advertised in-order software-scheduled contract: only
  the oldest non-terminal job in a queue may become active, and it must have
  all dependencies satisfied.  A runnable queue head is dispatched when the
  engine has fewer than `max_active` active queued jobs.
- Among runnable queues on one engine, the highest effective priority is
  selected.  Effective priority is `min(priority + skips /
  GFX_SCHED_AGING_SKIPS, priorities - 1)`; skipped runnable queues gain a level
  every `GFX_SCHED_AGING_SKIPS` dispatches, and equal effective priorities are
  served least-recently-dispatched first.  This bounds starvation.
- Job submission with `gjs_queue_handle == 0` keeps the direct synthetic
  submission path (no engine serialization).  A nonzero queue handle must
  belong to the submitting open (`EBADF` otherwise) and the queue's accepted
  non-terminal jobs must be below its depth (`ENOSPC`).
- Destroying a queue handle detaches it: accepted jobs continue to a terminal
  state and the queue record is freed when the last job reference drops.
  Queues are quarantined on provider withdrawal (query/destroy allowed, new
  submission fails `ENXIO`).

## Exported objects and BOs

- Exportable prototype types are BOs plus descriptor-only fence/lease
  prototypes. Exports are private core file descriptions with validated rights,
  not raw IDs, devfs nodes or LDI handles.
- BO identity is canonical. Repeated export/import references the same core BO
  and accounting charge.
- Export returns an atomic close-on-exec FD. Reservation, installation,
  publication and rollback survive descriptor-allocation and copyout failure.
- BO storage uses zero-filled `ddi_umem_alloc`, and is charged to the global
  pool, creating client and memory domain until the final reference drops.
  Prototype limits are `GFX_BO_MAX_BYTES` and `GFX_BO_CLIENT_MAX_BYTES`, plus
  each domain's `gmd_max_bytes`.
- `GFX_IOC_BO_ACCOUNTING` exposes global, creating-client and per-domain
  byte/count baselines for diagnostics and tests.
- CPU mappings use `devmap`. The mmap offset encodes the per-open handle in the
  high 32 bits and a page-aligned BO offset in the low 32 bits. 32-bit consumers
  must use `_FILE_OFFSET_BITS=64`.
- Attachments bind a BO to the provider role and target domain. Same-domain
  attachments are valid; cross-domain attachments require compatible import
  capabilities and IOMMU requirements.
- `GFX_BO_ATTACH_SYNTHETIC_SCANOUT` and `GFX_BO_ATTACH_SYNTHETIC_JOB` are Gate C
  role-checked stand-ins for first-class scanout/job objects. They use the same
  reference and quarantine path but are not the final Gate D/E ABI.

## Withdrawal and quarantine

- Provider and domain withdrawal remove active lookup and node publication
  immediately.
- Opens, exports, BOs, mappings, attachments and synthetic scanout/job
  references pin the affected provider/domain metadata until final release.
- Withdrawn roles reject new operations; quarantined objects continue to support
  safe query/detach/destroy/unmap and mapping access until drained.

## Pinned UAPI errors

- Invalid BO handle: `EBADF`
- Unknown domain/attachment: `ENOENT`
- Rights failure: `EACCES`
- Accounting/address limit: `ENOSPC`
- Malformed UAPI: `EINVAL`
- Copy fault with rollback: `EFAULT`
- Incompatible attachment: `ENOTSUP`
- Withdrawn provider/node operation: `ENXIO`
- Synchronization wait timeout: `ETIME`
- Synchronization wait interrupted: `EINTR`
- Synchronization object terminal error: `EIO`
- Userspace signal/error of a completion fence: `EACCES`
- Overlapping VM bind without replace: `EEXIST`
- Unbind with no matching mapping: `ENOENT`
- VM/job/mapping admission limit: `ENOSPC`
- Simulated failed accelerator reset: `EIO`
- Unknown accelerator engine: `ENOENT`
- Queue depth or queue admission limit: `ENOSPC`
