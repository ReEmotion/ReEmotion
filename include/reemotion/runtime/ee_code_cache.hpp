#pragma once

#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include <memory>

namespace reemotion::runtime {
using EeNativeEntry = std::uint32_t (*)(ReEmotionMachineV1 *,
                                        ReEmotionEeContextV1 *);
using EeRelativeNativeEntry = std::uint32_t (*)(ReEmotionMachineV1 *,
                                                ReEmotionEeContextV1 *,
                                                const ReEmotionEeBindingV1 *);
enum class CodeFingerprint : std::uint32_t { crc32c = 1 };
struct EeCodeBlock {
  std::uint32_t image{}, pc{}, stage{};
  CodeFingerprint algorithm = CodeFingerprint::crc32c;
  std::uint32_t fingerprint{};
  std::span<const std::byte> source;
  EeNativeEntry entry{};
  bool relative{};
  EeRelativeNativeEntry relative_entry{};
};
// Complete instruction dependencies of one fixed guest image and single
// immutable mapping stage, with hashes frozen immediately after installation,
// captured after initial installation and before any guest execution. Callers
// providing this proof must route every native invocation through execute().
struct EeCodeCoverage {
  std::uint32_t image{};
  std::span<const ReEmotionProtectedRangeV0> ranges;
  std::span<const support::MemoryHash128> hashes;
};
// The package owns candidates and source bytes. One execution owner borrows
// both for the cache lifetime; retained native frames must finish first.
class EeCodeCache {
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit EeCodeCache(std::unique_ptr<Impl>);

public:
  ~EeCodeCache();
  static Result<std::unique_ptr<EeCodeCache>>
  create(ReEmotionMemoryViewV1 &, std::span<const EeCodeBlock>,
         EeCodeCoverage = {});
  const EeCodeBlock *find(std::uint32_t pc, std::uint32_t stage);
  const EeCodeBlock *find(std::uint32_t pc);
  bool valid(std::uint32_t image, std::uint32_t pc);
  // Checked invocation also tracks unverified bindings across retained frames.
  // A relative call owns its immutable base/extent binding until return.
  // Call this instead of invoking a catalogue pointer directly.
  std::uint32_t execute(const EeCodeBlock &, ReEmotionMachineV1 &,
                        ReEmotionEeContextV1 &);
  // Required before kernel-mediated writes (read/pread/readv): these may
  // report EFAULT rather than deliver a user-space write protection fault.
  Result<void> prepare_write(std::uint32_t bank, std::uint32_t offset,
                             std::uint32_t bytes);
  ReEmotionEeCodeStateV1 &state() noexcept;
};
std::uint32_t code_fingerprint(CodeFingerprint,
                               std::span<const std::byte>) noexcept;
} // namespace reemotion::runtime
