#pragma once
#include "reemotion/interpreter/vu_interpreter.hpp"
namespace reemotion::runtime {
using VuNativeEntryV7 = std::uint32_t (*)(const void *, void *,
                                          ReEmotionVuStateV7 *, std::uint64_t,
                                          ReEmotionVuReplyV1 *);
// Signature25 adds borrowed VIF inputs to the VU1 invocation. No EE CPU or
// device owner pointer enters compiled arithmetic.
using Vu1NativeEntryV7 = std::uint32_t (*)(const void *, void *,
                                           ReEmotionVuStateV7 *, std::uint64_t,
                                           ReEmotionVuReplyV1 *,
                                           const ReEmotionVuVifInputs *);
// source and entry borrow the package mapping; neither owns guest MicroMem.
// The CRC is a candidate filter, and full source bytes must also match.
struct VuNativeBlock {
  std::uint32_t micro_pc{}, crc32c{}, numeric_profile = 1;
  std::span<const std::byte> source;
  VuNativeEntryV7 entry{};
  std::uint64_t native_bytes{};
  ps2::VuUnit unit = ps2::VuUnit::vu0;
  Vu1NativeEntryV7 vu1_entry{};
};
// Borrowed entries/source spans expire when the owning package is destroyed.
[[nodiscard]] const VuNativeBlock *
find_vu_block(std::span<const VuNativeBlock>, std::span<const std::byte> micro,
              std::uint32_t pc, std::uint32_t numeric_profile = 1,
              ps2::VuUnit unit = ps2::VuUnit::vu0);
struct VuExecutionOutcome {
  // Counts describe paths actually invoked; execution.retired counts committed
  // pairs. An unsuccessful candidate invocation may retire no instructions.
  interpreter::vu::Outcome execution;
  std::uint64_t native_blocks{}, interpreted_blocks{};
};
// Selects again at every block boundary using current MicroMem. Missing/stale
// candidates use interpretation; no runtime compilation or original ELF is
// needed. micro, data, state and the package supplying blocks must outlive this
// call.
// Upload and execution must be serialized by the owner. Earlier committed
// effects survive an Unsupported/Failure stop; a stopped pair has no effects.
[[nodiscard]] Result<VuExecutionOutcome, interpreter::vu::Error>
execute_vu0(std::span<const std::byte> micro, std::span<std::byte> data,
            ReEmotionVuStateV7 &, std::span<const VuNativeBlock> = {},
            const interpreter::vu::RunOptions & = {});
// VU1 interprets current 16 KiB MicroMem. The catalogue argument is retained
// for caller compatibility but never selects native VU1 code.
[[nodiscard]] Result<VuExecutionOutcome, interpreter::vu::Error>
execute_vu1(std::span<const std::byte> micro, std::span<std::byte> data,
            ReEmotionVuStateV7 &, std::span<const VuNativeBlock> = {},
            const interpreter::vu::RunOptions & = {0, {}, ps2::VuUnit::vu1});
} // namespace reemotion::runtime
