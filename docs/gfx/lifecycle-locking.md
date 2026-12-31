# Gfx Lifecycle and Locking Rationale

The first checkpoint keeps the core registries and open-file identity under one
`gfx_lock` in the `gfxcore` misc module: the display-provider list,
accelerator-provider list, memory-domain list, open-client list, core attachment
state and clone-id allocator. The `gfx` driver module forwards device-node
operations to the exported core entry points. Provider and open records are
allocated with `KM_SLEEP` before taking the lock, and minor-node
creation/removal is performed outside the lock.

Provider registration validates the role-specific structure size, version, name
and capability bits before taking the lock. It rejects duplicate descriptor
pointers or names within the same role, reserves the lowest free role instance,
publishes the role-specific minor node (`displayN` or `renderN`), and only then
marks the provider published. A combined driver registers two independent role
records and must keep its own shared private context alive until both role
unregistrations succeed.

Unregistration marks the provider withdrawn, removes the minor node and drops
the active registry reference. It does not wait for existing references to
drain: each open, export, BO and attachment holds an explicit provider
reference, and the last one frees the record. This lets a provider module
withdraw while storage is still pinned without leaking or freeing it early.

Each `open(9E)` allocates a per-open record and a unique clone identifier. The
identifier is encoded in the upper minor bits of `*devp`; `dup(2)`, `fork(2)`
and descriptor passing share the same file description and therefore the same
identity, while independent opens are isolated. `close(9E)` releases the open
record and drops the provider's open count. PID is never used as client
identity.

Exported BO, fence and lease FDs are private gfx core file descriptions
representing canonical core-owned objects plus validated rights. They follow the
native vnode/file lifetime contract: `vop_close` does not destroy the object,
and `vop_inactive` drops the FD's object reference and frees the vnode when the
vnode reference count reaches zero. `falloc` returns the file with `f_tlock`
held; `setf` transfers it into the descriptor table and the caller releases
`f_tlock`. Rollback closes and clears that descriptor with
`closeandsetf(fd, NULL)`; `unfalloc` must not be called after `setf`. `dup(2)`,
`fork(2)` and descriptor passing share the same underlying vnode/object
reference, while a fresh import creates a new client reference to the same
object. Export must atomically return a close-on-exec FD and roll back cleanly
if FD allocation or `copyout` fails. Exported FDs pin their object, memory
domain and owning provider role until the final reference drops. Accounting
charges stay active across BOs, mappings, attachments, scanout and jobs until
that final release. Core object references for those non-FD users are tracked
separately from the FD/vnode reference. Gate C wires BO export/import to real
core BOs; fence and lease exports remain descriptor-only prototype objects.
Storage/mapping/export/import runtime tests pass; a dedicated provider-
withdrawal runtime test covers the quarantine path.

BO handles are per-open objects. Each handle, exported FD, devmap mapping and
provider attachment holds an explicit core BO reference. The BO also holds a
reference to its creating open's accounting context, so the byte charge remains
active after that open closes and until the final BO reference drops. Closing
an open removes its handle and attachment lists, drops those references and
marks the open closed; the accounting context itself is freed only when all
BOs created by it have been released.

BO CPU mappings use the `devmap` entry point on the display/render node. The
mapping offset contains the per-open handle and a page-aligned BO offset, so
mapping authority is checked against the caller's handle rights. The devmap
entry holds a temporary BO reference across `devmap_umem_setup`; the map
callback takes the mapping's own reference. `devmap_dup` takes another reference
for inherited mappings, and partial unmap creates references for surviving
regions before dropping the old mapping reference. This keeps BO storage alive
across `fork`, `munmap` splits and exporter/handle close.

Attachments are per-open core objects that reference the BO, current provider
and target memory domain. Same-domain attachments are accepted; cross-domain
attachments check the target domain's import mask against the source domain
capabilities. Provider withdrawal and domain unregistration remove active
registry entries immediately, but BOs and attachments keep the copied provider
and domain metadata pinned until final release. Gate C synthetic scanout and
job flags use the same reference path, with display/accelerator role checks,
until first-class scanout and job objects exist. No provider-private pointers or
LDI calls are used for these cross-role objects.

Memory domains are independent registry entries with an owner (`core`,
`display` or `accelerator`), name, capability set, import-compatibility mask,
alignment, byte limit, address limit, mapping segment limit and IOMMU
capability/requirement masks. BO creation charges the global pool, creating
client and domain before allocation; the charge is released only at final BO
free. Allocation, attachment and mapping paths honor synthetic failure flags
so rollback can be tested deterministically. Domain unregistration withdraws
the domain from active lookup immediately and frees the entry when the last BO
or attachment reference drops. The synthetic `vgfx` driver registers a core
system-memory domain plus role-owned display and accelerator domains with
deliberately asymmetric import, IOMMU, address and segment constraints and
extra failing domains for fault-injection tests.

There are no cross-provider callbacks or LDI node opens between provider roles.
Cross-role operations will be core-mediated through BO, memory-domain, fence,
event and lease contracts. The lock graph, callback matrix and withdrawal
protocol must be extended before those objects are added.
