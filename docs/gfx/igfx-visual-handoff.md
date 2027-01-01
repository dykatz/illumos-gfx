# igfx manual visual/console validation handoff

## Purpose

This document records the current state of Gate F `igfx` manual visual and
console validation on the Intel Kaby Lake target (`8086:5912`, HD Graphics
630), the 1366x768 display artifact found on the Samsung T24C550, and the
setup needed to distinguish an `igfx` programming issue from monitor/sink
behavior.

Repository: `/export/home/dkatz/src/illumos/illumos-gfx`
Branch: `main`
Last code/docs commits:

- `bb2acc9` — Fix igfx display sequencing and AVI infoframe; add visual
  observation harness
- `2f552fd` — Record 1366x768 visual artifact after AVI revalidation

Working tree is clean at the time of this handoff.

## Hardware and software setup

- Target: Intel Kaby Lake HD Graphics 630, PCI `8086:5912`.
- Restricted display path: `HDMIB` on DDI B, transcoder A, firmware surface
  GGTT range, EDID detailed timings `1920x1080@60` and `1366x768@60`.
- Display under test: Samsung T24C550 TV/monitor combo over HDMI.
- Host is illumos; the agent/operator session is SSH-only. The operator can
  see the physical screen for manual observation.
- `igfx` is not auto-bound and has no installed driver alias. Hardware runs
  bind it temporarily and clean up all host state afterwards.

## Manual observation results

Operator-driven phases are implemented by `gate_f_igfx_visual` and
`./run-tests.sh --igfx-visual`.

| Phase | Expected | Observed |
| --- | --- | --- |
| `preferred` | Solid red `1920x1080@60` | Solid red, no artifacts |
| `alternate` | Solid green `1366x768@60` | Green/black vertical stripes with varying stripe widths and a wide diagonal-looking band; **not solid green** |
| `disabled` | Original console restored | Original console restored, no artifacts |
| `reset-active` | Solid blue `1920x1080@60` | Solid blue, no artifacts |
| `reset-done` | Original console restored after reset | Original console restored, no artifacts |
| `unload` | Active-scanout unload restores console | Original console restored after unload |

During the alternate phase the T24C550 OSD reported `1366x768 at 60 fps`
and did not report an unsupported/out-of-range mode. Preferred 1920x1080 and
console restoration paths therefore pass manual observation; the alternate
1366x768 visual result does **not** pass.

## Investigation already performed

The following were tested or fixed during investigation and did **not** resolve
the 1366x768 stripe artifact on the T24C550:

- Fresh framebuffer BO per phase versus reusing the active BO.
- Explicit user-space cache writeback (`clflush`/`mfence`) before commit.
- 64-byte versus 512-byte-aligned stride (`0x1580` and `0x1600`).
- Pipe disable/wait-for-off and Linux-like enable ordering:
  timings -> transcoder function -> pipe enable -> plane -> DDI buffer.
- Linux-matching AVI InfoFrame layout:
  checksum at hardware DIP byte 4, VIC at the correct data byte,
  16:9 picture aspect, active aspect = picture, RGB/underscan fields,
  full 32-byte zero-padded DIP payload, posting read after DIP enable.
- PLL/DPLL divider calculation (matches Linux WRPLL algorithm).
- DDI buffer translation entry and I_boost/balance-leg setup.
- Exact EDID/CEA 1366x768@60 timing values:
  `clock=85500 kHz`, `htotal=1792`, `hblank=426`, `hsync=1436..1579`,
  `vtotal=798`, `vblank=30`, `vsync=771..774`, flags `0x6`.

Linux v6.6 EDID quirks were checked:

- No `T24C550`-specific EDID quirk exists.
- Samsung entries are for other models (SyncMaster 205BW detailed sync
  polarity and SyncMaster 22[5-6]BW preferred-mode quirks).

## Regression validation after display/AVI changes

An approved full `./run-tests.sh --igfx` regression run after the pipe
sequencing and AVI/DIP changes passed with `rc=0`:

- Full synthetic suite passed.
- Full cycle, repeated combined full cycle and display-only cycle passed all
  igfx display, modes, modeset, hotplug, scanout, recovery and combined tests.
- Kernel log showed 43 successful display restores, zero restore
  failures/mismatches, zero pipe-off timeouts and two successful accelerator
  resets.
- Host cleanup left only product `gfx`/`gdi` loaded, with no `igfx`/`vgfx*`
  artifacts, aliases, `display@2` `path_to_inst` entry or `/dev/gfx` nodes.
- The manual 1366x768 visual artifact remains unresolved pending the
  T24C550/Linux/alternate-display cross-check.

## Current code and tests

- Kernel display changes in `usr/src/uts/common/io/igfx/igfx.c` and
  `igfx_reg.h`:
  - explicit pipe-off state wait during mode programming/restore;
  - Linux-like timing/transcoder/pipe enable ordering;
  - corrected AVI InfoFrame layout, checksum, VIC, aspect/scan fields and
    32-byte DIP payload;
  - `IGFX_HDMI_DIP_FIELDS` increased to 8.
- New operator visual test:
  `usr/src/test/os-tests/tests/gfx/gate_f_igfx_visual.c`.
- New harness mode: `./run-tests.sh --igfx-visual`.
  It attaches `igfx` display-only and uses
  `visual.ready`/`visual.advance` files to pause between phases while the
  operator observes the physical display. It unloads `igfx` in the final
  `unload` phase and verifies display restore logging.
- `gate_f_igfx_visual` currently prints the parsed mode timings to stderr and
  allocates separate preferred/alternate framebuffer BOs.
- Harness cleanup removes test binaries, module copy, config, alias,
  `path_to_inst` entry and `/dev/gfx` links.

## How to run the visual test

Requires explicit approval because it loads kernel modules and accesses
hardware.

```sh
cd /export/home/dkatz/src/illumos/illumos-gfx
./run-tests.sh --igfx-visual
```

The harness logs the ready and advance file paths, for example:

```text
igfx visual ready: /tmp/gfx-igfx.XXXXXX/visual.ready
igfx visual advance: /tmp/gfx-igfx.XXXXXX/visual.advance
```

The test pauses at each phase and writes the phase name to the ready file.
Touch the advance file only after the operator has observed and reported the
display state. The phases are:

1. `preferred`
2. `alternate`
3. `disabled`
4. `reset-active`
5. `reset-done`
6. `unload` — the harness unloads `igfx` when this phase becomes ready

## Next validation plan

1. **Cross-check the T24C550 with Linux or another HDMI source.**
   - Set a solid 1366x768@60 output on the same monitor, HDMI port and cable.
   - If Linux/another source also shows stripes, the artifact is sink-specific.
   - If Linux/another source shows solid green, compare Linux `igfx`/`i915`
     display register state against our restricted programming and fix the
     remaining difference.
2. **Try a different monitor/TV on the same Intel host.**
   - Run `./run-tests.sh --igfx-visual` (typo check: use `--igfx-visual`).
   - If another display shows solid green at 1366x768, the T24C550 is the
     differentiator; if all displays show stripes, it remains an `igfx`
     programming issue.
3. **If no alternate display/source is available**, add a temporary
   test-only non-1920 mode (for example 1280x720@60) to determine whether the
   artifact is specific to 1366x768 or affects all non-native modes.
4. **Dump and inspect the full EDID**, including CEA extension blocks, for the
   T24C550 to see whether 1366x768 is base-DTD-only and whether the monitor
   reports any special aspect/format capabilities.
5. Only after the cross-check should we decide whether a narrowly scoped
   `igfx` display quirk is justified or whether the monitor simply mishandles
   1366x768 over HDMI.

## Remaining Gate F igfx items after this artifact

- Complete manual visual/console acceptance for all supported modes and
  record the result.
- Decide and document HDMI audio scope (currently explicitly unsupported in
  the restricted display-only path; no HDA integration). Display-side
  audio/ELD query groundwork is implemented in `gdi`/`igfx` without an
  `audiohd` consumer; consumer binding, GPU audio register programming and
  playback remain pending (see `docs/gfx/igfx-hdmi-audio-investigation.md`).
- Keep `I02`/`C10` claims limited to the restricted single HDMIB/DDI B/
  transcoder A path until visual acceptance and broader display scope are
  complete.
- Full accelerator `I01` conformance/hardening remains separate from this
  restricted display artifact (GPUVM isolation/security matrix, unprivileged
  submission gating, fault containment, etc.).

## Host state

After the last visual run the host was left clean:

- Only product `gfx`/`gdi` modules loaded (no `igfx`/`vgfx*`).
- No `/dev/gfx` links.
- No temporary `igfx` driver alias, module copy, config, or `display@2`
  `path_to_inst` entry.
