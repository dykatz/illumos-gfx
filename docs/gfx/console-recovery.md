# igfx console recovery contract

`vgatext` owns the legacy VGA text console on the selected host; `igfx` is
bound only temporarily for hardware validation and must leave the console in
its original state when disabled, detached or after a failed display
operation.  The kernel driver must not self-unload on a timer.

## Restore state

Before the first display write (including power-well/DMC initialization,
GMBUS/DP probing and scanout commits), `igfx` captures an immutable fixed-size
console snapshot: all pipes, transcoders, DDIs, DPLLs, planes/cursor, DIP and
audio registers, the original GGTT PTEs for the firmware surface, and the
surface page range.  The surface page range is explicitly reserved in the
GGTT allocator so dynamic mappings can never allocate or remap console
framebuffer pages.

`igfx_display_restore_state_locked()` restores the snapshot idempotently with
bounded retries (`IGFX_CONSOLE_RESTORE_ATTEMPTS`) and verifies register and
PTE readback after each attempt.  Restore successes, failures and attempts
are counted, and `console_lost` is tracked until a verified recovery.  The
successful path retains the `igfx: display restore ok count=` log used by the
harness.

## Failure handling

A restore/readback failure marks the display role `WEDGED` with reason
`GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED`, fails closed further display
commits, modesets and audio operations, logs structured fixed-field
diagnostics, posts one bounded FMA `device.inval_state` / service-lost episode
per failure episode, and does not claim quiescence.  Pending console-failure
events are invalidated by an epoch on verified recovery so an asynchronous
failure event cannot overwrite a later recovery.  On `DDI_DETACH`, `igfx`
quiesces display work and attempts console restoration before unregistering;
if restoration fails, detach returns `DDI_FAILURE` so the driver remains
attached and inspectable.  Attach-failure cleanup is best-effort and logs the
failure.  Suspend uses the same restore path and preserves the snapshot across
resume.

`bringup_fault_inject=1` enables one-shot restore-failure injection through
magic scanout BO patterns (`IGFX_DISPLAY_RESTORE_FAIL_MAGIC` register readback
failure and `IGFX_DISPLAY_RESTORE_PTE_FAIL_MAGIC` PTE restore failure).  It has
no effect on normal BOs.

## Operator recovery

1. Use SSH or serial console access (do not rely on the graphical console).
2. Inspect `igfx: display restore` / `igfx: console restore` messages,
   `gfxinfo`, `fmdump -e` and `mdb -k ::igfx_display`.
3. If the display role is wedged, avoid repeated modeset attempts.  Remove
   temporary driver alias/config artifacts and offline/detach the device with
   `devctl` where available, or reboot into a boot environment without the
   temporary `igfx` alias so `vgatext` owns the device again.
4. Verify `/dev/fb` and `/dev/vt00` still point at `display@2:text-0` after
   returning to the normal host configuration.

## Validation

`gate_h_console` is the normal positive hardware test and is run by
`./run-tests.sh --igfx`; the harness verifies restore success logs with no
restore failures/mismatches.  The dedicated negative test
`gate_h_console_fault` is run only by `./run-tests.sh --igfx-console-fault`,
which requires explicit approval, SSH/serial recovery access and visual
console observation; it is never run or silently skipped by the normal suite.

Approved runtime evidence:

- synthetic `./run-tests.sh` (`rc=0`), including `gate-h-role-state`;
- normal hardware `./run-tests.sh --igfx` (`rc=0`), including
  `gate-h-console: ok commit disable reset restore` with no restore
  failures/mismatches across full, repeated-full and display-only cycles;
- dedicated negative `./run-tests.sh --igfx-console-fault` (`rc=0`),
  including `gate-h-console-fault: ok wedged fail-closed recovered`, the
  bounded failure diagnostic `igfx: display restore failed count=1
  attempts=3 role=display reason=6 console_lost=1`, FMA `gfx-reason = 0x6`
  (`device.inval_state`), fail-closed commit rejection, verified recovery
  `igfx: display restore ok ... console_lost=0`, and clean host teardown.

The automated runs were SSH-only and did not include a separate visual console
observation; visual console/panel restoration remains a manual acceptance
item.
