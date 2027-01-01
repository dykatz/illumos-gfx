# igfx HDMI audio investigation

## Purpose

This document records the Gate F `igfx` HDMI audio architecture: the
hardware/software split, the gaps in illumos and `gdi`/`igfx`, and the chosen
approach for connecting the `gdi` display path to the illumos audio subsystem.
The remaining `audiohd` integration work in `illumos-gate` is specified in
`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`.

## Current hardware topology on the Kaby Lake target

- Graphics PCI function: Intel HD Graphics 630, `8086:5912`
  (`pci1028,7a2@2`), owned by `igfx`.
- HD Audio PCI function: Intel 200 Series PCH HD Audio, `8086:a2f0`
  (`pci1028,7a2@1f,3`), owned by `audiohd`.
- HDA codecs reported by installed `audiohd` via `/dev/sndstat`:
  - `0x10ec0255` (Realtek analog codec)
  - `0x8086280b` (Intel display/HDMI audio codec)
- `audiohd` currently reports the Intel HDMI codec as
  `Unknown HD codec: 0x8086280b` and exposes one controller-wide duplex device
  (`audiohd#0 onboard1, a (DUPLEX)`) with the existing analog path.
- Display under test: Samsung T24C550 over HDMIB/DDI B/transcoder A; EDID
  audio capability reports one SAD and a 32-byte ELD.

The GPU and PCH HDA controller are independent PCI devices with separate
attach/detach lifecycles. The GPU owns the display pipeline and GPU-side
display audio registers; the PCH HDA controller owns HDA stream DMA, the HDA
bus and codec verbs.

## What the Linux reference does

Linux splits HDMI audio across two drivers and a coordination component:

- `i915`/`intel_audio.c` owns the GPU display audio side: ELD lifetime and
  connector/mode state; GPU audio registers such as `HSW_AUD_PIN_ELD_CP_VLD`,
  `HSW_AUD_CFG` (N/CTS and pixel-clock programming) and audio clock/power
  setup; ELD notification to the audio driver (`pin_eld_notify`) and ELD
  retrieval (`get_eld`).
- `snd-hda-intel` plus `patch_hdmi.c` owns the HDA controller and Intel HDMI
  codec side: HDMI pin/converter discovery and per-pin PCM devices, ELD
  parsing and SAD-derived PCM capabilities, HDMI codec verbs for stream
  format/channel mapping/pin control/presence/ELD-valid/audio DIP infoframe,
  and HDA controller stream DMA and jack/unsolicited event handling.
- The two sides bind through the DRM audio-component interface rather than
  one driver directly programming the other driver's hardware.

On Kaby Lake/Gen9.5 the display driver uses the Haswell-style audio path:
GPU-side audio enable/config registers and ELD-valid/output-enable bits are
programmed by the display driver, while the HDA codec side receives the ELD
and sends the audio infoframe through codec verbs.

## Gaps in the current illumos implementation

### `audiohd`

Upstream illumos `audiohd` is a generic HDA controller/codec driver with one
output engine and one input engine per controller. It does not yet implement
HDMI/display audio:

- Its codec table recognizes only the older Intel HDMI codec ID `0x80862802`;
  the target's `0x8086280b` is reported as `Unknown HD codec`.
- Output-path construction only considers line-out, speaker, S/PDIF-out and
  headphone pins; digital/HDMI display pins are not exposed as HDMI sinks.
- There is no ELD parser, ELD/jack notification model, per-pin HDMI PCM
  device, HDA HDMI DIP infoframe handling or HDMI-specific converter/pin setup.
- The single output engine is configured from controller-global sample
  rate/bit-depth properties, not per-sink ELD SADs or per-stream formats.
- Analog codec support and the existing `/dev/sound/audiohd:0` device must
  keep working when HDMI support is added.

### `gdi` / `igfx`

The display-side coordination contract is implemented, but playback is not:

- `gdi` exposes per-connector audio/ELD query (`gdo_get_audio`,
  `GDI_IOC_DISPLAY_AUDIO`) and a core-owned audio-consumer registration/
  binding/enable/disable API (`gdi_audio.h`, display ops version 5).
- `igfx_edid` parses CEA audio data blocks/SADs, speaker allocation and HDMI
  VSDB, and builds a CEA-861D ELD; `igfx` reads base EDID plus the first CEA
  extension, stores per-connector ELD/audio state, clears it on disconnect and
  programs GPU audio registers behind `bringup_audio=1`.
- `igfx` has not been exercised through a real bound consumer in `audiohd`;
  the current selftest calls the locked register helper directly.
- `igfx` does not own HDA controller DMA or codec access, and `audiohd` must
  not take ownership of GPU display registers.

## Does HDMI audio require a new kernel module?

A **coordination bridge is required**, but a new kernel module is not strictly
required.

### Option A: existing modules plus a core-owned display-audio interface

- Extend `gdi` core with a narrow core-owned display-audio coordination
  object/API (implemented).
- Extend `igfx` to expose its display-audio endpoint and GPU audio enable/
  disable callbacks (implemented).
- Extend `audiohd` to recognize Intel display audio codecs, expose HDMI sinks
  and optionally bind to the GDI display-audio endpoint for ELD and GPU-side
  configuration (remaining).
- Keep `audiohd` functional without `gdi` when no graphics display-audio
  provider is present (no hard dependency for non-graphics systems).

This avoids a third module while keeping cross-role work in a core-owned
object, respecting the rule against provider-to-provider LDI and keeping
hardware ownership with the existing PCI drivers.

### Option B: dedicated bridge module

A separate module (for example a `gfx_audio`/`gdi_audio` coordination module)
could own the display-audio binding and mediate between the display provider
and `audiohd`. This may be attractive for strict optional module isolation and
no `gdi` symbol dependency in generic `audiohd`, but adds another module
lifecycle, dependency chain and withdrawal surface. It would still not own HDA
DMA or GPU MMIO; it would only broker callbacks and references.

### Options to avoid

- Do not create a second HDA/audio driver in `igfx` or `gdi` that duplicates
  `audiohd` controller DMA or codec access.
- Do not let `igfx` and `audiohd` call each other's private functions or use
  LDI for internal provider-to-provider transport.
- Do not hard-require `gdi` for generic `audiohd` operation on systems without
  the graphics framework.

## Implemented display-side contract

- `gdi` display-audio query: fixed-width ELD blob plus summary fields (SAD
  count, speaker mask, max channels, sample-rate mask and format mask), with
  core validation of ELD version/baseline length/SAD count/summary consistency
  and pinned errors (`ENOTTY` wrong node, `ENOENT` unknown connector,
  `ENOTSUP` absent support, `EINVAL`/`EIO` malformed request/provider output).
- `gdi` audio consumer API: consumer register/unregister, endpoint bind/unbind,
  enable/disable, endpoint add/update/remove callbacks, exclusive binding,
  ELD/config validation, provider failure state preservation, idempotent
  disable, unbind-while-enabled `EBUSY` and unregister auto-disable.
- `igfx`/`igfx` display side: base EDID plus first CEA extension parsing into a
  CEA-861D ELD; per-connector state refreshed on hotplug; opt-in GPU audio
  register programming (`HSW_AUD_PIN_ELD_CP_VLD`, `HSW_AUD_CFG_A`,
  `HSW_AUD_M_CTS_ENABLE_A`) requiring active scanout, connected active
  connector and valid ELD; display commit rejected while audio is active;
  snapshot/restore/rollback covers audio registers.
- Synthetic `vgfx` runs an attach-time consumer self-test; `igfx` has a
  one-shot `bringup_audio_selftest=1` register probe. Neither is HDMI playback
  evidence.

Detailed API shapes and file locations are in
`docs/gfx/igfx-hdmi-audio-audiohd-handoff.md`.

## Remaining work

1. **`audiohd` consumer implementation in `illumos-gate`:** optional GDI
   dependency, endpoint-to-codec/pin mapping, Intel HDMI codec `0x8086280b`
   support, per-pin HDMI PCM sink(s), ELD/jack handling, HDA DMA, audio DIP
   infoframe and stream lifecycle.
2. **Playback validation:** real HDMI audio on the connected sink, `/dev/sound`
   enumeration, analog coexistence, mode change/disable/reset, hotplug
   disconnect/reconnect, endpoint update and withdrawal.
3. **`igfx` follow-up:** optional test-only bound GDI consumer on the real
   `igfx` endpoint; audio clock/power sequencing beyond active-scanout path
   (codec wake override, audio power domain reference management, DP audio);
   later CEA extension blocks for audio SADs; ELD audio sync delay/port-ID/HDP
   fields if needed.
4. **Scope expansion:** DP audio, multichannel/HBR/AC-3, suspend/resume and
   broader display modes after stereo LPCM HDMI playback is proven.

## Open questions

- Should `audiohd` expose one HDMI sink per connector/pin, or a selectable
  digital sink with jack/ELD reporting? Linux exposes per-pin PCM devices; the
  illumos audio framework may need a clear mapping.
- What is the right optional `audiohd`→`gdi` binding mechanism: direct optional
  symbol binding, `ddi_modopen`/`ddi_modsym`, or a small optional bridge module?
- Exact ordering of GDI `enable` vs HDA codec/stream configuration and handling
  of partial failures.
- Whether to populate/use ELD audio sync delay, port ID/HDP fields and hardware
  ELD buffer vs the GDI component-style ELD path.
- Initial scope is likely stereo LPCM 48 kHz on the selected HDMIB connector;
  multichannel/HBR/AC-3/DP audio and suspend/resume remain later work.

## Recommendation

Continue with **Option A**: the core-owned display-audio endpoint and consumer
contract plus `igfx` endpoint/register programming are implemented; add the
optional `audiohd` consumer and Intel HDMI codec/pin/DMA support in
`illumos-gate`. Defer a separate bridge module unless the optional-GDI
dependency or module lifecycle proves unworkable.
