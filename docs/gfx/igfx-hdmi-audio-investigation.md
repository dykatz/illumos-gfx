# igfx HDMI audio investigation

## Purpose

This document starts the Gate F `igfx` HDMI audio investigation. It records
the current hardware/software split, the gaps in illumos and `gdi`/`igfx`, and
the options for connecting the `gdi` display path to the illumos audio
subsystem.  The follow-up handoff for `audiohd` work in `illumos-gate` is in
`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`.

No kernel modules were loaded or changed, and no hardware was accessed for
this investigation beyond read-only host inventory (`prtconf`, `/dev/sndstat`,
and upstream source inspection).

## Current hardware topology on the Kaby Lake target

- Graphics PCI function: Intel HD Graphics 630, `8086:5912`
  (`pci1028,7a2@2`), owned by `igfx`.
- HD Audio PCI function: Intel 200 Series PCH HD Audio, `8086:a2f0`
  (`pci1028,7a2@1f,3`), owned by `audiohd`.
- HDA codecs reported by the installed `audiohd` driver via `/dev/sndstat`:
  - `0x10ec0255` (Realtek analog codec)
  - `0x8086280b` (Intel display/HDMI audio codec)
- `audiohd` currently exposes one audio device for the controller:
  `audiohd#0 onboard1, a (DUPLEX)`, with the standard
  `/dev/sound/audiohd:0*` minor nodes.

The GPU and PCH HDA controller are independent PCI devices with separate
attach/detach lifecycles. The GPU owns the display pipeline and the GPU-side
display audio registers; the PCH HDA controller owns HDA stream DMA, the HDA
bus, and codec verbs.

## What the Linux reference does

Linux splits HDMI audio across two drivers and a coordination component:

- `i915`/`intel_audio.c` owns the GPU display audio side:
  - ELD lifetime and connector/mode state
  - GPU audio registers such as `HSW_AUD_PIN_ELD_CP_VLD`, `HSW_AUD_CFG`
    (N/CTS and pixel-clock programming), and audio clock/power/chicken setup
  - ELD notification to the audio driver (`pin_eld_notify`) and ELD retrieval
    by the audio driver (`get_eld`)
- `snd-hda-intel` plus `patch_hdmi.c` owns the HDA controller and Intel HDMI
  codec side:
  - HDA HDMI pin/converter discovery and per-pin PCM devices
  - ELD parsing and SAD-derived PCM capabilities
  - HDMI codec verbs for stream format, channel mapping, pin control,
    presence/ELD valid, and audio DIP infoframe
  - HDA controller stream DMA and jack/unsolicited event handling
- The two sides bind through the DRM audio-component interface rather than
  one driver directly programming the other driver's hardware.

On Kaby Lake/Gen9.5 the display driver uses the Haswell-style audio path:
GPU-side audio enable/config registers and ELD-valid/output-enable bits are
programmed by the display driver, while the HDA codec side receives the ELD
and sends the audio infoframe through codec verbs.

## Gaps in the current illumos implementation

### `audiohd`

Upstream illumos `audiohd` is a generic HDA controller/codec driver with one
output engine and one input engine per controller. It does not currently
implement HDMI/display audio:

- Its codec table recognizes only the older Intel HDMI codec ID `0x80862802`.
  The target's `0x8086280b` is reported as `Unknown HD codec`.
- Output-path construction only considers line-out, speaker, S/PDIF-out and
  headphone pins; digital/HDMI display pins are not exposed as HDMI sinks.
- There is no ELD parser, ELD/jack notification model, per-pin HDMI PCM
  device, HDA HDMI DIP infoframe handling, or HDMI-specific converter/pin
  setup.
- The single output engine is configured from controller-global sample
  rate/bit-depth properties, not per-sink ELD SADs or per-stream formats.
- Analog codec support and the existing `/dev/sound/audiohd:0` device must
  keep working when HDMI support is added.

### `gdi` / `igfx`

- `gdi` has no audio role or display-audio coordination object. Display
  provider ops currently cover validation, commits, scanout disable/power/
  reset, and mode queries only.
- `igfx` does not parse CEA audio data blocks/ELD (the EDID parser currently
  extracts detailed timing modes only).
- `igfx` does not program GPU display-audio registers, track audio
  ELD/presence per connector, or notify an audio driver on mode changes and
  hotplug.
- `igfx` must not take ownership of the PCH HDA controller or its DMA
  registers, and `audiohd` must not take ownership of GPU display registers.

## Does HDMI audio require a new kernel module?

A **coordination bridge is definitely required**, but a new kernel module is
not strictly required.

The two clean options are:

### Option A: existing modules plus a core-owned display-audio interface

- Extend `gdi` core with a narrow core-owned display-audio coordination
  object/API.
- Extend `igfx` to register its display-audio endpoint (connector identity,
  ELD/audio data, mode/clock state, GPU audio enable/config callbacks).
- Extend `audiohd` to recognize Intel display audio codecs, expose HDMI
  sinks, and optionally bind to the GDI display-audio endpoint for ELD and
  GPU-side configuration.
- Keep `audiohd` functional without `gdi` when no graphics display-audio
  provider is present (no hard dependency for non-graphics systems).

This avoids a third module while still keeping cross-role work in a
core-owned object, respecting the rule against provider-to-provider LDI and
keeping hardware ownership with the existing PCI drivers.

### Option B: dedicated bridge module

A separate module (for example a `gfx_audio`/`gdi_audio` coordination module)
could own the display-audio binding and mediate between the display provider
and `audiohd`. This may be attractive if we want strict optional module
isolation and no `gdi` symbol dependency in generic `audiohd`, but it adds
another module lifecycle, dependency chain, and withdrawal surface. It still
would not own HDA DMA or GPU MMIO; it would only broker callbacks and
references.

### Options to avoid

- Do not create a second HDA/audio driver in `igfx` or `gdi` that duplicates
  `audiohd` controller DMA or codec access.
- Do not let `igfx` and `audiohd` call each other's private functions or use
  LDI for internal provider-to-provider transport.
- Do not hard-require `gdi` for generic `audiohd` operation on systems without
  the graphics framework.

## Display-side implementation progress

The first display-side slice is now implemented without an `audiohd` consumer:

- `gdi` core exposes an optional `gdo_get_audio` display-provider callback
  (display ops version 4) and `GDI_IOC_DISPLAY_AUDIO`
  (`gdi_ioc_display_audio_t`).  The contract returns a fixed-width ELD blob
  (up to 96 bytes) plus parsed summary fields (SAD count, speaker mask, max
  channels, sample-rate mask and format mask).
- `gdi` core validates provider output, including ELD version, baseline
  length, SAD count, summary consistency and reserved fields.  Wrong-node
  requests return `ENOTTY`, unknown connectors `ENOENT`, absent provider
  support `ENOTSUP`, and malformed requests or provider output `EINVAL`/
  `EIO`.
- `igfx_edid.c` parses the CEA extension audio data block, speaker allocation
  block and HDMI VSDB, extracts the EDID monitor name, and builds a CEA-861D
  ELD.  `igfx` reads the base EDID plus the first CEA extension block via
  GMBUS, stores per-connector ELD/audio state, exposes it through
  `gdo_get_audio`, and clears it on hotplug disconnect.
- Synthetic coverage includes `gate_f_igfx_edid` for the parser/ELD builder
  and `gate_e_display` checks for the display-audio query contract using the
  `vgfx` synthetic endpoint.  Hardware-only `gate_f_igfx_audio` checks the
  `igfx` connector query and ELD header once hardware validation is approved.

Runtime validation: an approved `./run-tests.sh --igfx` run passed (`rc=0`)
with `gate-f-igfx-edid: ok sads=2 eld=36` in the synthetic suite and
`gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` in both full and
display-only cycles; the HDMIB kernel log reported
`audio=present sads=1 eld=32`.  All existing display/modeset/hotplug/scanout/
recovery/combined tests passed (43 successful restores, zero failures or
mismatches, zero pipe-off timeouts, two accelerator resets), and host cleanup
left only product `gfx`/`gdi` loaded with no `igfx`/`vgfx*` artifacts, aliases,
`display@2` path entry or `/dev/gfx` nodes.  This validates display-side ELD/
query behavior only, not HDMI playback.

GDI audio consumer binding and enable/disable callbacks are also implemented
at the core contract level:

- New `sys/gdi/gdi_audio.h` defines consumer registration, endpoint binding,
  enable/disable configuration and endpoint callback descriptors.
- `gdi_display_ops` version 5 adds optional `gdo_audio_enable` and
  `gdo_audio_disable` callbacks paired with `gdo_get_audio`; `gdi` core
  validates callback pairing and audio configuration against the endpoint's
  ELD/audio summary.
- `gdi` core owns audio endpoint objects derived from display providers,
  updates/removes them on connector changes and provider withdrawal, notifies
  registered consumers of add/update/remove, enforces exclusive binding,
  serializes enable/disable and preserves state on provider failure.
- Consumer unregister auto-disables enabled bindings and returns an error if
  disable fails, keeping the consumer registered for retry.  Disabling an
  already-disabled endpoint is idempotent; unbinding while enabled returns
  `EBUSY`.
- The synthetic `vgfx` provider implements the audio enable/disable callbacks
  and runs an attach-time consumer self-test covering duplicate registration,
  invalid endpoint bind, unsupported configuration, provider enable/disable
  failure preservation, idempotent disable, unbind-while-enabled rejection and
  unregister-while-enabled auto-disable.

Runtime validation of this consumer contract: an approved
`./run-tests.sh --igfx` run passed (`rc=0`) with the synthetic
`vgfx`/`vgfxd` attach-time consumer self-test completing during module load,
all existing synthetic and `igfx` tests passing, and
`gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` in full and
display-only cycles (43 successful restores, zero failures/mismatches, zero
pipe-off timeouts, two accelerator resets).  Host cleanup left only product
`gfx`/`gdi` loaded with no `igfx`/`vgfx*` artifacts, aliases, `display@2`
path entry or `/dev/gfx` nodes.

`igfx` GPU display-audio register programming is now implemented behind the
opt-in `bringup_audio` property:

- `gdo_audio_enable`/`gdo_audio_disable` are exposed only when
  `bringup_audio=1`; enable requires an active restricted HDMIB scanout,
  connected selected connector and valid ELD endpoint.  It programs
  `HSW_AUD_PIN_ELD_CP_VLD` output enable, clears ELD-valid (ELD is conveyed
  through the GDI endpoint), programs `HSW_AUD_CFG_A` HDMI pixel-clock code
  and optional N value, and clears M/CTS program bits for automatic CTS.
  Disable quiesces timestamps/ELD-valid, waits frame intervals and clears
  output enable, preserving state on readback failure.
- The display register snapshot/restore and modeset rollback paths include
  `HSW_AUD_CFG_A`, `HSW_AUD_M_CTS_ENABLE_A` and
  `HSW_AUD_PIN_ELD_CP_VLD` when `bringup_audio=1`; audio registers are not
  written when the property is off or when audio was never enabled.  Display
  commit is rejected while audio is active; display disable/reset/power-off
  disables audio before restoring firmware display/audio state.
- `bringup_audio_selftest=1` (requiring `bringup_audio=1`) runs a one-shot
  48 kHz stereo enable/disable register probe after the first successful
  scanout commit, logs `igfx: audio selftest ok count=...` or failure, and is
  a hardware bring-up test hook, not playback evidence.  `run-tests.sh --igfx`
  enables both properties and checks for selftest success/failure logs.
  An approved `./run-tests.sh --igfx` run passed (`rc=0`): the selftest
  reported `igfx: audio selftest ok count=1` in the full, repeated-full and
  display-only cycles; firmware HDMIB audio state was
  `cfg=0x70fa60 mcts=0x0 pin=0x0`, enable programmed
  `aud_cfg=0x79fa60 mcts=0x0 pin=0x4` at 48 kHz stereo, and disable restored
  `pin=0x0`.  The run had 43 successful display restores with zero restore
  failures/mismatches, zero audio readback/selftest failures, zero pipe-off
  timeouts and two accelerator resets; host cleanup left only product
  `gfx`/`gdi` loaded.  This validates restricted GPU audio register
  programming only, not audiohd integration or playback.

Still pending:

- `audiohd` consumer implementation using this API, Intel HDMI codec/pin/DMA
  integration and actual HDMI playback.
- Audio clock/power sequencing beyond the restricted active-scanout path
  (codec wake override, audio power domain reference management, DP audio).

## Recommendation

Start with **Option A**: add a core-owned display-audio endpoint to `gdi`
core, extend `audiohd` with optional Intel HDMI codec/HDMI sink support, and
extend `igfx` with CEA audio/ELD parsing and GPU display-audio register
programming. Defer a separate bridge module unless the `audiohd` optional-GDI
dependency or module lifecycle proves unworkable.

This matches the Linux split while using illumos-native DDI/DKI and the
existing `gdi` core ownership model.

## Suggested implementation sequence

1. **ELD/CEA audio parsing**
   - Parse CEA extension audio data blocks (SADs), speaker allocation and
     basic audio parameters from the existing EDID data.
   - Keep it pure/read-only with synthetic unit coverage before any hardware
     programming.

2. **`audiohd` HDMI codec and sink support**
   - Recognize Intel display audio codec IDs, including `0x8086280b`.
   - Expose HDMI/display PCM sink(s) separately from the analog device while
     preserving the existing analog path.
   - Add HDA HDMI converter/pin setup, stream format, ELD/jack handling and
     audio DIP infoframe verbs.
   - Keep this disabled or inert until bound to a display-audio provider.

3. **GDI display-audio coordination**
   - Add a core-owned endpoint/link object with explicit references and
     withdrawal rules.
   - Provide callbacks for ELD/connector state, audio enable/disable, sample
     rate/format selection, and GPU-side audio register programming.
   - Define behavior for mode change, hotplug disconnect, display reset,
     provider withdrawal and audio stream close.

4. **`igfx` GPU display-audio programming**
   - Add GPU audio register definitions and programming for the restricted
     HDMIB/DDI B/transcoder A path.
   - Gate hardware writes behind a new opt-in property (for example
     `bringup_audio=0`) and extend display restore/readback coverage for any
     changed audio registers.
   - Ensure no GPU state is touched until an active display commit exists.

5. **Validation**
   - Synthetic tests for ELD parsing, binding/lifecycle, withdrawal and
     rollback.
   - Hardware validation with explicit approval: analog coexistence, HDMI
     playback on the connected sink, mode change, hotplug disconnect/
     reconnect, display reset, audio stream close and module withdrawal.
   - Keep the existing host-cleanup requirements after each run.

## Open questions

- Should `audiohd` expose one HDMI sink per connector/pin, or a selectable
  digital sink with jack/ELD reporting? Linux exposes per-pin PCM devices;
  the illumos audio framework may need a clear mapping.
- What is the right GDI core API shape: a new audio provider role, or a
  display-provider audio endpoint plus an audio-consumer registration?
- Do we need a separate bridge module for optional `audiohd` dependency
  isolation, or can `audiohd` use an optional GDI binding path safely?
- Initial scope should likely be limited to PCM stereo/48 kHz on the selected
  HDMIB connector, with multichannel/HBR/AC-3 explicitly deferred until ELD
  and HDA HDMI support are proven.
