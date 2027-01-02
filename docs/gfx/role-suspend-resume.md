# Role suspend/resume contract

Gate H Phase 8 defines independent display and accelerator role suspend/resume.
Role states are owned by the `gdi` core; providers implement only hardware
quiescence and reinitialization through optional paired callbacks.

## Core API and states

- `GDI_IOC_ROLE_SUSPEND` and `GDI_IOC_ROLE_RESUME` (`gdi_ioc_role_power_t`,
  version `GDI_ROLE_POWER_VERSION`, flags mask 0, reserved fields zero) apply
  to the role of the opened display or render node.  The ioctl requires
  `drv_priv(9F)` and returns `EACCES` without privilege.  `libgfx` exports
  `gfx_role_suspend()` and `gfx_role_resume()`.
- Malformed size/version/flags/reserved fields return `EINVAL`; a withdrawn
  provider returns `ENXIO`; a role that is not `ONLINE` (for suspend) or
  `SUSPENDED` (for resume) returns `EIO` or `EBUSY` as appropriate.  Repeated
  suspend of a suspended role and repeated resume of an online role are
  idempotent no-ops.
- `GDI_ROLE_STATE_SUSPENDED` is entered only after the provider reports
  quiescence.  Resume enters `GDI_ROLE_STATE_RESUMING` before invoking the
  provider callback and returns to `ONLINE` only on success.
- A provider suspend callback returning `ENOTSUP` means the requested
  shared-power combination is unsupported; the role remains `ONLINE` and no
  jobs, commits or storage are released.  Any other suspend failure marks the
  role `WEDGED` with `GDI_ROLE_REASON_SUSPEND_FAILED`; any resume failure marks
  it `WEDGED` with `GDI_ROLE_REASON_RESUME_FAILED`.
- The provider event API can also report provider-initiated suspend/resume
  (`STATE SUSPENDED`, then `STATE RESUMING` → `STATE ONLINE`).  A provider
  reporting `SUSPENDED` must already have quiesced hardware; core terminalizes
  role-bound objects when accepting that state.

## Core quiescence and ordering

Successful display suspend terminalizes pending/active display commits, drops
core scanout BO references, signals release fences, and posts
`GDI_DISPLAY_EVENT_SUSPEND`; successful display resume posts
`GDI_DISPLAY_EVENT_RESUME`.  Successful accelerator suspend terminalizes
provider jobs as `ERROR` with error completion fences.  Jobs submitted while
the accelerator is suspended follow the existing admission contract: accepted
for idempotency, then terminalized `ERROR` with `EIO` fences.  Display commits
while the display role is suspended fail closed with `EIO`.

Provider callbacks are invoked under `gdi_lock` and must not sleep or call
core entry points.  The suspend callback must establish hardware quiescence
before returning; the core releases core scanout references only after a
successful callback, preserving the rule that backing memory is never released
while hardware can still access it.

## `igfx` shared hardware policy

`igfx` registers one physical device for both roles and shares MMIO, power
wells, forcewake, firmware and interrupts.  Its callbacks implement independent
role quiescence while the other role remains online:

- Display suspend disables scanout and restores the console snapshot while
  leaving accelerator engines, jobs and shared hardware active; display resume
  wakes display power (when `bringup_power=1`) and re-enables commits.
- Accelerator suspend cancels and waits for engine jobs, stops all engines
  under forcewake and leaves display scanout/power active; accelerator resume
  clears the role gate and jobs resume through normal engine setup.
- Suspending the second role through the role API while the first role is
  already suspended returns `ENOTSUP`: full shared power-down/up ordering is
  reserved for the DDI system suspend/resume path.  Display-only and
  accelerator-online/display-online combinations are supported.
- DDI `DDI_SUSPEND`/`DDI_RESUME` continue to perform full device quiescence and
  also report role state events (`SUSPENDED`, `RESUMING`, `ONLINE`) so the core
  status/kstats reflect system power transitions.

## Synthetic and hardware validation

- `gate_h_suspend` runs in `./run-tests.sh` against combined `vgfx` and split
  `vgfxd`/`vgfxa` providers, verifying ioctl validation, independent display
  and accelerator suspend/resume, scanout release, fail-closed commits,
  job terminalization, display events, idempotence and both-roles-suspended
  behavior for synthetic providers.
- `./run-tests.sh --igfx-suspend` is the dedicated approved hardware run: it
  attaches `igfx` combined and display-only, verifies the same contracts and
  checks `ENOTSUP` for the unsupported both-suspended shared-power
  combination.
- Approved runtime runs passed (`rc=0`):
  - `./run-tests.sh` (synthetic) reported
    `gate-h-suspend: ok vgfx display accel independent` and
    `gate-h-suspend: ok vgfx-split display accel independent`.
  - `./run-tests.sh --igfx` (full hardware regression) passed (`rc=0`).
  - `./run-tests.sh --igfx-suspend` (dedicated hardware) reported
    `gate-h-suspend: ok igfx display accel independent` and
    `gate-h-suspend: ok igfx-display display independent`; the kernel log
    recorded `igfx: display role suspended/resumed` and
    `igfx: accelerator role suspended/resumed` for the combined attach.
- Residual limitations: the role API intentionally rejects suspending both
  `igfx` roles together with `ENOTSUP` (shared power-down/up ordering belongs
  to system suspend); full DDI `DDI_SUSPEND`/`DDI_RESUME` hardware validation
  remains a separate approved test with console/SSH recovery access; visual
  console/panel observation is not established by the SSH-only automated
  run.  Evidence is tracked in `docs/gfx/gate-h-acceptance.md`.
