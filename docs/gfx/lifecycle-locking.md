# Gfx Lifecycle and Locking Rationale

The first checkpoint keeps the core registries and open-file identity under one
`gfx_lock`: the display-provider list, accelerator-provider list, memory-domain
list, open-client list, core attachment state and clone-id allocator. Provider
and open records are allocated with `KM_SLEEP` before taking the lock, and
minor-node creation/removal is performed outside the lock.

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
identity. Exported FDs and full object-level reference counting are future work.

Memory domains are independent registry entries with an owner (`core`,
`display` or `accelerator`), name and capability set. The first checkpoint does
not allocate BO storage, so domain unregistration currently has no storage
references to drain; future BO and attachment work must add those references and
must not free a domain while attachments, mappings, jobs or scanout still use it.

There are no cross-provider callbacks or LDI node opens between provider roles.
Cross-role operations will be core-mediated through BO, memory-domain, fence,
event and lease contracts. The lock graph, callback matrix and withdrawal
protocol must be extended before those objects are added.
