# Gate F `igfx` accelerator `I01` hardening

This document records the accelerator hardening contract, state/error matrix
and validation coverage added for Gate F `igfx`.  The security boundary remains
the kernel-built blitter command stream restricted to the caller's validated
BO/VM mappings; userspace still supplies no GPU command buffers.

## State and error contract

| Condition | Result |
| --- | --- |
| Job descriptor size/version/reserved/flags invalid | `EINVAL` |
| Job timeout exceeds `GDI_JOB_TIMEOUT_MAX_NS` | `EINVAL` |
| Foreign/cross-open job, VM or BO handle | `EBADF` |
| Display node receives accel-only ioctl | `ENOTTY` |
| Unprivileged submit without provider opt-in | `EACCES` |
| VM/mapping/job/queue admission limit | `ENOSPC`/`EMFILE` |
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

## Implemented hardening

- Core job cancellation ioctl `GDI_IOC_JOB_CANCEL` and optional per-job
  `gjs_timeout_ns` (`GDI_JOB_VERSION 3`), with explicit 32/64-bit layout
  parity (`gdi_ioc_job_submit_t` 128 bytes, cancel/query/destroy unchanged on
  both data models).
- Core job timeout timers for pending and active jobs; timeout/cancel invokes
  provider `gao_cancel` once and terminalizes fences safely.
- Core VM bind mapping-limit accounting now allows replacement at the limit;
  job submission prefers a writable mapping when a BO is mapped more than once.
- Provider `igfx` supports controlled `GDI_JOB_FLAG_TEST_STUCK` jobs for
  cancel/timeout/reset testing, wakes stuck workers on cancel/reset, and
  preserves late-completion suppression.
- Provider `igfx` PPGTT bind allocation rollback drops newly created page
  tables on failure; controlled `bringup_fault_inject` magic-BO hook exercises
  this path without production UAPI.
- Provider `igfx` VM teardown keeps VM/page-table storage pinned while active
  jobs hold references, and cleanup releases any remaining VM references.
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

## Validation status

Static validation passed (`cstyle`, `smatch`, kernel install, `libgfx` install,
test builds, `ksh93 -n run-tests.sh`, UAPI 32/64 layout check).  Hardware
runtime validation has **not** been run yet for this hardening pass; it is
pending explicit approval for `./run-tests.sh --igfx`.
