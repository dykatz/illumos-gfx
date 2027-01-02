# gfx performance baselines

This document records the measurement protocol and baseline results for Gate
H.  Correctness, bounded resources and safety take precedence over performance.
No baseline or regression budget is claimed before measurement.

## Protocol

- Fixed host profile and build type, recorded with git commit and date.
- Separate synthetic (`--perf`) and hardware (`--igfx-perf`) results; synthetic
  results are never presented as hardware evidence.
- Warmup followed by configurable iterations (`GFX_PERF_ITERS`); report min,
  median, p95, p99, mean and throughput.
- Record CPU time and memory high-water marks from core/domain/zone accounting
  and kstat peaks.
- Use `gethrtime()` for latency and process CPU time for CPU overhead.
- Run without concurrent host load; repeat to characterize variance.

## Metrics

- BO allocation/destroy latency and throughput by size/domain.
- Export/import and attachment latency.
- Fence create/signal/wait and delayed-fence scheduling latency.
- Job submit-to-completion latency, throughput, per-engine and four-engine
  concurrency, queue-depth peak.
- Display commit completion/presentation latency and event queue peak/drops.
- CPU-mapped BO read/write bandwidth and fixed/command job readback latency;
  note that `igfx` currently has no general GPU DMA copy path.
- CPU overhead per ioctl and memory high-water marks.

## Harness

`gate_h_perf` is the in-tree measurement harness.  It is run by
`run-tests.sh --perf` for the synthetic `vgfx` providers and by
`run-tests.sh --igfx-perf` for live `igfx` hardware.  `GFX_PERF_ITERS`
controls the iteration count (default 100; display and command metrics are
capped to keep a run bounded).  The harness emits one line per metric with
`min_ns`, `median_ns`, `p95_ns`, `p99_ns`, `mean_ns`, `throughput_ops` and
`cpu_per_op_ns`, plus a summary line with wall/CPU time, accounting and kstat
memory high-water marks, display event queue peak/drops and queue-depth peak.
CPU-mapped BO bandwidth is reported as `gbps` with a read checksum.

The harness uses the same libgfx/UAPI paths as the conformance tests:
4 KiB/1 MiB BO allocation and destroy, display-role BO allocation,
export/import and attach/detach cycles, binary sync and 1 ms delayed fence,
fixed and validated command-store jobs on every engine, four-engine
concurrent job batches, display replacement commit completion, and 4 MiB
CPU read/write bandwidth.  Hardware `igfx` results are reported separately
from synthetic `vgfx` results; synthetic measurements are not hardware
evidence.

## Status

Implementation and static validation are complete; baseline measurements are
pending the first approved `--perf` and `--igfx-perf` runs.  Regression budgets
will be added only after those measurements are recorded in this document.
