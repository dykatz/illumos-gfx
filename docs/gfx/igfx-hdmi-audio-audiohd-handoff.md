# igfx HDMI audio / audiohd integration handoff

## Purpose

This document hands off the display-side HDMI audio work completed in the
`illumos-gfx` repository so it can be connected to `audiohd` in
`illumos-gate`. `audiohd` is not part of this repository; no `illumos-gate`
changes are included here.

The display side is implemented and hardware-validated for the restricted
Intel Kaby Lake path. The remaining work is the `audiohd` consumer and HDA
codec/controller integration needed for actual HDMI audio playback.

Repository: `/export/home/dkatz/src/illumos/illumos-gfx`
Branch: `main`

Relevant commits:

- `842745e` — Add display-side HDMI audio capability and ELD contract
- `c71cd72` — Record display-side HDMI audio runtime validation
- `7129c2a` — Implement GDI audio consumer binding and enable/disable callbacks
- `eba1b02` — Record GDI audio consumer runtime validation
- `cc187b9` — Implement restricted igfx GPU display-audio programming
- `6f1e009` — Record igfx GPU audio register programming runtime validation

## Target hardware and current host state

- GPU: Intel HD Graphics 630, PCI `8086:5912` (`igfx` in this repository).
- HDA controller: Intel 200 Series PCH HD Audio, PCI `8086:a2f0`
  (`pci1028,7a2@1f,3`), owned by `audiohd` in `illumos-gate`.
- Codecs reported by installed `audiohd`:
  - `0x10ec0255` — Realtek analog codec
  - `0x8086280b` — Intel display/HDMI audio codec
- `audiohd` currently reports the Intel HDMI codec as
  `Unknown HD codec: 0x8086280b` and exposes one controller-wide duplex device
  (`audiohd#0 onboard1`) with the existing analog path.
- Display under test: Samsung T24C550 over HDMIB/DDI B/transcoder A.
  EDID audio capability reports one SAD and a 32-byte ELD.
- Restricted display path only: HDMIB, DDI B, transcoder A, 8 bpc progressive
  HDMI, modes `1920x1080@60` and `1366x768@60`.

## What is implemented in illumos-gfx

### GDI display-audio endpoint query

Files:

- `usr/src/uts/common/sys/gdi/gdi_display.h`
- `usr/src/uts/common/sys/gdi/gdi_display_provider.h`
- `usr/src/uts/common/io/gdi/gdi.c`
- `usr/src/lib/libgfx/common/{libgfx.h,gfx.c,mapfile-vers}`

Contract:

- `GDI_DISPLAY_AUDIO_VERSION` (`1`)
- `GDI_DISPLAY_AUDIO_ELD_MAX` (`96` bytes)
- `gdi_display_audio_desc_t`: ELD bytes plus parsed summary:
  - flags: `GDI_DISPLAY_AUDIO_FLAG_PRESENT`,
    `GDI_DISPLAY_AUDIO_FLAG_ELD_VALID`
  - ELD size, SAD count, speaker mask, max channels, sample-rate mask,
    CEA audio format mask
- UAPI query: `GDI_IOC_DISPLAY_AUDIO` with `gdi_ioc_display_audio_t`,
  connector ID input and the above descriptor/ELD output.
- `libgfx` wrapper: `gdi_display_audio(int fd, uint32_t connector_id,
  gdi_ioc_display_audio_t *out)`.
- Display provider callback (display ops version 5):
  `gdo_get_audio(void *priv, uint32_t connector_id,
  gdi_display_audio_desc_t *desc)`.
- Core validates ELD version/baseline length/SAD count/summary consistency,
  reserved fields and descriptor bounds.

### GDI audio consumer binding and enable/disable contract

Files:

- `usr/src/uts/common/sys/gdi/gdi_audio.h`
- `usr/src/uts/common/io/gdi/gdi.c`
- `usr/src/uts/common/io/gdi/gdi.map`
- `usr/src/uts/common/io/vgfx/vgfx.c` (synthetic self-test)

Kernel APIs exported by `misc/gdi`:

```c
int gdi_audio_consumer_register(const gdi_audio_consumer_t *);
int gdi_audio_consumer_unregister(const gdi_audio_consumer_t *);
int gdi_audio_consumer_bind(const gdi_audio_consumer_t *,
    uint64_t endpoint_id);
int gdi_audio_consumer_unbind(const gdi_audio_consumer_t *,
    uint64_t endpoint_id);
int gdi_audio_consumer_enable(const gdi_audio_consumer_t *,
    uint64_t endpoint_id, const gdi_audio_config_t *config);
int gdi_audio_consumer_disable(const gdi_audio_consumer_t *,
    uint64_t endpoint_id, uint32_t flags);
```

Consumer registration supplies:

- `gdi_audio_consumer_ops_t`:
  - `gaco_endpoint_add(priv, const gdi_audio_endpoint_t *)`
  - `gaco_endpoint_update(priv, const gdi_audio_endpoint_t *)`
  - `gaco_endpoint_remove(priv, const gdi_audio_endpoint_t *)`
- `gdi_audio_endpoint_t` contains:
  - `gae_id` opaque endpoint ID
  - `gae_provider` display provider name
  - `gae_connector_id` display connector ID
  - `gae_desc` ELD/audio summary descriptor

Enable configuration:

```c
typedef struct gdi_audio_config {
    uint32_t gac_size;
    uint32_t gac_version;
    uint32_t gac_sample_rate_hz;
    uint32_t gac_channels;
    uint32_t gac_format;
    uint32_t gac_flags;
    uint32_t gac_reserved0;
    uint32_t gac_reserved1;
} gdi_audio_config_t;
```

Currently supported by core/`igfx`:

- format `GDI_AUDIO_FORMAT_LPCM`
- sample rates 32 kHz, 44.1 kHz, 48 kHz, 88.2 kHz, 96 kHz, 176.4 kHz,
  192 kHz
- channels 1..32 (core validates against endpoint summary)
- controlled test flags `GDI_AUDIO_CONFIG_FLAG_TEST_FAIL_ENABLE` and
  `GDI_AUDIO_DISABLE_FLAG_TEST_FAIL` for synthetic contract testing only

Core lifecycle semantics:

- Display provider registration creates endpoints for connectors whose
  `gdo_get_audio` returns `PRESENT`; connector changes and provider
  withdrawal refresh/remove endpoints and notify registered consumers.
- Consumer binding is exclusive per endpoint; re-binding by the same consumer
  is idempotent; another consumer receives `EBUSY`.
- Enable validates the config against endpoint ELD summary, invokes display
  provider `gdo_audio_enable` under the core lock, and records enabled state
  only on success.
- Disable invokes display provider `gdo_audio_disable` under the core lock;
  provider failure preserves enabled state. Disabling an already-disabled
  endpoint is idempotent.
- Unbind while enabled returns `EBUSY`.
- Consumer unregister auto-disables enabled bindings and returns an error if
  disable fails, keeping the consumer registered for retry.
- Display provider withdrawal removes endpoints, best-effort disables active
  audio and notifies consumers with `gaco_endpoint_remove`.
- Consumer callbacks and provider audio callbacks are invoked with the GDI
  core lock held. They must not sleep, allocate blocking memory or call GDI
  core entry points; defer work to a taskq.

Synthetic validation:

- `vgfx` implements audio query/enable/disable callbacks and runs an
  attach-time consumer self-test covering duplicate registration, invalid
  bind, unsupported config, provider enable/disable failure preservation,
  duplicate enable, unbind-while-enabled, idempotent disable and
  unregister-while-enabled auto-disable.
- This passed an approved `./run-tests.sh --igfx` runtime validation.

### igfx display-side audio and GPU register programming

Files:

- `usr/src/uts/common/io/igfx/igfx.c`
- `usr/src/uts/common/io/igfx/igfx_reg.h`
- `usr/src/uts/common/io/igfx/igfx_edid.c`
- `usr/src/uts/common/io/igfx/igfx_edid.h`
- `usr/src/uts/common/io/igfx/igfx.conf`

Implemented:

- EDID base block plus first CEA extension read via GMBUS; CEA audio data
  block/SADs, speaker allocation and HDMI VSDB AI flag parsed into a
  CEA-861D ELD. Monitor name/manufacturer/product fields are populated.
- Per-connector ELD/audio state stored during setup and hotplug reconnect;
  cleared on disconnect; exposed via `gdo_get_audio`.
- Optional `bringup_audio=1` property gates `gdo_audio_enable`/
  `gdo_audio_disable` registration and all GPU audio register writes.
- Enable requires active restricted HDMIB scanout, connected selected
  connector and valid ELD endpoint. It programs:
  - `HSW_AUD_PIN_ELD_CP_VLD`: set `AUDIO_OUTPUT_ENABLE(TRANS_A)`, clear
    `AUDIO_ELD_VALID(TRANS_A)` (ELD is conveyed through the GDI endpoint, not
    the hardware ELD buffer)
  - `HSW_AUD_CFG_A`: clear N value/program/pixel-clock fields, program HDMI
    pixel-clock code, program N only when the 8-bpc HDMI N/CTS table matches
    (otherwise automatic N)
  - `HSW_AUD_M_CTS_ENABLE_A`: clear M value/program bits for automatic CTS/M
- Disable clears timestamps/N fields, clears ELD-valid, waits frame
  intervals and clears output enable; readback failure preserves state.
- Display register snapshot/restore and modeset rollback include
  `HSW_AUD_CFG_A`, `HSW_AUD_M_CTS_ENABLE_A` and
  `HSW_AUD_PIN_ELD_CP_VLD` when `bringup_audio=1`.
- Display commit is rejected while audio is active.
- Display disable/reset/power-off disables audio before restoring firmware
  display/audio state.
- `bringup_audio_selftest=1` runs a one-shot 48 kHz stereo enable/disable
  probe after the first successful scanout commit and logs
  `igfx: audio selftest ok count=...` or failure. It calls the locked
  register helper directly; it is not a GDI consumer-path or playback test.

Runtime validation evidence (`./run-tests.sh --igfx`, `rc=0`):

- Selftest logged `igfx: audio selftest ok count=1` in full, repeated-full
  and display-only cycles.
- HDMIB firmware audio state: `cfg=0x70fa60 mcts=0x0 pin=0x0`.
- Enable at 48 kHz stereo: `aud_cfg=0x79fa60 mcts=0x0 pin=0x4`.
- Disable restored `pin=0x0`.
- 43 successful display restores, zero restore failures/mismatches, zero
  audio readback/selftest failures, zero pipe-off timeouts, two accelerator
  resets.
- Host cleanup left only product `gfx`/`gdi` loaded, no `igfx`/`vgfx*`
  artifacts, aliases, `display@2` path entry or `/dev/gfx`.

## Important gaps and boundaries

- `igfx` enable/disable callbacks are implemented, but have not been invoked
  through a real bound GDI audio consumer. The register helper was validated
  by the internal selftest; the GDI consumer path was validated separately
  with synthetic `vgfx`.
- No `audiohd` integration exists in this repository.
- No HDA controller stream DMA, Intel HDMI codec verb setup, pin/converter
  mapping, audio DIP infoframe, ELD/jack notification or `/dev/sound` HDMI
  PCM sink exists yet.
- No actual HDMI audio playback has been validated.
- Restricted path only: one HDMIB/DDI B/transcoder A connector, 8 bpc
  progressive HDMI, LPCM only. No DP audio, scaling, scrambling, HBR/AC-3,
  multichannel beyond ELD-summary/core limits, HDR/VRR, suspend/resume or
  unprivileged audio.
- `igfx` does not write the hardware ELD buffer or set `AUDIO_ELD_VALID`;
  `audiohd` must consume the ELD supplied through the GDI endpoint (the
  same model as Linux i915 audio component conveying ELD in memory).
- ELD audio sync delay byte (offset 6), port ID/HDP bytes and audio power
  domain/codec wake override sequencing are not populated/implemented yet.
- `igfx` only reads the base EDID plus the first CEA extension block; audio
  SADs in later extension blocks are not parsed.
- The T24C550 1366x768 visual stripe artifact is still open and unrelated to
  the audio register programming; use preferred 1920x1080 for initial audio
  work until resolved.

## Work needed in illumos-gate / audiohd

1. **Decide the optional GDI dependency model for audiohd**
   - `audiohd` must remain functional on systems without `gfx`/`gdi`.
   - Preferred direction from the architecture investigation: add an optional
     GDI audio consumer binding path to `audiohd`, or use a small optional
     bridge module if `audiohd` cannot carry a `gdi` dependency cleanly.
   - Avoid hard-linking generic `audiohd` to `misc/gdi` in a way that breaks
     non-graphics systems; coordinate with illumos-gate maintainers.
   - Do not let `igfx` own HDA controller DMA or `audiohd` own GPU MMIO.

2. **Register an audio consumer and map endpoints to HDA pins/codecs**
   - Register a `gdi_audio_consumer_t` with endpoint add/update/remove
     callbacks; callbacks run under the GDI core lock and must defer work to a
     taskq.
   - Match Intel display audio endpoint(s) to the Intel HDMI HDA codec
     (`0x8086280b` and other Intel display audio IDs) and its converter/pin
     widgets.
   - The endpoint exposes display provider name and connector ID, not HDA
     pin NID; define a deterministic mapping (provider/connector to codec
     pin) and document it. Multiple GPUs/connectors and endpoint updates must
     be handled safely.

3. **Extend audiohd for Intel HDMI codec/sink support**
   - Recognize Intel HDMI codec IDs (at minimum `0x8086280b`; existing table
     only has old `0x80862802`).
   - Preserve the existing Realtek analog path; expose HDMI sink(s) separately
     rather than collapsing all codecs into one controller-wide duplex device.
   - Parse the GDI endpoint ELD/SADs and derive PCM capabilities/jack state.
   - Implement Intel HDMI converter/pin verbs, stream format/channel mapping,
     audio DIP infoframe, presence/ELD handling and HDA controller stream DMA.
   - Handle HDMI jack/unsolicited events and ELD updates from GDI endpoint
     callbacks.

4. **Bind/enable/disable and stream lifecycle**
   - On endpoint add/update, bind the endpoint with
     `gdi_audio_consumer_bind`.
   - Select a supported LPCM configuration from ELD SADs (initially stereo
     48 kHz is the safest validation case).
   - Coordinate HDA codec/stream start with `gdi_audio_consumer_enable`;
     decide and document whether GDI enable happens before or as part of HDA
     stream start. On failure, cleanly stop/rollback HDA state.
   - On stream stop/close, hotplug disconnect, endpoint removal, display
     mode change or consumer teardown, call `gdi_audio_consumer_disable`
     before unbinding; preserve state and retry if disable fails.
   - Call `gdi_audio_consumer_unbind` only when disabled.
   - On `audiohd` detach/unload, disable/unbind all endpoints and unregister
     the consumer; handle `EIO`/`EBUSY`/`ENOTSUP` without leaking bindings.

5. **Optional gfx-side follow-up before audiohd is ready**
   - Add a test-only consumer module (or another approved hook) to exercise
     `gdi_audio_consumer_register` → bind → enable → disable → unbind against
     the real `igfx` endpoint, since the current selftest calls the locked
     register helper directly.
   - Only do this if useful before audiohd integration; hardware runs require
     explicit approval and host cleanup in this repository.

## Suggested validation sequence

1. Build `audiohd` changes in illumos-gate with analog-only regression first.
2. Verify codec discovery recognizes `0x8086280b` and exposes an HDMI sink
   without disturbing the analog Realtek device.
3. With `igfx` attached using `bringup_display=1` and `bringup_audio=1` (no
   selftest required for normal consumer testing), confirm:
   - endpoint add callback sees provider `igfx...` and HDMIB connector
   - bind succeeds
   - enable at 48 kHz stereo succeeds and `igfx` logs `audio enable ... pin=0x4`
   - playback reaches the T24C550 (or another sink) and `/dev/sound` exposes
     the HDMI PCM device
   - disable logs `audio disable ... pin=0x0` and playback stops cleanly
4. Test hotplug disconnect/reconnect, mode change/disable/reset, endpoint
   update, and `audiohd`/`igfx` withdrawal while bound/enabled.
5. Check display restore logs have zero failures/mismatches and host cleanup
   leaves no test artifacts.
6. Keep restricted-path claims explicit; do not claim full `I02`/`C10` or
   broad HDMI audio support until playback, hotplug and lifecycle tests pass.

## Open design questions for illumos-gate

- Optional `audiohd`→`gdi` dependency mechanism: direct optional symbol
  binding, `ddi_modopen`/`ddi_modsym`, or a small optional bridge module.
- Connector/provider-to-HDA pin mapping and whether GDI endpoint descriptors
  need additional HDA/display topology hints.
- Exact ordering of GDI `enable` vs HDA codec/stream configuration and
  handling of partial failures.
- Whether to populate/use ELD audio sync delay, port ID/HDP fields and
  hardware ELD buffer vs the GDI component-style ELD path.
- Scope of initial audio support: likely stereo LPCM 48 kHz on the restricted
  HDMIB path; multichannel/HBR/AC-3/DP audio later.
- Audio power domain/codec wake override and suspend/resume behavior in
  `audiohd`/`igfx`.

## References

- `docs/gfx/igfx-hdmi-audio-investigation.md` — architecture investigation
- `docs/gfx/igfx-visual-handoff.md` — unrelated 1366x768 visual artifact
- `usr/src/uts/common/sys/gdi/gdi_audio.h`
- `usr/src/uts/common/sys/gdi/gdi_display.h`
- `usr/src/uts/common/sys/gdi/gdi_display_provider.h`
- `usr/src/uts/common/io/igfx/igfx.c`
- `usr/src/uts/common/io/igfx/igfx_edid.c`
- `usr/src/uts/common/io/igfx/igfx_reg.h`
- Linux v6.6 references consulted: `sound/pci/hda/patch_hdmi.c`,
  `drivers/gpu/drm/i915/display/intel_audio.c`,
  `intel_audio_regs.h`, `intel_ddi.c`, `intel_hdmi.c`,
  `drivers/gpu/drm/drm_edid.c`.
