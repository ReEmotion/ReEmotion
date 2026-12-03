#pragma once
#include "reemotion/support/result.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace reemotion::runtime {
// Owned launch data for the SDK's guest32 sargs record. argv[argc] reserves one
// of its sixteen pointer slots. No host pointer or implicit argv[0] is stored.
class EeLaunchArguments {
public:
  // Guest32 SDK sargs: argc followed by sixteen 32-bit argv pointers. One
  // pointer is the terminating null, leaving fifteen user-selected strings.
  static constexpr unsigned pointer_slots = 16;
  static constexpr unsigned guest_word_bytes = sizeof(std::uint32_t);
  static constexpr unsigned argv_offset = guest_word_bytes;
  static constexpr unsigned max_count = pointer_slots - 1;
  static constexpr unsigned payload_offset =
      argv_offset + pointer_slots * guest_word_bytes;
  // Selected launch limit, including each string's NUL; not a PS2 RAM limit.
  static constexpr unsigned max_payload = 256;
  static constexpr unsigned record_bytes = payload_offset + max_payload;
  // Empty invocation writes only argc=0 and argv[0]=0; trailing bytes survive.
  static constexpr unsigned empty_record_bytes = argv_offset + guest_word_bytes;

private:
  std::array<std::byte, record_bytes> bytes_{};
  std::uint32_t count_{};
  std::uint32_t size_ = empty_record_bytes;
  EeLaunchArguments() = default;

public:
  [[nodiscard]] static Result<EeLaunchArguments>
  create(std::span<const std::string> arguments);
  std::uint32_t encoded_size() const noexcept { return size_; }
  // The caller validates writable guest backing/protection for the whole span.
  // On error output is untouched; successful pointers retain the guest alias.
  [[nodiscard]] Result<void> write(std::span<std::byte> output,
                                   std::uint32_t guest_address) const;
};
} // namespace reemotion::runtime
