# Gfx implementation decisions

## Status

Gates A–E synthetic framework contracts are implemented and runtime-tested on
illumos: role-specific nodes/registries, exported FDs, BO/mapping/sharing and
withdrawal, synchronization, jobs/VM transactions/scheduler helpers, display
ownership/commits/events, split-provider topologies, leases and delegation.

Gate F has partial hardware validation on the selected Intel `igfx` target
(Kaby Lake HD Graphics 630, `8086:5912`; see `docs/gfx/targets.md` and
`docs/gfx/igfx-kabylake-feasibility.md`). Remaining work is tracked in
`illumos-gfx-implementation-handoff.md` section 11. NVIDIA, VirtualBox and ARM
targets remain BLOCKED on hardware/configuration selection. Gate G is blocked
on pinned external userspace integration repositories; Gate H operational
acceptance and Gate I ABI stabilization remain open.

## Architecture

- Native illumos DDI/DKI only; Linux DRM is semantic reference material.
- `gdi` (graphics driver interface) is a misc module owning provider
  registries, memory domains, BOs,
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
- `GDI_UAPI_VERSION` is 4; no stable compatibility is claimed yet.

## Synchronization

- Fences, binary sync objects and timelines are core-owned. Providers report
  completion to the core; userspace never signals completion fences.
- `GDI_SYNC_KIND_FENCE` is one-shot with immutable terminal status
  (`UNSIGNALED`, `SIGNALED`, `ERROR`). `SIGNAL`, `RESET` and `ERROR` ioctls
  fail `EACCES` on fences. Provider withdrawal errors bound sync objects but
  never overwrites an already-signaled completion fence.
- `GDI_SYNC_KIND_BINARY` is mutable: `SIGNAL` sets, `RESET` clears, `ERROR`
  terminalizes. `GDI_SYNC_KIND_TIMELINE` accepts strictly increasing signal
  points; point 0 is the initial satisfied state and re-signalling an equal or
  lower point fails `EINVAL`.
- `GDI_SYNC_WAIT` takes a bounded array (max 8) of `(handle, point)` entries
  with `WAIT_ANY` or `WAIT_ALL`, relative timeout in nanoseconds, or
  `GDI_SYNC_WAIT_INFINITE`. It is interruptible (`EINTR`), returns `ETIME` on
  timeout and `EIO` when any waited object has error status. Wait-before-signal
  is supported; `gsw_index` reports the first satisfied entry for `WAIT_ANY`.
- Synchronization objects use the same per-open handle namespace and export/
  import path as BOs, under `GDI_EXPORT_TYPE_FENCE` with the fence rights mask.
  A zero export handle retains the Gate A descriptor-only prototype path.
- Exported fence descriptors are pollable: `POLLIN` when signaled, `POLLERR`
  when errored. Event-loop waiters must hold the exported descriptor open.
- The controlled Gate D test source is `GDI_SYNC_FLAG_TEST_DELAYED`: the core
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
- A VM is a bounded VA space (page-aligned size, max `GDI_VM_MAX_VA_SIZE`,
  max `GDI_VM_MAX_MAPPINGS` mappings, per-client and global VM limits). A bind
  attaches a BO range at a page-aligned VA with explicit READ/WRITE rights and
  holds an explicit BO reference. Overlaps fail `EEXIST` unless
  `GDI_VM_BIND_REPLACE` atomically removes overlapped mappings first.
  Unbind removes mappings fully covered by the range (`ENOENT` if none) and
  makes the VA range immediately reusable. VM destroy releases all bindings
  and their BO references; VM handles and mappings are quarantined on
  provider withdrawal (query/unbind/destroy remain allowed, new binds fail
  `ENXIO`).
- A job submission is validated and snapshotted under the core lock: it holds
  explicit references to the optional VM, the explicit command/input BO and
  every input dependency fence (binary or timeline point). Jobs are bounded by
  `GDI_JOB_MAX_DEPS`, per-client and global job limits (`ENOSPC`).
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
- `GDI_IOC_ACCEL_RESET` is role-scoped and requires an active delegation with
  `GDI_DELEGATION_CAP_RESET` (`EACCES` otherwise): successful reset
  terminalizes all pending and active jobs of that provider with `ERROR`; the
  simulated failed reset (`GDI_RESET_FLAG_TEST_FAIL`) returns `EIO` and leaves
  jobs active and storage pinned so failure is never mistaken for reclamation.
  VM bindings remain valid across reset; provider translation invalidation is
  internal.
- Accelerator provider KPI version 4 adds `gdi_accel_job_desc_t` and
  `gao_submit_job(priv, desc)` to `gdi_accel_ops_t` (ops version 2). The core
  passes a size/version-tagged descriptor containing the job id, engine,
  flags, optional job BO id/size/kernel virtual address and optional VM id
  while holding the core lock. `gao_submit_job` is preferred when non-NULL;
  the older `gao_submit(priv, job_id, engine, flags, delay_ns)` remains a
  fallback. Submission callbacks must not sleep or call any gfx core entry
  point and return 0 to accept execution or an error to terminalize the job
  with `ERROR`. `gao_cancel(priv, job_id)` is called with the core lock held
  when an active provider-dispatched job is terminalized by reset, withdrawal
  or dependency error. Providers report completion later through
  `gdi_accel_job_complete(provider, job_id, status)`, which is safe from
  thread or high-level interrupt context; late, duplicate or post-reset
  completions are ignored without changing terminal state or reclaiming
  storage early. Providers without callbacks keep the core controlled test
  completion source. `igfx` uses `gao_submit_job` on a single-thread taskq and
  completes jobs through the Gen9 GT/BCS MSI user interrupt (fixed fallback);
  the high-level handler only acknowledges GT IIR and dispatches a taskq, and
  job waits use `cv_reltimedwait`. Gen8/9 ELSP submission writes both ports
  (empty port 1 then port 0 descriptor) and flushes scratch DMA with
  `DDI_DMA_SYNC_FORDEV`; core BO binding uses a multi-cookie DMA attribute and
  the 64-bit `dmac_laddress`. Block-capable MSI vectors use
  `ddi_intr_block_enable`.
- Job execution is therefore asynchronous under provider-certified completion;
  userspace waits on the job's completion fence or queries job state rather
  than expecting immediate completion from submission.
- Controlled Gate D test execution flags (`GDI_JOB_FLAG_TEST_DELAYED`,
  `TEST_FAIL`, `TEST_STUCK`) are interpreted by the vgfx provider callback to
  stand in for hardware execution and are not hardware evidence.

## Accelerator engines, queues and scheduler helpers

- Accelerator providers register engine descriptors (`gdi_engine_desc_t`,
  provider KPI version 2): engine id/name, capability mask (software-scheduled,
  hardware-scheduled, preemptible), priority levels, max queue depth and max
  active jobs.  The core validates and copies them at registration.  Display
  providers have no engines.  Not every accelerator must expose a
  software-scheduled engine; hardware-scheduled engines advertise capabilities
  and are not serialized by the core helper.
- `GDI_IOC_ENGINE_QUERY` returns the provider's engine descriptors to userspace
  (accelerator nodes only; `ENOTTY` on display).
- `GDI_IOC_QUEUE_CREATE` creates an accelerator queue bound to one engine with
  a priority in `[0, priorities)` and a depth up to the engine maximum (0
  selects the maximum). Priority above 0 requires an active delegation with
  `GDI_DELEGATION_CAP_HIGH_PRIORITY` (`EACCES` otherwise).  Queues are per-open objects with canonical ids,
  bounded per client and globally (`ENOSPC`).  Unknown engines return `ENOENT`;
  out-of-range priority/depth return `EINVAL`.
- Queue ordering is the advertised in-order software-scheduled contract: only
  the oldest non-terminal job in a queue may become active, and it must have
  all dependencies satisfied.  A runnable queue head is dispatched when the
  engine has fewer than `max_active` active queued jobs.
- Among runnable queues on one engine, the highest effective priority is
  selected.  Effective priority is `min(priority + skips /
  GDI_SCHED_AGING_SKIPS, priorities - 1)`; skipped runnable queues gain a level
  every `GDI_SCHED_AGING_SKIPS` dispatches, and equal effective priorities are
  served least-recently-dispatched first.  This bounds starvation.
- Job submission with `gjs_queue_handle == 0` keeps the direct synthetic
  submission path (no engine serialization).  A nonzero queue handle must
  belong to the submitting open (`EBADF` otherwise) and the queue's accepted
  non-terminal jobs must be below its depth (`ENOSPC`).
- Destroying a queue handle detaches it: accepted jobs continue to a terminal
  state and the queue record is freed when the last job reference drops.
  Queues are quarantined on provider withdrawal (query/destroy allowed, new
  submission fails `ENXIO`).

## Display ownership, commits and events (Gate E)

- Display providers register topology descriptors (connectors, heads, planes)
  and display callbacks (`gdi_display_ops_t`, provider KPI version 3, which
  adds the core-owned BO kernel mapping to validated plane state for
  scanout programming).
  Descriptors are validated and copied at registration; the topology snapshot
  ioctl returns them with a membership generation that changes on display
  provider registration/withdrawal. Display nodes reject accelerator-only
  ioctls and render nodes reject display-only ioctls with `ENOTTY`.
- Display ownership is exclusive per display provider and tied to the open
  file description. Acquiring while another open owns fails `EBUSY` unless
  `GDI_DISPLAY_OWNER_FLAG_REVOKE` is set, which performs an explicit
  revocation/handoff. Ownership changes increment the ownership generation,
  emit `OWNER_CHANGED` events and release active scanout (cancelling pending
  commits). Closing the owner open releases ownership automatically.
- Commits are atomic transactions over one or more plane states. Core
  validates handles, rights, topology ids, single-bit formats, dimensions,
  stride alignment, overflow-safe buffer bounds and memory-domain/IOMMU
  compatibility before invoking provider validation. Malformed fields or
  mismatched plane/head pairs return `EINVAL`; unknown plane/head ids return
  `ENOENT`; invalid handles return `EBADF`; missing READ rights or non-owner
  submission return `EACCES`; unsupported formats or incompatible domains
  return `ENOTSUP`; geometry/size constraints return `ENOSPC`.
- `GDI_DISPLAY_COMMIT_FLAG_VALIDATE` validates without creating objects or
  changing scanout. `BLOCKING` waits for input dependencies before acceptance
  and returns `ETIME`/`EINTR`/`EIO` without creating a commit on failure.
  Nonblocking commits return `PENDING` (dependencies) or `ACTIVE` (provider
  programming) with core completion and scanout-release fence handles.
- Each commit holds explicit BO, dependency sync, provider and fence
  references. Provider callbacks are invoked under the core lock and must not
  sleep or call core entry points; completion is reported through
  `gdi_display_commit_complete()`, which is safe from thread or high-level
  interrupt context and ignores late, duplicate or post-reset completions.
- On successful completion the committed plane state becomes active scanout:
  the new BO is pinned and the previous scanout's release fence is signaled.
  The release fence of the committed buffer remains unsignaled until that
  buffer is superseded, explicitly disabled, reset or withdrawn. A failed
  commit after provider programming begins errors both its completion and
  release fences and leaves previous scanout intact.
- `GDI_IOC_DISPLAY_DISABLE` explicitly stops scanout and releases its BO after
  signalling the release fence. `GDI_IOC_DISPLAY_SET_POWER` off stops scanout,
  cancels pending/active commits and rejects new commits with `EIO` until
  powered on. `GDI_IOC_DISPLAY_RESET` with `TEST_FAIL` returns `EIO` without
  changing commits or scanout; successful reset terminalizes commits and
  releases scanout. Controlled `TEST_DELAYED`/`TEST_FAIL`/`TEST_STUCK` commit
  flags are synthetic and not hardware evidence.
- Display events use framed records with size, version, type, per-open
  monotonic sequence and `gethrtime` timestamps. Queues are bounded per open
  (`GDI_DISPLAY_EVENT_QUEUE_MAX`); overflow drops new events, increments the
  dropped counter and leaves sequence gaps for recovery. Reads are
  nonblocking and drain up to 16 records; the display node is pollable with
  `POLLIN` for queued events and `POLLERR` after provider withdrawal. Provider
  withdrawal terminalizes commits, releases scanout, clears ownership and
  posts `OWNER_CHANGED`/`DISPLAY_LOST` events.
- Display role counters are exposed through `GDI_IOC_DISPLAY_STATS` (version
  1, `gdi_ioc_display_stats_t`, `libgfx` `gfx_display_stats()`): topology
  generation, owner/power/scanout state, reset count, pending/active commits,
  commits created/completed/failed, power-off count, revoked leases, dropped
  events and event-queue high-water mark. No kernel pointers or client
  identities are exposed.
- Display support is capability-driven: the canonical core contract supports
  the full topology/commit model, and providers advertise only combinations
  backed by implemented hardware paths. Unsupported formats, geometry/scaling
  constraints, disconnected connectors and unavailable resources fail closed
  with pinned errors (`ENOTSUP`/`ENOSPC`/`ENXIO`) rather than placeholder
  successes.

## Split-provider topology (Gate E)

- Synthetic providers are available in both required topologies: the combined
  `vgfx` module registers display and accelerator roles against one private
  context (`display0`/`render0`), while `vgfxd` and `vgfxa` are separate
  display-only and accelerator-only modules (`display1`/`render1`) with
  distinct provider names, memory-domain namespaces and independent module
  lifetimes. The role-specific modules reuse the synthetic provider
  implementation with compile-time role/prefix selection; the core still sees
  ordinary independent role providers.
- Provider registration allocates role instances independently, so split
  providers attach in either order (display before accelerator or accelerator
  before display) and withdraw independently. Software rendering on the
  display-only provider works with the accelerator module unloaded; headless
  BO/VM/job/reset work on the accelerator-only provider works with the display
  module unloaded.
- Cross-provider sharing uses only core BOs, exports/imports, fences and
  memory-domain compatibility checks. Core-owned domains registered by either
  module are usable by both roles when constraints match; display-local and
  accelerator-local domains reject incompatible scanout/attachment with
  `ENOTSUP`.
- Accelerator reset or withdrawal leaves active display scanout pinned and its
  release fence unsignaled until explicit disable/supersession. Display
  withdrawal terminalizes display commits and releases scanout while renderer
  BOs, exports, VM bindings and jobs remain valid through their own
  references. Concurrent commits and ownership revocation are serialized under
  `gdi_lock`; revoked owners receive `ERROR` commits and `EACCES` on new
  mutations.

## Display leases (Gate E)

- A display lease is a core-owned, exportable object bound to one display
  provider. Only the current display owner may create a lease (`EACCES`
  otherwise); render nodes reject lease creation with `ENOTTY`. Leases are
  bounded per client and globally (`ENOSPC`) and carry a monotonic generation
  incremented on revocation.
- Lease handles use the per-open handle namespace; the lease is exportable as
  `GDI_EXPORT_TYPE_LEASE` with the lease rights mask and importable only on an
  open of the same display provider. Importing on a render node fails `ENOTTY`
  and importing on a different display provider fails `EINVAL`. Leases never
  grant accelerator access.
- A display open holding an active lease handle may acquire display ownership
  with `GDI_DISPLAY_OWNER_FLAG_LEASE` and the lease handle. Lease acquisition
  performs an explicit handoff of the current owner (releasing scanout and
  terminalizing its pending/active commits). Supplying both `REVOKE` and
  `LEASE`, or a missing/unknown lease handle, fails `EINVAL`/`EBADF`.
- The lease creator or the current display owner may revoke a lease
  (`EACCES` otherwise). Revoking a lease currently backing display ownership
  clears ownership, releases scanout, terminalizes pending/active commits with
  `ERROR`, signals release fences and posts `OWNER_CHANGED`. Revoked lease
  handles continue to query `REVOKED` and cannot acquire ownership (`EACCES`).
- Closing the creator open automatically revokes its active leases; if the
  lessee currently owns the display, ownership is released and scanout/commits
  are terminalized. Closing the lessee open releases ownership but leaves an
  active lease object until revoked or all handles/exports drop. Display
  provider withdrawal revokes all leases bound to that provider and clears
  ownership/scanout.

## Gate H observability and role states (in progress)

Display and accelerator roles have independent core role states and health
counters (`GDI_ROLE_STATE_*`, `GDI_ROLE_REASON_*`) exposed through the
versioned `GDI_IOC_PROVIDER_STATUS` query and `gfx_provider_status()`.  Role
admission fails closed when a role is not `ONLINE`; jobs submitted while the
accelerator is wedged are accepted for idempotency and terminalize with
`ERROR`, preserving the existing accelerator contract.  Provider health events
are reported through `gdi_accel_provider_event()`/`gdi_display_provider_event()`
without provider locks held.  The synthetic role-state test and existing
synthetic suite passed in an approved runtime run; `igfx` provider event
queue and FMA/wedged reporting are implemented, statically validated and
hardware runtime-validated (`gate-f-igfx-status` plus `fmdump` ereport
verification).  Console recovery is implemented, statically validated and synthetic/hardware
runtime-validated in approved runs (pre-write fixed-size snapshot, explicit
console GGTT reservation, bounded readback restore, fail-closed WEDGED/FMA
handling, detach preflight and fault-injection hooks; normal and dedicated
negative modes passed; visual console observation remains manual).  Gate H
Phase 4 adds scalar SDT probes under the illumos `sdt` provider (modules
`gdi`/`igfx`), core/provider/domain kstats, bounded per-zone BO accounting and
drop/denial counters; it is implemented, statically validated and
synthetic/hardware runtime-validated (probe/kstat checks and scalar trace
fired in approved runs).  Gate H Phase 5 adds read-only core `gdi` and
provider `igfx` mdb/kmdb modules sharing private layout headers with the
kernel implementations; they print stable IDs/states and expose raw addresses
only with `-v`; synthetic gdi and live igfx dcmd/walker checks passed in
approved runtime runs.  Gate H Phase 6 adds role-aware per-zone BO accounting
and quotas (`GDI_IOC_ZONE_ACCOUNTING`, `gfx.conf` policy properties) and
zone-bound delegation quotas/binding; charges are stored on objects and
survive export/import and provider withdrawal until final release.  It is
implemented, statically validated and synthetic/hardware runtime-validated
via `--zones` and `--igfx --zones` runs.  Gate H Phase 7 adds the
`gate_h_perf` measurement harness and `--perf`/`--igfx-perf` modes; it is
implemented, statically validated and synthetic/hardware baseline runs passed
twice, with target-specific budgets recorded in
`docs/gfx/performance-baselines.md`.  Gate H Phase 8 adds independent
role suspend/resume: `GDI_ROLE_STATE_RESUMING`, `GDI_ROLE_REASON_SUSPEND_FAILED`/
`RESUME_FAILED`, privileged `GDI_IOC_ROLE_SUSPEND`/`RESUME`
(`gdi_ioc_role_power_t`, `gfx_role_suspend()`/`gfx_role_resume()`), optional
paired provider callbacks `gao_suspend`/`gao_resume` and
`gdo_suspend`/`gdo_resume`, display suspend/resume events, and independent
`igfx` role quiescence.  Combined `igfx` explicitly rejects suspending both
roles through the role API with `ENOTSUP` (shared power-down/up remains a
system suspend operation); display-only and accelerator-online/display-online
combinations are supported.  The implementation and `gate_h_suspend` test are
implemented, statically validated and synthetic/hardware runtime-validated
via `./run-tests.sh`, `./run-tests.sh --igfx` and the dedicated
`./run-tests.sh --igfx-suspend` run; runtime evidence is tracked in
`docs/gfx/gate-h-acceptance.md`.

## Render delegation, privileged controls and FD zones (Gate E)

- Render-node delegation is separate from display leases and never grants
  display authority. A delegation is a core-owned exportable object bound to
  one accelerator provider with explicit capability bits:
  `GDI_DELEGATION_CAP_RESET` (accelerator role reset),
  `GDI_DELEGATION_CAP_HIGH_PRIORITY` (queue priority above 0) and the reserved
  `GDI_DELEGATION_CAP_TELEMETRY` bit. Only render opens create/use delegation
  objects; display nodes reject the delegation ioctls with `ENOTTY`.
  Delegation creation requires `drv_priv(9F)` credentials (`EACCES` otherwise).
- Delegation handles use the per-open handle namespace and export/import as
  `GDI_EXPORT_TYPE_DELEGATION` with the delegation rights mask. Creator
  handles carry the full delegation rights; imported handles carry only the
  requested rights. Export requires `GDI_EXPORT_RIGHT_EXPORT` and requested
  rights within the handle rights (`EACCES` otherwise). Import is
  limited to the same accelerator provider: render-node imports on a different
  provider fail `EINVAL` and display imports fail `ENOTTY`. Delegations are
  bounded per client and globally (`ENOSPC`) and carry a generation that
  increments on revocation. Display lease handles follow the same granted
  rights/export enforcement rule.
- Active delegation handles on an open grant their capabilities to that open.
  Queue creation with `gqc_priority > 0` requires an active delegation with
  `GDI_DELEGATION_CAP_HIGH_PRIORITY` (`EACCES` otherwise); accelerator reset
  requires `GDI_DELEGATION_CAP_RESET` (`EACCES` otherwise) after role/withdrawal
  checks (`ENOTTY`/`ENXIO`). Base render-node access (priority-0 queues, job
  submission, VM/BO operations) does not require delegation.
- Only the creator open may revoke a delegation (`EACCES` otherwise).
  Revocation marks the delegation `REVOKED` and immediately removes delegated
  capabilities from all imported handles while preserving base render access
  and already-created queues. Closing the creator open revokes its active
  delegations; accelerator provider withdrawal revokes all delegations bound to
  that provider.
- Cross-zone FD transfer rule: each open records its credential zone id at
  open time and each exported FD object records the exporting open's zone id.
  Importing a BO, fence, lease or delegation FD into an open in a different
  zone fails `EACCES`; filesystem permissions or descriptor passing do not
  bypass the check. Explicit cross-zone transfer remains unsupported. This rule
  is implemented in core. The cross-zone runtime test (`gate_e_zone`, driven by
  `run-tests.sh --zones` or `--igfx --zones`) creates a temporary non-global
  zone, exposes the gfx device nodes, enters it from a forked child and checks
  BO/fence/lease/delegation imports fail `EACCES`. Export FDs are anonymous
  vnodes; they must be attached to `rootvfs` with `VN_SET_VFS_TYPE_DEV()` so
  `zone_enter`'s `files_can_change_zones`/`vn_can_change_zones` path sees a
  valid zone-safe `v_vfsp` (a NULL `v_vfsp` panics in `vfs_getops`). The
  synthetic `--zones` path, targeted `--igfx-zones-only` path and full
  `--igfx --zones` suite are runtime-validated for both `vgfx` and `igfx`.
- Hostile-client/credential-boundary coverage uses unprivileged child
  processes (`setuid(65534)` when the harness runs tests as root), malformed
  ioctl sweeps, wrong-node checks, cross-open handle rejection and handle
  rights enforcement. `run-tests.sh` runs test binaries through `pfexec` when
  available so the unprivileged child path is exercised; direct non-root test
  invocation cannot create privileged delegations. The synthetic hostile/soak
  and hardware security/conformance/soak tests are implemented, statically
  validated and hardware runtime-validated.
- Accelerator conformance covers four software-scheduled engines
  (`igfx-bcs0` blitter, `igfx-rcs0` render, `igfx-vcs0` video decode and
  `igfx-vecs0` video enhancement) with shared per-VM PPGTT/GGTT
  infrastructure.  Fixed jobs use kernel-built command streams; command jobs
  use the standard validated user command-buffer contract
  (`GDI_JOB_VERSION 4`, `GDI_JOB_FLAG_COMMAND`,
  `GDI_ENGINE_CAP_USER_COMMAND`, `GDI_ACCEL_PROVIDER_VERSION 6`,
  `GDI_ACCEL_JOB_DESC_VERSION 4`,
  `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND`,
  `libgfx` `gfx_job_submit_command()`).  The core pins the command BO/VM
  mapping and passes command metadata to the provider; `igfx` validates a
  narrow allowlist and executes a copy in kernel-owned GGTT scratch with the
  caller's PPGTT active.  The full contract is in
  `docs/gfx/igfx-command-submission.md`; `gate_f_igfx_command` is hardware
  runtime-validated for all four engines and fail-closed command rejection
  (`gate-f-igfx-command: ok bcs rcs vcs vecs store reject readonly
  unmapped`).
  RCS uses a 22-page Gen9 render context image, Gen9 render register-state
  initialization, GT2 RPCS state, RCS user interrupt and `GRDOM_RENDER`
  reset.  VCS/VECS use Gen9 two-page XCS contexts, their per-engine MMIO
  bases, GT interrupt banks 1 and 3 and `GRDOM_MEDIA`/`GRDOM_VECS` reset;
  both are implemented, statically validated and hardware runtime-validated
  for fixed-engine execution and the validated command-buffer allowlist.
  All four engines and `gate_f_igfx_engines` are hardware runtime-validated
  (`gate-f-igfx-engines: ok bcs rcs vcs vecs queue ggtt ppgtt cancel timeout
  fault reset`).  Concurrent multi-engine execution is implemented with
  per-engine locks/active state, a four-thread job taskq, a shared GT lock
  for `GDRST`/interrupt/RC6/firmware-health state and per-engine interrupt
  and reset isolation; provider-wide reset/suspend still acquire all engine
  locks in fixed order.  The concurrency tests (`gate_d_multi_engine`,
  `gate_f_igfx_concurrent`) are statically validated and hardware
  runtime-validated in a full `./run-tests.sh --igfx` run (`rc=0`); validation
  also added the job-stage watchdog diagnostics and timeout IRQ-state logging.
  Opt-in power management
  (`bringup_power=1`) is implemented and `./run-tests.sh --igfx-power` passed
  (`rc=0`): power-state probe, DMC/DC5/power-well management, illumos
  `pm-components`/`devo_power`, and `DDI_SUSPEND`/`DDI_RESUME` entry points.
  Hardware validation caveats: RC6 residency did not advance on this host
  despite matching control programming, DC5 idle/wake was exercised only in
  a pipe-off diagnostic, and suspend/resume was not runtime-tested; details
  and open decisions are in
  `docs/gfx/igfx-power-management-investigation.md`.
  The GuC/HuC firmware path (image validation, WOPCM layout/programming,
  GGTT/DMA upload, GuC startup, CT buffer registration and HuC authentication
  under opt-in `bringup_firmware=1`) is implemented, statically validated and
  hardware runtime-validated for the positive load path, negative-image
  attach failures and post-reset GuC/HuC health (`docs/gfx/igfx-firmware.md`).

## Gate F `igfx` target and provider decisions

- The initial Intel allowlist contains only `pci8086,5912` (HD Graphics 630,
  Kaby Lake / Gen9.5, subsystem `1028:07a2`, revision `04`) on the recorded
  Dell OptiPlex 5050 host. Other Intel IDs require separate validation.
- `igfx` is one combined driver module with a shared private device context,
  registering separate display and accelerator roles. It publishes no
  placeholder roles or nodes. The package installs no driver alias; loading
  and binding are explicit and temporary.
- Accelerator bring-up still uses system-memory UMA storage and does not
  require GuC/HuC firmware for the fixed blitter path. The opt-in
  `bringup_firmware=1` path pins Kaby Lake `kbl_guc_70.1.1.bin` and
  `kbl_huc_4.0.0.bin`, validates CSS headers, computes/programs the Gen9
  WOPCM layout, stages the images in GGTT, uploads HuC/GuC via WOPCM DMA,
  starts GuC with a minimal log/ADS block and authenticates HuC through GuC.
  The unmodified images are vendored under
  `usr/src/uts/common/io/igfx/firmware`, installed under
  `kernel/firmware/igfx` and covered by `THIRDPARTYLICENSE.i915`; hardware
  validation and recovery integration remain pending
  (`docs/gfx/igfx-firmware.md`).
- Unprivileged render submission is gated by provider opt-in flags and
  otherwise requires `drv_priv(9F)` credentials.
  `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT` covers fixed kernel-built
  jobs; `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND` is a separate opt-in
  for validated user command buffers and requires the target engine to
  advertise `GDI_ENGINE_CAP_USER_COMMAND`.  `igfx` advertises both only with
  its validation/VM-isolation paths active.  Fixed jobs remain bounded
  kernel-built streams; command jobs are restricted to the documented
  allowlist and writable VM mappings (`docs/gfx/igfx-command-submission.md`).
- VBT/OpRegion discovery maps the ACPI OpRegion at the raw ASLS offset with a
  relocatable PCI regspec, parses VBT/BDB child entries (VBT 100, BDB 209,
  child size 38; DPA, HDMIB, DPC, DPD and DPE on this host) and never treats
  missing/truncated entries as valid connectors. Early-boot attach refuses
  property-enabled bring-up for the first 60 seconds to prevent boot loops;
  the harness removes the temporary PCI alias immediately after attach and
  cleans canonical `path_to_inst` entries.
- GMBUS uses the PCH register window (`0xc5100`..`0xc5120`) on this platform,
  keeps GMBUS interrupts masked and clears controller state around
  transactions. Display/PCH interrupt status/mask registers
  (`DEIMR/DEIIR/DEIER`, `SDEIMR/SDEIIR/SDEIER`) are masked/cleared around GT
  interrupt setup to avoid BCS user-interrupt regressions.
- Display setup captures firmware pipe timing and the firmware display
  surface's contiguous GGTT PTE range; commits map core BO pages into that
  range, save original PTEs and restore registers/PTEs on disable, reset,
  power-off, withdrawal or failed programming. A failed restore retains
  scanout and returns `EIO`; it never releases storage hardware may still
  reference. Display commit/modeset rollback snapshots cover all changed
  display/audio registers.
- Display provider callbacks are dispatched on a display taskq; provider
  completion is reported through core completion APIs. Hotplug polling uses
  `bringup_hotplug=1`; connector status changes update topology/modes and
  core disconnect quiesces scanout only after provider restore succeeds, then
  releases scanout/fence references and terminalizes affected commits.
- The display backend is per-head and per-plane: three planes per head
  (primary/sprite/cursor), up to three pipes/transcoders/DPLLs, dynamic GGTT
  mappings for sprite/cursor planes, Gen9.5 universal-plane/cursor/scaler/
  rotation/alpha/z-order programming, extended RGB/YCbCr encodings,
  generalized AVI/GCP/HDR DIP generation, VRR gating and capability-gated
  DP/eDP/MST/DSC helpers. Capabilities are derived from VBT/EDID/DPCD and
  fail closed; unvalidated sink-dependent paths are not claimed supported.
- Display audio uses a core-owned endpoint derived from display-provider
  `gdo_get_audio` (ELD descriptor) and a core audio-consumer binding API
  (`gdi_audio.h`). `igfx` reads base EDID plus the first CEA extension, builds
  a CEA-861D ELD, clears it on disconnect and exposes opt-in
  `gdo_audio_enable`/`gdo_audio_disable` behind `bringup_audio=1`. Enable
  requires active scanout, connected active connector and valid ELD; display
  commit is rejected while audio is active, and display disable/reset/power
  restores audio state. `igfx` does not own HDA DMA/codec access; `audiohd`
  remains responsible for controller/codec/playback. Real playback is pending
  `illumos-gate` work (`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`).
- The local `../gfx-drm` `i915` tree (commit `1948268`) supports only up to
  generation 7 and lacks `0x5912`; it is not a base for `igfx`, and Linux DRM
  remains semantic reference only.
- Driver recovery is external, not an in-driver self-unload timer. Hardware
  probes require console/network access and a known-good boot environment.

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
  Prototype limits are `GDI_BO_MAX_BYTES` and `GDI_BO_CLIENT_MAX_BYTES`, plus
  each domain's `gmd_max_bytes`.
- `GDI_IOC_BO_ACCOUNTING` exposes global, creating-client and per-domain
  byte/count baselines for diagnostics and tests.
- CPU mappings use `devmap`. The mmap offset encodes the per-open handle in the
  high 32 bits and a page-aligned BO offset in the low 32 bits. 32-bit consumers
  must use `_FILE_OFFSET_BITS=64`.
- Attachments bind a BO to the provider role and target domain. Same-domain
  attachments are valid; cross-domain attachments require compatible import
  capabilities and IOMMU requirements.
- `GDI_BO_ATTACH_SYNTHETIC_SCANOUT` and `GDI_BO_ATTACH_SYNTHETIC_JOB` are Gate C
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
- Display ownership held by another open: `EBUSY`
- Display operation without ownership: `EACCES`
- Display commit while powered off: `EIO`
- Display layout/format unsupported or incompatible memory domain: `ENOTSUP`
- Display geometry/stride/buffer bound exceeded: `ENOSPC`
- Display lease creation without ownership or use of a revoked lease: `EACCES`
- Display lease admission limit: `ENOSPC`
- Render delegation admission limit: `ENOSPC`
- Missing privileged delegation capability (reset or priority elevation): `EACCES`
- Cross-zone FD import: `EACCES`
- Invalid display lease acquire flag combination: `EINVAL`
- Unknown display lease handle: `EBADF`
- Cross-provider display lease import: `EINVAL`


## Full display contract (canonical)

The earlier single-connector display contract was replaced rather than kept as a
parallel compatibility path. The canonical display API in `gdi_display.h` and
`gdi_display_provider.h` uses:

- capability-driven connector/encoder/head/plane topology up to 8 connectors,
  8 encoders, 8 heads and 16 planes;
- full mode descriptors with CEA/DisplayID/HDR/VRR/color flags and explicit
  timing/link fields returned in one mode query;
- atomic multi-plane and multi-head commits with source/destination rectangles,
  scaling, rotation, alpha/blending, z-order, extended formats, HDR static
  metadata, color space/colorimetry/transfer properties, VRR ranges and
  per-commit release fences;
- core structural validation plus provider hardware validation, with
  capability-based fail-closed errors rather than a single-path check.

The old v1 display descriptors, mode descriptor, commit/query structures and
provider callbacks were removed. The display ioctl names remain the canonical
`GDI_IOC_DISPLAY_TOPOLOGY`, `GDI_IOC_DISPLAY_MODES`,
`GDI_IOC_DISPLAY_COMMIT` and `GDI_IOC_DISPLAY_COMMIT_QUERY` with the new
payloads; the temporary `_V2` ioctls and duplicate provider fields/callbacks
are gone. `GDI_DISPLAY_VERSION` is 2 and 32-bit/64-bit structure layouts are
explicitly identical.

The synthetic `vgfx` provider advertises the full feature set and
`gate_e_display_full` covers topology, mode queries, multi-plane
scaling/rotation/alpha/z-order, multi-head commits, extended formats, HDR/VRR
and negative validation. `igfx` builds topology from VBT connectors with
capability descriptors and modes from the expanded EDID/CEA/DisplayID parser,
and implements the per-head/per-plane backend described above. Capabilities
are derived from sink EDID/DPCD and fail closed; hardware validation of the
expanded sink-dependent breadth is still required before claiming full
`I02`/`C10`.

## Accelerator `I01` hardening decisions

Explicit job cancellation (`GDI_IOC_JOB_CANCEL`), per-job timeout
(`gjs_timeout_ns`, `GDI_JOB_VERSION 3`; current `GDI_JOB_VERSION 4` adds
command fields), provider cancel/timeout integration, stuck-job support,
active-job mapping mutation protection, PPGTT allocation rollback and
controlled fault-injection hooks are implemented and hardware-validated for
the fixed blitter path. The extended hardening pass adds synchronization-object
admission limits, `GDI_JOB_FLAG_TEST_SUBMIT_FAIL`, provider VM DMA/PTE
allocation-failure and engine-stop/lost-interrupt/reset failure magic hooks,
and GPUVM boundary/lifecycle stress coverage; these are statically validated
and hardware runtime-validated. The standard user command-buffer contract and
`igfx` allowlist adapter are implemented and hardware runtime-validated for
all four engines. The state/error matrix and test coverage are maintained in
`docs/gfx/accelerator-hardening.md` and
`docs/gfx/igfx-command-submission.md`; concurrent multi-engine execution is
implemented, statically validated and hardware runtime-validated, while
broader instruction allowlists, relocations/multi-buffer commands, cross-zone
hostile hardening and Gate H operational work remain in the handoff
remaining-work list.
