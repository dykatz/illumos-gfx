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

## Measurement profile

Baseline measurements were recorded on 2027-01-02 from commit `0d9690d`
(`gate_h_perf` fixes) on the fixed target host:

- Dell OptiPlex 5050, Intel Core i5-7500T (Kaby Lake, 4C/4T), 8077 MiB RAM;
- Intel HD Graphics 630, PCI `8086:5912`, subsystem `1028:07a2`, revision 04;
- illumos `tribblix-m41.2` (`SunOS tribblix 5.11`, amd64 kernel/userspace),
  4096-byte page size;
- kernel debug build from `run-tests.sh`, 32-bit libgfx/test binaries
  (`-m32`), no concurrent host load;
- `GFX_PERF_ITERS=100`; display and command metrics capped by the harness
  (50 samples), delayed fence 50 samples;
- synthetic results from `./run-tests.sh --perf` (`vgfx`); hardware results
  from `./run-tests.sh --igfx-perf` (`igfx`, temporary test attach with
  provider/display enabled).

Two approved runs of each mode were collected.  Representative final-run
values are below; the first successful runs showed similar medians except for
one hardware four-engine p99 scheduling outlier (6.828 ms vs 0.309 ms), which
is why the hardware concurrency p99 budget is intentionally wider.  Synthetic
results are not hardware evidence.  `igfx` has no general GPU DMA copy path,
so CPU-mapped bandwidth and fixed/command readback jobs are reported instead.

## Synthetic `vgfx` baseline

| Metric | n | min ns | median ns | p95 ns | p99 ns | mean ns | ops/s | cpu/op ns |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| bo_create_4k | 100 | 1296 | 1312 | 1380 | 2213 | 1331.1 | 751280.9 | 2101.2 |
| bo_destroy_4k | 100 | 847 | 856 | 863 | 924 | 857.4 | 1166276.0 | 1581.9 |
| bo_create_1m | 100 | 180550 | 186636 | 202869 | 223927 | 189357.6 | 5281.0 | 190215.6 |
| bo_create_display_4k | 100 | 1282 | 1304 | 1381 | 4209 | 1340.9 | 745751.1 | 2071.3 |
| bo_create_destroy_4k | 100 | 2125 | 2181 | 2237 | 2491 | 2180.6 | 458581.0 | 2904.9 |
| bo_export_import | 100 | 1947 | 1968 | 2024 | 2075 | 1976.2 | 506029.3 | 2702.7 |
| bo_attach_detach | 100 | 1668 | 1690 | 1716 | 1753 | 1691.3 | 591250.7 | 2413.2 |
| sync_create_signal_wait | 100 | 3161 | 3196 | 3271 | 3382 | 3205.3 | 311985.2 | 3931.2 |
| fence_delayed_1ms | 50 | 956924 | 994646 | 1002717 | 1025925 | 995183.4 | 1004.8 | 21008.9 |
| job_fixed_submit_wait | 100 | 939015 | 995915 | 1001689 | 1030769 | 991915.9 | 1008.1 | 20413.7 |
| job_engine_0 | 25 | 976699 | 996770 | 999015 | 1000561 | 995931.5 | 1004.1 | 7786.3 |
| job_engine_1 | 25 | 986828 | 996764 | 998490 | 1003173 | 996233.8 | 1003.8 | 7803.0 |
| job_engine_2 | 25 | 971821 | 996525 | 999975 | 1026283 | 993248.6 | 1006.8 | 18488.6 |
| job_engine_3 | 25 | 961470 | 987304 | 998567 | 1024132 | 986356.8 | 1013.8 | 37218.7 |
| job_concurrent_4engine | 50 | 946509 | 979190 | 991678 | 997831 | 979263.3 | 4084.7 | 14158.4 |
| job_command_store | 50 | 873175 | 991473 | 993992 | 1023617 | 989428.6 | 1010.7 | 19589.0 |
| display_commit_complete | 50 | 965139 | 985153 | 991450 | 1003479 | 984604.1 | 1015.6 | 21201.3 |

- BO domain: `vgfx-accel0`; display mode `1920x1080`, connector 0.
- CPU-mapped bandwidth (8192-byte BO, 2000 passes): write 2.089 GB/s, read
  1.373 GB/s (checksum `0xd660c000`).
- Summary: wall 475.730 ms, CPU 75.149 ms; zone/global/kstat peak BO bytes
  8,298,496; zone peak BO count 4; domain peak bytes 1,048,576;
  `zone_accounting_dropped=0`; display event queue peak 32, dropped 80;
  queue-depth peak 1.

## Hardware `igfx` baseline

| Metric | n | min ns | median ns | p95 ns | p99 ns | mean ns | ops/s | cpu/op ns |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| bo_create_4k | 100 | 1378 | 1396 | 1455 | 2548 | 1415.9 | 706269.6 | 2138.4 |
| bo_destroy_4k | 100 | 853 | 860 | 883 | 943 | 862.4 | 1159541.3 | 1588.5 |
| bo_create_1m | 100 | 175378 | 179666 | 190542 | 220920 | 181140.4 | 5520.6 | 181947.3 |
| bo_create_display_4k | 100 | 1368 | 1383 | 1443 | 19442 | 1588.3 | 629611.9 | 2310.3 |
| bo_create_destroy_4k | 100 | 2171 | 2195 | 2245 | 3194 | 2210.6 | 452367.9 | 2929.3 |
| bo_export_import | 100 | 1924 | 1939 | 1997 | 2005 | 1945.7 | 513956.5 | 2665.9 |
| bo_attach_detach | 100 | 1740 | 1762 | 1789 | 1850 | 1763.7 | 566980.2 | 2480.6 |
| sync_create_signal_wait | 100 | 3142 | 3175 | 3239 | 5959 | 3207.2 | 311801.4 | 3924.9 |
| fence_delayed_1ms | 50 | 800920 | 997928 | 1002164 | 1093966 | 994450.4 | 1005.6 | 7671.0 |
| job_fixed_submit_wait | 100 | 108578 | 113063 | 121194 | 124250 | 113771.6 | 8789.5 | 10480.7 |
| job_engine_0 | 25 | 110208 | 113505 | 122045 | 124453 | 114839.9 | 8707.8 | 10569.0 |
| job_engine_1 | 25 | 202027 | 207718 | 215357 | 273981 | 210440.2 | 4751.9 | 11013.8 |
| job_engine_2 | 25 | 118853 | 122417 | 129785 | 136984 | 123181.2 | 8118.1 | 10227.4 |
| job_engine_3 | 25 | 106562 | 108893 | 116130 | 117611 | 110023.9 | 9088.9 | 10657.2 |
| job_concurrent_4engine | 50 | 247624 | 276795 | 300627 | 308714 | 278458.6 | 14364.8 | 9591.8 |
| job_command_store | 50 | 95510 | 100759 | 106612 | 320565 | 105317.2 | 9495.1 | 9809.1 |
| display_commit_complete | 50 | 16804020 | 16867680 | 16916938 | 16972459 | 16865799.1 | 59.3 | 11853.2 |

- BO domain: `igfx0-mem`; display mode `1920x1080`, connector 1.
- CPU-mapped bandwidth (8192-byte BO, 2000 passes): write 3.449 GB/s, read
  2.265 GB/s (checksum `0xd660c000`).
- Summary: wall 1129.940 ms, CPU 74.930 ms; zone/global/kstat peak BO bytes
  8,298,496; zone peak BO count 4; domain peak bytes 1,048,576;
  `zone_accounting_dropped=0`; display event queue peak 32, dropped 80;
  queue-depth peak 1.
- Hardware display commit latency is approximately one 60 Hz frame interval
  (~16.87 ms median); fixed jobs are ~113 µs median and concurrent four-engine
  batches are ~277 µs median.

## Regression budgets

These budgets are target-specific guardrails for the fixed host/build profile
above, derived from the measured baselines with conservative margin for host
scheduling variance.  A different host, build type, kernel debug/release mode
or provider profile requires a new baseline; synthetic results are never
compared as hardware budgets.  Budgets are compared manually against the
harness output (or by an operator script); a regression exceeding a p99 or
median budget requires investigation before acceptance.

| Budget item | Synthetic `vgfx` | Hardware `igfx` |
| --- | --- | --- |
| `bo_create_4k` median / p99 | <= 4 µs / <= 10 µs | <= 5 µs / <= 25 µs |
| `bo_destroy_4k` median / p99 | <= 2 µs / <= 5 µs | <= 2 µs / <= 10 µs |
| `bo_create_1m` median / p99 | <= 500 µs / <= 1 ms | <= 1 ms / <= 2 ms |
| `bo_create_display_4k` median / p99 | <= 4 µs / <= 15 µs | <= 5 µs / <= 50 µs |
| `bo_create_destroy_4k` median / p99 | <= 5 µs / <= 10 µs | <= 5 µs / <= 15 µs |
| `bo_export_import` median / p99 | <= 5 µs / <= 15 µs | <= 5 µs / <= 20 µs |
| `bo_attach_detach` median / p99 | <= 5 µs / <= 15 µs | <= 5 µs / <= 20 µs |
| `sync_create_signal_wait` median / p99 | <= 8 µs / <= 25 µs | <= 8 µs / <= 30 µs |
| `fence_delayed_1ms` p99 | <= 2 ms | <= 2 ms |
| `job_fixed_submit_wait` median / p99 | <= 2 ms / <= 5 ms | <= 500 µs / <= 2 ms |
| per-engine job median / p99 | <= 2 ms / <= 5 ms | <= 1 ms / <= 5 ms |
| four-engine batch median / p99 | <= 2 ms / <= 10 ms | <= 2 ms / <= 20 ms |
| `job_command_store` median / p99 | <= 2 ms / <= 5 ms | <= 500 µs / <= 5 ms |
| `display_commit_complete` median / p99 | <= 3 ms / <= 10 ms | <= 25 ms / <= 40 ms |
| CPU-mapped write/read bandwidth | >= 0.5 GB/s each | >= 0.5 GB/s each |
| zone/global/kstat peak BO bytes | <= 16 MiB | <= 16 MiB |
| `zone_accounting_dropped` | 0 | 0 |
| display event queue peak / dropped | <= 256 / <= 1024 | <= 256 / <= 1024 |
| queue-depth peak | <= 4 | <= 4 |

The 20 ms hardware four-engine p99 budget explicitly accommodates the
observed 6.828 ms scheduling outlier; repeated outliers or median growth
above 2 ms indicate a regression requiring investigation.
