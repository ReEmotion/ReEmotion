#include "reemotion/ps2/vu_block.hpp"
#include "vu_control.h"
#include <algorithm>
#include <array>
#include <crc32c/crc32c.h>
#include <deque>
#include <map>
#include <optional>
#include <set>
namespace reemotion::ps2 {
bool vu_is_control(std::uint32_t op) noexcept {
  return op >= REEMOTION_VU_B && op <= REEMOTION_VU_JALR;
}
std::uint32_t vu_crc32c(std::span<const std::byte> bytes) noexcept {
  return crc32c::Crc32c(reinterpret_cast<const std::uint8_t *>(bytes.data()),
                        bytes.size());
}
namespace {
Result<VuPair, VuDecodeError> pair_at(std::span<const std::byte> m, unsigned pc,
                                      std::span<const std::uint8_t> known,
                                      VuUnit unit = VuUnit::vu0) {
  // Snapshot discovery can supply a known-byte mask; runtime execution reads
  // actual MicroMem without one. Unknown uploaded bytes cannot be converted
  // into a NOP merely because the temporary snapshot is zero-initialized.
  const auto capacity = vu_memory_bytes(unit);
  if (!capacity || m.size() != capacity ||
      (!known.empty() && known.size() != capacity) || pc > capacity - 8 ||
      (pc & 7))
    return failure(VuDecodeError{VuDecodeErrorKind::unsupported_encoding, pc,
                                 "VU block requires a non-wrapping aligned "
                                 "pair in the selected MicroMem"});
  if (!known.empty() && std::any_of(known.begin() + pc, known.begin() + pc + 8,
                                    [](auto b) { return !b; }))
    return failure(VuDecodeError{VuDecodeErrorKind::unsupported_encoding, pc,
                                 "Unknown or unuploaded VU instruction bytes"});
  auto p = decode_vu_pair(m.subspan(pc, 8), pc);
  if (!p)
    return failure(p.error());
  // Decoding knows more combinations than this restricted execution profile.
  // Keep the profile gate here so discovered blocks and execution agree.
  if (p->lower.opcode == REEMOTION_VU_XGKICK || p->controls & ~24u ||
      (p->end() && vu_is_control(p->lower.opcode)))
    return failure(VuDecodeError{VuDecodeErrorKind::unsupported_encoding, pc,
                                 "Unsupported VU control combination"});
  return p;
}
unsigned direct(const VuPair &p) {
  return p.micro_pc + 8 + static_cast<std::uint32_t>(p.lower.immediate) * 8;
}
} // namespace
Result<VuBlock, VuDecodeError>
build_vu_block(std::span<const std::byte> micro, unsigned entry,
               std::span<const std::uint32_t> leaders,
               std::span<const std::uint8_t> known, VuUnit unit) {
  VuBlock block;
  block.unit = unit;
  block.micro_pc = entry;
  for (unsigned pc = entry;; pc += 8) {
    // Linear growth is bounded by MicroMem, a leader, or a delayed terminator.
    // A block ending at the memory boundary is not evidence of program
    // completion; its successor is left for the caller to reject if no valid
    // pair exists.
    auto p = pair_at(micro, pc, known, unit);
    if (!p)
      return failure(p.error());
    block.pairs.push_back(*p);
    if (p->end() || vu_is_control(p->lower.opcode)) {
      // Keep the delayed pair in this block even if its PC is another leader.
      // An ordinary edge into the slot may separately build a block at that PC.
      auto slot = pair_at(micro, pc + 8, known, unit);
      if (!slot)
        return failure(slot.error());
      if (slot->end() || vu_is_control(slot->lower.opcode) ||
          (p->end() &&
           !reemotion_vu_end_slot_lower_supported(slot->lower.opcode)))
        return failure(VuDecodeError{VuDecodeErrorKind::unsupported_encoding,
                                     pc + 8,
                                     "Unsupported VU branch/end delay pair"});
      block.pairs.push_back(*slot);
      block.terminator = p->end() ? VuTerminator::end : VuTerminator::branch;
      if (!p->end()) {
        // Direct successors are static hints. JR/JALR keep their destination
        // in execution state, so callers select the next block after retiring
        // the slot rather than baking an unproved destination into this block.
        if (p->lower.opcode != REEMOTION_VU_JR &&
            p->lower.opcode != REEMOTION_VU_JALR)
          block.successors.push_back(direct(*p));
        if (p->lower.opcode >= REEMOTION_VU_IBEQ &&
            p->lower.opcode <= REEMOTION_VU_IBGEZ)
          block.successors.push_back(pc + 16);
      }
      break;
    }
    if (pc == vu_memory_bytes(unit) - 8 ||
        std::find(leaders.begin(), leaders.end(), pc + 8) != leaders.end()) {
      block.successors.push_back(pc + 8);
      break;
    }
  }
  const auto n = block.pairs.size() * 8;
  // Hash only this block's actual source dependency, not the entire uploaded
  // snapshot. Modifying DataMem or unrelated instructions cannot invalidate it.
  block.bytes.assign(micro.begin() + entry, micro.begin() + entry + n);
  block.crc32c = vu_crc32c(block.bytes);
  return block;
}
Result<VuBlockGraph, VuDecodeError>
discover_vu_blocks(std::span<const std::byte> micro, unsigned entry,
                   std::span<const std::uint8_t> known) {
  auto first = pair_at(micro, entry, known);
  if (!first)
    return failure(first.error());
  using Constants = std::array<std::optional<std::uint16_t>, 16>;
  // This lattice tracks VI constants only. VF contents, readiness and numeric
  // state are runtime inputs; discovery must not specialize a block on them.
  std::map<unsigned, Constants> incoming;
  std::deque<unsigned> todo;
  std::set<unsigned> leaders{entry};
  VuBlockGraph graph;
  auto boundary = [&](VuDecodeError e) {
    if (std::none_of(graph.boundaries.begin(), graph.boundaries.end(),
                     [&](const auto &b) {
                       return b.micro_pc == e.micro_pc &&
                              b.message == e.message;
                     }))
      graph.boundaries.push_back(std::move(e));
  };
  auto enqueue = [&](unsigned pc, Constants values, bool leader) {
    if (leader)
      leaders.insert(pc);
    if (pc > 4088 || (pc & 7)) {
      boundary({VuDecodeErrorKind::unsupported_encoding, pc,
                "VU target requires MicroMem wrap"});
      return;
    }
    values[0] = 0;
    auto [it, inserted] = incoming.emplace(pc, values);
    bool changed = inserted;
    // At a merge, disagreement loses the constant rather than choosing one
    // path. Values only move from known to unknown, allowing loop analysis to
    // converge.
    if (!inserted)
      for (unsigned r = 1; r < 16; ++r)
        if (it->second[r] && it->second[r] != values[r]) {
          it->second[r].reset();
          changed = true;
        }
    if (changed)
      todo.push_back(pc);
  };
  Constants initial{};
  enqueue(entry, initial, true);
  auto transfer = [](const VuPair &p, Constants &v) {
    // Integer propagation narrows to uint16_t on assignment, matching VI
    // wraparound. MTIR loses the constant because VF lane values are untracked.
    const auto &l = p.lower;
    const auto op = l.opcode;
    if (op >= REEMOTION_VU_LQI && op <= REEMOTION_VU_SQD) {
      if (l.source && v[l.source])
        v[l.source] =
            *v[l.source] +
            ((op == REEMOTION_VU_LQD || op == REEMOTION_VU_SQD) ? -1 : 1);
      return;
    }
    if (!l.destination || l.destination >= 16)
      return;
    if (op == REEMOTION_VU_MTIR || op == REEMOTION_VU_ILW ||
        op == REEMOTION_VU_ILWR || op == REEMOTION_VU_XTOP ||
        op == REEMOTION_VU_XITOP ||
        (op >= REEMOTION_VU_FCAND && op <= REEMOTION_VU_FCGET) ||
        (op >= REEMOTION_VU_FMAND && op <= REEMOTION_VU_FSOR)) {
      v[l.destination].reset();
      return;
    }
    if ((op < REEMOTION_VU_IADD || op > REEMOTION_VU_IOR) &&
        op != REEMOTION_VU_ISUBIU)
      return;
    auto a = v[l.source];
    auto b = (op == REEMOTION_VU_IADDI || op == REEMOTION_VU_IADDIU ||
              op == REEMOTION_VU_ISUBIU)
                 ? std::optional<std::uint16_t>(l.immediate)
                 : v[l.target];
    std::optional<std::uint16_t> result;
    if (a && b) {
      if (op == REEMOTION_VU_ISUB || op == REEMOTION_VU_ISUBIU)
        result = *a - *b;
      else if (op == REEMOTION_VU_IAND)
        result = *a & *b;
      else if (op == REEMOTION_VU_IOR)
        result = *a | *b;
      else
        result = *a + *b;
    }
    v[l.destination] = result;
  };
  while (!todo.empty()) {
    unsigned pc = todo.front();
    todo.pop_front();
    auto values = incoming.find(pc)->second;
    auto p = pair_at(micro, pc, known);
    if (!p) {
      boundary(p.error());
      continue;
    }
    if (p->end() || vu_is_control(p->lower.opcode)) {
      auto slot = pair_at(micro, pc + 8, known);
      if (!slot) {
        boundary(slot.error());
        continue;
      }
      if (slot->end() || vu_is_control(slot->lower.opcode) ||
          (p->end() &&
           !reemotion_vu_end_slot_lower_supported(slot->lower.opcode))) {
        boundary({VuDecodeErrorKind::unsupported_encoding, pc + 8,
                  "Unsupported VU delay pair"});
        continue;
      }
      if (p->end())
        // E ends this reachable path, not discovery's work queue. Previously
        // enqueued call targets and return continuations are still explored.
        continue;
      const auto &l = p->lower;
      unsigned target = direct(*p);
      bool indirect =
          l.opcode == REEMOTION_VU_JR || l.opcode == REEMOTION_VU_JALR;
      auto captured = values[l.source];
      // Capture an indirect destination before a link write or slot modifies
      // VI. Calls also seed the return continuation with unknown callee
      // outputs.
      if (l.opcode == REEMOTION_VU_BAL || l.opcode == REEMOTION_VU_JALR) {
        if (l.destination)
          values[l.destination] = static_cast<std::uint16_t>((pc + 16) / 8);
        Constants unknown{};
        enqueue(pc + 16, unknown, true);
      }
      transfer(*slot, values);
      if (indirect) {
        if (captured)
          enqueue(*captured * 8, values, true);
        else
          boundary({VuDecodeErrorKind::unsupported_encoding, pc,
                    "Unknown VI indirect target"});
      } else
        enqueue(target, values, true);
      if (l.opcode >= REEMOTION_VU_IBEQ && l.opcode <= REEMOTION_VU_IBGEZ)
        enqueue(pc + 16, values, true);
    } else {
      transfer(*p, values);
      enqueue(pc + 8, values, false);
    }
  }
  std::vector<std::uint32_t> starts(leaders.begin(), leaders.end());
  // Build only after the worklist converges: a late target can introduce a
  // leader inside an earlier straight-line range. Sorted leaders also keep
  // block order and native symbol assignment deterministic.
  for (auto pc : starts) {
    auto block = build_vu_block(micro, pc, starts, known);
    if (block)
      graph.blocks.push_back(std::move(*block));
    else
      boundary(block.error());
  }
  return graph;
}
} // namespace reemotion::ps2
