#include "ee_kernel_helpers.hpp"
#include "reemotion/support/logger.hpp"
#include <algorithm>

namespace reemotion::runtime::detail {
std::uint32_t EeKernelHelpers::deci2(std::uint32_t function,
                                     std::uint32_t parameters,
                                     ReEmotionServiceReplyV1 &reply) {
  constexpr std::uint32_t max_message = 64u << 10;
  const auto result = [&](std::int32_t value) {
    reply.result_lo = std::uint64_t(std::int64_t(value));
    reply.progress = REEMOTION_HLE_COMPLETED;
    reply.payload = 1;
    return 0u;
  };
  const auto get = [](const std::uint8_t *p) {
    std::uint32_t value{};
    for (std::uint32_t i = 0; i < 4; ++i)
      value |= std::uint32_t(p[i]) << (8 * i);
    return value;
  };
  const auto put = [](std::uint8_t *p, std::uint32_t value) {
    for (std::uint32_t i = 0; i < 4; ++i)
      p[i] = value >> (8 * i);
  };
  const auto emit = [&](std::string_view text) {
    if (!devices_.write)
      return std::uint32_t(REEMOTION_HLE_UNSUPPORTED);
    for (unsigned char byte : text) {
      const auto status = devices_.write(&view_, 0x1000f180, 1, byte, 0);
      if (status)
        return status <= 4 ? status : 4u;
    }
    support::log(support::LogLevel::info, "ee-console", "{}", text);
    return 0u;
  };
  const auto size = function == 1 ? 16u : function == 3 ? 8u : 4u;
  if (function != 1 && function != 2 && function != 3 && function != 4 &&
      function != 16)
    return REEMOTION_HLE_UNSUPPORTED;
  auto *args =
      !parameters || (parameters & 3) ? nullptr : memory(parameters, size, 1);
  if (!args)
    return REEMOTION_HLE_GUEST_FAULT;
  if (function == 16) {
    const auto source = get(args);
    if (!source)
      return REEMOTION_HLE_GUEST_FAULT;
    std::string text;
    // Validate the whole bounded string before accepting console bytes. A
    // short valid string at a mapping end must not require a64 KiB mapping.
    for (std::uint32_t i = 0; i < max_message; ++i) {
      if (source > UINT32_MAX - i)
        return REEMOTION_HLE_GUEST_FAULT;
      auto *byte = memory(source + i, 1, 1);
      if (!byte)
        return REEMOTION_HLE_GUEST_FAULT;
      if (!*byte) {
        const auto status = emit(text);
        return status ? status : result(1);
      }
      text.push_back(char(*byte));
    }
    return REEMOTION_HLE_UNSUPPORTED;
  }
  if (function == 1) {
    // Only the console TTYP profile is implemented. General DECI2 routing and
    // user callbacks are not serviced by acknowledging an unknown protocol.
    if (get(args) != 0x210)
      return result(-10); // DECI2_ERR_NOROUTE.
    const auto buffer = get(args + 4);
    if (!buffer || (buffer & 3) || !memory(buffer, 20, 3))
      return result(-5);
    const auto slot = std::find_if(deci2_.begin(), deci2_.end(),
                                   [](const auto &s) { return !s.id; });
    if (slot == deci2_.end() || next_deci2_ > INT32_MAX)
      return result(-4);
    *slot = {next_deci2_++, buffer};
    return result(slot->id);
  }
  const auto id = get(args);
  const auto slot =
      std::find_if(deci2_.begin(), deci2_.end(),
                   [&](const auto &s) { return s.id == id && id; });
  if (slot == deci2_.end())
    return result(-2);
  if (function == 2) {
    *slot = {};
    return result(1);
  }
  auto *buffer = memory(slot->buffer, 20, 3);
  if (!buffer)
    return REEMOTION_HLE_GUEST_FAULT;
  if (function == 4) {
    put(buffer + 12, 0); // Console has no pending host transmission.
    return result(1);
  }
  const auto source = get(buffer + 16);
  if (!source) {
    put(buffer + 4, UINT32_MAX);
    return result(1); // A real rejected send, observed through its status.
  }
  auto *header = memory(source, 12, 1);
  if (!header)
    return REEMOTION_HLE_GUEST_FAULT;
  const auto bytes = get(header);
  if (bytes < 12 || bytes > 0xffff)
    return result(-6);
  if (header[4] != 0x10 || header[5] != 2 || header[6] != 'E' ||
      header[7] != 'H')
    return result(-12);
  auto *data = memory(source, bytes, 1);
  if (!data)
    return REEMOTION_HLE_GUEST_FAULT;
  const std::string text(reinterpret_cast<char *>(data + 12), bytes - 12);
  const auto status = emit(text);
  if (status)
    return status; // Retain any accepted console prefix; never replay.
  put(buffer + 4, 0);
  return result(1);
}
} // namespace reemotion::runtime::detail
