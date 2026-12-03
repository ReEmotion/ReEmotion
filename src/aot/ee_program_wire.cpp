#include "reemotion/aot/ee_program.hpp"
#include <algorithm>
#include <iomanip>
#include <set>
#include <sstream>

namespace reemotion::aot {
namespace {
constexpr std::array magic{std::byte{'R'}, std::byte{'E'}, std::byte{'E'},
                           std::byte{'P'}, std::byte{'R'}, std::byte{'O'},
                           std::byte{'G'}, std::byte{'1'}};
constexpr std::size_t header_bytes = 32, max_images = ee_program_max_images,
                      max_boundaries = 65536;
ir::IrError bad(std::uint64_t at, std::string message) {
  return {ir::IrErrorKind::malformed, at, std::move(message)};
}
std::uint64_t get(std::span<const std::byte> b, std::size_t p, unsigned n) {
  std::uint64_t result = 0;
  for (unsigned i = 0; i < n; ++i)
    result |= std::to_integer<std::uint64_t>(b[p + i]) << (8 * i);
  return result;
}
void put(std::vector<std::byte> &b, std::size_t p, unsigned n,
         std::uint64_t value) {
  for (unsigned i = 0; i < n; ++i)
    b[p + i] = std::byte((value >> (8 * i)) & 255);
}
ir::ProfileBindings binding(const ir::Module &m) {
  return {m.id, m.semantic_profile_id, m.timing_profile_id, m.image.id};
}
Result<void, ir::IrError> check(const EeProgram &p) {
  if (p.images.empty() || p.images.size() > max_images ||
      p.boundaries.size() > max_boundaries ||
      !p.images.front().module.has_entry)
    return failure(
        bad(0, "EE program requires a startup image and bounded tables"));
  std::set<std::uint32_t> ids;
  std::set<std::uint64_t> sources;
  std::set<std::string> names;
  const auto &startup = p.images.front().module;
  for (const auto &image : p.images) {
    const auto &m = image.module;
    if (image.name.empty() || image.name.size() > 1024 ||
        image.name.find('\0') != std::string::npos ||
        !names.insert(image.name).second || !ids.insert(m.id).second ||
        !sources.insert(m.image.id).second ||
        m.semantic_profile_id != startup.semantic_profile_id ||
        m.timing_profile_id != startup.timing_profile_id)
      return failure(
          bad(0, "Duplicate EE image identity or incompatible profiles"));
    auto valid = ir::verify_module(m, binding(m));
    if (!valid)
      return failure(valid.error());
  }
  for (const auto &b : p.boundaries)
    if (!ids.contains(b.image) || (b.pc & 3) || b.message.empty() ||
        b.message.size() > 4096 || b.message.find('\0') != std::string::npos)
      return failure(bad(0, "Invalid EE discovery boundary"));
  return {};
}
} // namespace
bool is_ee_program(std::span<const std::byte> bytes) noexcept {
  return bytes.size() >= magic.size() &&
         std::equal(magic.begin(), magic.end(), bytes.begin());
}
Result<std::vector<std::byte>, ir::IrError>
serialize_ee_program(const EeProgram &program) {
  auto valid = check(program);
  if (!valid)
    return failure(valid.error());
  std::vector<std::byte> out(header_bytes);
  std::copy(magic.begin(), magic.end(), out.begin());
  put(out, 8, 4, 1);
  put(out, 12, 4, program.images.size());
  put(out, 16, 4, program.boundaries.size());
  for (const auto &image : program.images) {
    auto wire = ir::serialize_module(image.module, binding(image.module));
    if (!wire)
      return failure(wire.error());
    const auto size = 16ULL + image.name.size() + wire->size();
    if (size > ir::max_module_bytes - out.size())
      return failure(bad(out.size(), "EE program exceeds the byte budget"));
    const auto p = out.size();
    out.resize(p + size);
    put(out, p, 4, image.name.size());
    put(out, p + 8, 8, wire->size());
    std::transform(
        image.name.begin(), image.name.end(), out.begin() + p + 16,
        [](char c) { return std::byte(static_cast<unsigned char>(c)); });
    std::copy(wire->begin(), wire->end(),
              out.begin() + p + 16 + image.name.size());
  }
  for (const auto &boundary : program.boundaries) {
    const auto size = 16 + boundary.message.size();
    if (size > ir::max_module_bytes - out.size())
      return failure(bad(out.size(), "EE program exceeds the byte budget"));
    const auto p = out.size();
    out.resize(p + size);
    put(out, p, 4, boundary.image);
    put(out, p + 4, 4, boundary.pc);
    put(out, p + 8, 4, boundary.message.size());
    std::transform(
        boundary.message.begin(), boundary.message.end(), out.begin() + p + 16,
        [](char c) { return std::byte(static_cast<unsigned char>(c)); });
  }
  put(out, 24, 8, out.size());
  return out;
}
Result<EeProgram, ir::IrError>
parse_ee_program(std::span<const std::byte> bytes) {
  if (bytes.size() < header_bytes || bytes.size() > ir::max_module_bytes ||
      !is_ee_program(bytes) || get(bytes, 8, 4) != 1 || get(bytes, 20, 4) ||
      get(bytes, 24, 8) != bytes.size())
    return failure(bad(0, "Unsupported or truncated EE program collection"));
  const auto images = get(bytes, 12, 4), boundaries = get(bytes, 16, 4);
  if (!images || images > max_images || boundaries > max_boundaries)
    return failure(bad(12, "Excessive EE program table counts"));
  auto extent = [&](std::uint64_t p, std::uint64_t n) {
    return p <= bytes.size() && n <= bytes.size() - p;
  };
  EeProgram out;
  std::size_t p = header_bytes;
  for (std::uint32_t i = 0; i < images; ++i) {
    if (!extent(p, 16))
      return failure(bad(p, "Truncated EE image record"));
    const auto names = get(bytes, p, 4), wire = get(bytes, p + 8, 8);
    if (!names || names > 1024 || get(bytes, p + 4, 4) ||
        wire < ir::wire_header_bytes || !extent(p + 16, names) ||
        !extent(p + 16 + names, wire))
      return failure(bad(p, "Invalid EE image record lengths"));
    std::string name(reinterpret_cast<const char *>(bytes.data() + p + 16),
                     names);
    const auto blob = bytes.subspan(p + 16 + names, wire);
    // These fields bind the module parser; the parser still verifies every
    // enclosing version, reserved field, identity and source dependency.
    ir::ProfileBindings bindings{static_cast<std::uint32_t>(get(blob, 24, 4)),
                                 static_cast<std::uint32_t>(get(blob, 32, 4)),
                                 static_cast<std::uint32_t>(get(blob, 36, 4)),
                                 get(blob, 88, 8)};
    auto module = ir::parse_module(blob, bindings);
    if (!module)
      return failure(module.error());
    out.images.push_back({std::move(name), std::move(*module)});
    p += 16 + names + wire;
  }
  for (std::uint32_t i = 0; i < boundaries; ++i) {
    if (!extent(p, 16))
      return failure(bad(p, "Truncated EE boundary record"));
    const auto n = get(bytes, p + 8, 4);
    if (!n || n > 4096 || get(bytes, p + 12, 4) || !extent(p + 16, n))
      return failure(bad(p, "Invalid EE boundary length"));
    out.boundaries.push_back(
        {static_cast<std::uint32_t>(get(bytes, p, 4)),
         static_cast<std::uint32_t>(get(bytes, p + 4, 4)),
         {reinterpret_cast<const char *>(bytes.data() + p + 16), n}});
    p += 16 + n;
  }
  if (p != bytes.size())
    return failure(bad(p, "Trailing EE program bytes"));
  auto valid = check(out);
  if (!valid)
    return failure(valid.error());
  return out;
}
Result<std::string, ir::IrError> format_ee_program(const EeProgram &p,
                                                   bool data) {
  auto valid = check(p);
  if (!valid)
    return failure(valid.error());
  std::ostringstream text;
  text << "ee_program 1 images=" << p.images.size() << '\n';
  for (std::size_t i = 0; i < p.images.size(); ++i) {
    const auto &image = p.images[i];
    auto module =
        ir::format_module(image.module, binding(image.module), {data});
    if (!module)
      return failure(module.error());
    text << "image " << image.module.id
         << " role=" << (i ? "overlay" : "startup")
         << " name=" << std::quoted(image.name) << " {\n"
         << *module << "}\n";
  }
  for (const auto &b : p.boundaries)
    text << "analysis_boundary image=" << b.image << " pc=0x" << std::hex
         << b.pc << std::dec << " reason=" << std::quoted(b.message) << '\n';
  return text.str();
}
} // namespace reemotion::aot
