#include "reemotion/runtime/static_mapping.hpp"
#include <algorithm>
#include <array>
#include <crc32c/crc32c.h>
#include <limits>
#include <optional>
namespace reemotion::runtime {
StaticMappingPlan default_static_mapping_plan() {
  StaticMappingPlan p;
  p.stages.emplace_back();
  auto &r = p.stages[0].ranges;
  for (auto base : {0U, 0x20000000U, 0x30000000U, 0x80000000U, 0xa0000000U})
    r.push_back(
        {base, 0x2000000, 0, 1, 7, base == 0x30000000 ? 7U : 3U, UINT32_MAX});
  r.push_back({0x70000000, 0x4000, 0, 2, 7, 2, UINT32_MAX});
  for (auto alias : {0U, 0x80000000U, 0xa0000000U}) {
    r.push_back({alias + 0x10000000, 0x10000, 0x10000000, 3, 6, 2, UINT32_MAX});
    r.push_back({alias + 0x12000000, 0x2000, 0x12000000, 3, 6, 2, UINT32_MAX});
    r.push_back({alias + 0x11000000, 0x1000, 0, 4, 6, 2, UINT32_MAX});
    r.push_back({alias + 0x11004000, 0x1000, 0, 5, 6, 2, UINT32_MAX});
    r.push_back({alias + 0x11008000, 0x4000, 0x11008000, 3, 6, 2, UINT32_MAX});
    r.push_back({alias + 0x1100c000, 0x4000, 0x1100c000, 3, 6, 2, UINT32_MAX});
  }
  return p;
}
Result<void> validate_static_mapping(const StaticMappingPlan &p) {
  auto fail = [](const char *m) { return Result<void>(failure(Error{{}, m})); };
  if (p.profile != 1 || p.stages.empty() ||
      p.stages.size() != p.steps.size() + 1 || p.steps.size() > 256)
    return fail("Unsupported static mapping profile or stage count");
  for (const auto &s : p.stages) {
    if (s.ranges.empty() || s.ranges.size() > 4096)
      return fail("Invalid static mapping range count");
    for (std::size_t i = 0; i < s.ranges.size(); ++i) {
      const auto &r = s.ranges[i];
      const std::uint64_t end = std::uint64_t(r.address) + r.length;
      const std::uint64_t pe = std::uint64_t(r.offset) + r.length;
      if (!r.length || end > (1ULL << 32) || pe > (1ULL << 32) || r.bank < 1 ||
          r.bank > 5 || (r.flags & ~7U) ||
          (r.cache != 2 && r.cache != 3 && r.cache != 7) ||
          (r.owner != UINT32_MAX && r.owner >= 48) ||
          (r.bank == 1 && pe > 0x2000000) || (r.bank == 2 && pe > 0x4000) ||
          (r.bank >= 4 && pe > 0x1000) ||
          (r.bank == 3 && !((r.offset >= 0x10000000 && pe <= 0x10010000) ||
                            (r.offset >= 0x12000000 && pe <= 0x12002000) ||
                            (r.offset >= 0x11008000 && pe <= 0x1100c000) ||
                            (r.offset >= 0x1100c000 && pe <= 0x11010000))))
        return fail(
            "Invalid static mapping range, backing, permissions or cache mode");
      for (std::size_t j = 0; j < i; ++j) {
        const auto &q = s.ranges[j];
        if (r.address < std::uint64_t(q.address) + q.length && q.address < end)
          return fail("Overlapping static mapping ranges");
      }
    }
  }
  StaticMappingPlan prefix;
  prefix.profile = p.profile;
  prefix.stages.push_back(p.stages.front());
  for (std::size_t i = 0; i < p.steps.size(); ++i) {
    const auto &s = p.steps[i];
    if ((s.pc & 3) || (s.opcode != 0x01000071 && s.opcode != 0x01000043) ||
        s.index >= 48 || s.next_stage != i + 1)
      return fail("Invalid static TLB initialization step");
    auto derived = apply_static_mapping_step(prefix, s);
    if (!derived || derived->ranges.size() != p.stages[i + 1].ranges.size())
      return fail(
          "Static mapping stage disagrees with its TLB initialization step");
    for (std::size_t j = 0; j < derived->ranges.size(); ++j) {
      const auto &a = derived->ranges[j], &b = p.stages[i + 1].ranges[j];
      if (a.address != b.address || a.length != b.length ||
          a.offset != b.offset || a.bank != b.bank || a.flags != b.flags ||
          a.cache != b.cache || a.owner != b.owner)
        return fail(
            "Static mapping stage disagrees with its TLB initialization step");
    }
    prefix.steps.push_back(s);
    prefix.stages.push_back(p.stages[i + 1]);
  }
  return {};
}
Result<MappingStage> apply_static_tlb(const MappingStage &before,
                                      const ReEmotionMappingStepV1 &s) {
  auto fail = [](const char *m) {
    return Result<MappingStage>(failure(Error{{}, m}));
  };
  if (s.index >= 48 || (s.hi & 0x1f00) || (s.lo0 & 0x7c000000) ||
      (s.lo1 & 0xfc000000))
    return fail("Static TLB requires a legal index and masked reserved fields");
  const bool mask_ok = s.mask == 0 || s.mask == 0x6000 || s.mask == 0x1e000 ||
                       s.mask == 0x7e000 || s.mask == 0x1fe000 ||
                       s.mask == 0x7fe000 || s.mask == 0x1ffe000;
  if (!mask_ok)
    return fail("Unsupported TLB PageMask");
  std::vector<ReEmotionMappingRangeV1> added;
  const std::uint32_t size = (s.mask + 0x2000) / 2;
  const std::uint32_t base = s.hi & ~(s.mask | 0x1fff);
  if (s.lo0 & 0x80000000) {
    if (s.mask || (s.hi & 0x3f00) || ((s.lo0 ^ s.lo1) & 6))
      return fail("Invalid scratchpad TLB alignment, mask or V/D pairing");
    added.push_back({base, 0x4000, 0, 2,
                     (s.lo0 & 2) ? ((s.lo0 & 4) ? 7U : 5U) : 0U, 2, s.index});
  } else {
    for (unsigned half = 0; half < 2; ++half) {
      const auto lo = half ? s.lo1 : s.lo0;
      const std::uint64_t physical =
          (std::uint64_t((lo >> 6) & 0xfffff) << 12) &
          ~(std::uint64_t(size) - 1);
      const auto cache = (lo >> 3) & 7;
      if ((lo & 2) && cache != 2 && cache != 3 && cache != 7)
        return fail("Reserved cache mode in a valid TLB page");
      unsigned bank = 1;
      std::uint32_t offset = 0;
      if (lo & 2) {
        bank = 0;
        // Physical bank capacities are independent of virtual defaults. Loader
        // validation must never synthesize a default virtual mapping table.
        if (physical < 0x2000000 && size <= 0x2000000 - physical) {
          bank = 1;
          offset = physical;
        } else if ((physical >= 0x10000000 && physical < 0x10010000 &&
                    size <= 0x10010000 - physical) ||
                   (physical >= 0x12000000 && physical < 0x12002000 &&
                    size <= 0x12002000 - physical) ||
                   (physical >= 0x11008000 && physical < 0x1100c000 &&
                    size <= 0x1100c000 - physical) ||
                   (physical >= 0x1100c000 && physical < 0x11010000 &&
                    size <= 0x11010000 - physical)) {
          bank = 3;
          offset = physical;
        } else if (physical >= 0x11000000 && physical < 0x11001000 &&
                   size <= 0x11001000 - physical) {
          bank = 4;
          offset = physical - 0x11000000;
        } else if (physical >= 0x11004000 && physical < 0x11005000 &&
                   size <= 0x11005000 - physical) {
          bank = 5;
          offset = physical - 0x11004000;
        }
        if (!bank)
          return fail("TLB page is outside supported physical backing windows");
      }
      added.push_back(
          {base + half * size, size, offset, bank,
           (lo & 2) ? ((lo & 4) ? 7U : 5U) & (bank == 3 || bank >= 4 ? 6U : 7U)
                    : 0U,
           (lo & 2) ? cache : 2U, s.index});
    }
  }
  MappingStage out;
  for (const auto &r : before.ranges)
    if (r.owner != s.index)
      out.ranges.push_back(r);
  for (const auto &a : added) {
    if (std::uint64_t(a.address) + a.length > (1ULL << 32) ||
        (a.address >= 0x80000000 && a.address < 0xc0000000))
      return fail("TLB cannot replace a direct kernel segment");
    std::vector<ReEmotionMappingRangeV1> next;
    for (const auto &r : out.ranges) {
      const std::uint64_t end = std::uint64_t(r.address) + r.length,
                          ae = std::uint64_t(a.address) + a.length;
      if (r.address >= ae || a.address >= end) {
        next.push_back(r);
        continue;
      }
      if (r.owner != UINT32_MAX)
        return fail(
            "Multiple statically configured TLB entries match one address");
      if (r.address < a.address) {
        auto q = r;
        q.length = a.address - r.address;
        next.push_back(q);
      }
      if (end > ae) {
        auto q = r;
        q.address = ae;
        q.offset += ae - r.address;
        q.length = end - ae;
        next.push_back(q);
      }
    }
    next.push_back(a);
    out.ranges = std::move(next);
  }
  std::sort(out.ranges.begin(), out.ranges.end(),
            [](const auto &a, const auto &b) { return a.address < b.address; });
  return out;
}
Result<MappingStage>
apply_static_mapping_step(const StaticMappingPlan &p,
                          const ReEmotionMappingStepV1 &step) {
  std::array<std::optional<ReEmotionMappingStepV1>, 48> entries;
  auto remember = [&](const ReEmotionMappingStepV1 &s) {
    if (s.index >= entries.size())
      return false;
    if (s.opcode == 0x01000071)
      entries[s.index] = s;
    return s.opcode == 0x01000071 || s.opcode == 0x01000043;
  };
  if (p.stages.empty() || !remember(step))
    return failure(Error{{}, "Invalid static mapping transition"});
  const auto previous_asid = p.steps.empty() ? 0U : p.steps.back().hi & 255U;
  const bool same_asid = (step.hi & 255U) == previous_asid;
  // TLBWI installs a bank entry, not an ASID change. A separate MTC0 stage is
  // required for that change; redundant MTC0 writes do not advance the cursor.
  if ((step.opcode == 0x01000071) != same_asid)
    return failure(Error{{}, "Static transition disagrees with active ASID"});
  entries = {};
  for (const auto &s : p.steps)
    if (!remember(s))
      return failure(Error{{}, "Invalid indexed TLB history"});
  remember(step);
  if (step.hi & 0x1f00)
    return failure(Error{{}, "Reserved EntryHi bits in static transition"});
  auto active = p.stages.front();
  const auto asid = step.hi & 255;
  for (const auto &s : entries) {
    if (!s)
      continue;
    auto legal = apply_static_tlb(p.stages.front(), *s);
    if (!legal)
      return failure(legal.error());
    // Global is the AND of both G bits, including an invalid odd page.
    // Entries for other ASIDs remain in the bank but not in this active table.
    if (!(s->lo0 & s->lo1 & 1) && (s->hi & 255) != asid)
      continue;
    auto next = apply_static_tlb(active, *s);
    if (!next)
      return failure(next.error());
    active = std::move(*next);
  }
  return active;
}
std::uint64_t mapping_identity(const StaticMappingPlan &p) {
  std::vector<std::uint8_t> bytes;
  auto put = [&](std::uint32_t v) {
    for (unsigned k = 0; k < 4; ++k)
      bytes.push_back(v >> (8 * k));
  };
  put(p.profile);
  put(p.stages.size());
  put(p.steps.size());
  for (const auto &s : p.stages) {
    put(s.ranges.size());
    for (const auto &r : s.ranges)
      for (auto v :
           {r.address, r.length, r.offset, r.bank, r.flags, r.cache, r.owner})
        put(v);
  }
  for (const auto &s : p.steps)
    for (auto v :
         {s.pc, s.opcode, s.index, s.mask, s.hi, s.lo0, s.lo1, s.next_stage})
      put(v);
  return std::uint64_t(crc32c::Crc32c(bytes.data(), bytes.size())) + 1;
}
MappingBinding::MappingBinding(const StaticMappingPlan &p,
                               std::uint64_t identity) {
  for (const auto &s : p.stages)
    stages_.push_back(
        {s.ranges.data(), static_cast<uint32_t>(s.ranges.size()), 0});
  state = {stages_.data(),
           p.steps.data(),
           static_cast<uint32_t>(p.stages.size()),
           static_cast<uint32_t>(p.steps.size()),
           0,
           0,
           identity ? identity : mapping_identity(p)};
}
} // namespace reemotion::runtime
