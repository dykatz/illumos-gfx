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

## Status

No baseline measurements have been recorded yet.  Regression budgets will be
added only after the first approved synthetic and hardware runs are recorded
in this document.
