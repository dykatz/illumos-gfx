# Gfx Lifecycle and Locking Rationale

This first skeleton has one registration state protected by `gfx_lock`.
Registration validates the provider version, structure size, name, and known
nonzero capability set before publishing nodes. Unregistration removes nodes
before dropping the provider pointer. A core detach is rejected while a
provider remains registered.

This is intentionally narrower than the final lifecycle model. There are no
client objects, BOs, mappings, jobs, fences, or display transactions yet, so
there are no associated references or lock classes. The per-open identity
contract, callback matrix, unregistration drain protocol, and lock graph are
Gate A blockers for those objects and must be documented before they are added.
