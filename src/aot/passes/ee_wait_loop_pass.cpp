#include "pipeline.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include <array>
#include <llvm/IR/Constants.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <map>
#include <optional>

namespace reemotion::aot::detail {
namespace {
using O = ps2::EeOpcode;
std::uint64_t number(const llvm::MDNode *n, unsigned i) {
  return llvm::mdconst::extract<llvm::ConstantInt>(n->getOperand(i))
      ->getZExtValue();
}
struct Instruction {
  O op{};
  std::uint32_t word{}, cost{};
  std::array<unsigned, 4> reg{};
  std::array<std::uint64_t, 4> value{};
};
// This Pass consumes owned decoded facts before native CFG construction. Its
// output authorizes only specific backedges; the lowerer inserts guarded waits
// there. No host instruction matching, game identities or PC lists are used.
class EeWaitLoopPass : public llvm::PassInfoMixin<EeWaitLoopPass> {
public:
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    if (m.getNamedMetadata("reemotion.wait.loops"))
      return llvm::PreservedAnalyses::all();
    auto *out = m.getOrInsertNamedMetadata("reemotion.wait.loops");
    auto *facts = m.getNamedMetadata("reemotion.thread.facts");
    auto *words = m.getNamedMetadata("reemotion.instructions");
    if (!facts || !words)
      return llvm::PreservedAnalyses::none();
    std::map<std::uint32_t, Instruction> code;
    for (auto *n : facts->operands()) {
      auto &i = code[number(n, 0)];
      i.op = static_cast<O>(number(n, 1));
      for (unsigned k = 0; k < i.reg.size(); ++k) {
        auto *operand = llvm::cast<llvm::MDNode>(n->getOperand(k + 2));
        i.reg[k] = number(operand, 0);
        i.value[k] = number(operand, 1);
      }
    }
    for (auto *n : words->operands()) {
      auto &i = code[number(n, 0)];
      i.word = number(n, 2);
      i.cost = ps2::ee_cost_fp8(i.op, number(n, 3));
    }
    auto get = [&](std::uint32_t pc) -> const Instruction * {
      auto it = code.find(pc);
      return it == code.end() ? nullptr : &it->second;
    };
    auto record = [&](std::initializer_list<std::uint64_t> values) {
      llvm::SmallVector<llvm::Metadata *, 12> fields;
      for (auto v : values)
        fields.push_back(llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(llvm::Type::getInt64Ty(m.getContext()), v)));
      out->addOperand(llvm::MDNode::get(m.getContext(), fields));
    };
    for (const auto &[edge, branch] : code) {
      if ((branch.op != O::BEQ && branch.op != O::BLTZ) ||
          edge > UINT32_MAX - 8)
        continue;
      const auto head =
          std::uint32_t(branch.value[branch.op == O::BLTZ ? 1 : 2]);
      if (head >= edge)
        continue;
      const auto *slot = get(edge + 4), *load = get(head),
                 *mask = get(head + 4);
      if (!slot || !load || !mask)
        continue;
      // Existing unbounded wait-for-INTC: one checked B32 read, one mask,
      // empty work and slot. Its dynamic address is checked by the C helper.
      const auto r = load->reg[0];
      if (branch.op == O::BEQ && edge - head <= 120 && load->op == O::LW && r &&
          load->reg[1] != r && mask->op == O::ANDI && mask->reg[0] == r &&
          mask->reg[1] == r && mask->value[2] && !slot->word &&
          ((branch.reg[0] == r && !branch.reg[1]) ||
           (branch.reg[1] == r && !branch.reg[0]))) {
        bool empty = true;
        for (auto pc = head + 8; pc < edge; pc += 4)
          empty &= get(pc) && !get(pc)->word;
        if (empty)
          record({1, edge, head, load->reg[1], load->value[2]});
      }
      // GS CSR's VBlank flag is a passive B64 observation. Admit only
      // a completed read/one-bit mask/empty-slot wait-for-set iteration; the
      // helper still checks the actual address and CPU interrupt eligibility.
      if (branch.op == O::BEQ && edge - head <= 120 && load->op == O::LD && r &&
          load->reg[1] != r && mask->op == O::ANDI && mask->reg[0] == r &&
          mask->reg[1] == r && mask->value[2] == 8 && !slot->word &&
          ((branch.reg[0] == r && !branch.reg[1]) ||
           (branch.reg[1] == r && !branch.reg[0]))) {
        bool empty = true;
        for (auto pc = head + 8; pc < edge; pc += 4)
          empty &= get(pc) && !get(pc)->word;
        if (empty)
          record({4, edge, head, load->reg[1], load->value[2], mask->value[2]});
      }
      // Bounded wait: SLTI tmp,copy,limit; BNE tmp,zero,body;
      // ADDIU count,count,1 (slot). The false edge is left completely literal,
      // including callbacks. The body may only build constants, read BUSY and
      // mask it, then BEQ back to head with DADDU copy,count,zero in its slot.
      const auto *test = load, *forward = mask, *inc = get(head + 8);
      if (test->op != O::SLTI || forward->op != O::BNE || !inc ||
          inc->op != O::ADDIU || !inc->reg[0] || inc->reg[0] != inc->reg[1] ||
          inc->value[2] != 1 || test->value[2] == 0 || test->value[2] > 32767 ||
          !test->reg[0] || test->reg[0] == inc->reg[0] ||
          test->reg[1] == inc->reg[0] || test->reg[0] != test->reg[1] ||
          !((forward->reg[0] == test->reg[0] && !forward->reg[1]) ||
            (forward->reg[1] == test->reg[0] && !forward->reg[0])) ||
          slot->op != O::DADDU || slot->reg[0] != test->reg[1] ||
          slot->reg[0] == inc->reg[0] || !slot->reg[0] ||
          !((slot->reg[1] == inc->reg[0] && !slot->reg[2]) ||
            (slot->reg[2] == inc->reg[0] && !slot->reg[1])))
        continue;
      const auto body = std::uint32_t(forward->value[2]);
      if (body < head + 12 || body >= edge || edge - head > 240)
        continue;
      bool complete = true;
      for (auto pc = head; pc <= edge + 4; pc += 4)
        complete &= get(pc) != nullptr;
      if (!complete)
        continue;
      // B64 IPU_CMD exposes BUSY in bit63. Only one literal read and its
      // sign backedge are admitted; other MMIO addresses remain guarded out.
      // The observed GPR retains its pre-event value until the next actual
      // read. No FIFO/TOP data read, RAM polling or other side effect is
      // skipped.
      if (branch.op == O::BLTZ) {
        const auto *read = get(body);
        if (edge == body + 4 && read->op == O::LD && read->reg[0] &&
            read->reg[0] != inc->reg[0] && branch.reg[0] == read->reg[0] &&
            read->reg[1] && read->reg[1] != read->reg[0] &&
            read->reg[1] != inc->reg[0] && read->reg[1] != slot->reg[0])
          record({3, edge, head, read->reg[1], read->value[2], inc->reg[0],
                  slot->reg[0], test->value[2],
                  test->cost + forward->cost + inc->cost + read->cost +
                      branch.cost + slot->cost,
                  body});
        continue;
      }
      // A short body can use invariant incoming address/mask/expected GPRs.
      // Prove they are untouched by both blocks; validate their actual values
      // once at the wait boundary instead of assuming preheader constants.
      const auto *read = get(body), *and_mask = get(body + 4);
      if (edge == body + 8 && read->op == O::LW &&
          read->reg[0] == slot->reg[0] && and_mask->op == O::AND &&
          and_mask->reg[0] == read->reg[0]) {
        const unsigned d = read->reg[0];
        unsigned mask_reg = 0, expected_reg = 0;
        if (and_mask->reg[1] == d)
          mask_reg = and_mask->reg[2];
        else if (and_mask->reg[2] == d)
          mask_reg = and_mask->reg[1];
        if (branch.reg[0] == d)
          expected_reg = branch.reg[1];
        else if (branch.reg[1] == d)
          expected_reg = branch.reg[0];
        auto invariant = [&](unsigned r) {
          return r && r != d && r != inc->reg[0];
        };
        if (invariant(read->reg[1]) && invariant(mask_reg) &&
            invariant(expected_reg)) {
          const auto cost = test->cost + forward->cost + inc->cost +
                            read->cost + and_mask->cost + branch.cost +
                            slot->cost;
          record({2, edge, head, read->reg[1], read->value[2], inc->reg[0], d,
                  test->value[2], cost, body, mask_reg, expected_reg});
          continue;
        }
      }
      struct Value {
        std::optional<std::uint64_t> constant;
        bool observed = false;
        std::uint64_t mask = UINT64_MAX;
      };
      std::array<Value, 32> regs{};
      regs[0].constant = 0;
      unsigned reads = 0, address_reg = 0, mask_register = 0;
      std::uint64_t address = 0, offset = 0;
      std::uint64_t cost = test->cost + forward->cost + inc->cost;
      bool valid = true;
      for (auto pc = body; pc < edge && valid; pc += 4) {
        const auto *i = get(pc);
        if (!i) {
          valid = false;
          break;
        }
        cost += i->cost;
        if (!i->word)
          continue;
        const auto d = i->reg[0], a = i->reg[1];
        if (!d || d == inc->reg[0]) {
          valid = false;
          break;
        }
        auto narrow = [](std::uint64_t v) {
          return std::uint64_t(std::int64_t(std::int32_t(v)));
        };
        switch (i->op) {
        case O::LUI:
          regs[d] = {narrow(i->value[1] << 16), false};
          break;
        case O::ORI:
          if (!regs[a].constant) {
            valid = false;
            break;
          }
          regs[d] = {*regs[a].constant | i->value[2], false};
          break;
        case O::LW:
          if (++reads != 1 || !regs[a].constant || a == d) {
            valid = false;
            break;
          }
          address = *regs[a].constant + i->value[2];
          address_reg = a;
          offset = i->value[2];
          regs[d] = {{}, true};
          break;
        case O::AND: {
          auto x = regs[a], y = regs[i->reg[2]];
          if (!x.observed)
            std::swap(x, y);
          if (!x.observed || !y.constant) {
            valid = false;
            break;
          }
          mask_register = regs[a].constant ? a : i->reg[2];
          regs[d] = {{}, true, x.mask & *y.constant};
          break;
        }
        default:
          valid = false;
          break;
        }
      }
      auto x = regs[branch.reg[0]], y = regs[branch.reg[1]];
      if (!x.observed)
        std::swap(x, y);
      // BUSY must remain set and ECD clear. Other bits may be ignored/tested,
      // but the hardware read and actual taken edge always execute first.
      if (!valid || reads != 1 || address != 0x10002010 ||
          !regs[address_reg].constant ||
          *regs[address_reg].constant + offset != address ||
          address_reg == slot->reg[0] || !x.observed || !y.constant ||
          (x.mask & 0x80004000) != 0x80004000 ||
          (*y.constant & 0x80004000) != 0x80000000 || (*y.constant & ~x.mask))
        continue;
      // Every nonconstant observed temporary must be overwritten by the slot,
      // or have the exact value established by the taken equality edge.
      for (unsigned k = 1; k < regs.size(); ++k)
        if (regs[k].observed && k != slot->reg[0] && regs[k].mask != x.mask)
          valid = false;
      if (valid)
        record({2, edge, head, address_reg, offset, inc->reg[0], slot->reg[0],
                test->value[2], cost + branch.cost + slot->cost, body,
                mask_register,
                regs[branch.reg[0]].constant ? branch.reg[0] : branch.reg[1]});
    }
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
void run_ee_wait_loop_pass(llvm::Module &m) {
  llvm::ModuleAnalysisManager analyses;
  llvm::PassBuilder builder;
  builder.registerModuleAnalyses(analyses);
  llvm::ModulePassManager pipeline;
  pipeline.addPass(EeWaitLoopPass{});
  pipeline.run(m, analyses);
}
} // namespace reemotion::aot::detail
