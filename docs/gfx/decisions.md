# Gfx implementation decisions

## Status

Gate A and Gate C are implemented and runtime-tested on illumos. Gate D and Gate
E objects—real synchronization, jobs, VM transactions, display ownership and
first-class scanout objects—remain future work. Physical hardware profiles are
blocked in `docs/gfx/targets.md`.

The full roadmap remains in `illumos-gfx-implementation-handoff.md`. Lifetime
rationale is in `docs/gfx/lifecycle-locking.md`.

## Architecture

- Native illumos DDI/DKI only; Linux DRM is semantic reference material.
- `gfxcore` is a misc module owning provider registries, memory domains, BOs,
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
  Prototype limits are `GFX_BO_MAX_BYTES` and `GFX_BO_CLIENT_MAX_BYTES`, plus
  each domain's `gmd_max_bytes`.
- `GFX_IOC_BO_ACCOUNTING` exposes global, creating-client and per-domain
  byte/count baselines for diagnostics and tests.
- CPU mappings use `devmap`. The mmap offset encodes the per-open handle in the
  high 32 bits and a page-aligned BO offset in the low 32 bits. 32-bit consumers
  must use `_FILE_OFFSET_BITS=64`.
- Attachments bind a BO to the provider role and target domain. Same-domain
  attachments are valid; cross-domain attachments require compatible import
  capabilities and IOMMU requirements.
- `GFX_BO_ATTACH_SYNTHETIC_SCANOUT` and `GFX_BO_ATTACH_SYNTHETIC_JOB` are Gate C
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
