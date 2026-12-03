#include "pipeline.hpp"
#include "reemotion/ps2/ee_decode.hpp"
#include <array>
#include <llvm/ADT/DenseSet.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <map>
#include <optional>
#include <set>

namespace reemotion::aot::detail {
namespace {
std::uint64_t number(const llvm::MDNode *node, unsigned index) {
  return llvm::mdconst::extract<llvm::ConstantInt>(node->getOperand(index))
      ->getZExtValue();
}
class EeIndirectTargetPass : public llvm::PassInfoMixin<EeIndirectTargetPass> {
public:
  llvm::PreservedAnalyses run(llvm::Module &module,
                              llvm::ModuleAnalysisManager &) {
    if (module.getNamedMetadata("reemotion.indirect.targets"))
      return llvm::PreservedAnalyses::all();
    auto *out = module.getOrInsertNamedMetadata("reemotion.indirect.targets");
    auto *identity = module.getNamedMetadata("reemotion.module")->getOperand(0);
    if (identity->getNumOperands() == 9 && (number(identity, 8) & 4))
      return llvm::PreservedAnalyses::none();
    llvm::DenseSet<std::uint64_t> code;
    code.reserve(
        module.getNamedMetadata("reemotion.instructions")->getNumOperands());
    std::set<std::uint32_t> targets;
    std::map<std::uint32_t, llvm::MDNode *> facts;
    for (auto *record :
         module.getNamedMetadata("reemotion.thread.facts")->operands())
      facts.emplace(number(record, 0), record);
    for (auto *record :
         module.getNamedMetadata("reemotion.instructions")->operands())
      code.insert(number(record, 0));
    const auto id =
        number(module.getNamedMetadata("reemotion.module")->getOperand(0), 0);
    auto *image =
        module.getGlobalVariable("reemotion_image_m" + std::to_string(id));
    auto *data =
        llvm::dyn_cast<llvm::ConstantDataArray>(image->getInitializer());
    const auto bytes = data ? data->getRawDataValues() : llvm::StringRef{};
    for (auto *region :
         module.getNamedMetadata("reemotion.regions")->operands()) {
      const auto start = number(region, 0), length = number(region, 2),
                 offset = number(region, 4);
      // EE ELF load permissions can combine text and data in one RWE segment.
      // Inspect initialized non-instruction words, not segment execute flags.
      for (std::uint64_t at = (4 - (start & 3)) & 3; at + 4 <= length;
           at += 4) {
        if (code.contains(start + at) || offset + at + 4 > bytes.size())
          continue;
        std::uint32_t pc = 0;
        for (unsigned i = 0; i < 4; ++i)
          pc |=
              std::uint32_t(static_cast<unsigned char>(bytes[offset + at + i]))
              << (8 * i);
        if (!(pc & 3) && code.contains(pc))
          targets.insert(pc);
      }
    }
    // Callback addresses can be passed to another function or stored for a
    // later JALR. Collect materialized code addresses, not just JR operands.
    // These are candidates, never replacements for dynamic target checks.
    using O = ps2::EeOpcode;
    std::array<std::optional<std::uint64_t>, 32> registers{};
    // A LUI base reused after a direct call is only an address-building hint:
    // the callee may clobber it. Keep it separate from block-local constants.
    // False candidates are harmless because dispatch still checks the actual
    // full-B64 target; these facts must never prove a root or fold a GPR load.
    std::array<std::optional<std::uint64_t>, 32> address_bases{};
    llvm::DenseSet<std::uint64_t> boundaries, hint_boundaries;
    boundaries.reserve(targets.size() + facts.size());
    hint_boundaries.reserve(targets.size() + facts.size());
    boundaries.insert(targets.begin(), targets.end());
    hint_boundaries.insert(targets.begin(), targets.end());
    for (const auto &[pc, fact] : facts) {
      const auto op = static_cast<O>(number(fact, 1));
      if (!ps2::ee_has_delay_slot(op))
        continue;
      boundaries.insert(pc + 8);
      if (op != O::JAL)
        hint_boundaries.insert(pc + 8);
      if (op != O::JR && op != O::JALR) {
        const auto count = number(fact, 6);
        auto *operand = llvm::cast<llvm::MDNode>(fact->getOperand(1 + count));
        boundaries.insert(number(operand, 1));
        hint_boundaries.insert(number(operand, 1));
      }
    }
    std::uint64_t previous = UINT64_MAX;
    auto candidate = [&](std::optional<std::uint64_t> value) {
      if (!value)
        return;
      const auto destination = std::uint32_t(*value);
      const auto full = std::uint64_t(std::int64_t(std::int32_t(destination)));
      if (*value == full && code.contains(destination))
        targets.insert(destination);
    };
    for (const auto &[pc, fact] : facts) {
      if (previous + 4 != pc || boundaries.contains(pc))
        registers = {};
      if (previous + 4 != pc || hint_boundaries.contains(pc))
        address_bases = {};
      registers[0] = 0;
      previous = pc;
      const auto op = static_cast<O>(number(fact, 1));
      auto operand = [&](unsigned i) {
        return llvm::cast<llvm::MDNode>(fact->getOperand(2 + i));
      };
      auto reg = [&](unsigned i) { return unsigned(number(operand(i), 0)); };
      auto value = [&](unsigned i) { return number(operand(i), 1); };
      if (op == O::JR || op == O::JALR)
        candidate(registers[reg(op == O::JR ? 0 : 1)]);
      if (ps2::ee_has_delay_slot(op) || op == O::SYSCALL) {
        registers = {};
        if (op == O::JAL || ps2::ee_is_link_branch(op))
          address_bases[31].reset();
        else if (op == O::SYSCALL)
          address_bases = {};
        // A branch/return slot can finish materializing a callback address.
        // hint_boundaries clears these hints only after that slot.
        continue;
      }
      const auto d = reg(0), a = reg(1);
      auto narrow = [](std::uint64_t x) {
        return std::uint64_t(std::int64_t(std::int32_t(x)));
      };
      switch (op) {
      case O::LUI:
        registers[d] = narrow(value(1) << 16);
        address_bases[d] = registers[d];
        break;
      case O::ADDIU:
        if (address_bases[a])
          candidate(narrow(*address_bases[a] + value(2)));
        address_bases[d].reset();
        registers[d] = registers[a]
                           ? std::optional(narrow(*registers[a] + value(2)))
                           : std::nullopt;
        break;
      case O::ORI:
        if (address_bases[a])
          candidate(*address_bases[a] | value(2));
        address_bases[d].reset();
        registers[d] = registers[a] ? std::optional(*registers[a] | value(2))
                                    : std::nullopt;
        break;
      case O::OR:
        address_bases[d].reset();
        registers[d] = registers[a] && registers[reg(2)]
                           ? std::optional(*registers[a] | *registers[reg(2)])
                           : std::nullopt;
        break;
      case O::ADDU:
      case O::SUBU:
      case O::DADDU:
      case O::DSUBU:
      case O::DADDIU:
      case O::AND:
      case O::ANDI:
      case O::XOR:
      case O::XORI:
      case O::SLT:
      case O::SLTU:
      case O::SLTI:
      case O::SLTIU:
      case O::SLL:
      case O::SRL:
      case O::SRA:
      case O::DSLL:
      case O::DSRL:
      case O::DSRA:
      case O::DSLL32:
      case O::DSRL32:
      case O::DSRA32:
      case O::LW:
      case O::LD:
      case O::MFC0:
        // These operations can replace only their explicit destination GPR.
        // In particular SLL r0,r0,0 and ordinary DADDU argument copies must
        // not erase a callback address being assembled in another register.
        registers[d].reset();
        address_bases[d].reset();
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
        // Stores do not write GPRs; MMIO providers cannot edit the CPU either.
        break;
      default:
        // Lose unmodeled facts rather than allowing stale targets across
        // arbitrary instructions. Table candidates remain independently valid.
        registers = {};
        address_bases = {};
        break;
      }
      registers[0] = 0;
      address_bases[0].reset();
      if (d)
        candidate(registers[d]);
    }
    // These are candidates, not immutable-table or reachability proofs. Guest
    // loads still read current memory, and full-B64 fetch guards select the
    // actual target. No new fresh-invocation entry is exported.
    for (auto pc : targets)
      out->addOperand(llvm::MDNode::get(
          module.getContext(),
          llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
              llvm::Type::getInt32Ty(module.getContext()), pc))));
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
void run_ee_indirect_target_pass(llvm::Module &module) {
  llvm::ModuleAnalysisManager analyses;
  llvm::PassBuilder builder;
  builder.registerModuleAnalyses(analyses);
  llvm::ModulePassManager pipeline;
  pipeline.addPass(EeIndirectTargetPass{});
  pipeline.run(module, analyses);
}
} // namespace reemotion::aot::detail
