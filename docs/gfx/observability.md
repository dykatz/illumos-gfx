# gfx observability contract

This document defines the role-state, provider-event, FMA, DTrace, kstat and
mdb schemas used by Gate H operational hardening.  The UAPI remains
experimental.  No observability interface exposes kernel pointers, BO
contents, command streams, EDID/audio payloads or another client's contents.

## Provider role states

Display and accelerator roles are represented independently in core even when
one provider instance backs both roles.

| State | Meaning |
| --- | --- |
| `GDI_ROLE_STATE_INITIALIZING` | Provider role is being initialized |
| `GDI_ROLE_STATE_ONLINE` | Role accepts normal work |
| `GDI_ROLE_STATE_SUSPENDED` | Role is quiesced for suspend/power management |
| `GDI_ROLE_STATE_RESETTING` | Role is in a provider reset transition |
| `GDI_ROLE_STATE_WEDGED` | Role failed quiescence/reset and fails closed for new work |
| `GDI_ROLE_STATE_WITHDRAWN` | Provider role was withdrawn from the registry |
| `GDI_ROLE_STATE_DEAD` | Role cannot transition further |

Allowed transitions:

- `INITIALIZING` → `ONLINE`, `WITHDRAWN`, `DEAD`
- `ONLINE` → `SUSPENDED`, `RESETTING`, `WEDGED`, `WITHDRAWN`
- `SUSPENDED` → `ONLINE`, `WEDGED`, `WITHDRAWN`
- `RESETTING` → `ONLINE`, `WEDGED`, `WITHDRAWN`
- `WEDGED` → `ONLINE`, `RESETTING`, `WITHDRAWN`, `DEAD`
- `WITHDRAWN` → `DEAD`

Reason codes are defined in `sys/gdi/gdi.h` (`GDI_ROLE_REASON_*`).  The
generation counter increments on every accepted role health event.  A
withdrawn provider rejects normal node ioctls with `ENXIO`; existing open
descriptors are released by normal close semantics.

## Provider event API

Providers report role health with `gdi_accel_provider_event()` and
`gdi_display_provider_event()` using `gdi_provider_event_t`
(`sys/gdi/gdi_provider.h`).  Providers must call these functions without
holding any provider locks.  Event types are state, reset, wedged, recovered,
fault and console-restore-failed.  The core validates provider identity, role,
transition legality, reserved fields and generation.  Late events from
withdrawn providers are ignored.  Events with
`GDI_PROVIDER_EVENT_FLAG_NOTIFY_ONLY` are validated but do not mutate core
state or counters; providers use them when the core reset path already owns
the reset transition and the provider is reporting telemetry for FMA/DTrace.

## Status query

`GDI_IOC_PROVIDER_STATUS` returns a fixed-width
`gdi_ioc_provider_status_t` (128 bytes on ILP32 and LP64): node type, role
state/reason, provider instance, last engine, generation, reset/fault/wedged/
recovered counts, quarantined bytes, state age and reserved fields.  Invalid
size/version/reserved fields return `EINVAL`; withdrawn providers return
`ENXIO`.

## FMA schema

Physical providers with a `dev_info_t` (currently `igfx`) initialize FMA with
`ddi_fm_init()` using `DDI_FM_EREPORT_CAPABLE` and post standard leaf classes:

- `device.no_response`: failed engine reset or wedged engine that did not
  quiesce;
- `device.stall`: timeout/stall without successful reset;
- `device.inval_state`: invalid state, repeated-reset threshold, or display
  console-restore failure (`GDI_ROLE_REASON_CONSOLE_RESTORE_FAILED`);
- `device.fw_mismatch`: firmware health mismatch/degradation.

Each ereport carries the mandatory FMA version tuple plus fixed nvpair fields:
`gfx-provider-role`, `gfx-provider-name`, `gfx-provider-instance`,
`gfx-reason`, `gfx-engine`, `gfx-reset-count`, `gfx-fault-count` and
`gfx-event-sequence`.  No register dumps, BO contents or pointers are included.
Ereports are paired with `ddi_fm_service_impact()` (`degraded`, `lost` or
`restored`).  This repository does not add an fmd plugin or automatic retire
policy; `fmdump -e` records the telemetry and `fmadm faulty` only diagnoses
with installed fmd rules.  Repeated provider resets within a 60 second window
post an additional `device.inval_state` ereport with reason
`GDI_ROLE_REASON_REPEATED_RESET`.

## DTrace probes

Planned SDT probes use providers `gdi` (core) and `igfx` (provider-private).
All probe arguments are scalar IDs, roles, states, reason codes, counters and
opaque correlation IDs; no pointer or string arguments are permitted.

Core `gdi` probes cover provider register/state/withdraw, memory-domain
register/withdraw, BO create/destroy/export/import/map/unmap, VM
create/destroy/bind/unbind, job submit/dispatch/dependency/complete/cancel/
timeout, fence signal/wait, display commit/present/release/event, role
reset/wedged/recovered, delegation/lease create/revoke, zone quota denial and
object quarantine/release.

Provider `igfx` probes cover engine fault/reset/wedge, firmware health and
display restore result.

## mdb

Planned privileged mdb/kmdb modules:

- core `gdi`: provider/role, open, domain, BO, VM, job, queue, sync, display,
  lease, delegation, zone and dependency walkers;
- provider `igfx`: summary, engines, jobs, VMs, GGTT, display, firmware,
  wedged and watchdog walkers.

Walkers are read-only, print stable IDs/state by default, and treat raw
addresses as optional verbose output.  They must handle withdrawn or
quarantined objects and missing modules gracefully.

## kstats and bounded storage

Planned core kstats report per-provider role and per-domain counters; bounded
per-zone counters are exposed through the restricted accounting query.  Client
counters are restricted to the querying open.  Event queues, provider event
slots, job/queue/VM/BO limits and zone accounting records are fixed-size or
explicitly capped, with dropped/overflow/denial counters.
