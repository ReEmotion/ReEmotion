#include "reemotion/aot/vu_discovery.hpp"
#include "reemotion/runtime/fixed_address.h"
#include "stub/ee_integer.h"

#include <algorithm>
#include <bit>
#include <iomanip>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SmallVector.h>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

namespace reemotion::aot {
namespace {
using O = ps2::EeOpcode;
using Value = std::optional<std::uint64_t>;
struct CallFrame {
  std::uint32_t call_pc{}, return_pc{};
};
// This is a bounded constant-propagation model, not guest execution. nullopt
// means unknown, including an overwritten byte whose new value is unknown.
// Keeping that write prevents a later read from resurrecting startup bytes.
struct State {
  std::uint32_t pc{};
  std::array<Value, 32> gpr{};
  std::array<Value, 32> gpr_high{};
  Value cmsar0;
  std::vector<CallFrame> call_stack;
  llvm::DenseMap<std::uint64_t, std::optional<std::byte>> writes{};
  // Provenance is separate from contents so an upload can be explained without
  // making the instruction PC part of the eventual native block identity.
  llvm::DenseMap<std::uint64_t, std::uint32_t> upload_pcs{};
  llvm::DenseSet<std::uint64_t> unknown_branches{};
};
std::uint64_t sext32(std::uint64_t value) {
  const auto low = static_cast<std::uint32_t>(value);
  return low & 0x80000000U ? 0xffffffff00000000ULL | low : low;
}
// Separate namespaces for RAM, scratchpad and VU storage; aliases share keys.
std::optional<std::uint32_t> key(std::uint64_t address, unsigned width) {
  const auto a = static_cast<std::uint32_t>(address);
  if (address != a && address != sext32(a))
    return {};
  const auto physical = a & 0x1fffffffU;
  if ((a < 0x20000000U || (a & 0xc0000000U) == 0x80000000U) &&
      ((physical >= 0x11000000U && physical < 0x11001000U &&
        width <= 0x11001000U - physical) ||
       (physical >= 0x11004000U && physical < 0x11005000U &&
        width <= 0x11005000U - physical)))
    return physical;
  std::uint32_t offset = 0;
  const auto bank = reemotion_fixed_address_v0(address, width, &offset);
  if (bank == 1)
    return offset;
  if (bank == 2)
    return 0x70000000U + offset;
  return {};
}
std::optional<std::byte> read_byte(const ir::Module &module, const State &state,
                                   std::uint32_t address) {
  if (const auto it = state.writes.find(address); it != state.writes.end())
    return it->second;
  // Packaged guest-copy regions describe expected uploads, not bytes already
  // present at startup. Only explicit modeled stores populate those addresses.
  for (const auto &region : module.image.regions) {
    if (region.installation != ir::SourceInstallation::startup)
      continue;
    const auto base = key(region.guest_start, region.memory_size);
    if (!base || address < *base ||
        std::uint64_t(address) >= std::uint64_t(*base) + region.memory_size)
      continue;
    const auto offset = address - *base;
    if (offset >= region.byte_count)
      return std::byte{0};
    return module.image.bytes[region.image_offset + offset];
  }
  return {};
}
Value load(const ir::Module &module, const State &state, Value address,
           unsigned width) {
  // Only modeled storage is readable here, never devices. One unknown byte
  // makes the whole scalar unknown rather than a fabricated partial constant.
  if (!address || (*address & (width - 1)))
    return {};
  const auto base = key(*address, width);
  if (!base)
    return {};
  std::uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i) {
    const auto byte = read_byte(module, state, *base + i);
    if (!byte)
      return {};
    value |= std::to_integer<std::uint64_t>(*byte) << (8 * i);
  }
  return value;
}
void boundary(VuDiscovery &report, std::uint32_t pc, std::string message) {
  if (std::none_of(report.boundaries.begin(), report.boundaries.end(),
                   [&](const auto &b) {
                     return b.guest_pc == pc && b.message == message;
                   }))
    report.boundaries.push_back({pc, std::move(message)});
}
void capture(const State &state, unsigned entry, VuDiscovery &report,
             std::uint32_t call_pc) {
  VuProgramCandidate candidate{call_pc, entry, {}, {}, {}, {}, {}};
  for (const auto &frame : state.call_stack)
    candidate.call_path.push_back(frame.call_pc);
  if (entry >= 4096 || (entry & 7)) {
    boundary(report, call_pc, "Invalid VCALLMS MicroMem0 entry");
    return;
  }
  std::array<std::byte, 4096> micro{};
  std::array<std::uint8_t, 4096> known{};
  // Zero-filled scratch storage is not evidence of an uploaded instruction.
  // The known mask restricts discovery to bytes proven at this specific call.
  for (unsigned at = 0; at < 4096; ++at) {
    const auto it = state.writes.find(0x11000000u + at);
    if (it != state.writes.end() && it->second) {
      micro[at] = *it->second;
      known[at] = 1;
    }
  }
  if (std::any_of(known.begin() + entry, known.begin() + entry + 8,
                  [](auto b) { return !b; })) {
    boundary(report, call_pc,
             "MicroMem0 contains unknown or unuploaded instruction bytes");
    return;
  }
  auto graph = ps2::discover_vu_blocks(micro, entry, known);
  if (graph) {
    candidate.blocks = std::move(graph->blocks);
    for (const auto &e : graph->boundaries)
      boundary(report, call_pc,
               "micro-PC " + std::to_string(e.micro_pc) + ": " + e.message);
  } else
    boundary(report, call_pc, graph.error().message);
  if (candidate.blocks.empty())
    return;
  // Unresolved exits need not discard proven blocks. Runtime byte validation
  // and interpretation handle paths outside this static discovery result.
  // Inspection envelope only; individual block dependencies govern native
  // validity.
  unsigned last = entry;
  for (const auto &block : candidate.blocks)
    last = std::max(last,
                    block.micro_pc + static_cast<unsigned>(block.bytes.size()));
  if (last == entry) {
    for (unsigned at = entry; at < 4096 && known[at]; ++at)
      last = at + 1;
  }
  candidate.bytes.assign(micro.begin() + entry, micro.begin() + last);
  for (const auto &block : candidate.blocks)
    for (unsigned at = block.micro_pc; at < block.micro_pc + block.bytes.size();
         ++at) {
      if (const auto origin = state.upload_pcs.find(0x11000000u + at);
          origin != state.upload_pcs.end())
        candidate.upload_pcs.push_back(origin->second);
    }
  std::sort(candidate.upload_pcs.begin(), candidate.upload_pcs.end());
  candidate.upload_pcs.erase(
      std::unique(candidate.upload_pcs.begin(), candidate.upload_pcs.end()),
      candidate.upload_pcs.end());
  candidate.digest = ir::source_digest(candidate.bytes);
  if (std::none_of(
          report.programs.begin(), report.programs.end(), [&](const auto &p) {
            return p.call_pc == candidate.call_pc && p.micro_entry == entry &&
                   p.bytes == candidate.bytes &&
                   p.call_path == candidate.call_path;
          }))
    report.programs.push_back(std::move(candidate));
}

bool plain(const ir::Module &module, const ir::GuestInstruction &instruction,
           State &state, VuDiscovery &report) {
  // Propagate constants only for modeled effects; stopping on an unknown
  // effect is safer than treating an unimplemented instruction as a NOP.
  const auto &p = instruction.operands;
  auto read = [&](unsigned i) { return state.gpr[p[i].index]; };
  auto write = [&](Value value) {
    if (p[0].index)
      state.gpr[p[0].index] = value;
  };
  auto binary = [&](auto operation) {
    const auto a = read(1), b = read(2);
    write(a && b ? Value(operation(*a, *b)) : Value{});
  };
  if (ps2::ee_is_checked_arithmetic(instruction.opcode)) {
    const auto a = read(1);
    const auto b =
        instruction.opcode == O::ADDI || instruction.opcode == O::DADDI
            ? Value(p[2].value)
            : read(2);
    uint64_t result = 0;
    if (a && b &&
        reemotion_checked_arithmetic(static_cast<uint32_t>(instruction.opcode),
                                     *a, *b, &result))
      return false; // Proven fault has no successor or destination write.
    write(a && b ? Value(result) : Value{});
    return true;
  }
  if (ps2::ee_is_trap(instruction.opcode)) {
    const auto a = read(0);
    const auto b = instruction.operand_count == 2 ? Value(p[1].value) : read(1);
    return !(a && b &&
             reemotion_trap_condition(static_cast<uint32_t>(instruction.opcode),
                                      *a, *b));
  }
  if (const auto *mmi = ps2::ee_mmi_info(instruction.opcode);
      mmi && instruction.opcode != O::POR) {
    if ((mmi->effects & 1) && p[0].index) {
      state.gpr[p[0].index].reset();
      // Scalar MMI writes preserve high64; packed writes replace both halves.
      if (p[0].width == 128)
        state.gpr_high[p[0].index].reset();
    }
    return true;
  }
  // Register-only macros preserve EE constants and upload knowledge. Stores
  // retain their conservative DataMem invalidation in the switch below.
  if (ps2::ee_is_vu_macro(instruction.opcode) &&
      instruction.opcode != O::VSQI && instruction.opcode != O::VISWR &&
      instruction.opcode != O::VSQD)
    return true;
  switch (instruction.opcode) {
  case O::LUI:
    write(sext32(p[1].value << 16));
    return true;
  case O::ADDIU:
  case O::DADDIU: {
    auto value = read(1);
    if (value)
      *value += p[2].value;
    if (value && instruction.opcode == O::ADDIU)
      *value = sext32(*value);
    write(value);
    return true;
  }
  case O::ORI:
  case O::ANDI:
  case O::XORI: {
    auto value = read(1);
    if (value)
      *value = instruction.opcode == O::ORI    ? *value | p[2].value
               : instruction.opcode == O::ANDI ? *value & p[2].value
                                               : *value ^ p[2].value;
    write(value);
    return true;
  }
  case O::ADDU:
    binary([](auto a, auto b) { return sext32(a + b); });
    return true;
  case O::SUBU:
    binary([](auto a, auto b) { return sext32(a - b); });
    return true;
  case O::DADDU:
    binary([](auto a, auto b) { return a + b; });
    return true;
  case O::DSUBU:
    binary([](auto a, auto b) { return a - b; });
    return true;
  case O::OR:
    binary([](auto a, auto b) { return a | b; });
    return true;
  case O::AND:
    binary([](auto a, auto b) { return a & b; });
    return true;
  case O::XOR:
    binary([](auto a, auto b) { return a ^ b; });
    return true;
  case O::SLTU:
    binary([](auto a, auto b) { return std::uint64_t(a < b); });
    return true;
  case O::SLT:
    binary([](auto a, auto b) {
      return std::uint64_t(std::bit_cast<std::int64_t>(a) <
                           std::bit_cast<std::int64_t>(b));
    });
    return true;
  case O::NOR:
    binary([](auto a, auto b) { return ~(a | b); });
    return true;
  case O::SLTI:
  case O::SLTIU: {
    const auto value = read(1);
    write(value ? Value(instruction.opcode == O::SLTI
                            ? std::bit_cast<std::int64_t>(*value) <
                                  std::bit_cast<std::int64_t>(p[2].value)
                            : *value < p[2].value)
                : Value{});
    return true;
  }
  case O::MOVZ:
  case O::MOVN: {
    const auto condition = read(2), source = read(1);
    if (condition) {
      if ((*condition == 0) == (instruction.opcode == O::MOVZ))
        write(source);
    } else if (source != read(0))
      write({});
    return true;
  }
  case O::SLL:
  case O::SRL: {
    auto value = read(1);
    if (value)
      *value = sext32(instruction.opcode == O::SLL
                          ? std::uint32_t(*value) << p[2].value
                          : std::uint32_t(*value) >> p[2].value);
    write(value);
    return true;
  }
  case O::SRA:
  case O::SLLV:
  case O::SRLV:
  case O::SRAV:
  case O::DSLL:
  case O::DSLL32:
  case O::DSLLV:
  case O::DSRL:
  case O::DSRL32:
  case O::DSRLV:
  case O::DSRA:
  case O::DSRA32:
  case O::DSRAV: {
    auto value = read(1);
    const auto op = instruction.opcode;
    const bool variable = op == O::SLLV || op == O::SRLV || op == O::SRAV ||
                          op == O::DSLLV || op == O::DSRLV || op == O::DSRAV;
    const bool word_shift =
        op == O::SRA || op == O::SLLV || op == O::SRLV || op == O::SRAV;
    const auto count = variable ? read(2) : Value(p[2].value);
    if (!value || !count) {
      write({});
      return true;
    }
    const unsigned shift =
        (*count & (word_shift ? 31U : 63U)) +
        (op == O::DSLL32 || op == O::DSRL32 || op == O::DSRA32 ? 32U : 0U);
    const bool left =
        op == O::SLLV || op == O::DSLL || op == O::DSLLV || op == O::DSLL32;
    const bool arithmetic = op == O::SRA || op == O::SRAV || op == O::DSRA ||
                            op == O::DSRAV || op == O::DSRA32;
    auto bits = word_shift ? std::uint64_t(std::uint32_t(*value)) : *value;
    if (left)
      bits <<= shift;
    else if (arithmetic) {
      if (word_shift)
        bits = sext32(bits);
      bits = std::bit_cast<std::uint64_t>(std::bit_cast<std::int64_t>(bits) >>
                                          shift);
    } else
      bits >>= shift;
    write(word_shift ? sext32(bits) : bits);
    return true;
  }
  case O::POR: {
    // Unlike scalar writes, POR computes both halves. Independent constants
    // prevent a later SQ upload from inventing an unknown upper64 value.
    const auto high_a = state.gpr_high[p[1].index],
               high_b = state.gpr_high[p[2].index];
    binary([](auto a, auto b) { return a | b; });
    if (p[0].index)
      state.gpr_high[p[0].index] =
          high_a && high_b ? Value(*high_a | *high_b) : Value{};
    return true;
  }
  case O::LB:
  case O::LBU:
  case O::LH:
  case O::LHU:
  case O::LW:
  case O::LWU:
  case O::LD:
  case O::LQ:
  case O::LQC2:
  case O::SB:
  case O::SH:
  case O::SW:
  case O::SD:
  case O::SQ:
  case O::SQC2: {
    const auto op = instruction.opcode;
    const bool store = op == O::SB || op == O::SH || op == O::SW ||
                       op == O::SD || op == O::SQ || op == O::SQC2;
    const unsigned width =
        op == O::SB || op == O::LB || op == O::LBU                     ? 1
        : op == O::SH || op == O::LH || op == O::LHU                   ? 2
        : op == O::SD || op == O::LD                                   ? 8
        : op == O::SQ || op == O::LQ || op == O::LQC2 || op == O::SQC2 ? 16
                                                                       : 4;
    auto address = read(1);
    if (address)
      *address += p[2].value;
    if (address && (op == O::LQ || op == O::SQ))
      *address &= ~15ULL;
    if (!store) {
      if (!address || !key(*address, width) || (*address & (width - 1))) {
        boundary(
            report, instruction.guest_pc,
            "Unknown, unaligned or device load may affect subsequent analysis");
        return false;
      }
      // VF values are deliberately outside this GPR constant model. A checked
      // ordinary load does not alter tracked EE registers or upload bytes.
      if (op == O::LQC2)
        return true;
      auto value = load(module, state, address, std::min(width, 8U));
      if (width == 16 && p[0].index)
        state.gpr_high[p[0].index] =
            load(module, state, address ? Value(*address + 8) : Value{}, 8);
      if (value && (op == O::LB || op == O::LH || op == O::LW)) {
        const auto sign = 1ULL << (width * 8 - 1);
        if (*value & sign)
          *value |= (~0ULL << (width * 8));
      }
      write(value);
      return true;
    }
    const auto base = address ? key(*address, width) : std::nullopt;
    // An unknown destination could alias any tracked upload. End this path
    // rather than retaining a potentially stale MicroMem snapshot.
    if (!base || (*address & (width - 1))) {
      boundary(
          report, instruction.guest_pc,
          "Unknown, unaligned or device store may affect subsequent analysis");
      return false;
    }
    const auto value =
        op == O::SQC2 ? (p[0].index ? Value{} : Value{0}) : read(0);
    // Follow the execution profile's fatal EE code-write boundary. A path that
    // changes instruction dependencies cannot justify subsequent candidates.
    for (const auto &source : module.source_spans) {
      const auto start = key(source.guest_start, source.byte_count);
      if (start &&
          std::uint64_t(*base) < std::uint64_t(*start) + source.byte_count &&
          std::uint64_t(*start) < std::uint64_t(*base) + width) {
        boundary(report, instruction.guest_pc,
                 "Store overlaps EE instruction dependencies");
        return false;
      }
    }
    for (unsigned i = 0; i < width; ++i) {
      // Track SQ halves independently: knowing low64 does not imply that the
      // uploaded upper64 is zero or equal to it.
      const auto high =
          op == O::SQC2 ? (p[0].index ? Value{} : Value{0x3f80000000000000ULL})
                        : state.gpr_high[p[0].index];
      const auto half = i < 8 ? value : high;
      state.writes[*base + i] =
          half ? std::optional(std::byte((*half >> (8 * (i % 8))) & 255))
               : std::nullopt;
      if (*base >= 0x11000000U && *base < 0x11001000U)
        state.upload_pcs[*base + i] = instruction.guest_pc;
    }
    return true;
  }
  case O::SYNC_L:
  case O::SYNC_P:
    return true;
  case O::CTC2:
    if (p[1].index == 27) {
      state.cmsar0 = read(0);
      if (state.cmsar0)
        *state.cmsar0 &= 0xffffU;
      return true;
    }
    // FBRST changes VU execution/control, not uploaded instruction bytes.
    if (p[1].index == 28 && read(0) && *read(0) == 2) {
      // The selected reset preserves an explicitly written CMSAR0. Keep an
      // unknown startup value unknown; do not synthesize a reset entry.
      return true;
    }
    // Synchronous scalar/VF control has no EE memory effect. VU1 activation
    // and unimplemented FBRST commands still stop this analysis path.
    if (p[1].index < 19 || p[1].index == 20 || p[1].index == 21 ||
        p[1].index == 22 || p[1].index == 26 || p[1].index == 29 ||
        (p[1].index == 28 && read(0) && *read(0) == 0))
      return true;
    break;
  case O::CFC2:
    if (p[1].index == 27) {
      write(state.cmsar0);
      return true;
    }
    write({});
    return true;
  case O::QMFC2:
    if (p[0].index)
      state.gpr_high[p[0].index].reset();
    write({});
    return true;
  case O::QMTC2:
    // Raw GPR-to-VF transfer has no effect on tracked EE registers or memory.
    return true;
  case O::VSUB:
  case O::VMADD:
  case O::VMSUB:
  case O::VADDA:
  case O::VSUBA:
  case O::VMULA:
  case O::VMADDA:
  case O::VMSUBA:
  case O::VADD:
  case O::VMUL:
  case O::VMAX:
  case O::VMINI:
  case O::VISUB:
  case O::VIAND:
  case O::VIOR:
  case O::VIADD:
    // Macro arithmetic changes only VU registers/flags, not EE constants or
    // uploaded MicroMem. This analysis does not claim those values are known.
    return true;
  case O::VSQI:
  case O::VISWR:
  case O::VSQD:
    // VI addresses and VF contents are not propagated yet. Invalidate the
    // whole possible DataMem destination, including aliases, before later EE
    // loads; a micro instruction upload remains independently valid.
    for (std::uint32_t at = 0; at < 4096; ++at)
      state.writes[0x11004000u + at].reset();
    return true;
  default:
    break;
  }
  boundary(report, instruction.guest_pc,
           "Unmodeled EE effect: " +
               std::string(ps2::ee_mnemonic(instruction.opcode)));
  return false;
}
using CodeIndex = llvm::DenseMap<std::uint64_t, const ir::GuestInstruction *>;
using IncomingIndex =
    llvm::DenseMap<std::uint64_t, llvm::SmallVector<std::uint32_t, 2>>;
VuDiscovery analyze_call(const ir::Module &module, const CodeIndex &code,
                         const IncomingIndex &incoming, VuCallSite input,
                         const VuDiscoveryOptions &options) {
  VuDiscovery report;
  report.calls.push_back(std::move(input));
  auto &call = report.calls.front();
  llvm::DenseSet<std::uint64_t> ancestors;
  ancestors.reserve(code.size());
  std::vector<std::uint32_t> pending{call.guest_pc};
  std::uint64_t reverse_steps = 0;
  // Reverse xrefs explain callers, but cannot prove an executable path through
  // unresolved indirect edges. Forward exploration still starts at EE entry.
  while (!pending.empty()) {
    if (reverse_steps == std::uint64_t(options.max_instructions) * 4) {
      boundary(report, call.guest_pc,
               "Reverse xref budget exhausted; entry exploration remains "
               "independent");
      break;
    }
    ++reverse_steps;
    const auto pc = pending.back();
    pending.pop_back();
    if (!ancestors.insert(pc).second)
      continue;
    if (const auto it = incoming.find(pc); it != incoming.end())
      pending.insert(pending.end(), it->second.begin(), it->second.end());
  }
  const bool static_entry_path = ancestors.contains(module.entry_pc);
  State initial;
  initial.writes.reserve(4096);
  initial.upload_pcs.reserve(4096);
  initial.unknown_branches.reserve(options.max_paths);
  // Unknown initial GPRs stay unknown except r0. Actual guest instructions,
  // not ABI names or ELF symbol guesses, establish the upload constants.
  initial.pc = module.entry_pc;
  initial.gpr[0] = 0;
  initial.gpr_high[0] = 0;
  std::vector<State> paths{std::move(initial)};
  unsigned path_count = 1;
  auto observe_start = [&](const ir::GuestInstruction &instruction,
                           State &state) {
    if (instruction.guest_pc == call.guest_pc) {
      const auto entry =
          call.register_entry ? state.cmsar0 : Value(call.micro_entry / 8);
      if (entry) {
        const auto address = static_cast<std::uint32_t>(*entry * 8);
        call.entry_candidates.push_back(address);
        capture(state, address, report, instruction.guest_pc);
      } else
        boundary(report, instruction.guest_pc,
                 "VCALLMSR CMSAR0 entry is unknown");
      for (const auto &frame : state.call_stack)
        call.caller_pcs.push_back(frame.call_pc);
      return true;
    }
    // Earlier synchronous starts may change DataMem, never EE GPRs/MicroMem.
    // Use the same observation path for ordinary instructions and executed
    // slots.
    for (auto &[address, value] : state.writes)
      if (address >= 0x11004000U && address < 0x11005000U)
        value.reset();
    return false;
  };
  while (!paths.empty()) {
    auto state = std::move(paths.back());
    paths.pop_back();
    while (report.analyzed_instructions < options.max_instructions) {
      const auto found = code.find(state.pc);
      if (found == code.end()) {
        boundary(report, state.pc,
                 "No canonical EE instruction at the reached PC");
        break;
      }
      const auto &instruction = *found->second;
      ++report.analyzed_instructions;
      if (instruction.opcode == O::VCALLMS ||
          instruction.opcode == O::VCALLMSR) {
        if (observe_start(instruction, state))
          break;
        state.pc += 4;
        continue;
      }
      if (!ps2::ee_has_delay_slot(instruction.opcode)) {
        if (!plain(module, instruction, state, report))
          break;
        state.pc += 4;
        continue;
      }
      Value target;
      // Capture branch inputs before the slot; its writes affect successors,
      // never the already resolved control target or condition.
      std::optional<bool> taken;
      const bool indirect =
          instruction.opcode == O::JR || instruction.opcode == O::JALR;
      const bool link =
          instruction.opcode == O::JAL ||
          ps2::ee_is_link_branch(instruction.opcode) ||
          (instruction.opcode == O::JALR && instruction.operands[0].index != 0);
      const auto &p = instruction.operands;
      switch (instruction.opcode) {
      case O::J:
      case O::JAL:
        target = p[0].value;
        taken = true;
        if (instruction.opcode == O::JAL)
          state.gpr[31] = sext32(state.pc + 8U);
        break;
      case O::JR:
      case O::JALR:
        if (instruction.opcode == O::JALR && p[0].index == p[1].index) {
          boundary(report, state.pc, "Restricted JALR source/link overlap");
          break;
        }
        target = state.gpr[p[instruction.opcode == O::JR ? 0 : 1].index];
        taken = true;
        if (instruction.opcode == O::JALR && p[0].index)
          state.gpr[p[0].index] = sext32(state.pc + 8U);
        break;
      case O::BEQ:
      case O::BNE:
      case O::BEQL:
      case O::BNEL: {
        target = p[2].value;
        const auto a = state.gpr[p[0].index], b = state.gpr[p[1].index];
        if (a && b)
          taken = (*a == *b) == (instruction.opcode == O::BEQ ||
                                 instruction.opcode == O::BEQL);
        break;
      }
      case O::BGEZL:
      case O::BGEZALL:
      case O::BGEZ:
      case O::BGEZAL:
      case O::BGTZL:
      case O::BGTZ:
      case O::BLEZL:
      case O::BLEZ:
      case O::BLTZL:
      case O::BLTZAL:
      case O::BLTZALL:
      case O::BLTZ: {
        target = p[1].value;
        const auto value = state.gpr[p[0].index];
        if (ps2::ee_is_link_branch(instruction.opcode))
          state.gpr[31] = sext32(state.pc + 8U);
        if (value) {
          const auto signed_value = std::bit_cast<std::int64_t>(*value);
          taken = (instruction.opcode == O::BLTZ ||
                   instruction.opcode == O::BLTZL ||
                   instruction.opcode == O::BLTZAL ||
                   instruction.opcode == O::BLTZALL)
                      ? signed_value < 0
                  : (instruction.opcode == O::BLEZ ||
                     instruction.opcode == O::BLEZL)
                      ? signed_value <= 0
                  : (instruction.opcode == O::BGTZ ||
                     instruction.opcode == O::BGTZL)
                      ? signed_value > 0
                      : signed_value >= 0;
        }
        break;
      }
      case O::BC0F:
      case O::BC0T:
      case O::BC0FL:
      case O::BC0TL:
      case O::BC1F:
      case O::BC1T:
      case O::BC1FL:
      case O::BC1TL:
        target = p[0].value;
        break;
      default:
        boundary(report, state.pc, "Unmodeled branch condition");
        break;
      }
      if (!target ||
          (*target != std::uint32_t(*target) && *target != sext32(*target)) ||
          (*target & 3)) {
        boundary(report, state.pc,
                 "Unknown or invalid full-width control target");
        break;
      }
      const auto slot = code.find(state.pc + 4U);
      if (slot == code.end() || ps2::ee_has_delay_slot(slot->second->opcode)) {
        boundary(report, state.pc,
                 "Missing or unsupported control transfer in delay slot");
        break;
      }
      const auto fallthrough = state.pc + 8U;
      const VuControlXref xref{state.pc, static_cast<std::uint32_t>(*target),
                               indirect, link};
      if (!taken || *taken) {
        if (std::find(report.control_xrefs.begin(), report.control_xrefs.end(),
                      xref) == report.control_xrefs.end())
          report.control_xrefs.push_back(xref);
      }
      // Only an unresolved conditional link needs the old call history on
      // its fallthrough path. Known branches keep a single mutable state.
      std::vector<CallFrame> saved_stack;
      if (!taken && link)
        saved_stack = state.call_stack;
      // This history records provenance, not guest function boundaries. Pop
      // only a proven return PC; unresolved jumps do not invent returns.
      if (link && (!taken || *taken)) {
        if (state.call_stack.size() == options.max_paths) {
          boundary(report, state.pc, "Analysis call depth budget exhausted");
          break;
        }
        state.call_stack.push_back({state.pc, fallthrough});
      } else if (indirect && !state.call_stack.empty() &&
                 state.call_stack.back().return_pc == *target)
        state.call_stack.pop_back();
      // A likely branch skips the slot on its untaken path. Fork before
      // applying the slot; ordinary branches share its effects on both
      // successors. Do not copy the byte-memory maps for a known jump or
      // branch: upload loops can execute thousands of these transfers.
      std::optional<State> untaken;
      if (!taken && ps2::ee_annuls_delay_slot(instruction.opcode))
        untaken.emplace(state);
      if ((!taken || *taken ||
           !ps2::ee_annuls_delay_slot(instruction.opcode))) {
        if (report.analyzed_instructions == options.max_instructions)
          break;
        ++report.analyzed_instructions;
        if (slot->second->opcode == O::VCALLMS ||
            slot->second->opcode == O::VCALLMSR) {
          if (observe_start(*slot->second, state))
            break;
        } else if (!plain(module, *slot->second, state, report))
          break;
      }
      if (!taken) {
        // Unknown conditions preserve both feasible snapshots within a bounded
        // search. Repeated unresolved branches stop expansion, not other paths.
        if (!state.unknown_branches.insert(instruction.guest_pc).second) {
          boundary(report, instruction.guest_pc,
                   "Unresolved branch cycle; other paths remain candidates");
          break;
        }
        if (path_count == options.max_paths) {
          boundary(report, instruction.guest_pc,
                   "Unknown branch exceeds the path budget");
          break;
        }
        ++path_count;
        if (!untaken)
          untaken.emplace(state);
        if (link)
          untaken->call_stack = std::move(saved_stack);
        untaken->pc = fallthrough;
        untaken->unknown_branches = state.unknown_branches;
        // Preserve fallthrough-first traversal and move the taken state into
        // the worklist rather than making a second deep copy.
        state.pc = std::uint32_t(*target);
        paths.push_back(std::move(state));
        state = std::move(*untaken);
        continue;
      }
      state.pc = *taken ? std::uint32_t(*target) : fallthrough;
    }
    if (report.analyzed_instructions == options.max_instructions) {
      boundary(report, state.pc, "VU discovery instruction budget exhausted");
      break;
    }
  }
  // Resolution proves at least one snapshot, not every runtime invocation or
  // dynamically generated MicroMem version at this call site.
  call.resolved =
      std::any_of(report.programs.begin(), report.programs.end(),
                  [&](const auto &p) { return p.call_pc == call.guest_pc; });
  if (!call.resolved && !static_entry_path)
    boundary(report, call.guest_pc,
             "No resolved entry-to-call path, including bounded "
             "indirect-target analysis");
  for (auto *values : {&call.caller_pcs, &call.entry_candidates}) {
    std::sort(values->begin(), values->end());
    values->erase(std::unique(values->begin(), values->end()), values->end());
  }
  if (!call.resolved)
    boundary(report, call.guest_pc,
             "No known upload snapshot at this call; runtime discovery remains "
             "required");
  return report;
}
} // namespace

Result<VuDiscovery, ir::IrError>
discover_vu0_programs(const ir::Module &module,
                      const VuDiscoveryOptions &options) {
  const auto valid =
      ir::verify_module(module, {module.id, module.semantic_profile_id,
                                 module.timing_profile_id, module.image.id});
  if (!valid)
    return failure(valid.error());
  if (!options.max_paths || options.max_paths > 1024 ||
      !options.max_instructions || options.max_instructions > (1U << 20))
    return failure(ir::IrError{ir::IrErrorKind::resource_limit, 0,
                               "Invalid VU discovery budget"});
  VuDiscovery report;
  CodeIndex code;
  code.reserve(module.instructions.size());
  for (const auto &instruction : module.instructions)
    code.try_emplace(instruction.guest_pc, &instruction);
  IncomingIndex incoming;
  incoming.reserve(code.size());
  std::set<std::uint32_t> continuations;
  // Return continuations supply possible reverse-xref edges. Forward analysis
  // must still prove actual register targets before following an indirect edge.
  for (const auto &instruction : module.instructions)
    if (instruction.opcode == O::JAL || instruction.opcode == O::JALR)
      continuations.insert(instruction.guest_pc + 8U);
  std::uint64_t edges = 0;
  bool graph_truncated = false;
  auto edge = [&](std::uint32_t from, std::uint32_t to) {
    if (!code.contains(to))
      return;
    if (edges == std::uint64_t(options.max_instructions) * 4) {
      graph_truncated = true;
      return;
    }
    // Hash lookup is unordered; predecessor traversal must stay PC-ordered
    // because the reverse worklist consumes a bounded exploration budget.
    auto &predecessors = incoming[to];
    const auto at =
        std::lower_bound(predecessors.begin(), predecessors.end(), from);
    if (at == predecessors.end() || *at != from) {
      predecessors.insert(at, from);
      ++edges;
    }
  };
  for (const auto &instruction : module.instructions) {
    const auto pc = instruction.guest_pc;
    if (instruction.opcode == O::VCALLMS || instruction.opcode == O::VCALLMSR) {
      VuCallSite call;
      call.guest_pc = pc;
      call.register_entry = instruction.opcode == O::VCALLMSR;
      if (!call.register_entry) {
        call.micro_entry =
            static_cast<std::uint32_t>(instruction.operands[0].value * 8);
        call.entry_candidates.push_back(call.micro_entry);
      }
      report.calls.push_back(std::move(call));
    }
    if (instruction.opcode == O::SYSCALL || instruction.opcode == O::BREAK ||
        instruction.opcode == O::ERET)
      continue;
    edge(pc, pc + 4U);
    if (!ps2::ee_has_delay_slot(instruction.opcode))
      continue;
    for (unsigned i = 0; i < instruction.operand_count; ++i)
      if (instruction.operands[i].kind == ps2::OperandKind::guest_target)
        edge(pc + 4U,
             static_cast<std::uint32_t>(instruction.operands[i].value));
    if ((instruction.opcode == O::JR || instruction.opcode == O::JALR) &&
        continuations.size() <= options.max_paths)
      for (const auto continuation : continuations)
        edge(pc + 4U, continuation);
  }
  if (graph_truncated)
    boundary(report, module.entry_pc,
             "CFG xref budget exhausted; call inventory is complete but xrefs "
             "are partial");
  const auto task_count = std::min<std::size_t>(
      {report.calls.size(), options.max_paths, options.max_instructions});
  // Inventory all calls even when only a prefix fits analysis budgets. The
  // remaining entries retain explicit boundaries instead of disappearing.
  // Each call owns a deterministic share of the global instruction budget.
  std::vector<VuDiscovery> results(task_count);
  for (std::size_t i = 0; i < task_count; ++i) {
    auto quota = options;
    quota.max_instructions = options.max_instructions / task_count +
                             (i < options.max_instructions % task_count);
    results[i] = analyze_call(module, code, incoming, report.calls[i], quota);
  }
  // Analyze all calls against the initial xref graph before merging newly
  // proven edges. Earlier results must not change later calls' input facts.
  std::set<std::tuple<std::uint32_t, std::uint32_t, bool, bool>> xrefs;
  for (std::size_t i = 0; i < task_count; ++i) {
    auto &result = results[i];
    report.analyzed_instructions += result.analyzed_instructions;
    report.calls[i] = std::move(result.calls.front());
    for (auto &program : result.programs)
      report.programs.push_back(std::move(program));
    for (auto &item : result.boundaries)
      boundary(report, item.guest_pc, std::move(item.message));
    for (const auto &item : result.control_xrefs) {
      if (xrefs
              .emplace(item.origin_pc, item.target_pc, item.indirect, item.link)
              .second)
        report.control_xrefs.push_back(item);
      edge(item.origin_pc + 4U, item.target_pc);
    }
  }
  if (graph_truncated)
    boundary(report, module.entry_pc,
             "CFG xref budget exhausted; call inventory is complete but xrefs "
             "are partial");
  for (std::size_t i = task_count; i < report.calls.size(); ++i)
    boundary(report, report.calls[i].guest_pc,
             "Call analysis budget exhausted");
  for (auto &call : report.calls)
    // Report predecessors after merging newly proven indirect xrefs. They are
    // explanatory evidence, not a cached runtime target or native binding.
    if (const auto it = incoming.find(call.guest_pc); it != incoming.end())
      call.predecessors.assign(it->second.begin(), it->second.end());
  return report;
}

std::vector<ps2::VuBlock> collect_vu0_blocks(const VuDiscovery &report) {
  // Sort borrowed candidates first so duplicate source bytes/pairs are never
  // copied. Stable ordering retains the first representative, as discovery
  // provenance is not part of native block identity.
  llvm::SmallVector<const ps2::VuBlock *, 16> candidates;
  for (const auto &program : report.programs)
    for (const auto &block : program.blocks)
      candidates.push_back(&block);
  std::stable_sort(
      candidates.begin(), candidates.end(), [](const auto *a, const auto *b) {
        return a->micro_pc != b->micro_pc ? a->micro_pc < b->micro_pc
                                          : a->bytes < b->bytes;
      });
  candidates.erase(std::unique(candidates.begin(), candidates.end(),
                               [](const auto *a, const auto *b) {
                                 return a->micro_pc == b->micro_pc &&
                                        a->bytes == b->bytes;
                               }),
                   candidates.end());
  std::vector<ps2::VuBlock> blocks;
  blocks.reserve(candidates.size());
  for (const auto *block : candidates)
    blocks.push_back(*block);
  return blocks;
}

std::string format_vu_discovery(const VuDiscovery &report) {
  std::ostringstream out;
  out << "vu0.discovery instructions=" << report.analyzed_instructions << '\n';
  for (const auto &call : report.calls) {
    out << "vu0.call pc=0x" << std::hex << call.guest_pc << " micro_entry=";
    if (call.register_entry)
      out << "cmsar0";
    else
      out << "0x" << call.micro_entry;
    out << " resolved=" << (call.resolved ? "true" : "false")
        << " predecessors=";
    for (const auto pc : call.predecessors)
      out << "0x" << std::hex << pc << ' ';
    out << "callers=";
    for (const auto pc : call.caller_pcs)
      out << "0x" << std::hex << pc << ' ';
    out << "entries=";
    for (const auto pc : call.entry_candidates)
      out << "0x" << std::hex << pc << ' ';
    out << '\n';
  }
  for (std::size_t i = 0; i < report.programs.size(); ++i) {
    const auto &program = report.programs[i];
    out << "vu0.program " << std::dec << i << " call_pc=0x" << std::hex
        << program.call_pc << " micro_entry=0x" << program.micro_entry
        << " bytes=" << std::dec << program.bytes.size()
        << " blocks=" << program.blocks.size() << " crc32c=0x" << std::hex
        << std::setfill('0') << std::setw(8) << program.digest;
    out << " upload_pcs=";
    for (const auto pc : program.upload_pcs)
      out << "0x" << std::hex << pc << ' ';
    out << "call_path=";
    for (const auto pc : program.call_path)
      out << "0x" << std::hex << pc << ' ';
    out << '\n';
  }
  for (const auto &xref : report.control_xrefs)
    out << "vu0.xref from=0x" << std::hex << xref.origin_pc << " to=0x"
        << xref.target_pc << " indirect=" << (xref.indirect ? "true" : "false")
        << " link=" << (xref.link ? "true" : "false") << '\n';
  for (const auto &b : report.boundaries)
    out << "vu0.boundary pc=0x" << std::hex << b.guest_pc << ' ' << b.message
        << '\n';
  return out.str();
}
} // namespace reemotion::aot
