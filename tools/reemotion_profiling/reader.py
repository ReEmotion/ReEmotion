"""Versioned little-endian profiling records with bounded LZ4 stream decoding."""
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
import struct
import ctypes
import ctypes.util
from functools import lru_cache

_HEADER = struct.Struct("<8sIIIIQQQQQ")
_RECORD = struct.Struct("<IHHIIQQQQQQ")
_BLOCK = struct.Struct("<IIII")

@lru_cache(maxsize=1)
def _decoder():
    name = ctypes.util.find_library("lz4")
    if not name:
        return None
    decode = ctypes.CDLL(name).LZ4_decompress_safe_usingDict
    decode.argtypes = (ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                       ctypes.c_char_p, ctypes.c_int)
    decode.restype = ctypes.c_int
    return decode

def _decompress(data, size, dictionary=b""):
    # Use the upstream codec, never a second handwritten LZ4 implementation.
    decode = _decoder()
    if decode is None:
        try:
            import lz4.block
            result = lz4.block.decompress(data, uncompressed_size=size, dict=dictionary)
        except ImportError as e:
            raise FormatError("Compressed profiles require liblz4 or Python lz4") from e
        except Exception as e:
            raise FormatError("Invalid LZ4 block") from e
        if len(result) != size:
            raise FormatError("Wrong decompressed block size")
        return result
    output = ctypes.create_string_buffer(size)
    if decode(data, output, len(data), size, dictionary, len(dictionary)) != size:
        raise FormatError("Invalid LZ4 block or decompressed size")
    return output.raw


def _decode_points(encoded, count):
    # Invert byte planes and field deltas exactly, with fixed-size block storage.
    raw = bytearray(count * 64)
    for byte in range(64):
        raw[byte::64] = encoded[byte * count:(byte + 1) * count]
    previous = [0] * 11
    # The record struct exposes kind/width etc. as eleven integer fields.
    masks = (0xffffffff, 0xffff, 0xffff, 0xffffffff, 0xffffffff,
             *((1 << 64) - 1 for _ in range(6)))
    result = bytearray(len(raw))
    for index, delta in enumerate(_RECORD.iter_unpack(raw)):
        values = [(v + p) & mask for v, p, mask in zip(delta, previous, masks)]
        previous = values.copy()
        values[9] = (values[9] + values[8]) & ((1 << 64) - 1)
        _RECORD.pack_into(result, index * 64, *values)
    return result

# Metric IDs are append-only within format version1.
METRICS = ('iop.advance_calls',
 'iop.zero_budget',
 'iop.one_budget',
 'iop.budget_ticks',
 'iop.iterations',
 'iop.idle_iterations',
 'iop.thread_visits',
 'iop.deadline_queries',
 'iop.work_queries',
 'iop.native_calls',
 'iop.sample_count',
 'iop.sample_ns',
 'iop.idle_fast_calls',
 'iop.idle_fast_ticks',
 'clock.advance_calls',
 'clock.sample_count',
 'clock.devices_ns',
 'clock.vif1_ns',
 'clock.gs_ns',
 'clock.iop_ns',
 'clock.deadlines_ns',
 'clock.intc_observations',
 'clock.intc_attempts',
 'clock.intc_sample_count',
 'clock.intc_sample_ns',
 'clock.pacing_samples',
 'clock.pacing_intervals',
 'clock.pacing_nominal_ns',
 'clock.pacing_work_ns',
 'clock.pacing_slack_samples',
 'clock.pacing_slack_ns',
 'clock.pacing_late_samples',
 'clock.pacing_late_ns',
 'clock.pacing_wait_samples',
 'clock.pacing_wait_ns',
 'clock.pacing_wake_late_ns',
 'clock.pacing_wait_cancelled',
 'clock.pacing_rebases',
 'clock.idle_advances',
 'clock.idle_cost_units',
 'audio.render_calls',
 'audio.generated_frames',
 'audio.output_blocks',
 'audio.dropped_blocks',
 'clock.ipu_observations',
 'clock.ipu_attempts',
 'clock.ipu_sample_count',
 'clock.ipu_sample_ns',
 'clock.ipu_ns',
 'ipu.commands',
 'ipu.macroblocks',
 'ipu.input_bytes',
 'ipu.output_bytes',
 'ipu.decode_ns',
 'ipu.convert_ns',
 'ipu.wait_input',
 'ipu.wait_output',
 'ipu.sync_wait_ns',
 'ipu.queue_high_water',
 'ipu.write_batches',
 'ipu.batched_writes',
 'ipu.exchanges',
 'ipu.local_batches',
 'ipu.local_writes',
 'ipu.local_exchanges',
 'ipu.dma_accepted_bytes',
 'ipu.dma_produced_bytes',
 'cdvd.ready_sectors', 'cdvd.dma_sectors', 'cdvd.cache_high_water',
 'cdvd.stream_read_calls', 'cdvd.stream_empty_reads', 'cdvd.stream_full_stalls')

class FormatError(ValueError):
    """Unsupported, incomplete or malformed profiling evidence."""

@dataclass(frozen=True)
class Header:
    flags: int
    limit: int
    records: int
    dropped: int
    start_virtual_ns: int
    end_virtual_ns: int
    version: int = 4

    @property
    def complete(self):
        return bool(self.flags & 1) and not self.flags & 2

@dataclass(frozen=True)
class Record:
    type: int
    kind: int
    width: int
    site: int
    flags: int
    stream: int
    sequence: int
    identity: int
    value0: int
    value1: int
    value2: int

    @property
    def metric_name(self):
        if self.type != 3:
            raise ValueError("Only metric records have metric names")
        return METRICS[self.site] if self.site < len(METRICS) else f"metric-{self.site}"

    @property
    def address(self):
        if self.type != 1:
            raise ValueError("Only access records have effective addresses")
        return self.identity

class Profile:
    def __init__(self, path, *, allow_incomplete=False):
        self.path = Path(path)
        self.allow_incomplete = allow_incomplete
        with self.path.open("rb") as f:
            data = f.read(_HEADER.size)
        if len(data) != 64:
            raise FormatError("Truncated binary profiling header")
        magic, version, hsize, rsize, flags, limit, records, dropped, start, end = _HEADER.unpack(data)
        if (magic, version) not in ((b"REPROF01", 1), (b"REPROF02", 2), (b"REPROF03", 3), (b"REPROF04", 4)) or hsize != 64 or rsize != 64:
            raise FormatError("Unsupported profiling format/version/record size")
        if flags & ~7 or not 128 <= limit <= 1 << 31 or start >= end:
            raise FormatError("Invalid profiling header limits or flags")
        if bool(flags & 4) != bool(dropped):
            raise FormatError("Inconsistent dropped-record flag/count")
        self.header = Header(flags, limit, records, dropped, start, end, version)
        size = self.path.stat().st_size
        if size > limit or (version < 3 and records > (limit - 64) // 64):
            raise FormatError("Profiling output exceeds its declared bound")
        if not allow_incomplete and not self.header.complete:
            raise FormatError("Profiling capture did not complete successfully")
        if version < 3 and self.header.complete and size != 64 + records * 64:
            raise FormatError("Record count does not match the file extent")
        if version < 3 and not allow_incomplete and (size - 64) % 64:
            raise FormatError("Truncated profiling record")
        if version >= 3:
            self.record_count = sum(count for _, _, count, _ in self._blocks())
            if self.header.complete and self.record_count != records:
                raise FormatError("Block record counts disagree with header")
        else:
            self.record_count = records if self.header.complete else max(0, (size - 64) // 64)

    def _blocks(self):
        with self.path.open("rb") as f:
            f.seek(64)
            while data := f.read(16):
                if len(data) < 16:
                    if self.allow_incomplete and not self.header.complete:
                        return
                    raise FormatError("Truncated compressed block header")
                stored, raw, count, codec = _BLOCK.unpack(data)
                if not 1 <= count <= 1024 or raw != count * 64 or codec not in (0, 1, 2):
                    raise FormatError("Invalid profiling block dimensions or codec")
                if (codec == 0 and stored != raw) or (codec in (1, 2) and not 0 < stored < raw):
                    raise FormatError("Invalid stored block size")
                offset = f.tell()
                if offset + stored > self.path.stat().st_size:
                    if self.allow_incomplete and not self.header.complete:
                        return
                    raise FormatError("Truncated compressed block")
                yield offset, stored, count, codec
                f.seek(offset + stored)

    def _records(self):
        with self.path.open("rb") as f:
            if self.header.version >= 3:
                dictionary = b""
                for offset, stored, count, codec in self._blocks():
                    f.seek(offset)
                    data = f.read(stored)
                    if len(data) != stored:
                        raise FormatError("Profiling file changed during iteration")
                    if codec:
                        data = _decompress(data, count * 64, dictionary if codec == 2 else b"")
                    dictionary = (dictionary + data)[-65536:]
                    if self.header.version >= 4:
                        data = _decode_points(data, count)
                    for at in range(0, len(data), 64):
                        yield data[at:at + 64]
            else:
                f.seek(64)
                for _ in range(self.record_count):
                    data = f.read(64)
                    if len(data) != 64:
                        raise FormatError("Profiling file changed or ended during iteration")
                    yield data

    def __iter__(self):
        for data in self._records():
            r = Record(*_RECORD.unpack(data))
            maximum = 10 if self.header.version >= 4 else 9 if self.header.version >= 3 else 8 if self.header.version == 2 else 7
            if not 1 <= r.type <= maximum:
                raise FormatError(f"Unsupported record type {r.type}")
            if r.type in (1, 8) and (r.kind not in (9, 10) or r.width not in (1, 2, 4, 8, 16)):
                raise FormatError("Malformed access kind or width")
            if self.header.version >= 2 and r.type == 1 and (not r.value0 or r.identity > r.value1 or r.value2 >= r.value0):
                raise FormatError("Malformed access coverage counts/range")
            if r.type == 9 and (r.flags not in (0, 1, 2) or r.width not in (0, 1) or not r.stream or not r.sequence):
                raise FormatError("Malformed timestamp point")
            if r.type == 10 and (r.kind != 37 or r.width not in (0, 1, 2)):
                raise FormatError("Malformed GS record")
            yield r

    def metrics(self):
        """Raw owner snapshots by numeric metric ID; do not sum gauge values."""
        return [r for r in self if r.type == 3]

@dataclass
class AccessSite:
    pc: int
    kind: int
    width: int
    count: int = 0
    minimum: int = (1 << 64) - 1
    maximum: int = 0
    repeated_previous: int = 0
    previous: int | None = None
    examples: Counter = field(default_factory=Counter)
    other_addresses: int = 0

    def add(self, address, max_addresses):
        self.count += 1
        self.minimum = min(self.minimum, address)
        self.maximum = max(self.maximum, address)
        self.repeated_previous += self.previous == address
        self.previous = address
        if address in self.examples or len(self.examples) < max_addresses:
            self.examples[address] += 1
        else:
            self.other_addresses += 1

def summarize_accesses(profile, *, max_sites=16384, max_addresses=8):
    """Bounded PC/address coverage counts, with explicit omissions.

    These are event counts, not CPU percentages. Repeated RAM addresses alone
    do not prove a safe idle loop. Code identity across overlays is not inferred.
    """
    if max_sites < 1 or max_addresses < 1:
        raise ValueError("Summary capacities must be positive")
    sites = {}
    omitted = 0
    coverage_dropped = 0
    coverage_unavailable = False
    for r in profile:
        if r.type == 6 and r.kind == 255:
            coverage_unavailable = True
        if r.type == 6 and r.kind == 7:
            if r.flags & 1:
                coverage_unavailable = True
            else:
                coverage_dropped += r.value0
        if r.type not in (1, 8):
            continue
        key = (r.site, r.kind, r.width)
        if key not in sites:
            if len(sites) == max_sites:
                if r.type == 1:
                    omitted += r.value0 if profile.header.version >= 2 else 1
                continue
            sites[key] = AccessSite(*key)
        site = sites[key]
        if profile.header.version == 1:
            site.add(r.identity, max_addresses)
        elif r.type == 1:
            site.count += r.value0
            site.minimum = min(site.minimum, r.identity)
            site.maximum = max(site.maximum, r.value1)
            site.repeated_previous += r.value2
        elif r.flags & 1:
            site.other_addresses += r.value0
        elif r.identity in site.examples or len(site.examples) < max_addresses:
            site.examples[r.identity] += r.value0
        else:
            site.other_addresses += r.value0
    return {"sites": sorted(sites.values(), key=lambda s: (-s.count, s.pc, s.kind, s.width)),
            "omitted_events": omitted, "file_dropped_records": profile.header.dropped,
            "coverage_dropped_accesses": coverage_dropped,
            "coverage_unavailable": coverage_unavailable,
            "file_complete": profile.header.complete,
            "complete": profile.header.complete and not profile.header.dropped
                        and not coverage_dropped and not coverage_unavailable and not omitted}


KINDS = {1: "ee-region", 2: "iop-region", 3: "mmio-read", 4: "mmio-write",
         5: "clock", 6: "interrupt", 7: "hle", 8: "vu0", 11: "ee-point",
         **dict(enumerate(("execution", "ee-native", "ee-interpreter", "devices",
                           "vif1", "gs", "iop", "ipu", "deadlines", "pacing",
                           "ipu-decode", "ipu-convert", "audio", "cdvd", "iop-dispatch",
                           "runtime-mmio-read", "runtime-mmio-write", "ipu-blocks",
                           "ipu-layout", "spr-dma", "iop-native-execute",
                           "iop-import", "package-helper", "package-helper-result",
                           "iop-sync", "iop-time", "iop-schedule", "iop-thread",
                           "iop-thread-time", "iop-rpc", "iop-rpc-time",
                           "iop-rpc-method"), 32))}

def timestamp_points(profile):
    """Stream actual timestamps; identity/site are caller-supplied context.

    value0: monotonic wall ns; value1: owner thread CPU ns; value2: virtual ns; width1 uses the bound owner counter, width0 uses the
    latest explicit anchor. No instruction-time interpolation is performed. flags: begin0,
    end1, instantaneous2. (stream, sequence) pairs begin/end. Publication order
    across threads is not execution order.
    """
    return (r for r in profile if r.type == 9)

def segment_intervals(profile, *, max_active=64):
    """Stream individual matched pairs, without summing/attributing durations.

    Works with non-LIFO fiber spans. Intervals can overlap and include time
    spent suspended. Missing endpoints or collector/file drops are errors;
    timestamp_points() remains available to inspect incomplete evidence.
    """
    if max_active < 1:
        raise ValueError("Active-span capacity must be positive")
    if profile.header.version < 3 or profile.header.dropped or not profile.header.complete:
        raise FormatError("Intervals require a complete timestamp capture")
    active, previous = {}, {}
    for r in profile:
        if r.type == 6 and r.kind in (0, 6) and any((r.identity, r.value0, r.value1, r.value2)):
            raise FormatError("Collector reported incomplete or invalid spans")
        if r.type != 9:
            continue
        prior = previous.get(r.stream)
        if prior and (r.value0 < prior[0] or r.value1 < prior[1]):
            raise FormatError("Nonmonotonic owner timestamps")
        previous[r.stream] = (r.value0, r.value1)
        if r.flags == 2:
            continue
        key = (r.stream, r.sequence)
        if not r.flags:
            if key in active or len(active) == max_active:
                raise FormatError("Duplicate span token or active-span capacity exhausted")
            active[key] = r
        else:
            begin = active.pop(key, None)
            if begin is None:
                raise FormatError("Missing span begin")
            if (begin.kind, begin.identity, begin.site) != (r.kind, r.identity, r.site):
                raise FormatError("Span endpoint context mismatch")
            yield begin, r
    if active:
        raise FormatError("Missing span end")


GS_PHASES = dict(enumerate(("parse", "geometry", "cache", "record", "wait",
    "display", "resolve", "gpu-draw", "gpu-convert", "gpu-scan"), 1))
GS_METRICS = ("uploaded_bytes", "texture_decodes", "clut_loads", "descriptor_updates",
    "submissions", "fence_waits", "readback_bytes", "primitives", "graphics_draws",
    "compute_dispatches", "pipeline_binds", "descriptor_binds", "vertex_binds",
    "scissor_sets", "push_bytes", "batches", "batched_primitives", "max_batch",
    "pass_ends", "barriers", "decode_pixels", "alias_pixels", "raw_pixels",
    "gpu_ranges", "gpu_missing", "async_submissions", "slot_waits",
    "retired_resources", "retired_peak", "retired_bytes_peak", "target_reuses",
    "image_copies", "scanout_reuses")
GS_BATCH_BINS = (1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024)
GS_SUBMITS = ("finish", "present", "arena", "vertices", "descriptors", "eviction",
    "readback", "reset", "initialize", "resize", "teardown")

def gs_records(profile):
    """Owner snapshots (width0), GPU intervals (1), unavailable GPU samples (2).

    Metrics are cumulative, never durations to sum. flags4 begins an observed
    generation; subtract matching snapshots within that generation. GPU value2
    is device duration ns, not owner CPU or host wall. PointKind37 sites describe
    CPU phases separately. A missing query is never a zero-duration sample.
    """
    return (r for r in profile if r.type == 10)

def gs_cpu_intervals(profile):
    """Yield paired GS phase intervals using the existing timestamp validator."""
    return ((GS_PHASES.get(a.site, f"phase-{a.site}"), a, z)
            for a, z in segment_intervals(profile) if a.kind == 37)


def gs_cpu_summary(profile):
    """Exclusive owner CPU by GS phase; wall values are inclusive, not additive.

    Validate pairing globally first. GS scopes themselves do not suspend or
    cross host-thread boundaries. GPU records never enter these CPU totals.
    """
    for _ in segment_intervals(profile):
        pass
    stacks, result = {}, {}
    for r in timestamp_points(profile):
        if r.kind != 37 or r.flags == 2:
            continue
        stack = stacks.setdefault(r.stream, [])
        if r.flags == 0:
            stack.append([r, 0])
            continue
        if not stack or stack[-1][0].sequence != r.sequence:
            raise FormatError("Non-nested GS phase spans")
        a, child = stack.pop()
        cpu = r.value1 - a.value1
        if child > cpu:
            raise FormatError("GS child CPU exceeds parent")
        if stack:
            stack[-1][1] += cpu
        phase = GS_PHASES.get(a.site, f"phase-{a.site}")
        totals = result.setdefault(phase, dict(cpu_ns=0, inclusive_cpu_ns=0,
                                              wall_ns=0, count=0))
        totals['cpu_ns'] += cpu - child
        totals['inclusive_cpu_ns'] += cpu
        totals['wall_ns'] += r.value0 - a.value0
        totals['count'] += 1
    if any(stacks.values()):
        raise FormatError("Unclosed GS phase")
    return result
