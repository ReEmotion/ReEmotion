#include "reemotion/runtime/guest_image.hpp"
#include "../aot/stub/static_mapping.h"
#include <algorithm>
#include <crc32c/crc32c.h>
#include <cstring>
#include <limits>

namespace reemotion::runtime {
namespace {
constexpr std::size_t cap = 256U * 1024U * 1024U;
constexpr std::uint64_t magic = 0x54494e49474d4552ULL; // REMGINIT
bool extent(std::uint64_t p, std::uint64_t n, std::size_t size) {
  return p <= size && n <= size - p;
}
std::uint64_t get(std::span<const std::byte> b, std::size_t p, unsigned n) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < n; ++i)
    value |= std::uint64_t(std::to_integer<unsigned char>(b[p + i])) << (8 * i);
  return value;
}
} // namespace
std::uint32_t guest_crc32c(std::span<const std::byte> bytes) noexcept {
  return crc32c::Crc32c(reinterpret_cast<const std::uint8_t *>(bytes.data()),
                        bytes.size());
}
Result<GuestImage, GuestImageError>
parse_guest_image(std::span<const std::byte> b) {
  auto fail = [](std::size_t p, std::string message) {
    return Result<GuestImage, GuestImageError>(
        failure(GuestImageError{p, std::move(message)}));
  };
  if (b.size() < guest_header_bytes || b.size() > cap)
    return fail(0, "Truncated or excessive guest initialization description");
  if (get(b, 0, 8) != magic || get(b, 116, 4) > 1 ||
      (!get(b, 116, 4) && get(b, 120, 8)))
    return fail(0, "Invalid guest initialization magic or reserved fields");
  if (get(b, 8, 4) != 3 || get(b, 12, 4) != guest_header_bytes)
    return fail(8, "Unsupported guest initialization layout=" +
                       std::to_string(get(b, 8, 4)) +
                       " header=" + std::to_string(get(b, 12, 4)) +
                       "; requires layout3/header144");
  const auto ro = get(b, 40, 8), rc = get(b, 48, 4), po = get(b, 56, 8),
             pc = get(b, 64, 4), bo = get(b, 72, 8), bc = get(b, 80, 8);
  if (!rc || rc > 65535 || pc > (1U << 20) ||
      get(b, 52, 4) != guest_region_bytes ||
      get(b, 68, 4) != guest_dependency_bytes || ro != guest_header_bytes ||
      po != ro + rc * guest_region_bytes ||
      bo != po + pc * guest_dependency_bytes || !extent(bo, bc, b.size()) ||
      bo + bc != get(b, 88, 8))
    return fail(40, "Invalid guest initialization table ranges or strides");
  GuestImage out;
  const auto mo = get(b, 88, 8), mc = get(b, 96, 8), sc = get(b, 108, 4),
             tc = get(b, 112, 4);
  if (!sc || sc != tc + 1 || tc > 256 || !extent(mo, mc, b.size()) ||
      mo + mc != get(b, 128, 8))
    return fail(88, "Missing or invalid static mapping description");
  out.mapping.profile = get(b, 104, 4);
  out.mapping.stages.clear();
  out.mapping.steps.clear();
  std::uint64_t mp = mo;
  for (std::uint64_t i = 0; i < sc; ++i) {
    if (!extent(mp, 8, b.size()))
      return fail(mp, "Truncated mapping stage");
    const auto count = get(b, mp, 4);
    if (!count || count > 4096 || get(b, mp + 4, 4) ||
        !extent(mp + 8, count * 28, b.size()))
      return fail(mp, "Invalid mapping range table");
    mp += 8;
    MappingStage stage;
    for (std::uint64_t j = 0; j < count; ++j, mp += 28)
      stage.ranges.push_back({static_cast<uint32_t>(get(b, mp, 4)),
                              static_cast<uint32_t>(get(b, mp + 4, 4)),
                              static_cast<uint32_t>(get(b, mp + 8, 4)),
                              static_cast<uint32_t>(get(b, mp + 12, 4)),
                              static_cast<uint32_t>(get(b, mp + 16, 4)),
                              static_cast<uint32_t>(get(b, mp + 20, 4)),
                              static_cast<uint32_t>(get(b, mp + 24, 4))});
    out.mapping.stages.push_back(std::move(stage));
  }
  if (!extent(mp, tc * 32, b.size()) || mp + tc * 32 != mo + mc)
    return fail(mp, "Invalid mapping step table");
  for (std::uint64_t i = 0; i < tc; ++i, mp += 32)
    out.mapping.steps.push_back({static_cast<uint32_t>(get(b, mp, 4)),
                                 static_cast<uint32_t>(get(b, mp + 4, 4)),
                                 static_cast<uint32_t>(get(b, mp + 8, 4)),
                                 static_cast<uint32_t>(get(b, mp + 12, 4)),
                                 static_cast<uint32_t>(get(b, mp + 16, 4)),
                                 static_cast<uint32_t>(get(b, mp + 20, 4)),
                                 static_cast<uint32_t>(get(b, mp + 24, 4)),
                                 static_cast<uint32_t>(get(b, mp + 28, 4))});
  auto mapping_valid = validate_static_mapping(out.mapping);
  if (!mapping_valid)
    return fail(mo, mapping_valid.error().message);
  out.id = get(b, 16, 4);
  out.entry_pc = get(b, 20, 4);
  out.semantic_profile_id = get(b, 24, 4);
  out.timing_profile_id = get(b, 28, 4);
  out.required_features = get(b, 32, 8);
  if (!out.id || (out.entry_pc & 3) || out.semantic_profile_id < 1 ||
      out.semantic_profile_id > 3 || out.timing_profile_id != 1 ||
      out.required_features != 1)
    return fail(16,
                "Unsupported guest entry, profiles or installation features");
  out.bytes = b.subspan(bo, bc);
  std::uint64_t cursor = 0;
  bool entry = false;
  for (std::uint64_t i = 0; i < rc; ++i) {
    const auto at = ro + i * guest_region_bytes;
    GuestRegion r{static_cast<std::uint32_t>(get(b, at, 4)),
                  static_cast<std::uint32_t>(get(b, at + 4, 4)),
                  static_cast<std::uint32_t>(get(b, at + 8, 4)),
                  static_cast<std::uint32_t>(get(b, at + 12, 4)),
                  get(b, at + 16, 8),
                  static_cast<std::uint32_t>(get(b, at + 24, 4)),
                  static_cast<std::uint32_t>(get(b, at + 28, 4))};
    if (!r.memory_size || r.byte_count > r.memory_size ||
        r.image_offset != cursor ||
        !extent(cursor, r.byte_count, out.bytes.size()) || !r.alignment ||
        (r.alignment & (r.alignment - 1)) || (r.flags & ~7U) ||
        !(r.flags & 4) ||
        std::uint64_t(r.guest_start) + r.memory_size > (1ULL << 32) ||
        std::uint64_t(r.physical_address) + r.memory_size > (1ULL << 32) ||
        get(b, at + 32, 8))
      return fail(at, "Invalid guest region extent, flags or reserved fields");
    if ((r.flags & 1) && out.entry_pc >= r.guest_start &&
        out.entry_pc - r.guest_start < r.byte_count &&
        r.byte_count - (out.entry_pc - r.guest_start) >= 4)
      entry = true;
    std::uint32_t installed, physical;
    const auto &initial = out.mapping.stages.front().ranges;
    const auto bank =
        reemotion_map_address(initial.data(), initial.size(), r.guest_start,
                              r.memory_size, r.flags, &installed);
    const auto physical_bank = reemotion_map_address(
        initial.data(), initial.size(), r.physical_address, r.memory_size,
        r.flags, &physical);
    if ((bank != 1 && bank != 2) || bank != physical_bank ||
        installed != physical)
      return fail(at,
                  "Guest installation disagrees with packaged initial mapping");
    for (const auto &prior : out.regions) {
      std::uint32_t p;
      const auto pb = reemotion_map_address(initial.data(), initial.size(),
                                            prior.guest_start,
                                            prior.memory_size, prior.flags, &p);
      if (pb == bank && installed < std::uint64_t(p) + prior.memory_size &&
          p < std::uint64_t(installed) + r.memory_size)
        return fail(at, "Guest regions overlap through backing aliases");
    }
    cursor += r.byte_count;
    out.regions.push_back(r);
  }
  if (cursor != out.bytes.size() || !entry)
    return fail(20, "Guest payload is not partitioned or entry is not "
                    "initialized executable code");
  std::vector<const GuestRegion *> ordered;
  for (const auto &r : out.regions)
    ordered.push_back(&r);
  std::sort(ordered.begin(), ordered.end(), [](const auto *a, const auto *b) {
    return a->guest_start < b->guest_start;
  });
  for (std::size_t i = 1; i < ordered.size(); ++i)
    if (std::uint64_t(ordered[i - 1]->guest_start) +
            ordered[i - 1]->memory_size >
        ordered[i]->guest_start)
      return fail(40, "Overlapping guest initialization regions");
  for (std::uint64_t i = 0; i < pc; ++i) {
    const auto at = po + i * guest_dependency_bytes;
    GuestDependency d{static_cast<std::uint32_t>(get(b, at, 4)),
                      static_cast<std::uint32_t>(get(b, at + 4, 4)),
                      static_cast<std::uint32_t>(get(b, at + 8, 4))};
    if ((d.guest_start & 3) || !d.byte_count || (d.byte_count & 3) ||
        get(b, at + 12, 4))
      return fail(at, "Invalid native instruction dependency");
    auto region = std::upper_bound(
        ordered.begin(), ordered.end(), d.guest_start,
        [](std::uint32_t pc, const auto *r) { return pc < r->guest_start; });
    if (region == ordered.begin())
      return fail(
          at, "Native dependency is outside initialized executable regions");
    const auto &r = **--region;
    if (!(r.flags & 1) ||
        !extent(d.guest_start - r.guest_start, d.byte_count, r.byte_count))
      return fail(
          at, "Native dependency is outside initialized executable regions");
    auto source = out.bytes.subspan(
        r.image_offset + d.guest_start - r.guest_start, d.byte_count);
    if (guest_crc32c(source) != d.crc32c)
      return fail(at, "Native instruction dependency CRC32C mismatch");
    std::uint32_t installed;
    const auto &initial = out.mapping.stages.front().ranges;
    const auto bank =
        reemotion_map_address(initial.data(), initial.size(), d.guest_start,
                              d.byte_count, 1, &installed);
    if (bank != 1 && bank != 2)
      return fail(at,
                  "Native instruction dependency has no executable backing");
    for (const auto &stage : out.mapping.stages) {
      std::uint32_t current;
      const auto current_bank =
          reemotion_map_address(stage.ranges.data(), stage.ranges.size(),
                                d.guest_start, d.byte_count, 1, &current);
      if (current_bank != bank || current != installed)
        return fail(at, "Mapping stage changes native instruction backing");
    }
    out.dependencies.push_back(d);
  }
  for (const auto &step : out.mapping.steps) {
    bool initialized = false;
    for (const auto &r : out.regions)
      if ((r.flags & 1) && step.pc >= r.guest_start &&
          extent(step.pc - r.guest_start, 4, r.byte_count)) {
        const auto at = r.image_offset + step.pc - r.guest_start;
        const auto encoding = get(out.bytes, at, 4);
        initialized = step.opcode == 0x01000071
                          ? encoding == 0x42000002
                          : (encoding & 0xffe0ffff) == 0x40805000;
        break;
      }
    if (!initialized)
      return fail(mo, "Mapping initialization step does not identify its "
                      "initialized COP0 instruction");
  }
  const auto eo = get(b, 128, 8), ec = get(b, 136, 4);
  if (ec > 65535 || get(b, 140, 4) != 8 || !extent(eo, ec * 8, b.size()) ||
      eo + ec * 8 + (get(b, 116, 4) ? 16 : 0) != b.size())
    return fail(128, "Invalid native thread entry table");
  if (get(b, 116, 4)) {
    if (get(b, 120, 8) != eo + ec * 8)
      return fail(120, "Invalid original ELF identity extent");
    out.elf_hash = support::MemoryHash128{get(b, eo + ec * 8, 8),
                                          get(b, eo + ec * 8 + 8, 8)};
  }
  for (std::uint64_t i = 0; i < ec; ++i) {
    GuestThreadEntry e{static_cast<uint32_t>(get(b, eo + i * 8, 4)),
                       static_cast<uint32_t>(get(b, eo + i * 8 + 4, 4))};
    if ((e.pc & 3) || e.stage >= out.mapping.stages.size() ||
        std::find(out.thread_entries.begin(), out.thread_entries.end(), e) !=
            out.thread_entries.end())
      return fail(eo + i * 8, "Invalid or duplicate native thread entry");
    bool code = false;
    for (const auto &d : out.dependencies)
      if (e.pc >= d.guest_start && e.pc - d.guest_start < d.byte_count &&
          d.byte_count - (e.pc - d.guest_start) >= 4)
        code = true;
    const auto &ranges = out.mapping.stages[e.stage].ranges;
    uint32_t offset;
    if (!code || !reemotion_map_address(ranges.data(), ranges.size(), e.pc, 4,
                                        1, &offset))
      return fail(eo + i * 8,
                  "Native thread entry lacks executable instruction backing");
    out.thread_entries.push_back(e);
  }
  return out;
}
Result<std::vector<std::byte>, GuestImageError>
encode_guest_image(const GuestImage &g) {
  auto checked_mapping = validate_static_mapping(g.mapping);
  if (!checked_mapping)
    return failure(GuestImageError{0, checked_mapping.error().message});
  if (g.regions.size() > 65535 || g.dependencies.size() > (1U << 20) ||
      g.bytes.size() > cap)
    return failure(
        GuestImageError{0, "Guest initialization exceeds resource limits"});
  const auto ro = guest_header_bytes,
             po = ro + g.regions.size() * guest_region_bytes,
             bo = po + g.dependencies.size() * guest_dependency_bytes;
  if (bo > cap || g.bytes.size() > cap - bo)
    return failure(GuestImageError{0, "Guest initialization exceeds 256 MiB"});
  const auto mo = bo + g.bytes.size();
  std::size_t mc = g.mapping.steps.size() * 32;
  for (const auto &s : g.mapping.stages)
    mc += 8 + s.ranges.size() * 28;
  if (mc > cap - mo)
    return failure(
        GuestImageError{0, "Mapping description exceeds resource limit"});
  const auto eo = mo + mc;
  if (g.thread_entries.size() > 65535 || g.thread_entries.size() * 8 > cap - eo)
    return failure(GuestImageError{0, "Excessive native thread entry table"});
  const auto identity_offset = eo + g.thread_entries.size() * 8;
  if (g.elf_hash && identity_offset > cap - 16)
    return failure(
        GuestImageError{0, "ELF identity exceeds initialization limit"});
  std::vector<std::byte> b(identity_offset + (g.elf_hash ? 16 : 0));
  auto put = [&](std::size_t p, std::uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
      b[p + i] = std::byte(v >> (8 * i));
  };
  put(0, magic, 8);
  put(8, 3, 4);
  put(12, guest_header_bytes, 4);
  put(16, g.id, 4);
  put(20, g.entry_pc, 4);
  put(24, g.semantic_profile_id, 4);
  put(28, g.timing_profile_id, 4);
  put(32, g.required_features, 8);
  put(40, ro, 8);
  put(48, g.regions.size(), 4);
  put(52, guest_region_bytes, 4);
  put(56, po, 8);
  put(64, g.dependencies.size(), 4);
  put(68, guest_dependency_bytes, 4);
  put(72, bo, 8);
  put(80, g.bytes.size(), 8);
  put(88, mo, 8);
  put(96, mc, 8);
  put(104, g.mapping.profile, 4);
  put(108, g.mapping.stages.size(), 4);
  put(112, g.mapping.steps.size(), 4);
  if (g.elf_hash) {
    put(116, 1, 4);
    put(120, identity_offset, 8);
    put(identity_offset, g.elf_hash->low64, 8);
    put(identity_offset + 8, g.elf_hash->high64, 8);
  }
  put(128, eo, 8);
  put(136, g.thread_entries.size(), 4);
  put(140, 8, 4);
  for (std::size_t i = 0; i < g.thread_entries.size(); ++i) {
    put(eo + i * 8, g.thread_entries[i].pc, 4);
    put(eo + i * 8 + 4, g.thread_entries[i].stage, 4);
  }
  std::size_t mp = mo;
  for (const auto &s : g.mapping.stages) {
    put(mp, s.ranges.size(), 4);
    mp += 8;
    for (const auto &r : s.ranges) {
      const uint32_t values[]{r.address, r.length, r.offset, r.bank,
                              r.flags,   r.cache,  r.owner};
      for (auto v : values) {
        put(mp, v, 4);
        mp += 4;
      }
    }
  }
  for (const auto &s : g.mapping.steps) {
    const uint32_t values[]{s.pc, s.opcode, s.index, s.mask,
                            s.hi, s.lo0,    s.lo1,   s.next_stage};
    for (auto v : values) {
      put(mp, v, 4);
      mp += 4;
    }
  }
  for (std::size_t i = 0; i < g.regions.size(); ++i) {
    const auto &r = g.regions[i];
    const auto at = ro + i * guest_region_bytes;
    put(at, r.guest_start, 4);
    put(at + 4, r.physical_address, 4);
    put(at + 8, r.memory_size, 4);
    put(at + 12, r.byte_count, 4);
    put(at + 16, r.image_offset, 8);
    put(at + 24, r.flags, 4);
    put(at + 28, r.alignment, 4);
  }
  for (std::size_t i = 0; i < g.dependencies.size(); ++i) {
    const auto &d = g.dependencies[i];
    const auto at = po + i * guest_dependency_bytes;
    put(at, d.guest_start, 4);
    put(at + 4, d.byte_count, 4);
    put(at + 8, d.crc32c, 4);
  }
  std::copy(g.bytes.begin(), g.bytes.end(), b.begin() + bo);
  auto valid = parse_guest_image(b);
  if (!valid)
    return failure(valid.error());
  return b;
}
} // namespace reemotion::runtime
