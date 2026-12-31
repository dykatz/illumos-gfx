# Gfx Decisions

Status: experimental; Gate C storage, quarantine, constraints, fault injection,
accounting baselines and synthetic scanout/job withdrawal coverage code is
implemented; runtime proof for the new synthetic reference path is still
required on illumos.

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
- Storage ownership is represented by registered memory domains. Domains have
  role ownership, capability bits, an import-compatibility mask, allocation
  alignment and a byte limit. Core-, display- and accelerator-owned domains are
  registered by `vgfx`; BO allocation, CPU mapping and attachments are
  implemented in `gfxcore`.
- `vgfx` is a deterministic synthetic combined driver that registers display
  and accelerator roles plus core-, display- and accelerator-owned memory
  domains by default. Its `roles` property can select display-only (`1`),
  accelerator-only (`2`) or combined (`3`) configurations.
- The exposed UAPI revision is 4. `/dev/gfx/displayN` exposes display-controller
  functionality and `/dev/gfx/renderN` exposes accelerator/submission
  functionality. Only meaningful nodes are published.
- `GFX_IOC_QUERY` is common to both node roles. `GFX_IOC_DISPLAY_QUERY` is valid
  only on a display node and `GFX_IOC_ACCEL_QUERY` only on a render node;
  wrong-node requests return `ENOTTY`. Unknown commands return `ENOTTY`.
  Missing or withdrawn nodes fail open with `ENXIO`.
- The query response reports the provider name, role capability set, node type,
  role instance, memory-domain count for the node's role plus core-owned
  domains, and experimental UAPI revision. UAPI revision 4 adds BO storage,
  mapping and attachment operations; no stable compatibility is claimed.
- Per-open identity is encoded as a clone identifier in the upper minor bits of
  `dev_t`. Independent opens receive distinct identities; `dup`, `fork` and
  descriptor passing share the original identity. Provider withdrawal removes
  the active role and node immediately while quarantined storage remains pinned
  by explicit references.
- Provider names must be unique within a role; the same name may be used by the
  display and accelerator roles of a combined driver. Provider role instances
  and minor nodes are assigned independently per role.
- Memory-domain names are unique across all owners. Registration validates
  structure size, version, owner, name, capability and import masks, alignment
  and byte limits. Unregistration withdraws the domain from active lookup and
  quarantines it while BOs or attachments pin the domain.
- Synchronization, submission, VM, KMS, lease semantics and events are not
  implemented or advertised. Gate C implements BO storage, CPU mappings,
  export/import and per-provider attachments; fence and lease FDs remain
  descriptor-only prototype objects.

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
  `falloc` creates the file reference with `f_tlock` held, `setf` transfers it
  to the descriptor table and the caller then releases `f_tlock`, and
  descriptor rollback uses `closeandsetf(fd, NULL)`. Calling `unfalloc` after
  `setf` would free the live file while the descriptor table still references
  it. Core object references for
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
- Gate C now wires BO export/import to real core BOs. BO export requires a
  per-open handle with `GFX_EXPORT_RIGHT_EXPORT`; import validates the exported
  rights and creates a new per-open handle to the same canonical BO. Fence and
  lease export/import remain descriptor-only prototype operations. Runtime
  verification remains required on an illumos test environment.

## Gate C BO and mapping decisions

- BO handles are per-open file description objects. Independent opens have
  independent handle namespaces; `dup` and `fork` share the open file
  description and therefore its handles. Closing an open destroys its handles
  and attachments but not necessarily the underlying BO.
- BO storage is allocated with `ddi_umem_alloc`, zero-filled, and released only
  after handle, exported-FD, mapping and attachment references all drop. The
  allocation charge remains against the creating open's client accounting
  context, the global pool and the memory domain until final release.
- Prototype accounting is bounded by `GFX_BO_MAX_BYTES` globally and
  `GFX_BO_CLIENT_MAX_BYTES` per creating open, in addition to each domain's
  `gmd_max_bytes`. These are prototype limits, not final resource policy.
  `GFX_IOC_BO_ACCOUNTING` exposes global, creating-client and selected-domain
  byte/count baselines so tests and diagnostics can verify that every handle,
  export, attachment and mapping reference is accounted for and released.
- CPU mappings use the native `devmap` framework on the display/render node.
  The `mmap` offset encodes the per-open handle in the high 32 bits and a
  page-aligned BO offset in the low 32 bits. Thirty-two-bit consumers must use
  the large-file interface so `off_t` is 64 bits. Mapping requires
  `GFX_EXPORT_RIGHT_MAP` and a CPU-mappable domain; write access additionally
  requires `GFX_EXPORT_RIGHT_WRITE`.
- `devmap_dup` holds a new BO reference for inherited mappings. Partial unmap
  creates new mapping references for surviving regions before releasing the
  old mapping reference. Mapping references are independent of FD/vnode
  references.
- Attachments bind a BO to the current provider role and a target memory
  domain. Same-domain attachments are always valid; cross-domain attachments
  require the target domain's import mask to accept a source capability.
  Incompatible attachments fail with `ENOTSUP`. Attachments pin the BO, target
  provider and target domain until detach or open teardown.
- Gate C uses role-checked synthetic scanout and job attachment flags as
  stand-ins for the later first-class objects. They pin the same BO, domain and
  provider-role state and are not the final scanout/job ABI.
- Invalid BO handles return `EBADF`; unknown domains and attachment IDs return
  `ENOENT`; rights failures return `EACCES`; allocation-limit failures return
  `ENOSPC`; malformed UAPI returns `EINVAL`; copy faults return `EFAULT` with
  rollback.

## Open decisions

- Gate A, Gate C storage/mapping/sharing, provider withdrawal/quarantine,
  synthetic constraints, fault injection, accounting-baseline and synthetic
  scanout/job reference code are implemented. The new synthetic reference path
  needs runtime proof on illumos. Real scanout/job objects remain Gate D/E
  work.
- Minor naming and devfsadm rules for `/dev/gfx/displayN` and `/dev/gfx/renderN`
  require an illumos integration test before this node implementation is
  considered complete.
- Exact Intel, NVIDIA and VirtualBox target profiles remain blocked pending
  access to the target hardware and an illumos execution environment.
