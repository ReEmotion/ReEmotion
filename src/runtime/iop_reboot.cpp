#include "reemotion/runtime/iop_reboot.hpp"
#include <algorithm>
#include <array>
#include <string_view>

namespace reemotion::runtime {
namespace {
Error invalid(const char *message) { return {{}, message}; }
std::uint32_t word(std::span<const std::byte> b, std::uint32_t at,
                   std::uint32_t count) {
  std::uint32_t value{};
  for (std::uint32_t i = 0; i < count; ++i)
    value |= std::uint32_t(std::to_integer<unsigned>(b[at + i])) << (8 * i);
  return value;
}
} // namespace
Result<std::string> iop_reboot_path(std::span<const std::byte> bytes) {
  if (bytes.size() > 80)
    return failure(invalid("IOP reset arguments exceed 80 bytes"));
  if (bytes.empty())
    return std::string{};
  const auto end = std::find(bytes.begin(), bytes.end(), std::byte{});
  // sceSifResetIop's arglen excludes the NUL in the commercial SDK. The
  // bounded byte count is sufficient; also accept a terminal NUL from callers.
  if (std::any_of(end, bytes.end(), [](auto b) { return b != std::byte{}; }))
    return failure(invalid("IOP reset arguments contain embedded NUL data"));
  std::string_view text(reinterpret_cast<const char *>(bytes.data()),
                        static_cast<std::size_t>(end - bytes.begin()));
  if (text.empty())
    return std::string{};
  constexpr std::string_view loader = "rom0:UDNL";
  if (!text.starts_with(loader) || text.size() <= loader.size() ||
      text[loader.size()] != ' ')
    return failure(invalid("Unsupported IOP reset loader"));
  text.remove_prefix(loader.size());
  while (!text.empty() && text.front() == ' ')
    text.remove_prefix(1);
  if (text.empty() || text.find_first_of(" \t\r\n") != text.npos)
    return failure(invalid("IOP reset requires one explicit image path"));
  return std::string(text);
}

Result<IopRebootImage> parse_iop_reboot(std::span<const std::byte> bytes) {
  if (bytes.size() < 48 || bytes.size() > iop_reboot_max_bytes)
    return failure(invalid("IOPRP image extent is outside bounds"));
  IopRebootImage result;
  std::uint32_t payload{}, ext{}, directory_bytes{};
  bool terminated = false;
  // Controlled ROMDIR profile: directory starts immediately after empty RESET.
  // Unknown directory placement is rejected, never recovered by scanning data.
  for (std::uint32_t at = 0; at < 256 * 16 && at + 16 <= bytes.size();
       at += 16) {
    if (bytes[at] == std::byte{}) {
      for (std::uint32_t i = 0; i < 16; ++i)
        if (bytes[at + i] != std::byte{})
          return failure(invalid("Malformed ROMDIR terminator"));
      directory_bytes = at + 16;
      terminated = true;
      break;
    }
    std::string name;
    bool padding = false;
    for (std::uint32_t i = 0; i < 10; ++i) {
      const auto c = std::to_integer<unsigned>(bytes[at + i]);
      if (!c) {
        padding = true;
        continue;
      }
      if (padding || c < 0x21 || c > 0x7e || c == '/' || c == '\\')
        return failure(invalid("Invalid ROMDIR filename"));
      name.push_back(static_cast<char>(c));
    }
    if (std::any_of(result.files.begin(), result.files.end(),
                    [&](const auto &file) { return file.name == name; }))
      return failure(invalid("Duplicate ROMDIR filename"));
    const auto n = word(bytes, at + 12, 4), e = word(bytes, at + 10, 2);
    if (payload > bytes.size() || n > bytes.size() - payload ||
        e > iop_reboot_max_bytes - ext)
      return failure(invalid("ROMDIR file range is outside image"));
    result.files.push_back({std::move(name), payload, n, ext, e});
    payload += (n + 15) & ~15u;
    ext += e;
  }
  if (!terminated || result.files.size() < 3 ||
      result.files[0].name != "RESET" || result.files[0].bytes != 0 ||
      result.files[1].name != "ROMDIR" ||
      result.files[1].bytes != directory_bytes ||
      result.files[2].name != "EXTINFO" || result.files[2].bytes != ext ||
      payload < bytes.size() || payload - bytes.size() > 15)
    return failure(
        invalid("Unsupported or inconsistent IOPRP directory layout"));
  for (auto &file : result.files)
    file.extinfo_offset += result.files[2].offset;
  // Play!'s content markers identify the image generation. Bound matching to
  // actual files, require decimal digits and reject contradictory evidence.
  constexpr std::array<std::string_view, 3> markers{
      "PsIIfileio  ", "PsIIloadcore", "PsIIsysmem  "};
  for (const auto &file : result.files) {
    const std::string_view data(
        reinterpret_cast<const char *>(bytes.data() + file.offset), file.bytes);
    for (const auto marker : markers) {
      for (auto pos = data.find(marker); pos != data.npos;
           pos = data.find(marker, pos + 1)) {
        const auto start = pos + marker.size();
        if (start + 4 >= data.size())
          continue;
        std::uint32_t version{};
        bool digits = true;
        for (std::uint32_t i = 0; i < 4; ++i) {
          const auto c = data[start + i];
          if (c < '0' || c > '9') {
            digits = false;
            break;
          }
          version = version * 10 + static_cast<unsigned>(c - '0');
        }
        if (!digits || data[start + 4] != '\0' || version < 1000)
          continue;
        if (result.version && result.version != version)
          return failure(invalid("Conflicting IOPRP content versions"));
        result.version = version;
      }
    }
  }
  return result;
}
} // namespace reemotion::runtime
