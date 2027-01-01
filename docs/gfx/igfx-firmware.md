# igfx GuC/HuC/DMC firmware path

This document records the implemented Gate F `igfx` GuC/HuC/DMC firmware
path and the remaining hardware-validation and recovery work.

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
- `kbl_dmc_ver1_04.bin` — Kaby Lake display DMC API/ABI version 1.4
  - 8,840 bytes
  - SHA-256 `2cde41c3e5ad181423bcc3e98ff9c49f743c88f18646af4d0b3c3a9664b831a1`

The GuC/HuC images were taken unmodified from upstream `linux-firmware`
(recorded source commit `9a2a3333228a853a6e1f0fbb4ce0176335c337df`) and
match the Kaby Lake entries in the Linux v6.6 `i915` firmware selection
table, used only as a semantic reference.  The DMC image matches the
upstream `linux-firmware` `WHENCE` entry for `i915/kbl_dmc_ver1_04.bin`
(DMC API/ABI ver 1 release 04 for Kabylake, covered by `LICENSE.i915`).

They are covered by the Intel GPU firmware license in
`usr/src/uts/common/io/igfx/firmware/THIRDPARTYLICENSE.i915`, with the
description `THIRDPARTYLICENSE.i915.descrip` (`INTEL GPU FIRMWARE LICENSE`).
That license permits redistribution in binary form without modification and
requires the copyright notice/disclaimer to be reproduced, prohibits
endorsement and reverse engineering/decompilation/disassembly, and is not
CDDL. Any firmware update must preserve the unmodified binaries, provenance
and license notices.

The DMC image is used only by the opt-in `bringup_power=1` display power
path (`docs/gfx/igfx-power-management-investigation.md`).  Hardware validation
of DMC load/program passed in the `--igfx-power` run (`igfx: DMC load ok
version=1.4 mmio=3`); DMC failure/negative attach paths are covered only
synthetically, and display DC5 idle with an active console remains to be
validated.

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
- Kaby Lake DMC firmware parsing (CSS header, package header and fw_info
  wildcard matching, DMC header v1 with signature/length/payload/MMIO-pair
  validation and version 1.4 matching) and loading under the opt-in
  `bringup_power=1` path.  DMC failures disable display DC states fail-safe
  rather than failing attach.

`igfx` exposes an opt-in property:

```text
bringup_firmware=0
```

When `bringup_firmware=1` (and attach is not in the early-boot guard window),
`igfx_attach()`:

1. Loads and validates both pinned images and computes the WOPCM layout.
2. Allocates and maps GuC log/ADS buffers plus the firmware images and HuC RSA
   signature in GGTT.  The ADS blob includes the full GuC private-data area
   declared by the GuC CSS header (`PAGE_ALIGN(private_data_size)`), 4K-aligned
   after the control region, because the GuC writes its private data with no
   size handshake.
3. Programs/verifies the WOPCM base/size registers, resets the GuC domain,
   uploads HuC and GuC through the WOPCM DMA engine, writes GuC parameters and
   RSA scratch registers, and polls `GUC_STATUS` for readiness with bounded
   retries and BootROM/uKernel error decoding.
4. Registers the H2G/G2H CT buffers with the GuC (`HOST2GUC_SELF_CFG` KLVs
   plus `HOST2GUC_CONTROL_CTB` enable), then sends the HuC authentication
   action over the CT and polls `HUC_STATUS2.HUC_FW_VERIFIED`, retrying the
   authentication request a bounded number of times (the first attempt after
   WOPCM programming can time out without a response).
5. On failure or detach, resets the GuC domain and releases staged mappings;
   WOPCM lock state is checked on subsequent attach.
6. After every successful accelerator blitter engine reset, verifies GuC
   `GUC_STATUS` ready and HuC `HUC_FW_VERIFIED` health (`igfx: firmware health
   ok`); a degraded GuC/HuC is logged once as a warning but does not wedge the
   accelerator role because the fixed kernel-built blitter path does not use
   the GuC.  Firmware recovery is by detach/re-attach, which resets the GuC
   domain and reloads/authenticates the images.

Missing, malformed, wrong-version, layout-incompatible or load-failing images
fail attach.  This path does not enable GuC scheduling; the existing fixed
blitter path is unchanged when the property is off.  The firmware staging uses
the untracked GGTT region above the dense firmware-mapped prefix (see the
dynamic GGTT allocator), which is capped at the first 1 GiB of the GGTT where
the PTE table is decodable on this platform.

The harness mode `./run-tests.sh --igfx-firmware` temporarily installs the
vendored images under `/kernel/firmware/igfx` and runs negative-image attach
cases before two positive attach/detach cycles:

- missing GuC or HuC image (`ENOENT`)
- truncated header and truncated payload (`ENODATA`, `ENOEXEC`)
- wrong CSS version (`ENOEXEC`)
- oversized image (`E2BIG`)
- malformed CSS header (`ENOEXEC`)

Each negative case verifies that attach fails closed with the expected load
failure log, does not log a successful load, and leaves no driver bound to the
device, then cleans up.  The positive cycles verify the load log and that the
device is bound.  `IGFX_BRINGUP_FIRMWARE=1` enables the property in the
full/display-only `--igfx` cycles and adds end-of-cycle checks that firmware
loaded, no firmware failures were logged, and accelerator engine resets kept
GuC/HuC health verified.

The synthetic test `gate_f_igfx_firmware` compiles the parser/WOPCM helpers
directly and covers valid GuC/HuC headers, submission-version extraction,
malformed/truncated/oversized inputs and WOPCM layout limits without hardware,
modules or firmware files.

## Hardware validation status

Hardware runtime validation of the positive load path passed on the Kaby Lake
target (`8086:5912`, HD Graphics 630) using `./run-tests.sh --igfx-firmware`
(two attach/detach cycles per run, both `igfx firmware cycle N ok`, rc=0):

- Parse/layout log: `guc=kbl_guc_70.1.1.bin version=70.1.1 upload=0x32780
  rsa=0x100 huc=kbl_huc_4.0.0.bin version=4.0.0 upload=0x37200
  wopcm_base=0x3c000 wopcm_size=0xc4000`.
- Success log in every cycle: `igfx: firmware load ok
  guc_status=0x8002f0ec huc_status=0x6080` — GuC BootROM jump passed, uKernel
  ready, auth good; HuC `HUC_FW_VERIFIED` set.
- WOPCM lock state is checked on the second attach; repeated attach/detach
  succeeds.  Staged GGTT mappings and firmware files are released on detach and
  the harness removes all host artifacts.
- The full `./run-tests.sh --igfx` regression was re-run after the GGTT
  allocator change (dense-prefix detection and 1 GiB cap) and passed with zero
  display-restore failures.

Observed during bring-up: the first HuC authentication request after WOPCM
programming timed out without a GuC response (`HUC_STATUS2=0x6000`); the
bounded resend in `igfx_huc_auth()` covers that case, and later runs
authenticated on the first attempt.  The GGTT staging path originally failed
because the firmware leaves scattered/unreliable PTE values above the dense
stolen-memory map (the console framebuffer surface is inside that map); the
allocator now reserves only the dense firmware prefix and caps the managed
GGTT at 1 GiB, where the PTE table is decodable on this platform.

Evidence boundary: this is register/status and attach-lifecycle evidence for
firmware load, GuC startup and HuC authentication only.  GuC submission,
GuC logging and HuC media use remain disabled and unvalidated, and no playback
or scheduling claim is made.

### Negative-image and accelerator-reset validation

Hardware runtime validation of the negative-image attach cases and the
post-reset GuC/HuC health checks passed on the same Kaby Lake target:

- `./run-tests.sh --igfx-firmware` (`rc=0`) ran all seven negative-image
  attach cases (`missing-guc`, `missing-huc`, `truncated-header`,
  `truncated-payload`, `wrong-version`, `oversized`, `malformed-header`).
  Each failed closed with the expected load error (`rc=2` ENOENT, `rc=61`
  ENODATA, `rc=8` ENOEXEC, `rc=7` E2BIG), logged no successful load, and left
  no driver bound to the device, followed by two positive attach/detach
  cycles (`firmware load ok guc_status=0x8002f0ec huc_status=0x6080`, device
  bound).
- `IGFX_BRINGUP_FIRMWARE=1 ./run-tests.sh --igfx` (`rc=0`) ran the full
  synthetic and hardware suite with `bringup_firmware=1` in both full cycles
  and the display-only cycle.  All three attaches loaded firmware
  (`guc_status=0x8002f0ec huc_status=0x6080`).  Across 41 accelerator resets
  (including 16 injected engine faults, injected engine-stop failure, lost
  interrupt and injected reset failure), all 59 post-engine-reset health
  checks reported `igfx: firmware health ok guc_status=0x8002f076
  huc_status=0x6080` with zero degraded/recovered events; display restore
  stayed at 59 ok / 0 failures/mismatches and three audio selftests passed.
- Plain `./run-tests.sh --igfx` with firmware off also passed (`rc=0`) after
  the health-check change.

## Remaining work

1. **Firmware integration:** decide whether/when GuC scheduling, GuC logging or
   HuC media features use the loaded firmware; currently they remain disabled.
   Negative-image attach failure, repeated attach/detach (WOPCM lock) and
   post-reset GuC/HuC health across accelerator resets and injected faults are
   hardware-validated.
2. **Firmware updates:** if newer Kaby Lake images are published, update the
   vendored blobs, hashes, expected names/versions and license notices
   together; do not modify the upstream binaries.
