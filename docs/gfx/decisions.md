# Gfx Decisions

Status: experimental, Gate A/B work in progress.

## Initial decisions

- The common core and providers use native illumos DDI/DKI interfaces. Linux
  DRM is a semantic reference only.
- `gfx` owns provider registration and node dispatch. `vgfx` is a deterministic
  synthetic provider; it is not a virtio-gpu implementation.
- The first exposed UAPI is `GFX_IOC_QUERY`. Its fixed-width response reports
  UAPI revision and provider capabilities. Unknown commands return `ENOTTY`.
- The current prototype accepts one provider and publishes only capabilities
  declared by that provider. `vgfx` declares render and display capabilities.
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
