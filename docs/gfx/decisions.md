# Gfx Decisions

Status: experimental, Gate A/B work in progress.

## Initial decisions

- The common core and providers use native illumos DDI/DKI interfaces. Linux
  DRM is a semantic reference only.
- `gfx` owns provider registration and node dispatch. `vgfx` is a deterministic
  synthetic provider; it is not a virtio-gpu implementation.
- The first exposed UAPI is `GFX_IOC_QUERY`. Its fixed-width response reports
  the experimental UAPI revision, provider name, device-wide capabilities, and
  the type and capabilities of the opened node. Unknown commands return
  `ENOTTY`. The response changed from revision 1 to revision 2 with this
  prototype-only extension; no stable compatibility is claimed.
- The current prototype accepts one provider and publishes only capabilities
  declared by that provider. A `card` node exposes only display capability and
  a `render` node exposes only render capability; the query still reports the
  complete device capability set. `vgfx` declares both capabilities.
- Buffer objects, sharing, synchronization, submission, VM, KMS, leases, and
  events are not implemented or advertised.

## Open decisions

- The per-open client identity and exported-FD mechanism must be proven on an
  illumos system before handles or exported objects are added.
- Minor naming and devfsadm rules for `/dev/gfx/cardN` and `/dev/gfx/renderN`
  require an illumos integration test before this node implementation is
  considered complete.
- Exact Intel, NVIDIA, and VirtualBox target profiles remain blocked pending
  access to the target hardware and an illumos execution environment.
