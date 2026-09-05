# Gfx Lifecycle and Locking Rationale

This first skeleton has one registration state protected by `gfx_lock`.
Registration validates the provider version, structure size, name, and known
nonzero capability set before publishing nodes. Unregistration removes nodes
before dropping the provider pointer. A core detach is rejected while a
provider remains registered.

The current minor mapping is deliberately local to the singleton prototype:
minor 0 is a `card` node and minor 1 is a `render` node. Opens and queries
validate that the requested minor was actually published for the registered
provider. The query response identifies both the device-wide capability set and
the narrower capability set of the opened node. This mapping is not a device
relationship mechanism and will be replaced by a registry before multiple
providers are supported.

This is intentionally narrower than the final lifecycle model. There are no
client objects, BOs, mappings, jobs, fences, or display transactions yet, so
there are no associated references or lock classes. The per-open identity
contract, callback matrix, unregistration drain protocol, and lock graph are
Gate A blockers for those objects and must be documented before they are added.
