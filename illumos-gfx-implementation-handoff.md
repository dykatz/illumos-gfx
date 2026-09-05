# Handoff: illumos-native GPU framework and implementation roadmap

Revision: 3 — 2026-09-05  
Working subsystem name: **gfx**  
Status: implementation specification; interfaces remain experimental until the stabilization gate.

This document supersedes the original handoff for planning purposes. It incorporates the adversarial review and the subsequent hardware-validation decisions. It is self-contained. No framework implementation or hardware support is claimed by this document.

## 1. Mission and success criteria

Build an illumos-native graphics framework using illumos driver and kernel conventions, without adopting Linux DRM core as its in-kernel foundation. Provide common object lifetime, buffer sharing, synchronization, device discovery, display control, scheduling support and observability, with hardware implementation behind an evolving provider interface.

Validate the architecture against four cases:

1. Intel integrated graphics using shared system memory: **igfx**.
2. NVIDIA discrete graphics using actual VRAM: **nvturinggfx**, initially one Turing-based GeForce GTX 16-series variant; later architectures require separate milestones.
3. A VirtualBox graphics controller: **vboxgfx**, initially one explicit controller configuration.
4. Independent rendering and display providers, as on Rockchip + Mali: initially synthetic, then a selected ARM board using provisional names **maligfx** and **rkgfx**.

The fourth case is a topology requirement, orthogonal to memory architecture. Shared RAM does not imply a shared address space, shared DMA mapping, coherent access or a combined display/render driver.

The deliverable is a validated framework with narrowly scoped demonstration providers. Production support for entire GPU families is a later program. A synthetic demonstration must never be presented as evidence of physical DMA correctness or accelerated graphics support.

## 2. Binding architectural decisions

- Use `dev_info_t`, `dev_ops`, `cb_ops`, DDI/DKI, DDI DMA, `devmap`, task queues, interrupts, kstats, DTrace, mdb/kmdb, devfsadm and normal illumos build conventions.
- Publish `/dev/gfx/cardN` for supported display/control functionality and `/dev/gfx/renderN` for supported rendering functionality. Publish only meaningful nodes.
- Support render-only, display-only and combined providers. Optional operation groups must be capability-gated and validated at registration.
- Do not infer device relationships from node numbers. Use stable identity and explicit capabilities. One display device may work with multiple rendering devices.
- Keep common contracts native. Linux interfaces are semantic references; userspace compatibility requires concrete ports and tests.
- Keep provider KPI evolvable. Do not promise a stable third-party binary driver ABI.
- Keep prototype UAPI explicitly experimental. Stabilize reviewed portions only after hardware and existing userspace exercise them.
- Preserve a synthetic fault-injection provider named **vgfx**. It is not a virtio-gpu driver and must not be named `viogfx`.
- Grow tests, documentation, `libgfx`, packaging and observability with every feature. They are not final cleanup phases.
- Implement all expected GBM public API surface against a pinned upstream baseline over time. Initial feature support is an explicit subset; unsupported usage must be reported correctly. No claim of complete GBM compatibility until tested.

### Non-goals for the prototype

No wholesale Linux DRM import; no Linux kernel-internal structure ABI; no production multi-generation Intel/NVIDIA support; no automatic compatibility with proprietary NVIDIA userspace; no assumption that a libdrm naming shim ports Mesa; no universal cross-device zero-copy guarantee.

Protected content, GPU virtualization/passthrough, SVM/PASID, recoverable GPU page faults, arbitrary user-memory registration, HDR, VRR and complex display topologies are deferred unless needed by the exact selected baseline. Advertise them as unsupported. Define extension boundaries rather than implementing placeholder success paths.

## 3. Target selection and feasibility gate

Before hardware bring-up, commit `docs/gfx/targets.md` with exact hardware, PCI IDs or firmware identifiers, revisions, firmware, boot configuration, output path, documentation sources and reproducible test commands.

| Provider | Initial selection | Required architectural evidence |
| --- | --- | --- |
| igfx | One Intel iGPU generation and PCI-ID allowlist; exact device selected in Gate A | Shared system-memory backing, GPU mappings, correct CPU/GPU transitions, actual execution and one display path |
| nvturinggfx | One Turing-based GeForce GTX 16-series board/variant, identified precisely in Gate A | Actual VRAM allocation, upload/download, execution using VRAM, CPU-visibility constraints, bounded residency and recovery |
| vboxgfx | One VirtualBox release, host configuration and controller selected in Gate A | Guest resources, guest/host protocol, asynchronous completion where supported, presentation and resize |
| maligfx + rkgfx | One Rockchip SoC, board, Mali architecture and display output selected before physical ARM work | Independent drivers sharing storage and synchronization across their own mappings and lifetimes |
| vgfx | Deterministic software provider with combined and split configurations | Contract tests, resource limits, failure injection and concurrency stress |

### NVIDIA scope

Use the working provider name `nvturinggfx`. The requested “1600+” target means a Turing architectural baseline, starting with one GeForce GTX 16-series board [R13]. Select the exact GPU, board variant and PCI IDs in Gate A. A marketing-number threshold is not a support allowlist; additional Turing devices and later architectures require explicit validation milestones.

NVIDIA's published open kernel modules support Turing and later through their GSP-based design [R4]. This makes them an additional implementation reference, not a ready-made illumos provider. Assess reusable components and licensing individually, preserve the native gfx boundary, and select and document the firmware/initialization approach rather than assuming that GSP support automatically completes bring-up.

The feasibility report must identify a viable initialization, firmware, GPUVM, submission and reset approach for the chosen Turing GPU. Assess NVIDIA open kernel module sources, published hardware documentation and Nouveau sources with provenance review. Pin required firmware versions and interfaces, verify availability and redistribution terms, and define handling of missing or incompatible firmware. If using GSP, include firmware startup, communication, failure detection and recovery in the bring-up plan. Do not assume Linux kernel modules or proprietary user libraries work through the new native API.

If this target is blocked, record the blocker and continue framework work, but leave discrete-hardware validation incomplete. Do not silently substitute hardware or mark synthetic VRAM as physical validation.

### VirtualBox scope

Select VBoxVGA, VBoxSVGA or VMSVGA explicitly. They are different device interfaces; VMSVGA emulates VMware SVGA [R5]. Record the selected controller in capabilities and tests even if the module remains named `vboxgfx`.

Separate display-only acceptance from accelerated rendering. A framebuffer and resize demonstration does not validate a 3D submission path. If acceleration is deferred, expose no fake rendering capability and state the coverage limit. Guest integration services beyond graphics remain separate.

### ARM prerequisites

Verify the actual illumos port's support for device discovery, MMIO, interrupts, DMA, relevant IOMMUs, clocks, resets, regulators and power domains. Enumerate display bridge, PHY and panel dependencies for the selected output. Missing platform support is a separately tracked dependency; do not assume Linux device-tree bindings imply illumos implementation.

Do not hard-code PCI-only assumptions into `gfx_device`. Hardware attachment and platform resource management remain provider responsibilities. Record CPU/page-size assumptions and the supported data models.

## 4. Ownership and component boundaries

| Layer | Owns |
| --- | --- |
| gfx core | Provider registration, device lifecycle, capability validation, node dispatch, object namespaces, shared contracts |
| gfx memory/sharing | BO references, export identity, attachment contracts, accounting, reservation coordination and CPU-access semantics |
| gfx synchronization | Fences, binary/timeline objects, waits, errors and FD contracts |
| gfx scheduling/VM | Optional scheduling support, job lifecycle, dependency handling, VM-range transactions and provider callbacks |
| gfx display | Display objects, atomic transactions, ownership, leases, event contracts and topology snapshots |
| Hardware provider | Hardware discovery, resources, firmware, interrupts, DMA setup, device memory, GPU page tables, execution, display programming and reset |
| libgfx | Typed wrappers, discovery, errors and native object operations |
| Mesa/GBM/compositor ports | Graphics API implementation, hardware command generation, allocation policy, presentation integration and protocol adaptation |

Common submission envelopes do not imply common hardware command encoding. Define namespaced provider extensions for command descriptors and hardware-specific queries, with validation and versioning rules.

Scheduling helpers must not require every device to have software-scheduled engines. Record hardware/firmware scheduling and preemption capabilities. Display-only drivers require neither render queues nor GPUVM.

## 5. Required contracts before broad implementation

### 5.1 Open-file identity and exported descriptors

Resolve the illumos file model before implementing handle tables. Character-driver opens/closes are device-oriented and do not provide a simple one-open/one-close lifecycle [R1, R2]. Prototype clone minors or another justified native file/vnode mechanism.

Define independent opens versus `dup`, `fork`, descriptor passing and mappings. Never use PID as client identity. Document how ioctl, poll and mapping callbacks recover the correct client, how credentials are checked, and when final teardown occurs.

Define distinct BO, fence, timeline and lease FD types. Imports must validate object type and rights, not trust a numerical FD. Specify supported `mmap`, poll and query behavior for each type. Some opaque synchronization FDs may support only import/export; event-loop waiting must still have a supported path.

FD creation must provide atomic close-on-exec. Define reservation, installation, publication and rollback, including allocation failure and `copyout` failure. Decide supported transport for cross-process FD passing and test it. Exported objects must hold the provider/module resources needed for safe eventual destruction.

### 5.2 Object and mapping lifetimes

Separate handle removal, open-file lifetime, BO storage lifetime, CPU mapping lifetime, per-device DMA attachment lifetime, VM binding lifetime and active scanout/job references. Destruction of a handle drops a reference; it does not cancel unrelated references.

Specify inherited mappings, partial unmaps, protection changes where supported and mapping-token authorization. Implement mapping duplication callbacks as required [R3]. A guessed or stale mapping token must not expose another client's storage. Publish rules for token and handle reuse, including wraparound.

Model references explicitly and prevent import/re-export cycles from retaining objects forever. Maintain one canonical storage identity across aliases so reservation locking and accounting cannot be bypassed by reimport.

### 5.3 BO storage, residency and CPU access

Represent storage independently of a single device address. Each importer gets its own attachment and DMA mappings; GPU virtual addresses are separate again. Preserve address-width, segment-count, alignment and coherency constraints.

Prototype baseline: bounded pinned system-memory buffers, and bounded resident VRAM allocations for `nvturinggfx`. Migration and eviction may be deferred with predictable allocation failure. Do not claim migration coverage until implemented and tested.

Specify allocation charges, pinning limits, zeroing before exposure, placement queries, CPU mapping eligibility, CPU-visible aperture limits and transfer paths. When movement is implemented, require mapping invalidation, importer coordination and completion before storage reuse.

Define CPU access begin/end, direction, range/alignment behavior and cache attributes. Execution fences and cache maintenance serve different purposes [R6]. Persistent mappings do not imply continuously coherent access. Reject unsupported protected-buffer requests until end-to-end protection exists.

### 5.4 Image layouts and sharing

BOs describe storage; image/framebuffer views describe dimensions, format, modifier, plane count, strides, offsets and auxiliary storage. Validate all planes against allocation sizes with overflow-safe arithmetic. Document multi-plane images using one or several storage objects.

Negotiate combined render/import/scanout requirements before allocation. Neither the renderer nor the display always owns allocation. Start with a mutually supported linear format, then add a multi-plane case and non-linear modifiers where targets support them.

Expose compatibility queries and explicit failure reasons. Unsupported zero-copy paths may use an identified userspace copy/conversion fallback. Record copies in telemetry; do not call a copied path zero-copy.

### 5.5 Synchronization

Specify one-shot completion fences, mutable binary sync objects, persistent timelines and exported snapshots as distinct concepts. Define monotonic point rules, wait-before-signal/submit behavior, availability versus completion, wait-any/all, timeout clock, interruption and error queries.

Use immutable terminal status for completion fences. Kernel-certified hardware completion must not be forgeable through a userspace-signallable object. An untrusted client may damage its own shared content, but must not release hardware-owned memory by falsely signalling completion.

Define implicit synchronization policy and bridges to explicit synchronization. Avoid hidden CPU waits that serialize all work. Provide integration with illumos event loops. Export/import semantics must match the selected EGL/Wayland/Vulkan paths; a pollable fence is not interchangeable with a shared timeline [R7, R8].

For display, distinguish render completion, commit acceptance, presentation and release of the previously scanned-out buffer. Never allow overwrite while scanout still reads it.

### 5.6 Submission and GPUVM transactions

Define validated input snapshots, queue ownership, engine capabilities, job admission limits and submission acceptance. Specify safe retry behavior if a job is accepted but returning its result fails. Provide a queryable identifier or another reviewed mechanism to resolve ambiguous acceptance; blindly retrying must not duplicate work.

Define VM bind/unbind/replace atomicity, VA reservation, mapping permissions, ordering with jobs, GPU translation invalidation and the exact point at which VA/backing reuse is permitted. Account for indirect command buffers and writable command memory. Copying an ioctl structure alone does not prevent command mutation after validation.

Define queue ordering only to the extent supported by the advertised queue contract. Document cross-engine dependencies, priority permissions, starvation limits, dependency cycles and unsignalled client dependencies. Every accepted job must reach a terminal state or a documented quarantined state with userspace notified and resources retained safely.

### 5.7 Security and zone isolation

Before unprivileged submission, demonstrate GPU address isolation, restrictions on privileged commands/registers, page-table protection, buffer clearing and fault containment. Hardware enforcement or command validation must cover indirect execution and validation/execution races.

GPUVM and the system IOMMU have separate responsibilities. Unsupported isolation means submission stays restricted; node separation alone is insufficient.

Apply per-client and per-zone limits to memory, pins, mappings, queues, jobs, sync objects, exports and events. Define shared allocation accounting after exporter exit, anti-laundering behavior and cleanup during zone shutdown. Privileged controls include global reset/debug, priority elevation and sensitive telemetry.

Render-node delegation must specify whether open or transferred FDs retain access after delegation changes. Define cross-zone transfers explicitly; filesystem permissions alone do not define revocation. Do not promise that a shared physical GPU reset cannot affect another zone.

### 5.8 Concurrency and provider callbacks

Publish a lock graph and callback matrix before multi-object operations. For each callback record execution context, whether it may sleep, held locks, reentrancy, ownership transfer, cancellation and allowed failure modes.

A lock-class hierarchy alone is insufficient. Deduplicate imported aliases and define canonical ordering or an acquisition/retry scheme within BO and VM lock classes. Do not wait on hardware or allocate indefinitely while holding locks required for completion, reclaim or reset. Audit task-queue dependencies and interrupt lock levels.

Registration must validate operation-group dependencies and provider structure sizes. Unregistration must have documented draining and failure semantics; do not freeze the original unconditional `void unregister()` signature before resolving lifetime requirements.

### 5.9 Reset, removal and power

Document device states including initializing, online, suspended, resetting, wedged, withdrawn and dead, with permitted transitions and operations. Logical withdrawal rejects new work; it is distinct from hardware quiescence and final object destruction.

Critical invariant: notification of failure must never permit backing memory reuse while hardware can still access it. If quiescence cannot be established, retain/quarantine resources and report a wedged device. Prevent premature reuse through imports and VM operations as well as local BO destruction.

Specify reset scope, failed reset, stale interrupts, completion generations and jobs affected by reset. Do not replay arbitrary accepted work without a defined replay contract. Quiesce callbacks must obey illumos execution restrictions rather than reuse sleeping teardown paths blindly.

Specify existing mappings after removal and make the selected behavior compatible with userspace; do not casually rely on fatal mapping signals [R9]. Define poll wakeups and errors for dying devices. Distinguish connector disconnect, physical device removal and driver withdrawal.

Define suspend/resume ordering across importers, exporters, clocks and power domains. Test saved state, lost contents and reinitialization according to capabilities. Preserve console recovery before physical modesetting experiments.

### 5.10 Display, ownership and events

Expose connectors, heads, planes, framebuffer views, property blobs and atomic state. Keep hidden routing/encoder details private unless public exposure is necessary. Provider validation must still account for shared clocks, bandwidth and routing resources.

Specify validation-only commits, blocking/nonblocking commits, input fences, completion semantics, transaction rejection and failure after hardware programming begins. Define stable topology snapshots or generation/retry rules.

Define display ownership acquisition, handoff, revocation, compositor death and console restoration. A privileged card open alone does not arbitrate competing owners. Display leases must specify resource closure, shared-resource constraints, revocation and pending-commit behavior.

Events require type/length/version framing, sequence numbers, a documented timestamp clock, bounded queues, overflow recovery, nonblocking reads and poll behavior. Loss of an event must not cause indefinite retention of resources with no queryable recovery path.

## 6. UAPI and userspace integration

### ABI rules

Use fixed-width fields, explicit padding, bounded arrays and a documented size/extension strategy. Assert layouts for supported ILP32/LP64 models. Keep kernel pointers private; explicitly marshal user addresses with range checks. Define byte order, unknown flags, reserved fields, zeroed output and capability namespaces.

Private object handles and discoverable display IDs are different namespaces. Define authority checks independently of whether an ID can be discovered. Pin exact errno choices in `gfx.4i`; do not leave alternatives such as “EINVAL or equivalent” in released contracts.

Prototype negotiation must report an experimental revision. Incompatible prototype changes require coordinated consumers and release notes. Stable additions use reviewed extensibility rules, old/new compatibility tests and a published supported matrix. A provider KPI version is not the userspace ABI version.

### Integration matrix required in Gate A

| Consumer | Required decision and evidence |
| --- | --- |
| libgfx | Native wrappers developed with each ioctl, consistent errors and lifetime ownership |
| Mesa OpenGL | Exact commit, selected driver/backend per accelerated target, discovery and submission adaptation |
| EGL/GBM | Pinned API/symbol baseline, allocator backend, import/export, modifiers and map semantics |
| Wayland compositor | One named compositor/version, display backend, buffer allocation, synchronization and presentation path |
| Vulkan | Exact driver/WSI path and explicit scope; device loss and external synchronization tests before claims |
| Xorg/Xwayland | Separate named rendering/presentation paths and milestones; no assumed support from Wayland alone |
| libdrm compatibility | Selected libdrm-like entry points, source/binary compatibility statement and coexistence plan |

Use a separately named compatibility library such as `libgfxdrm` while proving the boundary; avoid inadvertently replacing an installed libdrm. Preserve the goal of familiar entry-point names. Likewise resolve GBM backend versus separately packaged implementation and SONAME ownership before installing `libgbm`.

For Mali, plan an equivalent to Mesa's render-only/display integration, rather than assuming a render node includes display support [R10]. A software-rendered compositor is an early display proof; hardware rendering is a separate required gate for accelerated targets.

## 7. Source and documentation organization

Suggested logical layout; architecture-specific placement and makefiles must follow the target illumos tree's actual conventions. Create directories when needed, not empty vendor scaffolding for unsupported families.

| Location | Contents |
| --- | --- |
| `usr/src/uts/common/sys/gfx/` | Experimental UAPI, internal types, provider ops, BO/share/sync/VM/display contracts |
| `usr/src/uts/common/io/gfx/` | Core, nodes, ioctl dispatch, objects, BOs, sharing, sync, scheduler, VM, KMS, leases, events, power, faults, kstats and tracing |
| Provider directories in appropriate platform trees | vgfx, igfx, nvturinggfx, vboxgfx; later maligfx and rkgfx |
| `usr/src/lib/libgfx/` | Public native library, mapfiles and tests |
| Userspace integration repositories/patch queues | Mesa, GBM, compositor, Xorg/Xwayland changes pinned to exact revisions |
| `usr/src/cmd/gfxinfo/`, `gfxadm/` | Read-only discovery and privileged administration |
| `usr/src/test/os-tests/tests/gfx/` | ABI, file, BO, share, sync, VM, scheduler, KMS, zones, faults, split-provider and hardware tests |
| `docs/gfx/` | Decisions, targets, lifecycle, locking, compatibility, threat model, test matrix and evidence |
| Normal illumos packaging/manpage trees | IPS manifests, module/dependency metadata, library packages and manuals |

Required manuals: `gfx.4d`, `gfx.4i`, `libgfx.3lib`, the chosen compatibility/GBM library pages, `gfx_provider_register.9f`, `gfx_provider.9s`, `gfxinfo.1` and `gfxadm.1m` using the target tree's section conventions.

`gfxinfo` must expose device identity, independent nodes, memory/engine/display capabilities, layouts, experimental ABI status and relationships without inventing fixed pairings. `gfxadm` must support permitted reset, ownership/lease inspection, object counts and diagnostic collection. FMA integration records fatal/wedged and repeated-reset events with a documented schema.

## 8. Implementation gates and dependencies

Gate letters express dependencies, not a demand to finish every hardware driver serially. Begin feasibility work early and interleave provider experiments with common implementation. Failed gates remain visible; documentation of a blocker is not a pass.

### Gate A — Feasibility and contract decisions

Deliver exact target profiles, the userspace integration matrix, initial threat model, lifetime/reference model, open-file/FD mechanism and callback/locking design. Identify hardware documentation and firmware provenance, platform dependencies and test access.

Pass when the selected implementation paths are documented and runnable prototypes establish native open identity and FD feasibility. Decisions not needed for the first PR can remain open with a named blocking gate. Exact hardware selection blocks hardware work, not compilation of the synthetic core.

### Gate B — Minimal native skeleton

Deliver provider registration, capability validation, optional card/render publication, version/capability queries, `libgfx` wrappers and `gfxinfo`, basic counters, build/package integration and manual descriptions.

Pass tests for duplicate registration, independent opens, duplicated descriptors, separate namespaces, wrong-node rejection, unsupported operations, registration failure cleanup and withdrawal. Exercise render-only, display-only and combined registration configurations.

### Gate C — Storage, mappings and FD sharing

Deliver BOs, bounded accounting, canonical identity, CPU mappings/access contract, exports/imports and per-device attachments. Extend the synthetic providers with distinct address/segment constraints and failure injection.

Pass create/map/share/import/destroy tests; exporter exit; mapping inheritance/partial unmap; FD exhaustion; copyout failure; alias handling; incompatible attachments; zeroing and allocation-limit tests. Reference and charge counts return to baseline after final release.

### Gate D — Synchronization, jobs and VM transactions

Deliver completion fences, required binary/timeline operations, native event-loop integration, optional scheduler helpers and VM bind/unbind transactions. A controlled test signal source may precede real submission.

Pass delayed/out-of-order completion, dependency waits, interruption, wait-before-signal, bounded unsatisfied dependencies, error propagation, multi-object contention and reset races. Test hardware-still-active-after-timeout and failed-reset simulation without unsafe reclamation.

Begin restricted Intel and NVIDIA execution experiments as soon as their needed memory/sync subset exists. Keep render access restricted until isolation evidence passes; do not wait for an entire display stack to investigate GPU execution.

### Gate E — Display and split-provider contract proof

Deliver atomic display transactions, ownership, event queueing, input/output synchronization and explicit scanout release. Configure two independent vgfx devices: renderer and display. Neither may reach into the other's private structures.

Pass cross-provider sharing through the public contracts, both attach orders, software rendering with no GPU, mismatched DMA constraints, layout rejection, commit races, overflow recovery and independent shutdown. Both allocation directions are exercised for supported combinations.

This synthetic split-provider gate is mandatory before stabilizing discovery, sharing or synchronization, even when ARM hardware remains unavailable.

### Gate F — Physical and virtual target evidence

Run the common conformance suite and target-specific tests in Section 9. Implement only the exact allowlisted devices. Retain hardware quirks behind providers, and revise common contracts when more than one provider demonstrates a genuine missing abstraction.

Pass the Intel, NVIDIA and VirtualBox baseline evidence separately. The integrated three-provider milestone is incomplete until all three pass their declared scope. Physical ARM is an additional named gate, required before claiming Rockchip/Mali hardware support; synthetic success is not a replacement.

### Gate G — Existing userspace integration

Deliver the selected Mesa/GBM/compositor ports with reproducible build instructions. Run a real consumer through allocation, sharing, synchronization and presentation. Accelerated claims require actual GPU work and correct output; report software fallbacks and copies.

Pass device discovery, repeated presentation, consumer restart, allocation pressure and device-loss recovery for the supported path. A bespoke tool alone cannot stabilize a general graphics ABI. Vulkan and Xorg/Xwayland remain explicit milestones if outside the first demonstrated path.

### Gate H — Hardening and operational acceptance

Complete lease implementation/tests, zone delegation/accounting, suspend/resume on supported targets, wedged-device reporting/FMA, console recovery, mdb diagnostics and required performance baselines. Run fault, concurrency and regression suites on debug kernels and normal builds.

Pass hostile-client isolation, cross-zone quota tests, teardown under load, repeated reset where hardware supports it, and bounded event/job storage. Record exact residual limitations and unsupported operations. Optional hardware features do not pass by silently skipping tests.

### Gate I — ABI stabilization and release

Review each candidate stable interface against synthetic coverage, relevant physical evidence and an existing userspace consumer. Publish supported capabilities, compatibility tests, release notes, packaging and recovery instructions. Stable ABI includes actual semantic documentation, not manpage stubs.

Stabilization may be incremental. Interfaces supporting split devices need Gate E evidence; claims of physical ARM support require its Gate F evidence. Anything lacking adequate evidence stays experimental and is clearly labeled.

## 9. Mandatory validation matrix

| ID | Validation | Passing evidence |
| --- | --- | --- |
| C01 | Open identity | Two independent opens remain isolated; dup/fork/transferred descriptors follow documented shared identity |
| C02 | Storage lifetime | Close handles/FDs in varied order while mappings, imports, jobs and scanout retain storage correctly |
| C03 | ABI failures | Invalid sizes/flags, overflow, stale IDs and copy faults fail with documented side effects |
| C04 | Submission acceptance | Result-delivery failure cannot cause undocumented duplicate execution on retry |
| C05 | Synchronization | Correct waits, terminal status, timeline export/import and event-loop behavior |
| C06 | Reservations/VM | Aliased BOs, opposing lock orders, bind/unbind and concurrent reset cause no deadlock or stale access |
| C07 | Failure reclamation | Late DMA/completion and failed reset never allow premature storage or VA reuse |
| C08 | Security | Forbidden commands/addresses and cross-client reads cannot escape the declared isolation boundary |
| C09 | Quotas/zones | Resource exhaustion stays bounded; charges survive transfers correctly and another client makes progress within declared limits |
| C10 | Events/display | Atomic validation, commit/release, owner death and overflow recovery preserve references and access control |
| I01 | Intel UMA execution | CPU pattern → real GPU operation → CPU readback matches expected data with required synchronization |
| I02 | Intel presentation | Real output, buffer release and selected output disconnect/recovery work; console recovery recorded |
| N01 | VRAM backing | Placement query plus provider evidence confirms tested storage is in VRAM, not merely system RAM on a discrete device |
| N02 | VRAM data path | Upload → real GPU operation in VRAM → download produces expected bytes |
| N03 | CPU aperture/residency | Test beyond CPU-visible aperture where applicable; nonmappable BOs and bounded allocation failure are handled correctly |
| N04 | Turing recovery | Completion, timeout and supported reset paths preserve memory safety; firmware/GSP failures are tested where applicable and reset limitations explicitly recorded |
| V01 | VirtualBox display | Chosen controller presents expected pixels and handles resize using declared capabilities |
| V02 | VirtualBox async path | Host/guest completion and resource teardown tested where implemented; 3D remains unsupported until its own execution evidence exists |
| S01 | Split discovery | Independent render/display devices and either attach order; no numerical pairing assumption |
| S02 | Split sharing | Public export/import, distinct per-device mappings, compatible allocation directions and deterministic rejection |
| S03 | Split timing | Display waits for render; renderer waits for release; producer death and display disable cannot free active storage |
| A01 | ARM platform/coherency | Physical board validates DMA constraints, cache maintenance and ordering for CPU → Mali → display |
| A02 | ARM presentation | Known image rendered by Mali and scanned out by Rockchip; capture/CRC/writeback where available or documented external capture verifies output |
| A03 | ARM independence | GPU reset/display disable and supported power transitions retain the other provider's references safely |
| U01 | Real consumer | Pinned existing userspace path works end to end, with acceleration/copy/fallback status recorded |

For every result record commit, target profile, firmware, test command, seed, expected output, observed result and relevant logs. Use PASS, FAIL, BLOCKED or UNSUPPORTED; a skipped required test is not PASS. Track known failures rather than deleting assertions.

Synthetic fault injection must include allocation failure at ownership transitions, lost/delayed/duplicate/stale completion, out-of-order work, reset failure, withdrawal during callbacks, unsignalled dependencies and small event/memory quotas. Synthetic noncoherence can expose contract omissions but cannot prove real ARM cache correctness.

Hardware tests requiring destructive device reset run only on the selected test environment with a recovery path. Physical surprise removal is tested where feasible; otherwise document the limitation and retain injected withdrawal coverage.

## 10. CI, observability and performance

Run fast ABI and synthetic tests per change on an illumos execution environment. Maintain scheduled or manually triggered hardware suites with pinned profiles. Cross-compilation alone is not execution evidence. Grow regression coverage only where it tests behavior, invariants or known failure modes.

Expose per-device and appropriately restricted per-client/zone counters: system/VRAM/pinned bytes, attachments, live references, queue depth, submitted/completed/failed jobs, timeout/reset counts, event overflow and presentation counts. Distinguish quarantined bytes from reclaimable memory.

Provide DTrace events for allocation/import/mapping, VM transactions, submission/dependencies, fence status, commit/presentation/release, reset and removal. Include correlation IDs and generations without leaking kernel pointers or other clients' contents. Provide mdb walkers or equivalent usable inspection for live objects and pending dependencies.

Record latency/throughput baselines for allocation, sharing, submit-to-completion, presentation and CPU/GPU transfers, plus CPU overhead and memory high-water marks. Set target-specific regression budgets after measurement. Correct output, bounded resources and safety take precedence over performance.

## 11. Immediate implementation assignment

The first code PR remains small:

1. Build integration for gfx and minimal vgfx provider.
2. Experimental provider/UAPI headers with size/capability validation.
3. Registration/unregistration and native open-file identity mechanism.
4. Meaningful card/render node publication and independent capability configurations.
5. Version and capability query ioctls, initial libgfx wrappers and gfxinfo.
6. Tests for independent opens, dup semantics, registration failures, wrong-node rejection and withdrawal.
7. Minimal object counters, package metadata, manual descriptions and a short lifecycle/locking rationale.

Do not include BOs, scheduling, full KMS or hardware drivers in that PR. Before merging any subsequent feature, include its contract, negative tests, ownership transitions and teardown behavior. Investigate target feasibility early without expanding the first PR.

## 12. Open decisions and release checklist

| Decision | Deadline |
| --- | --- |
| Exact Intel generation and Turing GTX 16-series variant/PCI IDs | Gate A; before hardware-specific implementation |
| VirtualBox controller/release and acceleration scope | Gate A |
| Native per-open and exported-FD mechanism | Gate A proof, Gate B/C implementation |
| Initial Mesa/GBM/compositor versions and port boundaries | Gate A |
| BO accounting, attachment and CPU access rules | Before Gate C implementation |
| Sync protocol baseline and ambiguous-submit resolution | Before Gate D implementation |
| Display ownership, release and event semantics | Before Gate E implementation |
| ARM board/platform dependencies and exact output | Before physical ARM work |
| Concrete ioctl numbering/errno/extensibility and stable subset | Defined with implementation; reviewed in Gate I |
| GBM/libdrm packaging, symbols and coexistence | Before installing userspace libraries |

The implementation agent should resolve routine implementation choices using evidence and record them as architecture decisions. Hardware not available to the agent remains BLOCKED with a reproducible test plan. Do not invent results or claim unsupported features.

Release labels must distinguish:

- **Framework prototype:** Gates B–E synthetic contracts demonstrated; UAPI experimental.
- **Three-provider architecture validation:** Intel, NVIDIA and VirtualBox declared baselines pass Gate F plus applicable common tests.
- **Physical split-provider validation:** selected Rockchip/Mali platform passes A01–A03 and related common tests.
- **Supported userspace path:** Gate G evidence for a named consumer/API combination.
- **Stable supported release:** applicable Gate H/I checks pass, supported scope and exclusions published.

Maintain a provenance inventory for reused code, headers, register descriptions and firmware, including source revision and redistribution terms. Keep Linux reference semantics separate from permission to reuse particular implementation files. Pin all external integration revisions and document maintainership and upgrade responsibilities.

## 13. Reference basis

These references support the design constraints; they are not a promise that their Linux implementations can be transplanted. Recheck exact versions and hardware support during Gate A. This handoff draws on the source review performed in the preceding discussion.

- **R1:** [illumos-family open(9E), OmniOS manual](https://man.omnios.org/man9e/open) — device-oriented open lifecycle.
- **R2:** [close(9E), OmniOS manual](https://man.omnios.org/man9e/close) — last-reference close behavior.
- **R3:** [devmap_dup(9E), OmniOS manual](https://man.omnios.org/man9e/devmap_dup) — mapping duplication during fork.
- **R4:** [NVIDIA open kernel module documentation](https://download.nvidia.com/XFree86/Linux-x86_64/580.142/README/kernel_open.html) — Turing-and-later open-module support and GSP dependency.
- **R5:** [Oracle VirtualBox 7.1 VM configuration](https://docs.oracle.com/en/virtualization/virtualbox/7.1/user/BasicConcepts.html) — graphics controller selection and emulated hardware.
- **R6:** [Linux buffer sharing and synchronization](https://www.kernel.org/doc/html/latest/driver-api/dma-buf.html) — sharing, attachments and distinction between synchronization and CPU coherency.
- **R7:** [DRM synchronization objects](https://www.kernel.org/doc/html/latest/gpu/drm-mm.html#drm-sync-objects) — timelines, availability and export/import semantics.
- **R8:** [Wayland DRM syncobj protocol source mirror](https://github.com/gitlab-freedesktop-mirrors/wayland-protocols/blob/main/staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml) — shared timelines and acquire/release points.
- **R9:** [DRM userspace interfaces](https://www.kernel.org/doc/html/latest/gpu/drm-uapi.html) — removal, mappings, reset and userspace expectations.
- **R10:** [Mesa Panfrost documentation](https://docs.mesa3d.org/drivers/panfrost.html) — render-only Mali and kmsro integration.
- **R11:** [Rockchip IOMMU binding](https://www.kernel.org/doc/Documentation/devicetree/bindings/iommu/rockchip%2Ciommu.yaml) — platform mapping/resource relationships.
- **R12:** [Mesa EGL architecture](https://docs.mesa3d.org/egl.html) and [KMS documentation](https://www.kernel.org/doc/html/latest/gpu/drm-kms.html) — integration and atomic display concepts.

- **R13:** [NVIDIA GeForce GTX 16 Series](https://www.nvidia.com/en-gb/geforce/graphics-cards/16-series/) — Turing architecture baseline for the initial discrete-GPU target.

## Final instruction to the implementation agent

Build the smallest native skeleton first, then validate the hard contracts through distinct providers and existing userspace. Preserve the requested Intel, NVIDIA and VirtualBox targets while narrowing initial device support. Exercise split render/display providers before the ABI settles. Treat memory safety, unprivileged isolation, lifetime correctness and truthful test evidence as release requirements. Hardware knowledge belongs behind providers; shared semantics must survive all four architectural cases.
