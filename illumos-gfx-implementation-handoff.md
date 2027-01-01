# Handoff: illumos-native GPU framework and implementation roadmap

Revision: 4 — 2026-12-30  
Working subsystem name: **gfx**  
Status: implementation specification; interfaces remain experimental until the stabilization gate.

This document supersedes the original handoff for planning purposes. It incorporates the adversarial review, the subsequent hardware-validation decisions, and the decision to make display control and command submission first-class, independently registered provider roles with core-mediated memory domains and cross-role contracts. It is self-contained. No framework implementation or hardware support is claimed by this document.

## 1. Mission and success criteria

Build an illumos-native graphics framework using illumos driver and kernel conventions, without adopting Linux DRM core as its in-kernel foundation. Provide common object lifetime, buffer sharing, synchronization, device discovery, display control, scheduling support and observability, with hardware implementation behind evolving role-specific provider interfaces: a display-controller role, an accelerator/submission role and provider-owned memory domains.

Validate the architecture against four cases:

1. Intel integrated graphics using shared system memory: **igfx**.
2. NVIDIA discrete graphics using actual VRAM: **nvturinggfx**, initially one Turing-based GeForce GTX 16-series variant; later architectures require separate milestones.
3. A VirtualBox graphics controller: **vboxgfx**, initially one explicit controller configuration.
4. Independent rendering and display providers, as on Rockchip + Mali: initially synthetic, then a selected ARM board using provisional names **maligfx** and **rkgfx**.

The fourth case is a topology requirement, orthogonal to memory architecture. Shared RAM does not imply a shared address space, shared DMA mapping, coherent access or a combined display/render driver.

The display/accelerator split is a first-class architectural requirement, not merely a node-publication detail. A combined device such as Intel or NVIDIA registers both provider roles against one driver-private device context; split hardware such as Rockchip + Mali uses independent providers on separate hardware blocks. The core treats both role instances as independent providers even when one driver implements them.

The deliverable is a validated framework with narrowly scoped demonstration providers. Production support for entire GPU families is a later program. A synthetic demonstration must never be presented as evidence of physical DMA correctness or accelerated graphics support.

## 2. Binding architectural decisions

- Use `dev_info_t`, `dev_ops`, `cb_ops`, DDI/DKI, DDI DMA, `devmap`, task queues, interrupts, kstats, DTrace, mdb/kmdb, devfsadm and normal illumos build conventions.
- Publish `/dev/gfx/displayN` for supported display-controller functionality and `/dev/gfx/renderN` for supported accelerator/submission functionality. Publish only meaningful nodes. The earlier experimental `cardN` name is retired because it implied a combined GPU; role-specific nodes make authority and discovery explicit.
- Define two first-class provider roles: a display-controller provider and an accelerator/submission provider. Each role has its own versioned, size-tagged operation table and registration/unregistration interface. A combined driver registers both roles against one driver-private device context; the core treats the role instances as independent providers with independent lifecycles. Do not model combined devices as one provider with optional operation groups.
- Separate storage ownership from both provider roles. The core, display providers and accelerator providers may register memory domains that allocate, export, import and attach storage. The core owns BO identity, sharing, accounting, per-provider attachments and CPU-access contracts.
- No direct provider-to-provider calls. Cross-role interaction occurs only through core-owned BOs, memory domains, fences, events, leases and explicit registry queries. Withdrawal or reset of one role must not invalidate objects still referenced by the other role.
- Do not use illumos LDI node-to-node calls as the internal provider-to-provider contract. LDI may be used at genuine layered-driver boundaries, such as a gfx provider consuming a lower-level device node, but not for display/accelerator coordination: LDI adds devfs/path/open-lifetime/credential coupling and provides no BO, fence or VM semantics.
- Do not infer device relationships from node numbers. Use stable identity and explicit capabilities. Record optional physical-device affinity for combined drivers and shared power/reset coordination, but never as a required pairing. One display device may work with multiple accelerator devices and vice versa.
- Keep common contracts native. Linux interfaces are semantic references; userspace compatibility requires concrete ports and tests. LDI is not the internal provider KPI.
- Keep provider KPIs evolvable. Role-specific provider interfaces and the shared object interface may version independently. Do not promise a stable third-party binary driver ABI.
- Keep prototype UAPI explicitly experimental. Stabilize reviewed portions only after hardware and existing userspace exercise them.
- Preserve a synthetic fault-injection provider named **vgfx**. It is not a virtio-gpu driver and must not be named `viogfx`.
- Grow tests, documentation, `libgfx`, packaging and observability with every feature. They are not final cleanup phases.
- Implement all expected GBM public API surface against a pinned upstream baseline over time. Initial feature support is an explicit subset; unsupported usage must be reported correctly. No claim of complete GBM compatibility until tested.

### Non-goals for the prototype

No wholesale Linux DRM import; no Linux kernel-internal structure ABI; no production multi-generation Intel/NVIDIA support; no automatic compatibility with proprietary NVIDIA userspace; no assumption that a libdrm naming shim ports Mesa; no universal cross-device zero-copy guarantee; no LDI-based peer transport inside gfx; no combined provider abstraction that assumes display and submission share one lifecycle or address space.

Protected content, GPU virtualization/passthrough, SVM/PASID, recoverable GPU page faults, arbitrary user-memory registration, HDR, VRR and complex display topologies are deferred unless needed by the exact selected baseline. Advertise them as unsupported. Define extension boundaries rather than implementing placeholder success paths.

## 3. Target selection and feasibility gate

Before hardware bring-up, commit `docs/gfx/targets.md` with exact hardware, PCI IDs or firmware identifiers, revisions, firmware, boot configuration, output path, documentation sources and reproducible test commands.

| Provider | Initial selection | Required architectural evidence |
| --- | --- | --- |
| igfx | One Intel iGPU generation and PCI-ID allowlist; exact device selected in Gate A | Combined driver registering display-controller and accelerator roles against one private device context; shared system-memory backing, GPU mappings, correct CPU/GPU transitions, actual execution and one display path |
| nvturinggfx | One Turing-based GeForce GTX 16-series board/variant, identified precisely in Gate A | Combined driver registering display-controller and accelerator roles; actual VRAM allocation, upload/download, execution using VRAM, CPU-visibility constraints, bounded residency and recovery; display bring-up tracked separately where feasible |
| vboxgfx | One VirtualBox release, host configuration and controller selected in Gate A | Display-only provider for the selected controller; guest resources, guest/host protocol, presentation and resize. Add an accelerator role only for a controller and protocol with real execution evidence |
| maligfx + rkgfx | One Rockchip SoC, board, Mali architecture and display output selected before physical ARM work | Independent display and accelerator providers on separate hardware blocks with their own MMUs/IOMMUs, clocks, resets and power domains, sharing storage and synchronization only through core contracts |
| vgfx | Deterministic software provider with combined-driver two-role and fully separate-provider configurations | Contract tests, resource limits, failure injection and concurrency stress |

Role model across targets: combined devices share driver-private hardware resources (BARs, interrupts, firmware, power sequencing) while registering separate display and accelerator roles; split hardware uses separate providers/modules and attach units. Display bring-up is a separate milestone from accelerator bring-up on every target, and display capability must not depend on unimplemented command submission.

### NVIDIA scope

Use the working provider name `nvturinggfx`. The requested “1600+” target means a Turing architectural baseline, starting with one GeForce GTX 16-series board [R13]. Select the exact GPU, board variant and PCI IDs in Gate A. A marketing-number threshold is not a support allowlist; additional Turing devices and later architectures require explicit validation milestones. Track display/modeset bring-up separately from GPU execution and GSP bring-up so a blocked accelerator path does not erase a valid display-only milestone.

NVIDIA's published open kernel modules support Turing and later through their GSP-based design [R4]. This makes them an additional implementation reference, not a ready-made illumos provider. Assess reusable components and licensing individually, preserve the native gfx boundary, and select and document the firmware/initialization approach rather than assuming that GSP support automatically completes bring-up.

The feasibility report must identify a viable initialization, firmware, GPUVM, submission and reset approach for the chosen Turing GPU. Assess NVIDIA open kernel module sources, published hardware documentation and Nouveau sources with provenance review. Pin required firmware versions and interfaces, verify availability and redistribution terms, and define handling of missing or incompatible firmware. If using GSP, include firmware startup, communication, failure detection and recovery in the bring-up plan. Do not assume Linux kernel modules or proprietary user libraries work through the new native API.

If this target is blocked, record the blocker and continue framework work, but leave discrete-hardware validation incomplete. Do not silently substitute hardware or mark synthetic VRAM as physical validation.

### VirtualBox scope

Select VBoxVGA, VBoxSVGA or VMSVGA explicitly. They are different device interfaces; VMSVGA emulates VMware SVGA [R5]. Record the selected controller in capabilities and tests even if the module remains named `vboxgfx`.

Separate display-only acceptance from accelerated rendering. A framebuffer and resize demonstration does not validate a 3D submission path. If acceleration is deferred, expose no fake accelerator role or rendering capability and state the coverage limit. If VMSVGA acceleration is later implemented, register it as a separate accelerator role with its own evidence. Guest integration services beyond graphics remain separate.

### ARM prerequisites

Verify the actual illumos port's support for device discovery, MMIO, interrupts, DMA, relevant IOMMUs, clocks, resets, regulators and power domains. Enumerate display bridge, PHY and panel dependencies for the selected output. Missing platform support is a separately tracked dependency; do not assume Linux device-tree bindings imply illumos implementation.

Do not hard-code PCI-only assumptions into `gdi_device`. Hardware attachment and platform resource management remain provider responsibilities. Record CPU/page-size assumptions and the supported data models.

For split ARM targets, assume separate display and accelerator address spaces, IOMMUs/MMUs, page sizes, clocks, resets and power domains unless the selected platform proves otherwise. Shared storage crosses explicit memory-domain attachments; platform firmware links may populate core relationship metadata but must not hard-code display/render pairing.

## 4. Ownership and component boundaries

| Layer | Owns |
| --- | --- |
| gfx core | Role-specific display and accelerator provider registration, device/identity registry, capability validation, node dispatch, object namespaces, shared contracts and optional physical-device affinity metadata |
| gfx memory/sharing | Memory-domain registration, BO references, export identity, per-provider attachment contracts, accounting, reservation coordination and CPU-access semantics |
| gfx synchronization | Core-owned fences, binary/timeline objects, cross-role import/wait, errors and FD contracts |
| gfx scheduling/VM | Accelerator-side optional scheduling support, job lifecycle, dependency handling, VM-range transactions and provider callbacks |
| gfx display | Display objects, atomic transactions, ownership, leases, event contracts, topology snapshots and scanout attachment coordination |
| Memory domain (core/display/accelerator) | Storage ownership/allocation, export/import, and address/alignment/page-size/IOMMU/coherency/CPU-aperture constraints; may be registered by either provider role or supplied by core |
| Display provider | Display-controller hardware discovery, resources, firmware, interrupts, clocks/power, display-local memory, connector/head/plane programming, scanout mapping, modeset, cursor, display events and display reset |
| Accelerator provider | GPU hardware discovery, resources, firmware, interrupts, DMA/IOMMU setup, render/VRAM memory domains, GPU page tables, engines/queues, command submission, completion fences, GPU reset and accelerator power |
| libgfx | Typed wrappers split into common-object, display-controller and accelerator APIs; discovery, errors and native object operations |
| Mesa/GBM/compositor ports | Graphics API implementation, hardware command generation, allocation policy, presentation integration and protocol adaptation |

A driver module may implement both display and accelerator provider roles against one private device context. That context owns shared BARs, interrupts, firmware, clocks and power/reset sequencing; the role interfaces remain separate, and cross-role object operations still use public core contracts. Providers must not use LDI node calls or reach into another provider's private structures.

Common submission envelopes do not imply common hardware command encoding. Common BO and fence objects do not imply a common memory domain, address space or command encoding. Define namespaced provider extensions for command descriptors and hardware-specific queries, with validation and versioning rules.

Scheduling helpers must not require every device to have software-scheduled engines. Record hardware/firmware scheduling and preemption capabilities. Display-only providers require neither render queues nor GPUVM; accelerator-only providers require no KMS or display objects.

## 5. Required contracts before broad implementation

### 5.1 Open-file identity and exported descriptors

Resolve the illumos file model before implementing handle tables. Character-driver opens/closes are device-oriented and do not provide a simple one-open/one-close lifecycle [R1, R2]. Prototype clone minors or another justified native file/vnode mechanism.

Define independent opens versus `dup`, `fork`, descriptor passing and mappings. Never use PID as client identity. Document how ioctl, poll and mapping callbacks recover the correct client, how credentials are checked, and when final teardown occurs.

Opening a display node grants display-controller authority; opening a render node grants accelerator/submission authority as advertised by its capabilities. A client may open both, but sharing between them uses typed FDs or core handles, not a shared PID or an implicit node relationship. Common BO, fence and event operations may be available on either node where meaningful; role-specific ioctls must be rejected on the wrong node with a pinned errno. Kernel providers are not LDI clients of each other's nodes; provider references are core-managed, not open-file references.

Define distinct BO, fence, timeline and lease FD types. Imports must validate object type and rights, not trust a numerical FD. Specify supported `mmap`, poll and query behavior for each type. Some opaque synchronization FDs may support only import/export; event-loop waiting must still have a supported path.

FD creation must provide atomic close-on-exec. Define reservation, installation, publication and rollback, including allocation failure and `copyout` failure. Decide supported transport for cross-process FD passing and test it. Exported objects must hold the provider role and memory-domain/module resources needed for safe eventual destruction. If the owning provider withdraws, storage remains pinned or quarantined until all attachments, mappings, jobs and scanout references drop.

Use the native vnode/file lifetime contract for exported FDs. `vop_close` handles per-close state only and must not destroy the exported object; final FD teardown drops the object's FD reference from `vop_inactive` when the vnode reference count reaches zero. Descriptor installation follows the standard `falloc`/`setf` contract: `falloc` returns the file with `f_tlock` held, `setf` transfers the file reference created by `falloc` into the descriptor table, and the caller releases `f_tlock`; rollback after `setf` uses `closeandsetf(fd, NULL)` rather than `unfalloc`. Keep the object's core reference count separate from the FD/vnode reference so mappings, attachments, scanout, jobs and leases can outlive the descriptor without inventing a parallel close-count lifetime model.

### 5.2 Object and mapping lifetimes

Separate handle removal, open-file lifetime, provider-role lifetime, physical driver-context lifetime, memory-domain lifetime, BO storage lifetime, CPU mapping lifetime, per-provider DMA/IOMMU attachment lifetime, VM binding lifetime and active scanout/job references. Destruction of a handle drops a reference; it does not cancel unrelated references.

A display scanout attachment, accelerator job, VM binding or CPU mapping retains storage independently of the exporter's handle and provider instance. Withdrawal or reset of one role must not free storage still attached, scanned out or used by the other role; the owning memory domain/module is pinned or the storage is quarantined until the last attachment and release completes.

Specify inherited mappings, partial unmaps, protection changes where supported and mapping-token authorization. Implement mapping duplication callbacks as required [R3]. A guessed or stale mapping token must not expose another client's storage. Publish rules for token and handle reuse, including wraparound.

Model references explicitly and prevent import/re-export cycles from retaining objects forever. Maintain one canonical storage identity across aliases so reservation locking and accounting cannot be bypassed by reimport. The exported FD/vnode reference is one explicit object reference; `vop_inactive` drops that reference when the last descriptor reference is gone, while other core references continue to keep the object alive independently.

### 5.3 BO storage, residency and CPU access

Represent storage independently of any provider role and device address. Storage belongs to a registered memory domain supplied by core, a display provider or an accelerator provider. Each importer (display scanout, accelerator GPUVM/DMA, CPU) gets its own attachment and mapping; GPU virtual addresses and display scanout addresses are separate again. Preserve address-width, segment-count, alignment, page-size, contiguity, IOMMU and coherency constraints. A display scanout attachment is not a GPUVM binding.

Prototype baseline: a core system-memory domain, a display-local/framebuffer domain for display-only providers, and bounded resident VRAM allocations for `nvturinggfx`. Migration and eviction may be deferred with predictable allocation failure. Do not claim migration coverage until implemented and tested.

Specify memory-domain ownership, allocation charges, pinning limits, cross-role export/import, accounting across role withdrawal, zeroing before exposure, placement queries, CPU mapping eligibility, CPU-visible aperture limits and transfer paths. When movement is implemented, require mapping invalidation, importer coordination and completion before storage reuse.

Before allocation, negotiate the combined requirements of all intended users: accelerator render format/modifier and memory-domain constraints plus display scanout format/modifier, alignment, contiguity, IOMMU and CPU-access constraints. If no mutually supported storage exists, reject with an explicit reason or select a documented copy/conversion path.

Define CPU access begin/end, direction, range/alignment behavior and cache attributes. Execution fences and cache maintenance serve different purposes [R6]. Persistent mappings do not imply continuously coherent access. Reject unsupported protected-buffer requests until end-to-end protection exists.

### 5.4 Image layouts and sharing

BOs describe storage; image/framebuffer views describe dimensions, format, modifier, plane count, strides, offsets and auxiliary storage. Validate all planes against allocation sizes with overflow-safe arithmetic. Document multi-plane images using one or several storage objects.

Negotiate combined render/import/scanout requirements before allocation. Neither the renderer nor the display always owns allocation. Display and accelerator providers advertise their supported format, modifier, layout and memory-domain constraints; core compatibility queries intersect them and identify compatible provider roles and memory domains. Allocation may occur in any compatible memory domain, with each role importing and attaching afterward. Neither role may assume it owns storage or shares an address space. Start with a mutually supported linear format, then add a multi-plane case and non-linear modifiers where targets support them.

Expose compatibility queries and explicit failure reasons. A display provider may reject an accelerator-tiled or compressed image even if the accelerator can render to it; userspace may choose a shared format or an explicit copy/linearization fallback. Unsupported zero-copy paths may use an identified userspace copy/conversion fallback. Record copies in telemetry; do not call a copied path zero-copy.

### 5.5 Synchronization

Specify one-shot completion fences, mutable binary sync objects, persistent timelines and exported snapshots as distinct concepts. Define monotonic point rules, wait-before-signal/submit behavior, availability versus completion, wait-any/all, timeout clock, interruption and error queries.

Use immutable terminal status for completion fences. Kernel-certified hardware completion must not be forgeable through a userspace-signallable object. An untrusted client may damage its own shared content, but must not release hardware-owned memory by falsely signalling completion. Each provider certifies only its own hardware events; cross-provider waits use core-owned fence objects rather than provider-private synchronization objects.

Fences, timelines and sync objects are core-owned. Display and accelerator providers report hardware completion or scanout release to the core. A display commit may consume an accelerator render-completion fence; accelerator work may consume a display scanout-release fence. Provider withdrawal or reset must terminalize or error affected fences so waiters cannot hang indefinitely.

Define implicit synchronization policy and bridges to explicit synchronization. Avoid hidden CPU waits that serialize all work. Provide integration with illumos event loops. Export/import semantics must match the selected EGL/Wayland/Vulkan paths; a pollable fence is not interchangeable with a shared timeline [R7, R8].

For display, distinguish render completion, commit acceptance, presentation and release of the previously scanned-out buffer. Never allow overwrite while scanout still reads it.

### 5.6 Submission and GPUVM transactions

Submission, GPUVM and scheduling contracts apply to accelerator providers. Display providers use display-side scanout mappings and atomic commit transactions, not GPUVM; a display commit must not require a render queue or VM service. Cross-role ordering is expressed with fences and buffer release, not shared VM locks.

Define validated input snapshots, queue ownership, engine capabilities, job admission limits and submission acceptance. Specify safe retry behavior if a job is accepted but returning its result fails. Provide a queryable identifier or another reviewed mechanism to resolve ambiguous acceptance; blindly retrying must not duplicate work.

Define VM bind/unbind/replace atomicity, VA reservation, mapping permissions, ordering with jobs, GPU translation invalidation and the exact point at which VA/backing reuse is permitted. Account for indirect command buffers and writable command memory. Copying an ioctl structure alone does not prevent command mutation after validation.

Define queue ordering only to the extent supported by the advertised queue contract. Document cross-engine dependencies, priority permissions, starvation limits, dependency cycles and unsignalled client dependencies. Every accepted job must reach a terminal state or a documented quarantined state with userspace notified and resources retained safely.

### 5.7 Security and zone isolation

Display control, accelerator submission and privileged administration are separate authorities tied to node roles. Opening a display node does not grant submission or arbitrary memory access; opening a render node does not grant display ownership. Cross-role BO and fence imports validate FD type, rights and zone/accounting ownership. Kernel-internal provider sharing must not bypass these rules through LDI opens with kernel credentials.

Before unprivileged submission, demonstrate GPU address isolation, restrictions on privileged commands/registers, page-table protection, buffer clearing and fault containment. Hardware enforcement or command validation must cover indirect execution and validation/execution races.

GPUVM and the system IOMMU have separate responsibilities. Unsupported isolation means submission stays restricted; node separation alone is insufficient.

Apply per-client and per-zone limits to memory, pins, mappings, queues, jobs, sync objects, exports and events. Define shared allocation accounting after exporter exit, anti-laundering behavior and cleanup during zone shutdown. Privileged controls include global reset/debug, priority elevation and sensitive telemetry.

Display leases and render-node delegation are separate. Delegation must specify whether open or transferred FDs retain access after delegation changes. Define cross-zone transfers explicitly; filesystem permissions alone do not define revocation. Do not promise that a shared physical GPU reset cannot affect another zone; define role-scoped reset effects where hardware permits.

### 5.8 Concurrency and provider callbacks

Publish a lock graph and callback matrix before multi-object operations. Cover both provider roles, memory domains and cross-role core operations. For each callback record execution context, whether it may sleep, held locks, reentrancy, ownership transfer, cancellation and allowed failure modes. No provider-to-provider callback or LDI ioctl may be invoked while holding a core or provider lock unless explicitly documented.

A lock-class hierarchy alone is insufficient. Deduplicate imported aliases and define canonical ordering or an acquisition/retry scheme within BO and VM lock classes. Do not wait on hardware or allocate indefinitely while holding locks required for completion, reclaim or reset. Audit task-queue dependencies and interrupt lock levels.

Registration must validate per-role required operations and structure sizes. A combined driver registers two role instances and documents shared-context locking, power and reset coordination. Unregistration must have documented draining and failure semantics per role; role teardown cannot free shared driver context while the other role or outstanding core objects still reference it. Do not freeze the original unconditional `void unregister()` signature before resolving lifetime requirements.

### 5.9 Reset, removal and power

Document device states including initializing, online, suspended, resetting, wedged, withdrawn and dead, with permitted transitions and operations. States apply per provider role as well as to the physical device/driver context. A combined driver may couple transitions for shared reset or power, but the core must represent role states independently so a display can remain online while an accelerator is wedged, resetting or off, and an accelerator can operate headless while the display is disabled or withdrawn. Logical withdrawal rejects new work; it is distinct from hardware quiescence and final object destruction.

Critical invariant: notification of failure must never permit backing memory reuse while hardware can still access it. If quiescence cannot be established, retain/quarantine resources and report a wedged device. Prevent premature reuse through imports, cross-role attachments, scanout and VM operations as well as local BO destruction.

Specify reset scope, failed reset, stale interrupts, completion generations and jobs affected by reset. Reset scope is role-specific unless the hardware couples it; define whether accelerator reset affects display, whether display reset affects only scanout, and how a shared driver context coordinates them. Do not replay arbitrary accepted work without a defined replay contract. Quiesce callbacks must obey illumos execution restrictions rather than reuse sleeping teardown paths blindly.

Specify existing mappings after removal and make the selected behavior compatible with userspace; do not casually rely on fatal mapping signals [R9]. Define poll wakeups and errors for dying devices. Distinguish connector disconnect, physical device removal and driver withdrawal.

Define suspend/resume ordering across display and accelerator roles, importers, exporters, clocks, regulators and power domains. Display-only suspend/resume must work without an accelerator, and shared power dependencies must be explicit rather than hidden in one role. Test saved state, lost contents and reinitialization according to capabilities. Preserve console recovery before physical modesetting experiments.

### 5.10 Display, ownership and events

Expose connectors, heads, planes, framebuffer views, property blobs and atomic state. Keep hidden routing/encoder details private unless public exposure is necessary. Provider validation must still account for shared clocks, bandwidth and routing resources. The display core owns ownership and leases; the display provider implements hardware operations only. A display path must work with software rendering and no accelerator provider. Presentation accepts BOs from any compatible memory domain/provider through core import and attachment, with an explicit release fence/event before storage reuse.

Specify validation-only commits, blocking/nonblocking commits, input fences, completion semantics, transaction rejection and failure after hardware programming begins. Define stable topology snapshots or generation/retry rules.

Define display ownership acquisition, handoff, revocation, compositor death and console restoration. A privileged display-node open alone does not arbitrate competing owners, and display leases do not grant accelerator access. Display leases must specify resource closure, shared-resource constraints, revocation and pending-commit behavior.

Events require type/length/version framing, sequence numbers, a documented timestamp clock, bounded queues, overflow recovery, nonblocking reads and poll behavior. Display and accelerator event sources use the same core event contract; provider withdrawal must terminalize or report affected events so userspace can recover. Loss of an event must not cause indefinite retention of resources with no queryable recovery path.

## 6. UAPI and userspace integration

### ABI rules

Use fixed-width fields, explicit padding, bounded arrays and a documented size/extension strategy. Assert layouts for supported ILP32/LP64 models. Keep kernel pointers private; explicitly marshal user addresses with range checks. Define byte order, unknown flags, reserved fields, zeroed output and capability namespaces.

Private object handles and discoverable display IDs are different namespaces. Define authority checks independently of whether an ID can be discovered. Pin exact errno choices in `gfx.4i`; do not leave alternatives such as “EINVAL or equivalent” in released contracts.

Prototype negotiation must report an experimental revision. Incompatible prototype changes require coordinated consumers and release notes. Stable additions use reviewed extensibility rules, old/new compatibility tests and a published supported matrix. Role-specific provider KPI versions and the common-object KPI version are separate from the userspace ABI version.

Role-specific ioctl namespaces and commands are dispatched only on the matching node role; common object ioctls are available on either node only where meaningful. Wrong-node commands return a pinned errno. Display-controller and accelerator interfaces may stabilize independently when their evidence supports it, but shared cross-role contracts require split-provider evidence.

### Integration matrix required in Gate A

| Consumer | Required decision and evidence |
| --- | --- |
| libgfx | Native wrappers split into common-object, display-controller and accelerator APIs, developed with each ioctl, consistent errors and lifetime ownership |
| Mesa OpenGL | Exact commit, selected driver/backend per accelerated target using the accelerator role, discovery and submission adaptation |
| EGL/GBM | Pinned API/symbol baseline, allocator backend/memory domain, import/export, modifiers, map semantics and scanout-compatibility queries against display providers |
| Wayland compositor | One named compositor/version; display node for modeset/presentation and render node for GPU allocation/submission; buffer allocation, synchronization and presentation path |
| Vulkan | Exact driver/WSI path using the accelerator role and explicit presentation path; device loss and external synchronization tests before claims |
| Xorg/Xwayland | Separate named rendering/presentation paths and milestones using display and/or accelerator roles; no assumed support from Wayland alone |
| libdrm compatibility | Selected libdrm-like entry points, source/binary compatibility statement and coexistence plan; no combined-card assumption |

Use a separately named compatibility library such as `libgfxdrm` while proving the boundary; avoid inadvertently replacing an installed libdrm. Preserve the goal of familiar entry-point names. Likewise resolve GBM backend versus separately packaged implementation and SONAME ownership before installing `libgbm`.

Userspace must be able to discover display and accelerator roles independently and compose them. A compositor may open both nodes, while a display-only fallback uses only the display node. For Mali, plan an equivalent to Mesa's render-only/display integration, mapping it to separate accelerator and display providers with explicit buffer sharing rather than assuming a render node includes display support [R10]. A software-rendered compositor is an early display proof; hardware rendering is a separate required gate for accelerated targets.

## 7. Source and documentation organization

Suggested logical layout; architecture-specific placement and makefiles must follow the target illumos tree's actual conventions. Create directories when needed, not empty vendor scaffolding for unsupported families.

| Location | Contents |
| --- | --- |
| `usr/src/uts/common/sys/gdi/` | Experimental UAPI, internal types, common object contracts, role-specific display/accelerator provider ops and memory-domain ops |
| `usr/src/uts/common/io/gfx/` | Device-node driver shim and devfs minor-node interface |
| `usr/src/uts/common/io/gdi/` | Shared core, provider registries, ioctl dispatch, memory domains, BOs, export/import, devmap mappings and attachments |
| Provider directories in appropriate platform trees | vgfx, igfx, nvturinggfx, vboxgfx; later maligfx and rkgfx. Combined drivers may register display and accelerator roles from one directory/module |
| `usr/src/lib/libgfx/` | Public native library, mapfiles and tests |
| Userspace integration repositories/patch queues | Mesa, GBM, compositor, Xorg/Xwayland changes pinned to exact revisions |
| `usr/src/cmd/gfxinfo/`, `gfxadm/` | Read-only discovery and privileged administration |
| `usr/src/test/os-tests/tests/gfx/` | ABI, file, BO, share, sync, VM, scheduler, KMS, zones, faults, split-provider and hardware tests |
| `docs/gfx/` | Decisions, targets, lifecycle, locking, compatibility, threat model, test matrix and evidence |
| Normal illumos packaging/manpage trees | IPS manifests, module/dependency metadata, library packages and manuals |

Required manuals: `gfx.4d`, `gfx.4i`, `libgfx.3lib`, the chosen compatibility/GBM library pages, `gdi_provider.9s` for shared provider objects, role-specific provider registration pages (`gdi_display_provider_register.9f`, `gdi_accel_provider_register.9f`), a memory-domain registration page (`gdi_memory_domain_register.9f`), `gfxinfo.1` and `gfxadm.1m` using the target tree's section conventions.

`gfxinfo` must expose device identity, independent display and accelerator nodes/roles, memory domains, memory/engine/display capabilities, layouts, experimental ABI status and explicit relationships or physical-device affinities without inventing fixed pairings. `gfxadm` must support permitted role-scoped reset, display ownership/lease inspection, object counts and diagnostic collection. FMA integration records fatal/wedged and repeated-reset events with a documented schema, including the affected provider role.

## 8. Implementation gates and dependencies

Gate letters express dependencies, not a demand to finish every hardware driver serially. Begin feasibility work early and interleave provider experiments with common implementation. Failed gates remain visible; documentation of a blocker is not a pass.

### Gate A — Feasibility and contract decisions

Deliver exact target profiles, the userspace integration matrix, initial threat model, lifetime/reference model, open-file/FD mechanism, callback/locking design, provider-role split (display/accelerator), memory-domain ownership model, node naming/authority, cross-role relationship/constraint model and independent role unregister/reset/power semantics. Identify hardware documentation and firmware provenance, platform dependencies and test access.

Pass when the selected implementation paths are documented and runnable prototypes establish native open identity and FD feasibility for both node roles. Decisions not needed for the first PR can remain open with a named blocking gate. Exact hardware selection blocks hardware work, not compilation of the synthetic core.

### Gate B — Minimal native skeleton

Deliver role-specific display and accelerator provider registration, a shared memory-domain registration skeleton, capability validation, independent display/render node publication, role-aware version/capability queries, `libgfx` wrappers and `gfxinfo`, basic counters, build/package integration and manual descriptions. Retire the singleton combined-provider model.

Pass tests for duplicate registration per role, independent opens, duplicated descriptors, separate namespaces, wrong-node rejection, unsupported operations, registration failure cleanup, independent role withdrawal and combined-driver partial detach. Exercise display-only, render-only, combined-driver two-role and separate-provider configurations.

### Gate C — Storage, mappings and FD sharing

Prototype implementation status: Gate C is implemented and runtime-tested on
illumos. `gate_c_bo` covers storage, mappings, sharing, aliases, exporter exit
and rollback. `gate_c_withdraw` covers provider withdrawal while a BO is mapped
and pinned by synthetic scanout and job references. `gate_c_fault` covers
address/segment/IOMMU constraints and allocation, attachment and mapping
failure rollback. `gate_c_baseline` verifies global, client and domain
accounting baselines. The synthetic scanout/job references are Gate C
stand-ins only; real scanout and job objects and their withdrawal semantics
remain Gate D/E work. Detailed test coverage is in
`usr/src/test/os-tests/tests/gfx/README.md`.

Deliver memory domains, BOs, bounded accounting, canonical identity, CPU mappings/access contract, exports/imports and per-provider attachments. Extend the synthetic providers with core-owned, display-owned and accelerator-owned memory domains and distinct address/segment/IOMMU constraints and failure injection.

Pass create/map/share/import/destroy tests; exporter exit; mapping inheritance/partial unmap; FD exhaustion; copyout failure; alias handling; incompatible attachments; cross-role export/import in both directions; provider withdrawal while attached, synthetically scanned out or synthetically referenced by a job; zeroing and allocation-limit tests. Reference and charge counts return to baseline after final release. Real scanout/job withdrawal coverage remains Gate D/E work.
### Gate D — Synchronization, jobs and VM transactions

Prototype implementation status: Gate D is implemented and runtime-tested on
illumos. `gate_d_sync` covers fences, binary/timeline sync objects,
delayed/out-of-order completion, wait-any/all, timeout, interruption, error
propagation, poll integration and both cross-role wait flows;
`gate_d_withdraw` covers provider-death fence/job terminalization (including
draining delayed provider callbacks) and VM/BO quarantine; `gate_d_vm` covers
VM bind/replace/unbind, validation, aliasing, VA reuse, limits, lifetime and
contention; `gate_d_job` covers submission acceptance and idempotent retry,
completion fences, dependency waits, storage retention across timeout/failed
reset, role-scoped reset and admission limits; `gate_d_sched` covers engine
capability discovery, queue lifecycle, in-order queue dispatch, priority
selection, bounded starvation aging, queue depth admission and cross-open
ownership; `gate_d_race` covers provider-certified completion after reset,
concurrent submission/reset, VM bind/unbind/reset and queue-destroy races.
Job completion is provider-certified through the accelerator callback KPI;
controlled delayed/stuck test execution and reset flags remain synthetic and
are not hardware evidence. Restricted Intel/NVIDIA execution experiments
remain blocked on Gate F target selection.

Deliver core-owned completion fences, required binary/timeline operations, native event-loop integration, cross-role fence import/wait, optional accelerator scheduler helpers and accelerator VM bind/unbind transactions. Display providers must not require GPUVM or scheduler support. A controlled test signal source may precede real submission.

Pass delayed/out-of-order completion, dependency waits, interruption, wait-before-signal, bounded unsatisfied dependencies, error propagation, multi-object contention and reset races. Exercise render-completion-to-display-commit and display-release-to-accelerator-wait flows, and provider-death fence terminalization. Test hardware-still-active-after-timeout and failed-reset simulation without unsafe reclamation.

Begin restricted Intel and NVIDIA execution experiments as soon as their needed memory/sync subset exists. Keep render access restricted until isolation evidence passes; do not wait for an entire display stack to investigate GPU execution.

### Gate E — Display and split-provider contract proof

Prototype implementation status: Gate E is implemented and runtime-tested on
illumos. `gate_e_display` covers display topology snapshots, exclusive
ownership with explicit revocation/handoff and owner-close release, atomic
plane commits with provider-certified completion, input fences, completion and
scanout-release fences, explicit disable/power/reset, bounded framed event
queues with poll and overflow recovery, and renderer-to-display and
display-to-accelerator fence flows. `gate_e_split` covers combined `vgfx` versus
separate `vgfxd`/`vgfxa` provider modules, both attach orders, software
rendering with no accelerator, headless accelerator with no display, domain
mismatch rejection and allocation directions, independent withdrawal/reset/
power, display scanout surviving accelerator reset/withdrawal, renderer storage
surviving display withdrawal, and concurrent commit/ownership race stress.
Display lease objects (creation, export/import, lease-mediated ownership
handoff, revocation, creator death, lessee close, provider-withdrawal
revocation and admission limits) are implemented and runtime-tested in
`gate_e_leases`. Render-node delegation, privileged reset/high-priority
capability checks and cross-zone FD-transfer rejection are implemented and
runtime-tested in `gate_e_authority` (cross-zone transfer is not testable from
the global zone). Synthetic Gate E contract proof is complete; physical/virtual
hardware evidence remains Gate F and is blocked on target selection.

Deliver atomic display transactions, ownership, event queueing, input/output synchronization and explicit scanout release. Exercise the split in both topologies: (1) a combined driver registering display and accelerator roles against a shared private device context, and (2) separate display and accelerator providers/modules. Neither role may reach into the other's private structures or use LDI node calls for cross-role coordination.

Pass cross-provider sharing through the public core contracts, both attach orders, software rendering with no accelerator, headless accelerator with no display, mismatched DMA/IOMMU/memory-domain constraints, layout rejection, commit races, overflow recovery, independent shutdown/reset/power, display scanout surviving accelerator withdrawal/reset, and renderer storage surviving display disable/withdrawal. Both allocation directions and display-owned/accelerator-owned/core memory domains are exercised for supported combinations.

This synthetic split-provider gate is mandatory before stabilizing discovery, sharing or synchronization, even when ARM hardware remains unavailable, and covers both combined-driver and separate-provider topologies.

### Gate F — Physical and virtual target evidence

Preliminary target-selection status: the Intel `igfx` target is selected
(`8086:5912`, Kaby Lake HD Graphics 630), its feasibility/bring-up plan is
recorded in `docs/gfx/igfx-kabylake-feasibility.md`, and an `igfx` probe
skeleton is built and statically validated. Probe attach/BAR mapping,
forcewake/status reads and a restricted internal blitter self-test (GGTT +
execlists `MI_STORE_DWORD_IMM` with CPU readback of `0x5a5a1234`) were verified
on the host over SSH with the GPU left unbound. A property-gated restricted
core accelerator-provider registration path is implemented and
runtime-validated (`gate_f_igfx_provider`, including node teardown on
detach/unload). A restricted `gao_submit_job` core-BO GGTT/taskq execution
path was runtime-validated with `gate_f_igfx_job` (core fence wait and CPU
readback, plus fail-closed negative cases); the first-submission timeout was
fixed by writing both Gen8/9 ELSP ports and flushing scratch DMA before
submission. Interrupt setup/handler and interrupt-driven job completion were
runtime-validated with MSI. Fixed GGTT windows were replaced by a locked
bitmap allocator over the BAR0 PTE region; selftest and 1/2/9-page BO jobs were
runtime-validated with dynamic GGTT bases and repeated reuse.
Provider-specific default memory-domain selection (memory-domain descriptor
v4) was runtime-validated with the full synthetic suite and the igfx hardware
tests. A restricted per-job 3-level PPGTT path (job descriptor v2 with core VM
mapping snapshot, missing-mapping rejection and blitter reset fallback) was
runtime-validated for a 2-page mapping crossing a 2 MiB boundary. Persistent
per-VM 3-level PPGTT support (ops v3 VM callbacks and job descriptor v3 with
mapping id) was then runtime-validated via `./run-tests.sh --igfx`: multiple
mappings, overlapping replace, unbind/VA reuse, read-only rejection, pending
job unmap failing `EIO`, and provider VM teardown. Accelerator ops version 4
adds provider `gao_reset`; restricted reset/failure handling was
runtime-validated with simulated reset failure retaining pending work, wedged
role rejecting new jobs, successful reset terminalizing work and post-reset
job completion. Persistent-VM hardening additionally validated aliased
mappings, rejected oversized-mapping rollback, independent multi-VM lifecycle
and VM handle destruction while a dependent job is pending. Accelerator
isolation/gating hardening is implemented pending hardware validation:
provider descriptor version 5 gates unprivileged job submission on
`GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT` or `drv_priv(9F)`; `igfx`
advertises the fixed kernel-built blitter path, validates job/BO/VM
invariants, supports controlled `GDI_JOB_FLAG_TEST_FAULT` engine-fault
injection, serializes reset against the job worker with `is_engine_lock`, and
marks the role wedged on unsafe engine-stop failure. `gate_f_igfx_isolation`
covers four-VM same-VA isolation, concurrent multi-VM rounds, same-BO alias,
fault recovery, pending-job-handle destruction and unprivileged child
submission. An approved `./run-tests.sh --igfx` run passed (`rc=0`):
`gate-f-igfx-isolation: ok vms=4 jobs=15 alias fault pending unpriv`; the
controlled fault injection logged engine faults (`esr=0x1 eir=0x1`, two
attempts) and later jobs succeeded, all existing synthetic and `igfx` tests
passed across full, repeated-full and display-only cycles with 43 display
restores, zero restore failures/mismatches, zero pipe-off timeouts and zero
audio readback/selftest failures. Validation exposed a stale/default
`DSPSTRIDE_A=0x200` while the firmware plane was disabled; display setup now
derives the minimum aligned stride from `PIPESRC` (`display plane disabled;
using minimum stride=0x1e00`, 2025 pages). Host cleanup left only product
`gfx`/`gdi` loaded. Display lifecycle hardening and observability are
implemented pending hardware validation: `GDI_IOC_DISPLAY_STATS` exposes
per-provider display counters via `libgfx` `gdi_display_stats()`,
`gate_e_display` checks stats plus event overflow/owner/power/commit
behavior, and `gate_f_igfx_display_stress` covers repeated modeset/disable/
power/reset cycles, lease handoff/revocation with active scanout, owner close
with active scanout, event overflow/recovery and restricted-scope fail-closed
checks. An approved `./run-tests.sh --igfx` run passed (`rc=0`) with
`gate-f-igfx-display-stress: ok cycles=4 commits=13 resets=5
events_dropped=86`; the run completed 55 display restores (33 full + 5
repeated + 17 display-only) with zero restore failures/mismatches, zero
pipe-off timeouts and zero audio readback/selftest failures, and host
cleanup left only product `gfx`/`gdi` loaded. Read-only
VBT/OpRegion discovery was then implemented and runtime-validated: the probe
maps the ACPI OpRegion at the raw ASLS offset, parses VBT version 100 / BDB
version 209 and enumerates the child-device table (DPA, HDMIB, DPC, DPD and
DPE entries). A restricted display-provider registration path was then
implemented and runtime-validated to expose up to four VBT-derived
connectors/heads/planes with `UNKNOWN` status and fail-closed `ENOTSUP`
commits; `gate_f_igfx_display` verified display-node identity, wrong-node
rejection, topology, ownership, power/disable/reset, and reported four
connectors with one VBT entry truncated. A read-only GMBUS EDID probe was
then added and hardware-validated: GMBUS was accessible but all four exposed
connectors reported `edid=absent rc=-1`, leaving connector status `UNKNOWN`.
Distinct GMBUS reason reporting was added afterward; a further run reported
`reason=timeout` on all four connectors, so the GMBUS register window was
corrected to PCH offsets (`0xc5100`..`0xc5120`). The next run found a valid
EDID on HDMIB (DPA timeout, DPC NAK, DPD timeout), but the first accelerator
job failed to observe its BCS user interrupt. Masking GMBUS alone did not fix
it; masking/clearing display/PCH interrupt status/mask registers around
restricted GT interrupt setup fixed the regression and was hardware-validated
with HDMIB `edid=present` and all accelerator jobs completing. A read-only
DDI/HDMI path probe was hardware-validated: HDMIB is selected on DDI B with
its DDI buffer enabled and transcoder A configured; DPC/DPD DDI buffers are
disabled. A restricted HDMIB/DDI B/transcoder A scanout commit path was
hardware-validated using captured firmware pipe timing, the firmware display
surface's saved contiguous GGTT PTE range, and display-taskq plane/pipe/DDI
programming with rollback/restore and reset (`gate_f_igfx_scanout: ok
mode=1920x1080`; commit, replacement/disable/reset release fences and owner
scanout state passed; no visual output inspection). This is not yet a full
core accelerator-role `I01` result or display `I02`/`C10` evidence; full GPUVM
isolation/security, full fault containment, PLL/link modesetting, visual
verification and console recovery remain.
NVIDIA, VirtualBox and ARM remain blocked on hardware/configuration
selection. The full Gate F pass criteria below still apply.

Run the common conformance suite and target-specific tests in Section 9. Implement only the exact allowlisted devices. Retain hardware quirks behind providers, and revise common contracts when more than one provider demonstrates a genuine missing abstraction. Report display-controller and accelerator evidence separately for each target; a display-only milestone may pass independently of accelerator bring-up.

Pass the Intel, NVIDIA and VirtualBox baseline evidence separately. The integrated three-provider milestone is incomplete until all three pass their declared role scope. Physical ARM is an additional named gate, required before claiming Rockchip/Mali hardware support; synthetic success is not a replacement.

### Gate G — Existing userspace integration

Deliver the selected Mesa/GBM/compositor ports with reproducible build instructions. Run a real consumer through allocation, sharing, synchronization and presentation, exercising separate display and accelerator node use: the compositor opens the display node for modeset/presentation and the accelerator node for GPU allocation/submission, while the software-rendered path uses display only. Accelerated claims require actual GPU work and correct output; report software fallbacks and copies.

Pass device discovery, repeated presentation, consumer restart, allocation pressure and role-scoped device-loss recovery for the supported path. A bespoke tool alone cannot stabilize a general graphics ABI. Vulkan and Xorg/Xwayland remain explicit milestones if outside the first demonstrated path.

### Gate H — Hardening and operational acceptance

Not started. Gate F is blocked on target selection in `docs/gfx/targets.md`;
Gate G is blocked on pinned external userspace integration repositories.
Gate H's remaining scope includes role-aware zone delegation/accounting,
suspend/resume, FMA/wedged reporting, console recovery, mdb diagnostics,
observability and performance baselines.

Complete lease implementation/tests, role-aware zone delegation/accounting, independent display/accelerator suspend/resume, reset and withdrawal, wedged-device reporting/FMA, console recovery, mdb diagnostics and required performance baselines. Run fault, concurrency and regression suites on debug kernels and normal builds.

Pass hostile-client isolation across display and accelerator roles, cross-zone quota and accounting tests including provider withdrawal, teardown under load, repeated reset where hardware supports it, display survival while the accelerator is wedged or reset and vice versa, and bounded event/job storage. Record exact residual limitations and unsupported operations. Optional hardware features do not pass by silently skipping tests.

### Gate I — ABI stabilization and release

Review each candidate stable interface against synthetic coverage, relevant physical evidence and an existing userspace consumer. Publish supported capabilities, compatibility tests, release notes, packaging and recovery instructions. Stable ABI includes actual semantic documentation, not manpage stubs. Stabilize common-object, display-controller and accelerator interfaces independently where evidence supports it.

Stabilization may be incremental. Interfaces supporting split devices and cross-role objects need Gate E evidence; claims of physical ARM support require its Gate F evidence. A display-only interface may stabilize with display evidence, but cross-role lease, fence and sharing contracts require split-provider evidence. Anything lacking adequate evidence stays experimental and is clearly labeled.

## 9. Mandatory validation matrix

| ID | Validation | Passing evidence |
| --- | --- | --- |
| C01 | Open identity | Two independent opens per role remain isolated; dup/fork/transferred descriptors follow documented shared identity; display and render open authority are separated |
| C02 | Storage lifetime | Close handles/FDs in varied order while mappings, imports, jobs and scanout retain storage correctly, including across provider-role withdrawal |
| C03 | ABI failures | Invalid sizes/flags, overflow, stale IDs and copy faults fail with documented side effects |
| C04 | Submission acceptance | Result-delivery failure cannot cause undocumented duplicate execution on retry |
| C05 | Synchronization | Correct waits, terminal status, timeline export/import and event-loop behavior, including cross-role render-completion/display-release fences and provider-death terminalization |
| C06 | Reservations/VM | Aliased BOs, opposing lock orders, bind/unbind and concurrent role reset cause no deadlock or stale access |
| C07 | Failure reclamation | Late DMA/completion, provider withdrawal and failed reset never allow premature storage or VA reuse |
| C08 | Security | Forbidden commands/addresses and cross-client reads cannot escape the declared isolation boundary; display and accelerator authorities cannot bypass each other |
| C09 | Quotas/zones | Resource exhaustion stays bounded; charges survive transfers and role withdrawal correctly and another client makes progress within declared limits |
| C10 | Events/display | Atomic validation, commit/release, owner death and overflow recovery preserve references and access control; display works with software rendering and no accelerator |
| C11 | Role independence | Display and accelerator providers register/unregister independently; opening one node grants only that role; wrong-node ioctls fail with documented errno; combined-driver partial detach leaves the other role safe |
| C12 | Memory-domain ownership | Core-, display- and accelerator-owned domains export/import across roles; storage and charges survive owning-provider withdrawal until last attachment/release with no premature reuse |
| C13 | Independent reset/power | Accelerator reset/wedge/withdrawal while display scans out and display disable/reset/withdrawal while accelerator jobs/BOs live; defined role states and safe storage retention |
| I01 | Intel UMA execution | Accelerator role: CPU pattern → real GPU operation → CPU readback matches expected data with required synchronization |
| I02 | Intel presentation | Display role: real output, buffer release and selected output disconnect/recovery work; console recovery recorded |
| N01 | VRAM backing | Accelerator memory domain: placement query plus provider evidence confirms tested storage is in VRAM, not merely system RAM on a discrete device |
| N02 | VRAM data path | Upload → real GPU operation in VRAM → download produces expected bytes |
| N03 | CPU aperture/residency | Test beyond CPU-visible aperture where applicable; nonmappable BOs and bounded allocation failure are handled correctly |
| N04 | Turing recovery | Accelerator role: completion, timeout and supported reset paths preserve memory safety; firmware/GSP failures are tested where applicable and reset limitations explicitly recorded |
| V01 | VirtualBox display | Display role: chosen controller presents expected pixels and handles resize using declared capabilities |
| V02 | VirtualBox async path | Host/guest completion and resource teardown tested where implemented; accelerator role remains unsupported until its own execution evidence exists |
| S01 | Split discovery | Independent display/accelerator providers in both combined-driver and separate-provider topologies and either attach order; explicit role/capability discovery; no numerical pairing assumption and no LDI peer calls |
| S02 | Split sharing | Public export/import, distinct per-role memory domains/attachments/mappings, compatible allocation directions and deterministic rejection |
| S03 | Split timing | Display waits for render; renderer waits for release; producer death, accelerator withdrawal/reset and display disable cannot free active storage |
| A01 | ARM platform/coherency | Physical board validates separate display/accelerator DMA/IOMMU constraints, cache maintenance and ordering for CPU → Mali → display |
| A02 | ARM presentation | Known image rendered by Mali accelerator provider and scanned out by Rockchip display provider; capture/CRC/writeback where available or documented external capture verifies output |
| A03 | ARM independence | GPU reset/display disable, role withdrawal and supported power transitions retain the other provider's references safely |
| U01 | Real consumer | Pinned existing userspace path works end to end using display and accelerator nodes as applicable, with acceleration/copy/fallback status recorded; display-only path uses no fake accelerator |

For every result record commit, target profile, provider role scope (display, accelerator or shared/common), firmware, test command, seed, expected output, observed result and relevant logs. Use PASS, FAIL, BLOCKED or UNSUPPORTED; a skipped required test is not PASS. Track known failures rather than deleting assertions.

Synthetic fault injection must include allocation failure at ownership transitions, lost/delayed/duplicate/stale completion, out-of-order work, reset failure, role withdrawal during callbacks or scanout, unsignalled dependencies and small event/memory quotas. Synthetic noncoherence can expose contract omissions but cannot prove real ARM cache correctness.

Hardware tests requiring destructive device reset run only on the selected test environment with a recovery path. Physical surprise removal is tested where feasible; otherwise document the limitation and retain injected withdrawal coverage.

## 10. CI, observability and performance

Run fast ABI and synthetic tests per change on an illumos execution environment. Maintain scheduled or manually triggered hardware suites with pinned profiles. Cross-compilation alone is not execution evidence. Grow regression coverage only where it tests behavior, invariants or known failure modes.

Expose per-device, per-provider-role, per-memory-domain and appropriately restricted per-client/zone counters: system/VRAM/pinned bytes per domain, attachments, live references, queue depth, submitted/completed/failed jobs, role states, timeout/reset counts, event overflow and presentation counts. Distinguish quarantined bytes from reclaimable memory.

Provide DTrace events for provider-role registration/withdrawal, memory-domain allocation/import/mapping, VM transactions, submission/dependencies, fence status, commit/presentation/release, reset and removal. Include provider role, correlation IDs and generations without leaking kernel pointers or other clients' contents. Provide mdb walkers or equivalent usable inspection for live objects, role state, memory domains and pending dependencies.

Record latency/throughput baselines for allocation, sharing, submit-to-completion, presentation and CPU/GPU transfers, plus CPU overhead and memory high-water marks. Set target-specific regression budgets after measurement. Correct output, bounded resources and safety take precedence over performance.

## 11. Current implementation state and next work

Implemented and runtime-tested on illumos:

- Gates A–C: role-specific nodes/registries, exported FD prototypes, BOs,
  mappings, sharing, attachments, withdrawal/quarantine, constraints, fault
  injection, accounting baselines and synthetic scanout/job references.
- Gate D synchronization, jobs, VM transactions, scheduler helpers and
  provider-certified completion: core-owned completion fences, binary sync
  objects and timelines; wait-any/all, timeout, interruption and error
  propagation; pollable exported fence descriptors; cross-role export/import;
  provider-death terminalization; accelerator VM bind/replace/unbind; job
  submission with dependency waits, storage pinning, idempotent token
  acceptance, role-scoped reset and provider completion callbacks; engine
  capabilities, queues, in-order dispatch, priority selection and bounded
  starvation aging; reset/concurrency race coverage (`gate_d_sync`,
  `gate_d_withdraw`, `gate_d_vm`, `gate_d_job`, `gate_d_sched`,
  `gate_d_race`).
- `libgfx`, `gfxinfo`, build integration and runtime test harness.

Next implementation work: preliminary Gate F work has started for the
selected Intel target (`igfx`: Kaby Lake HD Graphics 630, `8086:5912`; profile
in `docs/gfx/targets.md`, feasibility and staged plan in
`docs/gfx/igfx-kabylake-feasibility.md`). Restricted accelerator execution
(self-test, provider registration, core-BO jobs, MSI completion, dynamic
GGTT allocation, provider-specific default memory-domain selection, restricted
per-job PPGTT execution/reset fallback, restricted persistent per-VM PPGTT
bind/replace/unbind and restricted provider reset/wedged-role handling) is
runtime-validated; read-only VBT/OpRegion child enumeration is also
runtime-validated; restricted display-provider registration/topology is also
runtime-validated (four VBT-derived connectors, fail-closed commit, no
scanout), and the read-only GMBUS EDID probe was hardware-validated with no
EDID found on the exposed connectors; after correcting the GMBUS window to
PCH offsets, HDMIB reported a valid EDID but exposed a BCS user-interrupt
regression from GMBUS interrupt masking; masking/clearing display/PCH
interrupt status/mask registers around restricted GT interrupt setup fixed it
and was hardware-validated. The read-only DDI/HDMI path probe was also
hardware-validated (HDMIB/DDI B selected; DDI buffer enabled; transcoder A
configured). Restricted HDMIB/DDI B/transcoder A scanout programming was
hardware-validated (`gate_f_igfx_scanout: ok mode=1920x1080`, restricted
fence/lifecycle evidence without visual output inspection). Full GPUVM
isolation/security and full fault-containment work remain, and display
bring-up remains pending PLL/link modesetting, visual verification and
console recovery.
`./run-tests.sh --igfx` encodes the approved
synthetic-plus-igfx validation and cleanup workflow; after the `gdi` rename
and test-only `vgfx*` changes it was revalidated (`rc=0`) with the synthetic
suite, `gate-f-igfx-display` and `gate-f-igfx-scanout` passing and test-only
providers removed on exit. The recovery path now saves/restores all display
registers changed by commit and verifies GGTT PTE/register readback;
`gate_f_igfx_recovery` covers disable/reset/power-off and the harness covers
live detach/unload withdrawal. An approved `./run-tests.sh --igfx` run passed
(`rc=0`) with both recovery modes, seven `display restore ok` logs (2025 PTEs
and `dspcntr=0x0`/`surf=0x0` matching) and no mismatch/failure. Visual
console/panel observation remains a separate manual check and was not
performed on the SSH-only host. P0.2 mode discovery is implemented and hardware-validated (EDID base-block
detailed-timing parser, `GDI_IOC_DISPLAY_MODES`, `gdo_get_modes` provider ops
version 2, `gate_f_igfx_modes` and synthetic negative checks): an approved
`./run-tests.sh --igfx` run passed (`rc=0`) with `gate-f-igfx-modes: ok
connectors=4 modes=2 preferred=1920x1080@60`, HDMIB reporting 1920x1080@60
and 1366x768@60 detailed timings. P0.2b real modesetting is
hardware-validated: an approved `./run-tests.sh --igfx` run passed (`rc=0`)
for the full and display-only cycles, switching explicit EDID modes
1920x1080@60 -> 1366x768@60 -> 1920x1080@60 with DPLL1/DDI/pipe/plane
programming, AVI/GCP infoframes, rollback snapshots and successful
replacement/disable release fences; each cycle logged 17 successful firmware
restores with no mismatch/failure; a second approved run repeated `rc=0`
with the same transitions and restore counts. Hotplug polling and connector
status notifications are hardware-validated for the non-disruptive path:
`gate-f-igfx-hotplug: ok connectors=4 connected=1 modes=2` passed in both
cycles of an approved `./run-tests.sh --igfx` run (`rc=0`). Physical
disconnect/reconnect uses the operator `gate_f_igfx_hotplug --wait` mode
(`run-tests.sh --igfx-hotplug-wait [seconds]`), which holds an active scanout
and verifies disconnect events/release/scanout loss/mode clearing/validation
rejection followed by reconnect event/restored modes/fresh scanout commit.
Physical hardware validation passed
(`gate-f-igfx-hotplug: ok disconnect reconnect scanout modes=2`): HDMIB
disconnect logged `reason=nak` with 2025 PTEs restored, reconnect restored
`modes=2`, and a fresh 1920x1080 scanout commit/restore passed. Combined
display + accelerator lifecycle coverage is implemented in
`gate_f_igfx_combined` (cross-role BO use, concurrent scanout/jobs, both
cross-role fence chains, independent resets, display owner close, accounting
and live combined withdrawal). An approved `./run-tests.sh --igfx` run passed
(`rc=0`) with `gate-f-igfx-combined: ok scanout jobs fences reset close` in the
full and repeated full cycles and `gate-f-igfx-combined: ok withdrawal` during
live combined unload; 43 display restores succeeded with zero
failures/mismatches and two accelerator resets succeeded (`faults=0`). The
first attempt exposed a test provider-name expectation bug fixed in
`7a7a2fd`. Manual visual observation with an operator at the physical display
(Samsung T24C550) confirmed preferred 1920x1080 solid-color scanout and
console restoration after disable, reset and live unload, but exposed an
alternate 1366x768 artifact (green/black stripes while the monitor OSD
reported 1366x768@60); current setup/cross-check handoff is recorded in
`docs/gfx/igfx-visual-handoff.md`. Pipe disable/enable sequencing and Linux-matching AVI
InfoFrame checksum/VIC/aspect/scan fields plus full 32-byte DIP payload
programming were implemented; revalidation on the T24C550 still showed the 1366x768 stripe artifact; a
cross-check against Linux or another source/sink is needed to distinguish sink
behavior from an igfx difference. A full `./run-tests.sh --igfx` regression
run after these changes passed (`rc=0`) across full, repeated-full and
display-only cycles, with 43 successful display restores, zero restore
failures/mismatches, zero pipe-off timeouts and two successful accelerator
resets. HDMI audio is explicitly outside the restricted display-only path
(no HDA integration); initial architecture investigation is recorded in
`docs/gfx/igfx-hdmi-audio-investigation.md`, and the `audiohd` integration
handoff for `illumos-gate` is in
`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`. Display-side groundwork is
implemented without an `audiohd` consumer: `gdi` ops v4 adds `gdo_get_audio`
and `GDI_IOC_DISPLAY_AUDIO` with core ELD validation; `igfx_edid` parses CEA
audio/speaker/HDMI-VSDB blocks and builds a CEA-861D ELD; `igfx` reads the
first CEA extension, stores per-connector audio/ELD state, exposes it through
the query and clears it on disconnect; `gate_f_igfx_edid` and
`gate_e_display` cover the synthetic contract, and `gate_f_igfx_audio` adds a
hardware display-audio query test.  An approved `./run-tests.sh --igfx` run
passed (`rc=0`) with `gate-f-igfx-edid: ok sads=2 eld=36` and
`gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` in full and
display-only cycles (HDMIB log `audio=present sads=1 eld=32`; 43 restores, zero
failures/mismatches, zero pipe-off timeouts, two accelerator resets).  GDI
audio consumer registration/binding and provider enable/disable callbacks are
implemented in `gdi` core (`gdi_audio.h`, display ops v5) with a synthetic
`vgfx` attach-time consumer self-test.  An approved `./run-tests.sh --igfx`
run passed (`rc=0`) with the self-test executing during module load, all
existing tests passing, and `gate-f-igfx-audio: ok connectors=4 audio=1
sads=1 eld=32` in full and display-only cycles (43 restores, zero
failures/mismatches, zero pipe-off timeouts, two accelerator resets).
`igfx` GPU display-audio register programming and `igfx` audio enable/disable
callbacks are implemented behind `bringup_audio=1` with
`HSW_AUD_PIN_ELD_CP_VLD`/`HSW_AUD_CFG_A`/`HSW_AUD_M_CTS_ENABLE_A`
programming, display snapshot/restore/rollback coverage and a one-shot
`bringup_audio_selftest=1` 48 kHz stereo probe after the first successful
scanout commit; `run-tests.sh --igfx` enables the properties and checks
selftest logs.  An approved `./run-tests.sh --igfx` run passed (`rc=0`):
selftest logged `igfx: audio selftest ok count=1` in full, repeated-full and
display-only cycles; HDMIB firmware audio state was
`cfg=0x70fa60 mcts=0x0 pin=0x0`, enable programmed
`aud_cfg=0x79fa60 mcts=0x0 pin=0x4` at 48 kHz stereo and disable restored
`pin=0x0`; 43 display restores succeeded with zero failures/mismatches, zero
audio readback/selftest failures, zero pipe-off timeouts and two accelerator
resets.  Actual `audiohd` consumer integration and HDMI playback remain
pending. P0.3 display-lifecycle hardening is hardware-validated: an approved
`./run-tests.sh --igfx` run passed (`rc=0`) for the full and display-only
cycles, with no render node or accelerator setup in display-only mode,
repeated enable/disable cycles, controlled replacement-failure rollback
(commits 91/109), display BO accounting baseline checks, 16 successful restores
per cycle and clean host teardown. Runtime hardware experiments await explicit
approval. NVIDIA, VirtualBox and ARM targets remain blocked on
hardware/configuration selection; Gate G remains blocked on pinned external
userspace integration repositories.

Before merging any feature, include its contract, negative tests, ownership
transitions and teardown behavior.

## 12. Open decisions and release checklist

Resolved framework decisions are recorded in `docs/gfx/decisions.md`. The
following remain open:

| Decision | Deadline |
| --- | --- |
| Exact Intel generation and Turing GTX 16-series variant/PCI IDs | Gate A; before hardware-specific implementation. Intel resolved: Kaby Lake HD Graphics 630 `8086:5912`; Turing still open |
| VirtualBox controller/release and acceleration scope | Gate A |
| Cross-role relationship/constraint model and independent reset/power semantics | Before Gate E implementation |
| Combined-driver shared-context versus separate-provider module lifecycle | Before combined hardware bring-up |
| Initial Mesa/GBM/compositor versions and port boundaries | Gate A |
| Sync protocol baseline and ambiguous-submit resolution | Before Gate D implementation |
| Display ownership, release and event semantics | Before Gate E implementation |
| ARM board/platform dependencies and exact output | Before physical ARM work |
| Lower-level platform/display-link interfaces that use DDI/platform APIs versus LDI | Before physical ARM/display bring-up |
| Concrete ioctl numbering/errno/extensibility and stable subset | Defined with implementation; reviewed in Gate I |
| GBM/libdrm packaging, symbols and coexistence | Before installing userspace libraries |

The implementation agent should resolve routine implementation choices using evidence and record them as architecture decisions. Hardware not available to the agent remains BLOCKED with a reproducible test plan. Do not invent results or claim unsupported features. Working rules are in `AGENTS.md`.

Release labels must distinguish:

- **Framework prototype:** Gates B–E synthetic contracts demonstrated, including both combined-driver and separate-provider split topologies; UAPI experimental.
- **Three-provider architecture validation:** Intel, NVIDIA and VirtualBox declared role scopes pass Gate F plus applicable common tests; state whether display and accelerator roles are both validated per target.
- **Physical split-provider validation:** selected Rockchip/Mali display and accelerator providers pass A01–A03 and related common tests.
- **Supported userspace path:** Gate G evidence for a named consumer/API combination using display and/or accelerator roles as declared.
- **Stable supported release:** applicable Gate H/I checks pass, supported role scope and exclusions published.

A display-only validation must not be labeled accelerated or combined-device validation.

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
- **R14:** Apple IOKit `IOGraphics`/`IOFramebuffer` and `IOAcceleratorFamily2` interfaces — conceptual reference for separating display control from command submission; no names, APIs or object model are reused.
- **R15:** illumos layered driver interface (`<sys/sunldi.h>`, `ldi_open_by_name(9F)`, `ldi_ioctl(9F)`) — evaluated as a possible node-to-node transport and deliberately not used for internal gfx provider coordination.

## Final instruction to the implementation agent

Continue implementation incrementally: preserve first-class display and accelerator provider roles and memory-domain ownership, then validate the hard contracts through distinct providers and existing userspace. Preserve the requested Intel, NVIDIA and VirtualBox targets while narrowing initial device support. Exercise both combined-driver and separate-provider split topologies before the ABI settles, without using LDI as the internal peer transport. Treat memory safety, unprivileged isolation, lifetime correctness and truthful test evidence as release requirements. Hardware knowledge belongs behind providers; display and accelerator roles must remain independently usable and independently recoverable where hardware permits; shared semantics must survive all four architectural cases.


## Full display contract implementation checkpoint

The restricted display contract has been replaced by the canonical full
display contract rather than retained as a compatibility layer:

- `GDI_IOC_DISPLAY_TOPOLOGY`, `GDI_IOC_DISPLAY_MODES`,
  `GDI_IOC_DISPLAY_COMMIT` and `GDI_IOC_DISPLAY_COMMIT_QUERY` now use the
  capability-driven multi-connector/encoder/head/plane topology, full mode
  descriptors, multi-plane/multi-head atomic commits, scaling, rotation,
  alpha/z-order, extended formats, HDR/VRR/color properties and release-fence
  semantics. The temporary `_V2` ioctl names and old v1 display structures
  have been removed.
- Provider contract version 4 / display ops version 6 exposes the canonical
  topology arrays and `gdo_get_modes`, `gdo_validate` and `gdo_commit`.
- Core validates structural state and delegates hardware constraints to the
  provider; the synthetic `vgfx` provider implements the full feature set.
- `gate_e_display_full` validates the synthetic full contract (topology, full
  mode queries, multi-plane/multi-head, scaling/rotation/alpha/z-order, HDR/VRR
  and negative cases).
- `igfx` builds topology/modes from VBT/EDID, polls all connectors for hotplug
  changes and implements dynamic connector/DDI selection for the primary-plane
  HDMI path, with capability descriptors advertising only the currently
  implemented path. Hardware multi-plane/scaling/HDR/VRR, DP link training and
  broader connector/clock support remain follow-up work before full
  `I02`/`C10`.
- An approved `./run-tests.sh --igfx` runtime run passed with
  `gate-e-display-full: ok connectors=2 heads=2 planes=3 modes=3 commits=4`
  and `gate-f-igfx-display-full: ok connectors=5 modes=2 commit=1920x1080`
  (the expanded canonical topology now includes the DPE VBT child), 56
  successful display restores and zero restore failures/mismatches, pipe-off
  timeouts or audio readback/selftest failures; host cleanup left only product
  `gfx`/`gdi` loaded.


## Expanded display hardware breadth implementation checkpoint

The `igfx` display backend now implements the planned full display breadth
behind capability-gated validation: three planes per head (primary, overlay,
cursor), multi-head resource assignment, universal-plane/cursor/scaler/rotation
programming, alpha/z-order, extended RGB/YCbCr format encodings, generalized
AVI/GCP/HDR DIP generation, expanded EDID/CEA/DisplayID discovery, VRR
capability gating and DP/eDP/MST/DSC programming helpers. `igfx` derives
connector/head/plane capabilities from parsed EDID and DPCD and fails closed
for unsupported combinations. `gate_f_igfx_display_features` was added to the
hardware suite and the existing topology expectations were updated for the
three-planes-per-head model. This checkpoint passed an approved `./run-tests.sh --igfx` runtime run
(`rc=0`): `gate-f-igfx-display-features: ok planes=15 commit=1920x1080`,
`gate-f-igfx-display-full: ok connectors=5 modes=9 commit=1920x1080`,
`gate-f-igfx-display-stress: ok cycles=4 commits=15 resets=5
events_dropped=86`, all synthetic and existing igfx tests passed across full,
repeated-full and display-only cycles, 58 display restores succeeded with zero
failures/mismatches, zero pipe-off timeouts, three audio selftests passed and
host cleanup was clean. The run is commit/register/lifecycle evidence for the
multi-plane/overlay/cursor and scaling/alpha/z-order paths; visual output and
sink-dependent HDR/VRR/DP/MST/DSC behavior remain unvalidated or
capability-gated and are not full `I02`/`C10` evidence.


## Accelerator `I01` hardening implementation checkpoint

The `igfx` accelerator path now implements explicit userspace job
cancellation, per-job timeout terminalization, stuck-job cancel/timeout
support, failed-reset wedging and reset recovery, active-job mapping mutation
protection, provider PPGTT allocation rollback with a controlled
fault-injection hook, multi-process GPUVM isolation tests and display-survival
fault-containment/reset-stress tests. The hardening contract and error matrix
are in `docs/gfx/accelerator-hardening.md`. Static validation passed
(`cstyle`, `smatch`, kernel/libgfx/test builds, `ksh93 -n`, 32/64-bit UAPI
layout check). An approved `./run-tests.sh --igfx` runtime validation run
passed (`rc=0`): `gate-d-job-cancel: ok cancel timeout replace`,
`gate-f-igfx-cancel: ok cancel timeout wedged reset`,
`gate-f-igfx-gpuvm: ok multiclient alias readonly busy fault limit`,
`gate-f-igfx-fault-scanout: ok fault timeout wedged reset scanout`,
`gate-f-igfx-reset-stress: ok cycles=10 faults=10 timeouts=10`, all existing
tests passed across full/repeated-full/display-only cycles, 59 display restores
with zero failures/mismatches, zero pipe-off timeouts, three audio selftests,
13 injected engine faults, 32 accelerator resets and clean host teardown.
