# Gfx implementation decisions

## Status

Gate A, Gate C, Gate D (synchronization, accelerator jobs, VM bind/unbind
transactions, role-scoped reset, scheduler helpers and provider-certified
completion) and Gate E (display ownership, atomic commits, events and
split-provider contract proof) are implemented and runtime-tested on illumos
(`gate_d_sync`, `gate_d_withdraw`, `gate_d_vm`, `gate_d_job`, `gate_d_sched`,
`gate_d_race`, `gate_e_display`, `gate_e_split`, `gate_e_leases`,
`gate_e_authority`).
Gate E display ownership, topology, atomic commits, scanout release, bounded
display events and the split-provider contract proof are implemented and
runtime-tested on illumos (`gate_e_display`, `gate_e_split`). Gate E's
synthetic split-provider gate is complete and display leases are implemented
and runtime-tested (`gate_e_leases`). Gate E authority hardening (render-node
delegation, privileged capability checks and cross-zone FD-transfer rules) is
implemented and runtime-tested (`gate_e_authority`). Gate F has an Intel
target selected for preliminary work (`igfx`: Kaby Lake HD Graphics 630,
`8086:5912`; profile in `docs/gfx/targets.md`, feasibility in
`docs/gfx/igfx-kabylake-feasibility.md`), but no hardware execution or display
bring-up has been validated yet; NVIDIA, VirtualBox and ARM targets remain
BLOCKED on hardware/configuration selection. Gate G is blocked on pinned
external userspace integration repositories; Gate H has not started.

The full roadmap remains in `illumos-gfx-implementation-handoff.md`. Lifetime
rationale is in `docs/gfx/lifecycle-locking.md`.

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
- The exposed UAPI revision is 4. No stable compatibility is claimed yet.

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
  completion source. The restricted `igfx` provider uses `gao_submit_job` and
  a single-thread taskq to execute a core BO job through the blitter and
  complete it asynchronously; it polls the restricted blitter batch rather
  than using interrupts yet. `gate_f_igfx_job` runtime-validated this
  restricted data path with core fence synchronization and CPU readback,
  including fail-closed missing-BO/oversized-BO cases. The first-submission
  timeout was fixed by writing both Gen8/9 ELSP ports (empty port 1 then port 0
  descriptor) and flushing scratch DMA with `DDI_DMA_SYNC_FORDEV`; core BO
  binding also requires a multi-cookie DMA attribute plus the 64-bit
  `dmac_laddress` field. The provider now allocates an MSI interrupt (fixed
  fallback), enables the Gen9 GT/BCS user-interrupt path, and waits on a
  provider condvar signaled by an interrupt taskq; the high-level handler only
  acknowledges GT IIR and dispatches that taskq. This interrupt path was
  runtime-validated with MSI: block-capable MSI vectors use
  `ddi_intr_block_enable`, and job waits use `cv_reltimedwait` for relative
  timeouts.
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
  1, `gdi_ioc_display_stats_t`, `libgfx` `gdi_display_stats()`): topology
  generation, owner/power/scanout state, reset count, pending/active commits,
  commits created/completed/failed, power-off count, revoked leases, dropped
  events and event-queue high-water mark. No kernel pointers or client
  identities are exposed.
- Restricted `igfx` display scope is explicit: only the selected
  HDMIB/DDI B/transcoder A, 8-bpc progressive HDMI path and EDID modes that
  fit the firmware GGTT surface range are supported. Unsupported formats,
  scaling/timing mismatches, non-selected connectors and multi-plane commits
  fail closed (`ENOTSUP`/`ENOSPC`). Scaling, scrambling, DP/other connectors,
  additional timings/formats, HDR/VRR and complex topologies remain
  unsupported rather than placeholder successes.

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

## Render delegation, privileged controls and FD zones (Gate E)

- Render-node delegation is separate from display leases and never grants
  display authority. A delegation is a core-owned exportable object bound to
  one accelerator provider with explicit capability bits:
  `GDI_DELEGATION_CAP_RESET` (accelerator role reset),
  `GDI_DELEGATION_CAP_HIGH_PRIORITY` (queue priority above 0) and the reserved
  `GDI_DELEGATION_CAP_TELEMETRY` bit. Only render opens create/use delegation
  objects; display nodes reject the delegation ioctls with `ENOTTY`.
- Delegation handles use the per-open handle namespace and export/import as
  `GDI_EXPORT_TYPE_DELEGATION` with the delegation rights mask. Import is
  limited to the same accelerator provider: render-node imports on a different
  provider fail `EINVAL` and display imports fail `ENOTTY`. Delegations are
  bounded per client and globally (`ENOSPC`) and carry a generation that
  increments on revocation.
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
  is implemented in core but cannot be exercised from the global-zone test
  environment and is recorded as untested here.

## Gate F target selection and `igfx` preliminary decisions

- The initial Intel allowlist contains only `pci8086,5912` (HD Graphics 630,
  Kaby Lake / Gen9.5, subsystem `1028:07a2`, revision `04`) on the recorded
  Dell OptiPlex 5050 host. Other Intel IDs require separate validation.
- `igfx` is planned as one combined driver module with a shared private device
  context, registering separate display and accelerator roles only after each
  role has real operations. It must not publish placeholder roles/nodes.
- Initial restricted accelerator bring-up assumes no GuC/HuC firmware and uses
  system-memory UMA storage; if firmware becomes necessary its version and
  redistribution terms must be pinned first. Unprivileged render submission is
  gated by an explicit accelerator-provider flag
  (`GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT`, provider descriptor version
  5) and otherwise requires `drv_priv(9F)` credentials. `vgfx` and `igfx` opt
  in: the restricted `igfx` job path accepts no userspace command stream and
  builds only a fixed kernel blitter store bounded to the caller's validated
  BO/VM mapping.
- Read-only VBT/OpRegion discovery is implemented: the probe maps the ACPI
  OpRegion using the raw ASLS offset, marks the synthetic PCI regspec
  relocatable so the PCI nexus does not substitute the device's BAR address,
  and parses the VBT/BDB child table (VBT 100, BDB 209, child size 38; DPA,
  HDMIB, DPC, DPD and DPE entries) on the target. A restricted display
  provider path builds up to four VBT-derived connector/head/plane
  descriptors with `UNKNOWN` status and fail-closed `ENOTSUP` commits; it is
  independent of the accelerator role and was hardware-validated with
  `gate_f_igfx_display` (four connectors exposed; one VBT entry truncated;
  ownership, power/disable/reset and topology query passed). A read-only
  GMBUS EDID probe was hardware-validated: GMBUS was accessible but all four
  exposed connectors reported `edid=absent rc=-1`, so none was marked
  `CONNECTED`. Distinct GMBUS reason reporting was added afterward; a
  further run showed uniform `timeout` reasons, so the GMBUS register window
  was corrected to PCH offsets (`0xc5100`..`0xc5120`); the next run found a
  valid EDID on HDMIB but exposed a BCS user-interrupt regression from GMBUS
  interrupt masking. Masking GMBUS alone did not fix it; masking/clearing
  display/PCH interrupt status/mask registers around restricted GT interrupt
  setup fixed it and was hardware-validated with HDMIB `edid=present` and all
  accelerator jobs completing. The read-only DDI/HDMI path probe was
  hardware-validated: HDMIB is selected on DDI B with its buffer enabled and
  transcoder A configured; DPC/DPD are disabled. A display-owned system-memory
  domain and restricted HDMIB/DDI B/transcoder A scanout commit path are now
  implemented: display setup captures the firmware pipe A timing and verifies
  the active path; commits map the core BO into the firmware display
  surface's saved contiguous GGTT PTE range (saving/restoring original PTEs),
  program the DDI/transcoder/pipe/Gen9.5 universal-plane state on a display
  taskq, and
  complete through core; replacement saves PTEs for rollback and
  disable/reset/shutdown restore the original firmware PTEs. This path
  reuses the firmware pipe timing and shared PLL/clock frequency and does not
  retrain HDMI or verify console recovery. It was hardware-validated with
  `gate_f_igfx_scanout` (`ok mode=1920x1080`): real scanout commits 83/84/85
  completed and replacement/disable/reset release fences and owner scanout
  state passed, without visual output inspection. The current console is
  `vgatext` on the legacy VGA path; a console recovery procedure is required
  before broader modesetting tests. After the `gdi` rename and test-only
  `vgfx*` staging changes, an approved `./run-tests.sh --igfx` revalidation
  passed (`rc=0`) with the synthetic suite, `gate-f-igfx-display` and
  `gate-f-igfx-scanout` passing; the harness now attaches the `gfx` shim with
  `devfsadm -i gfx` before loading test providers and removes test-only
  providers on exit. The recovery path now captures and restores all display
  registers changed by commit and verifies GGTT PTE/register readback;
  `gate_f_igfx_recovery` covers disable/reset/power-off and the harness covers
  live detach/unload withdrawal. Failed restoration retains scanout and
  returns `EIO`. An approved `./run-tests.sh --igfx` run passed (`rc=0`) with
  both recovery modes, seven `display restore ok` logs (2025 PTEs and
  `dspcntr=0x0`/`surf=0x0` matching) and no mismatch/failure; the harness
  checks restore-ok/failure counts rather than dmesg line slicing because the
  kernel log ring can wrap. Visual console/panel observation remains a
  separate manual check and was not performed on the SSH-only host. P0.2 mode
  discovery adds `GDI_IOC_DISPLAY_MODES` with a fixed-width
  `gdi_display_mode_desc_t` (explicit timing fields, flags, reserved fields)
  and an optional `gdo_get_modes` display-provider callback (display ops
  version 2). The igfx provider parses EDID base-block progressive detailed
  timings into a bounded per-connector list and rejects malformed/out-of-range
  descriptors; standard/inferred timings and extension blocks are not
  fabricated. Mode query is role-checked and validates provider output before
  copyout. P0.2b adds explicit `gdps_mode_id` selection, KBL DPLL1/WRPLL
  parameter calculation and lock polling, DDI B buffer
  translation/CHICKEN_TRANS/clock sequencing, EDID-derived
  pipe/transcoder/plane programming, AVI/GCP infoframes, and rollback
  snapshots for failed modesets. `gate_f_igfx_modeset` covers preferred ->
  alternate -> preferred switching and release fences. An approved
  `./run-tests.sh --igfx` run passed (`rc=0`) for the full and display-only
  cycles with `gate-f-igfx-modeset: ok modes=2 first=1920x1080
  second=1366x768`. Both switched preferred -> alternate -> preferred; the
  148.5 MHz modes used DPLL1 CFGCR1/2 `0x80400173/0x3a5`, the 85.5 MHz mode
  used `0x80400164/0x5a5`, and both cycles logged 17 successful firmware
  restores with matching 2025 PTEs and no mismatch/failure. The first run
  completed all tests but the withdrawal restore delta failed because the
  kernel log ring wrapped; the harness now compares latest restore counters
  and the rerun passed (`rc=0`); a subsequent repeat run also passed
  (`rc=0`) with the same modeset transitions and restore counts. Hotplug
  polling (`bringup_hotplug=1`) and core
  `gdi_display_provider_connector_changed()`/`GDI_DISPLAY_EVENT_CONNECTOR_CHANGED`
  notifications are hardware-validated for the non-disruptive path: an
  approved `./run-tests.sh --igfx` run passed (`rc=0`) with
  `gate-f-igfx-hotplug: ok connectors=4 connected=1 modes=2` in both the full
  and display-only cycles. Disconnecting an active connector quiesces scanout
  and releases core scanout/fence references only after provider restore
  succeeds. Core disconnect also terminalizes pending/active commits for the
  affected connector so a stale commit cannot activate after unplug. The
  operator physical path is implemented in `gate_f_igfx_hotplug --wait`
  (wrapped by `run-tests.sh --igfx-hotplug-wait`): it holds an active scanout,
  requires CONNECTOR_CHANGED/SCANOUT_RELEASE/DISPLAY_LOST events, release-fence
  signaling, owner scanout loss, mode clearing and disconnected validation
  rejection, then requires reconnect event, restored modes and a fresh scanout
  commit. Physical unplug/reconnect hardware validation passed
  (`gate-f-igfx-hotplug: ok disconnect reconnect scanout modes=2`): HDMIB
  disconnect logged `reason=nak` with 2025 PTEs restored, reconnect logged
  `modes=2`, and a fresh 1920x1080 scanout commit/restore passed; the first
  attempt exposed a test mode-snapshot bug fixed in `4d6108c`. Combined
  display + accelerator lifecycle coverage is implemented in
  `gate_f_igfx_combined` (cross-role BO consumption in both directions,
  concurrent scanout/jobs, render-completion -> display-commit and
  scanout-release -> accelerator-job fence chains, display reset with pending
  accelerator work, accelerator reset preserving active scanout, display
  owner close releasing scanout to a pending render job, BO accounting
  baseline, and live unload of both roles in `--withdraw` mode). An approved
  `./run-tests.sh --igfx` run passed (`rc=0`) with
  `gate-f-igfx-combined: ok scanout jobs fences reset close` in the full and
  repeated full cycles and `gate-f-igfx-combined: ok withdrawal` during live
  combined unload; the run logged 43 successful display restores with zero
  failures/mismatches and two successful accelerator resets. The first attempt
  exposed a test provider-name expectation bug fixed in `7a7a2fd`. Manual
  visual observation with an operator at the physical display (Samsung
  T24C550, `--igfx-visual`) confirmed preferred 1920x1080 solid-color scanout
  and console restoration after disable, reset and live unload, but exposed an
  alternate 1366x768 visual artifact (green/black stripes while the monitor
  OSD correctly reported 1366x768@60). Investigation fixed pipe disable/enable
  sequencing and matched Linux AVI InfoFrame checksum/VIC/aspect/scan fields
  and full 32-byte DIP payload programming; revalidation on the T24C550 still
  showed the 1366x768 stripe artifact; a cross-check against Linux or another
  source/sink is needed to distinguish sink behavior from an igfx difference.
  A full `./run-tests.sh --igfx` regression run after these changes passed
  (`rc=0`) across the full, repeated-full and display-only cycles, with
  43 successful display restores, zero restore failures/mismatches, zero
  pipe-off timeouts and two successful accelerator resets. HDMI audio is
  explicitly unsupported in this restricted display-only path (no HDA
  integration). Display-side HDMI-audio groundwork is implemented without an
  `audiohd` consumer: `gdi` ops v4 adds `gdo_get_audio` and
  `GDI_IOC_DISPLAY_AUDIO` with core ELD/descriptor validation; `igfx_edid`
  parses CEA audio/speaker/HDMI-VSDB blocks and builds a CEA-861D ELD;
  `igfx` reads the first CEA extension, stores per-connector audio/ELD state,
  exposes it through the new query and clears it on disconnect; synthetic
  `gate_f_igfx_edid` and `gate_e_display` audio-query checks cover the
  contract.  An approved `./run-tests.sh --igfx` runtime validation passed
  (`rc=0`): the synthetic suite reported
  `gate-f-igfx-edid: ok sads=2 eld=36`, and both full and display-only cycles
  reported `gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` with
  kernel logs showing HDMIB `audio=present sads=1 eld=32`; 43 display
  restores succeeded with zero failures/mismatches, zero pipe-off timeouts and
  two accelerator resets.  GDI audio consumer registration/binding and
  provider enable/disable callbacks are now implemented in `gdi` core
  (`gdi_audio.h`, display ops v5) with an attach-time synthetic `vgfx`
  consumer self-test covering binding, configuration validation, failure
  preservation, idempotent disable and unregister auto-disable.  An approved
  `./run-tests.sh --igfx` runtime validation passed (`rc=0`): the synthetic
  `vgfx`/`vgfxd` attach-time audio-consumer self-test passed during module
  load, all existing synthetic and `igfx` display tests passed, and the
  display-audio query reported `gate-f-igfx-audio: ok connectors=4 audio=1
  sads=1 eld=32` in full and display-only cycles (43 restores, zero
  failures/mismatches, zero pipe-off timeouts, two accelerator resets).
  `igfx` GPU display-audio register programming and `igfx` audio
  enable/disable callbacks are now implemented behind `bringup_audio=1`,
  including `HSW_AUD_PIN_ELD_CP_VLD`/`HSW_AUD_CFG_A`/`HSW_AUD_M_CTS_ENABLE_A`
  programming, display snapshot/restore and rollback coverage, rejection of
  scanout commits while audio is active, and a one-shot
  `bringup_audio_selftest=1` 48 kHz stereo enable/disable probe after the
  first successful scanout commit.  `run-tests.sh --igfx` enables the
  properties and checks selftest logs.  An approved `./run-tests.sh --igfx`
  run passed (`rc=0`): selftest logged `igfx: audio selftest ok count=1` in
  full, repeated-full and display-only cycles; HDMIB firmware audio state was
  `cfg=0x70fa60 mcts=0x0 pin=0x0`, enable programmed
  `aud_cfg=0x79fa60 mcts=0x0 pin=0x4` for 48 kHz stereo and disable restored
  `pin=0x0`; 43 display restores succeeded with zero failures/mismatches,
  zero audio readback/selftest failures, zero pipe-off timeouts and two
  accelerator resets, with clean host teardown.  Actual `audiohd` consumer
  integration and HDMI playback remain unimplemented.
  An approved
  `./run-tests.sh --igfx` run passed (`rc=0`) with
  `gate-f-igfx-modes: ok connectors=4 modes=2 preferred=1920x1080@60`; HDMIB
  EDID detailed timings are 1920x1080@60 (148.5 MHz, htotal 2200, vtotal
  1125, flags 0xe) and 1366x768@60 (85.5 MHz, htotal 1792, vtotal 798, flags
  0x6), and synthetic malformed/role/connector checks passed. P0.3 adds a
  display-only attach cycle (no accelerator/self-test properties and no
  published render node), repeated enable/disable recovery cycles, a
  controlled `TEST_FAIL` replacement rollback hook (not hardware fault
  evidence), and display BO accounting baseline checks. An approved
  `./run-tests.sh --igfx` run passed (`rc=0`) for both the full and
  display-only cycles: display-only attach published no render node and logged
  no accelerator setup, repeated cycles and BO accounting baselines passed,
  and injected replacement failures at commits 91 and 109 restored the saved
  mapping while preserving the active scanout. Both cycles logged 16
  successful restores with no mismatch/failure, and host cleanup left no test
  artifacts.
- An `igfx` probe/bring-up skeleton is built (`usr/src/uts/common/io/igfx`):
  it validates `8086:5912`, maps BAR0/BAR2/BAR4 through DDI, exercises Gen9
  forcewake and status reads, and has a property-gated restricted blitter
  self-test (`bringup_selftest=1`) that maps DMA memory through GGTT, submits
  an execlists blitter context, executes `MI_STORE_DWORD_IMM` and verifies CPU
  readback of `0x5a5a1234`. With `bringup_provider=1` it registers a
  restricted accelerator provider, one blitter engine descriptor and an
  accelerator-owned system-memory domain; registration and teardown were
  runtime-tested with `gate_f_igfx_provider`. Its restricted `gao_submit_job`
  path maps a core BO through dynamically allocated GGTT ranges, executes a
  blitter store batch on a taskq and reports completion through the core job
  fence; `gate_f_igfx_job` runtime-validated the CPU-pattern -> GPU store ->
  fence wait -> CPU-readback path, 1/2/9-page mappings and fail-closed
  missing/oversized-BO cases. The fixed GGTT windows were replaced by a locked
  bitmap allocator over the BAR0 PTE region; because unused PTE slots are not
  guaranteed zero after firmware handoff, only slots with the present bit set
  are reserved and non-present slots are saved/restored. GPUVM isolation and
  unprivileged submission are not implemented. With the GPU left unbound
  over SSH, temporary binding attached/detached/reloaded cleanly; final state
  was left unbound with `igfx` unloaded and no alias. The package deliberately
  installs no driver alias so it cannot auto-bind on boot. The earlier first-submission timeout after
  an offline/detach cycle was root-caused to writing only one ELSP descriptor
  pair; writing both Gen8/9 execlist ports and flushing scratch DMA fixed it,
  with selftest/job first attempts now succeeding directly. Interrupt
  allocation/handler setup and interrupt-driven job completion were
  runtime-validated with MSI. Memory-domain descriptors are version 4 with an
  optional owning provider name; core default selection matches provider name
  and role before generic-role or core fallbacks. This provider-specific
  default-domain behavior was runtime-validated with the full synthetic suite
  and the igfx hardware tests, which now use default-domain BO creation and
  assert `igfx0-mem` for igfx. Accelerator job descriptors are version 3 and
  carry the snapshot of a core VM mapping id for the job BO; core rejects VM
  jobs whose BO has no live mapping with `ENOENT`. Accelerator ops version 4
  retains the version 3 optional all-or-none persistent VM callbacks
  (`gao_vm_create`, `gao_vm_destroy`, `gao_vm_bind`, `gao_vm_unbind`) and adds
  optional `gao_reset`; core invokes callbacks with the core lock held, makes
  replace rollback-safe by invoking provider bind before removing overlapping
  core mappings, destroys provider VMs during withdrawal before provider
  teardown, and delegates role-scoped reset to `gao_reset` when supplied. A
  provider reset failure returns an error without terminalizing core jobs so
  failed reset is never reported as quiescence. igfx keeps per-VM 3-level
  PPGTT page tables and mapping DMA bindings across jobs, updates PTEs
  transactionally, invalidates translations before PPGTT execution, rejects
  VM mutations with `EBUSY` while provider jobs are active, cancels jobs and
  resets the blitter on provider reset, and marks the role wedged on reset
  failure so new jobs fail closed until a successful reset. PPGTT ring
  programming writes PDP0 LRI UDW before LDW and leaves legacy context PDP
  slots zero; populating those slots caused an ESR instruction-error status.
  Persistent VM and reset/wedged-role paths were runtime-validated with
  `./run-tests.sh --igfx`, including multiple mappings, replace, VA reuse,
  read-only rejection, pending-job unmap failing `EIO`, simulated reset
  failure retaining jobs, wedged rejection, and successful reset recovery.
  VBT/OpRegion discovery is read-only and does not publish a display role.
  Bring-up safety also includes a NULL mapped-base check in the VBT probe, an
  early-boot attach refusal when bring-up properties are enabled, removal of
  the temporary PCI alias immediately after attach, and canonical
  `path_to_inst` cleanup; these prevent a crashed validation run from causing
  a boot loop.
  A follow-up hardening test also validated aliased mappings, rejected
  oversized-mapping rollback, independent multi-VM lifecycle, and VM handle
  destruction while a dependent job is pending so provider VM teardown waits
  for final job release. Accelerator isolation/gating hardening is now
  implemented pending hardware validation: core rejects unprivileged job
  submission unless the provider sets `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT`
  (provider descriptor version 5); `igfx` validates job ids, BO/VM mapping
  invariants and only permits the controlled `GDI_JOB_FLAG_TEST_FAULT` hook;
  reset is serialized against the job worker with `is_engine_lock`, and an
  unsafe engine-stop failure marks the role wedged. `gate_f_igfx_isolation`
  adds four-VM same-VA isolation, concurrent multi-VM rounds, same-BO alias,
  controlled engine-fault recovery, pending-job-handle destruction and
  unprivileged child submission checks. An approved `./run-tests.sh --igfx`
  run passed (`rc=0`): `gate-f-igfx-isolation: ok vms=4 jobs=15 alias fault
  pending unpriv`; controlled fault injection logged engine faults
  (`esr=0x1 eir=0x1`, two attempts) and later jobs succeeded. All existing
  synthetic and `igfx` tests passed across full, repeated-full and
  display-only cycles with 43 display restores (21 full + 5 repeated + 17
  display-only), zero restore failures/mismatches, zero pipe-off timeouts and
  zero audio readback/selftest failures. Validation exposed a stale/default
  `DSPSTRIDE_A=0x200` while the firmware plane was disabled; display setup
  now derives the minimum aligned stride from `PIPESRC` and logs `display
  plane disabled; using minimum stride=0x1e00` (2025 pages). Host cleanup
  left only product `gfx`/`gdi` loaded. Display lifecycle hardening and
  observability are hardware-validated: an approved `./run-tests.sh --igfx`
  run passed (`rc=0`) with `gate-f-igfx-display-stress: ok cycles=4
  commits=13 resets=5 events_dropped=86`; the run completed 55 display
  restores (33 full + 5 repeated + 17 display-only) with zero restore
  failures/mismatches, zero pipe-off timeouts and zero audio
  readback/selftest failures, and host cleanup left only product `gfx`/`gdi`
  loaded. Full general GPUVM isolation/security evidence, full
  fault-containment matrix and Gate H hostile-client/zone hardening remain
  future work.
- Driver recovery is external, not an in-driver self-unload timer: module
  unload requires userland `modunload` and cannot help if attach wedges the
  kernel or loses the console. Approved hardware probes must be loaded/bound
  only with serial or network console access and a known-good boot environment
  available for fallback.
- The local `../gfx-drm` `i915` tree (commit `1948268`) supports only up to
  generation 7 and lacks `0x5912`; it is not a base for `igfx` and Linux DRM
  remains semantic reference only.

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


## Full display contract (canonical, v1 compatibility removed)

The earlier restricted display contract has been replaced rather than kept as
a parallel compatibility path. The canonical display API in
`gdi_display.h` and `gdi_display_provider.h` now uses:

- capability-driven connector/encoder/head/plane topology up to 8 connectors,
  8 encoders, 8 heads and 16 planes;
- full mode descriptors with CEA/DisplayID/HDR/VRR/color flags and explicit
  timing/link fields returned in one mode query;
- atomic multi-plane and multi-head commits with source/destination rectangles,
  scaling, rotation, alpha/blending, z-order, extended formats, HDR static
  metadata, color space/colorimetry/transfer properties, VRR ranges and
  per-commit release fences;
- core structural validation plus provider hardware validation, with
  capability-based fail-closed errors rather than a restricted-path check.

The old v1 display descriptors, mode descriptor, commit/query structures and
provider callbacks have been removed. The display ioctl names remain the
canonical `GDI_IOC_DISPLAY_TOPOLOGY`, `GDI_IOC_DISPLAY_MODES`,
`GDI_IOC_DISPLAY_COMMIT` and `GDI_IOC_DISPLAY_COMMIT_QUERY` with the new
payloads; the temporary `_V2` ioctls and duplicate provider fields/callbacks
are gone. `GDI_DISPLAY_VERSION` is now 2 and 32-bit/64-bit structure layouts
are explicitly identical.

The synthetic `vgfx` provider advertises the full feature set and
`gate_e_display_full` covers topology, mode queries, multi-plane
scaling/rotation/alpha/z-order, multi-head commits, extended formats, HDR/VRR
and negative validation. `igfx` builds its topology from VBT connectors with capability descriptors
and modes from the expanded EDID/CEA/DisplayID parser, and implements a
dynamic multi-head/multi-plane display backend. The backend now has
primary/sprite/cursor planes per head, per-plane scaler/rotation/alpha/z-order
programming, generalized snapshot/rollback/restore, extended RGB/YCbCr format
encoding, generalized AVI/GCP/HDR DIP generation, VRR capability gating and
capability-gated DP/eDP/MST/DSC paths. Capabilities are derived from the sink
EDID/DPCD and remain fail-closed; hardware validation of the expanded breadth
is pending before any full `I02`/`C10` claim.

`gate_f_igfx_display_full` is the hardware test for the igfx query and dynamic
primary commit path. An approved `./run-tests.sh --igfx` runtime run passed
with `gate-e-display-full: ok connectors=2 heads=2 planes=3 modes=3 commits=4`
and `gate-f-igfx-display-full: ok connectors=5 modes=2 commit=1920x1080`
(connector count increased from 4 to 5 because the expanded canonical topology
now includes the DPE VBT child). The run completed 56 display restores with
zero restore failures/mismatches, zero pipe-off timeouts and zero audio
readback/selftest failures; host cleanup left only product `gfx`/`gdi` loaded.


## Expanded display hardware breadth (implementation checkpoint)

The `igfx` display path was expanded from the validated single primary-plane
HDMI path to the full-display-breadth implementation:

- display backend state is per-head and per-plane with resource assignment for
  up to three pipes/transcoders/DPLLs, rollback snapshots and dynamic GGTT
  mappings for sprite/cursor planes;
- three planes per head are published (primary, sprite/overlay, cursor), with
  primary plane IDs kept stable for existing connector/head users;
- Gen9.5 universal-plane and cursor programming, pipe scaler programming,
  rotation/alpha/z-order controls, extended RGB/YCbCr format encodings,
  generalized AVI/GCP/HDR static DIP generation and VRR capability gating are
  implemented;
- the EDID parser now handles base detailed timings, standard timing table
  entries, CEA-861/CTA video/audio/vendor blocks, HDMI/HF-VSDB capability
  blocks, HDR static metadata, YCbCr/deep-color/SCDC/HDMI 2.0/VRR capability
  discovery and DisplayID type I detailed timings;
- DP/eDP DPCD probing, link-training helpers, MST payload programming and DSC
  PPS programming paths are capability-gated for DP connectors;
- `gate_f_igfx_display_features` exercises the new topology, multi-plane
  overlay/cursor commit, scaling, alpha/z-order, 10-bit validation and
  VRR/HDR capability gating.

This work passed an approved `./run-tests.sh --igfx` runtime validation run
(`rc=0`): `gate-f-igfx-display-features: ok planes=15 commit=1920x1080`,
`gate-f-igfx-display-full: ok connectors=5 modes=9 commit=1920x1080`,
`gate-f-igfx-display-stress: ok cycles=4 commits=15 resets=5
events_dropped=86`, and all synthetic and existing igfx tests passed across
full, repeated-full and display-only cycles. The run completed 58 display
restores with zero restore failures/mismatches, zero pipe-off timeouts, three
successful audio selftests, one injected engine fault with accelerator reset
recovery, and clean host teardown (only product `gfx`/`gdi` remained loaded).
The expanded EDID parser now reports 9 modes for the test sink. This is
commit/register/lifecycle evidence for the new multi-plane/overlay/cursor and
scaling/alpha/z-order path; visual output for those planes and
sink-dependent HDR/VRR/DP/MST/DSC behavior remain unvalidated or
capability-gated.


## Accelerator `I01` hardening checkpoint

Added explicit job cancellation (`GDI_IOC_JOB_CANCEL`), per-job timeout
(`gjs_timeout_ns`, `GDI_JOB_VERSION 3`), provider cancel/timeout integration,
VM mapping replacement-limit fix and writable-mapping preference, `igfx`
stuck-job cancel/timeout support, PPGTT allocation rollback with controlled
fault-injection hook, and new synthetic/hardware hardening tests
(`gate_d_job_cancel`, `gate_f_igfx_cancel`, `gate_f_igfx_gpuvm`,
`gate_f_igfx_fault_scanout`, `gate_f_igfx_reset_stress`). See
`docs/gfx/accelerator-hardening.md` for the state/error matrix. Static
validation passed. An approved `./run-tests.sh --igfx` runtime validation run
passed (`rc=0`) with `gate-d-job-cancel: ok cancel timeout replace`,
`gate-f-igfx-cancel: ok cancel timeout wedged reset`,
`gate-f-igfx-gpuvm: ok multiclient alias readonly busy fault limit`,
`gate-f-igfx-fault-scanout: ok fault timeout wedged reset scanout` and
`gate-f-igfx-reset-stress: ok cycles=10 faults=10 timeouts=10`, 59 display
restores with zero failures/mismatches, three audio selftests, 13 injected
engine faults, 32 accelerator resets and clean host teardown. The harness audio
selftest check now uses baseline-counted `/var/adm/messages` inspection because
stress logging can wrap the dmesg ring.
