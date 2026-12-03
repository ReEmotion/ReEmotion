# Module Profiling & Timestamp Traces

ReEmotion provides optional, compile-time-gated profiling for Runtime subsystems, GS command/GPU attribution, and AOT-compiled EE/IOP code. Profiling is compiled out by default (`REEMOTION_ENABLE_PROFILING=OFF`) so uninstrumented builds pay zero runtime collection overhead.

## Switches & Independence

Profiling uses two independent controls:

1. **Runtime collection (`-DREEMOTION_ENABLE_PROFILING=ON`)**: Compiles Runtime phase hooks, GS counters/timestamp queries, and the streaming binary writer (`REPROF04`). Default is `OFF`; when `OFF`, explicit `--profiling-output` requests are rejected and AOT probe hooks resolve to empty stubs.
2. **AOT instrumentation (`reemotion-aot lower --profiling`)**: Opts into the post-optimization profiling Pass independently of the compiler's own CMake configuration. Default is off.

| Flag / Option | Scope | Notes |
| --- | --- | --- |
| `reemotion-aot lower --profiling` | EE / IOP native regions & Runtime boundaries | Emits paired begin/end calls (`musttail`-safe); rejected with `--vu-only` |
| `reemotion-aot lower --profiling --profiling-accesses` | Surviving checked memory helpers | Enables count-only access-site coverage |
| `reemotion-aot lower --profiling --profiling-helpers` | Selected helper bodies | Instruments helper entries for fine-grained attribution |
| `reemotion-aot lower --profiling --profiling-point <hex-PC>` | Selected guest block arrivals | Up to 4,096 aligned PCs per build |
| `reemotion-run ... --profiling-output <file.reprof>` | Output capture path | Must be a nonexistent file (`O_EXCL`/`O_NOFOLLOW`) |

When `REEMOTION_ENABLE_PROFILING=ON` and `--profiling-output` is omitted, package runs write to `<package-dir>/profiling/profile-<PID>-<SEQUENCE>.reprof`.

## Append-Only Timestamp Profiling (Current)

<a id="append-only-timestamp-profiling-current"></a>

Timing collection records raw timestamp points rather than sparse runtime sums. The public C++ API in `reemotion/support/profiling_trace.hpp` provides `TraceSession`, `SegmentScope`, and `point(PointKind, identity, site)`:

```cpp
using namespace reemotion::profiling;
// Runtime creates an owner TraceSession and binds stable EeClock cost storage.
SegmentScope decode(PointKind::ipu_decode, command, macroblock);
point(PointKind::ipu, status, guest_pc);

// Any controlling host thread may toggle capture dynamically:
set_capture_enabled(false);
set_capture_enabled(true);
```

### Capture Lifecycle & Overhead

- **Atomic toggle & lazy open**: A single atomic tracks enable state and generation. Disabled points neither read host clocks nor append records. Files open lazily on the first append; disabling drains the final block, finalizes the header, calls `fdatasync`, and closes the file. Re-enabling rotates to `<stem>-2.<ext>`, `-3`, etc., without overwriting.
- **Category filtering**: `BinaryOptions.point_kinds` selects active `PointKind` categories via a bitmask (recording all events of selected categories with no 1-in-N sampling).
- **Fixed writer memory**: The streaming writer allocates fixed storage (64 KiB input buffer, 64 KiB encoding workspace, 64 KiB LZ4 rolling history, compress-bound output buffer, and upstream LZ4 stream state) with no per-timestamp heap allocation.
- **Measurement discipline**: Collection, compression, and file I/O are synchronous and perturb host timing. Never treat instrumented durations as uninstrumented performance or subtract an estimated per-probe constant; validate retained optimizations with separate profiling-OFF runs.

### `REPROF04` Binary Format & LZ4 Streaming

`REPROF04` uses a 64-byte little-endian header followed by 16-byte block envelopes (`u32 stored_bytes`, `decoded_bytes`, `record_count`, `codec`). Each logical record is 64 bytes, and each decoded block holds at most 65,536 bytes (1,024 records):

- Before LZ4 compression, each block losslessly delta-encodes fields relative to the previous record, encodes thread CPU time relative to monotonic wall time, and transposes bytes into planes (predictors reset per block).
- Codec `0` stores raw encoded bytes when compression would expand the block; codec `1` starts an independent LZ4 block; codec `2` continues the rolling 64 KiB LZ4 dictionary stream (`LZ4_compress_fast_continue` / `LZ4_saveDict`). No external dictionary is needed to decode the file.
- Compressed output defaults to a 1 GiB cap (configurable up to 2 GiB). Any records that cannot fit are counted as dropped; check drop counts before making complete-window claims.
- **Type 9 (Timestamp Point)** carries `kind`, `site`, `stream`, `sequence`, `identity`, monotonic wall ns (`value0`), thread CPU ns (`value1`), and virtual ns (`value2`). Flags `0` / `1` / `2` denote begin / end / instantaneous. Begin and end pair by `(stream, sequence)`, supporting non-LIFO cooperative guest fibers.

### Python Reader (`tools/reemotion_profiling`)

With `tools` on `PYTHONPATH`, `reemotion_profiling` streams versions 1–4 in bounded memory using `liblz4` (or the Python `lz4` package):

```python
from reemotion_profiling import Profile, timestamp_points, segment_intervals

profile = Profile("profile.reprof")
for point in timestamp_points(profile):
    pass  # Raw timestamps and context

for begin, end in segment_intervals(profile):
    wall_ns = end.value0 - begin.value0
    cpu_ns = end.value1 - begin.value1
```

`segment_intervals` validates monotonic endpoints, matching context, and file completion; use `timestamp_points` (or `allow_incomplete=True`) when inspecting intentionally cut captures.

## Binary-Only Coverage Collection (Current)

<a id="binary-only-coverage-collection-current"></a>

Count-only memory access coverage (`--profiling --profiling-accesses` with `BinaryOptions.access_coverage = true`) summarizes surviving checked memory-helper calls after LLVM optimization without dumping every access event:

- Accumulates per `(guest PC, read/write, width)` on the execution owner: total attempts, min/max address, same-as-previous-address count, up to four exact address examples with frequencies, and an explicit other-address count.
- Uses a fixed 32,768-site table and 65,536-entry index (~3.875 MiB when active) with bounded probing and zero per-access allocation, mutex locking, or clock reads.
- Proven direct ordinary loads/stores and Runtime-internal accesses are outside this scope.

```python
from reemotion_profiling import Profile, summarize_accesses

profile = Profile("profile.reprof")
summary = summarize_accesses(profile, max_sites=32768)
for site in summary["sites"][:10]:
    print(hex(site.pc), site.kind, site.width, site.count,
          hex(site.minimum), hex(site.maximum), site.repeated_previous)
```

### Wire Record Types

Each 64-byte record contains `u32 type`, `u16 kind`, `u16 width`, `u32 site`, `u32 flags`, and six `u64` fields (`stream`, `sequence`, `identity`, `value0`, `value1`, `value2`):

| Type | Meaning | Summary |
| --- | --- | --- |
| `1` | Access-site coverage | Read/write attempt counts, min/max addresses, same-address repeats |
| `2` | Clock anchor | Accepted cost units, interval, monotonic host ns, virtual ns |
| `3` | Owner snapshot | Append-only `RuntimeMetric` ID and observed value |
| `4` / `5` | Legacy AOT wall / CPU rows | Retained for older capture compatibility |
| `6` | Diagnostics | Collector drops, retirement counters, unfinished spans |
| `7` | Configuration | Active `PointKind` mask, TID mapping, original ELF GxHash128 |
| `8` | Address example | Frequent address samples for an access site |
| `9` | Timestamp point | Begin/end/instantaneous wall, thread CPU, and virtual timestamps |
| `10` | GS snapshot / GPU range | Cumulative GS counters, submit reasons, batch histograms, and GPU timestamp ranges |

## GS Phase & Command Attribution

<a id="gs-phase-and-command-attribution"></a>

GS profiling uses `PointKind::gs` (parse, geometry, cache, recording, fence wait, display, alias resolution) and record type `10`:

- Cumulative metric sites `0..32` track emitted primitives, draws, dispatches, async submissions, slot checks, retirement, and target reuse; sites `64..74` record submit reasons; sites `128..138` record batch-size histograms (upper bounds `1, 2, 4, ..., 1024`).
- `flags = 4` marks a capture generation baseline; subtract only matching `(stream, generation)` snapshots.
- GPU timestamp ranges (`width = 1` valid, `width = 2` unavailable) are read only after existing fences and are kept strictly separate from exclusive host CPU time.
- The Python reader exposes `gs_records`, `gs_cpu_intervals`, and `gs_cpu_summary` (which subtracts nested GS children).

## AOT Command-Line Instrumentation

<a id="aot-command-line-instrumentation"></a>

```sh
reemotion-aot lower game.ps2ir --iop-irx MODULE.IRX --emit objects --opt O3 --threads 1 --profiling --output game.objects
reemotion-aot link game.objects --output game.host.elf
```

- Applies to EE and IOP native functions (not VU micro execution) after final LLVM optimization, closing regions before `musttail` transfers without altering guest quotas, access checks, or virtual-time accounting.
- Uses optional host imports `reemotion_profile_begin_v1` / `reemotion_profile_end_v1` (signatures `27`/`28`). Container 3.29 and guest C ABIs remain unchanged; an `OFF` Runtime binds these optional imports as no-op stubs.

## Analysis Policy & Budgets

### Segment Shares per Unit Time

<a id="segment-shares-per-unit-time"></a>

For localization within fixed guest-time windows (e.g. consecutive 1 s windows):

```text
CPU share(segment)  = exclusive segment thread-CPU time / total owner thread-CPU time in window
wall share(segment) = exclusive segment wall time       / total owner elapsed wall time in window
```

- Report CPU and wall shares separately (CPU isolates execution work; wall exposes blocking and pacing).
- Subtract nested child intervals from parents before computing disjoint shares; report unclassified intervals and boundary-crossing spans explicitly.
- Validate all retained optimizations with separate profiling-OFF paired runs rather than scaling instrumented shares.

### Pacing-Boundary Margin Collection

<a id="pacing-boundary-margin-collection"></a>

With `REEMOTION_ENABLE_PROFILING=ON`, every observed refresh boundary records `clock.pacing_*` owner-local metrics (`pacing_samples`, covered intervals, nominal ns, non-pacing wall ns, `slack_samples`/`slack_ns`, `late_samples`/`late_ns`, `wait_samples`/`wait_ns`, `wake_late_ns`, `wait_cancelled`, and rebases) and publishes them once at teardown.

### Runtime Memory Target

<a id="cpu-memory-budget"></a>

The working CPU/system memory budget is **256 MiB** (excluding GPU VRAM), covering process RSS, host transports, staging/readback buffers, and caches. This is an engineering target rather than a hard allocator cap; performance changes should keep storage bounded and report memory usage alongside latency.

## Current Baseline Summary

- **Controlled PSS homebrew** (generated video + PCM): runs paced in real time (~7.0 s virtual / ~7.0 s wall, ~3.2 s EE/IOP owner CPU, ratio ~0.46 owner CPU per virtual second), with exact final image and full PCM parity.
- **Assessed opening-movie window**: ~6 s wall / ~6 s guest with ~3.91–3.93 s owner CPU (ratio ~0.65). The 0.5 owner-CPU/guest-second target for commercial movie playback and full PCSX2 efficiency parity remain open; active optimization work is currently paused.
