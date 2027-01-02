# Gfx Target Profiles

Status: **PARTIAL** — the Intel `igfx` target is selected and has hardware
validation for the accelerator and display scopes described below. Visual
acceptance of the alternate 1366x768 mode and sink-dependent expanded display
paths remain open. NVIDIA, VirtualBox and ARM targets remain BLOCKED on
unavailable hardware/configuration selection.

| Provider | Selection | Status |
| --- | --- | --- |
| `igfx` | Intel HD Graphics 630, Kaby Lake / Gen9.5, PCI `8086:5912` (subsystem `1028:07a2`, revision `04`) on the host below | TARGET SELECTED. Accelerator role: fixed kernel-built blitter (`igfx-bcs0`) jobs, dynamic GGTT, persistent PPGTT, MSI completion, reset/wedged handling, cancel/timeout, isolation gating and fault/reset stress hardware-validated; fixed render engine (`igfx-rcs0`) path implemented and hardware-validated (`gate-f-igfx-engines: ok bcs rcs queue ggtt ppgtt cancel timeout fault reset`); fixed video decode (`igfx-vcs0`) and video enhancement (`igfx-vecs0`) engine paths implemented, statically validated and hardware runtime-validated (`gate-f-igfx-engines: ok bcs rcs vcs vecs queue ggtt ppgtt cancel timeout fault reset`; fixed engine execution only, no codec command streams or video UAPI). Display role: canonical topology/modes, DPLL/DDI/pipe modesetting, hotplug including physical disconnect/reconnect, scanout restore, lifecycle stress/observability and combined lifecycle hardware-validated. Display audio query/ELD, consumer binding and opt-in GPU audio register programming hardware-validated. Remaining: visual acceptance (1366x768 artifact), expanded display breadth hardware validation, HDMI playback via `audiohd`, and broader accelerator follow-on work. The extended accelerator limits/fault/lifecycle pass and the follow-on hostile-client/conformance/soak pass are hardware runtime-validated. Standard user command-buffer submission (`GDI_JOB_VERSION 4`, `GDI_ENGINE_CAP_USER_COMMAND`, `libgfx` `gfx_job_submit_command()`) and the `igfx` validated allowlist adapter are implemented and hardware runtime-validated for all four engines (`gate-f-igfx-command: ok bcs rcs vcs vecs store reject readonly unmapped`; `docs/gfx/igfx-command-submission.md`). Concurrent multi-engine execution is implemented, statically validated and hardware runtime-validated (per-engine locks, shared GT lock, four-thread job taskq, per-engine interrupt/reset isolation; `gate_d_multi_engine` and `gate_f_igfx_concurrent: ok active cancel timeout fault reset command`); suspend/resume remains deferred; GuC/HuC firmware loading/startup/HuC authentication, negative-image attach failures and post-reset GuC/HuC health are hardware-validated (`docs/gfx/igfx-firmware.md`, `docs/gfx/accelerator-hardening.md`). Opt-in power management (`bringup_power=1`: probe, DMC/DC5/power wells, GT RC6 control, PM components and suspend/resume entry points) is implemented; `./run-tests.sh --igfx-power` passed (`rc=0`), with RC6 residency not observed, DC5 exercised only in a pipe-off diagnostic, and suspend/resume not runtime-tested (`docs/gfx/igfx-power-management-investigation.md`). |
| `nvturinggfx` | Exact GTX 16-series board and PCI IDs not selected | BLOCKED (no hardware) |
| `vboxgfx` | Controller and VirtualBox release not selected | BLOCKED (no selected VM configuration) |
| `maligfx` + `rkgfx` | Board, SoC, Mali and output path not selected | BLOCKED (no hardware) |
| `vgfx` | Test-only in-tree synthetic combined driver registering display and accelerator roles, with configurable role mask; not installed or packaged | Gate A/C synthetic contract tests runtime-validated on illumos |

Before hardware bring-up, each target row must record exact identifiers,
firmware provenance, boot configuration, output path, documentation sources
and reproducible illumos test commands. A synthetic or register-level result is
not physical/hardware validation.

## Intel `igfx` target profile (selected for Gate F)

### Host and firmware

Observed on the host with read-only commands on 2026-12-31:

- **System:** Dell Inc. OptiPlex 5050, SKU `07A2`, BIOS Dell Inc. `1.5.2`
  dated `06/19/2017`.
- **CPU:** Intel Core i5-7500T (`Kaby Lake`, 4 cores / 4 threads, 2.70 GHz
  base, 4.20 GHz max); CPUID `0x000906e9`.
- **Memory:** 8077 MiB RAM, two populated DDR4 DIMMs.
- **Host bridge / PCH:** Intel `8086:591f`, Intel 200 Series PCH Q270 LPC
  `8086:a2c6`; ACPI path `\_SB_.PCI0.GFX0`.
- **OS:** illumos `tribblix-m41.2` (`SunOS tribblix 5.11`), `i86pc`,
  amd64-only kernel/userspace, 4096-byte base page size.
- **Boot configuration:** active/default boot environment `m41.2` on
  `rpool/ROOT/m41.2`. Console is VGA text through the in-tree `vgatext`
  driver bound to `pciclass,030000`; `/dev/fb` and `/dev/vt00` point at
  `display@2:text-0`. Preserve a console recovery path before hardware
  modesetting. `igfx` is packaged without a driver alias and does not
  auto-bind.
- **Firmware:** unmodified Kaby Lake GuC/HuC binaries and the display DMC
  binary (`kbl_dmc_ver1_04.bin`) are vendored under
  `usr/src/uts/common/io/igfx/firmware` and installed under
  `kernel/firmware/igfx`, covered by `THIRDPARTYLICENSE.i915`. The fixed
  blitter path does not require GuC/HuC; opt-in `bringup_firmware=1` uploads
  and starts them, authenticates HuC and is hardware-validated for the
  positive load path, negative-image attach failures and post-reset GuC/HuC
  health (GuC scheduling/logging remain disabled). DMC is used only by
  opt-in `bringup_power=1`; VBT is platform data read and parsed at runtime.

### GPU identity and PCI resources

- **Device:** Intel Corporation HD Graphics 630, PCI vendor/device `8086:5912`,
  subsystem vendor/device `1028:07a2`, revision `04`, class `030000` (VGA
  compatible controller). Generation: Kaby Lake, Gen9.5 (GT2 class).
- **Resources reported by `prtconf -vp`:**
  - BAR0 MMIO `0xf6000000`, length `0x01000000` (16 MiB; GTTMMADR).
  - BAR2 MMIO `0xe0000000`, length `0x10000000` (256 MiB; GMADR aperture).
  - BAR4 I/O `0x0000f000`, length `0x40` (IOBAR).
  - Legacy VGA ranges `0x3b0`/`0x3c0`/`0xa0000` (size `0x20000`).
  - Interrupt 1 (DDI interrupt allocation/MSI capability probed by the
    driver).
- BAR addresses are firmware-assigned; the provider allocates them through
  DDI resources rather than hard-coding them.

### Display output path

- **Topology:** ACPI OpRegion VBT (`asls=0xdb809018`, signature at mapped
  offset `0x18`) parses VBT 100 / BDB 209 and enumerates five non-empty VBT
  child entries: DPA, HDMIB, DPC, DPD and DPE (child size 38). `igfx` publishes
  connector/encoder/head/plane topology from this table plus EDID/CEA/
  DisplayID capability parsing.
- **Connected sink:** HDMIB on DDI B, transcoder A, Samsung T24C550 over HDMI.
  GMBUS EDID probing uses the PCH register window (`0xc5100`..`0xc5120`) and
  keeps GMBUS interrupts masked; display/PCH interrupt status/mask registers
  are masked/cleared around GT interrupt setup to avoid BCS user-interrupt
  regressions. HDMIB reports `audio=present sads=1 eld=32`.
- **Modesetting and scanout:** DPLL1/WRPLL calculation and lock polling, DDI B
  buffer translation/CHICKEN_TRANS/clock sequencing, EDID-derived pipe/
  transcoder/plane timing, AVI/GCP/HDR DIP generation, firmware surface GGTT
  range reuse and register/PTE snapshot/restore are implemented. Expanded
  per-head/per-plane state supports primary/sprite/cursor planes, scaling,
  rotation, alpha/z-order, extended RGB/YCbCr formats, VRR capability gating
  and capability-gated DP/eDP/MST/DSC helpers.
- **Evidence boundary:** commit/register/lifecycle tests pass on hardware, but
  visual output is a separate manual check. Preferred 1920x1080 scanout and
  console restoration were observed; alternate 1366x768 still shows
  green/black stripes on the T24C550 (`docs/gfx/igfx-visual-handoff.md`).
  Expanded sink-dependent paths remain unvalidated where hardware/sinks are
  unavailable.
- **Display audio:** display-side ELD query, core audio-consumer binding and
  opt-in `igfx` GPU audio register programming are implemented and
  hardware-validated (register readback/selftest only). Real HDMI playback
  requires `audiohd` integration in `illumos-gate`
  (`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`).

### Documentation sources and provenance

- Intel Graphics Programmer's Reference Manual (PRM), Gen9.5 volumes, for
  register/engine/display definitions (public hardware documentation).
- Linux kernel `i915` driver as a **semantic reference only** for Gen9.5
  sequencing, firmware dependencies and reset behavior; no Linux DRM code is
  transplanted into this repository.
- Local `../gfx-drm` checkout at commit
  `19482684dc8245b54588ea7e00361a71a2029bf8` (`1948268`, 2022-01-03): its
  `i915` driver declares only generations up to `gen = 7` (Haswell/ValleyView,
  110 PCI IDs) and has no `0x5912` entry, so it cannot drive this GPU and is
  not a base for `igfx`. Its OS glue may be read for historical context only;
  native illumos DDI/DKI implementation is required.
- Feasibility, staged bring-up plan and remaining risks:
  `docs/gfx/igfx-kabylake-feasibility.md`.

### Reproducible inspection commands

Read-only target identification commands used for this profile:

```sh
prtconf -vp | sed -n '/display, instance #0/,/Device Minor Nodes/p'
prtconf -d | grep -E 'display|5912'
prtdiag -v
smbios -t SMB_TYPE_SYSTEM
smbios -t SMB_TYPE_PROCESSOR
pagesize; isainfo -b
modinfo | grep -E 'vgatext|gfx|i915'
ls -l /dev/fb /dev/vt00
git -C ../gfx-drm rev-parse HEAD
grep -n '0x5912' ../gfx-drm/usr/src/uts/intel/io/i915/i915_drv.c
```

Build and hardware validation use the normal kernel build and approved test
harness:

```sh
cd usr/src/uts ; make install
./run-tests.sh --igfx
./run-tests.sh --igfx-hotplug-wait [seconds]
./run-tests.sh --igfx-visual
```

`igfx` is packaged without a driver alias; explicit loading/binding requires
approval and a console recovery path. The harness removes temporary aliases,
module copies, configuration, `path_to_inst` entries and test binaries on exit.
