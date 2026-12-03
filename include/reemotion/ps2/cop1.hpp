#pragma once
#include "reemotion/ps2/ee_decode.hpp"

namespace reemotion::ps2 {
// Numeric registry v1, resolved from semantic profile bindings in container3.7.
enum class Cop1Precision : std::uint32_t {
  compatible = 1,
  fast = 2,
  accurate = 3
};
[[nodiscard]] const char *cop1_profile_name(Cop1Precision) noexcept;
[[nodiscard]] bool cop1_numeric_opcode(EeOpcode) noexcept;
inline constexpr std::string_view cop1_numeric_profile =
    "ee-cop1-host-saturating-v1";
inline constexpr std::uint32_t fcsr_writable = 0x0083c078;
inline constexpr std::uint32_t fcsr_fixed = 0x01000001;
inline constexpr std::uint32_t fcr0_profile =
    0x00002e00; // Selected synthetic revision zero.
struct Cop1Result {
  std::uint32_t bits{}, cause_mask{}, cause_value{}, sticky_set{};
};
enum class Cop1ErrorKind {
  unsupported_opcode,
  unsupported_profile,
  host_environment
};
struct Cop1Error {
  Cop1ErrorKind kind;
  const char *message;
};
// Arithmetic consumes normalized values; raw operations retain source bit
// patterns. The helper returns an explicit FCSR delta and never touches a CPU
// context. Host rounding, exception masks and accrued exception flags are
// restored on return.
[[nodiscard]] Result<Cop1Result, Cop1Error>
evaluate_cop1(EeOpcode opcode, std::uint32_t fs, std::uint32_t ft,
              std::uint32_t acc = 0, Cop1Precision = Cop1Precision::compatible);
} // namespace reemotion::ps2
