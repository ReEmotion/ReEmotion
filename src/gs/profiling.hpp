#pragma once
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <cmath>
#include <optional>

namespace reemotion::gs {
enum class Phase : unsigned {
  parse = 1,
  geometry,
  cache,
  record,
  wait,
  display,
  resolve,
  gpu_draw,
  gpu_convert,
  gpu_scan
};
enum class SubmitReason : unsigned {
  finish,
  present,
  arena,
  vertices,
  descriptors,
  eviction,
  readback,
  reset,
  initialize,
  resize,
  teardown
};
inline std::optional<std::uint64_t> gpu_interval_ns(std::uint64_t first,
                                                    std::uint64_t last,
                                                    unsigned bits,
                                                    float period) {
  if (!bits || bits > 64 || !(period > 0) || !std::isfinite(period))
    return {};
  const auto mask = bits == 64 ? UINT64_MAX : ((UINT64_C(1) << bits) - 1);
  const long double ns =
      static_cast<long double>((last - first) & mask) * period;
  if (ns > UINT64_MAX)
    return {};
  return std::uint64_t(ns);
}
#if REEMOTION_ENABLE_PROFILING
inline profiling::PointKind gs_trace() {
  // A renderer may run on SDL's main thread without the EE's TraceSession.
  // Only install a root when no enclosing Runtime session exists. One lazy
  // owner-local session per host thread, never one allocation per primitive.
  if (profiling::capture_enabled() && profiling::binary_active() &&
      !profiling::trace_session_active()) {
    thread_local profiling::TraceSession root(true);
    (void)root;
  }
  profiling::sync_trace_anchor();
  return profiling::PointKind::gs;
}
#define GS_SCOPE(name, phase)                                                  \
  profiling::SegmentScope name(gs_trace(), 0, unsigned(Phase::phase))
#else
#define GS_SCOPE(name, phase) ((void)0)
#endif
} // namespace reemotion::gs
