# Gfx lifecycle and locking rationale

This document explains the implementation lifetime model behind
`docs/gfx/decisions.md`. The long-term roadmap is in
`illumos-gfx-implementation-handoff.md`.

## Locking and registry model

All core registries and identity state are protected by a single `gdi_lock` in
`gdi`:

- display and accelerator provider lists;
- memory-domain list;
- per-open client list;
- BO/export/attachment state;
- clone-id and object ID allocators.

The `gfx` driver shim forwards device-node operations to core entry points.
Records are allocated with `KM_SLEEP` before taking `gdi_lock`, and minor-node
creation/removal is performed outside the lock.

## Providers and opens

Registration validates role structure size/version/name/capability bits, rejects
duplicate descriptors or names in the same role, reserves the lowest free role
instance, publishes the role node, then marks the provider published. A combined
driver owns its shared private context until both role records are released.

Unregistration marks the provider withdrawn and removes the active node
immediately. It does not wait for references to drain: each open, export, BO,
mapping, attachment and synthetic scanout/job reference holds an explicit
provider reference, and the last reference frees the record. This allows the
provider module to unload while storage remains pinned/quarantined.

Each `open(9E)` allocates a per-open record and clone identifier in upper minor
bits. Independent opens are isolated; `dup`, `fork` and descriptor passing share
the same file-description identity. `close(9E)` tears down that open's handles
and attachments. PID is never used as client identity.

## Exported FDs

Exported FDs are private core file descriptions representing canonical objects
plus rights. They follow the native vnode lifetime:

- `vop_close` handles per-close state only and does not destroy the object.
- `vop_inactive` drops the FD object reference and frees the vnode when the vnode
  reference count reaches zero.
- `falloc` returns a file with `f_tlock` held; `setf` transfers the reference
  into the descriptor table and the caller releases `f_tlock`.
- Rollback after `setf` uses `closeandsetf(fd, NULL)`; never call `unfalloc`
  after `setf`.

`dup`, `fork` and descriptor passing share the same exported object reference; a
fresh import creates a new per-open handle to the same canonical object. Export
must install atomically with `FD_CLOEXEC` and roll back cleanly if descriptor
allocation or copyout fails.

## BOs, mappings and attachments

Each handle, export, mapping and attachment holds an explicit BO reference. The
BO also references its creating open's accounting context, so the byte charge
survives exporter handle close and persists until final BO release. Closing an
open removes that open's handles/attachments but does not free BOs pinned by
other references.

CPU mappings use the `devmap` entry point on the display/render node. The offset
encodes the per-open handle and BO offset. The devmap entry holds a temporary BO
reference across setup; the map callback takes the mapping reference.
`devmap_dup` takes another reference for inherited mappings, and partial unmap
creates references for surviving regions before releasing the old mapping
reference.

Attachments reference the BO, current provider and target domain. Same-domain
attachments are always valid; cross-domain attachments require compatible import
capabilities and IOMMU requirements. Synthetic scanout/job flags use this same
path with role checks until first-class Gate D/E objects exist.

## Synchronization objects (Gate D)

Fences, binary sync objects and timelines are core-owned and live in their own
registry protected by `gdi_lock`. Every per-open handle and export holds an
explicit sync reference; handle destroy, open teardown and export release drop
those references independently.

- Waiters block on a single core `gdi_sync_cv` broadcast with `gdi_lock` held.
  Every state change broadcasts and calls `pollwakeup`; no completion or lock
  is ever held while blocking on hardware or another subsystem.
- Delayed test-source fences schedule a `timeout(9F)` callback. The pending
  timer owns an explicit reference so the fence cannot be freed while a
  callback may run; the callback clears the pending flag and drops the timer
  reference. With a live timer the fence is retained (at most the 60s max
  delay) and blocks module unload, which keeps the callout safe.
- Userspace signals reset error only binary objects and advance timelines;
  completion-fence signal, error and reset fail `EACCES` so untrusted clients
  cannot forge hardware completion. Error status is terminal and propagates
  `EIO` to waiters and `POLLERR` to pollers.
- Provider withdrawal walks the sync registry and errors every object bound to
  the withdrawing role before removing the node, so no waiter can hang on a
  completion that can no longer arrive. Quarantined objects keep supporting
  query, wait and destroy under the same reference rules as BOs.

## Accelerator VMs, jobs and reset (Gate D)

VMs and jobs live in core registries under `gdi_lock`, with per-open handle
tables and canonical object IDs like BOs and sync objects.

- A VM holds one reference to its provider and one BO reference per binding.
  VM handles hold VM references; destroying a handle drops only that handle's
  reference, so a job that references the VM keeps it and its bindings alive.
  Replacing or unbinding a mapping drops the mapping's BO reference; this is
  the point where backing storage may be reclaimed if no other reference
  (handle, export, job, mapping) remains. The VA range itself is reusable as
  soon as the unbind completes.
- A job has an active execution reference plus one reference per job handle.
  Terminalization drops the active reference; handle destruction drops the
  handle reference; the job is freed when both are gone. A delayed test job
  holds an extra reference while its `timeout(9F)` is pending, and the timer
  callback drops it, so callbacks never race job destruction.
- A job holds explicit references to its VM, explicit BO and dependency sync
  objects. Those references are the snapshot that guarantees late completion,
  handle close or VA reuse cannot free backing memory while the job is active.
- Job progress is driven under `gdi_lock` whenever a dependency sync object
  changes state (signal, timer completion, error, withdrawal). Iteration holds
  a temporary job reference and restarts after any terminalization so freeing a
  job can never invalidate the scan.
- Reset and provider withdrawal terminalize matching pending/active jobs under
  the same lock. The failed-reset test flag returns before changing any state.
  Withdrawal errors provider-bound sync objects first and then terminalizes
  provider-bound jobs; no provider callbacks are invoked while holding core
  locks.

## Engines, queues and scheduler helpers (Gate D)

Engine descriptors are copied into the provider record at registration, so
provider-owned descriptor memory is not referenced after registration returns.
Queue records are core-owned with per-open handles and canonical ids; a queue
handle holds one queue reference and each accepted job holds another. Destroying
a queue handle marks the queue detached and drops the handle reference; live
jobs keep the queue and its provider reference alive until they terminalize and
are freed.

The software scheduler runs under `gdi_lock` from dependency progress, job
terminalization and submission. It scans the bounded queue and job registries
(no provider callbacks, no sleeping), selects one runnable queue head per pass
and dispatches it. Reentrant dispatch caused by an immediately terminalizing
job is collapsed with an active/rerun flag instead of recursion, and every job
handled by the scheduler holds a temporary reference across activation or
terminalization so freeing cannot invalidate a scan.

## Provider completion callbacks (Gate D)

`gao_submit_job` (or the older `gao_submit` fallback) and `gao_cancel`
execute with `gdi_lock` held. They must not sleep, allocate blocking memory,
call any gfx core entry point, or invoke another provider. A provider that
needs deferred work schedules its own taskq, timer or interrupt and later
calls `gdi_accel_job_complete(provider, job_id, status)` from thread or
high-level interrupt context; that KPI takes `gdi_lock`, looks up the
provider and job, and terminalizes the job if it is still active and
provider-owned. If the provider withdrew, the job was reset, or the job is
already terminal, the completion is ignored and returns success, so late DMA
or timer completion cannot double-release storage or change terminal state.
The `igfx` provider dispatches BO jobs to a single-thread DDI taskq
from `gao_submit_job`, marks jobs canceled from `gao_cancel`, and drains and
destroys the taskq during provider unregister/teardown before freeing state.
Its high-level interrupt handler only acknowledges the GT IIR and dispatches a
separate interrupt taskq with `DDI_NOSLEEP`; that taskq signals the job condvar
without calling core entry points from interrupt context. Teardown disables
and removes the DDI interrupt, then drains both taskqs before destroying the
provider state.

Provider callback bookkeeping uses its own lock (for vgfx, `vs_lock`), always
acquired after `gdi_lock`. Callback paths release their own lock before
entering the core KPI, so there is no reverse lock order. Provider detach
unregisters the role (which cancels bound jobs), drains any in-flight
completion callbacks, and only then frees provider state.

## Display ownership, commits and events (Gate E)

Display provider descriptors and topology are copied at registration. A
provider record also carries display ownership (an open reference held while
an open owns the display), the ownership generation, power state, active
scanout entries and display callback table. Display commits are core objects
with an active execution reference plus one reference per handle, and hold
explicit references to every committed BO, every input sync object, their
provider, and their completion and release fences. Terminalization drops the
execution reference and BO/dependency references; the commit is freed when
its last handle and temporary progress reference drop.

Active scanout entries hold their own BO reference and release-fence
reference, independent of the commit handle. Superseding a plane, disabling
scanout, reset, ownership loss or provider withdrawal signals the release
fence and drops the scanout BO reference. Failed reset or failed disable
callback leaves scanout and commits pinned instead of pretending quiescence.
Provider withdrawal is required to quiesce display scanout before unregistering
so core can release scanout safely; renderer storage remains alive through its
own handles, exports or jobs.

Display provider callbacks (`gdo_validate`, `gdo_commit`, `gdo_cancel`,
`gdo_disable_scanout`, `gdo_set_power`, `gdo_reset`, `gdo_suspend`,
`gdo_resume`) run under `gdi_lock` and must not sleep or call core entry
points.  Accelerator `gao_suspend`/`gao_resume` follow the same rule.  Suspend
callbacks must return only after hardware quiescence; `ENOTSUP` reports an
unsupported shared-power combination without changing role state, while any
other failure leaves storage pinned and lets the core mark the role WEDGED. `gdi_display_commit_complete()` takes
`gdi_lock` and safely ignores completions for withdrawn providers, reset
commits or already-terminal commits. Provider completion bookkeeping uses its
own lock after `gdi_lock`, and provider detach drains in-flight display and job
completion callbacks before freeing state.

## Role suspend/resume ordering

Core role suspend calls the provider suspend callback while holding
`gdi_lock` and the role is still `ONLINE`.  On success the core transitions
the role to `SUSPENDED`, terminalizes role-bound display commits/jobs and
releases scanout references; the provider callback is responsible for
quiescing hardware first.  If the callback fails, the core transitions the
role to `WEDGED` with `SUSPEND_FAILED` and does not terminalize jobs or
release storage.  Resume transitions `SUSPENDED` to `RESUMING`, invokes the
optional resume callback, then transitions to `ONLINE`; callback failure
wedges the role with `RESUME_FAILED`.  Combined providers own shared
clock/power/IRQ dependencies explicitly: `igfx` allows one role to suspend
while the other remains online and returns `ENOTSUP` when both roles would be
suspended through the role API (shared power-down/up ordering is reserved for
system suspend).  Split synthetic providers (`vgfxd`/`vgfxa`) and the
combined synthetic provider (`vgfx`) implement independent role callbacks and
can suspend both roles without shared hardware constraints.

Display event queues are fixed per-open ring buffers, so event posting under
`gdi_lock` cannot allocate or sleep. Overflow drops new records, increments
the open's dropped counter and preserves sequence gaps. Poll waiters register
on the per-open pollhead; event posting and provider withdrawal wake them.

## Split provider modules (Gate E)

`vgfxd` and `vgfxa` are separate kernel modules built from the synthetic
provider implementation with compile-time role and name-prefix selection. Each
module owns its own soft state, provider record, memory-domain entries and
completion pools; neither calls the other. The combined `vgfx` module continues
to register both roles against one shared context. Role records and domain
entries are still core-owned registrations pinned by opens, BOs, exports,
attachments, commits and scanout references, so module unload withdraws only
that role and its nodes while existing core objects remain safe to query,
teardown or complete. Module reload attaches a fresh role instance and new
opens see only the new provider; quarantined handles remain bound to the old
role record until their final references drop.

## Display leases (Gate E)

Lease objects live in their own core list under `gdi_lock`. Each lease holds
an explicit provider reference and creator-open reference; each per-open lease
handle and exported FD holds a lease reference. When the last handle, export
and provider owner-lease reference drop, the lease is freed and releases the
creator open reference. Revocation marks the lease terminal (`REVOKED`) under
the same lock and, if the lease backs current ownership, runs the ownership
loss path (scanout release, commit terminalization, owner clear, release-fence
signaling and event posting). Open teardown revokes leases created by that
open before clearing its own ownership and handles; provider withdrawal revokes
all leases bound to that display provider before dropping ownership. Lease
FD export/import uses the same vnode/file lifetime rules as BOs and fences.

## Render delegation and FD zones (Gate E)

Accelerator delegation objects live in their own core list under `gdi_lock`.
Each delegation holds an explicit provider reference and creator-open
reference; per-open delegation handles and exported FDs hold delegation
references. Delegation revocation only marks the object `REVOKED` and bumps
its generation, so imported handles immediately lose capability checks while
already-created queues/jobs and base render access remain valid. Creator-open
close revokes delegations before removing handles; accelerator provider
withdrawal revokes all delegations bound to that provider. Delegation and
lease handles store their granted rights; export requires the handle's EXPORT
right and requested rights within the granted set. Cross-zone FD
transfer checks compare the importing open's stored credential zone id with
the exporting open's zone id recorded in the export object before any handle is
created.

## Memory domains

Domains are registry entries with owner, name, capability set, import mask,
alignment, byte/address/segment limits and IOMMU capability/requirement masks.
BO creation charges the global pool, creating client and domain before storage
allocation; the charge is released only at final BO free.

Allocation, attachment and mapping paths honor synthetic failure flags so
rollback can be tested deterministically. Domain unregistration withdraws active
lookup immediately and frees the entry only when the last BO/attachment reference
drops.

## Cross-role boundary

There are no provider-to-provider callbacks or LDI node opens between roles.
Cross-role work is core-mediated through BOs, domains and future fence/event/
lease contracts. Gate D/E additions must extend the lock graph, callback matrix
and withdrawal protocol before new object types are introduced.
