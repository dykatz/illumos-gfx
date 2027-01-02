# Gate H operational hardening acceptance matrix

This matrix tracks Gate H requirements and evidence boundaries.  Static,
synthetic and hardware evidence are distinct; an entry is only marked passed
after the corresponding approved run completes and is recorded.

| Requirement | Contract / implementation | Synthetic evidence | Hardware evidence | Status |
| --- | --- | --- | --- | --- |
| Independent provider role states and status query | `sys/gdi/gdi_provider.h`, `gdi_ioc_provider_status_t`, `gfx_provider_status()` | `gate_h_role_state` passed in approved `./run-tests.sh` run (`rc=0`); `gate-d-hostile` and all synthetic tests passed | `gate_f_igfx_*` status checks (planned) | Phase 1 implemented, statically validated and synthetic runtime-validated |
| FMA/wedged reporting | `docs/gfx/observability.md`, `igfx` event queue/FMA posting | core role-state event tests | `gate_f_igfx_status` + `fmdump -e` check passed in approved `./run-tests.sh --igfx` (`rc=0`); `ereport.io.device.no_response`/`device.inval_state` with documented scalar payload and service impact observed | Implemented, statically validated and hardware runtime-validated |
| Console recovery | `docs/gfx/console-recovery.md`, `igfx` pre-write snapshot, GGTT reservation, bounded readback restore, fail-closed event/FMA handling, detach preflight, fault injection | core display failure test (`gate_h_role_state`) existing; new console tests pending synthetic run | `gate_h_console` normal (`--igfx`) and `gate_h_console_fault` dedicated negative (`--igfx-console-fault`) pending approved runs | Implemented and statically validated; runtime validation pending |
| Core `gdi` mdb module | walkers (planned) | `mdb -k` smoke test (planned) | live igfx walker run (planned) | Planned |
| Provider `igfx` walkers | walkers (planned) | build/layout checks | live igfx walker run (planned) | Planned |
| DTrace events | SDT probe schema (planned) | `dtrace -l -P gdi` + trace script (planned) | igfx probe trace (planned) | Planned |
| Role-aware zone accounting/delegation | core zone accounting and quotas (planned) | `gate_h_zone` (planned) | `--igfx --zones` quota/withdrawal (planned) | Planned |
| Performance baselines | `docs/gfx/performance-baselines.md` (protocol defined) | `--perf` (planned) | `--igfx-perf` (planned) | Planned |
| Independent display/accelerator suspend/resume | core role states + provider callbacks (planned) | split-provider suspend/resume test (planned) | dedicated approved hardware run (planned) | Planned |
| Broader hostile-client/teardown/bounded storage | fixed limits and overflow counters | extended hostile/soak tests (planned) | hardware stress (planned) | Planned |
