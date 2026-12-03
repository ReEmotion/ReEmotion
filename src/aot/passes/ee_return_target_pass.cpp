#include "pipeline.hpp"
#include "reemotion/ps2/ee_decode.hpp"
#include "reemotion/support/logger.hpp"
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Constants.h>
#include <map>
#include <set>
#include <vector>

namespace reemotion::aot::detail {
void run_ee_return_target_pass(llvm::Module &m) {
  if (m.getNamedMetadata("reemotion.return.targets"))
    return;
  auto *out = m.getOrInsertNamedMetadata("reemotion.return.targets");
  auto *facts = m.getNamedMetadata("reemotion.instructions");
  if (!facts)
    return;
  using O = ps2::EeOpcode;
  std::map<std::uint32_t, ps2::DecodedInstruction> code;
  std::map<std::uint32_t, std::set<std::uint32_t>> callers, hints;
  for (auto *row : facts->operands()) {
    if (row->getNumOperands() < 3)
      continue;
    auto number = [&](unsigned i) {
      return llvm::mdconst::extract<llvm::ConstantInt>(row->getOperand(i))
          ->getZExtValue();
    };
    const auto pc = std::uint32_t(number(0));
    auto decoded = ps2::decode_ee_word(number(2), pc);
    if (decoded)
      code.emplace(pc, *decoded);
  }
  for (const auto &[pc, i] : code)
    if (i.opcode == O::JAL)
      callers[std::uint32_t(i.operands[i.operand_count - 1].value)].insert(pc +
                                                                           8);
  // These are predictions only. Even an incomplete/overlapping function walk
  // cannot bypass the exact full-B64 target comparison and generic fallback.
  unsigned visits = 0;
  for (const auto &[entry, sites] : callers) {
    if (sites.size() > 64)
      continue;
    std::vector<std::uint32_t> pending{entry};
    std::set<std::uint32_t> seen;
    for (unsigned n = 0;
         n < pending.size() && seen.size() < 512 && visits < 1000000; ++n) {
      const auto pc = pending[n];
      if (!seen.insert(pc).second)
        continue;
      ++visits;
      auto at = code.find(pc);
      if (at == code.end())
        continue;
      const auto &i = at->second;
      if (i.opcode == O::JR) {
        if (i.operands[0].index == 31)
          hints[pc].insert(sites.begin(), sites.end());
        continue;
      }
      if (i.opcode == O::JAL || i.opcode == O::JALR) {
        pending.push_back(pc + 8);
        continue;
      }
      if (ps2::ee_has_delay_slot(i.opcode)) {
        pending.push_back(std::uint32_t(i.operands[i.operand_count - 1].value));
        if (i.opcode != O::J)
          pending.push_back(pc + 8);
      } else
        pending.push_back(pc + 4);
    }
  }
  unsigned count = 0;
  for (const auto &[pc, sites] : hints) {
    if (sites.empty() || sites.size() > 64)
      continue;
    llvm::SmallVector<llvm::Metadata *, 16> row;
    auto append = [&](std::uint32_t n) {
      row.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(llvm::Type::getInt32Ty(m.getContext()), n)));
    };
    append(pc);
    for (auto site : sites)
      if (code.contains(site))
        append(site);
    if (row.size() > 1) {
      out->addOperand(llvm::MDNode::get(m.getContext(), row));
      ++count;
    }
  }
  support::log(support::LogLevel::debug, "aot",
               "Return target hints; sites={} visited={}", count, visits);
}
} // namespace reemotion::aot::detail
