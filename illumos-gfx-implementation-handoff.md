# Handoff: illumos-native GPU framework and implementation roadmap

Revision: 4 — 2026-12-30  
Working subsystem name: **gfx**  
Status: implementation roadmap; Gates A–E complete, Gate F `igfx` partially validated, interfaces remain experimental until the stabilization gate.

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

Protected content, GPU virtualization/passthrough, SVM/PASID, recoverable GPU page faults and arbitrary user-memory registration are deferred and must fail closed. Expanded display features (HDR, VRR, complex topologies, DP/eDP, MST/DSC) are capability-gated and must not be advertised as supported until validated; define extension boundaries rather than implementing placeholder success paths.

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

Status: complete (synthetic and runtime-tested). BOs, mappings, sharing,
accounting, constraint/failure rollback and synthetic scanout/job withdrawal
coverage are documented in `docs/gfx/decisions.md` and
`usr/src/test/os-tests/tests/gfx/README.md`.

Deliver memory domains, BOs, bounded accounting, canonical identity, CPU mappings/access contract, exports/imports and per-provider attachments. Extend the synthetic providers with core-owned, display-owned and accelerator-owned memory domains and distinct address/segment/IOMMU constraints and failure injection.

Pass create/map/share/import/destroy tests; exporter exit; mapping inheritance/partial unmap; FD exhaustion; copyout failure; alias handling; incompatible attachments; cross-role export/import in both directions; provider withdrawal while attached, synthetically scanned out or synthetically referenced by a job; zeroing and allocation-limit tests. Reference and charge counts return to baseline after final release. Real scanout/job withdrawal coverage is provided by Gate D/E tests.

### Gate D — Synchronization, jobs and VM transactions

Status: complete (synthetic and runtime-tested). Fences, timelines, jobs, VM
transactions, scheduler helpers, provider-certified completion and reset/race
coverage are documented in `docs/gfx/decisions.md` and the test README. The
Intel `igfx` accelerator path is validated under Gate F; NVIDIA hardware
experiments remain blocked on target selection.

Deliver core-owned completion fences, required binary/timeline operations, native event-loop integration, cross-role fence import/wait, optional accelerator scheduler helpers and accelerator VM bind/unbind transactions. Display providers must not require GPUVM or scheduler support. A controlled test signal source may precede real submission.

Pass delayed/out-of-order completion, dependency waits, interruption, wait-before-signal, bounded unsatisfied dependencies, error propagation, multi-object contention and reset races. Exercise render-completion-to-display-commit and display-release-to-accelerator-wait flows, and provider-death fence terminalization. Test hardware-still-active-after-timeout and failed-reset simulation without unsafe reclamation.

Begin vendor execution experiments as soon as their needed memory/sync subset exists. Keep unprivileged render access gated until isolation evidence passes; do not wait for an entire display stack to investigate GPU execution.

### Gate E — Display and split-provider contract proof

Status: complete (synthetic and runtime-tested). Display ownership, commits,
events, split-provider topologies, leases and delegation coverage are
documented in `docs/gfx/decisions.md` and the test README. Physical/virtual
hardware evidence is covered by Gate F target scopes.

Deliver atomic display transactions, ownership, event queueing, input/output synchronization and explicit scanout release. Exercise the split in both topologies: (1) a combined driver registering display and accelerator roles against a shared private device context, and (2) separate display and accelerator providers/modules. Neither role may reach into the other's private structures or use LDI node calls for cross-role coordination.

Pass cross-provider sharing through the public core contracts, both attach orders, software rendering with no accelerator, headless accelerator with no display, mismatched DMA/IOMMU/memory-domain constraints, layout rejection, commit races, overflow recovery, independent shutdown/reset/power, display scanout surviving accelerator withdrawal/reset, and renderer storage surviving display disable/withdrawal. Both allocation directions and display-owned/accelerator-owned/core memory domains are exercised for supported combinations.

This synthetic split-provider gate is mandatory before stabilizing discovery, sharing or synchronization, even when ARM hardware remains unavailable, and covers both combined-driver and separate-provider topologies.

### Gate F — Physical and virtual target evidence

Current status: the Intel `igfx` target is selected (`8086:5912`, Kaby Lake
HD Graphics 630; profile in `docs/gfx/targets.md`, plan in
`docs/gfx/igfx-kabylake-feasibility.md`). `igfx` has hardware validation for
its display and accelerator roles within the scopes below. NVIDIA,
VirtualBox and ARM remain blocked on hardware/configuration selection.

Implemented and hardware-validated for `igfx`:

- Accelerator role: fixed kernel-built blitter/render jobs over core BOs,
  dynamic GGTT and persistent per-VM PPGTT, interrupt-driven completion,
  provider reset/wedged handling, job cancellation and timeouts,
  unprivileged submission gating, fault injection, multi-VM isolation and
  display-survival/reset-stress coverage. Standard user command-buffer
  submission (`GDI_JOB_VERSION 4`, `GDI_JOB_FLAG_COMMAND`,
  `GDI_ENGINE_CAP_USER_COMMAND`, `libgfx` `gfx_job_submit_command()`) and the
  `igfx` validated allowlist adapter are implemented and hardware
  runtime-validated for all four fixed engines
  (`gate-f-igfx-command: ok bcs rcs vcs vecs store reject readonly
  unmapped`; `docs/gfx/igfx-command-submission.md`). Contract and error
  matrix:
  `docs/gfx/accelerator-hardening.md`.
- Display role: canonical full display contract, VBT/EDID topology and mode
  discovery, DPLL/DDI/pipe modesetting, hotplug (including physical
  disconnect/reconnect), scanout commit/restore, display lifecycle stress and
  observability, combined display+accelerator lifecycle and withdrawal.
  Expanded capability-gated paths exist for multi-plane/cursor/scaling/
  rotation, extended formats/color/HDR/VRR metadata, DP/eDP/MST/DSC and
  expanded EDID/CEA/DisplayID parsing.
- Display audio: per-connector ELD/audio query, core audio-consumer binding,
  and opt-in `igfx` GPU audio register programming with register readback and
  selftest.

Evidence boundaries: hardware commit/register/lifecycle results are not visual
acceptance; synthetic tests are not hardware evidence; display-audio register
selftest is not HDMI playback; sink-dependent expanded display paths remain
unvalidated where the host lacks the sink or feature.

Remaining Gate F `igfx` work:

- Resolve the T24C550 1366x768 visual stripe artifact and complete manual
  visual/console acceptance for all supported modes
  (`docs/gfx/igfx-visual-handoff.md`).
- Hardware-validate expanded display breadth: simultaneous multi-head scanout,
  cursor/overlay/scaling/rotation visual output, HDR/deep-color/YCbCr, VRR,
  DP/eDP link training, MST/DSC, eDP panel/backlight and EDID negative/edge
  cases.
- Implement HDMI audio playback through `audiohd` in `illumos-gate` (Intel
  HDMI codec `0x8086280b`, pin/converter mapping, HDA DMA, ELD/jack/DIP,
  `/dev/sound` enumeration and playback), plus optional test-only consumer
  coverage on `igfx` (`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`).
- Broaden accelerator `I01` conformance/security: hostile-client and
  zone-boundary matrix, max VM/mapping limits and allocation-failure paths,
  deeper timeout/wedged and close/withdrawal race stress, hardware validation
  of user command-buffer submission, and broader instruction/relocation
  coverage beyond the current validated allowlist.
- Keep NVIDIA, VirtualBox and ARM targets explicitly BLOCKED until hardware
  and configuration are selected.

### Gate G — Existing userspace integration

Deliver the selected Mesa/GBM/compositor ports with reproducible build instructions. Run a real consumer through allocation, sharing, synchronization and presentation, exercising separate display and accelerator node use: the compositor opens the display node for modeset/presentation and the accelerator node for GPU allocation/submission, while the software-rendered path uses display only. Accelerated claims require actual GPU work and correct output; report software fallbacks and copies.

Pass device discovery, repeated presentation, consumer restart, allocation pressure and role-scoped device-loss recovery for the supported path. A bespoke tool alone cannot stabilize a general graphics ABI. Vulkan and Xorg/Xwayland remain explicit milestones if outside the first demonstrated path.

### Gate H — Hardening and operational acceptance

Partially exercised by Gate F `igfx` isolation, fault-containment, reset-stress
and display-lifecycle tests; Gate H operational acceptance is not complete.
Gate G remains blocked on pinned external userspace integration repositories.

Remaining Gate H work includes role-aware zone delegation/accounting, independent
display/accelerator suspend/resume, FMA/wedged reporting, console recovery,
mdb diagnostics (core `gdi` module and provider-private `igfx` walkers),
DTrace events, performance baselines and broader hostile-client/cross-zone
quota, teardown-under-load and bounded-storage testing.

Pass hostile-client isolation across display and accelerator roles, cross-zone
quota and accounting tests including provider withdrawal, teardown under load,
repeated reset where hardware supports it, display survival while the
accelerator is wedged or reset and vice versa, and bounded event/job storage.
Record exact residual limitations and unsupported operations. Optional hardware
features do not pass by silently skipping tests.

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

## 11. Current implementation state and remaining work

This section is the single source of truth for remaining work. Historical
implementation and validation logs are intentionally not duplicated here; use
git history and the focused documents below.

Implemented synthetic framework contracts: Gates A–E (role-specific nodes and
registries, exported FDs, BO/mapping/sharing/withdrawal, synchronization,
jobs, VM transactions, scheduler helpers, display ownership/commits/events,
split-provider topologies, leases and delegation) are runtime-tested.

Gate F `igfx` has hardware evidence for the accelerator and display scopes
listed under Gate F above, including expanded capability-gated display paths.
Gate G is blocked on pinned external userspace integration repositories.
Other Gate F targets (NVIDIA, VirtualBox, ARM) are blocked on hardware or
configuration selection. Gate H operational acceptance and Gate I ABI
stabilization remain open.

Remaining work:

1. **Gate F `igfx` visual and sink-dependent validation:** resolve the
   T24C550 1366x768 artifact; complete manual visual/console acceptance and
   hardware validation of multi-head, cursor/overlay/scaling/rotation,
   HDR/deep-color/YCbCr, VRR, DP/eDP, MST/DSC and eDP panel/backlight paths.
2. **Gate F `igfx` HDMI audio playback:** `audiohd` consumer, Intel HDMI codec
   `0x8086280b`, pin/converter mapping, HDA DMA, ELD/jack/DIP and real
   playback in `illumos-gate`; optional test-only consumer on `igfx`.
3. **Accelerator `I01` follow-on conformance:** extended hardening
   (sync/VM/queue/job limits, provider submit-failure hook, GPUVM
   boundary/allocation-failure matrix, engine-stop/interrupt/reset fault
   matrix and close/pending-job lifecycle stress) is implemented, statically
   validated and hardware runtime-validated. The follow-on pass (privileged
   delegation creation, lease/delegation handle rights, hostile-client and
   credential-boundary matrix, command/path conformance, and synthetic/hardware
   soak tests) is implemented, statically validated and hardware
   runtime-validated. The cross-zone FD transfer test (`gate_e_zone`) is
   implemented, statically validated, and runtime-validated for synthetic
   (`run-tests.sh --zones`), targeted hardware (`run-tests.sh
   --igfx-zones-only`) and full hardware (`run-tests.sh --igfx --zones`) paths.
   The GuC/HuC firmware path is implemented and hardware-validated for the
   positive load path: pinned/vendored Kaby Lake images with
   `THIRDPARTYLICENSE.i915`, CSS-header parsing, bounded `firmware_open(9F)`
   loading, Gen9 WOPCM layout/programming, GGTT/DMA staging, HuC/GuC upload,
   GuC startup/status polling, GuC CT buffer registration and HuC
   authentication through GuC under opt-in `bringup_firmware=1` (see
   `docs/gfx/igfx-firmware.md`); targeted `./run-tests.sh --igfx-firmware`
   passed (`firmware load ok guc_status=0x8002f0ec huc_status=0x6080` in both
   attach cycles).  Negative-image attach harness cases, a post-engine-reset
   GuC/HuC health check (degraded GuC logged without wedging the fixed blitter
   path; recovery by detach/re-attach) and `IGFX_BRINGUP_FIRMWARE=1` full-cycle
   health checks are implemented and hardware runtime-validated: all seven
   negative-image cases failed attach closed, two positive cycles loaded
   firmware, and the full hardware suite with firmware loaded passed 41
   accelerator resets with 59 verified post-reset health checks and zero
   degraded events.  Opt-in power management (`bringup_power=1`) is
   implemented and statically validated: read-only power-state probe, GT RC6
   control, DMC firmware parsing/loading with DC5 and display power-well
   takeover, illumos `pm-components`/`devo_power`, and
   `DDI_SUSPEND`/`DDI_RESUME` entry points
   (`docs/gfx/igfx-power-management-investigation.md`).  Hardware validation
   passed (`./run-tests.sh --igfx-power`, `rc=0`) with caveats: RC6 residency
   did not advance on this host despite matching control programming, DC5
   idle/wake was observed only in a pipe-off diagnostic, and real
   suspend/resume has not been runtime-tested (needs a separate approved
   run).  A fixed render engine (`igfx-rcs0`) path is implemented and
   hardware-validated with `gate_f_igfx_engines`; fixed video decode
   (`igfx-vcs0`) and video enhancement (`igfx-vecs0`) engine paths are
   implemented, statically validated and hardware runtime-validated (fixed
   engine execution only, no codec command streams or video UAPI).
   Concurrent multi-engine execution is implemented, statically validated and
   hardware runtime-validated (per-engine locks, shared GT lock, four-thread
   job taskq, per-engine interrupt/reset isolation; `gate-f-igfx-concurrent:
   ok active cancel timeout fault reset command`).  Standard user
   command-buffer submission
   (`GDI_JOB_VERSION 4`, `GDI_ENGINE_CAP_USER_COMMAND`,
   `GDI_ACCEL_PROVIDER_VERSION 6`, `GDI_ACCEL_JOB_DESC_VERSION 4`,
   `libgfx` `gfx_job_submit_command()`) and the `igfx` validated allowlist
   adapter are implemented and hardware runtime-validated for all four
   engines; `gate_d_command` and `gate_f_igfx_command` passed in an approved
   `./run-tests.sh --igfx` run (`rc=0`; `gate-f-igfx-command: ok bcs rcs vcs
   vecs store reject readonly unmapped`), including all existing
   display/accelerator/combined cycles and clean host teardown
   (`docs/gfx/igfx-command-submission.md`).  Remaining: deeper concurrent
   stress/withdrawal coverage, deciding whether GuC scheduling/logging or HuC
   media use the firmware, optional RPS/GuC power features, RC6/DC5 follow-up,
   suspend/resume hardware validation, video codec command streams/UAPI, and
   broader command-stream instruction/relocation coverage.
4. **Gate F other targets:** select and validate NVIDIA Turing, VirtualBox and
   ARM Rockchip/Mali hardware/configuration.
5. **Gate G:** pin external userspace integration repositories and validate a
   real consumer path.
6. **Gate H:** core provider role states and `GDI_IOC_PROVIDER_STATUS`
   are implemented, statically validated and synthetic runtime-validated;
   `igfx` provider event queue and FMA/wedged reporting are implemented,
   statically validated and hardware runtime-validated; console recovery is
   implemented, statically validated and synthetic/hardware runtime-validated
   (normal and dedicated negative modes; visual console observation remains
   manual); Phase 4 adds scalar SDT probes, core/provider kstats and bounded
   storage/denial counters (implemented, statically validated and
   synthetic/hardware runtime-validated); Phase 5 adds read-only `gdi` and
   `igfx` mdb/kmdb walkers/dcmds (implemented, statically validated and
   synthetic/hardware runtime-validated); Phase 6 adds role-aware per-zone
   BO accounting/quotas and zone-bound delegation quotas/binding (implemented,
   statically validated and synthetic/hardware runtime-validated); Phase 7
   adds the `gate_h_perf` harness and `--perf`/`--igfx-perf` modes (implemented,
   statically validated and synthetic/hardware baseline runs passed twice;
   baselines and target-specific budgets recorded in
   `docs/gfx/performance-baselines.md`); Phase 8 adds independent role
   suspend/resume (`GDI_IOC_ROLE_SUSPEND`/`RESUME`, `GDI_ROLE_STATE_RESUMING`,
   optional provider callbacks, `igfx` independent role quiescence and
   `ENOTSUP` for unsupported shared-power combinations, `gate_h_suspend` and
   `--igfx-suspend`; implemented, statically validated and synthetic/hardware
   runtime-validated via approved `./run-tests.sh`, `./run-tests.sh --igfx`
   and dedicated `./run-tests.sh --igfx-suspend` runs).  Remaining work is
   broader stress/hostile-client acceptance and the residual limitations
   recorded in `docs/gfx/gate-h-acceptance.md`.
7. **Gate I:** stabilize interfaces incrementally as evidence and consumers
   support it; publish supported matrices and recovery instructions.

Focused documents:

- `docs/gfx/decisions.md` — architecture and current contract decisions.
- `docs/gfx/targets.md` — selected target profiles and host facts.
- `docs/gfx/igfx-kabylake-feasibility.md` — `igfx` architecture, milestones
  and remaining risks.
- `docs/gfx/accelerator-hardening.md` — accelerator `I01` state/error
  contract and test coverage.
- `docs/gfx/igfx-command-submission.md` — standard user command-buffer
  UAPI/provider/libgfx contract, `igfx` allowlist policy and tests.
- `docs/gfx/igfx-power-management-investigation.md` — power-management
  current state, illumos PM model, Gen9.5 hardware options, phased plan and
  open decisions.
- `docs/gfx/igfx-visual-handoff.md` — manual visual/console artifact and
  cross-check plan.
- `docs/gfx/igfx-firmware.md` — GuC/HuC firmware provenance, implemented
  parser/WOPCM/upload/startup/authentication path, health checks and remaining
  integration work.
- `docs/gfx/igfx-hdmi-audio-investigation.md` — audio architecture decisions.
- `docs/gfx/igfx-hdmi-audio-audiohd-handoff.md` — remaining `audiohd` work.
- `docs/gfx/observability.md` — Gate H role-state, provider-event, FMA,
  DTrace, kstat and mdb observability schema.
- `docs/gfx/console-recovery.md` — `igfx` console restoration contract and
  operator recovery procedure.
- `docs/gfx/performance-baselines.md` — Gate H performance measurement
  protocol and baseline status.
- `docs/gfx/gate-h-acceptance.md` — Gate H requirement/evidence matrix.

Before merging any feature, include its contract, negative tests, ownership
transitions and teardown behavior.

## 12. Open decisions and release checklist

Resolved framework decisions are recorded in `docs/gfx/decisions.md`. The
following remain open:

| Decision | Deadline |
| --- | --- |
| Turing GTX 16-series variant/PCI IDs | Before NVIDIA hardware work |
| VirtualBox controller/release and acceleration scope | Before VirtualBox hardware work |
| ARM board/platform dependencies and exact output | Before physical ARM work |
| T24C550 1366x768 artifact disposition and visual acceptance scope | Before full `I02`/`C10` claim |
| Expanded display breadth validation scope (multi-head, DP/eDP, MST/DSC, VRR, HDR) | Before advertising those capabilities as supported |
| `audiohd` optional GDI dependency and pin/converter mapping | Before HDMI audio playback |
| Gate H zone/accounting, suspend/resume and FMA/console recovery scope | Before Gate H acceptance |
| Concrete ioctl numbering/errno/extensible stable subset | Gate I |
| GBM/libdrm packaging, symbols and coexistence | Before installing userspace libraries |

The implementation agent should resolve routine implementation choices using
evidence and record them as architecture decisions. Hardware not available to
the agent remains BLOCKED with a reproducible test plan. Do not invent results
or claim unsupported features. Working rules are in `AGENTS.md`.

Release labels must distinguish:

- **Framework prototype:** Gates B–E synthetic contracts demonstrated,
  including both combined-driver and separate-provider split topologies; UAPI
  experimental.
- **Three-provider architecture validation:** Intel, NVIDIA and VirtualBox
  declared role scopes pass Gate F plus applicable common tests; state whether
  display and accelerator roles are both validated per target.
- **Physical split-provider validation:** selected Rockchip/Mali display and
  accelerator providers pass A01–A03 and related common tests.
- **Supported userspace path:** Gate G evidence for a named consumer/API
  combination using display and/or accelerator roles as declared.
- **Stable supported release:** applicable Gate H/I checks pass, supported role
  scope and exclusions published.

A display-only validation must not be labeled accelerated or combined-device
validation.

Maintain a provenance inventory for reused code, headers, register descriptions
and firmware, including source revision and redistribution terms. Keep Linux
reference semantics separate from permission to reuse particular implementation
files. Pin all external integration revisions and document maintainership and
upgrade responsibilities.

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
