# Gfx Tests

These tests require an illumos execution environment with the in-tree `gfx`,
`gfxcore` and `vgfx` modules loaded. Cross-compilation is not runtime evidence.

The repository-level `run-tests.sh` script builds the tree, builds the Gate A and
Gate C tests, installs/loads the modules with root or `pfexec`, sets the runtime
linker paths to the proto-area libraries and runs the tests:

    ./run-tests.sh [/dev/gfx/display0 /dev/gfx/render0]

If `/dev/gfx` nodes already exist, the script skips the module-loading step.
The tests are not installed by the package.

The tests can also be built in the build environment with:

    cd usr/src/test/os-tests/tests/gfx
    make

With the modules loaded, run:

    ./gate_a_fd /dev/gfx/display0 /dev/gfx/render0
    ./gate_c_bo /dev/gfx/display0 /dev/gfx/render0
    ./gate_c_withdraw /dev/gfx/display0 /dev/gfx/render0
    ./gate_c_fault /dev/gfx/display0 /dev/gfx/render0
    ./gate_c_baseline /dev/gfx/display0 /dev/gfx/render0

## Gate A exported-FD proof

`gate_a_fd` covers:

- real BO export plus fence and lease descriptor export;
- atomic `FD_CLOEXEC` on returned descriptors;
- canonical object identity across `dup` and `fork`;
- import of the same descriptor from the other node; and
- imported BO handle destruction.

## Gate C storage, mapping and sharing proof

`gate_c_bo` covers:

- BO create/query/destroy and canonical object identity;
- zero-filled storage and bounded client allocation accounting;
- `devmap` CPU mappings, read/write access, `fork` inheritance and partial
  `munmap`;
- export/import from display to accelerator and accelerator to display;
- repeated export/import aliases and imported-handle destruction;
- rejection of non-importable descriptors and invalid handles/mappings;
- same-domain attachments, core-to-accelerator attachments and deterministic
  rejection of incompatible display/accelerator domain attachments;
- FD exhaustion during export;
- `copyout` failure rollback for BO create and export using read-only UAPI
  pages; and
- descriptor passing with exporter process exit before import and mapping.

Provider withdrawal with live synthetic scanout and job references is covered
by `gate_c_withdraw`; first-class scanout and job objects remain Gate D/E work.

## Gate C provider withdrawal

`gate_c_withdraw` covers:

- withdraw the synthetic provider while a BO is mapped and pinned by synthetic
  scanout and job references;
- access/write the quarantined mapping after withdrawal;
- rejection of new query, create, attach and export operations with `ENXIO`;
- successful BO query, synthetic-reference detach, and mapping teardown on the
  quarantined role;
- reload of the provider module while old objects are still pinned; and
- mapping access across detach and BO handle close before final unmap.

## Gate C constraints and failure injection

`gate_c_fault` covers:

- display-domain address-limit rejection with `ENOSPC`;
- one-page display mapping segment limit and rejection of larger mappings;
- IOMMU-requirement rejection independent of import capability acceptance;
- injected BO allocation failure with `ENOMEM` and accounting rollback;
- injected attachment failure with `ENOMEM` and attachment-count rollback; and
- injected mapping failure and mapping-reference rollback. The devmap layer
  exposes constraint and injected mapping failures to `mmap(2)` as `ENXIO`.

## Gate C accounting baseline

`gate_c_baseline` uses `GFX_IOC_BO_ACCOUNTING` to verify:

- global, per-client and per-domain byte and object counters increment on BO
  creation;
- mapping and attachment counts increment independently;
- destroying the creating handle leaves the charge while export, attachment or
  mapping references remain;
- each reference release removes only its own count; and
- after all references are gone, counters return to the captured baseline and
  a full `GFX_BO_CLIENT_MAX_BYTES` allocation succeeds.

## First-checkpoint contract coverage

The first checkpoint also requires coverage for:

- duplicate provider registration per role, including invalid size/version/name
  and capability validation;
- independent display and accelerator registration, display-only, render-only,
  combined-driver two-role and separate-provider configurations;
- independent opens per role, `dup`/`fork`/descriptor-passing identity sharing
  and independent-open isolation;
- wrong-node `GFX_IOC_DISPLAY_QUERY`/`GFX_IOC_ACCEL_QUERY` rejection with
  `ENOTTY`, unknown ioctl rejection, and missing/withdrawn node `ENXIO`;
- provider withdrawal while an open handle exists now removes the active role
  and quarantines the provider/domain; failed combined-driver partial detach
  still preserves the other role;
- memory-domain registration validation, duplicate rejection, ownership counts
  in `GFX_IOC_QUERY`, and unregister cleanup; and
- query results for `displayN` and `renderN`: provider name, role/node type,
  role instance, role capabilities and memory-domain count.

The query contract is at UAPI revision 4. A display query reports
`GFX_NODE_DISPLAY` and `GFX_CAP_DISPLAY`; a render query reports
`GFX_NODE_RENDER` and `GFX_CAP_RENDER`. The memory-domain count includes
role-owned and core-owned domains. A missing or withdrawn node rejects open and
query with `ENXIO`.
