#include "reemotion/support/ee_code_capture.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <tuple>

namespace reemotion::support {
namespace {
constexpr std::array magic{std::byte{'R'}, std::byte{'E'}, std::byte{'E'},
                           std::byte{'C'}, std::byte{'A'}, std::byte{'P'},
                           std::byte{'0'}, std::byte{'1'}};
constexpr std::uint32_t header_bytes = 72, record_bytes = 48;
Error malformed() {
  return {{}, "Malformed or unsupported EE code capture v1"};
}
void put(std::vector<std::byte> &out, std::uint64_t v, unsigned n = 4) {
  for (unsigned i = 0; i < n; ++i)
    out.push_back(std::byte((v >> (8 * i)) & 255));
}
std::uint64_t get(std::span<const std::byte> b, std::size_t p, unsigned n = 4) {
  std::uint64_t v = 0;
  for (unsigned i = 0; i < n; ++i)
    v |= std::uint64_t(std::to_integer<unsigned char>(b[p + i])) << (8 * i);
  return v;
}
bool valid(const EeCapturedCode &r) {
  const auto capacity = r.bank == 1   ? 32U * 1024 * 1024
                        : r.bank == 2 ? 16U * 1024
                                      : 0U;
  return capacity && !(r.pc & 3) && !(r.offset & 3) && r.retired_entries &&
         !r.bytes.empty() && !(r.bytes.size() & 3) &&
         r.bytes.size() <= ee_capture_max_block_bytes &&
         std::uint64_t(r.pc) + r.bytes.size() <= (1ULL << 32) &&
         r.offset < capacity && r.bytes.size() <= capacity - r.offset &&
         r.hash == memory_hash(r.bytes);
}
} // namespace
bool is_ee_code_capture(std::span<const std::byte> b) noexcept {
  return b.size() >= magic.size() &&
         std::equal(magic.begin(), magic.end(), b.begin());
}
Result<std::vector<std::byte>> encode_ee_code_capture(const EeCodeCapture &c) {
  if (memory_hash_backend() != MemoryHashBackend::gxhash128)
    return failure(Error{{}, "EE code capture requires host AES support"});
  if (!c.mapping_identity || c.semantic_profile < 1 || c.semantic_profile > 3 ||
      c.timing_profile != 1 || c.records.size() > ee_capture_max_records)
    return failure(malformed());
  std::uint64_t total = header_bytes;
  for (const auto &r : c.records) {
    if (!valid(r))
      return failure(malformed());
    total += record_bytes + r.bytes.size();
  }
  std::vector<std::byte> out(magic.begin(), magic.end());
  out.reserve(total);
  put(out, 1);
  put(out, c.truncated ? 1 : 0);
  put(out, c.mapping_identity, 8);
  put(out, c.semantic_profile);
  put(out, c.timing_profile);
  put(out, c.records.size());
  put(out, 1); // Domain1: EE.
  put(out, total, 8);
  put(out, c.startup_entry);
  put(out, c.elf_hash ? 1 : 0);
  put(out, c.elf_hash ? c.elf_hash->low64 : 0, 8);
  put(out, c.elf_hash ? c.elf_hash->high64 : 0, 8);
  for (const auto &r : c.records) {
    put(out, r.pc);
    put(out, r.stage);
    put(out, r.bank);
    put(out, r.offset);
    put(out, r.bytes.size());
    put(out, 1); // Entry actually retired.
    put(out, r.hash.low64, 8);
    put(out, r.hash.high64, 8);
    put(out, r.retired_entries, 8);
    out.insert(out.end(), r.bytes.begin(), r.bytes.end());
  }
  return out;
}
Result<EeCodeCapture> parse_ee_code_capture(std::span<const std::byte> b) {
  if (memory_hash_backend() != MemoryHashBackend::gxhash128)
    return failure(Error{{}, "EE code capture requires host AES support"});
  if (b.size() < header_bytes || !is_ee_code_capture(b) || get(b, 8) != 1 ||
      get(b, 12) > 1 || !get(b, 16, 8) || get(b, 24) < 1 || get(b, 24) > 3 ||
      get(b, 28) != 1 || get(b, 32) > ee_capture_max_records ||
      get(b, 36) != 1 || get(b, 40, 8) != b.size() || get(b, 52) > 1 ||
      (!get(b, 52) && (get(b, 56, 8) || get(b, 64, 8))) || (get(b, 48) & 3) ||
      b.size() > header_bytes + ee_capture_max_records * record_bytes +
                     ee_capture_max_bytes)
    return failure(malformed());
  EeCodeCapture c{get(b, 16, 8),
                  static_cast<std::uint32_t>(get(b, 24)),
                  static_cast<std::uint32_t>(get(b, 28)),
                  get(b, 12) != 0,
                  {}};
  c.startup_entry = static_cast<std::uint32_t>(get(b, 48));
  if (get(b, 52))
    c.elf_hash = MemoryHash128{get(b, 56, 8), get(b, 64, 8)};
  std::size_t at = header_bytes;
  for (std::uint32_t i = 0; i < get(b, 32); ++i) {
    if (b.size() - at < record_bytes)
      return failure(malformed());
    const auto size = get(b, at + 16);
    if (!size || size > ee_capture_max_block_bytes ||
        size > b.size() - at - record_bytes || get(b, at + 20) != 1)
      return failure(malformed());
    EeCapturedCode r{static_cast<std::uint32_t>(get(b, at)),
                     static_cast<std::uint32_t>(get(b, at + 4)),
                     static_cast<std::uint32_t>(get(b, at + 8)),
                     static_cast<std::uint32_t>(get(b, at + 12)),
                     {get(b, at + 24, 8), get(b, at + 32, 8)},
                     get(b, at + 40, 8),
                     {}};
    at += record_bytes;
    r.bytes.assign(b.begin() + at, b.begin() + at + size);
    at += size;
    if (!valid(r))
      return failure(malformed());
    c.records.push_back(std::move(r));
  }
  if (at != b.size())
    return failure(malformed());
  return c;
}

namespace {
constexpr std::array file_magic{std::byte{'R'}, std::byte{'E'}, std::byte{'E'},
                                std::byte{'F'}, std::byte{'I'}, std::byte{'L'},
                                std::byte{'E'}, std::byte{'1'}};
constexpr std::uint32_t file_header_bytes = 48, origin_bytes = 64;
bool valid_origin(const EeCodeOrigin &o, std::uint32_t size) {
  const auto capacity = o.bank == 1   ? 32U * 1024 * 1024
                        : o.bank == 2 ? 16U * 1024
                                      : 0U;
  return o.mapping_identity && o.semantic_profile >= 1 &&
         o.semantic_profile <= 3 && o.timing_profile == 1 &&
         !(o.startup_entry & 3) && !(o.pc & 3) && !(o.offset & 3) &&
         o.retired_entries && capacity && o.offset < capacity &&
         size <= capacity - o.offset &&
         std::uint64_t(o.pc) + size <= (1ULL << 32);
}
} // namespace
bool same_ee_code_origin(const EeCodeOrigin &a,
                         const EeCodeOrigin &b) noexcept {
  return a.elf_hash == b.elf_hash && a.startup_entry == b.startup_entry &&
         a.mapping_identity == b.mapping_identity &&
         a.semantic_profile == b.semantic_profile &&
         a.timing_profile == b.timing_profile && a.pc == b.pc &&
         a.stage == b.stage && a.bank == b.bank && a.offset == b.offset;
}
EeCodeOrigin ee_code_origin(const EeCodeCapture &c, const EeCapturedCode &r) {
  return {c.mapping_identity,
          c.semantic_profile,
          c.timing_profile,
          c.startup_entry,
          c.elf_hash,
          r.pc,
          r.stage,
          r.bank,
          r.offset,
          r.retired_entries,
          c.truncated};
}
EeCodeCapture ee_code_capture(const EeCodeFile &f, const EeCodeOrigin &o) {
  return {
      o.mapping_identity,
      o.semantic_profile,
      o.timing_profile,
      o.truncated,
      {{o.pc, o.stage, o.bank, o.offset, f.hash, o.retired_entries, f.bytes}},
      o.startup_entry,
      o.elf_hash};
}
bool is_ee_code_file(std::span<const std::byte> b) noexcept {
  return b.size() >= file_magic.size() &&
         std::equal(file_magic.begin(), file_magic.end(), b.begin());
}
Result<std::vector<std::byte>> encode_ee_code_file(const EeCodeFile &f) {
  if (memory_hash_backend() != MemoryHashBackend::gxhash128)
    return failure(Error{{}, "EE code capture requires host AES support"});
  if (f.bytes.empty() || (f.bytes.size() & 3) ||
      f.bytes.size() > ee_capture_max_block_bytes ||
      f.hash != memory_hash(f.bytes) || f.origins.empty() ||
      f.origins.size() > ee_code_max_origins)
    return failure(malformed());
  for (std::uint32_t i = 0; i < f.origins.size(); ++i) {
    if (!valid_origin(f.origins[i], f.bytes.size()))
      return failure(malformed());
    for (std::uint32_t j = 0; j < i; ++j)
      if (same_ee_code_origin(f.origins[i], f.origins[j]))
        return failure(malformed());
  }
  std::vector<std::byte> out(file_magic.begin(), file_magic.end());
  put(out, 1);
  put(out, file_header_bytes);
  put(out, file_header_bytes + f.bytes.size() + f.origins.size() * origin_bytes,
      8);
  put(out, f.hash.low64, 8);
  put(out, f.hash.high64, 8);
  put(out, f.bytes.size());
  put(out, f.origins.size());
  out.insert(out.end(), f.bytes.begin(), f.bytes.end());
  for (const auto &o : f.origins) {
    put(out, o.mapping_identity, 8);
    put(out, o.semantic_profile);
    put(out, o.timing_profile);
    put(out, o.startup_entry);
    put(out, (o.elf_hash ? 1 : 0) | (o.truncated ? 2 : 0));
    put(out, o.elf_hash ? o.elf_hash->low64 : 0, 8);
    put(out, o.elf_hash ? o.elf_hash->high64 : 0, 8);
    put(out, o.pc);
    put(out, o.stage);
    put(out, o.bank);
    put(out, o.offset);
    put(out, o.retired_entries, 8);
  }
  return out;
}
Result<EeCodeFile> parse_ee_code_file(std::span<const std::byte> b) {
  if (memory_hash_backend() != MemoryHashBackend::gxhash128)
    return failure(Error{{}, "EE code capture requires host AES support"});
  if (b.size() < file_header_bytes || !is_ee_code_file(b) || get(b, 8) != 1 ||
      get(b, 12) != file_header_bytes || get(b, 16, 8) != b.size())
    return failure(malformed());
  const auto size = get(b, 40), count = get(b, 44);
  if (!size || (size & 3) || size > ee_capture_max_block_bytes || !count ||
      count > ee_code_max_origins ||
      file_header_bytes + size + count * origin_bytes != b.size())
    return failure(malformed());
  EeCodeFile f{
      {get(b, 24, 8), get(b, 32, 8)},
      {b.begin() + file_header_bytes, b.begin() + file_header_bytes + size},
      {}};
  if (f.hash != memory_hash(f.bytes))
    return failure(malformed());
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto at = file_header_bytes + size + i * origin_bytes;
    const auto flags = get(b, at + 20);
    if (flags > 3 ||
        (!(flags & 1) && (get(b, at + 24, 8) || get(b, at + 32, 8))))
      return failure(malformed());
    EeCodeOrigin o{get(b, at, 8),
                   static_cast<std::uint32_t>(get(b, at + 8)),
                   static_cast<std::uint32_t>(get(b, at + 12)),
                   static_cast<std::uint32_t>(get(b, at + 16)),
                   {},
                   static_cast<std::uint32_t>(get(b, at + 40)),
                   static_cast<std::uint32_t>(get(b, at + 44)),
                   static_cast<std::uint32_t>(get(b, at + 48)),
                   static_cast<std::uint32_t>(get(b, at + 52)),
                   get(b, at + 56, 8),
                   (flags & 2) != 0};
    if (flags & 1)
      o.elf_hash = MemoryHash128{get(b, at + 24, 8), get(b, at + 32, 8)};
    if (!valid_origin(o, size) ||
        std::any_of(f.origins.begin(), f.origins.end(), [&](const auto &old) {
          return same_ee_code_origin(old, o);
        }))
      return failure(malformed());
    f.origins.push_back(o);
  }
  return f;
}
} // namespace reemotion::support
