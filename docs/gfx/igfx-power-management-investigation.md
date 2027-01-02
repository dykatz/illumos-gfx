# igfx power management investigation

This document records the investigation into integrating illumos device power
management and Kaby Lake hardware power saving with the `igfx` display and
accelerator provider.  It covers the current state, the illumos power
management interfaces, the relevant Gen9.5 hardware blocks, a phased plan,
risks and open decisions.  No power-management code has been implemented yet;
the current driver remains property-gated bring-up code with no hardware
power transitions.

## Scope and terminology

Four distinct mechanisms are often conflated and must stay separate:

1. **GDI logical display power** (`GDI_IOC_DISPLAY_SET_POWER` /
   `gdo_set_power`): an existing core-owned display state that disables
   scanout, restores the captured firmware display state and rejects commits
   while powered off.  It does not gate GPU power rails, clocks or power
   wells.
2. **Hardware idle power saving while the device is in D0**: GT RC6 / render
   and media power gating, display power wells, CDCLK/DBUF, display DC5/DC6
   with DMC firmware, and GT frequency scaling (RPS).
3. **illumos automatic device power management (autopm)**: the `pm(9P)`
   component model (`pm-components`, `devo_power`, `pm_raise_power`,
   `pm_lower_power`, `pm_busy_component`, `pm_idle_component`).  Components
   are per `dev_info_t`; a combined driver exposes components for the display
   and accelerator roles from one device context.
4. **System suspend/resume (S3/CPR)**: `detach(9E)` with `DDI_SUSPEND` and
   `attach(9E)` with `DDI_RESUME` (plus `DDI_PM_SUSPEND`/`DDI_PM_RESUME` for
   backwards-compatible PM devices), including PCI power-state changes,
   interrupt teardown and full hardware state save/restore.

## Current state

### `igfx` driver

- `dev_ops` (`usr/src/uts/common/io/igfx/igfx.c`) has `devo_power = NULL`
  and `devo_quiesce = ddi_quiesce_not_needed`.  `igfx.conf` has no
  `pm-components` or `pm-hardware-state` property, so the device is not
  power-managed by the illumos PM framework.
- `igfx_attach()` accepts only `DDI_ATTACH` and `igfx_detach()` accepts only
  `DDI_DETACH`.  A bound `igfx` instance therefore returns `DDI_FAILURE` for
  `DDI_SUSPEND`, which aborts system suspend (`detach(9E)` issues
  `DDI_SUSPEND` to devices with a `reg` property, and the PCI node has
  `reg`).
- Forcewake is used only as an MMIO guard around GT/firmware/interrupt/job
  operations (`igfx_fw_get`/`igfx_fw_put` for the `gt`, `render` and `media`
  domains, using the `FW_KERNEL` request bit).  It is released after each
  operation and is not coordinated with RC6 or device PM.  The interrupt
  handler reads `GEN8_GT_IIR0` without taking forcewake.
- Display register access (`igfx_display_setup`, `igfx_gmbus_read_edid`,
  hotplug polling, commit/restore and audio register programming) is not
  forcewake-guarded; it relies on the display power wells and CDCLK/DBUF
  being left enabled by firmware/BIOS.  `igfx_reg.h` has no power-well,
  CDCLK, DBUF, DC-state, DMC or RC6/RPS register definitions.
- Display setup captures the firmware display window (pipe A, transcoder A,
  DDI B, GGTT surface range).  `gdo_set_power(0)` / `gdo_reset()` disable
  scanout and restore those captured registers; `gdo_set_power(1)` only
  clears software state.  Display commits are programmed in the display
  taskq worker; `gdo_commit`/`gdo_audio_*`/`gdo_set_power`/`gdo_reset`
  callbacks run under `gdi_lock` and must not sleep.
- The accelerator path uses the fixed kernel-built blitter stream and resets
  only the blitter engine (`GRDOM_BLT`).  There is no GT power gating, no
  RC6, no RPS/frequency scaling and no PCI D-state transition.
- The opt-in `bringup_firmware=1` path loads and starts GuC/HuC and
  authenticates HuC; GuC scheduling and logging remain disabled, so GuC
  cannot manage RC6/SLPC today.  Display DMC firmware is not implemented.

### Host PM environment

- `/etc/power.conf` has `autopm default`, `autoS3 default`, `cpupm enable`
  and `cpu-threshold 1s`.  `svc:/system/power:default` is online, `powerd`
  is running, `/dev/pm` exists, and `sys-suspend`/`uadmin` and CPR
  configuration are present.  `prtconf -v` shows only the generic
  `power-consumption` property for the GPU PCI node; there are no
  `pm-components` or `pm-hardware-state` properties.
- Because `autoS3 default` is enabled, adding `pm-components` and letting
  all components become idle could allow the host to attempt automatic
  system suspend.  Validation runs must account for `/etc/power.conf` and
  must not leave host PM policy modified.

## illumos PM interfaces and constraints

- **Component model:** a driver exports `pm-components` (string array; each
  component has a `NAME=...` entry followed by increasing
  `level=description` entries, with level 0 meaning powered off).  The
  framework interprets the property immediately after attach.  The driver
  implements `devo_power(dip, component, level)` (`power(9E)` semantics):
  it must save state when a transition loses state, restore state when
  raising power, and may call `pm_raise_power()` for dependent components;
  the callback must be re-entrant and must not be called with locks held
  that the re-entered path needs.  `pm_busy_component()`/`pm_idle_component()`
  are stacked and keep a component out of idle power-down.
- **Re-entry/deadlock constraint:** `pm_raise_power()` may re-enter the
  driver's `power(9E)` entry point and can sleep.  GDI display callbacks run
  under `gdi_lock` and must not sleep, so the provider cannot call
  `pm_raise_power()` from `gdo_*` callbacks.  Hardware power references for
  callback paths must be acquired outside the core lock (or kept busy while
  the role is active) and the provider must avoid lock-order inversion
  between `gdi_lock`, `is_display_lock`, `is_job_lock`, `is_engine_lock[]`,
  `is_gt_lock` and the PM framework.
- **System suspend/resume:** `detach(DDI_SUSPEND)` must quiesce the device
  (stop interrupts, block requests, make threads/timeouts quiescent) and
  save hardware state; it may be called with outstanding opens.  Matching
  `attach(DDI_RESUME)` must assume hardware state/power may be lost and
  restore the device before allowing requests to continue.  `pm_lower_power`
  is only valid during detach.
- **Combined device:** the framework manages components of one `dev_info_t`.
  `igfx` must expose independent display and accelerator roles internally
  (display can remain online while accelerator is off/wedged; accelerator
  can operate headless while display is off), while the physical device
  context coordinates shared resources (PCI power, forcewake, GuC/DMC,
  power wells, CDCLK and resets).  This matches handoff section 5.9.

## Kaby Lake hardware power features

The following blocks are relevant to the Kaby Lake GT2 (Gen9.5) target.
Register addresses and sequences were cross-checked against the Linux v6.6
i915 sources as a semantic reference; no Linux code is copied.

### GT RC6 and power gating

- RC6 entry is hardware-controlled when enabled with `GEN6_RC_CONTROL`
  (0xa090): `GEN6_RC_CTL_HW_ENABLE | GEN6_RC_CTL_RC6_ENABLE |
  GEN6_RC_CTL_EI_MODE(1)`.  Gen9 setup also programs
  `GEN6_RC6_WAKE_RATE_LIMIT` (0xa09c; non-SKL Gen9: `54 << 16`),
  `GEN6_RC_EVALUATION_INTERVAL` (0xa0a8, 125000),
  `GEN6_RC_IDLE_HYSTERSIS` (0xa0ac, 25), `GEN6_RC_SLEEP` (0xa0b0, 0),
  `GEN6_RC6_THRESHOLD` (0xa0b8, 37500), `RING_MAX_IDLE` per engine (10) and
  coarse power-gating hysteresis/idle registers.
- `GEN9_PG_ENABLE` (0xa210) has `GEN9_RENDER_PG_ENABLE (1 << 0)` and
  `GEN9_MEDIA_PG_ENABLE (1 << 1)`.  On SKL GT3/GT4 coarse power gating must
  be disabled with RC6 (`WaRsDisableCoarsePowerGating`); the Kaby Lake GT2
  target does not require that workaround (verify against the platform
  workaround list during bring-up).
- Disable/sanitize path: clear `GEN9_PG_ENABLE`, `GEN6_RC_CONTROL` and
  `GEN6_RC_STATE` (0xa094) under forcewake.  RC6 residency is observable via
  `GEN6_GT_GFX_RC6` (0x138108) and related counters in 1.28 us units on
  Gen9 (non-LP).
- Enabling RC6 requires auditing every GT register access to hold forcewake
  (including the interrupt handler's `GEN8_GT_IIR0` read), and verifying the
  blitter job path, engine stop/reset and fault recovery while RC6 entry and
  wake are active.  The fixed blitter path wakes the GT through forcewake and
  ring submission; no context-save buffer is required on this platform.

### GT frequency scaling (RPS)

- RPS uses `GEN6_RP_CONTROL` (0xa024), `GEN6_RPNSWREQ` (0xa008, Gen9
  frequency encoding `x << 23`), `GEN6_RC_VIDEO_FREQ` (0xa00c),
  `GEN6_RP_IDLE_HYSTERSIS`, `GEN6_RP_UP_THRESHOLD`/`GEN6_RP_DOWN_THRESHOLD`
  and GT PM interrupts (`GEN6_PMINTRMSK`, 0xa168).  It needs platform
  frequency limits (fuse/PCODE tables) and adds timing/threshold handling.
  It is optional for the first phase; RC6 gives most idle savings without
  changing operating frequency.

### Display power wells, CDCLK and DBUF

- SKL/KBL display power wells are controlled by `HSW_PWR_WELL_CTL1..4`
  (0x45400..0x4540c): `CTL1` BIOS requests, `CTL2` driver requests, `CTL3`
  KVMR, `CTL4` DEBUG.  Per-well request bit is `2 << (idx * 2)` and state
  bit is `1 << (idx * 2)`.  SKL indices: `MISC_IO = 0`, `DDI_A_E = 1`,
  `DDI_B = 2`, `DDI_C = 3`, `DDI_D = 4`, `PW_1 = 14`, `PW_2 = 15`.
- Linux takes over BIOS request bits into the driver register, enables PW1
  and MISC_IO during display core init, waits on `SKL_FUSE_STATUS` (0x42000)
  PG0/PG1 distribution-status bits (`1 << (27 - pg)`) for wells with fuses
  (PW1/PW2), and disables PW1 when the display core is shut down (MISC_IO
  stays requested).  PW2 covers pipes B/C, transcoder A/B/C, DDI lanes
  B..E, audio MMIO/playback and AUX B/C/D; DDI_IO wells cover DDI A..E.
- `CDCLK_CTL` (0x46000) selects the CDCLK PLL frequency and CD2X divider;
  `DBUF_CTL_S` slices have power request/state bits.  The current `igfx`
  display path deliberately leaves the CDCLK PLL (DPLL0) untouched and only
  programs DPLL1/LCPLL2 for DDI B; any display power-well shutdown must
  coordinate CDCLK/DBUF and ensure no display register access occurs while
  the relevant well is off.

### DMC firmware and DC5/DC6

- Kaby Lake display DC states require DMC firmware.  Linux v6.6 selects
  `i915/kbl_dmc_ver1_04.bin` (DMC API/ABI 1.4) for Kaby Lake.  Upstream
  `linux-firmware` `WHENCE` lists it as DMC API/ABI ver 1 release 04 for
  Kabylake, covered by `LICENSE.i915` (`LicenseRef-LICENSE.i915`).  The
  candidate image fetched during this investigation is 8,840 bytes with
  SHA-256
  `2cde41c3e5ad181423bcc3e98ff9c49f743c88f18646af4d0b3c3a9664b831a1`
  (CSS module type 0x09, header length 0x20 dwords, size 0x8a2 dwords,
  version 1.4).  It is not vendored yet; vendoring requires the same
  provenance/hash/license handling as the GuC/HuC blobs and a parser for the
  CSS/package/DMC headers (v1 header: `start_mmioaddr = 0x80000`, `fw_size`,
  MMIO address/data pairs).
- Programming sequence: write the payload to `DMC_PROGRAM(start_mmioaddr,
  i)` (0x80000 + i * 4), write the DMC MMIO pairs, set `DC_STATE_DEBUG`
  (0x45520) `MASK_CORES | MASK_MEMORY_UP`, and enable DC5/DC6 through
  `DC_STATE_EN` (0x45504) (`UPTO_DC5 = 1 << 0`, `UPTO_DC6 = 2 << 0`,
  `DC9 = 1 << 3`).  `DMC_SSP_BASE` (0x8f074) and `DMC_HTP_SKL` (0x8f004)
  are checked as loaded indicators.  Wa Display #1183 (SKL/KBL/CFL) sets
  `GEN8_CHICKEN_DCPR_1` (0x46430) bit 30 `SKL_SELECT_ALTERNATE_DC_EXIT`
  before enabling DC5/DC6.
- Entering DC5/DC6 requires PW2 and higher wells disabled; disabling DC
  states is synchronous (the `DC_STATE_EN` write blocks until hardware
  restores resources).  When DC states are active the display engine may
  power-gate registers; all display register access must disable DC states
  or hold a DC-off power reference first.  The current driver has no DMC
  support and no display power-well management, and its hotplug worker polls
  GMBUS/EDID every 2 seconds, which would prevent DC states unless polling
  is replaced or made power-aware (HPD interrupts are not implemented; the
  current interrupt setup masks display/PCH interrupts).
- Fail-safe rule (as in Linux): if DMC firmware is missing or invalid, keep
  DC states disabled and keep the existing display path working.

### Audio and PCI power

- GPU audio registers (`HSW_AUD_*`) and ELD/DIP are in the PW2 domain;
  audio enable/disable callbacks access them under `is_display_lock` and
  `gdi_lock`.  Power gating must ensure PW2 is enabled before these
  callbacks or reject the request; HDA codec/DMA power remains PCH/audiohd
  scope.
- System suspend in Linux saves PCI config, disables the PCI device, enters
  D3hot in suspend-late and restores D0/enable/bus master on resume-early;
  runtime suspend keeps the iGPU in D0 and relies on RC6/DC states.  Whether
  the illumos PCI nexus/device supports D3hot/D0 transitions for this
  device has not been probed yet (the PCI PM capability/PMCSR is not shown
  in current `prtconf -v` output).

## Proposed phased approach

Power management should be introduced incrementally, each phase independently
committable, opt-in (`bringup_power=1` initially), statically validated and
hardware-tested only after explicit approval, with full `--igfx` regression
between phases.

**Phase 0 - read-only power-state probe and design closure.** Add register
definitions and a `bringup_power=1` probe that only reads and logs current
state: PCI PM capability/PMCSR if accessible, `HSW_PWR_WELL_CTL1..4`,
`SKL_FUSE_STATUS`, `DC_STATE_EN`, `DC_STATE_DEBUG`, `CDCLK_CTL`,
`DBUF_CTL_S`, `GEN6_RC_CONTROL`, `GEN6_RC_STATE`, `GEN9_PG_ENABLE`,
`GEN6_PWRGT_DOMAIN_STATUS`, `GEN6_RP_CONTROL`, `GEN6_RPNSWREQ` and
`GEN6_GT_GFX_RC6`.  Establish the BIOS/firmware baseline and confirm which
wells are left enabled and whether RC6/DC are already active.  No hardware
writes.

**Phase 1 - GT RC6 while the accelerator is idle.** Audit forcewake
coverage (including interrupt handler and firmware/GuC paths), add RC6
enable/disable helpers and a controlled opt-in property, and enable hardware
RC6 with timers after attach when the accelerator provider is idle.  Provide
fail-safe disable on fault/reset and residency logging.  Validate with jobs,
engine fault/timeout/reset stress, firmware loaded, display scanout and audio
active, confirming residency increments while idle and no regressions.  This
is the lowest-risk meaningful saving and does not require DMC, power-well
takeover or suspend support.

**Phase 2 - illumos PM components and suspend/resume entry points.** Define
`pm-components` for the combined device (for example component 0
"Accelerator": `0=Off`, `1=On`; component 1 "Display": `0=Off`, `1=On`,
with driver-internal state saving/restoring) and implement `devo_power` with
fail-safe transitions: accelerator off only when no active jobs (cancel/wait
or keep busy), display off only when no scanout/audio/commit in flight and
owner state is preserved or re-established.  Wire `pm_busy_component`/
`pm_idle_component` from provider activity outside `gdi_lock` and avoid
`pm_raise_power` in callbacks.  Implement `detach(DDI_SUSPEND)` and
`attach(DDI_RESUME)`/`attach(DDI_PM_RESUME)` to quiesce hardware, save/restore
display and accelerator state, tear down/re-arm interrupts and reload
firmware as needed.  Initially `DDI_SUSPEND` can stop scanout and
terminalize pending work with the existing restore/reset paths so a bound
`igfx` no longer blocks system suspend, then grow into full state
preservation.

**Phase 3 - display power wells and DMC/DC5/DC6.** Vendor
`kbl_dmc_ver1_04.bin` with `THIRDPARTYLICENSE.i915` and update provenance;
extend `igfx_firmware.{c,h}` with DMC header parsing and validation; add
power-well refcount helpers (PW1, PW2, MISC_IO, DDI_IO) with BIOS request
takeover; load DMC and enable DC5/DC6 only when no display activity is in
flight; make hotplug polling power-aware or implement HPD interrupts; ensure
display register/audio paths disable DC or hold power references.  Keep DC
states disabled on any DMC failure.

**Phase 4 - RPS and GuC power features (optional).** GT frequency scaling
and, if GuC scheduling is ever enabled, GuC-managed RC6/SLPC.  Not required
for basic power management.

**Phase 5 - full S3/CPR validation (Gate H).** Validate actual system
suspend/resume with operator recovery access, verify display/audio/
accelerator/firmware restore, and record evidence.  This requires explicit
approval and a tested recovery path (console/SSH, ability to power-cycle).

## Open decisions and questions

1. Which components/levels should `igfx` expose through `pm-components`:
   separate accelerator and display components, or one combined component?
   How should GDI logical display power (`GDI_IOC_DISPLAY_SET_POWER`) relate
   to hardware component power (should logical power-off release hardware
   power when idle)?
2. Should `devo_power` level 0 for the accelerator mean RC6/GT gating only
   (state preserved, fast wake) or full GT power gate (state save/restore)?
3. How to handle hotplug polling versus display power gating: keep polling
   (defeats DC states) or implement HPD interrupts and power-aware probing?
4. Console/firmware handoff: should power gating/DC states be enabled when
   the firmware display window is active, and how is console recovery
   preserved?
5. Is S3/CPR suspend supported and testable on this host, and what is the
   recovery procedure?  `autoS3 default` interaction with added
   `pm-components` must be evaluated first.
6. DMC firmware vendoring approval, provenance record and license update
   (`THIRDPARTYLICENSE.i915` covers it; verify the exact upstream commit and
   WHENCE entry).
7. Whether PCI D3hot/D0 transitions are supported by the illumos PCI
   nexus/device; if not, system suspend must keep the device in D0 or rely
   on platform firmware.

## Risks

- Misprogramming RC6, power wells, CDCLK/DBUF or DC states can hang the
  GPU/display or corrupt memory; scanout and job mappings must remain pinned
  and power-off paths must fail safe and retain state on failure.
- Forcewake gaps under RC6 can cause register timeouts or silent corruption;
  the interrupt handler and all GT accesses must be audited.
- Display register/audio access while power wells or DC states are gated can
  hang or return all-ones; current hotplug polling and audio callbacks assume
  power is on.
- PM callbacks may sleep/re-enter; calling `pm_raise_power` under `gdi_lock`
  or provider locks risks deadlock.  Lock ordering with `gdi_lock`,
  `is_display_lock`, `is_job_lock`, `is_engine_lock[]`, `is_gt_lock` and the
  PM framework
  must be designed explicitly.
- Adding `pm-components` with host `autoS3 default` may make the system
  attempt automatic suspend when idle; validation must not modify host
  power policy permanently and must keep the system recoverable.
- System suspend/resume on this host may be unreliable; only attempt with
  explicit approval and external recovery access.
- DMC firmware adds a new binary/license dependency; missing or invalid
  firmware must keep display working with DC states disabled.

## Implemented scope (static and hardware validation complete with caveats)

The following are implemented in `igfx` behind `bringup_power=1` (default 0;
no behavior change when off):

- **Phase 0 probe:** `igfx_power_probe()` logs power-well CTL1..4, fuse
  status, DC state/debug, CDCLK, DCPR1, GT RC6/PG/RPS/PM registers and the
  PCI PM capability/PMCSR at attach.  Read-only.
- **Phase 1 GT RC6:** `igfx_rc6_arm_locked()` / `igfx_rc6_disarm_locked()`
  program Gen9 RC6 thresholds, `GEN9_PG_ENABLE`, and `GEN6_RC_CONTROL`;
  RC6 is disarmed before blitter resets and re-armed after successful resets,
  disarmed when wedged, and residency is logged at shutdown.
- **Phase 2 PM/suspend:** `igfx_pm_register()` publishes `pm-components`
  (`Accelerator` and `Display` components, levels 0/1) and calls
  `pm_raise_power`; `devo_power` (`igfx_power()`) handles safe transitions;
  `detach(DDI_SUSPEND)`/`attach(DDI_RESUME)` quiesce/cancel jobs, stop
  scanout and report connector loss, tear down interrupts, power/firmware
  hardware, and reinitialize on resume with connector re-reporting.
- **Phase 3 display power:** `kbl_dmc_ver1_04.bin` is vendored and parsed by
  `igfx_firmware.c`; `igfx_power_init_display()` takes over managed display
  power wells (PW1, MISC_IO, PW2, DDI IO), programs DMC, and
  `igfx_display_power_wake_locked()` / `igfx_display_power_idle_locked()`
  exit/enter DC5 around display hardware activity.  Display commits,
  scanout disable/reset/power-off, audio callbacks and hotplug polling take
  power references; DC5/wells are idled only when no scanout/audio/commit is
  active and pipe A is disabled.  DMC or power-well failures disable the
  affected feature fail-safe and keep the existing display path working.
- **Harness:** `--igfx-power` / `IGFX_BRINGUP_POWER=1` installs the DMC image
  with the other firmware, enables `bringup_power=1` in full and display-only
  cycles, and checks probe, DMC load, RC6 control and absence of power
  failures.  `gate_f_igfx_firmware` additionally covers synthetic DMC parser
  vectors.
- **Deferred:** optional Phase 4 RPS/GuC power features and DC6 (needs a
  validated util-pin/PWM check), and Phase 5 actual system suspend/resume
  hardware validation (requires explicit approval and recovery access).

## Hardware validation results

- Static validation passed: `cstyle`, `smatch`, kernel `make install`, test
  builds with `-Werror`, `gate_f_igfx_firmware` (`ok parse wopcm dmc`),
  `ksh93 -n run-tests.sh`, `git diff --check`.
- `./run-tests.sh --igfx-power` passed (`rc=0`) across full, repeated-full
  and display-only cycles.  Observed at attach:
  - power probe: wells `0xf0000033/0x50000011/0x40000000/0x50000011`,
    `fuse=0x8e000000`, `dc_en=0x0`, `cdclk=0xc000544`, GT RC6
    `rc_ctl=0x88040000`/`rc_state=0x40000`/`pwrgt=0x3`/`rc6_res=0x31a7a326`,
    PCI PM capability present (`cap=0xd0`, `pmcsr=0x0`);
  - `igfx: DMC load ok version=1.4 mmio=3`;
  - `igfx: display power ready wells=0x50000155 bios=0xf00003ff
    dmc=loaded`;
  - `igfx: RC6 control set control=0x88040000`;
  - `igfx: power accelerator on` / `igfx: power display on dc=0x0` and
    `igfx: power management components registered`.
  All existing synthetic and hardware tests (display, audio, hotplug,
  modeset, scanout, recovery/withdrawal, combined, accelerator jobs, fault
  and reset stress, soak) passed with clean host teardown.
- Plain `./run-tests.sh --igfx` with power disabled passed (`rc=0`),
  confirming no regression when `bringup_power=0`.
- **Known limitations found during hardware validation:**
  - **GT RC6 residency was not observed.**  `GEN6_RC_CONTROL`/threshold
    readback matched the programmed values (`0x88040000`, thresholds
    `0x360000/0x1e848/0x19/0x927c`, `GEN9_PG_ENABLE=3`), forcewake refs and
    acknowledgements returned to zero, and the ring was idle, but
    `GEN6_GT_GFX_RC6` stayed at `0x31a7a326` across idle windows in both the
    full suite and minimal attach tests (including manual RC6/RC_STATE
    target variants and pipe-off/display-disabled cases).  Hardware RC6
    entry is therefore not demonstrated on this host; the control
    programming is present but RC6 entry needs follow-up.
  - **Display DC5 idle/wake path** was observed in a controlled diagnostic
    where pipe A was disabled (`display power idle count=1 dc=0x1` followed
    by `awake count=1 dc=0x0`), but in normal runs the firmware console pipe
    A remains active and the idle guard correctly skips DC5.  DC5 behavior
    with an active console/scanout and a targeted DC5 test remain to be
    validated.
  - **Suspend/resume (`DDI_SUSPEND`/`DDI_RESUME`) entry points** are
    implemented and statically validated but were not runtime-tested (they
    require a separate approved system suspend/resume run with recovery
    access).
  - DMC failure/negative attach paths were exercised only synthetically;
    hardware DMC load/program succeeded.

## Validation plan (remaining)

- Suspend/resume tests require operator recovery access and must be run
  separately from the normal `--igfx` suite.
- RC6 entry follow-up: investigate why the residency counter does not
  advance on this host despite matching Linux Gen9 control programming
  (BIOS had RC6 control enabled with context info nonzero).
- DC5 follow-up: add a controlled display-off test that does not leave the
  firmware console blanked, and validate DC5 exit/restore with active
  scanout and audio.

## References

- illumos headers/man pages: `sys/sunpm.h`, `sys/devops.h`, `power.conf(5)`,
  `pm-components(9P)`, `pm_raise_power(9F)`, `pm_busy_component(9F)`,
  `attach(9E)`, `detach(9E)`, `power(9E)`, `cpr(4)`, `sys-suspend(1)`.
- Host facts: `/etc/power.conf`, `svc:/system/power:default`, `powerd`,
  `prtconf -v` (GPU PCI node), `/dev/pm`.
- Linux v6.6 i915 semantic references: `drivers/gpu/drm/i915/gt/intel_rc6.c`,
  `gt/intel_gt_pm.c`, `gt/intel_rps.c`, `intel_pcode.c`,
  `display/intel_display_power.c`, `display/intel_display_power_well.c`,
  `display/intel_display_power_map.c`, `display/intel_dmc.c`,
  `display/intel_dmc_regs.h`, `display/intel_cdclk.c`, `i915_driver.c`.
- Upstream `linux-firmware` `WHENCE` entry for
  `i915/kbl_dmc_ver1_04.bin` and `LICENSE.i915`.
- `docs/gfx/igfx-firmware.md`, `docs/gfx/accelerator-hardening.md`,
  `illumos-gfx-implementation-handoff.md` section 5.9 and section 11.
