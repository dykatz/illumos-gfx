# Gfx Decisions

Status: experimental, Gate A/B work in progress.

## Initial decisions

- The common core and providers use native illumos DDI/DKI interfaces. Linux
  DRM is a semantic reference only.
- The shared core is the `gfxcore` misc module. It exports the provider and
  memory-domain registration interfaces plus the driver-interface entry points
  through a linker mapfile. The `gfx` driver module owns the `/dev/gfx` device
  nodes and calls into `gfxcore`.
- Display control and command submission are first-class, independently
  registered provider roles. `gfx` owns the display-controller and accelerator
  provider registries, role-specific node dispatch, memory-domain registry and
  per-open state.
- A combined driver registers a display provider and an accelerator provider
  against one private device context. The core treats the two role instances as
  independent providers with independent lifecycles and withdrawal semantics.
- `gfx` never uses LDI node-to-node calls as an internal provider transport.
  Cross-role operations will use core-owned objects and contracts.
- Storage ownership is represented by registered memory domains. The first
  checkpoint registers core-, display- and accelerator-owned domains with
  validation and ownership metadata; BO allocation and attachments are not
  implemented yet.
- `vgfx` is a deterministic synthetic combined driver that registers display
  and accelerator roles and one memory domain per role by default. Its `roles`
  property can select display-only (`1`), accelerator-only (`2`) or combined
  (`3`) configurations.
- The exposed UAPI revision is 3. `/dev/gfx/displayN` exposes display-controller
  functionality and `/dev/gfx/renderN` exposes accelerator/submission
  functionality. Only meaningful nodes are published.
- `GFX_IOC_QUERY` is common to both node roles. `GFX_IOC_DISPLAY_QUERY` is valid
  only on a display node and `GFX_IOC_ACCEL_QUERY` only on a render node;
  wrong-node requests return `ENOTTY`. Unknown commands return `ENOTTY`.
  Missing or withdrawn nodes fail open with `ENXIO`.
- The query response reports the provider name, role capability set, node type,
  role instance, memory-domain count for the node's role, and experimental UAPI
  revision. The UAPI response changed from revision 2 to revision 3 with this
  prototype-only role split; no stable compatibility is claimed.
- Per-open identity is encoded as a clone identifier in the upper minor bits of
  `dev_t`. Independent opens receive distinct identities; `dup`, `fork` and
  descriptor passing share the original identity. Provider unregistration fails
  with `EBUSY` while open handles exist, so module resources remain pinned.
- Provider names must be unique within a role; the same name may be used by the
  display and accelerator roles of a combined driver. Provider role instances
  and minor nodes are assigned independently per role.
- Memory-domain names are unique across all owners. Registration validates
  structure size, version, owner, name and capability bits.
- BO storage, mappings, synchronization, submission, VM, KMS, lease semantics
  and events are not implemented or advertised. Gate A provides only opaque
  exported-FD handles for BO, fence and lease object types.

## Exported object FD decisions

- Exportable object types are buffer objects, fences and leases. Each has a
  distinct core-validated object type; BOs support ownership, mapping and
  attachment semantics, fence FDs support synchronization/query semantics, and
  lease FDs carry ownership rights without exposing BO storage directly.
- An exported FD is a private gfx core file description representing a
  core-owned object plus a set of rights. It is not a raw object ID, not a
  separate `devfs` node per object, and not an LDI connection.
- Exported FDs follow the native vnode/file lifetime contract. `vop_close`
  handles per-close state only and does not destroy the exported object. Final
  FD teardown drops the FD's object reference from `vop_inactive` when the
  vnode reference count reaches zero. Descriptor installation follows the
  standard `falloc`/`setf`/`unfalloc` contract. Core object references for
  mappings, attachments, scanout, jobs and leases remain separate from the
  FD/vnode reference.
- BO identity is canonical: repeated export/import references the same core BO
  identity and accounting charge, not a new alias or copy.
- `dup(2)`, `fork(2)` and descriptor passing share the same underlying object
  reference. A fresh import creates a new client reference to that object.
- Export atomically returns a close-on-exec FD. Reservation, installation,
  publication and rollback must survive FD-allocation and `copyout` failure
  without leaking object references or accounting charges.
- Exported FDs carry rights. Import validates object type, rights and ownership
  before granting any operation. Cross-credential and cross-zone imports require
  explicit permission.
- Allocation is charged at BO creation and remains charged until the final
  reference drops, including exported FDs, mappings, attachments, scanout and
  jobs.
- Exported FDs pin the object, its memory domain and owning provider role until
  final release. Provider withdrawal or domain removal must not free storage
  that is still pinned or quarantined. Operations on invalidated objects use
  pinned errors such as `ENODEV`, `ENXIO` or `EIO`, not a generic failure.
- Exported-object sharing must not use raw kernel pointers, PID-based identity
  or LDI-based internal provider transport.
- A Gate A prototype now implements opaque BO/fence/lease export and import,
  close-on-exec, canonical identity across `dup` and `fork`, and provider pin
  release through the exported FD lifecycle. Runtime verification remains
  blocked until the modules can be loaded and exercised on an illumos test
  environment; the mechanism must pass that proof before Gate C BO handle
  tables or real exported objects are implemented.

## Open decisions

- The exported-FD mechanism design decisions are recorded above, and the Gate A
  prototype code is in place. The prototype still requires an illumos runtime
  proof before BOs, fences, leases or exported objects are implemented.
- Minor naming and devfsadm rules for `/dev/gfx/displayN` and `/dev/gfx/renderN`
  require an illumos integration test before this node implementation is
  considered complete.
- Exact Intel, NVIDIA and VirtualBox target profiles remain blocked pending
  access to the target hardware and an illumos execution environment.
