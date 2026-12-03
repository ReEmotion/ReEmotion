#pragma once
#include "reemotion/support/profiling_trace.hpp"
namespace reemotion::profiling::detail {
// Private deterministic boundary access; never part of Runtime/guest ABI.
struct TraceTestAccess {
  static void set_sequence(TraceSession &, std::uint64_t);
};
} // namespace reemotion::profiling::detail
