#pragma once
#include "reemotion/runtime/vu_state.h"
#include "reemotion/support/result.hpp"
#include <span>
#include <string>
namespace reemotion::ps2 {
enum class VuUnit : std::uint32_t { vu0, vu1 };
constexpr std::uint32_t vu_memory_bytes(VuUnit unit) {
  return unit == VuUnit::vu0   ? REEMOTION_VU0_MEMORY_BYTES
         : unit == VuUnit::vu1 ? REEMOTION_VU1_MEMORY_BYTES
                               : 0;
}
enum class VuDecodeErrorKind {
  insufficient_input,
  unaligned_pc,
  reserved_encoding,
  unsupported_encoding
};
struct VuDecodeError {
  VuDecodeErrorKind kind;
  std::uint32_t micro_pc;
  std::string message;
};
struct VuPair {
  std::uint32_t micro_pc{}, raw_lower{}, raw_upper{};
  ReEmotionVuOperationV1 upper{}, lower{};
  std::uint8_t controls{}; // I/E/M/D/T in bits4..0
  bool end() const noexcept { return controls & 8; }
  // LOI is decoded raw data under I, never a lower instruction word.
  bool immediate() const noexcept { return controls & 16; }
};
// Decode one owned pair without touching VU state. Reserved fixed fields and
// coverage gaps differ; successful decoding does not prove executability.
[[nodiscard]] Result<VuPair, VuDecodeError>
decode_vu_pair(std::uint32_t lower, std::uint32_t upper,
               std::uint32_t micro_pc);
// Read eight little-endian bytes; the result retains no input span and imposes
// no host alignment requirement.
[[nodiscard]] Result<VuPair, VuDecodeError>
decode_vu_pair(std::span<const std::byte>, std::uint32_t micro_pc);
[[nodiscard]] std::string format_vu_pair(const VuPair &);
} // namespace reemotion::ps2
