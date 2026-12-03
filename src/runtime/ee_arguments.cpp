#include "reemotion/runtime/ee_arguments.hpp"
#include <algorithm>
#include <cstring>

namespace reemotion::runtime {
namespace {
void store32(std::span<std::byte> bytes, unsigned offset, std::uint32_t value) {
  for (unsigned n = 0; n < 4; ++n)
    bytes[offset + n] = std::byte(value >> (8 * n));
}
std::uint32_t load32(std::span<const std::byte> bytes, unsigned offset) {
  std::uint32_t value = 0;
  for (unsigned n = 0; n < 4; ++n)
    value |= std::uint32_t(bytes[offset + n]) << (8 * n);
  return value;
}
} // namespace
Result<EeLaunchArguments>
EeLaunchArguments::create(std::span<const std::string> arguments) {
  if (arguments.size() > max_count)
    return failure(Error{{}, "EE launch arguments allow at most 15 strings"});
  EeLaunchArguments result;
  unsigned payload = 0;
  for (const auto &argument : arguments) {
    if (argument.find('\0') != std::string::npos)
      return failure(Error{{}, "EE launch arguments cannot contain NUL bytes"});
    if (argument.size() >= max_payload - payload)
      return failure(Error{{},
                           "EE launch argument payload exceeds 256 bytes "
                           "including terminators"});
    const auto offset = payload_offset + payload;
    // Store offsets until SetupThread supplies its actual guest destination.
    store32(result.bytes_, argv_offset + guest_word_bytes * result.count_,
            offset);
    std::memcpy(result.bytes_.data() + offset, argument.data(),
                argument.size());
    payload += static_cast<unsigned>(argument.size()) + 1;
    ++result.count_;
  }
  store32(result.bytes_, 0, result.count_);
  // Empty CRT0 fixtures may supply only argc plus argv[0]. Nonempty records
  // use the SDK's fixed payload offset, without touching unused trailing bytes.
  result.size_ = result.count_ ? payload_offset + payload : empty_record_bytes;
  return result;
}
Result<void> EeLaunchArguments::write(std::span<std::byte> output,
                                      std::uint32_t guest_address) const {
  if ((guest_address % guest_word_bytes) || output.size() < size_ ||
      std::uint64_t(guest_address) + size_ > (1ULL << 32))
    return failure(Error{{}, "Invalid EE launch argument destination"});
  auto relocated = bytes_;
  for (unsigned n = 0; n < count_; ++n)
    store32(relocated, argv_offset + guest_word_bytes * n,
            guest_address + load32(bytes_, argv_offset + guest_word_bytes * n));
  std::copy_n(relocated.begin(), size_, output.begin());
  return {};
}
} // namespace reemotion::runtime
