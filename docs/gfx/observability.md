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
| `GDI_ROLE_STATE_RESUMING` | Role is reinitializing after suspend |
| `GDI_ROLE_STATE_RESETTING` | Role is in a provider reset transition |
| `GDI_ROLE_STATE_WEDGED` | Role failed quiescence/reset and fails closed for new work |
| `GDI_ROLE_STATE_WITHDRAWN` | Provider role was withdrawn from the registry |
| `GDI_ROLE_STATE_DEAD` | Role cannot transition further |

Allowed transitions:

- `INITIALIZING` → `ONLINE`, `WITHDRAWN`, `DEAD`
- `ONLINE` → `SUSPENDED`, `RESETTING`, `WEDGED`, `WITHDRAWN`
- `SUSPENDED` → `RESUMING`, `WEDGED`, `WITHDRAWN`
- `RESUMING` → `ONLINE`, `WEDGED`, `WITHDRAWN`
- `RESETTING` → `ONLINE`, `WEDGED`, `WITHDRAWN`
- `WEDGED` → `ONLINE`, `RESETTING`, `WITHDRAWN`, `DEAD`
- `WITHDRAWN` → `DEAD`

Reason codes are defined in `sys/gdi/gdi.h` (`GDI_ROLE_REASON_*`), including
`GDI_ROLE_REASON_SUSPEND`/`RESUME` for normal role transitions and
`GDI_ROLE_REASON_SUSPEND_FAILED`/`RESUME_FAILED` when a provider callback
fails and the role is wedged.  The generation counter increments on every
accepted role health event.  A withdrawn provider rejects normal node ioctls
with `ENXIO`; existing open descriptors are released by normal close
semantics.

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
A provider reporting `STATE` `SUSPENDED` must already have quiesced that role;
the core terminalizes role-bound jobs/commits and releases scanout references
before acknowledging the state.  A provider reporting `STATE` `RESUMING` then
`ONLINE` drives provider-initiated resume (for example `igfx` DDI
suspend/resume); core-initiated role suspend/resume uses the ioctl and optional
provider callbacks described in `docs/gfx/role-suspend-resume.md`.

## Status query

`GDI_IOC_PROVIDER_STATUS` returns a fixed-width
`gdi_ioc_provider_status_t` (128 bytes on ILP32 and LP64): node type, role
state/reason, provider instance, last engine, generation, reset/fault/wedged/
recovered counts, quarantined bytes, state age and reserved fields.  Invalid
size/version/reserved fields return `EINVAL`; withdrawn providers return
`ENXIO`.

`GDI_IOC_ROLE_SUSPEND` and `GDI_IOC_ROLE_RESUME` (`gdi_ioc_role_power_t`,
version `GDI_ROLE_POWER_VERSION`, flags mask 0, reserved fields zero) apply to
the role of the opened node and require `drv_priv(9F)`.  `libgfx` exposes
`gfx_role_suspend()` and `gfx_role_resume()`.  Malformed arguments return
`EINVAL`; unsupported shared-power combinations return `ENOTSUP` and leave the
role `ONLINE`; provider callback failures wedge the role with
`SUSPEND_FAILED`/`RESUME_FAILED` and return `EIO`.  Display suspend terminalizes
display commits, releases scanout references/release fences and posts
`GDI_DISPLAY_EVENT_SUSPEND`; resume posts `GDI_DISPLAY_EVENT_RESUME`.
Accelerator suspend terminalizes provider jobs with error fences.  Role
suspend is idempotent, and suspend/resume of an already suspended/online role
returns success without duplicate state events.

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

Implemented SDT probes use the illumos `sdt` provider with module `gdi`
(core) or `igfx` (provider-private).  The logical `gdi`/`igfx` probe prefixes
appear as `gdi-*`/`igfx-*` in `dtrace -l -P sdt -m gdi|igfx`.  All probe
arguments are scalar IDs, roles, states, reason codes, counters, offsets and
opaque correlation IDs; no pointer or string arguments are passed.

Core `gdi` probes:

- `gdi-provider-register`, `gdi-provider-state`, `gdi-provider-withdraw`;
- `gdi-domain-register`, `gdi-domain-withdraw`;
- `gdi-bo-create`, `gdi-bo-destroy`, `gdi-bo-export`, `gdi-bo-import`,
  `gdi-bo-map`, `gdi-bo-unmap`;
- `gdi-vm-create`, `gdi-vm-destroy`, `gdi-vm-bind`, `gdi-vm-unbind`;
- `gdi-fence-create`, `gdi-fence-signal`, `gdi-fence-wait`;
- `gdi-job-submit`, `gdi-job-dispatch`, `gdi-job-dependency`,
  `gdi-job-complete`, `gdi-job-cancel`, `gdi-job-timeout`;
- `gdi-queue-create`, `gdi-queue-destroy`;
- `gdi-display-commit`, `gdi-display-present`, `gdi-display-release`,
  `gdi-display-event`;
- `gdi-role-reset`, `gdi-role-wedged`, `gdi-role-recovered`;
- `gdi-role-suspend`, `gdi-role-resume`;
- `gdi-delegation-create`, `gdi-delegation-revoke`,
  `gdi-lease-create`, `gdi-lease-revoke`;
- `gdi-zone-denied`, `gdi-object-quarantine`, `gdi-object-release`.

Provider `igfx` probes:

- `igfx-engine-fault`, `igfx-engine-reset`, `igfx-engine-wedge`;
- `igfx-firmware-health`;
- `igfx-display-restore`.

`gate_h_dtrace.sh check` validates probe registration and kstat presence;
`gate_h_dtrace.sh trace` runs a command under a scalar probe-count trace.
Approved runtime runs passed: synthetic `./run-tests.sh` (`rc=0`) reported
`gate-h-dtrace: ok gdi probes kstats` and `gate-h-dtrace: ok gdi trace
fired`; hardware `./run-tests.sh --igfx` (`rc=0`) reported `gdi`/`igfx`
probe/kstat checks and `gate-h-dtrace: ok igfx trace fired`.
The role-suspend/resume probes are included in `gate_h_dtrace.sh check gdi`
and carry only role, instance, state/reason and generation scalars.

## mdb

Implemented privileged read-only mdb/kmdb modules are installed as
`usr/lib/mdb/kvm/amd64/gdi.so` and `igfx.so`, with kmdb variants under
`kernel/kmdb/amd64/`.  Private layout headers (`io/gdi/gdi_impl.h` and
`io/igfx/igfx_impl.h`) are shared with the kernel implementations and are not
part of the UAPI or packaged headers.

Core `gdi` module:

- dcmds: `gdi_summary`, `gdi_providers`/`gdi_roles`, `gdi_opens`,
  `gdi_domains`, `gdi_bos`, `gdi_vms`, `gdi_jobs`, `gdi_dependencies`,
  `gdi_queues`, `gdi_syncs`, `gdi_displays`, `gdi_leases`,
  `gdi_delegations`, `gdi_exports`, `gdi_zones`;
- walkers: `gdi_role`, `gdi_provider`, `gdi_accel_provider`, `gdi_open`,
  `gdi_domain`, `gdi_bo`, `gdi_vm`, `gdi_job`, `gdi_queue`, `gdi_sync`,
  `gdi_display`, `gdi_lease`, `gdi_delegation`, `gdi_zone`,
  `gdi_dependency` (jobs with pending dependencies).

Provider `igfx` module:

- dcmds: `igfx_summary`, `igfx_engines`, `igfx_jobs`, `igfx_vms`,
  `igfx_ggtt`, `igfx_display`, `igfx_firmware`, `igfx_wedged`,
  `igfx_watchdog`;
- walkers: `igfx_engine`, `igfx_job`, `igfx_watchdog`, `igfx_vm`,
  `igfx_ggtt` (used pages), `igfx_display` (active heads),
  `igfx_firmware` (staging stages), `igfx_wedged` (per-instance wedged
  summary).

Walkers are read-only and use `mdb_vread()`/`mdb_readsym()`; they never
write target memory.  Dcmds print stable IDs, states and counters by default
and treat raw addresses as optional `-v` output.  They tolerate withdrawn or
quarantined objects and report missing modules/instances gracefully.
`gate_h_mdb.sh check gdi|igfx` verifies every dcmd and walker against the live
kernel using the proto-area mdb module path.  Approved runtime runs passed:
synthetic `./run-tests.sh` (`rc=0`) reported `gate-h-mdb: ok gdi dcmds
walkers`; hardware `./run-tests.sh --igfx` (`rc=0`) reported `gate-h-mdb: ok
gdi dcmds walkers` and `gate-h-mdb: ok igfx dcmds walkers` while igfx was
attached.  The `gdi_zones` dcmd also reports role-specific bytes/counts,
delegation counts and denial counters.

## kstats and bounded storage

Implemented named kstats:

- `gdi:0:core`: open/provider/domain/BO/VM/sync/job/queue/display/lease/
  delegation counts and bytes, display event drops, zone accounting record
  drops and per-category quota/limit denial counters;
- `gdi:<instance>:display_role` and `gdi:<instance>:accel_role`: role state,
  reason, engine, generation, reset/fault/wedged/recovered counters,
  quarantined bytes, state age, open/BO/export/attachment/sync counts;
- `gdi:<domain-id>:domain`: owner, capabilities, bytes, BO/attachment counts,
  limits and withdrawn flag;
- `igfx:<instance>:igfx`: engine fault/reset/wedge counters, wedged and
  firmware health state, display restore counters/attempts and
  `console_lost`, provider event queue depth/drops/max, GGTT page count and
  active job count.

`gdi` and `igfx` kstat updates report scalar counters only; no kernel pointers,
BO contents, command streams or client payloads are exposed.  Provider and
domain kstats are created on registration and deleted on withdrawal; the core
kstat is deleted on module unload.

Bounded-storage audit:

- display event queues are fixed per open (`GDI_DISPLAY_EVENT_QUEUE_MAX`) and
  drop counters are maintained per open, per provider and globally;
- `igfx` provider event queue is fixed (`IGFX_EVENT_QUEUE_MAX`) with a drop
  counter and bounded drain worker;
- BO/VM/queue/job/lease/delegation/display-commit limits are fixed and
  explicit; limit rejections increment per-category denial counters and emit
  `gdi-zone-denied` with the caller zone, category, current value and limit;
- per-zone BO counters use a fixed 64-entry table (`GDI_ZONE_ACCOUNTING_MAX`)
  with an overflow drop counter; the restricted `GDI_IOC_BO_ACCOUNTING` query
  returns the querying open's client counters and the caller zone's bounded
  counters (`gbz_zone_bytes`, `gbz_zone_bos`), never another open's counters;
- withdrawn-provider BO bytes are tracked in `gpi_role_quarantined_bytes` and
  reported through provider kstats/status; quarantine/release probes carry
  only scalar IDs and byte counts.

### Role-aware zone accounting, quotas and delegation binding

`GDI_IOC_ZONE_ACCOUNTING` (`gdi_ioc_zone_accounting_t`, version
`GDI_ZONE_ACCOUNTING_VERSION`) returns the caller zone's total/display/accel
BO bytes and counts, effective policy limits, active delegation count and
per-zone BO/delegation denial counters.  The input `gza_zoneid` must be zero
or the caller's zone ID; another zone is rejected with `EACCES`.  No other
open's or zone's data is returned.

Policy properties are read by the gdi core from the controlling gfx device
configuration (`/kernel/drv/gfx.conf`; gdi is a misc module attached by the
gfx pseudo driver, so it has no separate driver.conf):

- `gdi_zone_max_bytes` / `gdi_zone_max_bos` — zone total BO bytes/count;
- `gdi_zone_display_max_bytes` / `gdi_zone_display_max_bos` — display-role
  BO bytes/count;
- `gdi_zone_accel_max_bytes` / `gdi_zone_accel_max_bos` — accelerator-role
  BO bytes/count;
- `gdi_zone_max_delegations` — active/revoked-but-live delegation objects
  bound to the zone.

Prototype defaults in `gfx.conf` are 68 MiB total/display, 8 MiB accel,
256/128/128 BO counts and 32 delegations.  Invalid property values are
rejected with a warning and the defaults are used.  BO creation checks total
and role bytes/counts atomically under the core lock; delegation creation
checks the zone delegation limit.  Denials return `ENOSPC`, increment the
global and per-zone denial counters and emit `gdi-zone-denied`.

BO charges are stored on the BO (`gbo_zoneid`, `gbo_role`) and delegation
charges on the delegation (`gdlg_zoneid`) so they survive export/import and
provider withdrawal and are released only when the final object reference
drops.  Delegation capability checks also require the delegation's bound zone
to match the using open's zone.  The fixed table fails closed when a new zone
cannot be recorded (`gdi_zone_accounting_dropped`).

Approved runtime runs passed: `./run-tests.sh --zones` (`rc=0`) reported
`gate-h-zone: ok vgfx accounting quotas transfers delegations zone
withdraw`; `./run-tests.sh --igfx --zones` (`rc=0`) reported `gate-h-zone:
ok vgfx accounting quotas transfers delegations zone withdraw` and
`gate-h-zone: ok igfx accounting quotas transfers delegations zone`, with the
existing igfx withdrawal checks passing afterward.  Non-global zone root lacks
the global device privilege, so delegation creation inside the test zone is
denied `EACCES` and cross-zone delegation import remains covered by
`gate_e_zone`.
