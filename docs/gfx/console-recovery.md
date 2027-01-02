# igfx console recovery contract

`vgatext` owns the legacy VGA text console on the selected host; `igfx` is
bound only temporarily for hardware validation and must leave the console in
its original state when disabled, detached or after a failed display
operation.  The kernel driver must not self-unload on a timer.

## Restore state

Before the first display write, `igfx` captures all state needed to restore
the firmware/console display: DPLL/DDI/pipe/plane registers, audio and DIP
registers, original GGTT PTEs for the firmware surface, and enough metadata to
avoid allocating or remapping GGTT pages belonging to the console framebuffer.
`igfx_display_restore_state_locked()` restores registers and PTEs and verifies
readback; `igfx_display_restore_orig_locked()` restores and verifies original
GGTT entries.

## Failure handling

A restore/readback failure marks the display role `WEDGED` with reason
`GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED`, fails closed further display commits
and modesets, logs structured diagnostics, posts an FMA `device.inval_state`
event and does not claim quiescence.  On `DDI_DETACH`, `igfx` attempts console
restoration before unregistering; if restoration fails, detach fails so the
driver remains attached and inspectable.  Attach-failure cleanup is
best-effort and logs the failure.

## Operator recovery

1. Use SSH or serial console access (do not rely on the graphical console).
2. Inspect `igfx: display restore` messages, `gfxinfo`, `fmdump -e` and
   `mdb -k ::igfx_display`.
3. If the display role is wedged, avoid repeated modeset attempts.  Remove
   temporary driver alias/config artifacts and offline/detach the device with
   `devctl` where available, or reboot into a boot environment without the
   temporary `igfx` alias so `vgatext` owns the device again.
4. Verify `/dev/fb` and `/dev/vt00` still point at `display@2:text-0` after
   returning to the normal host configuration.

Hardware negative console-restore tests require a dedicated approved run with
recovery access and visual/console observation; they are never silently
skipped in the normal suite.
