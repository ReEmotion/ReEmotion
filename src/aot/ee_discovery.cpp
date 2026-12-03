#include "reemotion/aot/ee_program.hpp"
#include <algorithm>
#include <bit>
#include <llvm/ADT/DenseMap.h>
#include <map>

namespace reemotion::aot {
namespace {
using O = ps2::EeOpcode;
struct Facts {
  std::array<std::uint64_t, 32> values{};
  std::uint32_t known = 1;
  std::optional<std::uint64_t> get(unsigned r) const {
    return (known & (1U << r)) ? std::optional(values[r]) : std::nullopt;
  }
  void set(unsigned r, std::optional<std::uint64_t> value) {
    if (!r)
      return;
    if (value) {
      values[r] = *value;
      known |= 1U << r;
    } else
      known &= ~(1U << r);
  }
};
std::uint64_t sx32(std::uint32_t bits) {
  return std::uint64_t(std::int64_t(std::bit_cast<std::int32_t>(bits)));
}
std::span<const std::byte> at(const ir::SourceImage &image, std::uint32_t pc) {
  for (const auto &r : image.regions)
    if ((r.flags & 1) && pc >= r.guest_start &&
        std::uint64_t(pc - r.guest_start) + 4 <= r.byte_count &&
        r.image_offset <= image.bytes.size() &&
        r.byte_count <= image.bytes.size() - r.image_offset)
      return std::span(image.bytes)
          .subspan(r.image_offset + pc - r.guest_start, 4);
  return {};
}
void propagate(const ps2::DecodedInstruction &i, Facts &f) {
  const auto &a = i.operands;
  const auto x = f.get(a[1].index), y = f.get(a[2].index);
  const auto d = a[0].index;
  switch (i.opcode) {
  case O::LUI:
    f.set(d, sx32(std::uint32_t(a[1].value) << 16));
    break;
  case O::ADDIU:
    f.set(d, x ? std::optional(sx32(std::uint32_t(*x + a[2].value)))
               : std::nullopt);
    break;
  case O::DADDIU:
    f.set(d, x ? std::optional(*x + a[2].value) : std::nullopt);
    break;
  case O::ORI:
  case O::ANDI:
  case O::XORI:
    if (!x)
      f.set(d, {});
    else
      f.set(d, i.opcode == O::ORI    ? *x | a[2].value
               : i.opcode == O::ANDI ? *x & a[2].value
                                     : *x ^ a[2].value);
    break;
  case O::OR:
  case O::AND:
  case O::XOR:
  case O::ADDU:
  case O::SUBU:
  case O::DADDU:
  case O::DSUBU:
    if (x && y) {
      auto result = i.opcode == O::OR                               ? *x | *y
                    : i.opcode == O::AND                            ? *x & *y
                    : i.opcode == O::XOR                            ? *x ^ *y
                    : (i.opcode == O::SUBU || i.opcode == O::DSUBU) ? *x - *y
                                                                    : *x + *y;
      if (i.opcode == O::ADDU || i.opcode == O::SUBU)
        result = sx32(result);
      f.set(d, result);
    } else
      f.set(d, {});
    break;
  case O::SLL:
  case O::SRL:
  case O::SRA:
    if (!x)
      f.set(d, {});
    else {
      const auto value = std::uint32_t(*x), shift = std::uint32_t(a[2].value);
      const auto bits =
          i.opcode == O::SLL ? value << shift
          : i.opcode == O::SRL
              ? value >> shift
              : std::uint32_t(std::bit_cast<std::int32_t>(value) >> shift);
      f.set(d, sx32(bits));
    }
    break;
  case O::SB:
  case O::SH:
  case O::SW:
  case O::SD:
  case O::SQ:
  case O::SWL:
  case O::SWR:
  case O::SDL:
  case O::SDR:
  case O::SWC1:
  case O::SQC2:
  case O::CACHE:
  case O::SYNC_L:
  case O::SYNC_P:
  case O::MTC0:
  case O::MTC1:
  case O::CTC1:
  case O::CTC2:
  case O::QMTC2:
    break;
  case O::LB:
  case O::LBU:
  case O::LH:
  case O::LHU:
  case O::LW:
  case O::LWU:
  case O::LD:
  case O::LQ:
  case O::LWL:
  case O::LWR:
  case O::LDL:
  case O::LDR:
  case O::MFC0:
  case O::MFC1:
  case O::CFC1:
  case O::CFC2:
  case O::QMFC2:
  case O::MFHI:
  case O::MFLO:
    // Initialized data is not immutable merely because it came from a file.
    // Never resolve a future jump from an unproved memory read.
    f.set(d, {});
    break;
  default:
    // Unmodeled effects discard facts, including implicit register writes.
    // This can miss a target but cannot invent one from stale constants.
    f = {};
  }
}
std::optional<bool> condition(const ps2::DecodedInstruction &i,
                              const Facts &f) {
  const auto x = f.get(i.operands[0].index);
  const auto y = f.get(i.operands[1].index);
  switch (i.opcode) {
  case O::J:
  case O::JAL:
  case O::JR:
  case O::JALR:
    return true;
  case O::BEQ:
  case O::BEQL:
    return x && y ? std::optional(*x == *y) : std::nullopt;
  case O::BNE:
  case O::BNEL:
    return x && y ? std::optional(*x != *y) : std::nullopt;
  case O::BLTZ:
  case O::BLTZL:
  case O::BLTZAL:
  case O::BLTZALL:
    return x ? std::optional(std::bit_cast<std::int64_t>(*x) < 0)
             : std::nullopt;
  case O::BGEZ:
  case O::BGEZL:
  case O::BGEZAL:
  case O::BGEZALL:
    return x ? std::optional(std::bit_cast<std::int64_t>(*x) >= 0)
             : std::nullopt;
  case O::BLEZ:
  case O::BLEZL:
    return x ? std::optional(std::bit_cast<std::int64_t>(*x) <= 0)
             : std::nullopt;
  case O::BGTZ:
  case O::BGTZL:
    return x ? std::optional(std::bit_cast<std::int64_t>(*x) > 0)
             : std::nullopt;
  default:
    return {};
  }
}
} // namespace

Result<EeImage, ir::IrError>
discover_ee_image(ir::SourceImage image, std::span<const std::uint32_t> roots,
                  const ir::ProfileBindings &binding, std::string name,
                  std::vector<EeDiscoveryBoundary> &boundaries,
                  std::uint32_t budget) {
  bool boundary_limit = false;
  auto boundary = [&](std::uint32_t pc, std::string message) {
    if (boundaries.size() == 65536) {
      boundary_limit = true;
      return;
    }
    boundaries.push_back({binding.module_id, pc, std::move(message)});
  };
  ir::Module empty;
  empty.id = binding.module_id;
  empty.semantic_profile_id = binding.semantic_profile_id;
  empty.timing_profile_id = binding.timing_profile_id;
  empty.image = std::move(image);
  empty.image.id = binding.source_image_id;
  auto valid = ir::verify_module(empty, binding);
  if (!valid)
    return failure(valid.error());
  if (roots.empty())
    return EeImage{std::move(name), std::move(empty)};
  if (!budget || budget > ir::max_instruction_count * 32ULL ||
      roots.size() > 65536 || boundaries.size() > 65536)
    return failure(ir::IrError{ir::IrErrorKind::resource_limit, 0,
                               "Invalid EE discovery budget"});
  struct Node {
    std::uint32_t pc;
    Facts facts;
  };
  std::vector<Node> nodes;
  std::vector<std::uint32_t> work;
  llvm::DenseMap<std::uint64_t, std::uint32_t> index;
  index.reserve(std::min<std::size_t>(budget, 8192));
  std::map<std::uint32_t, std::uint32_t> code;
  auto enqueue = [&](std::uint32_t pc, const Facts &facts) {
    if ((pc & 3) || at(empty.image, pc).empty())
      return;
    auto found = index.find(pc);
    if (found == index.end()) {
      const auto n = std::uint32_t(nodes.size());
      index.try_emplace(pc, n);
      nodes.push_back({pc, facts});
      work.push_back(n);
      return;
    }
    auto &previous = nodes[found->second].facts;
    auto mask = previous.known & facts.known;
    for (unsigned r = 1; r < 32; ++r)
      if ((mask & (1U << r)) && previous.values[r] != facts.values[r])
        mask &= ~(1U << r);
    if (mask != previous.known) {
      previous.known = mask;
      work.push_back(found->second);
    }
  };
  for (auto pc : roots)
    enqueue(pc, {});
  for (std::size_t next = 0; next < work.size(); ++next) {
    if (boundary_limit)
      return failure(ir::IrError{ir::IrErrorKind::resource_limit, 0,
                                 "EE discovery boundary limit exceeded"});
    const auto node =
        nodes[work[next]]; // Insertions can relocate node storage.
    if (!budget) {
      boundary(node.pc, "EE discovery budget exhausted");
      break;
    }
    --budget;
    auto decoded = ps2::decode_ee_bytes(at(empty.image, node.pc), node.pc);
    if (!decoded) {
      boundary(node.pc, decoded.error().message);
      continue;
    }
    auto facts = node.facts;
    const auto op = decoded->opcode;
    if (op == O::ERET) {
      boundary(node.pc, "ERET architectural exception return is not executable "
                        "in the current profile");
      continue;
    }
    if (!ps2::ee_has_delay_slot(op)) {
      code.try_emplace(node.pc, decoded->word);
      const bool terminal =
          op == O::BREAK || (op == O::SYSCALL && facts.get(3) &&
                             (*facts.get(3) == 4 || *facts.get(3) == 0x23 ||
                              *facts.get(3) == 0x24));
      if (!terminal) {
        propagate(*decoded, facts);
        enqueue(node.pc + 4U, facts);
      }
      continue;
    }
    auto slot =
        ps2::decode_ee_bytes(at(empty.image, node.pc + 4U), node.pc + 4U);
    if (!slot || ps2::ee_has_delay_slot(slot->opcode) ||
        slot->opcode == O::ERET) {
      boundary(node.pc,
               "Control transfer has no supported non-control delay slot");
      continue;
    }
    const bool indirect = op == O::JR || op == O::JALR;
    const bool link =
        op == O::JAL || op == O::JALR || ps2::ee_is_link_branch(op);
    const auto taken = condition(*decoded, facts); // Capture before link/slot.
    std::optional<std::uint64_t> target =
        indirect ? facts.get(decoded->operands[op == O::JR ? 0 : 1].index)
                 : std::optional(
                       decoded->operands[decoded->operand_count - 1].value);
    if (empty.image.relocatable && (indirect || op == O::J || op == O::JAL))
      target.reset();
    if (link)
      facts.set(op == O::JALR ? decoded->operands[0].index : 31,
                empty.image.relocatable ? std::optional<std::uint64_t>{}
                                        : std::optional(sx32(node.pc + 8U)));
    const auto before_slot = facts;
    propagate(*slot, facts);
    code.try_emplace(node.pc, decoded->word);
    code.try_emplace(slot->pc, slot->word);
    if ((!taken || *taken) && target) {
      const auto pc = std::uint32_t(*target);
      if ((*target == pc || *target == sx32(pc)) && !(pc & 3)) {
        if (at(empty.image, pc).empty())
          boundary(
              node.pc,
              "Known target belongs to another image or uninitialized bytes");
        else
          enqueue(pc, facts);
      } else
        boundary(node.pc,
                 "Indirect target is not an aligned canonical guest address");
    } else if ((!taken || *taken) && !target)
      boundary(node.pc,
               "Indirect target is unknown; runtime selection is required");
    if (op != O::J && op != O::JR && (link || !taken || !*taken)) {
      // A callee may change every tracked fact; the continuation remains a
      // code root without pretending the call's argument facts survived it.
      enqueue(node.pc + 8U, link && (!taken || *taken)      ? Facts{}
                            : ps2::ee_annuls_delay_slot(op) ? before_slot
                                                            : facts);
    }
  }
  if (boundary_limit)
    return failure(ir::IrError{ir::IrErrorKind::resource_limit, 0,
                               "EE discovery boundary limit exceeded"});
  if (!code.contains(roots.front())) {
    // A runtime snapshot can end before a control atom's slot or start at an
    // unsupported instruction. Retain the evidence without publishing native
    // entries; it must not invalidate an otherwise compilable startup image.
    if (empty.image.runtime_capture)
      return EeImage{std::move(name), std::move(empty)};
    return failure(
        ir::IrError{ir::IrErrorKind::unsupported, roots.front(),
                    "The selected EE entry has no compilable instruction"});
  }
  std::vector<ir::CodeRange> ranges;
  for (auto [pc, word] : code) {
    (void)word;
    const auto same_region = [&](const ir::CodeRange &range) {
      for (const auto &r : empty.image.regions)
        if (range.guest_start >= r.guest_start &&
            std::uint64_t(pc) + 4 <=
                std::uint64_t(r.guest_start) + r.byte_count)
          return true;
      return false;
    };
    if (!ranges.empty() &&
        std::uint64_t(ranges.back().guest_start) + ranges.back().byte_count ==
            pc &&
        same_region(ranges.back()))
      ranges.back().byte_count += 4;
    else
      ranges.push_back({pc, 4});
  }
  auto lifted =
      ir::lift_image(std::move(empty.image), roots.front(), ranges, binding);
  if (!lifted)
    return failure(lifted.error());
  return EeImage{std::move(name), std::move(*lifted)};
}
} // namespace reemotion::aot
