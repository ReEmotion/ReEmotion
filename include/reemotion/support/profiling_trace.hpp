#pragma once
#include "reemotion/runtime/profiling_abi.h"
#include <cstdint>
#include <memory>

namespace reemotion::profiling {
namespace detail {
struct TraceTestAccess;
}
enum class PointKind : std::uint32_t {
  ee_region = REEMOTION_PROFILE_EE_REGION,
  iop_region = REEMOTION_PROFILE_IOP_REGION,
  mmio_read = REEMOTION_PROFILE_MMIO_READ,
  mmio_write = REEMOTION_PROFILE_MMIO_WRITE,
  clock = REEMOTION_PROFILE_CLOCK,
  interrupt = REEMOTION_PROFILE_INTERRUPT,
  hle = REEMOTION_PROFILE_HLE,
  vu0 = REEMOTION_PROFILE_VU0,
  ee_point = REEMOTION_PROFILE_EE_POINT,
  execution = 32,
  ee_native,
  ee_interpreter,
  devices,
  vif1,
  gs,
  iop,
  ipu,
  deadlines,
  pacing,
  ipu_decode,
  ipu_convert,
  audio,
  cdvd,
  iop_dispatch,
  runtime_mmio_read,
  runtime_mmio_write,
  ipu_blocks,
  ipu_layout,
  spr_dma,
  iop_native_execute,
  iop_import,
  package_helper,
  package_helper_result,
  iop_sync,
  iop_time,
  iop_schedule,
  iop_thread,
  iop_thread_time,
  iop_rpc,
  iop_rpc_time,
  iop_rpc_method
};
struct TraceDiagnostics {
  std::uint64_t session{}, points{}, completed_spans{}, dropped_spans{},
      invalid_tokens{}, clock_failures{}, unfinished{};
};
bool trace_session_active() noexcept;
// Last explicitly published EE anchor; readers never borrow another CPU's
// state.
std::uint64_t last_virtual_anchor() noexcept;
void sync_trace_anchor() noexcept;
const char *point_kind_name(std::uint32_t) noexcept;
// Update the explicit virtual-time anchor; does not interpolate guest time.
void trace_clock(std::uint64_t cost_fp8, std::uint64_t interval,
                 std::uint64_t virtual_ns);
// Owner-thread timestamp plus category-specific identity/site. A point does not
// read guest memory. Virtual time is the most recent explicit clock anchor.
void point(PointKind, std::uint64_t identity = 0, std::uint32_t site = 0);
class SegmentScope {
#if REEMOTION_ENABLE_PROFILING
  std::uint64_t token_{};
#endif
public:
  SegmentScope(PointKind kind, std::uint64_t identity = 0,
               std::uint32_t site = 0) {
#if REEMOTION_ENABLE_PROFILING
    token_ = reemotion_profile_begin_v1(static_cast<std::uint32_t>(kind),
                                        identity, site);
#else
    (void)kind;
    (void)identity;
    (void)site;
#endif
  }
  ~SegmentScope() {
#if REEMOTION_ENABLE_PROFILING
    reemotion_profile_end_v1(token_);
#endif
  }
  SegmentScope(const SegmentScope &) = delete;
  SegmentScope &operator=(const SegmentScope &) = delete;
};
// Binds a stable owner-local counter, not guest RAM. Lifetime must enclose all
// points which use it. Width1 timestamps carry exact counter-derived virtual
// ns; width0 timestamps carry the last explicit anchor only.
class TraceClockContext {
#if REEMOTION_ENABLE_PROFILING
  void *owner_{};
  const std::uint64_t *previous_{};
  std::uint64_t previous_rate_{};
#endif
public:
  TraceClockContext(const std::uint64_t &cost, std::uint64_t units_per_second);
  ~TraceClockContext();
  TraceClockContext(const TraceClockContext &) = delete;
  TraceClockContext &operator=(const TraceClockContext &) = delete;
};
class TraceSession {
  friend struct detail::TraceTestAccess;

public:
  struct Impl;

private:
#if REEMOTION_ENABLE_PROFILING
  std::unique_ptr<Impl> impl_;
#endif
public:
  explicit TraceSession(bool enable, bool access_coverage = false);
  ~TraceSession();
  TraceSession(const TraceSession &) = delete;
  TraceSession &operator=(const TraceSession &) = delete;
  bool active() const noexcept;
  // Owner-only copy; avoids confusing concurrent sessions at report time.
  TraceDiagnostics snapshot() const;
  void finish();
};
} // namespace reemotion::profiling
