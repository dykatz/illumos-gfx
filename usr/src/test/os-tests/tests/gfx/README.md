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
`bringup_provider=1` and `bringup_display=1` (VBT/OpRegion discovery,
restricted display-provider topology and restricted HDMIB scanout commit
path), runs `gate_f_igfx_provider`, `gate_f_igfx_job`,
`gate_f_igfx_isolation`, `gate_f_igfx_display`,
`gate_f_igfx_display_stress`, `gate_f_igfx_display_features`,
`gate_f_igfx_modes`, `gate_f_igfx_modeset`,
`gate_f_igfx_hotplug`, `gate_f_igfx_scanout`, `gate_f_igfx_recovery` and
`gate_f_igfx_combined` on the
newly attached render/display nodes, removes
the temporary PCI alias
immediately after attach, and cleans up the `igfx` module, config, alias,
`path_to_inst` entry and test binaries on exit. `--igfx-hotplug-wait
[seconds]` attaches igfx display-only and runs the operator physical
disconnect/reconnect test instead of the synthetic/non-disruptive suite. The recovery run also leaves
a scanout active while the harness detaches and unloads `igfx`, then checks
the kernel restore log for a successful display-state restore. `--igfx` then
repeats a full combined attach/lifecycle cycle and unloads igfx while active
scanout and a pending accelerator job are held, then runs a display-only
attach (`bringup_display=1` only, plus `bringup_hotplug=1`) with the display,
mode, modeset, hotplug, scanout and recovery tests and verifies no render node
is published. `--igfx-visual` attaches igfx display-only and runs the
operator-driven visual/console observation phases (`preferred`, `alternate`,
`disabled`, `reset-active`, `reset-done`, `unload`) using ready/advance files
so an operator can inspect the physical display and confirm console
restoration.
It requires root or `pfexec` authority and loads kernel modules/runs hardware
tests:

```sh
./run-tests.sh --igfx

# Operator physical hotplug check (default timeout 120s):
./run-tests.sh --igfx-hotplug-wait 120

# Operator visual/console observation phases:
./run-tests.sh --igfx-visual
```

`IGFX_DEV_PATH`, `IGFX_PCI_ALIAS`, `IGFX_RENDER_NODE` and
`IGFX_DISPLAY_NODE` may override the default device path, PCI alias and
render/display node detection.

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
./gate_d_sched /dev/gfx/display0 /dev/gfx/render0
./gate_d_race /dev/gfx/display0 /dev/gfx/render0
./gate_e_display /dev/gfx/display0 /dev/gfx/render0
./gate_e_split /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/display1 /dev/gfx/render1
./gate_e_leases /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/display1
./gate_e_authority /dev/gfx/display0 /dev/gfx/render0 /dev/gfx/render1
```

`gate_f_igfx_provider`, `gate_f_igfx_job` and `gate_f_igfx_isolation` require
an attached igfx device with `bringup_provider=1`; `gate_f_igfx_display`,
`gate_f_igfx_display_stress`,
`gate_f_igfx_display_features`, `gate_f_igfx_modes`, `gate_f_igfx_audio`, `gate_f_igfx_modeset`,
`gate_f_igfx_hotplug`, `gate_f_igfx_scanout`, `gate_f_igfx_recovery` and
`gate_f_igfx_combined` require `bringup_display=1` (combined also requires
`bringup_provider=1`), and
the modeset, hotplug, scanout, recovery and combined tests require an active
HDMIB/DDI B/transcoder A path. Hotplug polling additionally requires
`bringup_hotplug=1` (enabled by `run-tests.sh --igfx`). They are run by `./run-tests.sh --igfx`, or
individually by passing their render or display node explicitly:

```sh
./gate_f_igfx_provider /dev/gfx/render0
./gate_f_igfx_job /dev/gfx/render0
./gate_f_igfx_isolation /dev/gfx/render0
./gate_f_igfx_display /dev/gfx/display0
./gate_f_igfx_display_stress /dev/gfx/display0
./gate_f_igfx_display_features /dev/gfx/display0
./gate_f_igfx_modes /dev/gfx/display0
./gate_f_igfx_audio /dev/gfx/display0
./gate_f_igfx_modeset /dev/gfx/display0
./gate_f_igfx_hotplug /dev/gfx/display0
./gate_f_igfx_scanout /dev/gfx/display0
./gate_f_igfx_recovery /dev/gfx/display0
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
not hardware evidence. Split-provider module topologies remain future Gate E
work.

The synthetic `vgfx` display provider also runs an attach-time audio-consumer
self-test through the core binding API: consumer register/duplicate rejection,
endpoint notification, bind/invalid-bind, configuration validation,
enable/disable provider callbacks, controlled enable/disable failure
preservation, idempotent disable, unbind-while-enabled rejection and
unregister-while-enabled auto-disable.  A module attach failure indicates the
core audio-consumer contract regressed. An approved `./run-tests.sh --igfx`
run passed with the self-test executing during `vgfx`/`vgfxd` module load.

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
revocation/reload. Cross-zone FD transfer rejection is implemented in core but
is not runtime-testable from the global-zone environment.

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
provider and is run as part of the default synthetic suite. An approved
`./run-tests.sh --igfx` run passed with `gate-e-display-full: ok connectors=2
heads=2 planes=3 modes=3 commits=4`.

### Gate D reset and concurrency races

`gate_d_race` covers provider-certified completion after reset (late
completion is ignored), concurrent job submission and reset from multiple
processes (including a shared queue), concurrent VM bind/unbind and reset, and
queue destruction racing with submission; it verifies all accepted work
reaches a terminal state and accounting returns to baseline.

### Gate F igfx EDID/ELD parser

`gate_f_igfx_edid` compiles the in-tree `igfx_edid.c` parser directly and
exercises synthetic base EDID plus CEA extension data: monitor-name
descriptor extraction, audio data block SADs, speaker allocation, HDMI VSDB
AI flag, CEA-861D ELD header/length/SAD layout, base-only and no-audio
extensions, bad checksums and invalid-argument rejection. It requires no
kernel modules or hardware and is run as part of the synthetic suite.

### Gate F igfx display-audio capability query

`gate_f_igfx_audio` queries `GDI_IOC_DISPLAY_AUDIO` for every connector,
validates the fixed-width response and ELD header/summary fields, requires a
connected HDMI/DisplayPort connector to report a valid ELD with at least one
SAD, and checks invalid-connector and malformed-header rejection. This is
display-side capability/ELD evidence only; it does not open an audio device,
program GPU audio registers or prove HDMI playback. It requires hardware and
`bringup_display=1`. An approved `./run-tests.sh --igfx` run reported
`gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` in full and
display-only cycles (HDMIB log `audio=present sads=1 eld=32`). With
`bringup_audio=1` and `bringup_audio_selftest=1` enabled by `run-tests.sh`,
the first successful scanout commit runs a one-shot 48 kHz stereo GPU
audio-register enable/disable probe and logs `igfx: audio selftest ok
count=...`; this is a bring-up test hook, not playback evidence. An approved
`./run-tests.sh --igfx` run passed with `igfx: audio selftest ok count=1` in
full, repeated-full and display-only cycles.

### Gate F igfx EDID mode discovery

`gate_f_igfx_modes` queries the display-provider mode list through
`GDI_IOC_DISPLAY_MODES` for every connector, validates the explicit timing
fields and flags, requires at least one connected connector to expose a
preferred EDID detailed timing, and checks invalid-connector, malformed-header
and wrong-node rejection. The igfx provider parses EDID base-block detailed
timings, CEA-861/CTA VICs, standard-timing table entries, DisplayID type I
detailed timings and HDMI/CEA capability blocks (deep color, YCbCr, HDR
static metadata, SCDC/HDMI 2.0 and VRR) into a bounded mode/capability list.
Mode discovery is the first P0.2 step; PLL/HDMI modesetting is still pending.

### Gate F igfx scanout recovery

`gate_f_igfx_recovery` covers disable, reset and power-off restoration of the
captured firmware display state, release-fence signaling and owner state after
each transition, repeated enable/disable cycles, replacement failure rollback
using controlled `GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL` injection, and display BO
accounting baseline after all objects are released. In the live-withdrawal
mode used by `./run-tests.sh --igfx`, it leaves scanout active while the
harness detaches/unloads `igfx`. The igfx provider restores all display
registers it changed and verifies GGTT PTE and register readback, logging
`igfx: display restore ok` or a mismatch warning; a failed restore keeps
scanout pinned and returns `EIO` for disable/reset/power-off. The controlled
`TEST_FAIL` injection is a rollback-path test hook, not hardware fault
evidence. Visual console and panel output remain a manual observation and are
not proven by SSH-only testing.

### Gate F igfx combined display + accelerator lifecycle

`gate_f_igfx_combined` exercises the combined igfx provider through separate
display and render opens. It verifies role identity and wrong-node rejection,
creates a render-owned BO used for display scanout and a display-owned BO used
for an accelerator job, runs concurrent scanout and GPU work, chains a render
completion fence into a display commit dependency, chains a scanout release
fence into an accelerator job dependency, resets display with a pending
accelerator job, resets the accelerator with active scanout preserved
(including a failed reset that leaves both roles intact), closes the display
owner while active scanout and a pending render job are held so release-fence
signaling lets renderer-owned storage complete the job, and checks final BO
accounting returns to baseline. `--withdraw <ready-file>` holds active scanout
and a pending job while the harness unloads igfx and verifies release-fence
signaling and `EIO` job terminalization. It requires hardware with
`bringup_provider=1` and `bringup_display=1`.

### Gate F igfx visual/console observation

`gate_f_igfx_visual` is an operator-driven manual observation helper. It
holds the preferred and alternate EDID modes with distinct solid colors,
disables and resets scanout for console-restoration checks, and finally holds
an active scanout for live unload while using ready/advance files to pause
between phases. It is not an automated visual pass: the operator must observe
the physical display and report the result. `run-tests.sh --igfx-visual`
wraps attach, phase coordination and cleanup.

### Gate D jobs and reset

### Gate D scheduler helpers

`gate_d_sched` covers accelerator engine capability discovery, display-node
rejection, queue create/query/destroy validation and lifecycle, in-order queue
dispatch, priority selection among runnable queues, bounded starvation aging,
queue depth admission (`ENOSPC`), live-job queue destruction, cross-open queue
ownership and per-client queue limits.

`gate_d_job` covers job submit/query/destroy, completion-fence signaling,
immediate/delayed/out-of-order completion, binary and timeline dependency
waits, dependency error propagation, display-release-to-job and
render-job-to-display cross-role flows, stuck-job storage retention across
handle destroy and VM unbind, nonblocking timeout while hardware is active,
failed reset (`EIO`) retaining active job storage, successful reset
terminalizing jobs, admission limits (`ENOSPC`), token idempotency, copyout
failure acceptance recovery and token reuse after handle destruction. Job
execution uses the controlled test flags (`TEST_DELAYED`, `TEST_FAIL`,
`TEST_STUCK`) interpreted by the vgfx provider callback and is not hardware
evidence; provider-certified completion is asynchronous.

### Gate F igfx provider registration

`gate_f_igfx_provider` covers the registered igfx accelerator role: render-node
identity, blitter engine discovery, accelerator-owned system-memory BO
accounting, queue lifecycle, and clean job failure until BO/VM/job execution is
wired. It requires hardware and `bringup_provider=1`; it is not synthetic
hardware-execution evidence and does not test the internal blitter self-test.

### Gate F igfx restricted display provider

`gate_f_igfx_display` checks display-node identity and wrong-node rejection,
queries the VBT-derived connector/head/plane topology, and exercises owner
acquire/release plus power-off/on, disable and reset callbacks. The provider exposes VBT-derived connectors, encoders, heads and
primary/sprite/cursor planes, with capability-gated validation; unsupported
combinations fail closed. It requires hardware and `bringup_display=1`; it is
not full `I02`/`C10` evidence.

### Gate F igfx full display contract

`gate_f_igfx_display_full` queries `GDI_IOC_DISPLAY_TOPOLOGY` and
`GDI_IOC_DISPLAY_MODES`, validates the VBT-derived connector/encoder/head/plane
graph (three planes per head) and mode list, rejects an invalid mode id,
unsupported format and scaling/mode mismatch, then performs a primary-plane
commit on a dynamically selected HDMI connector/DDI and verifies completion,
active scanout, release-fence signaling and disable. `gate_f_igfx_display_features`
exercises overlay/cursor multi-plane commits, scaling, alpha/z-order, 10-bit
format validation, and VRR/HDR capability gating. An approved `./run-tests.sh --igfx` run passed with
`gate-f-igfx-display-features: ok planes=15 commit=1920x1080`,
`gate-f-igfx-display-full: ok connectors=5 modes=9 commit=1920x1080` and
`gate-f-igfx-display-stress: ok cycles=4 commits=15 resets=5
events_dropped=86`, with 58 display restores, zero failures/mismatches, zero
pipe-off timeouts and clean host teardown. It requires hardware and
`bringup_display=1`; an approved `./run-tests.sh --igfx` run passed with
`gate-f-igfx-display-full: ok connectors=5 modes=2 commit=1920x1080`.

### Gate F igfx display lifecycle stress and observability

`gate_f_igfx_display_stress` exercises repeated modeset/disable, power-off/on
and reset cycles, lease-mediated ownership handoff with active scanout followed
by creator revocation, owner close with active scanout, event queue overflow
and recovery, restricted-scope fail-closed checks, and the
`GDI_IOC_DISPLAY_STATS` counters through `gdi_display_stats()`. It requires
hardware and `bringup_display=1`; an approved `./run-tests.sh --igfx` run
passed with `gate-f-igfx-display-stress: ok cycles=4 commits=13 resets=5
events_dropped=86` and 55 display restores with zero failures/mismatches.

### Gate F igfx restricted BO job execution

`gate_f_igfx_job` maps a core system-memory BO, submits restricted igfx jobs
with different CPU-provided patterns, waits on the core completion fence, and
verifies the GPU-written values by CPU readback. It also verifies that
missing-BO and oversized-BO jobs fail closed, and exercises persistent per-VM
PPGTT mappings: multiple mappings across 2 MiB regions, a 2-page mapping
crossing a 2 MiB boundary, overlapping replace, unbind/VA reuse, read-only
mapping rejection and unmap while a dependent job is pending. It also covers
VM hardening: aliased mappings with one VA unbound, oversized provider mapping
rejection rollback, independent multi-VM lifecycle, and VM handle destruction
while a dependent job is pending so provider teardown waits for job release.
It also verifies role-scoped reset: reset without delegation fails `EACCES`,
simulated reset
failure leaves a pending job active and marks the role wedged so new jobs fail
closed, and successful reset terminalizes the pending job with `EIO` and
allows a post-reset job to complete with correct CPU readback. With the provider
interrupt path enabled, jobs wait for the BCS user interrupt before completion.
It requires hardware and `bringup_provider=1`; it does not test full GPUVM
isolation/fault containment, display or unprivileged submission.

### Gate F igfx accelerator isolation and fault containment

`gate_f_igfx_isolation` exercises four persistent VMs mapping distinct BOs at
the same VA over three concurrent job rounds, verifies a BO aliased into a
second VM does not corrupt that VM's own BO, injects a controlled engine fault
via `GDI_JOB_FLAG_TEST_FAULT` and verifies only that job fails before a normal
job succeeds, destroys a pending job handle while retaining completion/storage,
and runs a job from an unprivileged child process through the provider's
`GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT` path. It requires hardware and
`bringup_provider=1`; an approved `./run-tests.sh --igfx` run passed with
`gate-f-igfx-isolation: ok vms=4 jobs=15 alias fault pending unpriv`, and the
harness observed the injected engine-fault log.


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
cancel rejection and mapping replacement at the mapping limit. These tests
require hardware and `bringup_provider=1` (plus `bringup_fault_inject=1` for
the GPUVM allocation-failure hook). An approved `./run-tests.sh --igfx` run
passed with `gate-d-job-cancel: ok cancel timeout replace`,
`gate-f-igfx-cancel: ok cancel timeout wedged reset`,
`gate-f-igfx-gpuvm: ok multiclient alias readonly busy fault limit`,
`gate-f-igfx-fault-scanout: ok fault timeout wedged reset scanout` and
`gate-f-igfx-reset-stress: ok cycles=10 faults=10 timeouts=10`, with 59 display
restores, zero failures/mismatches, three audio selftests and clean host
teardown.
