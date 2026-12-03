#include "reemotion/ir/static_tlb.hpp"
#include "../aot/stub/ee_integer.h"
#include "../aot/stub/static_mapping.h"
#include "reemotion/runtime/cop0_state.h"
#include <algorithm>
#include <map>
#include <optional>
#include <set>
namespace reemotion::ir {
namespace {
using O = ps2::EeOpcode;
using V = std::optional<std::uint64_t>;
std::uint64_t word(std::uint64_t v) {
  return static_cast<std::uint64_t>(
      static_cast<std::int64_t>(static_cast<std::int32_t>(v)));
}
} // namespace
Result<runtime::StaticMappingPlan, TlbAnalysisError>
analyze_static_tlb(const Module &m, const TlbAnalysisOptions &options) {
  auto plan = runtime::default_static_mapping_plan();
  std::map<std::uint32_t, const GuestInstruction *> code;
  std::set<std::uint32_t> writes, seen;
  for (const auto &i : m.instructions) {
    code.emplace(i.guest_pc, &i);
    if (i.opcode == O::TLBWI)
      writes.insert(i.guest_pc);
  }
  const auto asid_writes = std::any_of(
      m.instructions.begin(), m.instructions.end(), [](const auto &i) {
        return i.opcode == O::MTC0 && i.operands[1].index == 10;
      });
  if (writes.empty() && !asid_writes)
    return plan;
  std::vector<std::uint32_t> continuations;
  for (const auto &[address, instruction] : code)
    if (instruction->opcode == O::JAL ||
        ps2::ee_is_link_branch(instruction->opcode))
      continuations.push_back(address + 8);
  // A concrete initialization path is insufficient by itself: unknown later
  // flow must not reach another write, including a back edge into
  // initialization.
  auto may_reconfigure = [&](std::uint32_t start) {
    std::vector<std::uint32_t> pending{start};
    std::set<std::uint32_t> visited;
    while (!pending.empty()) {
      const auto address = pending.back();
      pending.pop_back();
      if (!visited.insert(address).second)
        continue;
      const auto at = code.find(address);
      if (at == code.end())
        continue;
      const auto &i = *at->second;
      if (i.opcode == O::TLBWI ||
          (i.opcode == O::MTC0 && i.operands[1].index == 10))
        return true;
      if (!ps2::ee_has_delay_slot(i.opcode)) {
        pending.push_back(address + 4);
        continue;
      }
      const auto slot = code.find(address + 4);
      if (slot != code.end()) {
        const auto &instruction = *slot->second;
        if (instruction.opcode == O::TLBWI ||
            (instruction.opcode == O::MTC0 &&
             instruction.operands[1].index == 10))
          return true;
      }
      if (i.opcode == O::J || i.opcode == O::JAL) {
        pending.push_back(i.operands[0].value);
        if (i.opcode == O::JAL)
          pending.push_back(address + 8);
      } else if (i.opcode == O::JR) {
        if (i.operands[0].index != 31)
          return true;
        pending.insert(pending.end(), continuations.begin(),
                       continuations.end());
      } else {
        if ((i.opcode == O::BEQ || i.opcode == O::BNE) &&
            i.operands[0].index == i.operands[1].index) {
          pending.push_back(i.opcode == O::BEQ ? i.operands[2].value
                                               : address + 8);
          continue;
        }
        for (unsigned k = 0; k < i.operand_count; ++k)
          if (i.operands[k].kind == ps2::OperandKind::guest_target)
            pending.push_back(i.operands[k].value);
        pending.push_back(address + 8);
      }
    }
    return false;
  };
  std::array<V, 32> regs{};
  regs[0] = 0;
  // Other register values are unknown, even if the production startup normally
  // chooses zero. A package must not bake in arbitrary caller register values.
  std::array<V, 32> cp{};
  cp[0] = cp[2] = cp[3] = cp[5] = cp[10] = 0;
  cp[6] = cp[28] = 0;
  std::vector<std::uint32_t> returns;
  std::set<std::uint32_t> dirty;
  std::uint32_t analyzed = 0;
  auto pc = m.entry_pc;
  auto fail = [&](std::string text) {
    return Result<runtime::StaticMappingPlan, TlbAnalysisError>(
        failure(TlbAnalysisError{pc, std::move(text)}));
  };
  auto load = [&](std::uint64_t address, unsigned width) -> V {
    if (address & (width - 1))
      return {};
    std::uint32_t offset;
    const auto &ranges = plan.stages.back().ranges;
    const auto bank = reemotion_map_address(ranges.data(), ranges.size(),
                                            address, width, 4, &offset);
    if (bank != 1 && bank != 2)
      return {};
    for (const auto &region : m.image.regions) {
      if (region.installation != SourceInstallation::startup)
        continue;
      std::uint32_t base;
      const auto &initial = plan.stages[0].ranges;
      const auto rb = reemotion_map_address(initial.data(), initial.size(),
                                            region.guest_start,
                                            region.memory_size, 4, &base);
      if (rb != bank || offset < base || offset - base > region.byte_count ||
          width > region.byte_count - (offset - base))
        continue;
      std::uint64_t bits = 0;
      for (unsigned j = 0; j < width; ++j) {
        const auto key = offset + j + (bank == 2 ? 0x70000000U : 0);
        if (dirty.contains(key))
          return {};
        bits |= std::uint64_t(std::to_integer<unsigned char>(
                    m.image.bytes[region.image_offset + offset - base + j]))
                << (8 * j);
      }
      return bits;
    }
    return {};
  };
  auto plain =
      [&](const GuestInstruction &i) -> Result<void, TlbAnalysisError> {
    const auto &a = i.operands;
    auto error = [&](const char *text) {
      return Result<void, TlbAnalysisError>(
          failure(TlbAnalysisError{i.guest_pc, text}));
    };
    if (++analyzed > options.step_limit)
      return error("Static TLB initialization analysis step budget exhausted");
    const auto r = [&](unsigned k) -> V { return regs[a[k].index]; };
    V value;
    bool destination = true;
    auto transition = [&](uint32_t opcode,
                          uint32_t hi) -> Result<void, TlbAnalysisError> {
      if (plan.steps.size() >= 256)
        return error("Static mapping transition budget exhausted");
      for (auto k : {0, 2, 3, 5})
        if (!cp[k])
          return error("TLB configuration depends on an unknown value");
      ReEmotionMappingStepV1 step{i.guest_pc,
                                  opcode,
                                  static_cast<uint32_t>(*cp[0]),
                                  static_cast<uint32_t>(*cp[5]),
                                  hi,
                                  static_cast<uint32_t>(*cp[2]),
                                  static_cast<uint32_t>(*cp[3]),
                                  static_cast<uint32_t>(plan.stages.size())};
      auto stage = runtime::apply_static_mapping_step(plan, step);
      if (!stage)
        return failure(TlbAnalysisError{i.guest_pc, stage.error().message});
      for (const auto &dep : m.source_spans) {
        std::uint32_t before, after;
        const auto &initial = plan.stages[0].ranges;
        auto b =
            reemotion_map_address(initial.data(), initial.size(),
                                  dep.guest_start, dep.byte_count, 1, &before);
        auto e =
            reemotion_map_address(stage->ranges.data(), stage->ranges.size(),
                                  dep.guest_start, dep.byte_count, 1, &after);
        if (!b || b != e || before != after)
          return error("Static TLB configuration changes native instruction "
                       "backing or permissions");
      }
      plan.steps.push_back(step);
      plan.stages.push_back(std::move(*stage));
      return {};
    };
    if (ps2::ee_is_checked_arithmetic(i.opcode)) {
      const auto rhs =
          i.opcode == O::ADDI || i.opcode == O::DADDI ? V(a[2].value) : r(2);
      uint64_t result = 0;
      if (r(1) && rhs &&
          reemotion_checked_arithmetic(static_cast<uint32_t>(i.opcode), *r(1),
                                       *rhs, &result))
        return error("Signed arithmetic fault in static TLB initialization");
      if (a[0].index)
        regs[a[0].index] = r(1) && rhs ? V(result) : V{};
      return {};
    }
    if (ps2::ee_is_trap(i.opcode)) {
      const auto rhs = i.operand_count == 2 ? V(a[1].value) : r(1);
      if (r(0) && rhs &&
          reemotion_trap_condition(static_cast<uint32_t>(i.opcode), *r(0),
                                   *rhs))
        return error("Trap in static TLB initialization");
      return {};
    }
    if (const auto *mmi = ps2::ee_mmi_info(i.opcode)) {
      // Packed results and opaque accumulator/SA transfers cannot preserve a
      // proven address. Do not let a pre-initialization constant survive them.
      if ((mmi->effects & 1) && a[0].index)
        regs[a[0].index].reset();
      return {};
    }
    switch (i.opcode) {
    case O::LUI:
      value = word(a[1].value << 16);
      break;
    case O::ADDIU:
      if (r(1))
        value = word(*r(1) + a[2].value);
      break;
    case O::DADDIU:
      if (r(1))
        value = *r(1) + a[2].value;
      break;
    case O::ORI:
      if (r(1))
        value = *r(1) | a[2].value;
      break;
    case O::ANDI:
      if (r(1))
        value = *r(1) & a[2].value;
      break;
    case O::XORI:
      if (r(1))
        value = *r(1) ^ a[2].value;
      break;
    case O::OR:
      if (r(1) && r(2))
        value = *r(1) | *r(2);
      break;
    case O::XOR:
      if (r(1) && r(2))
        value = *r(1) ^ *r(2);
      break;
    case O::AND:
      if (r(1) && r(2))
        value = *r(1) & *r(2);
      break;
    case O::ADDU:
      if (r(1) && r(2))
        value = word(*r(1) + *r(2));
      break;
    case O::SUBU:
      if (r(1) && r(2))
        value = word(*r(1) - *r(2));
      break;
    case O::SLL:
      if (r(1))
        value = word(static_cast<uint32_t>(*r(1)) << a[2].value);
      break;
    case O::SRL:
      if (r(1))
        value = word(static_cast<uint32_t>(*r(1)) >> a[2].value);
      break;
    case O::LW:
    case O::LWU:
    case O::LD: {
      if (r(1))
        value = load(*r(1) + a[2].value, i.opcode == O::LD ? 8 : 4);
      if (value && i.opcode == O::LW)
        value = word(*value);
      break;
    }
    case O::MTC0:
      destination = false;
      if (a[1].index != 0 && a[1].index != 2 && a[1].index != 3 &&
          a[1].index != 5 && a[1].index != 10 && a[1].index != 6 &&
          a[1].index != 12 && a[1].index != 28)
        return error(
            "Unmodeled COP0 write before static TLB initialization completes");
      if (a[1].index == 10) {
        if (!r(0) || !cp[10])
          return error("Unknown ASID in static TLB initialization");
        const auto hi = static_cast<uint32_t>(*r(0)) & 0xffffe0ff;
        if ((hi ^ *cp[10]) & 255) {
          auto changed = transition(static_cast<uint32_t>(O::MTC0), hi);
          if (!changed)
            return changed;
        }
      }
      cp[a[1].index] = r(0) ? V(static_cast<uint32_t>(*r(0))) : V{};
      if (a[1].index == 0 && cp[0])
        cp[0] = *cp[0] & 63;
      if (a[1].index == 5 && cp[5])
        cp[5] = *cp[5] & 0x1ffe000;
      if (a[1].index == 10 && cp[10])
        cp[10] = *cp[10] & 0xffffe0ff;
      if (a[1].index == 2 && cp[2])
        cp[2] = *cp[2] & 0x83ffffff;
      if (a[1].index == 3 && cp[3])
        cp[3] = *cp[3] & 0x03ffffff;
      if (a[1].index == 6 && cp[6]) {
        cp[6] = *cp[6] & 63;
        if (*cp[6] > 47)
          return error("Invalid Wired value in TLB initialization");
      }
      if (a[1].index == 12 && cp[12]) {
        cp[12] = *cp[12] & REEMOTION_COP0_STATUS_MASK;
        if ((*cp[12] & 4) || ((*cp[12] & 0x18) && !(*cp[12] & 2)))
          return error("Unsupported privilege or ERL transition during TLB "
                       "initialization");
      }
      break;
    case O::MFC0:
      if (a[1].index != 0 && a[1].index != 2 && a[1].index != 3 &&
          a[1].index != 5 && a[1].index != 10 && a[1].index != 6 &&
          a[1].index != 12 && a[1].index != 28)
        return error("Unsupported COP0 read during TLB initialization");
      if (cp[a[1].index])
        value = word(*cp[a[1].index]);
      break;
    case O::DI:
    case O::EI:
      destination = false;
      // EDI/privilege may be unknown; do not retain a possibly stale Status.
      cp[12].reset();
      break;
    case O::TLBWI: {
      destination = false;
      const auto write_count = std::count_if(
          plan.steps.begin(), plan.steps.end(), [](const auto &s) {
            return s.opcode == static_cast<uint32_t>(O::TLBWI);
          });
      if (write_count >= options.write_limit)
        return error("Static TLB initialization write budget exhausted");
      for (auto k : {0, 2, 3, 5, 10})
        if (!cp[k])
          return error("TLB configuration depends on an unknown value");
      auto changed = transition(static_cast<uint32_t>(i.opcode), *cp[10]);
      if (!changed)
        return changed;
      seen.insert(i.guest_pc);
      break;
    }
    case O::SYNC_L:
    case O::SYNC_P:
      destination = false;
      break;
    case O::SW:
    case O::SD:
    case O::SB:
    case O::SH: {
      destination = false;
      if (!r(1))
        return error("Unknown store may modify a TLB initialization table");
      unsigned n = i.opcode == O::SD   ? 8
                   : i.opcode == O::SW ? 4
                   : i.opcode == O::SH ? 2
                                       : 1;
      std::uint32_t offset;
      const auto &ranges = plan.stages.back().ranges;
      auto bank = reemotion_map_address(ranges.data(), ranges.size(),
                                        *r(1) + a[2].value, n, 2, &offset);
      if (bank != 1 && bank != 2)
        return error(
            "Device effects cannot be used to prove static TLB initialization");
      for (unsigned j = 0; j < n; ++j)
        dirty.insert(offset + j + (bank == 2 ? 0x70000000U : 0));
      break;
    }
    default:
      return error("Unmodeled effect in static TLB initialization");
    }
    if (destination && a[0].index)
      regs[a[0].index] = value;
    regs[0] = 0;
    return {};
  };
  for (unsigned retired = 0; retired < options.step_limit; ++retired) {
    auto found = code.find(pc);
    if (found == code.end()) {
      if (seen == writes)
        return plan;
      return fail("Unknown target prevents proving TLB initialization");
    }
    const auto &i = *found->second;
    if (!ps2::ee_has_delay_slot(i.opcode)) {
      auto result = plain(i);
      if (!result) {
        if (result.error().message.find("budget exhausted") !=
            std::string::npos)
          return failure(result.error());
        if (seen == writes && i.opcode != O::TLBWI && i.opcode != O::MTC0 &&
            !may_reconfigure(pc))
          return plan;
        return failure(result.error());
      }
      pc += 4;
      continue;
    }
    const auto &a = i.operands;
    if (++analyzed > options.step_limit)
      return fail("Static TLB initialization analysis step budget exhausted");
    std::uint32_t target = pc + 8;
    bool taken = true, call = false;
    if (i.opcode == O::BEQ || i.opcode == O::BNE || i.opcode == O::BEQL ||
        i.opcode == O::BNEL) {
      if (!regs[a[0].index] || !regs[a[1].index]) {
        if (seen == writes && !may_reconfigure(pc))
          return plan;
        return fail(
            "Unknown branch prevents proving one TLB initialization path");
      }
      taken = (*regs[a[0].index] == *regs[a[1].index]) ==
              (i.opcode == O::BEQ || i.opcode == O::BEQL);
      if (taken)
        target = a[2].value;
    } else if (i.opcode == O::BLTZ || i.opcode == O::BLTZL ||
               i.opcode == O::BLTZAL || i.opcode == O::BLTZALL ||
               i.opcode == O::BGEZ || i.opcode == O::BGEZL ||
               i.opcode == O::BGEZAL || i.opcode == O::BGEZALL ||
               i.opcode == O::BLEZ || i.opcode == O::BLEZL ||
               i.opcode == O::BGTZ || i.opcode == O::BGTZL) {
      if (!regs[a[0].index]) {
        if (seen == writes && !may_reconfigure(pc))
          return plan;
        return fail(
            "Unknown branch prevents proving one TLB initialization path");
      }
      const auto value = *regs[a[0].index];
      const bool negative = (value >> 63) != 0;
      if (i.opcode == O::BLTZ || i.opcode == O::BLTZL ||
          i.opcode == O::BLTZAL || i.opcode == O::BLTZALL)
        taken = negative;
      else if (i.opcode == O::BLEZ || i.opcode == O::BLEZL)
        taken = negative || !value;
      else if (i.opcode == O::BGTZ || i.opcode == O::BGTZL)
        taken = !negative && value;
      else
        taken = !negative;
      if (ps2::ee_is_link_branch(i.opcode))
        regs[31] = word(pc + 8);
      call = ps2::ee_is_link_branch(i.opcode) && taken;
      if (taken)
        target = a[1].value;
    } else if (i.opcode == O::J || i.opcode == O::JAL) {
      target = a[0].value;
      call = i.opcode == O::JAL;
    } else if (i.opcode == O::JR) {
      if (!regs[a[0].index])
        return fail("Unknown indirect target in TLB initialization");
      const auto bits = *regs[a[0].index];
      target = bits;
      if (bits != target && bits != word(target))
        return fail("Noncanonical TLB initialization target");
      if (!returns.empty() && target == returns.back())
        returns.pop_back();
    } else
      return fail("Unmodeled control flow in TLB initialization");
    if (call) {
      if (returns.size() >= options.call_limit)
        return fail("Static TLB initialization call depth exhausted");
      returns.push_back(pc + 8);
      regs[31] = word(pc + 8);
    }
    auto slot = code.find(pc + 4);
    if (slot == code.end() || ps2::ee_has_delay_slot(slot->second->opcode))
      return fail("Unsupported TLB initialization delay slot");
    if (taken || !ps2::ee_annuls_delay_slot(i.opcode)) {
      auto result = plain(*slot->second);
      if (!result)
        return failure(result.error());
    }
    pc = target;
  }
  return fail("Static TLB initialization analysis step budget exhausted");
}
} // namespace reemotion::ir
