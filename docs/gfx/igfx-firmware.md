# igfx GuC/HuC firmware path

This document records the implemented Gate F `igfx` GuC/HuC firmware path
and the remaining hardware-validation and recovery work.

## Vendored firmware and license

The unmodified Kaby Lake GuC/HuC firmware binaries are vendored under
`usr/src/uts/common/io/igfx/firmware/` and installed under
`kernel/firmware/igfx/`, where `firmware_open("igfx", ...)` finds them:

- `kbl_guc_70.1.1.bin` — Kaby Lake GuC CSS version 70.1.1
  - 206,976 bytes
  - SHA-256 `497bb8b2b90086aa681f90c917e89d7c6299fc096b1d89369d49d24d467a1112`
- `kbl_huc_4.0.0.bin` — Kaby Lake HuC CSS version 4.0.0
  - 226,048 bytes
  - SHA-256 `8bc643aa06a173c2969ac5946e9183544521048985d53e7148b85a898e85d10f`

The images were taken unmodified from upstream `linux-firmware` (recorded
source commit `9a2a3333228a853a6e1f0fbb4ce0176335c337df`) and match the
Kaby Lake entries in the Linux v6.6 `i915` firmware selection table, used
only as a semantic reference.

They are covered by the Intel GPU firmware license in
`usr/src/uts/common/io/igfx/firmware/THIRDPARTYLICENSE.i915`, with the
description `THIRDPARTYLICENSE.i915.descrip` (`INTEL GPU FIRMWARE LICENSE`).
That license permits redistribution in binary form without modification and
requires the copyright notice/disclaimer to be reproduced, prohibits
endorsement and reverse engineering/decompilation/disassembly, and is not
CDDL. Any firmware update must preserve the unmodified binaries, provenance
and license notices.

## Implemented firmware path

`usr/src/uts/common/io/igfx/igfx_firmware.{c,h}` provides:

- Defensive parsing of the 128-byte Intel uCode CSS header: validates the
  header/key/modulus/exponent size relationship, computes uCode, RSA and
  DMA-upload sizes, rejects truncated/oversized/malformed images, and extracts
  the firmware and GuC submission versions.
- Gen9 WOPCM layout calculation for the 1 MiB WOPCM: computes the aligned
  GuC WOPCM base and size, enforces HuC/GuC reservation and Gen9 hardware
  layout constraints, and returns `E2BIG`/`EINVAL` on failure.
- Kernel loader/unloader using `firmware_open(9F)` / `firmware_read(9F)` with
  bounded image size and expected-version matching.

`igfx` exposes an opt-in property:

```text
bringup_firmware=0
```

When `bringup_firmware=1` (and attach is not in the early-boot guard window),
`igfx_attach()`:

1. Loads and validates both pinned images and computes the WOPCM layout.
2. Allocates and maps GuC log/ADS buffers plus the firmware images and HuC RSA
   signature in GGTT.
3. Programs/verifies the WOPCM base/size registers, resets the GuC domain,
   uploads HuC and GuC through the WOPCM DMA engine, writes GuC parameters and
   RSA scratch registers, and polls `GUC_STATUS` for readiness with bounded
   retries and BootROM/uKernel error decoding.
4. Sends the HuC authentication action through GuC MMIO H2G messaging and
   verifies `HUC_STATUS2.HUC_FW_VERIFIED`.
5. On failure or detach, resets the GuC domain and releases staged mappings;
   WOPCM lock state is checked on subsequent attach.

Missing, malformed, wrong-version, layout-incompatible or load-failing images
fail attach.  This path does not enable GuC scheduling; the existing fixed
blitter path is unchanged when the property is off.  The path has been
statically validated but **not yet hardware-validated**; `--igfx` does not
enable `bringup_firmware`.

The harness mode `./run-tests.sh --igfx-firmware` temporarily installs the
vendored images under `/kernel/firmware/igfx`, attaches `igfx` with only
`bringup_firmware=1`, verifies the load log, detaches/re-attaches once, and
cleans up host artifacts.  `IGFX_BRINGUP_FIRMWARE=1` enables the property in
the full/display-only `--igfx` cycles.

The synthetic test `gate_f_igfx_firmware` compiles the parser/WOPCM helpers
directly and covers valid GuC/HuC headers, submission-version extraction,
malformed/truncated/oversized inputs and WOPCM layout limits without hardware,
modules or firmware files.

## Remaining work

1. **Hardware validation:** require explicitly approved runtime testing with
   the vendored pinned firmware, verify fail-closed behavior for missing,
   truncated, wrong-version and oversized images, and record register/status
   evidence separately from playback or scheduling claims.
2. **Recovery and integration:** validate GuC reset/retry behavior across
   repeated attach/detach and accelerator reset, define recovery when GuC is
   wedged, and decide whether/when GuC scheduling or HuC media features use
   the loaded firmware.
3. **Firmware updates:** if newer Kaby Lake images are published, update the
   vendored blobs, hashes, expected names/versions and license notices
   together; do not modify the upstream binaries.
