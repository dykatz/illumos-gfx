# Gfx lifecycle and locking rationale

This document explains the implementation lifetime model behind
`docs/gfx/decisions.md`. The long-term roadmap is in
`illumos-gfx-implementation-handoff.md`.

## Locking and registry model

All core registries and identity state are protected by a single `gfx_lock` in
`gfxcore`:

- display and accelerator provider lists;
- memory-domain list;
- per-open client list;
- BO/export/attachment state;
- clone-id and object ID allocators.

The `gfx` driver shim forwards device-node operations to core entry points.
Records are allocated with `KM_SLEEP` before taking `gfx_lock`, and minor-node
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
