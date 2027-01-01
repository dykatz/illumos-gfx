# igfx GuC/HuC firmware path

This document records the first implementation phase of the Gate F `igfx`
GuC/HuC firmware path and the remaining work before any firmware upload or
GuC/HuC execution can be claimed.

## Scope and provenance

No GPU firmware is vendored, packaged, or redistributed by this repository.
The driver expects operator-supplied firmware files under the illumos
`firmware/igfx` module-path directory, loaded through `firmware_open(9F)`:

- `kbl_guc_70.1.1.bin` — Kaby Lake GuC CSS version 70.1.1
- `kbl_huc_4.0.0.bin` — Kaby Lake HuC CSS version 4.0.0

These names and versions match the Kaby Lake entries in the Linux v6.6
`i915` firmware selection table, used only as a semantic reference.  The
operator must record the firmware source revision and confirm redistribution
terms before any packaging or installation claim; this repository does not
grant or assume redistribution rights for the binaries.

## Implemented first phase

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
`igfx_attach()` loads and validates both pinned images, computes the WOPCM
layout, stores the blobs in driver state, and logs the selected versions,
upload/RSA sizes and WOPCM range.  Missing, malformed, wrong-version or
layout-incompatible images fail attach.  Blobs are released on detach/failure.
This phase performs **no** hardware writes, no DMA upload, and no GPU register
programming; the existing fixed-blitter accelerator path is unchanged when
the property is off.

The synthetic test `gate_f_igfx_firmware` compiles the parser/WOPCM helpers
directly and covers valid GuC/HuC headers, submission-version extraction,
malformed/truncated/oversized inputs and WOPCM layout limits without hardware,
modules or firmware files.

## Remaining work

1. **Hardware staging and upload:** allocate/map firmware pages in the GGTT,
   program WOPCM base/size and GuC/HuC DMA registers, copy the CSS header plus
   uCode into WOPCM, and transfer the RSA signature appropriately for the
   selected image.  Keep all register writes behind an explicit property and
   fail closed on any missing/invalid image.
2. **GuC startup and status handling:** program the required GuC shim/clock
   state and parameter block, poll `GUC_STATUS`, decode BootROM/uKernel
   failure states, and implement bounded reset/retry/recovery without
   disturbing display scanout or the existing blitter submission path.
3. **HuC authentication:** load HuC before GuC, authenticate it through the
   GuC action path, verify the HuC status register, and define behavior when
   GuC/HuC is absent, fails to load, or is reset.
4. **Hardware validation:** require explicitly approved runtime testing with
   operator-supplied pinned firmware, verify fail-closed behavior for missing,
   truncated, wrong-version and oversized images, and record register/status
   evidence separately from playback or scheduling claims.
5. **Provenance/packaging decision:** decide whether any firmware may be
   redistributed or installed by a package after legal/redistribution review;
   until then keep it operator-supplied and unpinned by this repository.
