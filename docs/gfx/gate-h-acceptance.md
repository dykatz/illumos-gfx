# Gate H operational hardening acceptance matrix

This matrix tracks Gate H requirements and evidence boundaries.  Static,
synthetic and hardware evidence are distinct; an entry is only marked passed
after the corresponding approved run completes and is recorded.

| Requirement | Contract / implementation | Synthetic evidence | Hardware evidence | Status |
| --- | --- | --- | --- | --- |
| Independent provider role states and status query | `sys/gdi/gdi_provider.h`, `gdi_ioc_provider_status_t`, `gfx_provider_status()` | `gate_h_role_state` passed in approved `./run-tests.sh` run (`rc=0`); `gate-d-hostile` and all synthetic tests passed | `gate_f_igfx_*` status checks (planned) | Phase 1 implemented, statically validated and synthetic runtime-validated |
| FMA/wedged reporting | `docs/gfx/observability.md`, `igfx` event queue/FMA posting | core role-state event tests | `gate_f_igfx_status` + `fmdump -e` check passed in approved `./run-tests.sh --igfx` (`rc=0`); `ereport.io.device.no_response`/`device.inval_state` with documented scalar payload and service impact observed | Implemented, statically validated and hardware runtime-validated |
| Console recovery | `docs/gfx/console-recovery.md`, `igfx` pre-write snapshot, GGTT reservation, bounded readback restore, fail-closed event/FMA handling, detach preflight, fault injection | `./run-tests.sh` passed (`rc=0`), including `gate-h-role-state` and all synthetic tests | `./run-tests.sh --igfx` passed (`rc=0`) with `gate-h-console` and zero restore failures/mismatches; `./run-tests.sh --igfx-console-fault` passed (`rc=0`) with `gate-h-console-fault`, WEDGED reason 6, FMA `gfx-reason=0x6`, fail-closed commit and verified recovery | Implemented, statically validated and synthetic/hardware runtime-validated (automated); visual console observation remains manual |
| Core `gdi` mdb module | walkers (planned) | `mdb -k` smoke test (planned) | live igfx walker run (planned) | Planned |
| Provider `igfx` walkers | walkers (planned) | build/layout checks | live igfx walker run (planned) | Planned |
| DTrace events | `sdt` probes under modules `gdi`/`igfx` (`gdi-*`/`igfx-*`, scalar arguments) | `./run-tests.sh` passed (`rc=0`): `gate-h-dtrace: ok gdi probes kstats`, `gate-h-dtrace: ok gdi trace fired` | `./run-tests.sh --igfx` passed (`rc=0`): `gdi`/`igfx` probes kstats and `gate-h-dtrace: ok igfx trace fired` | Implemented, statically validated and synthetic/hardware runtime-validated |
| Role-aware zone accounting/delegation | core zone accounting and quotas (planned) | `gate_h_zone` (planned) | `--igfx --zones` quota/withdrawal (planned) | Planned |
| Performance baselines | `docs/gfx/performance-baselines.md` (protocol defined) | `--perf` (planned) | `--igfx-perf` (planned) | Planned |
| Independent display/accelerator suspend/resume | core role states + provider callbacks (planned) | split-provider suspend/resume test (planned) | dedicated approved hardware run (planned) | Planned |
| Broader hostile-client/teardown/bounded storage | fixed queues/limits, drop/denial counters, bounded zone accounting table, core/provider kstats | `./run-tests.sh` passed (`rc=0`) including `gate_d_limits`, `gate_d_hostile`, `gate_d_soak` and `gate_h_dtrace.sh` kstat checks | `./run-tests.sh --igfx` passed (`rc=0`) including hardware stress/soak and `igfx` kstat checks | Bounded-storage counters/kstats implemented, statically validated and runtime-checked; extended hostile/stress acceptance remains ongoing |
