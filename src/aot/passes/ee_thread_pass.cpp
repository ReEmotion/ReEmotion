#include "../stub/ee_integer.h"
#include "pipeline.hpp"
#include "reemotion/ps2/ee_decode.hpp"
#include <algorithm>
#include <array>
#include <deque>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <map>
#include <optional>
#include <set>

namespace reemotion::aot::detail {
namespace {
using O = ps2::EeOpcode;
using V = std::optional<std::uint64_t>;
std::uint64_t number(const llvm::MDNode *n, unsigned i) {
  auto *v =
      n && i < n->getNumOperands()
          ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(n->getOperand(i))
          : nullptr;
  return v ? v->getZExtValue() : 0;
}
std::uint64_t word(std::uint64_t v) {
  return std::uint64_t(std::int64_t(std::int32_t(v)));
}
struct Fact {
  O op;
  unsigned pc;
  unsigned count{};
  std::array<unsigned, 4> reg{}, bank{}, kind{};
  std::array<std::uint64_t, 4> value{};
};
struct State {
  unsigned pc{};
  std::array<V, 32> r{};
  llvm::DenseMap<std::uint64_t, V> bytes{};
  std::vector<unsigned> returns;
  bool unknown_memory{}, started_threads{};
  unsigned stack_begin{}, stack_end{};
};
class EeThreadPass : public llvm::PassInfoMixin<EeThreadPass> {
  std::optional<LoweringError> &error;

public:
  explicit EeThreadPass(std::optional<LoweringError> &e) : error(e) {}
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    auto *facts = m.getNamedMetadata("reemotion.thread.facts");
    if (!facts || m.getNamedMetadata("reemotion.thread.entries"))
      return llvm::PreservedAnalyses::all();
    auto fail = [&](unsigned pc, const char *message) {
      error = LoweringError{LoweringErrorKind::unsupported, pc, message};
    };
    std::map<unsigned, Fact> code;
    bool potential = false;
    auto *identity = m.getNamedMetadata("reemotion.module");
    auto *identity_header = identity && identity->getNumOperands() == 1
                                ? identity->getOperand(0)
                                : nullptr;
    const bool captured = identity_header &&
                          identity_header->getNumOperands() == 9 &&
                          (number(identity_header, 8) & 1);
    if (identity_header && identity_header->getNumOperands() == 9 &&
        (number(identity_header, 8) & 4)) {
      // Absolute constants and link-register facts cannot establish relative
      // callback roots. Runtime still validates every generic HLE registration.
      m.getOrInsertNamedMetadata("reemotion.thread.entries");
      return llvm::PreservedAnalyses::none();
    }
    for (auto *n : facts->operands()) {
      Fact f{static_cast<O>(number(n, 1)), static_cast<unsigned>(number(n, 0))};
      if (n->getNumOperands() != 7) {
        fail(f.pc, "Malformed EE thread instruction metadata");
        return llvm::PreservedAnalyses::all();
      }
      f.count = number(n, 6);
      if (f.count > 4) {
        fail(f.pc, "Malformed EE thread operand count");
        return llvm::PreservedAnalyses::all();
      }
      for (unsigned j = 0; j < 4; ++j) {
        auto *operand = llvm::dyn_cast<llvm::MDNode>(n->getOperand(2 + j));
        if (!operand || operand->getNumOperands() != 4) {
          fail(f.pc, "Malformed EE thread operand metadata");
          return llvm::PreservedAnalyses::all();
        }
        f.reg[j] = number(operand, 0);
        f.value[j] = number(operand, 1);
        f.kind[j] = number(operand, 2);
        f.bank[j] = number(operand, 3);
        if (f.reg[j] > 31) {
          fail(f.pc, "Invalid EE thread register metadata");
          return llvm::PreservedAnalyses::all();
        }
      }
      if (f.op == O::SYSCALL)
        potential = true;
      code.emplace(f.pc, f);
    }
    auto *out = m.getOrInsertNamedMetadata("reemotion.thread.entries");
    if (!potential) {
      m.eraseNamedMetadata(facts);
      return llvm::PreservedAnalyses::none();
    }
    auto *header = m.getNamedMetadata("reemotion.module")->getOperand(0);
    auto *regions = m.getNamedMetadata("reemotion.regions");
    auto *global = m.getGlobalVariable("reemotion_image_m" +
                                       std::to_string(number(header, 0)));
    auto *data =
        llvm::dyn_cast<llvm::ConstantDataArray>(global->getInitializer());
    llvm::StringRef raw = data ? data->getRawDataValues() : llvm::StringRef{};
    auto initial_byte = [&](unsigned address) -> V {
      for (auto *n : regions->operands()) {
        const auto start = number(n, 0), size = number(n, 1),
                   length = number(n, 2);
        if (address >= start && address - start < size) {
          if (address - start >= length)
            return 0;
          const auto at = number(n, 4) + address - start;
          return at < raw.size() ? V(static_cast<unsigned char>(raw[at])) : V{};
        }
      }
      return {};
    };
    auto load = [&](State &s, std::uint64_t address, unsigned width) -> V {
      if (address > UINT32_MAX || (address & (width - 1)))
        return {};
      std::uint64_t bits = 0;
      for (unsigned i = 0; i < width; ++i) {
        auto it = s.bytes.find(address + i);
        V byte = it != s.bytes.end()
                     ? it->second
                     : (s.unknown_memory ? V{} : initial_byte(address + i));
        if (!byte)
          return {};
        bits |= (*byte & 255) << (8 * i);
      }
      return bits;
    };
    auto invalidate = [](State &s) {
      s.unknown_memory = true;
      // An unknown writer can alias the saved frame or a descriptor. Keeping
      // stack bytes here would turn stale pointers into false native roots.
      s.bytes.clear();
    };
    // The serial TX register has no RAM effect. Prove its packaged translation
    // only for a single-stage map; other device writes can start RAM-writing
    // DMA.
    auto serial_store = [&](std::uint32_t address, unsigned width) {
      auto *mapping = m.getNamedMetadata("reemotion.mapping");
      if (!mapping || mapping->getNumOperands() != 1)
        return false;
      auto *stages =
          llvm::dyn_cast<llvm::MDNode>(mapping->getOperand(0)->getOperand(1));
      if (!stages || stages->getNumOperands() != 1)
        return false;
      auto *ranges = llvm::dyn_cast<llvm::MDNode>(stages->getOperand(0));
      if (!ranges)
        return false;
      for (auto &operand : ranges->operands()) {
        auto *range = llvm::dyn_cast<llvm::MDNode>(operand);
        if (!range || range->getNumOperands() != 7)
          continue;
        const auto start = number(range, 0), length = number(range, 1);
        if (number(range, 3) == 3 && (number(range, 4) & 2) &&
            address >= start &&
            std::uint64_t(address) + width <= start + length &&
            number(range, 2) + address - start == 0x1000f180 && width == 1)
          return true;
      }
      return false;
    };
    auto forget_output = [&](State &s, V pointer, unsigned width) {
      const auto address = pointer ? std::uint32_t(*pointer) : 0;
      auto *mapping = m.getNamedMetadata("reemotion.mapping");
      auto *stages = mapping && mapping->getNumOperands() == 1
                         ? llvm::dyn_cast<llvm::MDNode>(
                               mapping->getOperand(0)->getOperand(1))
                         : nullptr;
      auto *ranges = stages && stages->getNumOperands() == 1
                         ? llvm::dyn_cast<llvm::MDNode>(stages->getOperand(0))
                         : nullptr;
      if (!pointer || address > UINT32_MAX - (width - 1) || !ranges) {
        invalidate(s);
        return;
      }
      // Facts use guest addresses. A kernel output can overwrite a descriptor
      // through any packaged alias, including one outside initialized regions.
      // Without a single proven map, discard memory provenance conservatively.
      for (auto &operand : ranges->operands()) {
        auto *source = llvm::dyn_cast<llvm::MDNode>(operand);
        if (!source || source->getNumOperands() != 7)
          continue;
        const auto start = number(source, 0), length = number(source, 1),
                   bank = number(source, 3);
        if (bank > 2 || !(number(source, 4) & 2) || address < start ||
            std::uint64_t(address) + width > start + length)
          continue;
        const auto backing = number(source, 2) + address - start;
        for (auto &alias_operand : ranges->operands()) {
          auto *alias = llvm::dyn_cast<llvm::MDNode>(alias_operand);
          if (!alias || alias->getNumOperands() != 7 ||
              number(alias, 3) != bank)
            continue;
          const auto offset = number(alias, 2), end = offset + number(alias, 1);
          for (unsigned i = 0; i < width; ++i)
            if (backing + i >= offset && backing + i < end) {
              const auto at =
                  std::uint32_t(number(alias, 0) + backing + i - offset);
              if (s.bytes.contains(at) ||
                  (!s.unknown_memory && initial_byte(at)))
                s.bytes[at] = {};
            }
        }
        return;
      }
      invalidate(s);
    };
    std::set<unsigned> entries, epilogs, handlers;
    std::deque<State> work;
    State root;
    root.pc = number(header, 1);
    for (auto &r : root.r)
      r = 0;
    work.push_back(root);
    // A joined fact only loses precision. This bounds loops without executing
    // guest code, devices or HLE and prevents choosing one conflicting value.
    std::map<std::pair<unsigned, std::vector<unsigned>>, State> seen;
    auto push = [&](State s) {
      if (!code.contains(s.pc))
        return;
      auto key = std::make_pair(s.pc, s.returns);
      auto it = seen.find(key);
      if (it == seen.end()) {
        seen.emplace(key, s);
        work.push_back(std::move(s));
        return;
      }
      auto merged = it->second;
      bool changed = false;
      for (unsigned i = 0; i < 32; ++i)
        if (merged.r[i] && merged.r[i] != s.r[i]) {
          merged.r[i].reset();
          changed = true;
        }
      if (s.started_threads && !merged.started_threads) {
        merged.started_threads = true;
        changed = true;
      }
      if (s.unknown_memory && !merged.unknown_memory) {
        merged.unknown_memory = true;
        changed = true;
      }
      llvm::SmallVector<std::uint64_t, 32> keys;
      keys.reserve(merged.bytes.size() + s.bytes.size());
      for (const auto &[k, v] : merged.bytes)
        keys.push_back(k);
      for (const auto &[k, v] : s.bytes)
        keys.push_back(k);
      std::sort(keys.begin(), keys.end());
      keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
      merged.bytes.reserve(keys.size());
      for (auto k : keys) {
        V a = merged.bytes.contains(k)
                  ? merged.bytes[k]
                  : (merged.unknown_memory ? V{} : initial_byte(k));
        V b = s.bytes.contains(k) ? s.bytes[k]
                                  : (s.unknown_memory ? V{} : initial_byte(k));
        if (a != b && (a || !merged.bytes.contains(k))) {
          merged.bytes[k] = {};
          changed = true;
        }
      }
      if (changed) {
        it->second = merged;
        work.push_back(std::move(merged));
      }
    };
    unsigned steps = 0;
    auto faults = [&](const State &s, const Fact &f) {
      if (ps2::ee_is_trap(f.op)) {
        const auto rhs = f.count == 2 ? V(f.value[1]) : s.r[f.reg[1]];
        return s.r[f.reg[0]] && rhs &&
               reemotion_trap_condition(static_cast<uint32_t>(f.op),
                                        *s.r[f.reg[0]], *rhs);
      }
      if (ps2::ee_is_checked_arithmetic(f.op)) {
        const auto lhs = s.r[f.reg[1]];
        const auto rhs =
            f.op == O::ADDI || f.op == O::DADDI ? V(f.value[2]) : s.r[f.reg[2]];
        uint64_t result = 0;
        return lhs && rhs &&
               reemotion_checked_arithmetic(static_cast<uint32_t>(f.op), *lhs,
                                            *rhs, &result) != 0;
      }
      return false;
    };
    auto effect = [&](State &s, const Fact &f) {
      const auto d = f.reg[0], a = f.reg[1], b = f.reg[2];
      auto binary = [&](auto operation, bool narrow) {
        s.r[d] = s.r[a] && s.r[b] ? V(operation(*s.r[a], *s.r[b])) : V{};
        if (narrow && s.r[d])
          s.r[d] = word(*s.r[d]);
      };
      if (ps2::ee_is_checked_arithmetic(f.op)) {
        const auto rhs =
            f.op == O::ADDI || f.op == O::DADDI ? V(f.value[2]) : s.r[b];
        uint64_t result = 0;
        if (d)
          s.r[d] =
              s.r[a] && rhs &&
                      !reemotion_checked_arithmetic(static_cast<uint32_t>(f.op),
                                                    *s.r[a], *rhs, &result)
                  ? V(result)
                  : V{};
        return;
      }
      if (ps2::ee_is_trap(f.op))
        return; // No register or memory write on continuation.
      switch (f.op) {
      case O::LUI:
        s.r[d] = word(f.value[1] << 16);
        break;
      case O::ADDIU:
        s.r[d] = s.r[a] ? V(word(*s.r[a] + f.value[2])) : V{};
        break;
      case O::ORI:
      case O::ANDI:
      case O::XORI:
        s.r[d] = s.r[a] ? V(f.op == O::ORI    ? (*s.r[a] | f.value[2])
                            : f.op == O::ANDI ? (*s.r[a] & f.value[2])
                                              : (*s.r[a] ^ f.value[2]))
                        : V{};
        break;
      case O::ADDU:
        binary([](auto x, auto y) { return x + y; }, true);
        break;
      case O::SUBU:
        binary([](auto x, auto y) { return x - y; }, true);
        break;
      case O::DADDU:
        binary([](auto x, auto y) { return x + y; }, false);
        break;
      case O::OR:
        binary([](auto x, auto y) { return x | y; }, false);
        break;
      case O::XOR:
        binary([](auto x, auto y) { return x ^ y; }, false);
        break;
      case O::AND:
        binary([](auto x, auto y) { return x & y; }, false);
        break;
      case O::SLTU:
        binary([](auto x, auto y) { return std::uint64_t(x < y); }, false);
        break;
      case O::SLL:
      case O::SRL:
      case O::DSLL32:
      case O::DSRL32:
        if (!s.r[a])
          s.r[d] = {};
        else if (f.op == O::SLL)
          s.r[d] = word(std::uint32_t(*s.r[a]) << f.value[2]);
        else if (f.op == O::SRL)
          s.r[d] = word(std::uint32_t(*s.r[a]) >> f.value[2]);
        else if (f.op == O::DSLL32)
          s.r[d] = *s.r[a] << (32 + f.value[2]);
        else
          s.r[d] = *s.r[a] >> (32 + f.value[2]);
        break;
      case O::LQ:
        s.r[d] =
            s.r[a] ? load(s, (*s.r[a] + f.value[2]) & ~UINT64_C(15), 8) : V{};
        break;
      case O::LB:
      case O::LBU:
      case O::LH:
      case O::LHU:
      case O::LW:
      case O::LWU:
      case O::LD: {
        unsigned width =
            f.op == O::LD ? 8
                          : (f.op == O::LW || f.op == O::LWU
                                 ? 4
                                 : (f.op == O::LH || f.op == O::LHU ? 2 : 1));
        s.r[d] = s.r[a] ? load(s, *s.r[a] + f.value[2], width) : V{};
        if (s.r[d] && f.op == O::LW)
          s.r[d] = word(*s.r[d]);
        if (s.r[d] && f.op == O::LH)
          s.r[d] = std::uint64_t(std::int64_t(std::int16_t(*s.r[d])));
        if (s.r[d] && f.op == O::LB)
          s.r[d] = std::uint64_t(std::int64_t(std::int8_t(*s.r[d])));
        break;
      }
      case O::SB:
      case O::SH:
      case O::SW:
      case O::SD:
      case O::SQ: {
        const unsigned width = f.op == O::SQ   ? 16
                               : f.op == O::SD ? 8
                               : f.op == O::SW ? 4
                               : f.op == O::SH ? 2
                                               : 1;
        if (!s.r[a] || *s.r[a] + f.value[2] > UINT32_MAX) {
          invalidate(s);
          break;
        }
        const unsigned address =
            (*s.r[a] + f.value[2]) & (f.op == O::SQ ? ~15U : UINT32_MAX);
        if (serial_store(address, width))
          break;
        const bool stack = address >= s.stack_begin &&
                           std::uint64_t(address) + width <= s.stack_end;
        if (!stack &&
            (!initial_byte(address) || !initial_byte(address + width - 1))) {
          invalidate(s);
          break;
        }
        for (unsigned i = 0; i < width; ++i)
          s.bytes[address + i] =
              s.r[d] && i < 8 ? V((*s.r[d] >> (8 * i)) & 255) : V{};
        break;
      }
      case O::SYSCALL:
      case O::SYNC_L:
      case O::SYNC_P:
      case O::MTC0:
      case O::EI:
      case O::DI:
        break;
      case O::SWL:
      case O::SWR:
      case O::SDL:
      case O::SDR:
      case O::SWC1:
      case O::SQC2:
        invalidate(s);
        break;
      default:
        // Unmodeled register writes cannot preserve constants by accident.
        if (d &&
            f.bank[0] == static_cast<unsigned>(ps2::RegisterBank::ee_gpr) &&
            f.kind[0] == static_cast<unsigned>(ps2::OperandKind::reg))
          s.r[d] = {};
        break;
      }
      s.r[0] = 0;
    };
    auto service = [&](State &s, const Fact &f) -> bool {
      // Discovery follows the implemented HLE profile. An unknown or
      // unavailable service is a boundary, not an assumed no-op return.
      if (f.value[0] || !s.r[3])
        return false;
      switch (*s.r[3]) {
      case 0x10:
      case 0x11:
      case 0x12:
      case 0x13:
      case 0x14:
      case 0x15:
      case 0x16:
      case 0x17:
      case 0x1a:
      case 0x1b:
      case 0x1c:
      case 0x1d:
      case 0x6b:
      case 0x76:
      case 0x77:
      case 0x78:
      case UINT64_C(0xffffffffffffff8a):
      case UINT64_C(0xffffffffffffff89):
      case UINT64_C(0xffffffffffffff88):
      case 0x79:
      case 0x7a:
      case UINT64_C(0xffffffffffffffe6):
      case UINT64_C(0xffffffffffffffe5):
      case UINT64_C(0xffffffffffffffe4):
      case UINT64_C(0xffffffffffffffe3):
      case UINT64_C(0xffffffffffffffcd):
      case UINT64_C(0xffffffffffffffd5):
      case UINT64_C(0xffffffffffffffbe):
      case UINT64_C(0xffffffffffffffbb):
      case 4:
      case 0x20:
      case 0x21:
      case 0x22:
      case 0x23:
      case 0x24:
      case 0x25:
      case 0x29:
      case UINT64_C(0xffffffffffffffd6):
      case 0x2b:
      case 0x2d:
      case UINT64_C(0xffffffffffffffd2):
      case 0x2f:
      case 0x30:
      case 0x32:
      case 0x33:
      case 0x35:
      case 0x37:
      case 0x39:
      case UINT64_C(0xffffffffffffffc8):
      case UINT64_C(0xffffffffffffffc6):
      case 0x3c:
      case 0x3d:
      case 0x3e:
      case 0x4a:
      case 0x4b:
      case 2:
      case 0x70:
      case 0x71:
      case UINT64_C(0xffffffffffffff90):
      case UINT64_C(0xffffffffffffff8f):
      case 0x64:
      case 0x7f:
      case 0x40:
      case 0x41:
      case 0x42:
      case 0x44:
      case 0x45:
      case 0x47:
      case UINT64_C(0xffffffffffffffcf):
      case UINT64_C(0xffffffffffffffb8):
      case 0xfc:
      case 0xfe:
      case UINT64_C(0xffffffffffffff03): // SDK iSetAlarm, not -SetAlarm.
      case UINT64_C(0xffffffffffffff01): // SDK iReleaseAlarm.
        break;
      default:
        return false;
      }
      const bool alarm =
          *s.r[3] == 0xfc || *s.r[3] == UINT64_C(0xffffffffffffff03);
      if (*s.r[3] == 0x10 || *s.r[3] == 0x12 || alarm) {
        const auto fn = s.r[5];
        if (!fn || *fn > UINT32_MAX || (*fn & 3) || !code.contains(*fn)) {
          if (!captured) {
            fail(f.pc, "Cannot prove interrupt handler from lowering metadata");
            return false;
          }
        } else if (handlers.insert(*fn).second) {
          State handler;
          handler.pc = *fn;
          handler.unknown_memory = true;
          handler.r[0] = 0;
          // Kernel Alarm supplies an allocated ID and scheduled target, not
          // the registration delay. Its third argument is the caller's common.
          handler.r[4] = alarm ? V{} : s.r[4];
          handler.r[5] = alarm ? V{} : s.r[7];
          if (alarm)
            handler.r[6] = s.r[6];
          handler.r[28] = s.r[28];
          if (!alarm) {
            handler.stack_begin = (32U << 20) - 4096;
            handler.stack_end = (32U << 20);
            handler.r[29] = handler.r[30] = (32U << 20) - 16;
          }
          push(std::move(handler));
        }
      }
      if (s.r[3] && *s.r[3] == 0x20) {
        V fn = s.r[4] ? load(s, *s.r[4] + 4, 4) : V{};
        if (!fn || (*fn & 3) || !code.contains(*fn)) {
          if (!captured) {
            fail(f.pc,
                 "Cannot prove CreateThread function from lowering metadata");
            return false;
          }
        } else {
          entries.insert(*fn);
          State child;
          child.pc = *fn;
          for (auto &v : child.r)
            v = 0;
          child.r[4] = {};
          child.unknown_memory = true;
          child.started_threads = true;
          const V base = load(s, *s.r[4] + 8, 4),
                  size = load(s, *s.r[4] + 12, 4),
                  gp = load(s, *s.r[4] + 16, 4);
          child.r[28] = gp;
          if (base && size) {
            child.stack_begin = *base;
            child.stack_end = *base + *size;
            child.r[29] = child.r[30] = (*base + *size - 32) & ~15ULL;
          } else
            child.r[29] = child.r[30] = {};
          child.r[31] = epilogs.empty() ? V{} : V(*epilogs.begin());
          push(std::move(child));
        }
      }
      if (s.r[3] && *s.r[3] == 0x3c) {
        if (s.r[8] && code.contains(*s.r[8]))
          epilogs.insert(*s.r[8]);
        s.r[2] = {};
        if (s.r[5] && s.r[6]) {
          // Mirror successful HLE SetupThread, including the SDK's -1 stack
          // sentinel. Never wrap the sentinel into a fictitious small stack.
          const std::uint64_t size = std::uint32_t(*s.r[6]);
          std::uint64_t base = std::uint32_t(*s.r[5]);
          constexpr std::uint64_t top = (32U << 20) - 4096;
          if (base == UINT32_MAX && size <= top)
            base = top - size;
          if (size >= 0x2c0 && !(base & 15) && !(size & 15) &&
              base + size <= UINT32_MAX) {
            s.stack_begin = base;
            s.stack_end = base + size;
            s.r[2] = (base + size - 0x2a0) & ~15ULL;
          }
        }
      } else if (s.r[3] && (*s.r[3] == 4 || *s.r[3] == 0x23 || *s.r[3] == 0x24))
        return false;
      else {
        s.r[2] = {};
        if (s.r[3] && *s.r[3] == 0x22)
          s.started_threads = true;
        if (!s.r[3] ||
            (s.started_threads &&
             (*s.r[3] == 0x22 || *s.r[3] == 0x25 || *s.r[3] == 0x29 ||
              *s.r[3] == 0x2b || *s.r[3] == 0x2d ||
              *s.r[3] == UINT64_C(0xffffffffffffffd2) || *s.r[3] == 0x32 ||
              *s.r[3] == 0x33 || *s.r[3] == 0x39 ||
              *s.r[3] == UINT64_C(0xffffffffffffffc6) || *s.r[3] == 0x41 ||
              *s.r[3] == 0x42 || *s.r[3] == 0x44)))
          invalidate(s);
      }
      // SetupThread supplies host-selected argc, pointers and strings. Neither
      // packaged zero-fill nor facts through an alias survive that output.
      if (*s.r[3] == 0x3c)
        forget_output(s, s.r[7], 324);
      const auto selector = std::uint32_t(*s.r[3]);
      // Installed Alarm code mutates its guest-owned list and stack. Following
      // its successful return must not preserve stale memory facts.
      if (alarm || selector == 0xfe || selector == std::uint32_t(-0xff))
        invalidate(s);
      // A completed send can synchronize incoming peer DMA. Following it is
      // valid, but memory-backed descriptor facts cannot survive the receive.
      if (selector == 0x77 || selector == std::uint32_t(-0x77))
        invalidate(s);
      const bool thread_query =
          selector == 0x30 || selector == std::uint32_t(-0x31);
      const bool sema_query =
          selector == 0x47 || selector == std::uint32_t(-0x48);
      if (selector == 0x4b || thread_query || sema_query) {
        // Query records are guest writes. Do not later prove a thread entry
        // from stale descriptor bytes that overlap one of these outputs.
        const auto output = s.r[selector == 0x4b ? 4 : 5];
        const unsigned bytes = thread_query ? 48 : (sema_query ? 24 : 4);
        if (thread_query && output && !std::uint32_t(*output))
          return true; // ReferThreadStatus also has a status-only form.
        forget_output(s, output, bytes);
      }
      return true;
    };
    while (!work.empty() && !error) {
      auto s = std::move(work.front());
      work.pop_front();
      if (++steps > 100000) {
        fail(s.pc, "EE thread analysis step budget exhausted");
        break;
      }
      if (!code.contains(s.pc))
        continue;
      const auto f = code.at(s.pc);
      if (faults(s, f))
        continue;
      if (f.op == O::SYSCALL) {
        if (!service(s, f))
          continue;
        s.pc += 4;
        push(std::move(s));
        continue;
      }
      if (ps2::ee_has_delay_slot(f.op)) {
        V target;
        std::optional<bool> condition = true;
        if (f.op == O::J || f.op == O::JAL)
          target = f.value[0];
        else if (f.op == O::JR)
          target = s.r[f.reg[0]];
        else if (f.op == O::JALR)
          target = s.r[f.reg[1]];
        else if (f.op == O::BEQ || f.op == O::BNE || f.op == O::BEQL ||
                 f.op == O::BNEL) {
          target = f.value[2];
          condition =
              s.r[f.reg[0]] && s.r[f.reg[1]]
                  ? std::optional<bool>((*s.r[f.reg[0]] == *s.r[f.reg[1]]) ==
                                        (f.op == O::BEQ || f.op == O::BEQL))
                  : std::optional<bool>{};
        } else {
          if (f.count)
            target = f.value[f.count - 1];
          condition = {};
          if (s.r[f.reg[0]]) {
            const auto signed_value = static_cast<std::int64_t>(*s.r[f.reg[0]]);
            switch (f.op) {
            case O::BGEZL:
            case O::BGEZALL:
            case O::BGEZ:
            case O::BGEZAL:
              condition = signed_value >= 0;
              break;
            case O::BLTZL:
            case O::BLTZAL:
            case O::BLTZALL:
            case O::BLTZ:
              condition = signed_value < 0;
              break;
            case O::BGTZL:
            case O::BGTZ:
              condition = signed_value > 0;
              break;
            case O::BLEZL:
            case O::BLEZ:
              condition = signed_value <= 0;
              break;
            default:
              break;
            }
          }
        }
        const auto original_returns = s.returns;
        if (f.op == O::JAL || (f.op == O::JALR && f.reg[0]) ||
            ps2::ee_is_link_branch(f.op)) {
          if (s.returns.size() >= 32) {
            fail(f.pc, "EE thread analysis call depth exhausted");
            break;
          }
          s.r[f.op == O::JALR ? f.reg[0] : 31] = word(f.pc + 8);
          s.returns.push_back(f.pc + 8);
        }
        if ((f.op == O::JR || f.op == O::JALR) && !s.returns.empty() &&
            target && *target == s.returns.back())
          s.returns.pop_back();
        const auto slot = code.find(f.pc + 4);
        if (slot == code.end() || ps2::ee_has_delay_slot(slot->second.op)) {
          fail(f.pc, "Unsupported thread-analysis delay slot");
          break;
        }
        const auto before = s;
        const bool slot_fault = faults(s, slot->second);
        if (slot_fault &&
            (!ps2::ee_annuls_delay_slot(f.op) || (condition && *condition)))
          continue;
        if (!(condition && !*condition && ps2::ee_annuls_delay_slot(f.op)) &&
            !slot_fault) {
          if (slot->second.op == O::SYSCALL) {
            if (!service(s, slot->second))
              continue;
          } else
            effect(s, slot->second);
        }
        if ((!condition || *condition) && !slot_fault)
          if (target && *target <= UINT32_MAX && code.contains(*target)) {
            auto taken = s;
            taken.pc = *target;
            push(std::move(taken));
          }
        if (!condition || !*condition) {
          auto next = ps2::ee_annuls_delay_slot(f.op) ? before : s;
          if (ps2::ee_is_link_branch(f.op))
            next.returns = original_returns;
          next.pc = f.pc + 8;
          push(std::move(next));
        }
        continue;
      }
      effect(s, f);
      s.pc += 4;
      push(std::move(s));
    }
    // A caller can be reached through an unresolved SDK continuation. Recover
    // fresh stack-built descriptors locally, without trusting that caller's
    // saved memory or assigning a numeric guest address to its unknown SP.
    State local;
    std::array<std::optional<std::uint32_t>, 32> relative;
    llvm::DenseMap<std::uint64_t, V> stack_bytes;
    stack_bytes.reserve(48);
    auto reset_local = [&] {
      local = {};
      local.unknown_memory = true;
      local.r[0] = 0;
      relative = {};
      relative[29] = 0;
      stack_bytes.clear();
    };
    auto local_effect = [&](const Fact &f) {
      const auto d = f.reg[0], a = f.reg[1], b = f.reg[2];
      switch (f.op) {
      case O::SB:
      case O::SH:
      case O::SW:
      case O::SD:
      case O::SQ: {
        if (!relative[a]) {
          // A numeric or unknown pointer may alias this symbolic stack.
          stack_bytes.clear();
          return;
        }
        const unsigned width = f.op == O::SQ   ? 16
                               : f.op == O::SD ? 8
                               : f.op == O::SW ? 4
                               : f.op == O::SH ? 2
                                               : 1;
        const auto address = *relative[a] + std::uint32_t(f.value[2]);
        if (f.op == O::SQ) {
          // The unknown stack base cannot justify rounding an address down.
          stack_bytes.clear();
          return;
        }
        for (unsigned i = 0; i < width; ++i)
          stack_bytes[address + i] =
              local.r[d] ? V((*local.r[d] >> (8 * i)) & 255) : V{};
        return;
      }
      case O::SWL:
      case O::SWR:
      case O::SDL:
      case O::SDR:
      case O::SWC1:
      case O::SQC2:
        stack_bytes.clear();
        return;
      default:
        break;
      }
      std::optional<std::uint32_t> result;
      if (f.op == O::ADDIU || f.op == O::DADDIU) {
        if (relative[a])
          result = *relative[a] + std::uint32_t(f.value[2]);
      } else if (f.op == O::OR || f.op == O::ADDU || f.op == O::DADDU) {
        if (local.r[b] == V(0))
          result = relative[a];
        else if (local.r[a] == V(0))
          result = relative[b];
      }
      if (f.count && f.bank[0] == unsigned(ps2::RegisterBank::ee_gpr) &&
          f.kind[0] == unsigned(ps2::OperandKind::reg))
        relative[d] = result;
      effect(local, f);
      relative[0].reset();
    };
    auto local_entry = [&] {
      if (!relative[4])
        return;
      std::uint32_t function = 0;
      for (unsigned i = 0; i < 4; ++i) {
        auto byte = stack_bytes.find(*relative[4] + 4 + i);
        if (byte == stack_bytes.end() || !byte->second)
          return;
        function |= std::uint32_t(*byte->second) << (8 * i);
      }
      if (!(function & 3) && code.contains(function))
        entries.insert(function);
    };
    auto syscall_wrapper = [&](std::uint32_t target) -> V {
      auto first = code.find(target), call = code.find(target + 4),
           ret = code.find(target + 8), slot = code.find(target + 12);
      if (first == code.end() || call == code.end() || ret == code.end() ||
          slot == code.end())
        return {};
      const auto &f = first->second;
      if ((f.op == O::ADDIU || f.op == O::ORI) && f.reg[0] == 3 &&
          f.reg[1] == 0 && call->second.op == O::SYSCALL &&
          !call->second.value[0] && ret->second.op == O::JR &&
          ret->second.reg[0] == 31 && slot->second.op == O::SLL &&
          !slot->second.reg[0] && !slot->second.reg[1] &&
          !slot->second.value[2])
        return f.op == O::ADDIU ? word(f.value[2]) : f.value[2];
      return {};
    };
    // Small registration forwarders save a fresh callback argument on their
    // stack across a register-only SDK leaf (such as DIntr). Prove that leaf's
    // complete bounded CFG before preserving any caller facts across it.
    auto leaf_clobbers = [&](unsigned target) -> std::optional<std::uint32_t> {
      unsigned end = 0;
      std::uint32_t writes = 0;
      for (unsigned n = 0; n < 64; ++n) {
        auto it = code.find(target + n * 4);
        if (it == code.end())
          return {};
        const auto &f = it->second;
        if (f.op == O::JR) {
          if (f.reg[0] != 31)
            return {};
          end = f.pc + 8;
          break;
        }
        switch (f.op) {
        case O::LUI:
        case O::ADDIU:
        case O::ANDI:
        case O::ORI:
        case O::AND:
        case O::OR:
        case O::SLL:
        case O::SRL:
        case O::MFC0:
        case O::BEQ:
        case O::BNE:
        case O::DI:
        case O::EI:
        case O::SYNC_L:
        case O::SYNC_P:
          break;
        default:
          return {};
        }
        if (f.count && f.kind[0] == unsigned(ps2::OperandKind::reg) &&
            f.bank[0] == unsigned(ps2::RegisterBank::ee_gpr))
          writes |= 1u << f.reg[0];
      }
      if (!end)
        return {};
      for (unsigned pc = target; pc < end; pc += 4) {
        auto it = code.find(pc);
        if (it == code.end())
          return {};
        const auto &f = it->second;
        if (f.op == O::BEQ || f.op == O::BNE) {
          if (f.value[2] < target || f.value[2] >= end)
            return {};
        }
        if (pc == end - 4 &&
            (f.op != O::SLL || f.reg[0] || f.reg[1] || f.value[2]))
          return {};
      }
      return writes & ~1u;
    };
    auto registration_forwarder = [&](unsigned target) {
      auto first = code.find(target);
      if (first == code.end() || first->second.op != O::ADDIU ||
          first->second.reg[0] != 29 || first->second.reg[1] != 29)
        return;
      State s;
      s.r = local.r;
      s.r[29] = 0;
      // Byte facts prevent a partial or overlapping stack store from reviving
      // an older callback pointer. These are private symbolic stack offsets.
      llvm::DenseMap<std::uint64_t, std::optional<std::uint8_t>> saved;
      saved.reserve(64);
      auto step = [&](const Fact &f) -> bool {
        if (f.op == O::SW || f.op == O::SD || f.op == O::LW || f.op == O::LD) {
          if (f.reg[1] != 29 || !s.r[29])
            return false;
          const auto address =
              *s.r[29] + std::uint64_t(std::int64_t(f.value[2]));
          const unsigned width = (f.op == O::SD || f.op == O::LD) ? 8 : 4;
          if (f.op == O::SW || f.op == O::SD) {
            for (unsigned i = 0; i < width; ++i)
              saved[std::uint32_t(address + i)] =
                  s.r[f.reg[0]]
                      ? std::optional<std::uint8_t>(*s.r[f.reg[0]] >> (8 * i))
                      : std::nullopt;
          } else {
            V value = 0;
            for (unsigned i = 0; i < width; ++i) {
              auto it = saved.find(std::uint32_t(address + i));
              if (it == saved.end() || !it->second) {
                value.reset();
                break;
              }
              *value |= std::uint64_t(*it->second) << (8 * i);
            }
            s.r[f.reg[0]] = value && width == 4 ? V(word(*value)) : value;
          }
          s.r[0] = 0;
          return true;
        }
        switch (f.op) {
        case O::LUI:
        case O::ADDIU:
        case O::ANDI:
        case O::ORI:
        case O::AND:
        case O::OR:
        case O::SLL:
        case O::SRL:
          break;
        default:
          return false;
        }
        effect(s, f);
        return true;
      };
      for (unsigned n = 0; n < 24; ++n) {
        auto it = code.find(target + n * 4);
        if (it == code.end())
          return;
        const auto &f = it->second;
        if (f.op == O::JAL) {
          auto slot = code.find(f.pc + 4);
          if (slot == code.end() || ps2::ee_has_delay_slot(slot->second.op) ||
              slot->second.op == O::SYSCALL)
            return;
          if (!step(slot->second))
            return;
          const auto selector = syscall_wrapper(unsigned(f.value[0]));
          if (selector == V(0x10) || selector == V(0x12)) {
            if (s.r[5] && *s.r[5] <= UINT32_MAX && !(*s.r[5] & 3) &&
                code.contains(*s.r[5]))
              handlers.insert(*s.r[5]);
            return;
          }
          auto writes = leaf_clobbers(unsigned(f.value[0]));
          if (!writes)
            return;
          for (unsigned r = 1; r < 32; ++r)
            if (*writes & (1u << r))
              s.r[r].reset();
          s.r[31].reset();
          ++n;
          continue;
        }
        if (ps2::ee_has_delay_slot(f.op) || f.op == O::SYSCALL)
          return;
        if ((f.op == O::SW || f.op == O::SD) && f.reg[1] != 29)
          return;
        if (!step(f))
          return;
      }
    };
    auto local_service = [&](V selector) {
      if (selector == V(0x20))
        local_entry();
      // Recover explicit callback registrations even if an earlier SDK
      // continuation prevented whole-path analysis. These are native root
      // candidates; Runtime still validates the actual registration/target.
      if ((selector == V(0x10) || selector == V(0x12) || selector == V(0xfc) ||
           selector == V(UINT64_C(0xffffffffffffff03))) &&
          local.r[5] && *local.r[5] <= UINT32_MAX && !(*local.r[5] & 3) &&
          code.contains(*local.r[5]))
        handlers.insert(*local.r[5]);
    };
    reset_local();
    std::uint32_t next = 0;
    for (auto it = code.begin(); it != code.end(); ++it) {
      const auto &f = it->second;
      if (f.pc != next)
        reset_local();
      next = f.pc + 4;
      if (ps2::ee_has_delay_slot(f.op)) {
        auto slot = code.find(next);
        if (f.op == O::JAL && slot != code.end() &&
            !ps2::ee_has_delay_slot(slot->second.op) &&
            slot->second.op != O::SYSCALL) {
          local.r[31] = f.pc + 8;
          relative[31].reset();
          local_effect(slot->second);
          local_service(syscall_wrapper(std::uint32_t(f.value[0])));
          registration_forwarder(std::uint32_t(f.value[0]));
        }
        if (slot != code.end())
          it = slot;
        next = f.pc + 8;
        reset_local();
      } else if (f.op == O::SYSCALL) {
        if (!f.value[0])
          local_service(local.r[3]);
        reset_local();
      } else
        local_effect(f);
    }
    auto emit = [&](unsigned pc, unsigned role) {
      auto &c = m.getContext();
      out->addOperand(llvm::MDNode::get(
          c, {llvm::ConstantAsMetadata::get(
                  llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), pc)),
              llvm::ConstantAsMetadata::get(
                  llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), role))}));
    };
    for (auto pc : entries)
      emit(pc, 1);
    for (auto pc : epilogs)
      emit(pc, 2);
    for (auto pc : handlers)
      emit(pc, 3);
    m.eraseNamedMetadata(facts);
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
Result<void, LoweringError> run_ee_thread_pass(llvm::Module &m) {
  std::optional<LoweringError> diagnostic;
  llvm::ModuleAnalysisManager analyses;
  llvm::PassBuilder builder;
  builder.registerModuleAnalyses(analyses);
  llvm::ModulePassManager pipeline;
  pipeline.addPass(EeThreadPass(diagnostic));
  pipeline.run(m, analyses);
  if (diagnostic)
    return failure(std::move(*diagnostic));
  return {};
}
} // namespace reemotion::aot::detail
