# Gfx runtime tests

These tests require illumos with the in-tree `gfx` and `gdi` modules loaded
plus the test-only synthetic `vgfx`/`vgfxd`/`vgfxa` providers, which
`run-tests.sh` builds from the source tree and loads temporarily (they are
not installed or packaged). Cross-compilation is not runtime evidence.

## Running

Build and run the full suite with repository-root script:

```sh
./run-tests.sh [/dev/gfx/display0 /dev/gfx/render0]
```

This builds the tree, loads modules when privileged, sets proto-area runtime
linker paths and runs all synthetic tests. If `/dev/gfx` nodes already exist,
module reloading may be skipped; ensure the loaded modules match the current
build.

The `--igfx` flag runs the same build/module/synthetic-suite path, then
temporarily binds the Intel `igfx` driver with `bringup_selftest=1`,
`bringup_provider=1`, `bringup_display=1`, `bringup_hotplug=1`,
`bringup_audio=1`, `bringup_audio_selftest=1` and `bringup_fault_inject=1`.
It runs the synthetic suite plus the hardware `igfx` tests
(`gate_f_igfx_provider`, `gate_f_igfx_job`, `gate_f_igfx_cancel`,
`gate_f_igfx_gpuvm`, `gate_f_igfx_gpuvm_matrix`, `gate_f_igfx_fault_matrix`,
`gate_f_igfx_lifecycle`, `gate_f_igfx_isolation`, `gate_f_igfx_conformance`,
`gate_f_igfx_command`, `gate_f_igfx_security`, `gate_f_igfx_display`,
`gate_f_igfx_display_full`, `gate_f_igfx_display_features`,
`gate_f_igfx_display_stress`, `gate_f_igfx_modes`, `gate_f_igfx_audio`,
`gate_f_igfx_modeset`, `gate_f_igfx_hotplug`, `gate_f_igfx_scanout`,
`gate_f_igfx_recovery`, `gate_f_igfx_fault_scanout`,
`gate_f_igfx_reset_stress`, `gate_f_igfx_soak` and `gate_f_igfx_combined`)
on the attached render/display nodes. When root or `pfexec` authority is
available, test binaries are run through it so tests that drop privileges
exercise the real unprivileged credential boundary. It removes the temporary PCI alias immediately after
attach and cleans up the `igfx` module, config, alias, `path_to_inst` entry and
test binaries on exit. The run repeats a full combined lifecycle and live
withdrawal, then performs a display-only attach (`bringup_display=1` plus
`bringup_hotplug=1`) and verifies no render node is published.

`--zones` creates a temporary non-global zone, exposes the `gfx` device nodes
to it, and runs `gate_e_zone` against the synthetic provider; combined with
`--igfx` it runs against both synthetic and `igfx` providers during the first
full cycle. `--igfx-zones-only` attaches `igfx` and runs only the cross-zone
test for both providers. It requires root/`pfexec` authority,
`zonecfg`/`zoneadm`, and a native zone template (default `TRIBsparse`; override
with `GFX_ZONE_TEMPLATE`, `GFX_ZONE_PARENT`, or `GFX_ZONE_STATE=ready`). The
temporary zone is halted, uninstalled, deleted, and its zonepath removed on
exit.

`--igfx-firmware` temporarily installs the vendored GuC/HuC/DMC images under
`/kernel/firmware/igfx` and runs negative-image attach cases (missing GuC/HuC,
truncated header/payload, wrong CSS version, oversized image, malformed CSS
header) verifying fail-closed attach with no device bound, then attaches
`igfx` with `bringup_firmware=1` only for two positive attach/detach cycles
(verifying the load log and bound device) and cleans up.
`IGFX_BRINGUP_FIRMWARE=1` adds `bringup_firmware=1` to the full/display-only
`--igfx` cycles and verifies firmware load, no firmware failures, and that
accelerator engine resets keep GuC/HuC health verified.
`--igfx-power` (or `IGFX_BRINGUP_POWER=1`) runs the full `--igfx` suite with
`bringup_power=1` and installs the DMC image, verifying the power probe, DMC
load, RC6 control set and absence of power failures across full, repeated-full
and display-only cycles.  This mode passed hardware validation (`rc=0`); RC6
residency was not observed on the test host and suspend/resume is not part of
this mode.

`--igfx-hotplug-wait [seconds]` attaches `igfx` display-only and runs the
operator physical disconnect/reconnect test. `--igfx-visual` attaches `igfx`
display-only and runs the operator-driven visual/console observation phases
(`preferred`, `alternate`, `disabled`, `reset-active`, `reset-done`, `unload`)
using ready/advance files so an operator can inspect the physical display and
confirm console restoration.
It requires root or `pfexec` authority and loads kernel modules/runs hardware
tests:

```sh
./run-tests.sh --igfx

# Cross-zone FD rejection test with synthetic and hardware providers:
./run-tests.sh --igfx --zones

# Targeted cross-zone test only (attaches igfx, skips other hardware tests):
./run-tests.sh --igfx-zones-only

# Operator physical hotplug check (default timeout 120s):
./run-tests.sh --igfx-hotplug-wait 120

# Operator visual/console observation phases:
./run-tests.sh --igfx-visual
```

`IGFX_DEV_PATH`, `IGFX_PCI_ALIAS`, `IGFX_RENDER_NODE`,
`IGFX_DISPLAY_NODE` and `IGFX_SOAK_CYCLES` (default 24) may override the
default device path, PCI alias, render/display node detection and soak cycle
count.

Individual tests can also be built and run after loading modules:

```sh
cd usr/src/test/os-tests/tests/gfx
make

./gate_a_fd /dev/gfx/display0 /dev/gfx/render0
./gate_c_bo /dev/gfx/display0 /dev/gfx/render0
./gate_c_withdraw /dev/gfx/display0 /dev/gfx/render0
./gate_c_fault /dev/gfx/display0 /dev/gfx/render0
./gate_c_baseline /dev/gfx/display0 /dev/gfx/render0
./gate_d_sync /dev/gfx/display0 /dev/gfx/render0
./gate_d_withdraw /dev/gfx/display0 /dev/gfx/render0
./gate_d_vm /dev/gfx/display0 /dev/gfx/render0
./gate_d_job /dev/gfx/display0 /dev/gfx/render0
./gate_d_command /dev/gfx/display0 /dev/gfx/render0
./gate_d_multi_engine /dev/gfx/display0 /dev/gfx/render0
./gate_d_hostile /dev/gfx/display0 /dev/gfx/render0
./gate_d_soak /dev/gfx/display0 /dev/gfx/render0
./gate_d_sched /dev/gfx/display0 /dev/gfx/render0
./gate_d_race /dev/gfx/display0 /dev/gfx/render0
./gate_e_display /dev/gfx/display0 /dev/gfx/render0
./gate_e_split /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/display1 /dev/gfx/render1
./gate_e_leases /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/display1
./gate_e_authority /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/render1
./gate_h_role_state /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/display1 /dev/gfx/render1
./gate_h_suspend vgfx /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/display1 /dev/gfx/render1
./gate_h_suspend igfx /dev/gfx/display0 /dev/gfx/render0
./gate_h_suspend igfx-display /dev/gfx/display0
./gate_h_console /dev/gfx/display0
./gate_h_console_fault /dev/gfx/display0
```

`gate_h_role_state` verifies the core provider role-state/status contract on
synthetic providers: independent display and accelerator role states, status
ioctl validation, wedged-role job/commit admission failure, failed-reset
wedging, successful-reset recovery counters and split-provider role isolation.
It is implemented, statically validated and synthetic runtime-validated
(`gate-h-role-state: ok online wedged reset recovered admission split`).

`gate_h_suspend` verifies independent role suspend/resume through
`gfx_role_suspend()`/`gfx_role_resume()` on combined and split synthetic
providers and on the physical `igfx` provider.  It checks malformed ioctl
rejection, idempotence, role status/reason/counter preservation, display
suspend releasing active scanout/release fences, fail-closed display commits
while suspended, accelerator job terminalization on suspend, rejection of new
work while suspended, display events, and `ENOTSUP` for unsupported shared
power combinations (suspending both `igfx` roles through the role API while
leaving the second role ONLINE).  Synthetic runs execute it as part of
`./run-tests.sh`; the dedicated hardware run uses `./run-tests.sh
--igfx-suspend` (combined plus display-only attach).  Approved runs passed
with `gate-h-suspend: ok vgfx display accel independent`,
`gate-h-suspend: ok vgfx-split display accel independent`,
`gate-h-suspend: ok igfx display accel independent` and
`gate-h-suspend: ok igfx-display display independent`.

`gate_h_console` is the normal Gate H console-recovery positive hardware test
(commit, disable and reset with restore logging checks run by the harness).
`gate_h_console_fault` is the dedicated negative hardware test: it uses a
magic scanout BO under `bringup_fault_inject=1` to inject a one-shot restore
readback failure, verifies display WEDGED with
`GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED`, fail-closed commits, FMA
`device.inval_state` and verified reset recovery. It is run only by
`run-tests.sh --igfx-console-fault` with explicit approval, recovery access
and visual console observation, never by normal `--igfx`. Both tests passed
in approved runs (`gate-h-console: ok commit disable reset restore`,
`gate-h-console-fault: ok wedged fail-closed recovered`); the negative run was
SSH-only and does not substitute for manual visual console observation.

The cross-zone test is driven by `run-tests.sh --zones` (or `--igfx --zones`)
because it requires a temporary non-global zone and zone-visible device nodes.
It is not run directly without zone setup.

`gate_h_dtrace.sh check gdi|igfx` verifies the scalar SDT probes registered
under the illumos `sdt` provider and the bounded `gdi`/`igfx` kstats.
`gate_h_dtrace.sh trace gdi|igfx <command...>` runs a command under a probe
count trace; `run-tests.sh` uses it for the synthetic and igfx cycles.  No
probe argument carries a pointer, string, BO contents or command stream.

`gate_h_mdb.sh check gdi|igfx` loads the in-tree read-only mdb module from the
proto area and runs every dcmd and walker against the live kernel.  The gdi
check runs during the synthetic cycle; the igfx check runs while igfx is
attached.  Dcmds print stable IDs/states by default and raw addresses only
with `-v`; no command writes kernel memory.  Approved runs passed with
`gate-h-mdb: ok gdi dcmds walkers` in the synthetic cycle and
`gate-h-mdb: ok gdi dcmds walkers` / `gate-h-mdb: ok igfx dcmds walkers` in
the `--igfx` hardware cycle.

`gate_h_perf` is the Gate H performance measurement harness, run by
`run-tests.sh --perf` (synthetic `vgfx`) or `run-tests.sh --igfx-perf` (live
`igfx`).  It emits per-metric latency/throughput/CPU lines and a memory/event/
queue summary; `GFX_PERF_ITERS` controls iterations.  Synthetic and hardware
results are recorded separately in `docs/gfx/performance-baselines.md`,
including the measured baselines and target-specific regression budgets.
Approved synthetic and hardware perf runs passed twice each with
`gate-h-perf: ok label=vgfx iters=100` and
`gate-h-perf: ok label=igfx iters=100`.

`gate_h_zone` runs in the temporary non-global zone created by
`run-tests.sh --zones` or `--igfx --zones`.  It verifies role-aware
`GDI_IOC_ZONE_ACCOUNTING`, total/display/accel byte/count quotas, cross-role
total quota denial, zone charge retention across export/import, global-zone
delegation quotas and zone delegation denial/binding, global/zone isolation,
and (for the synthetic `vgfx` provider) charge retention across provider
withdrawal.  Cross-zone delegation import remains covered by `gate_e_zone`.
Approved runs passed with `gate-h-zone: ok vgfx accounting quotas transfers
delegations zone withdraw` in the synthetic cycle and `gate-h-zone: ok vgfx
accounting quotas transfers delegations zone withdraw` plus `gate-h-zone: ok
igfx accounting quotas transfers delegations zone` in the `--igfx --zones`
hardware cycle.

Approved runs passed with `gate-h-dtrace: ok gdi probes kstats`,
`gate-h-dtrace: ok gdi trace fired`, `gate-h-dtrace: ok igfx probes kstats`
and `gate-h-dtrace: ok igfx trace fired`.

Accelerator hardware tests (`gate_f_igfx_provider`, `gate_f_igfx_job`,
`gate_f_igfx_cancel`, `gate_f_igfx_gpuvm`, `gate_f_igfx_gpuvm_matrix`,
`gate_f_igfx_fault_matrix`, `gate_f_igfx_lifecycle`, `gate_f_igfx_isolation`,
`gate_f_igfx_conformance`, `gate_f_igfx_command`, `gate_f_igfx_security`,
`gate_f_igfx_soak`, `gate_f_igfx_fault_scanout` and
`gate_f_igfx_reset_stress`) require an attached
`igfx` device with `bringup_provider=1`; `gate_f_igfx_security` also needs the
display node for wrong-node checks; `gate_f_igfx_gpuvm` and
`gate_f_igfx_gpuvm_matrix` also require `bringup_fault_inject=1`. Display tests require `bringup_display=1` (combined
also requires `bringup_provider=1`); modeset, hotplug, scanout, recovery and
combined tests require an active HDMIB/DDI B/transcoder A path, and hotplug
polling requires `bringup_hotplug=1`. `run-tests.sh --igfx` enables these
properties. Tests can also be run individually by passing their render or
display node explicitly:

```sh
./gate_f_igfx_provider /dev/gfx/render0
./gate_f_igfx_job /dev/gfx/render0
./gate_f_igfx_cancel /dev/gfx/render0
./gate_f_igfx_gpuvm /dev/gfx/render0
./gate_f_igfx_gpuvm_matrix /dev/gfx/render0
./gate_f_igfx_fault_matrix /dev/gfx/render0
./gate_f_igfx_isolation /dev/gfx/render0
./gate_f_igfx_lifecycle /dev/gfx/render0
./gate_f_igfx_conformance /dev/gfx/render0
./gate_f_igfx_concurrent /dev/gfx/render0
./gate_f_igfx_command /dev/gfx/render0
./gate_f_igfx_status /dev/gfx/render0 /dev/gfx/display0
./gate_f_igfx_security /dev/gfx/display0 /dev/gfx/render0
./gate_f_igfx_soak /dev/gfx/render0 24
./gate_f_igfx_reset_stress /dev/gfx/render0
./gate_f_igfx_display /dev/gfx/display0
./gate_f_igfx_display_full /dev/gfx/display0
./gate_f_igfx_display_stress /dev/gfx/display0
./gate_f_igfx_display_features /dev/gfx/display0
./gate_f_igfx_modes /dev/gfx/display0
./gate_f_igfx_audio /dev/gfx/display0
./gate_f_igfx_modeset /dev/gfx/display0
./gate_f_igfx_hotplug /dev/gfx/display0
./gate_f_igfx_scanout /dev/gfx/display0
./gate_f_igfx_recovery /dev/gfx/display0
./gate_f_igfx_fault_scanout /dev/gfx/display0 /dev/gfx/render0
./gate_f_igfx_combined /dev/gfx/display0 /dev/gfx/render0
```

The modeset test selects two explicit EDID modes through `gdps_mode_id`,
validates mode/timing/layout rejection, switches preferred -> alternate ->
preferred and checks replacement/disable release fences. Passing a hold
seconds argument (`gate_f_igfx_modeset <display> <seconds>`) holds the final
preferred mode for manual local-display observation. The hotplug test checks
topology/modes/event framing by default; `gate_f_igfx_hotplug <display>
--wait [seconds]` holds an active scanout, prompts for the operator to unplug
the selected connector, verifies `CONNECTOR_CHANGED`, `SCANOUT_RELEASE` and
`DISPLAY_LOST` events, release-fence signaling, owner scanout loss, topology
disconnect, mode clearing and commit rejection, then prompts for reconnect,
verifies restored modes and commits a fresh scanout. `run-tests.sh
--igfx-hotplug-wait [seconds]` wraps this setup/cleanup flow.
The recovery test
verifies disable, reset and power-off restoration of the captured firmware
display state (GGTT PTE and register readback are checked by the igfx
provider). Passing a ready-file path as a second argument leaves
scanout active for the harness to detach/unload igfx and waits for the core
release fence; `run-tests.sh --igfx` uses that mode and requires a successful
`display restore ok` kernel log with no restore failure. Visual console/panel
observation is a separate manual check; SSH-only runs do not prove panel
output.

The tests are not installed by the package.

## Coverage

### Gate A exported FDs

`gate_a_fd` covers real BO export plus fence/lease descriptor export, atomic
`FD_CLOEXEC`, canonical identity across `dup`/`fork`, cross-node import and
imported-handle destruction.

### Gate C storage, mapping and sharing

`gate_c_bo` covers BO create/query/destroy, canonical identity, zero-filled
storage, bounded allocation, `devmap` mappings, inheritance/partial unmap,
export/import in both directions, aliases, incompatible attachments, FD
exhaustion, copyout rollback and exporter exit.

### Gate C withdrawal and synthetic scanout/job references

`gate_c_withdraw` covers provider withdrawal while a BO is mapped and pinned by
synthetic scanout and job references. It checks quarantined mapping access,
`ENXIO` for new operations, quarantined query/detach/destroy/unmap, provider
module reload while objects remain pinned, and mapping survival across detach
and handle close.

Synthetic flags are Gate C stand-ins; first-class scanout and job objects are
Gate D/E work.

### Gate C constraints and failure injection

`gate_c_fault` covers address, segment and IOMMU constraints plus deterministic
allocation, attachment and mapping failure rollback. The devmap layer reports
mapping constraint/failure cases to userspace as `ENXIO`.

### Gate C accounting baseline

`gate_c_baseline` uses `GDI_IOC_BO_ACCOUNTING` to verify global, per-client and
per-domain counters increment correctly, remain charged while each reference is
alive, return to baseline after all references drop, and allow a subsequent
full client-limit allocation.

### Gate D synchronization

`gate_d_sync` covers core-owned completion fences, binary sync objects and
timelines: unforgeable completion fences (`EACCES` on userspace signal, error
and reset), delayed and out-of-order completion, wait-any index reporting,
wait-all, non-blocking probes (`ETIME`), timeouts, interruption (`EINTR`),
wait-before-signal, error propagation (`EIO`), timeline monotonicity, rights
enforcement, malformed requests, canonical identity across nodes, `poll(2)` on
exported fence descriptors, and both cross-role flows
(render-completion-to-display-wait and display-release-to-accelerator-wait).
Delayed completion uses the Gate D controlled test source
(`GDI_SYNC_FLAG_TEST_DELAYED`), not hardware execution.

`gate_d_withdraw` covers provider-death terminalization: withdrawing the
synthetic provider errors fences and jobs bound to that role (including a
delayed provider-dispatched job whose timer is drained), a blocked fence
or job-fence waiter returns `EIO`, a poll waiter sees `POLLERR`, the
quarantined fence reports `ERROR` status, an active job reports `ERROR` while
its VM binding and BO storage stay pinned, new mutations on the withdrawn role
fail `ENXIO`, and the provider module reloads while the quarantined objects
are still live.

### Gate D VM transactions

`gate_d_vm` covers accelerator VM create/query/destroy, bind/replace/unbind,
VA range and alignment validation, rights, overlap (`EEXIST`), missing unbind
(`ENOENT`), mapping limits (`ENOSPC`), aliased BOs, VA reuse after unbind,
display-node rejection (`ENOTTY`), VM binding pinning BO storage until final
release, open-close cleanup, and concurrent bind/unbind contention from two
processes.

### Gate E display ownership and commits

`gate_e_display` covers display topology snapshots, display-audio capability
query validation via the synthetic provider (including wrong-node, invalid
connector and malformed-request rejection), exclusive ownership,
explicit revocation/handoff, owner-close release, wrong-node rejection,
validate-only commits, layout/format/domain rejection, renderer-to-display
fence input, display-release-to-accelerator-wait output, blocking commit
dependency waits and timeouts, controlled failure after programming begins,
failed and successful display reset, power-off storage survival, event framing
and poll behavior, and bounded event-queue overflow recovery. Controlled
`TEST_DELAYED`/`TEST_FAIL`/`TEST_STUCK` display flags are synthetic and are
not hardware evidence.

The synthetic `vgfx` display provider also runs an attach-time audio-consumer
self-test through the core binding API: consumer register/duplicate rejection,
endpoint notification, bind/invalid-bind, configuration validation,
enable/disable provider callbacks, controlled enable/disable failure
preservation, idempotent disable, unbind-while-enabled rejection and
unregister-while-enabled auto-disable.  A module attach failure indicates the
core audio-consumer contract regressed.

### Gate E split-provider topology

`gate_e_split` runs against combined `vgfx` (`display0`/`render0`) and separate
`vgfxd`/`vgfxa` (`display1`/`render1`) providers. It covers provider identity
and role separation, display-local/accelerator-local/core memory-domain
mismatch rejection and allocation directions, software rendering with the
accelerator module unloaded, headless accelerator operation with the display
module unloaded, both provider attach orders through module reload, display
scanout surviving accelerator reset and withdrawal, renderer storage surviving
display withdrawal, independent provider reload, and concurrent commit and
ownership-revocation stress. The test unloads and reloads `vgfxd`/`vgfxa` and
therefore needs the same privilege and paused-syseventd environment as the
withdrawal tests.

### Gate E render delegation and privileged controls

`gate_e_authority` covers wrong-node rejection, delegation capability
validation, high-priority queue elevation and accelerator reset capability
checks, delegation export/import within one accelerator provider, cross-provider
and display-node rejection, revocation preserving base render access,
creator-close revocation, per-client admission limits, and provider-withdrawal
revocation/reload. `gate_e_zone` (driven by `run-tests.sh --zones`) covers
cross-zone FD rejection: BO, fence, display lease and accelerator delegation
exports from the global zone fail `EACCES` when imported from inside a
non-global zone, failed imports leave no handles, same-zone imports still
succeed afterward, and zone-local display/render operations remain usable.

### Gate E display leases

`gate_e_leases` covers owner-only lease creation, lease FD export/import,
wrong-node and cross-provider rejection, lease-mediated ownership handoff,
revocation terminalizing pending/active commits and releasing scanout,
revocation while the lessee is not owner, creator-death revocation, lessee
close preserving an active lease, display-provider withdrawal revocation and
scanout release, per-client lease admission limits, and storage accounting
baseline.

### Gate E full display contract

`gate_e_display_full` exercises the capability-driven full display contract:
topology with multiple connectors, encoders, heads and planes; full mode
queries including HDR/VRR mode flags; atomic multi-plane commits with
scaling, rotation, alpha and z-order; multi-head commits with distinct planes
and shared release-fence semantics; extended formats and 10-bit YCbCr 4:2:0;
HDR static metadata and VRR head properties; malformed-header, wrong-node,
invalid-mode, unsupported-format, scaling-limit, invalid-rotation,
plane/head-mask and VRR-range negative cases. It uses the synthetic `vgfx`
provider and is run as part of the default synthetic suite.

### Gate D reset and concurrency races

`gate_d_race` covers provider-certified completion after reset (late
completion is ignored), concurrent job submission and reset from multiple
processes (including a shared queue), concurrent VM bind/unbind and reset, and
queue destruction racing with submission; it verifies all accepted work
reaches a terminal state and accounting returns to baseline.

### Gate F igfx EDID/ELD parser

`gate_f_igfx_edid` compiles the in-tree `igfx_edid.c` parser directly and
exercises synthetic base EDID plus CEA extension data: monitor-name extraction,
audio data block SADs, speaker allocation, HDMI VSDB AI flag, CEA-861D ELD
header/length/SAD layout, base-only and no-audio extensions, bad checksums and
invalid-argument rejection. It requires no kernel modules or hardware and runs
as part of the synthetic suite.

### Gate F igfx firmware parser

`gate_f_igfx_firmware` compiles the in-tree `igfx_firmware.c` parser and
WOPCM layout helper directly and exercises synthetic GuC/HuC CSS headers:
header/component size validation, uCode/RSA/upload-size calculation, version
and submission-version extraction, malformed/truncated/oversized rejection,
and Gen9 WOPCM partition/limit checks. It also covers synthetic DMC CSS,
package and header v1 parsing, MMIO range checks, truncation and version
matching. It requires no kernel modules, firmware files or hardware and runs
as part of the synthetic suite.
The opt-in `bringup_firmware=1` property makes `igfx_attach()` load and
validate the pinned vendored images, compute/program the Gen9 WOPCM layout,
upload HuC/GuC, start GuC and authenticate HuC; it is not enabled by
`--igfx`, and is documented in `docs/gfx/igfx-firmware.md`. The firmware is
installed under `kernel/firmware/igfx` and covered by
`THIRDPARTYLICENSE.i915`. Hardware runtime validation passed: the seven
negative-image attach cases all fail closed with the expected errors and no
bound device, and both positive attach cycles log `igfx: firmware load ok
guc_status=0x8002f0ec huc_status=0x6080` (GuC ready, HuC verified). The full
suite with `IGFX_BRINGUP_FIRMWARE=1` passed 41 accelerator resets with 59
verified post-reset GuC/HuC health checks and zero degraded events.

### Gate F igfx display-audio capability query

`gate_f_igfx_audio` queries `GDI_IOC_DISPLAY_AUDIO` for every connector,
validates the fixed-width response and ELD header/summary fields, requires a
connected HDMI/DisplayPort connector to report a valid ELD with at least one
SAD, and checks invalid-connector and malformed-header rejection. With
`bringup_audio=1` and `bringup_audio_selftest=1`, the first successful scanout
commit runs a one-shot 48 kHz stereo GPU audio-register enable/disable probe
and logs `igfx: audio selftest ok count=...`; the harness checks
`/var/adm/messages` baseline counts for selftest success/failure. This is
display-side query and register-bring-up evidence only; it does not open an
audio device or prove HDMI playback. Requires hardware and
`bringup_display=1`.

### Gate F igfx EDID mode discovery

`gate_f_igfx_modes` queries the display-provider mode list through
`GDI_IOC_DISPLAY_MODES` for every connector, validates explicit timing fields
and flags, requires at least one connected connector to expose a preferred
EDID detailed timing, and checks invalid-connector, malformed-header and
wrong-node rejection. `igfx` parses base-block detailed timings, CEA-861/CTA
VICs, standard-timing table entries, DisplayID type I detailed timings and
HDMI/CEA capability blocks (deep color, YCbCr, HDR static metadata,
SCDC/HDMI 2.0 and VRR) into a bounded mode/capability list.

### Gate F igfx scanout recovery

`gate_f_igfx_recovery` covers disable, reset and power-off restoration of the
captured firmware display state, release-fence signaling and owner state after
each transition, repeated enable/disable cycles, replacement failure rollback
using controlled `GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL` injection, and display BO
accounting baseline after all objects are released. In live-withdrawal mode,
it leaves scanout active while the harness detaches/unloads `igfx`. The
provider restores changed display registers and verifies GGTT PTE/register
readback, logging `igfx: display restore ok` or a mismatch warning; a failed
restore keeps scanout pinned and returns `EIO` for disable/reset/power-off.
Visual console/panel output remains a manual observation.

### Gate F igfx combined display + accelerator lifecycle

`gate_f_igfx_combined` exercises the combined `igfx` provider through separate
display and render opens: role identity and wrong-node rejection, render-owned
BO used for display scanout and display-owned BO used for an accelerator job,
concurrent scanout and GPU work, render-completion-to-display-commit and
scanout-release-to-job fence chains, display reset with pending accelerator
work, accelerator reset preserving active scanout (including failed reset),
display owner close while scanout and a pending job are held, and final BO
accounting baseline. `--withdraw <ready-file>` holds active scanout and a
pending job while the harness unloads `igfx` and verifies release-fence
signaling and `EIO` job terminalization. Requires `bringup_provider=1` and
`bringup_display=1`.

### Gate F igfx visual/console observation

`gate_f_igfx_visual` is an operator-driven manual observation helper. It holds
preferred and alternate EDID modes with distinct solid colors, disables and
resets scanout for console-restoration checks, and finally holds active
scanout for live unload while using ready/advance files to pause between
phases. It is not an automated visual pass: the operator must observe the
physical display and report the result. `run-tests.sh --igfx-visual` wraps
attach, phase coordination and cleanup.

### Gate F igfx provider registration

`gate_f_igfx_provider` covers the registered accelerator role: render-node
identity, fixed-engine discovery (`igfx-bcs0`, `igfx-rcs0`, `igfx-vcs0` and
`igfx-vecs0`), accelerator-owned system-memory BO accounting, queue lifecycle
and fail-closed no-BO job submission. Requires hardware and
`bringup_provider=1`; it does not test the internal blitter selftest.

### Gate F igfx display provider

`gate_f_igfx_display` checks display-node identity and wrong-node rejection,
queries the VBT-derived connector/head/plane topology, and exercises owner
acquire/release plus power-off/on, disable and reset callbacks. The provider
exposes VBT-derived connectors, encoders, heads and primary/sprite/cursor
planes with capability-gated validation; unsupported combinations fail closed.
Requires hardware and `bringup_display=1`.

### Gate F igfx full display contract and features

`gate_f_igfx_display_full` queries `GDI_IOC_DISPLAY_TOPOLOGY` and
`GDI_IOC_DISPLAY_MODES`, validates the VBT-derived connector/encoder/head/plane
graph (three planes per head) and mode list, rejects an invalid mode id,
unsupported format and scaling/mode mismatch, then performs a primary-plane
commit on a dynamically selected HDMI connector/DDI and verifies completion,
active scanout, release-fence signaling and disable.
`gate_f_igfx_display_features` exercises overlay/cursor multi-plane commits,
scaling, alpha/z-order, 10-bit format validation, and VRR/HDR capability
gating. Both require hardware and `bringup_display=1`. These are
commit/register/lifecycle checks; expanded sink-dependent features remain
unvalidated without suitable sinks.

### Gate F igfx display lifecycle stress and observability

`gate_f_igfx_display_stress` exercises repeated modeset/disable, power-off/on
and reset cycles, lease-mediated ownership handoff with active scanout followed
by creator revocation, owner close with active scanout, event queue overflow
and recovery, fail-closed unsupported-format/connector checks, controlled
failed-commit completion, and `GDI_IOC_DISPLAY_STATS` counters through
`gfx_display_stats()`. Requires hardware and `bringup_display=1`.

### Gate F igfx BO job execution

`gate_f_igfx_job` maps a core system-memory BO, submits `igfx` jobs with
different CPU-provided patterns, waits on the core completion fence and
verifies GPU-written values by CPU readback. It covers missing/oversized-BO
fail-closed behavior, persistent per-VM PPGTT mappings (multiple mappings
across 2 MiB regions, a 2-page mapping crossing a 2 MiB boundary, overlapping
replace, unbind/VA reuse, read-only mapping rejection, unmap while a dependent
job is pending), aliased mappings, oversized provider mapping rollback,
independent multi-VM lifecycle, VM handle destruction with a pending job, and
role-scoped reset (delegation check, simulated failed reset retaining jobs and
wedging the role, successful reset terminalizing jobs and allowing recovery).
Requires hardware and `bringup_provider=1`.

### Gate F igfx accelerator isolation and fault containment

`gate_f_igfx_isolation` exercises four persistent VMs mapping distinct BOs at
the same VA over concurrent job rounds, verifies a BO aliased into a second VM
does not corrupt that VM's own BO, injects a controlled engine fault via
`GDI_JOB_FLAG_TEST_FAULT` and verifies only that job fails before a normal job
succeeds, destroys a pending job handle while retaining completion/storage,
and runs a job from an unprivileged child process through the provider's
`GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT` path. Requires hardware and
`bringup_provider=1`.

### Gate F igfx accelerator hardening

`gate_f_igfx_cancel` covers explicit active stuck-job cancellation, job
timeout, failed-reset wedging, wedged-role submission rejection, successful
reset recovery and post-recovery execution. `gate_f_igfx_gpuvm` covers
independent processes mapping BOs at the same VA, cross-open handle rejection,
read-only mapping rejection, active mapping mutation `EBUSY`, VM handle
teardown with an active job, controlled provider allocation-failure rollback
and per-client VM limits. `gate_f_igfx_fault_scanout` verifies injected engine
faults, timeouts, wedged rejection and reset recovery do not disturb active
scanout and that a fresh scanout commit succeeds afterward.
`gate_f_igfx_reset_stress` runs repeated fault/timeout/reset cycles, concurrent
client jobs during reset, and open-close with an active stuck job. Synthetic
`gate_d_job_cancel` covers pending/active/stuck cancel, timeout, terminal
cancel rejection and mapping replacement at the mapping limit. The hardware
tests require `bringup_provider=1`; `gate_f_igfx_gpuvm` also requires
`bringup_fault_inject=1`; `gate_f_igfx_fault_scanout` also requires
`bringup_display=1`.


### Gate D accelerator limits and lifecycle hardening

`gate_d_limits` exercises per-client sync/VM/queue/job admission limits, stale
handle rejection after destroy, invalid test-flag combinations, and provider
submit failure (`GDI_JOB_FLAG_TEST_SUBMIT_FAIL`) terminalizing the job and
fence with `ERROR`/`EIO`.

`gate_d_lifecycle` exercises closing a client with active jobs followed by
provider reset recovery, destroying VM/BO/dependency handles while a job is
pending, concurrent client open/job/close cycles, and BO accounting return to
baseline.

### Gate F igfx GPUVM matrix, fault matrix and lifecycle stress

`gate_f_igfx_gpuvm_matrix` requires `bringup_fault_inject=1` and covers
provider DMA and PTE allocation-failure rollback, a 9-page mapping crossing a
2 MiB PDE boundary, a high-VA mapping near the 1 GiB PPGTT limit, the per-VM
mapping limit and replace-at-limit, and cross-open/stale handle rejection.

`gate_f_igfx_fault_matrix` requires `bringup_fault_inject=1` and covers
provider submit failure, injected engine-stop failure, lost-interrupt timeout,
injected engine-reset failure, failed-reset wedging/recovery, and normal job
execution after each failure path.

`gate_f_igfx_lifecycle` covers closing a client with active/queued stuck jobs
followed by reset recovery, destroying VM/BO/dependency handles while a job is
pending, concurrent client open/job/close cycles, and BO accounting cleanup.

### Gate D/E hostile-client, conformance and soak coverage

`gate_d_hostile` covers unprivileged denial of delegation creation, accelerator
reset and elevated-priority queues while preserving base render access,
wrong-node ioctls, malformed request sweeps, cross-open/foreign handles,
restricted BO/delegation handle rights and re-export denial, and revocation of
an imported delegation's capabilities. `gate_e_leases` also checks restricted
lease handle export/import rights. `gate_d_soak` runs repeated normal, fault,
timeout and cancel jobs with VM mapping churn and BO accounting cleanup.

`gate_f_igfx_security` exercises the same credential boundary on hardware,
including unprivileged base submission, delegation creation/reset denial,
wrong-node and malformed ioctl rejection, cross-open handles, restricted
BO/delegation rights, read-only mapping job failure and imported delegation
reset capability revocation. `gate_f_igfx_conformance` covers all four fixed
engine descriptors (`igfx-bcs0`, `igfx-rcs0`, `igfx-vcs0`, `igfx-vecs0`),
queue validation/depth admission, GGTT and PPGTT job paths, token
idempotency, terminal cancel, missing-BO/unmapped-VM failures, malformed
descriptors and stale handles. `gate_f_igfx_engines` covers per-engine queue
creation/query, GGTT and PPGTT jobs on every engine, and per-engine
cancel/timeout/fault reset recovery with normal execution afterwards; all
four engines are hardware runtime-validated
(`gate-f-igfx-engines: ok bcs rcs vcs vecs queue ggtt ppgtt cancel timeout
fault reset`). `gate_d_multi_engine` covers simultaneous four-engine active
dispatch, independent progress/cancellation, per-engine queue depth admission
and cross-engine dependencies. `gate_f_igfx_concurrent` covers all four
engines active simultaneously, per-engine cancel/timeout/fault-reset
isolation while another engine remains active, provider-wide reset and
close/reopen reset with four active jobs, and concurrent validated command
jobs; both concurrency tests are hardware runtime-validated
(`gate-f-igfx-concurrent: ok active cancel timeout fault reset command`).
`gate_d_command` covers the synthetic command-submission contract
(capability, valid command job, token retry, descriptor/mapping validation,
provider rejection and dependency/cancel lifecycle).
`gate_f_igfx_command` covers all four engines executing a validated command
buffer store into the caller's VM and fail-closed rejection of invalid,
out-of-VM, read-only and unmapped command submissions; it passed hardware
runtime validation (`gate-f-igfx-command: ok bcs rcs vcs vecs store reject
readonly unmapped`).
`gate_f_igfx_soak` runs a configurable
mix of normal jobs, injected faults, timeouts, cancels, explicit resets and VM
mapping churn.

An approved `./run-tests.sh --igfx` runtime validation run for the follow-on
security/conformance/soak pass passed with
`gate-d-hostile: ok unpriv rights crossopen malformed`,
`gate-d-soak: ok cycles=64 jobs=64 faults=12 timeouts=9 cancels=7 remaps=9`,
`gate-f-igfx-conformance: ok engine queue ggtt ppgtt token invalid stale`,
`gate-f-igfx-security: ok unpriv delegation rights crossopen malformed reset`
and `gate-f-igfx-soak: ok cycles=24 jobs=24 faults=4 timeouts=3 cancels=2 resets=3 binds=8`,
with all existing tests passing and clean host teardown.

An approved `./run-tests.sh --igfx` runtime validation run passed with
`gate-d-limits: ok sync vm queue job submitfail stale`,
`gate-d-lifecycle: ok close pending reset clients`,
`gate-f-igfx-gpuvm-matrix: ok boundary fault limit stale`,
`gate-f-igfx-fault-matrix: ok submit stop irq reset wedged` and
`gate-f-igfx-lifecycle: ok close pending clients accounting`, with all existing
tests passing and clean host teardown.
