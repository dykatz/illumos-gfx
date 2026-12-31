# AGENTS.md

Guidance for humans and agents working in this repository.

## Build and validation

- Build with the illumos `bldenv` workflow, not ad hoc compiler invocations:
  - kernel: `cd usr/src/uts ; make install`
  - userland: `cd usr/src ; make install`
  - tests: `cd usr/src/test/os-tests/tests/gfx ; make`
- `cstyle` and `smatch` must be clean for kernel changes.
- Cross-compilation is not runtime evidence. Runtime tests must run on illumos
  with the in-tree `gfx` and `gdi` modules loaded (the `vgfx*` synthetic
  providers are test-only, built by the test harness and not installed).
- Do not load kernel modules or run runtime tests (`run-tests.sh`, test
  binaries) without explicit approval. Runtime tests can destabilize or reboot
  the machine and lose agent context; pause and ask before running them.

## Architecture

- Use native illumos DDI/DKI only. Linux DRM is a semantic reference, not
  transplantable code.
- Display and accelerator providers are independent first-class roles with
  independent lifecycles and withdrawal semantics.
- `/dev/gfx/displayN` and `/dev/gfx/renderN` are role-scoped nodes; publish only
  meaningful nodes and reject wrong-node ioctls with pinned errno values.
- Do not use LDI for internal provider-to-provider transport. Cross-role work
  goes through core-owned objects.
- Do not expose raw kernel pointers, PID-based identity or provider-private
  structures in UAPI.

## Lifetime rules

- Every handle, export, mapping, attachment, scanout/job reference holds an
  explicit core reference until final release.
- `vop_close` does not destroy exported objects; final FD teardown happens in
  `vop_inactive`.
- Descriptor installation follows `falloc`/`setf`: release `f_tlock` after
  `setf`, and roll back with `closeandsetf(fd, NULL)`, never `unfalloc`.
- Provider withdrawal removes the active node immediately but quarantines pinned
  objects until their final references drop.

## UAPI and tests

- UAPI is experimental. Use fixed-width fields, explicit padding, reserved
  fields, size/version validation and 32/64-bit layout checks.
- Every feature needs contract, negative-case and rollback tests before it is
  considered complete.
- Keep docs truthful about synthetic versus physical validation and supported
  role scope.
