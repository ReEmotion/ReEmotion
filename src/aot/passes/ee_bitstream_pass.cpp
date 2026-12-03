#include "bitstream_pattern.hpp"
#include "pipeline.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include <llvm/IR/Constants.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <map>
#include <optional>

namespace reemotion::aot::detail {
namespace {
std::optional<std::uint64_t> value(const llvm::MDNode *n, unsigned i) {
  if (!n || i >= n->getNumOperands())
    return {};
  auto *v = llvm::mdconst::dyn_extract<llvm::ConstantInt>(n->getOperand(i));
  if (!v || v->getBitWidth() > 64)
    return {};
  return v->getZExtValue();
}
class EeBitstreamPass : public llvm::PassInfoMixin<EeBitstreamPass> {
public:
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    if (m.getNamedMetadata("reemotion.bitstream.refills"))
      return llvm::PreservedAnalyses::all();
    auto *out = m.getOrInsertNamedMetadata("reemotion.bitstream.refills");
    auto *facts = m.getNamedMetadata("reemotion.thread.facts");
    auto *words = m.getNamedMetadata("reemotion.instructions");
    if (!facts || !words)
      return llvm::PreservedAnalyses::none();
    std::map<std::uint32_t, const llvm::MDNode *> decoded, instructions;
    for (auto *n : facts->operands())
      if (auto pc = value(n, 0); pc && *pc <= UINT32_MAX)
        decoded.emplace(*pc, n);
    for (auto *n : words->operands())
      if (auto pc = value(n, 0); pc && *pc <= UINT32_MAX)
        instructions.emplace(*pc, n);
    for (const auto &[head, first] : instructions) {
      if (head > UINT32_MAX - bitstream_refill_words.size() * 4 ||
          value(first, 2) != bitstream_refill_words[0])
        continue;
      std::array<std::uint64_t, 38> costs{};
      bool valid = true;
      for (unsigned k = 0; k < bitstream_refill_words.size(); ++k) {
        const auto pc = head + k * 4;
        auto w = instructions.find(pc), f = decoded.find(pc);
        if (w == instructions.end() || f == decoded.end() ||
            value(w->second, 2) != bitstream_refill_words[k]) {
          valid = false;
          break;
        }
        auto instruction = ps2::decode_ee_word(bitstream_refill_words[k], pc);
        const auto *n = f->second;
        if (!instruction ||
            value(w->second, 1) != unsigned(instruction->opcode) ||
            n->getNumOperands() != 7 ||
            value(n, 1) != unsigned(instruction->opcode) ||
            value(n, 6) != instruction->operand_count) {
          valid = false;
          break;
        }
        for (unsigned j = 0; j < instruction->operand_count; ++j) {
          auto *o = llvm::dyn_cast<llvm::MDNode>(n->getOperand(j + 2));
          const auto &expected = instruction->operands[j];
          valid &= value(o, 0) == expected.index &&
                   value(o, 1) == expected.value &&
                   value(o, 2) == unsigned(expected.kind) &&
                   value(o, 3) == unsigned(expected.bank);
        }
        const auto key = value(w->second, 3);
        if (!valid || !key || *key > 6) {
          valid = false;
          break;
        }
        costs[k] = ps2::ee_cost_fp8(instruction->opcode, *key);
      }
      if (!valid)
        continue;
      // Original branch/slot and fallthrough block boundaries. Cost keys are
      // retained, not replaced with a timing estimate for the native helper.
      constexpr unsigned boundaries[]{0, 9, 12, 25, 27, 31, 33, 36, 38};
      llvm::SmallVector<llvm::Metadata *, 9> record;
      auto integer = [&](std::uint64_t x) {
        return llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(llvm::Type::getInt64Ty(m.getContext()), x));
      };
      record.push_back(integer(head));
      for (unsigned b = 0; b < 8; ++b) {
        std::uint64_t cost = 0;
        for (unsigned k = boundaries[b]; k < boundaries[b + 1]; ++k)
          cost += costs[k];
        record.push_back(integer(cost));
      }
      out->addOperand(llvm::MDNode::get(m.getContext(), record));
    }
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
void run_ee_bitstream_pass(llvm::Module &m) {
  llvm::ModuleAnalysisManager analyses;
  llvm::PassBuilder builder;
  builder.registerModuleAnalyses(analyses);
  llvm::ModulePassManager pipeline;
  pipeline.addPass(EeBitstreamPass{});
  pipeline.run(m, analyses);
}
} // namespace reemotion::aot::detail
