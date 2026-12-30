# Gfx Decisions

Status: experimental, Gate A/B work in progress.

## Initial decisions

- The common core and providers use native illumos DDI/DKI interfaces. Linux
  DRM is a semantic reference only.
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
- Buffer objects, sharing, synchronization, submission, VM, KMS, leases and
  events are not implemented or advertised.

## Open decisions

- The exported-FD mechanism and full object lifetime model must be proven on an
  illumos system before BOs or exported objects are added.
- Minor naming and devfsadm rules for `/dev/gfx/displayN` and `/dev/gfx/renderN`
  require an illumos integration test before this node implementation is
  considered complete.
- Exact Intel, NVIDIA and VirtualBox target profiles remain blocked pending
  access to the target hardware and an illumos execution environment.
