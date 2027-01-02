# Gate F `igfx` accelerator `I01` hardening

This document records the accelerator hardening contract, state/error matrix
and validation coverage added for Gate F `igfx`.  Fixed jobs remain bounded
kernel-built BCS/RCS command streams restricted to the caller's validated
BO/VM mappings.  Command jobs additionally accept a user-supplied command
buffer through the standard `gdi`/`libgfx` contract, but only after provider
validation against an explicit allowlist and the caller's VM mappings; raw
unvalidated GPU command streams remain outside the security boundary.  See
`docs/gfx/igfx-command-submission.md`.

## State and error contract

| Condition | Result |
| --- | --- |
| Job descriptor size/version/reserved/flags invalid | `EINVAL` |
| Job timeout exceeds `GDI_JOB_TIMEOUT_MAX_NS` | `EINVAL` |
| Foreign/cross-open job, VM or BO handle | `EBADF` |
| Display node receives accel-only ioctl | `ENOTTY` |
| Unprivileged delegation create | `EACCES` |
| Delegation/lease handle export without EXPORT or overbroad rights | `EACCES` |
| Cross-open or foreign numeric handle | `EBADF` |
| Malformed size/version/reserved/flags/alignment | `EINVAL` |
| Unprivileged submit without provider opt-in | `EACCES` |
| VM/mapping/job/queue admission limit | `ENOSPC`/`EMFILE` |
| Sync object per-client/global limit | `ENOSPC` |
| Provider submit failure (`TEST_SUBMIT_FAIL`) | job `ERROR`, fence error, handles retained |
| Provider VM DMA/PTE allocation failure | provider errno (`ENOMEM`), core mapping state unchanged |
| Provider VM mapping bind failure | provider errno, core state unchanged |
| Active-job provider mapping bind/unbind | `EBUSY` from provider |
| VM handle destroy while a job is active | handle removed; job keeps VM/BO refs pinned until release |
| Pending/active job cancel | `GDI_JOB_STATE_CANCELED`, fence error, `EIO` wait |
| Double cancel of canceled job | idempotent success |
| Cancel of completed/error job | `EALREADY` |
| Job timeout (pending or active) | `GDI_JOB_STATE_ERROR`, fence error, provider cancel |
| Late provider completion after cancel/timeout/reset/withdrawal | ignored |
| Failed reset | `EIO`; role stays wedged and jobs remain pinned |
| Submit while wedged | job terminalizes `ERROR` (provider rejects with `EIO`) |
| Successful reset | clears wedged, terminalizes provider jobs `ERROR`, submission resumes |
| Withdrawn provider | new operations fail `ENXIO`; quarantined objects release on final refs |
| Command job missing VM/queue/command BO or bad length/alignment/flags | `EINVAL` |
| Command VA not covered by a read-permitted VM mapping | `ENOENT` |
| Command job on engine without `GDI_ENGINE_CAP_USER_COMMAND` | `EOPNOTSUPP` |
| Unprivileged command submission without provider command opt-in | `EACCES` |
| Provider command-validation rejection | job `ERROR`, fence error, no hardware programming |
| Command stream store outside writable VM mapping or unsupported instruction | job `ERROR`, fail closed |

## Implemented hardening

- Core job cancellation ioctl `GDI_IOC_JOB_CANCEL` and optional per-job
  `gjs_timeout_ns` (`GDI_JOB_VERSION 3`), with explicit 32/64-bit layout
  parity (`gdi_ioc_job_submit_t` 128 bytes at that revision; command fields
  in `GDI_JOB_VERSION 4` make it 160 bytes on both data models).
- Standard user command-buffer submission (`GDI_JOB_VERSION 4`,
  `GDI_JOB_FLAG_COMMAND`, `GDI_ENGINE_CAP_USER_COMMAND`,
  `GDI_ACCEL_PROVIDER_VERSION 6`, `GDI_ACCEL_JOB_DESC_VERSION 4`,
  `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_COMMAND`): core validates/pins the
  command BO and VM mapping, passes command metadata to providers, and
  `libgfx` exposes `gfx_job_submit_command()`.  `igfx` validates a narrow
  allowlist and executes the copied stream in kernel-owned GGTT scratch with
  the caller's PPGTT active; details are in
  `docs/gfx/igfx-command-submission.md`.
- Core job timeout timers for pending and active jobs; timeout/cancel invokes
  provider `gao_cancel` once and terminalizes fences safely.
- Core synchronization object admission limits (`GDI_SYNC_MAX_PER_CLIENT`,
  `GDI_SYNC_MAX_GLOBAL`) with global accounting on create/free.
- Controlled provider submit-failure hook `GDI_JOB_FLAG_TEST_SUBMIT_FAIL` for
  exercising core submit-error terminalization without changing production
  flags.
- Core VM bind mapping-limit accounting now allows replacement at the limit;
  job submission prefers a writable mapping when a BO is mapped more than once.
- Provider `igfx` supports controlled `GDI_JOB_FLAG_TEST_STUCK` jobs for
  cancel/timeout/reset testing, wakes stuck workers on cancel/reset, and
  preserves late-completion suppression.
- Provider `igfx` PPGTT bind allocation rollback drops newly created page
  tables on failure; controlled `bringup_fault_inject` magic-BO hooks exercise
  DMA-bind failure, PTE-allocation failure, injected engine-stop failure,
  lost-interrupt timeout, and injected engine-reset failure without production
  UAPI. Normal BOs are unaffected when the property is enabled. The
  reset-failure hook consumes the injected failure path without submitting an
  invalid batch; `GDI_JOB_FLAG_TEST_FAULT` separately exercises real engine
  fault detection/reset.
- Provider `igfx` masks GT interrupts when marking the accelerator wedged and
  restores the BCS user interrupt after successful reset recovery, so a stuck
  engine fault source cannot storm the MSI vector during cleanup or recovery.
  Injected `TEST_FAULT` jobs stop after one fault/reset instead of resubmitting
  the invalid batch.
- Provider `igfx` VM teardown keeps VM/page-table storage pinned while active
  jobs hold references, and cleanup releases any remaining VM references.
- Core delegation creation requires `drv_priv(9F)` credentials (`EACCES`
  otherwise) while role validation still runs first so display nodes return
  `ENOTTY`.  Delegation and display-lease per-open handles now carry granted
  rights; export requires `GDI_EXPORT_RIGHT_EXPORT` and requested rights
  within the handle rights, and imported handles receive only the requested
  rights.
- The test harness runs test binaries with root/pfexec authority when
  available, so unprivileged child tests actually drop to uid/gid 65534
  instead of running with the invoking user's credentials.
- New tests:
  - `gate_d_job_cancel` (synthetic): cancel pending/active/stuck jobs, double
    cancel, terminal cancel rejection, pending/active timeout, invalid timeout,
    mapping replacement at the limit.
  - `gate_f_igfx_cancel` (hardware): active stuck-job cancel, timeout,
    failed-reset wedging, wedged rejection, reset recovery and normal job
    execution.
  - `gate_f_igfx_gpuvm` (hardware): multi-process clients at identical VA,
    alias mapping, read-only write rejection, active bind/unbind `EBUSY`, VM
    handle destroy with active job, cross-open handle rejection, provider
    allocation-failure rollback and per-client VM limit.
  - `gate_f_igfx_fault_scanout` (hardware): injected engine fault, job timeout,
    failed-reset wedging, wedged rejection and reset recovery while active
    scanout remains valid, followed by a fresh scanout commit and disable.
  - `gate_f_igfx_reset_stress` (hardware): repeated fault/timeout/reset cycles,
    concurrent child jobs during reset, and open-close with an active stuck job.
  - `gate_d_limits` (synthetic): sync/VM/queue/job per-client admission limits,
    stale handle rejection, invalid flag combinations and provider submit
    failure terminalization.
  - `gate_d_lifecycle` (synthetic): close with active jobs, reset recovery,
    pending-job handle destruction, concurrent client open/job/close cycles and
    accounting cleanup.
  - `gate_f_igfx_gpuvm_matrix` (hardware): provider DMA/PTE allocation-failure
    rollback, 9-page mapping across a 2 MiB PDE boundary, high-VA mapping near
    the 1 GiB PPGTT limit, mapping limit and replace-at-limit, cross-open and
    stale handle rejection.
  - `gate_f_igfx_fault_matrix` (hardware): provider submit failure, injected
    engine-stop failure, lost-interrupt timeout, injected reset failure,
    failed-reset wedging/recovery and normal execution after each failure.
  - `gate_f_igfx_lifecycle` (hardware): close with active/queued stuck jobs,
    reset recovery, pending-job handle destruction, concurrent client cycles
    and BO accounting cleanup.
  - `gate_d_hostile` (synthetic): unprivileged delegation/reset/priority
    denial with base render access preserved, wrong-node ioctls, malformed
    request sweep, cross-open/foreign handle rejection, restricted BO and
    delegation handle rights/re-export denial, and imported-delegation
    capability revocation.
  - `gate_d_soak` (synthetic): 64-cycle normal/fault/timeout/cancel job mix
    with VM mapping churn and BO accounting baseline check.
  - `gate_f_igfx_security` (hardware): unprivileged credential-boundary
    matrix, wrong-node and malformed ioctl rejection, cross-open handles,
    restricted BO/delegation rights, read-only mapping job failure, and
    imported delegation reset capability revoked by the creator.
  - `gate_f_igfx_conformance` (hardware): exact engine descriptor, queue
    validation/default depth/depth admission, GGTT and PPGTT job paths,
    idempotent token retry, terminal-cancel `EALREADY`, missing-BO and
    unmapped-VM failure semantics, malformed descriptor rejection and stale
    handles.
  - `gate_f_igfx_soak` (hardware): configurable multi-cycle mix of normal
    jobs, injected engine faults, stuck-job timeouts, cancels, explicit resets
    and VM mapping churn.
  - `gate_f_igfx_engines` (hardware): verifies all four engine descriptors
    (`igfx-bcs0`, `igfx-rcs0`, `igfx-vcs0` and `igfx-vecs0`), per-engine queue
    creation/query, GGTT and PPGTT execution on each engine, and per-engine
    cancel/timeout/fault reset recovery with normal execution afterwards.
  - `gate_d_multi_engine` (synthetic): four-engine simultaneous active
    dispatch, independent progress/cancellation, per-engine queue depth
    admission and cross-engine dependency behavior.
  - `gate_f_igfx_concurrent` (hardware, runtime-validated): all four engines
    active simultaneously, per-engine cancel/timeout/fault-reset isolation
    while another engine remains active, provider-wide reset and close/reopen
    reset with four active jobs, and concurrent validated command jobs on all
    four engines (`gate-f-igfx-concurrent: ok active cancel timeout fault
    reset command`).
  - `gate_d_command` (synthetic): command capability, valid command job,
    token retry, descriptor/mapping validation, provider rejection and
    dependency/cancel lifecycle.
  - `gate_f_igfx_command` (hardware, runtime-validated): all four engines
    execute a validated command-buffer store into the caller's VM; invalid,
    out-of-VM and read-only stores fail closed; unmapped VA/flags rejected
    (`gate-f-igfx-command: ok bcs rcs vcs vecs store reject readonly
    unmapped`).

## Conformance scope and follow-on evaluation

The accelerator role exposes four software-scheduled engines with core
scheduling.  Fixed jobs use kernel-built command streams; command jobs use
the validated user command-buffer contract described in
`docs/gfx/igfx-command-submission.md`:

- **`igfx-bcs0` (engine 0, blitter BCS):** the previously validated fixed
  blitter path.
- **`igfx-rcs0` (engine 1, render RCS):** a fixed render-engine path using
  RCS MMIO/ELSP registers, a 22-page Gen9 render context image with the
  Gen9 render register-state initialization stream, full Kaby Lake GT2 RPCS
  power/clock state, RCS user-interrupt delivery and `GRDOM_RENDER` reset.
  It executes the same bounded kernel-built `MI_STORE_DWORD` batch restricted
  to the caller's validated BO/VM mappings, and supports the validated
  command-buffer allowlist described above.  All engines share the existing
  persistent per-VM PPGTT and scratch-mapping infrastructure.
- **`igfx-vcs0` (engine 2, video decode VCS):** a fixed video-decode engine
  path using VCS MMIO/ELSP registers, the Gen9 two-page XCS context layout,
  GT interrupt bank 1, `GRDOM_MEDIA` reset and the shared scratch/GGTT/PPGTT
  infrastructure.  It executes the same bounded kernel-built
  `MI_STORE_DWORD` batch and validated command-buffer allowlist.
- **`igfx-vecs0` (engine 3, video enhancement VECS):** a fixed video
  enhancement engine path using VECS MMIO/ELSP registers, the Gen9 two-page
  XCS context layout, GT interrupt bank 3, `GRDOM_VECS` reset and the shared
  scratch/GGTT/PPGTT infrastructure.  It executes the same bounded
  kernel-built batch and validated command-buffer allowlist.

These are fixed engine execution paths only; they do not implement video
decode/encode/enhancement command streams, codec surfaces/bitstreams, HuC
media use or a video UAPI.  VCS/VECS are implemented, statically validated
and hardware runtime-validated for the fixed-engine and validated
command-buffer paths.

Core schedules queues independently per engine, and the provider now allows
up to four engines to execute concurrently.  Each engine has its own
`is_engine_lock[e]` and active-job marker; the job taskq has four threads.
Shared GT state (`GDRST`, GT interrupt registers, RC6/PG state, forcewake
sequencing and firmware health) is serialized by `is_gt_lock`, with per-engine
interrupt enable/mask/clear preserving other engines sharing a bank (BCS and
RCS share bank 0; VCS uses bank 1; VECS uses bank 3).  A single-engine fault
resets and masks only the affected engine when reset succeeds; provider-wide
reset, suspend and withdrawal acquire all four engine locks in fixed order and
act on every engine.  Global wedged admission rejects new submissions while
already-active jobs on healthy engines may finish unless a provider-wide
operation is requested.  Lock ordering is engine lock(s) in ascending order,
then `is_gt_lock`, then leaf locks (`is_job_lock`, `is_fw_lock`, `is_vm_lock`,
`is_ggtt_lock`); no path takes an engine lock while holding `is_gt_lock`.
The conformance tests cover engine/queue/job path behavior within this
boundary, including GGTT and persistent PPGTT execution on each engine.
A diagnostic watchdog taskq checks provider state every 2 seconds and logs
`igfx: watchdog:` records when a job remains in a non-terminal stage for
more than 3 seconds or the provider remains wedged for more than 3 seconds.
Records include the job stage (engine wait, submit, wait, fault detect/reset,
stop, cleanup), engine, flags, busy mask, interrupt sequence counters,
wedged reason and a non-blocking lock-held mask.  The watchdog is diagnostic
only and does not reset, cancel or change admission state.

The following remain deferred rather than implemented here:
- **Video codec functionality:** VCS/VECS are fixed execution engines only.
  Codec command streams, decode/encode/enhancement surfaces and bitstreams,
  HuC media use and a video UAPI remain deferred.
- **GuC/HuC firmware:** the unmodified Kaby Lake GuC/HuC images are vendored
  under `usr/src/uts/common/io/igfx/firmware` (installed under
  `kernel/firmware/igfx`, covered by `THIRDPARTYLICENSE.i915`).  The opt-in
  `bringup_firmware=1` path validates the CSS headers, computes/programs the
  Gen9 WOPCM layout, uploads HuC/GuC through WOPCM DMA, starts GuC with a
  minimal log/ADS parameter block, polls `GUC_STATUS`, registers the CT
  buffers and authenticates HuC through GuC.  It is statically validated and
  hardware runtime-validated for load/startup/HuC authentication via
  `--igfx-firmware` (see `docs/gfx/igfx-firmware.md`); GuC scheduling and media
  use remain disabled.  Negative-image attach harness cases (missing,
  truncated, wrong-version, oversized, malformed), a post-engine-reset
  GuC/HuC health check (degraded GuC is logged but does not wedge the fixed
  blitter path; recovery is detach/re-attach) and `IGFX_BRINGUP_FIRMWARE=1`
  full-cycle health checks are implemented, statically validated and hardware
  runtime-validated: all seven negative-image cases failed attach closed, two
  positive attach/detach cycles loaded firmware, and the full hardware suite
  with firmware loaded passed 41 accelerator resets with all 59 post-reset
  health checks verified (`guc_status=0x8002f076 huc_status=0x6080`) and zero
  degraded events.
- **Accelerator suspend/resume and power management:** opt-in
  `bringup_power=1` now implements the power-state probe, GT RC6, DMC/DC5 and
  display power-well management, illumos PM components (`pm-components` with
  Accelerator and Display components and `devo_power`) and
  `DDI_SUSPEND`/`DDI_RESUME` entry points.  The implementation is statically
  validated and the full `--igfx-power` suite passed (`rc=0`).  RC6
  residency was not observed on this host, DC5 idle/wake was exercised only
  in a pipe-off diagnostic, and real suspend/resume has not been
  runtime-tested.  The state, illumos PM model, Gen9.5 options, phased plan,
  risks and open decisions are recorded in
  `docs/gfx/igfx-power-management-investigation.md`; optional RPS/GuC power
  features remain deferred.  Independent accelerator/display role
  suspend/resume is implemented separately through `gao_suspend`/`gao_resume`
  and `gdo_suspend`/`gdo_resume` callbacks; see
  `docs/gfx/role-suspend-resume.md`.
- **Cross-zone FD transfer test:** the core compares exporting and importing
  open zone ids (`EACCES` on mismatch). `gate_e_zone` and
  `run-tests.sh --zones` / `--igfx --zones` now create a temporary non-global
  zone, expose the `gfx` device nodes to it, and attempt cross-zone imports
  for BO, fence, lease and delegation exports from a `zone_enter()` child,
  followed by same-zone import verification. Static validation passed and both
  the synthetic `--zones` path and targeted `--igfx-zones-only` path passed
  (`gate-e-zone: ok vgfx bo fence lease delegation crosszone samezone` and
  `gate-e-zone: ok igfx bo fence lease delegation crosszone samezone`). Full
  `./run-tests.sh --igfx --zones` runtime validation also passed.

## Validation status

Static validation passed (`cstyle`, `smatch`, kernel install, `libgfx` install,
test builds, `ksh93 -n run-tests.sh`, UAPI 32/64 layout check).

The concurrent four-engine execution implementation (`is_engine_lock[]`,
`is_gt_lock`, four-thread job taskq, per-engine interrupt/reset isolation,
`gate_d_multi_engine` and `gate_f_igfx_concurrent`) passed static validation
(`cstyle`, `smatch`, kernel install, `vgfx`/`vgfxd`/`vgfxa` and test builds
with `-Werror`, `ksh93 -n run-tests.sh`, `git diff --check`) and an approved
full `./run-tests.sh --igfx` hardware validation run (`rc=0`).  Evidence:
`gate-d-multi-engine: ok engines=4 active cancel depth dependency`,
`gate-f-igfx-concurrent: ok active cancel timeout fault reset command`,
`gate-d-job-cancel: ok cancel timeout replace`, plus all existing synthetic
and hardware tests, repeated-full and display-only cycles, and clean host
teardown.  Validation also drove fixes for GT interrupt clear/dispatch races
(bounded IIR re-read loop, clear-before-dispatch, all IRQ-driven jobs wait for
their interrupt), fault-injection ESR polling, core `gdi` job timer
cancellation on terminalization, and added the job-stage watchdog diagnostics
and timeout IRQ-state logging.

The four-engine extension (`igfx-vcs0` + `igfx-vecs0`) passed static
validation (`cstyle`, `smatch`, kernel install, test builds with `-Werror`,
`ksh93 -n run-tests.sh`, `git diff --check`) and an approved
`./run-tests.sh --igfx` hardware validation run (`rc=0`) with:

- `gate-f-igfx-engines: ok bcs rcs vcs vecs queue ggtt ppgtt cancel timeout fault reset`
- `gate-f-igfx-command: ok bcs rcs vcs vecs store reject readonly unmapped`

All four engines executed GGTT and PPGTT fixed jobs, per-engine
cancel/timeout/fault reset recovery, and validated command-buffer stores; the
full suite completed with clean host teardown.

The earlier two-engine (`igfx-bcs0` + `igfx-rcs0`) change and
`gate_f_igfx_engines` passed static validation and an approved
`./run-tests.sh --igfx` hardware validation run (`rc=0`) with:

- `gate-f-igfx-engines: ok bcs rcs queue ggtt ppgtt cancel timeout fault reset`

Observed evidence: engine-1 GGTT and PPGTT jobs completed (`igfx: job ...
engine=1 ggtt ...` and `... engine=1 ppgtt ...`), an engine-1 injected fault
was detected and reset (`igfx: job engine fault ... acthd=0x201f08c`,
`igfx: accelerator reset ok count=3 faults=1`), and post-fault jobs completed
on both engine 1 and engine 0.  The full run completed 59 display restores
with zero failures/mismatches, zero pipe-off timeouts, three audio selftests,
17 engine-fault events and 41 accelerator resets, with clean host teardown.

An approved `./run-tests.sh --igfx` runtime validation run passed (`rc=0`):

- `gate-d-job-cancel: ok cancel timeout replace` (synthetic)
- `gate-f-igfx-cancel: ok cancel timeout wedged reset`
- `gate-f-igfx-gpuvm: ok multiclient alias readonly busy fault limit`
- `gate-f-igfx-fault-scanout: ok fault timeout wedged reset scanout`
- `gate-f-igfx-reset-stress: ok cycles=10 faults=10 timeouts=10`

All existing synthetic and `igfx` tests also passed across the full,
repeated-full and display-only cycles.  The run completed 59 display restores
with zero restore failures/mismatches, zero pipe-off timeouts, three audio
selftests with zero readback failures, 13 injected engine faults and 32
accelerator resets, and clean host teardown (only product `gfx`/`gdi` remained
loaded; no `igfx`/`vgfx*` artifacts or `/dev/gfx` nodes remained).

The harness audio-selftest log check was moved to baseline-counted
`/var/adm/messages` inspection because the new stress tests can wrap the
small in-memory dmesg ring before the end-of-cycle check.

The extended hardening pass (sync admission limits, provider submit-failure
hook, GPUVM boundary/allocation-failure matrix, fault-injection matrix and
lifecycle stress tests) passed static validation (`cstyle`, `smatch`, kernel
and test builds, `ksh93 -n run-tests.sh`). An approved `./run-tests.sh --igfx`
runtime validation run then passed (`rc=0`) with:

- `gate-d-limits: ok sync vm queue job submitfail stale`
- `gate-d-lifecycle: ok close pending reset clients`
- `gate-f-igfx-gpuvm-matrix: ok boundary fault limit stale`
- `gate-f-igfx-fault-matrix: ok submit stop irq reset wedged`
- `gate-f-igfx-lifecycle: ok close pending clients accounting`

All existing synthetic and hardware tests passed across full, repeated-full and
display-only cycles. The run completed 59 display restores with zero restore
failures/mismatches and zero pipe-off timeouts, three audio selftests, 24
engine-fault events, 37 accelerator resets, and the injected engine-stop and
reset-failure logs were observed. Host cleanup left only product `gfx`/`gdi`
loaded with no `igfx`/`vgfx*` artifacts or `/dev/gfx` nodes.

Runtime validation exposed and fixed only test harness/test issues: stale
handle reuse ordering in `gate_d_limits`, missing VM mappings/out-of-range VA
in `gate_d_lifecycle`, out-of-range/overlapping VA in
`gate_f_igfx_gpuvm_matrix`, and a syslog-flush race in the fault-matrix log
check.


The follow-on security/conformance/soak pass (privileged delegation creation,
lease/delegation handle rights, harness credential drop, synthetic hostile and
soak tests, hardware security/conformance/soak tests) passed static validation
(`cstyle`, `smatch`, kernel and test builds, `ksh93 -n run-tests.sh`).  An
approved `./run-tests.sh --igfx` runtime validation run then passed (`rc=0`)
with:

- `gate-d-hostile: ok unpriv rights crossopen malformed`
- `gate-d-soak: ok cycles=64 jobs=64 faults=12 timeouts=9 cancels=7 remaps=9`
- `gate-f-igfx-conformance: ok engine queue ggtt ppgtt token invalid stale`
- `gate-f-igfx-security: ok unpriv delegation rights crossopen malformed reset`
- `gate-f-igfx-soak: ok cycles=24 jobs=24 faults=4 timeouts=3 cancels=2 resets=3 binds=8`

All existing synthetic and hardware tests also passed across full,
repeated-full and display-only cycles.  The run completed 59 display restores
with zero restore failures/mismatches and zero pipe-off timeouts, three audio
selftests, 17 engine-fault events, 41 accelerator resets, and the injected
engine-stop and reset-failure logs were observed.  Host cleanup left only
product `gfx`/`gdi` loaded with no `igfx`/`vgfx*` artifacts or `/dev/gfx`
nodes.  The harness ran test binaries under root/`pfexec`, so the synthetic and
hardware unprivileged child tests exercised the real uid/gid 65534 credential
boundary.

The full `./run-tests.sh --igfx --zones` run after the wedge interrupt-masking
fix passed with both cross-zone cases (`gate-e-zone: ok vgfx ...` and
`gate-e-zone: ok igfx ...`) and the complete synthetic/hardware suite. The run
logged 59 successful display restores, 0 restore failures/mismatches, 0
pipe-off timeouts, 3 audio selftests, 16 engine-fault events, 41 accelerator
resets, and the injected engine-stop and reset-failure hooks. Host cleanup left
only product `gfx`/`gdi` loaded with no test modules, aliases, `/dev/gfx`
nodes, path entries, zones or temporary ZFS datasets.

The standard user command-buffer submission contract and `igfx` adapter were
statically validated (`cstyle`, `smatch` on `gdi.c`/`igfx.c`/`vgfx.c`, kernel
install, `libgfx` install, test builds with `-Werror`, 32/64-bit layout check,
`ksh93 -n run-tests.sh`, `git diff --check`).  An approved
`./run-tests.sh --igfx` runtime run passed (`rc=0`), including the synthetic
`gate-d-command: ok capability store reject validation pending retry` test,
the hardware
`gate-f-igfx-command: ok bcs rcs store reject readonly unmapped` test, all
existing accelerator/display/combined/repeated-full/display-only cycles, and
clean host teardown.
