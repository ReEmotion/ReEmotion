#pragma once
#include "reemotion/runtime/ee_code_capture.hpp"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/memory_abi.h"
#include <map>
#include <tuple>

namespace reemotion::runtime {
class EeCodeRecorder {
  using Key =
      std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                 std::uint32_t, std::uint64_t, std::uint64_t>;
  EeCodeCaptureOptions options_;
  support::EeCodeCapture capture_;
  std::map<Key, std::uint32_t> versions_;
  const ReEmotionMemoryViewV1 *memory_{};
  const void *active_context_{};
  std::uint32_t active_ = UINT32_MAX, next_{}, active_stage_{}, bytes_{};

public:
  static Result<EeCodeRecorder> create(const GuestImage &,
                                       const EeCodeCaptureOptions &);
  void bind(const ReEmotionMemoryViewV1 &memory) { memory_ = &memory; }
  std::uint64_t fetched(const ReEmotionEeContextV1 &, std::uint32_t encoding);
  void retired(std::uint64_t token);
  Result<EeCodeCaptureStats> publish() const;
};
} // namespace reemotion::runtime
