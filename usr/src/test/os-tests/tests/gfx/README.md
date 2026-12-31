# Gfx runtime tests

These tests require illumos with the in-tree `gfx`, `gfxcore` and `vgfx`
modules loaded. Cross-compilation is not runtime evidence.

## Running

Build and run the full suite with repository-root script:

```sh
./run-tests.sh [/dev/gfx/display0 /dev/gfx/render0]
```

This builds the tree, loads modules when privileged, sets proto-area runtime
linker paths and runs all tests. If `/dev/gfx` nodes already exist, module
reloading may be skipped; ensure the loaded modules match the current build.

Individual tests can also be built and run after loading modules:

```sh
cd usr/src/test/os-tests/tests/gfx
make

./gate_a_fd /dev/gfx/display0 /dev/gfx/render0
./gate_c_bo /dev/gfx/display0 /dev/gfx/render0
./gate_c_withdraw /dev/gfx/display0 /dev/gfx/render0
./gate_c_fault /dev/gfx/display0 /dev/gfx/render0
./gate_c_baseline /dev/gfx/display0 /dev/gfx/render0
./gate_d_sync /dev/gfx/display0 /dev/gfx/render0
./gate_d_withdraw /dev/gfx/display0 /dev/gfx/render0
```

The tests are not installed by the package.

## Coverage

### Gate A exported FDs

`gate_a_fd` covers real BO export plus fence/lease descriptor export, atomic
`FD_CLOEXEC`, canonical identity across `dup`/`fork`, cross-node import and
imported-handle destruction.

### Gate C storage, mapping and sharing

`gate_c_bo` covers BO create/query/destroy, canonical identity, zero-filled
storage, bounded allocation, `devmap` mappings, inheritance/partial unmap,
export/import in both directions, aliases, incompatible attachments, FD
exhaustion, copyout rollback and exporter exit.

### Gate C withdrawal and synthetic scanout/job references

`gate_c_withdraw` covers provider withdrawal while a BO is mapped and pinned by
synthetic scanout and job references. It checks quarantined mapping access,
`ENXIO` for new operations, quarantined query/detach/destroy/unmap, provider
module reload while objects remain pinned, and mapping survival across detach
and handle close.

Synthetic flags are Gate C stand-ins; first-class scanout and job objects are
Gate D/E work.

### Gate C constraints and failure injection

`gate_c_fault` covers address, segment and IOMMU constraints plus deterministic
allocation, attachment and mapping failure rollback. The devmap layer reports
mapping constraint/failure cases to userspace as `ENXIO`.

### Gate C accounting baseline

`gate_c_baseline` uses `GFX_IOC_BO_ACCOUNTING` to verify global, per-client and
per-domain counters increment correctly, remain charged while each reference is
alive, return to baseline after all references drop, and allow a subsequent
full client-limit allocation.

### Gate D synchronization

`gate_d_sync` covers core-owned completion fences, binary sync objects and
timelines: unforgeable completion fences (`EACCES` on userspace signal, error
and reset), delayed and out-of-order completion, wait-any index reporting,
wait-all, non-blocking probes (`ETIME`), timeouts, interruption (`EINTR`),
wait-before-signal, error propagation (`EIO`), timeline monotonicity, rights
enforcement, malformed requests, canonical identity across nodes, `poll(2)` on
exported fence descriptors, and both cross-role flows
(render-completion-to-display-wait and display-release-to-accelerator-wait).
Delayed completion uses the Gate D controlled test source
(`GFX_SYNC_FLAG_TEST_DELAYED`), not hardware execution.

`gate_d_withdraw` covers provider-death fence terminalization: withdrawing the
synthetic provider errors fences bound to that role, a blocked waiter returns
`EIO`, a poll waiter sees `POLLERR`, the quarantined fence reports `ERROR`
status, new mutations on the withdrawn role fail `ENXIO`, and the provider
module reloads while the quarantined fence is still live.
