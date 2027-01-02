# Intel `igfx` Kaby Lake (HD Graphics 630, `8086:5912`) feasibility and bring-up plan

Status: **Gate F `igfx` partial hardware validation; remaining display/audio
validation open.** Target identity and host facts are in `docs/gfx/targets.md`.
Architecture decisions are in `docs/gfx/decisions.md`; accelerator hardening
contract is in `docs/gfx/accelerator-hardening.md`; visual cross-check is in
`docs/gfx/igfx-visual-handoff.md`; HDMI audio integration work is in
`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`.

## Scope and target

Selected device: Dell OptiPlex 5050 with Intel Core i5-7500T (Kaby Lake) and
integrated Intel HD Graphics 630, PCI `8086:5912`, subsystem `1028:07a2`,
revision `04`, Gen9.5, UMA (shared system memory). This is the only Intel PCI
ID in the initial `igfx` allowlist; other Kaby Lake or later Intel IDs require
separate validation milestones.

The existing `../gfx-drm` `i915` driver cannot be used as a starting point: it
supports only up to generation 7 (Haswell/ValleyView) and has no `0x5912`
entry. Per the framework rules, Linux DRM is a semantic reference only; the
provider is native illumos DDI/DKI code behind the existing gfx provider
contracts.

Gate F requires separate evidence for the display-controller and accelerator
roles. Display-only operation must work with no accelerator role registered,
and accelerator operation must not depend on a display role being active.

## Feasibility findings

- **Device access:** the PCI function exposes a 16 MiB BAR0 MMIO register
  window, a 256 MiB BAR2 GMADR aperture, a 64-byte BAR4 IOBAR and one interrupt.
  Native attach allocates these through DDI and does not hard-code
  firmware-assigned addresses.
- **Console coexistence:** `vgatext` owns the legacy VGA text console. `igfx`
  is packaged without a driver alias so it cannot auto-bind on boot; hardware
  runs bind it temporarily with a console recovery path and clean up host
  artifacts afterwards.
- **Firmware:** the unmodified Kaby Lake GuC/HuC binaries
  (`kbl_guc_70.1.1.bin`, `kbl_huc_4.0.0.bin`) and display DMC binary
  (`kbl_dmc_ver1_04.bin`) are vendored under
  `usr/src/uts/common/io/igfx/firmware`, installed under
  `kernel/firmware/igfx` and covered by `THIRDPARTYLICENSE.i915`. The fixed
  blitter path still avoids GuC/HuC dependencies. An opt-in
  `bringup_firmware` path validates CSS headers, computes/programs the Gen9
  WOPCM layout, uploads HuC/GuC via WOPCM DMA, starts GuC with a minimal
  log/ADS parameter block, registers CT buffers and authenticates HuC through
  GuC; it is hardware-validated for the positive path, negative-image attach
  failures and post-reset GuC/HuC health (`docs/gfx/igfx-firmware.md`).  VBT/
  OpRegion is platform firmware data parsed at runtime.
- **Memory model:** UMA system memory is the only memory class. The provider
  registers explicit core memory domains with alignment, IOMMU/coherency and
  CPU-mappability capabilities; scanout addresses remain separate from GPU
  virtual addresses.
- **GPU execution:** Gen9.5 provides blitter/render engines, GGTT/PPGTT page
  tables, forcewake and engine/GT reset. The accelerator path uses
  core-allocated system-memory BOs, dynamic GGTT, persistent per-VM 3-level
  PPGTT, interrupt-driven completion, and two software-scheduled engines.
  Fixed jobs use bounded kernel-built streams; command jobs use the standard
  `gdi`/`libgfx` user command-buffer contract with provider validation and
  VM isolation (`docs/gfx/igfx-command-submission.md`).
- **Display:** the display engine has multiple pipes/planes and DDI/DP/HDMI
  paths. VBT/OpRegion enumeration yields five non-empty child entries (DPA,
  HDMIB, DPC, DPD, DPE). The connected sink is on HDMIB/DDI B/transcoder A.
  The canonical display contract is capability-driven; `igfx` advertises only
  paths backed by implemented hardware programming and fails closed otherwise.

## Proposed provider architecture

- One combined driver module `igfx` binds the allowlisted PCI device and owns
  one private device context (BARs, interrupt, forcewake/power sequencing,
  shared reset coordination). It registers separate display and accelerator
  provider roles against that context.
- The core treats the two role instances independently: accelerator reset/wedge
  does not invalidate display scanout objects, and display disable/reset/
  withdrawal does not invalidate live accelerator BOs/jobs. Shared hardware
  reset/power coupling is coordinated inside the private context.
- All cross-role memory/synchronization goes through core BOs, exports, fences
  and memory domains. No LDI peer calls and no provider-private cross-role
  pointers.
- Hardware writes remain property-gated during bring-up (`bringup_*` properties
  default off) and only occur after explicit hardware-test approval.

## Milestones and current state

1. **Target profile and feasibility:** complete; see `docs/gfx/targets.md`.
2. **Probe/attach and accelerator bring-up:** complete and hardware-validated
   (PCI allowlist, DDI BAR mapping, forcewake/status, internal blitter
   selftest, accelerator provider registration, core-BO job execution, MSI
   completion, dynamic GGTT, provider default memory-domain selection).
3. **GPUVM, reset and accelerator hardening:** implemented and hardware-
   validated for the fixed blitter path: persistent per-VM PPGTT,
   bind/replace/unbind, provider reset/wedged handling, explicit job cancel and
   timeout, unprivileged submission gating, multi-VM/alias isolation, fault
   injection and active-scanout reset/fault stress. Extended hardening adds
   sync/VM/queue/job limits, provider submit-failure handling, GPUVM
   boundary/allocation-failure coverage, fault-injection matrix and lifecycle
   stress; it is statically validated and hardware runtime-validated. Contract
   and error matrix: `docs/gfx/accelerator-hardening.md`. The follow-on
   hostile-client/credential-boundary, command/path conformance and soak pass
   is implemented, statically validated and hardware runtime-validated. The
   cross-zone FD transfer test (`gate_e_zone`) is implemented, statically
   validated, and runtime-validated for synthetic `--zones`, targeted
   `--igfx-zones-only`, and full `--igfx --zones`.
4. **Display bring-up:** canonical full display contract implemented and
   hardware-validated for topology/modes, DPLL/DDI/pipe modesetting, hotplug
   including physical disconnect/reconnect, scanout commit/restore, display
   lifecycle stress/observability, combined display+accelerator lifecycle and
   live withdrawal. Expanded capability-gated paths exist for per-head/plane
   state, primary/sprite/cursor planes, scaling/rotation/alpha/z-order,
   extended RGB/YCbCr formats, AVI/GCP/HDR DIP generation, expanded
   EDID/CEA/DisplayID discovery, VRR gating and DP/eDP/MST/DSC helpers.
   Hardware validation of those expanded sink-dependent paths and manual
   visual acceptance remain open.
5. **Display audio:** per-connector CEA ELD/audio query, core audio-consumer
   binding/enable/disable contract and opt-in `igfx` GPU audio register
   programming (register readback and one-shot 48 kHz stereo selftest) are
   implemented and hardware-validated. Real HDMI playback requires `audiohd`
   work in `illumos-gate`; see
   `docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`.
6. **Combined-role conformance:** combined lifecycle/withdrawal is validated;
   full `I01`/`I02`/`C10` acceptance remains open pending the items below.

## Remaining work

- **Visual acceptance:** resolve the Samsung T24C550 1366x768 green/black
  stripe artifact and complete operator visual/console observation for all
  supported modes (`docs/gfx/igfx-visual-handoff.md`).
- **Expanded display validation:** simultaneous multi-head active scanout;
  cursor/overlay/scaling/rotation visual output; HDR/deep-color/YCbCr; VRR;
  DP/eDP link training; MST/DSC; eDP panel power/backlight; broader EDID
  malformed/edge-case vectors.
- **HDMI audio playback:** `audiohd` optional GDI consumer, Intel HDMI codec
  `0x8086280b` recognition, pin/converter mapping, HDA DMA, ELD/jack/DIP
  handling, `/dev/sound` HDMI enumeration and real playback; optional
  test-only GDI consumer on `igfx`.
- **Accelerator follow-on:** fixed render engine (`igfx-rcs0`) path
  implemented and hardware-validated (22-page Gen9 RCS context, RCS
  interrupt/reset, GGTT/PPGTT jobs, `gate_f_igfx_engines`); fixed video
  decode (`igfx-vcs0`) and video enhancement (`igfx-vecs0`) engine paths
  implemented, statically validated and hardware runtime-validated (Gen9 XCS
  context, per-engine MMIO, GT interrupt banks and reset bits; fixed-engine
  execution only, no codec command streams or video UAPI); standard user
  command-buffer submission and `igfx` allowlist adapter are implemented and
  hardware runtime-validated for all four engines
  (`docs/gfx/igfx-command-submission.md`); concurrent multi-engine execution
  (per-engine locks, shared GT lock, four-thread job taskq, per-engine
  interrupt/reset isolation) is implemented, statically validated and
  hardware runtime-validated (`gate-f-igfx-concurrent: ok active cancel
  timeout fault reset command`);
  video codec command streams/surfaces and a video UAPI remain deferred;
  GuC/HuC firmware loading path implemented, statically validated and
  hardware-validated for load/startup/HuC authentication via the targeted
  `--igfx-firmware` mode, including negative-image attach failure cases and
  post-reset GuC/HuC health across accelerator resets and injected faults;
  GuC scheduling/logging use remains open; opt-in power management
  (`bringup_power=1`: probe, GT RC6, DMC/DC5/power wells, PM components and
  suspend/resume entry points) is implemented and the full `--igfx-power`
  suite passed (`rc=0`), with RC6 residency not observed on this host, DC5
  exercised only in a pipe-off diagnostic, and suspend/resume not
  runtime-tested (`docs/gfx/igfx-power-management-investigation.md`);
  optional RPS/GuC power features and system suspend/resume hardware
  validation remain open
  (`docs/gfx/igfx-firmware.md`, `docs/gfx/accelerator-hardening.md`).
- **Operational/Gate H:** zone delegation/accounting, independent suspend/
  resume, FMA/wedged reporting, console recovery, mdb diagnostics, DTrace,
  performance baselines and broader stress/hostile-client acceptance.

## Blockers and risks

- **Platform GGTT observation:** after firmware handoff the GGTT PTE table is
  only decodable for the first 1 GiB; the dense firmware-mapped prefix (the
  stolen-memory map containing the console framebuffer surface at GGTT page 0)
  is reserved and the rest of the managed table is treated as untracked space.
  GuC/HuC firmware staging uses that untracked region, including an ADS blob
  sized to the full GuC CSS private-data area.
- **Hardware runtime approval:** loading kernel modules or running hardware
  tests requires explicit approval. `igfx` has no installed driver alias and
  must not auto-bind.
- **Recovery model:** a kernel driver must not self-unload on a timer; recovery
  is external (`modunload`/detach or reboot). Hardware runs require a known-good
  boot environment and console/network access. The current probe detach/unload
  and display restore paths are verified, but they do not replace boot/console
  recovery.
- **Host limitation:** the current host has one connected HDMI sink and no
  DP/eDP, MST/DSC or VRR-capable sink, so those paths remain capability-gated
  and unvalidated.
- **T24C550 artifact:** whether 1366x768 stripes are sink-specific or an `igfx`
  programming difference is unresolved; cross-check plan is in
  `docs/gfx/igfx-visual-handoff.md`.
- **Other Gate F targets:** NVIDIA Turing, VirtualBox and ARM hardware are
  unavailable/not selected; they remain BLOCKED.
- **Firmware and register documentation:** GuC/HuC images are vendored from
  upstream `linux-firmware` with `THIRDPARTYLICENSE.i915`; any update must
  preserve provenance and license notices. Gen9.5 register definitions must
  be cross-checked against public PRM and hardware rather than copied from
  Linux DRM.
- **Reset and isolation:** failed reset must retain/quarantine storage and
  report a wedged role; unprivileged submission remains bounded to the fixed
  kernel-built blitter path.

## Validation commands

Read-only target inspection is listed in `docs/gfx/targets.md`. With explicit
approval, `./run-tests.sh --igfx` builds the tree, runs the synthetic suite and
the hardware `igfx` tests, and cleans up host artifacts. Operator modes:

```sh
./run-tests.sh --igfx
./run-tests.sh --igfx-hotplug-wait [seconds]
./run-tests.sh --igfx-visual
```

Each hardware result must record commit, target profile, provider role scope,
firmware state, test command, expected output, observed result, logs and
PASS/FAIL/BLOCKED/UNSUPPORTED status. Synthetic `vgfx` results do not count as
Gate F evidence.
