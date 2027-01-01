# Gfx Target Profiles

Status: **PARTIAL** — the Intel integrated target is selected for preliminary
Gate F work and has restricted accelerator runtime validation plus read-only
VBT/OpRegion topology enumeration on hardware. Restricted display-provider
registration/topology, EDID mode discovery, HDMIB/DDI B/transcoder A scanout,
modesetting, hotplug, recovery and combined display/accelerator lifecycle are
hardware-validated on the restricted path. Visual verification of the
alternate 1366x768 mode remains open; NVIDIA, VirtualBox and ARM targets remain
BLOCKED on unavailable hardware/configuration selection.

| Provider | Selection | Status |
| --- | --- | --- |
| `igfx` | Intel HD Graphics 630, Kaby Lake / Gen9.5, PCI `8086:5912` (subsystem `1028:07a2`, revision `04`) on the host described below | TARGET SELECTED; probe attach/BAR mapping, forcewake/status, restricted blitter self-test, restricted accelerator-provider registration, restricted core-BO job execution with MSI completion, dynamic GGTT allocation, provider-specific default memory-domain selection, restricted persistent per-VM PPGTT execution, provider reset/wedged-role handling and read-only VBT/OpRegion child enumeration verified; restricted display-provider registration/topology and restricted scanout/recovery programming hardware-validated; EDID detailed-timing mode query hardware-validated; display-lifecycle hardening (display-only attach, repeated cycles, rollback/accounting checks) hardware-validated; hotplug non-disruptive and physical disconnect/reconnect scanout recovery hardware-validated; combined display + accelerator lifecycle and live combined withdrawal hardware-validated; visual console observation, full GPUVM isolation and HDMI audio (unsupported in restricted path) pending |
| `nvturinggfx` | Exact GTX 16-series board and PCI IDs not selected | BLOCKED (no hardware) |
| `vboxgfx` | Controller and VirtualBox release not selected | BLOCKED (no selected VM configuration) |
| `maligfx` + `rkgfx` | Board, SoC, Mali, and output path not selected | BLOCKED (no hardware) |
| `vgfx` | Test-only in-tree synthetic combined driver registering display and accelerator roles, with configurable role mask; not installed or packaged | Gate A/C synthetic contract tests runtime-validated on illumos |

No physical or virtual hardware result is claimed. Before hardware bring-up,
each row must record exact identifiers, firmware provenance, boot
configuration, output path, documentation sources, and reproducible illumos
test commands.

## Intel `igfx` target profile (selected for preliminary Gate F)

### Host and firmware

Observed on the host with read-only commands on 2026-12-31:

- **System:** Dell Inc. OptiPlex 5050, SKU `07A2`, BIOS Dell Inc. `1.5.2`
  dated `06/19/2017`.
- **CPU:** Intel Core i5-7500T (`Kaby Lake`, 4 cores / 4 threads, 2.70 GHz
  base, 4.20 GHz max); CPUID `0x000906e9`.
- **Memory:** 8077 MiB RAM, two populated DDR4 DIMMs.
- **Host bridge / PCH:** Intel `8086:591f` (Xeon E3-1200 v6/7th Gen Core
  Processor Host Bridge/DRAM Registers), Intel 200 Series PCH Q270 LPC
  `8086:a2c6`; ACPI path `\_SB_.PCI0.GFX0`.
- **OS:** illumos `tribblix-m41.2` (`SunOS tribblix 5.11`), `i86pc`,
  amd64-only kernel/userspace, 4096-byte base page size.
- **Boot configuration:** active/default boot environment `m41.2` on
  `rpool/ROOT/m41.2`. Console is currently VGA text through the in-tree
  `vgatext` driver bound to `pciclass,030000`; `/dev/fb` and `/dev/vt00` point
  at `display@2:text-0`. No hardware graphics/DRM driver is loaded for this
  device. Preserve a console recovery path before any hardware modesetting.
- **Firmware:** no GPU firmware is vendored or loaded by this repository. The
  initial restricted bring-up plan avoids GuC/HuC firmware dependencies; if a
  later path requires GuC/HuC, its exact version, provenance and redistribution
  terms must be pinned first. Display VBT is platform data supplied by system
  firmware/OpROM; it must be read/parsed at runtime rather than vendored.

### GPU identity and PCI resources

- **Device:** Intel Corporation HD Graphics 630, PCI vendor/device `8086:5912`,
  subsystem vendor/device `1028:07a2`, revision `04`, class `030000` (VGA
  compatible controller). Generation: Kaby Lake, Gen9.5 (GT2 class).
- **Resources reported by `prtconf -vp`:**
  - BAR0 MMIO `0xf6000000`, length `0x01000000` (16 MiB; GTTMMADR).
  - BAR2 MMIO `0xe0000000`, length `0x10000000` (256 MiB; GMADR aperture).
  - BAR4 I/O `0x0000f000`, length `0x40` (IOBAR).
  - Legacy VGA ranges `0x3b0`/`0x3c0`/`0xa0000` (size `0x20000`).
  - Interrupt 1 (DDI interrupt allocation/MSI capability to be probed by the
    driver).
- BAR addresses are firmware-assigned; the provider must allocate them through
  DDI resources rather than hard-coding them.

### Display output path

**PARTIAL / pending display bring-up:** read-only VBT discovery from the ACPI
OpRegion (`asls=0xdb809018`, signature at mapped offset `0x18`) parses VBT
version 100 and BDB version 209 and enumerates child entries for DPA, HDMIB,
DPC, DPD and DPE (five non-empty entries of child size 38; see
`docs/gfx/igfx-kabylake-feasibility.md`). A restricted display-provider
registration path builds up to four connector/head/plane descriptors from
this table with `UNKNOWN` status and fail-closed commit; it was
hardware-validated with `gate_f_igfx_display` (display node identity,
topology query, ownership, power/disable/reset; four connectors exposed with
one VBT entry truncated). A read-only GMBUS EDID probe was then
hardware-validated: GMBUS was accessible but all four exposed connectors
reported `edid=absent rc=-1`, so no connector was marked `CONNECTED`.
Distinct GMBUS reason reporting was added afterward; a further hardware run
reported `reason=timeout` on all four connectors, leading to correcting the
GMBUS register window to PCH offsets (`0xc5100`..`0xc5120`). The next run
found a valid EDID on HDMIB (`DPA` timeout, `DPC` NAK, `DPD` timeout),
identifying HDMIB as an HDMI-connected output candidate (DPA timeout, DPC NAK,
DPD timeout). A BCS user-interrupt regression from GMBUS/display interrupt
status was fixed by masking/clearing display/PCH interrupt registers around
restricted GT interrupt setup; the final run passed with all accelerator jobs
completing and HDMIB `edid=present`. A read-only DDI/HDMI path probe was hardware-validated:
HDMIB is selected on DDI B with `DDI_BUF_CTL=0x80000000` (enabled),
`DP_TP_CTL=0`, and transcoder A DDI control `0x90030000`; DPC/DPD DDI
buffers read zero. The restricted HDMIB/DDI B/transcoder A scanout commit path
using captured firmware timing and the firmware surface GGTT range was
hardware-validated (`gate_f_igfx_scanout: ok mode=1920x1080`; commit,
replacement/disable/reset release fences and owner scanout state passed).
This is restricted scanout programming evidence without visual output
verification; real DPLL/DDI/pipe modesetting is hardware-validated; hotplug
polling/notifications are hardware-validated (including physical
disconnect/reconnect), HDMI audio is unsupported in the restricted path and
console recovery remains a manual check.
After the `gdi` rename and test-only `vgfx*` changes, an approved
`./run-tests.sh --igfx` revalidation passed (`rc=0`) with synthetic tests,
`gate-f-igfx-display` and `gate-f-igfx-scanout` passing and no `vgfx*`/`igfx`
host artifacts left behind. The recovery path now saves/restores the display
registers changed by scanout and verifies GGTT PTE/register readback;
`gate_f_igfx_recovery` covers disable/reset/power-off and the harness covers
live detach/unload withdrawal. An approved `./run-tests.sh --igfx` run passed
(`rc=0`) with `gate-f-igfx-recovery: ok disable reset power` and
`gate-f-igfx-recovery: ok withdrawal`; seven restores logged
`display restore ok` with `dspcntr=0x0`, `surf=0x0` and all 2025 firmware PTEs
matching, with no mismatch/failure. Visual console/panel observation was not
performed (SSH-only host) and is a manual check, not proven by SSH testing.
The console is on the legacy VGA text path via `vgatext`; manual console
recovery confirmation must be recorded before claiming display/console
acceptance. EDID base-block detailed-timing parsing and the
`GDI_IOC_DISPLAY_MODES` query/provider callback are implemented and
hardware-validated for P0.2 mode discovery: `gate-f-igfx-modes: ok
connectors=4 modes=2 preferred=1920x1080@60`, with HDMIB reporting
1920x1080@60 and 1366x768@60 detailed timings and the synthetic negative
checks passing. P0.2b real modesetting (DPLL1/DDI/pipe/plane programming,
AVI/GCP infoframes and `gate_f_igfx_modeset`) is hardware-validated for
preferred and alternate EDID modes; hotplug polling/status notifications and
`gate_f_igfx_hotplug` are hardware-validated for the non-disruptive path
(`gate-f-igfx-hotplug: ok connectors=4 connected=1 modes=2` in both cycles);
the operator physical disconnect/reconnect path is hardware-validated with
`gate_f_igfx_hotplug --wait`/`run-tests.sh --igfx-hotplug-wait`
(`gate-f-igfx-hotplug: ok disconnect reconnect scanout modes=2`); combined
display + accelerator lifecycle coverage is hardware-validated by
`gate_f_igfx_combined` (`gate-f-igfx-combined: ok scanout jobs fences reset
close` in full/repeated full cycles and `gate-f-igfx-combined: ok withdrawal`
during live combined unload); manual visual observation confirmed preferred
1920x1080 scanout and console restoration after disable/reset/unload but found
a 1366x768 alternate-mode stripe artifact, with pipe sequencing and
Linux-matching AVI/DIP fixes implemented revalidation still showed the 1366x768 stripe artifact on the T24C550; a
cross-check against Linux or another source/sink is needed. A full
`./run-tests.sh --igfx` regression run after these changes passed (`rc=0`)
across full, repeated-full and display-only cycles with 43 successful display
restores, zero restore failures/mismatches, zero pipe-off timeouts and two
successful accelerator resets. HDMI audio is explicitly unsupported in this
restricted display-only path. Display-side audio/ELD query groundwork is
implemented in `gdi`/`igfx` (`gdo_get_audio`, `GDI_IOC_DISPLAY_AUDIO`, CEA
audio/ELD parser, per-connector state and synthetic contract tests); an
approved runtime validation passed (`rc=0`) with
`gate-f-igfx-edid: ok sads=2 eld=36` and
`gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` in full and
display-only cycles; GDI audio consumer registration/binding and provider
enable/disable callbacks are implemented with a synthetic `vgfx` self-test
that passed an approved runtime validation (`rc=0`, all synthetic and `igfx`
tests passing, 43 restores, zero failures/mismatches, zero pipe-off timeouts,
two accelerator resets); `igfx` GPU display-audio register programming and
`igfx` audio enable/disable callbacks are implemented behind `bringup_audio=1`
with display snapshot/restore/rollback coverage and a one-shot
`bringup_audio_selftest=1` hardware register probe; an approved runtime
validation passed (`rc=0`) with selftest success in full, repeated-full and
display-only cycles (`aud_cfg=0x79fa60 mcts=0x0 pin=0x4`, 43 restores, zero
failures/mismatches, zero audio readback/selftest failures, zero pipe-off
timeouts, two accelerator resets), while `audiohd` consumer integration and
playback remain pending. P0.3 display-lifecycle
hardening is hardware-validated: a display-only attach cycle without
accelerator setup (no render node or accelerator setup in dmesg), repeated
enable/disable recovery cycles, controlled replacement-failure rollback
(commits 91/109) and display BO accounting baseline checks all passed in the
same approved run (`rc=0`), with host cleanup leaving no test artifacts. The
accelerator role is independent of display output selection.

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
- Feasibility, staged bring-up plan and test plan:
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

Build validation for the current probe skeleton uses the normal kernel build:

```sh
cd usr/src/uts ; make install
```

This builds `kernel/drv/amd64/igfx` without loading it. The probe is packaged
without a driver alias so it cannot auto-bind on boot; explicit loading/binding
requires approval and a console recovery path. A host module-load check with
`add_drv igfx` succeeded; after a controlled unbound-boot setup, temporary
binding attached the probe and repeated load/attach/offline/unload cycles were
verified over SSH. With `bringup_selftest=1` in `/kernel/drv/igfx.conf`, the
restricted internal blitter self-test executed `MI_STORE_DWORD_IMM` and
verified CPU readback of `0x5a5a1234` (see
`docs/gfx/igfx-kabylake-feasibility.md`). A property-gated restricted
accelerator-provider registration path was runtime-validated with
`gate_f_igfx_provider`: the provider published a render node, one blitter
engine and an accelerator memory domain, and a no-BO core job failed closed.
A restricted core-BO GGTT/taskq job path was runtime-validated with
`gate_f_igfx_job` (core fence wait and CPU readback, plus fail-closed negative
cases). The first-submission timeout was fixed by writing both Gen8/9 ELSP
ports and flushing scratch DMA before submission. Interrupt setup/handler and
interrupt-driven job completion were runtime-validated with MSI. The fixed
GGTT windows were replaced by a locked bitmap allocator over the BAR0 PTE
region, with selftest and 1/2/9-page BO jobs validated dynamically.
Provider-specific default memory-domain selection (memory-domain descriptor
v4) was validated with the full synthetic suite and the igfx hardware tests.
A restricted per-job 3-level PPGTT path and blitter reset fallback were
runtime-validated, including a 2-page mapping crossing a 2 MiB boundary and
fail-closed missing-mapping rejection. Persistent per-VM 3-level PPGTT page
tables, provider VM bind/replace/unbind callbacks, translation invalidation,
VA reuse and active-job mutation rejection were then runtime-validated with
`./run-tests.sh --igfx`; pending-job unmap fails closed with `EIO`. Follow-up
hardening validated aliased mappings, rejected oversized-mapping rollback,
independent multi-VM lifecycle and VM handle destruction while a dependent job
is pending. Restricted provider reset/wedged-role handling was also
runtime-validated: simulated reset
failure marks the role wedged and rejects new work while preserving pending
jobs/storage, and successful reset terminalizes work and allows a post-reset
job to complete. This is not yet a full registered core accelerator-role
`I01` result without full GPUVM isolation/fault-containment evidence.
Accelerator isolation/gating hardening is implemented pending hardware
validation: provider descriptor version 5 gates unprivileged job submission on
`GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT` or `drv_priv(9F)`, `igfx`
advertises the fixed kernel-built blitter path, reset is serialized with the
job worker, and `gate_f_igfx_isolation` covers four-VM same-VA isolation,
same-BO aliasing, controlled engine-fault recovery, pending handle destruction
and unprivileged child submission. An approved `./run-tests.sh --igfx` run
passed (`rc=0`): `gate-f-igfx-isolation: ok vms=4 jobs=15 alias fault pending
unpriv`, controlled fault injection logged engine faults (`esr=0x1 eir=0x1`,
two attempts) with recovery for later jobs, and all existing synthetic and
`igfx` tests passed across full, repeated-full and display-only cycles with 43
display restores, zero restore failures/mismatches, zero pipe-off timeouts and
zero audio readback/selftest failures. Validation exposed a stale/default
`DSPSTRIDE_A=0x200` while the firmware plane was disabled; display setup now
derives the minimum aligned stride from `PIPESRC` (`display plane disabled;
using minimum stride=0x1e00`, 2025 pages). Display lifecycle hardening and
observability are implemented pending hardware validation:
`GDI_IOC_DISPLAY_STATS`/`gdi_display_stats()` expose counters, and
`gate_f_igfx_display_stress` covers repeated modeset/disable/power/reset
cycles, lease handoff/revocation with active scanout, owner close with active
scanout, event overflow/recovery and restricted-scope fail-closed checks. An
approved `./run-tests.sh --igfx` run passed (`rc=0`) with
`gate-f-igfx-display-stress: ok cycles=4 commits=13 resets=5
events_dropped=86` and 55 display restores with zero failures/mismatches,
zero pipe-off timeouts and zero audio readback/selftest failures. The host
was left unbound with `igfx` unloaded and no alias; the script removes its
temporary artifacts and Gate F test binaries on exit. `./run-tests.sh` remains
synthetic evidence only unless run with `--igfx` under explicit approval.


## Expanded display breadth implementation checkpoint

The `igfx` display path now includes per-head/per-plane backend state, three
planes per head (primary/sprite/cursor), multi-head resource assignment,
universal-plane/cursor/scaler/rotation/alpha/z-order programming, extended
RGB/YCbCr format encodings, expanded EDID/CEA/DisplayID capability discovery,
generalized AVI/GCP/HDR DIP generation, VRR gating and DP/eDP/MST/DSC
capability-gated helpers. `gate_f_igfx_display_features` exercises the new
topology and multi-plane commit path. An approved `./run-tests.sh --igfx` runtime run passed (`rc=0`) with
`gate-f-igfx-display-features: ok planes=15 commit=1920x1080`,
`gate-f-igfx-display-full: ok connectors=5 modes=9 commit=1920x1080`,
`gate-f-igfx-display-stress: ok cycles=4 commits=15 resets=5
events_dropped=86`, 58 display restores with zero failures/mismatches and zero
pipe-off timeouts, three audio selftests, one injected engine fault with reset
recovery and clean host teardown. This is commit/register/lifecycle evidence
for the new multi-plane and scaling/alpha/z-order paths, not visual or full
`I02`/`C10` evidence. The T24C550 1366x768 visual artifact, sink-dependent
HDR/VRR/DP/MST/DSC behavior and HDMI audio/audiohd playback remain open.


## Accelerator `I01` hardening implementation checkpoint

Implemented explicit job cancel (`GDI_IOC_JOB_CANCEL`), per-job timeout,
provider cancel/timeout handling, stuck-job cancel/timeout on `igfx`, active
mapping mutation protection, PPGTT allocation rollback with controlled
fault-injection testing, multi-client GPUVM isolation tests, and active-scanout
fault-containment/reset-stress tests. Static validation passed and an approved
`./run-tests.sh --igfx` runtime run passed (`rc=0`) with
`gate-f-igfx-cancel: ok cancel timeout wedged reset`,
`gate-f-igfx-gpuvm: ok multiclient alias readonly busy fault limit`,
`gate-f-igfx-fault-scanout: ok fault timeout wedged reset scanout`,
`gate-f-igfx-reset-stress: ok cycles=10 faults=10 timeouts=10`, 59 display
restores with zero failures/mismatches, three audio selftests and clean host
teardown.
