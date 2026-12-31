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

Unregistration marks the provider withdrawn, refuses new opens, removes the
minor node and drops the record. It returns `EBUSY` while any open file
description still references the provider. This keeps provider descriptors and
any owning module pinned until open handles drain. A failed combined-driver
detach must restore any role already removed so the remaining role stays intact.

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
vnode reference count reaches zero. `falloc`, `setf` and `unfalloc` are used
according to their standard descriptor-installation contract. `dup(2)`,
`fork(2)` and descriptor passing share the same underlying vnode/object
reference, while a fresh import creates a new client reference to the same
object. Export must atomically return a close-on-exec FD and roll back cleanly
if FD allocation or `copyout` fails. Exported FDs pin their object, memory
domain and owning provider role until the final reference drops. Accounting
charges stay active across BOs, mappings, attachments, scanout and jobs until
that final release. Core object references for those non-FD users are tracked
separately from the FD/vnode reference. The illumos-level mechanism is now
prototyped with opaque BO/fence/lease export and import, close-on-exec
descriptors, canonical identity across `dup` and `fork`, and provider pin
release through the exported-FD lifecycle. Runtime proof on a loadable illumos
environment is still required before Gate C object implementations are added.

Memory domains are independent registry entries with an owner (`core`,
`display` or `accelerator`), name and capability set. The first checkpoint does
not allocate BO storage, so domain unregistration currently has no storage
references to drain; future BO, fence and lease work must add those references
and must not free a domain while attachments, mappings, jobs or scanout still
use it.

There are no cross-provider callbacks or LDI node opens between provider roles.
Cross-role operations will be core-mediated through BO, memory-domain, fence,
event and lease contracts. The lock graph, callback matrix and withdrawal
protocol must be extended before those objects are added.
