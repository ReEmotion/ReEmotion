#include "pipeline.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/memory_abi.h"
#include <algorithm>
#include <array>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <map>
#include <optional>
#include <tuple>

namespace reemotion::aot::detail {
namespace {
using Diagnostic = std::optional<LoweringError>;
std::optional<std::uint64_t> number(const llvm::MDNode *node, unsigned index) {
  if (!node || index >= node->getNumOperands())
    return {};
  auto *constant =
      llvm::mdconst::dyn_extract<llvm::ConstantInt>(node->getOperand(index));
  if (!constant || constant->getBitWidth() > 64)
    return {};
  return constant->getZExtValue();
}
void error(Diagnostic &out, const char *message, unsigned pc = 0) {
  out = LoweringError{LoweringErrorKind::invalid_ir, pc, message};
}
class EeQuotaPass : public llvm::PassInfoMixin<EeQuotaPass> {
  Diagnostic &diagnostic;

public:
  explicit EeQuotaPass(Diagnostic &d) : diagnostic(d) {}
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    auto *marker = m.getFunction("reemotion_marker_quota_v1");
    if (!marker)
      return llvm::PreservedAnalyses::all();
    bool callbacks = false;
    for (auto name :
         {"reemotion.thread.entries", "reemotion.overlay.thread.entries"})
      if (auto *entries = m.getNamedMetadata(name))
        for (auto *record : entries->operands())
          callbacks |= number(record, 1) == 3;
    auto *helper = m.getFunction(callbacks ? "reemotion_stub_quota_events_v1"
                                           : "reemotion_stub_quota_point_v1");
    auto *syscall_cost = m.getFunction("reemotion_stub_syscall_cost_v1");
    if (!helper || helper->isDeclaration() || !syscall_cost ||
        syscall_cost->isDeclaration()) {
      error(diagnostic,
            "Quota Pass requires the C quota and syscall cost helpers");
      return llvm::PreservedAnalyses::all();
    }
    llvm::SmallVector<llvm::CallInst *, 16> calls;
    calls.reserve(marker->getNumUses());
    for (auto *user : marker->users()) {
      auto *call = llvm::dyn_cast<llvm::CallInst>(user);
      if (!call || call->arg_size() != 9 || !call->getType()->isVoidTy()) {
        error(diagnostic, "Invalid quota marker signature or use");
        return llvm::PreservedAnalyses::all();
      }
      calls.push_back(call);
    }
    for (auto *call : calls) {
      auto *records = call->getMetadata("reemotion.quota");
      if (!records || !records->getNumOperands()) {
        error(diagnostic, "Quota marker lacks committed original instructions");
        break;
      }
      std::uint64_t cost = 0;
      for (auto &item : records->operands()) {
        auto *record = llvm::dyn_cast<llvm::MDNode>(item.get());
        auto op = number(record, 0), key = number(record, 1),
             pc = number(record, 2);
        if (!op || !key || !pc || *op > UINT32_MAX || *pc > UINT32_MAX ||
            *key > 6 || record->getNumOperands() != 3 ||
            ps2::ee_mnemonic(static_cast<ps2::EeOpcode>(*op)) == "unknown") {
          error(diagnostic, "Malformed quota instruction metadata");
          break;
        }
        const auto weight =
            ps2::ee_cost_fp8(static_cast<ps2::EeOpcode>(*op), *key);
        if (cost > UINT64_MAX - weight) {
          error(diagnostic, "Compile-time quota cost overflow", *pc);
          break;
        }
        cost += weight;
      }
      if (diagnostic)
        break;
      llvm::IRBuilder<> b(call);
      llvm::Value *accepted = b.getInt64(cost);
      if (!llvm::isa<llvm::ConstantPointerNull>(call->getArgOperand(3)))
        accepted =
            b.CreateCall(syscall_cost, {call->getArgOperand(3), accepted});
      auto *status = b.CreateCall(
          helper,
          {call->getArgOperand(0), call->getArgOperand(1),
           call->getArgOperand(2), accepted, call->getArgOperand(4),
           call->getArgOperand(5), call->getArgOperand(6),
           call->getArgOperand(7), call->getArgOperand(8)},
          "quota_status");
      status->setMetadata("reemotion.atom",
                          call->getMetadata("reemotion.atom"));
      auto *atom = call->getMetadata("reemotion.atom");
      // Expand before generic CFG optimization, while every commit edge and
      // captured continuation still has its original meaning.
      auto *before = call->getParent();
      auto *next =
          before->splitBasicBlock(call->getNextNode(), "quota_available");
      call->eraseFromParent();
      before->getTerminator()->eraseFromParent();
      auto *failed = llvm::BasicBlock::Create(m.getContext(), "quota_failed",
                                              before->getParent(), next);
      b.SetInsertPoint(before);
      b.CreateCondBr(b.CreateICmpEQ(status, b.getInt32(0)), next, failed);
      b.SetInsertPoint(failed);
      b.CreateRet(status)->setMetadata("reemotion.atom", atom);
      before->getTerminator()->setMetadata("reemotion.atom", atom);
    }
    if (!diagnostic && marker->use_empty())
      marker->eraseFromParent();
    return llvm::PreservedAnalyses::none();
  }
};
class EeCodeGuardPass : public llvm::PassInfoMixin<EeCodeGuardPass> {
  Diagnostic &diagnostic;
  bool specialize_pages;
  using PageKey = std::array<std::uint32_t, 3>;

  llvm::Function *page_guard(llvm::Module &m, llvm::Function *point,
                             std::uint32_t bank, std::uint32_t offset,
                             llvm::Value *words,
                             std::map<PageKey, llvm::Function *> &cache) {
    auto *count = llvm::dyn_cast<llvm::ConstantInt>(words);
    auto *probe = m.getFunction("reemotion_stub_code_pages_clean_v1");
    if (!specialize_pages || !count || count->getBitWidth() > 32 ||
        !count->getZExtValue() || !probe || probe->isDeclaration() ||
        bank < 1 || bank > 2)
      return point;
    const auto bytes = count->getZExtValue() * 4;
    const std::uint64_t end = std::uint64_t(offset) + bytes;
    const auto limit =
        bank == 1 ? REEMOTION_STUB_RAM_BYTES : REEMOTION_STUB_SPR_BYTES;
    if (end > limit || bytes > limit)
      return point;
    // Checking the enclosing 4KiB range is conservative for any host page
    // size. Share a predicate between its blocks without changing the exact
    // word comparison, source commitment or binding checks on either path.
    const auto first = offset & ~4095U;
    const auto size = std::uint32_t((end + 4095) & ~UINT64_C(4095)) - first;
    const PageKey key{bank, first, size};
    if (auto it = cache.find(key); it != cache.end())
      return it->second;
    if (cache.size() == 4096)
      return point; // Bound optional code growth; ordinary guards still work.
    const auto suffix = std::to_string(bank) + "_" + std::to_string(first) +
                        "_" + std::to_string(size);
    llvm::IRBuilder<> b(m.getContext());
    llvm::ValueToValueMapTy parameters;
    parameters[probe->getArg(1)] = b.getInt32(size / 4);
    parameters[probe->getArg(2)] = b.getInt32(bank);
    parameters[probe->getArg(3)] = b.getInt32(first);
    auto *check = llvm::CloneFunction(probe, parameters);
    check->setName("reemotion_stub_code_pages_v1_" + suffix);
    check->setLinkage(llvm::GlobalValue::InternalLinkage);
    check->setMetadata(
        "reemotion.code.pages",
        llvm::MDNode::get(m.getContext(),
                          {llvm::ConstantAsMetadata::get(b.getInt32(bank)),
                           llvm::ConstantAsMetadata::get(b.getInt32(first)),
                           llvm::ConstantAsMetadata::get(b.getInt32(size))}));
    llvm::ValueToValueMapTy args;
    auto *guard = llvm::CloneFunction(point, args);
    guard->setName("reemotion_stub_code_point_v1_page_" + suffix);
    guard->setLinkage(llvm::GlobalValue::InternalLinkage);
    for (auto it = llvm::inst_begin(guard), end = llvm::inst_end(guard);
         it != end;) {
      auto *call = llvm::dyn_cast<llvm::CallInst>(&*it++);
      if (!call || call->getCalledFunction() != probe)
        continue;
      b.SetInsertPoint(call);
      auto *current = b.CreateCall(check, {call->getArgOperand(0)});
      call->replaceAllUsesWith(current);
      call->eraseFromParent();
    }
    cache.emplace(key, guard);
    return guard;
  }

public:
  explicit EeCodeGuardPass(Diagnostic &d, bool pages)
      : diagnostic(d), specialize_pages(pages) {}
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    auto *marker = m.getFunction("reemotion_marker_code_v1");
    if (!marker)
      return llvm::PreservedAnalyses::all();
    auto *helper = m.getFunction("reemotion_stub_code_point_v1");
    if (!helper || helper->isDeclaration()) {
      error(diagnostic, "Code validity Pass requires the C source guard");
      return llvm::PreservedAnalyses::all();
    }
    llvm::SmallVector<llvm::CallInst *, 16> calls;
    for (auto *user : marker->users()) {
      auto *call = llvm::dyn_cast<llvm::CallInst>(user);
      if (!call || call->arg_size() != 9) {
        error(diagnostic, "Malformed code validity marker");
        return llvm::PreservedAnalyses::all();
      }
      calls.push_back(call);
    }
    std::map<PageKey, llvm::Function *> cache;
    for (auto *call : calls) {
      uint64_t prefix = 0;
      auto *records = call->getMetadata("reemotion.code.prefix");
      if (!records) {
        error(diagnostic, "Missing source guard prefix");
        break;
      }
      for (const auto &item : records->operands()) {
        auto *r = llvm::dyn_cast<llvm::MDNode>(item.get());
        auto op = number(r, 0), key = number(r, 1);
        if (!op || !key || *op > UINT32_MAX || *key > 6) {
          error(diagnostic, "Invalid source guard prefix");
          break;
        }
        auto cost = ps2::ee_cost_fp8(static_cast<ps2::EeOpcode>(*op), *key);
        if (prefix > UINT64_MAX - cost) {
          error(diagnostic, "Source guard cost overflow");
          break;
        }
        prefix += cost;
      }
      if (diagnostic)
        break;
      llvm::IRBuilder<> b(call);
      llvm::SmallVector<llvm::Value *, 16> args;
      for (auto &a : call->args())
        args.push_back(a.get());
      args.push_back(b.getInt64(prefix));
      const auto *physical = call->getMetadata("reemotion.code.physical");
      auto bank = number(physical, 0), offset = number(physical, 1);
      if (!bank || !offset || *bank > 2 || *offset > UINT32_MAX) {
        error(diagnostic, "Invalid code page proof");
        break;
      }
      args.push_back(b.getInt32(*bank));
      args.push_back(b.getInt32(*offset));
      auto *guard =
          page_guard(m, helper, *bank, *offset, call->getArgOperand(4), cache);
      auto *status = b.CreateCall(guard, args, "code_status");
      auto *before = call->getParent();
      auto *atom = call->getMetadata("reemotion.atom");
      status->setMetadata("reemotion.atom", atom);
      auto *next =
          before->splitBasicBlock(call->getNextNode(), "source_current");
      call->eraseFromParent();
      before->getTerminator()->eraseFromParent();
      auto *failed = llvm::BasicBlock::Create(m.getContext(), "source_changed",
                                              before->getParent(), next);
      b.SetInsertPoint(before);
      b.CreateCondBr(b.CreateICmpEQ(status, b.getInt32(0)), next, failed)
          ->setMetadata("reemotion.atom", atom);
      b.SetInsertPoint(failed);
      b.CreateRet(status)->setMetadata("reemotion.atom", atom);
    }
    if (!diagnostic && marker->use_empty())
      marker->eraseFromParent();
    return llvm::PreservedAnalyses::none();
  }
};
void global_bytes(llvm::Module &m, llvm::StringRef name,
                  llvm::StringRef section, llvm::ArrayRef<std::uint8_t> bytes,
                  unsigned alignment) {
  auto *data = llvm::ConstantDataArray::get(m.getContext(), bytes);
  auto *global = new llvm::GlobalVariable(
      m, data->getType(), true, llvm::GlobalValue::ExternalLinkage, data, name);
  global->setVisibility(llvm::GlobalValue::HiddenVisibility);
  global->setSection(section);
  global->setAlignment(llvm::Align(alignment));
}
class PackageMetadataPass : public llvm::PassInfoMixin<PackageMetadataPass> {
  Diagnostic &diagnostic;

public:
  explicit PackageMetadataPass(Diagnostic &d) : diagnostic(d) {}
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    if (m.getFunction("reemotion_marker_quota_v1") ||
        m.getFunction("reemotion_marker_iop_quota_v1") ||
        m.getFunction("reemotion_marker_syscall_v1") ||
        m.getFunction("reemotion_marker_code_v1")) {
      error(diagnostic,
            "Required semantic markers must be removed before packaging");
      return llvm::PreservedAnalyses::all();
    }
    auto *module = m.getNamedMetadata("reemotion.module");
    if (module) {
      auto *header =
          module->getNumOperands() == 1 ? module->getOperand(0) : nullptr;
      auto id = number(header, 0), entry = number(header, 1),
           numeric = number(header, 2), timing = number(header, 3);
      if (!id || !entry || !numeric || !timing ||
          (header->getNumOperands() != 6 && header->getNumOperands() != 9) ||
          *id > UINT32_MAX || *entry > UINT32_MAX || *numeric > UINT32_MAX ||
          *timing > UINT32_MAX) {
        error(diagnostic, "Malformed guest module metadata");
        return llvm::PreservedAnalyses::all();
      }
      auto *image =
          m.getGlobalVariable("reemotion_image_m" + std::to_string(*id), true);
      auto *initializer =
          image && image->hasInitializer() ? image->getInitializer() : nullptr;
      auto *array =
          initializer ? llvm::dyn_cast<llvm::ArrayType>(initializer->getType())
                      : nullptr;
      auto *data = llvm::dyn_cast_or_null<llvm::ConstantDataArray>(initializer);
      auto *regions = m.getNamedMetadata("reemotion.regions");
      auto *features = m.getNamedMetadata("reemotion.features");
      auto *dependencies = m.getNamedMetadata("reemotion.dependencies");
      auto bits = features && features->getNumOperands() == 1
                      ? number(features->getOperand(0), 0)
                      : std::nullopt;
      if (!array || !array->getElementType()->isIntegerTy(8) ||
          (!data && !llvm::isa<llvm::ConstantAggregateZero>(initializer)) ||
          array->getNumElements() > 256U * 1024U * 1024U || !regions ||
          !dependencies || !bits || regions->getNumOperands() > 65535 ||
          dependencies->getNumOperands() > (1U << 20)) {
        error(diagnostic,
              "Missing guest payload, regions or dependency metadata");
        return llvm::PreservedAnalyses::all();
      }
      runtime::GuestImage guest;
      if (header->getNumOperands() == 9) {
        auto low = number(header, 6), high = number(header, 7),
             flags = number(header, 8);
        if (!low || !high || !flags || *flags > 7 || !*flags) {
          error(diagnostic, "Invalid original ELF identity metadata");
          return llvm::PreservedAnalyses::all();
        }
        if (*flags & 2)
          guest.elf_hash = support::MemoryHash128{*low, *high};
      }
      auto *maps = m.getNamedMetadata("reemotion.mapping");
      auto *mh =
          maps && maps->getNumOperands() == 1 ? maps->getOperand(0) : nullptr;
      auto profile = number(mh, 0);
      auto *stages = mh && mh->getNumOperands() == 3
                         ? llvm::dyn_cast<llvm::MDNode>(mh->getOperand(1))
                         : nullptr;
      auto *steps = mh && mh->getNumOperands() == 3
                        ? llvm::dyn_cast<llvm::MDNode>(mh->getOperand(2))
                        : nullptr;
      if (!profile || !stages || !steps || *profile != 1 ||
          stages->getNumOperands() != steps->getNumOperands() + 1 ||
          steps->getNumOperands() > 256) {
        error(diagnostic, "Missing or invalid static mapping metadata");
        return llvm::PreservedAnalyses::all();
      }
      guest.mapping.profile = *profile;
      guest.mapping.stages.clear();
      guest.mapping.steps.clear();
      for (const auto &so : stages->operands()) {
        auto *sn = llvm::dyn_cast<llvm::MDNode>(so);
        if (!sn || sn->getNumOperands() > 4096) {
          error(diagnostic, "Invalid mapping stage metadata");
          return llvm::PreservedAnalyses::all();
        }
        runtime::MappingStage stage;
        for (const auto &ro : sn->operands()) {
          auto *rn = llvm::dyn_cast<llvm::MDNode>(ro);
          uint32_t v[7];
          for (unsigned k = 0; k < 7; ++k) {
            auto n = number(rn, k);
            if (!n || !rn || rn->getNumOperands() != 7 || *n > UINT32_MAX) {
              error(diagnostic, "Invalid mapping range metadata");
              return llvm::PreservedAnalyses::all();
            }
            v[k] = *n;
          }
          stage.ranges.push_back({v[0], v[1], v[2], v[3], v[4], v[5], v[6]});
        }
        guest.mapping.stages.push_back(std::move(stage));
      }
      for (const auto &so : steps->operands()) {
        auto *sn = llvm::dyn_cast<llvm::MDNode>(so);
        uint32_t v[8];
        for (unsigned k = 0; k < 8; ++k) {
          auto n = number(sn, k);
          if (!n || !sn || sn->getNumOperands() != 8 || *n > UINT32_MAX) {
            error(diagnostic, "Invalid mapping step metadata");
            return llvm::PreservedAnalyses::all();
          }
          v[k] = *n;
        }
        guest.mapping.steps.push_back(
            {v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]});
      }
      guest.id = *id;
      guest.entry_pc = *entry;
      guest.semantic_profile_id = *numeric;
      guest.timing_profile_id = *timing;
      guest.required_features = *bits;
      std::vector<std::byte> zeros;
      if (data) {
        auto raw = data->getRawDataValues();
        guest.bytes = {reinterpret_cast<const std::byte *>(raw.data()),
                       raw.size()};
      } else {
        zeros.resize(array->getNumElements());
        guest.bytes = zeros;
      }
      for (auto *r : regions->operands()) {
        std::uint64_t values[8];
        for (unsigned i = 0; i < 8; ++i) {
          auto value = number(r, i);
          if (!value || r->getNumOperands() != 8 ||
              (i != 4 && *value > UINT32_MAX)) {
            error(diagnostic, "Malformed guest region metadata");
            return llvm::PreservedAnalyses::all();
          }
          values[i] = *value;
        }
        if (values[7]) {
          error(diagnostic, "Only startup guest installation is supported");
          return llvm::PreservedAnalyses::all();
        }
        guest.regions.push_back(
            {static_cast<unsigned>(values[0]), static_cast<unsigned>(values[6]),
             static_cast<unsigned>(values[1]), static_cast<unsigned>(values[2]),
             values[4], static_cast<unsigned>(values[3]),
             static_cast<unsigned>(values[5])});
      }
      for (auto *d : dependencies->operands()) {
        auto pc = number(d, 0), size = number(d, 1), offset = number(d, 2),
             crc = number(d, 3);
        if (!pc || !size || !offset || !crc || d->getNumOperands() != 4 ||
            *pc > UINT32_MAX || *size > UINT32_MAX || *crc > UINT32_MAX ||
            *offset > guest.bytes.size() ||
            *size > guest.bytes.size() - *offset ||
            runtime::guest_crc32c(guest.bytes.subspan(*offset, *size)) !=
                *crc) {
          error(diagnostic, "Invalid native dependency metadata or CRC32C");
          return llvm::PreservedAnalyses::all();
        }
        guest.dependencies.push_back({static_cast<unsigned>(*pc),
                                      static_cast<unsigned>(*size),
                                      static_cast<unsigned>(*crc)});
      }
      if (auto *entries = m.getNamedMetadata("reemotion.thread.entries"))
        for (auto *record : entries->operands()) {
          auto pc = number(record, 0), role = number(record, 1);
          if (!pc || !role || *pc > UINT32_MAX || (*role < 1 || *role > 3)) {
            error(diagnostic, "Invalid discovered thread metadata");
            return llvm::PreservedAnalyses::all();
          }
          if (*role == 1 || *role == 3)
            for (uint32_t stage = 0; stage < guest.mapping.stages.size();
                 ++stage)
              guest.thread_entries.push_back(
                  {static_cast<uint32_t>(*pc), stage});
        }
      std::sort(guest.thread_entries.begin(), guest.thread_entries.end(),
                [](const auto &a, const auto &b) {
                  return std::tie(a.pc, a.stage) < std::tie(b.pc, b.stage);
                });
      guest.thread_entries.erase(
          std::unique(guest.thread_entries.begin(), guest.thread_entries.end()),
          guest.thread_entries.end());

      auto wire = runtime::encode_guest_image(guest);
      if (!wire) {
        diagnostic = LoweringError{LoweringErrorKind::invalid_ir,
                                   guest.entry_pc, wire.error().message};
        return llvm::PreservedAnalyses::all();
      }
      global_bytes(
          m, "reemotion_guest_initialization", ".reemotion.guest",
          {reinterpret_cast<const std::uint8_t *>(wire->data()), wire->size()},
          8);
      // The packaged description is now the single owner of initialization
      // bytes in the object. Inspection-only globals must not duplicate it.
      image->removeDeadConstantUsers();
      if (!image->use_empty()) {
        error(diagnostic, "Guest payload unexpectedly used by native code");
        return llvm::PreservedAnalyses::none();
      }
      image->eraseFromParent();
      // An object must identify the Machine layout independently of its
      // native symbol; an old shorter ABI marker cannot acquire a new label.
      std::vector<std::uint8_t> marker{
          0x52, 0x45, 0x4d, 0x4f, 0x42, 0x4a, 0, 0, 17, 0, 0, 0, 3, 0, 0, 0};
      marker.resize(32);
      for (unsigned i = 0; i < 4; ++i)
        marker[16 + i] = static_cast<uint8_t>(*numeric >> (8 * i));
      marker[20] = 1;
      marker[24] = REEMOTION_MACHINE_LAYOUT;
      global_bytes(m, "reemotion_object_abi", ".reemotion.abi", marker, 8);
    }
    if (auto *ee = m.getNamedMetadata("reemotion.ee.package"))
      for (auto *r : ee->operands()) {
        auto image = number(r, 0), pc = number(r, 1), stage = number(r, 2),
             relative = number(r, 5);
        auto *name = r->getNumOperands() == 6
                         ? llvm::dyn_cast<llvm::MDString>(r->getOperand(3))
                         : nullptr;
        auto *source = r->getNumOperands() == 6
                           ? llvm::dyn_cast<llvm::MDString>(r->getOperand(4))
                           : nullptr;
        if (!image || !pc || !stage || !relative || *relative > 1 || !name ||
            !source || source->getString().empty()) {
          error(diagnostic, "Malformed EE code catalogue metadata");
          return llvm::PreservedAnalyses::none();
        }
        std::vector<uint8_t> bytes;
        auto put = [&](uint32_t v) {
          for (unsigned j = 0; j < 4; ++j)
            bytes.push_back(v >> (8 * j));
        };
        put(32 + name->getString().size() + 1 + source->getString().size());
        put(*image);
        put(*pc);
        put(*stage);
        put(source->getString().size());
        put(1 | (*relative << 16));
        put(runtime::guest_crc32c(
            {reinterpret_cast<const std::byte *>(source->getString().data()),
             source->getString().size()}));
        put(name->getString().size() + 1);
        bytes.insert(bytes.end(), name->getString().begin(),
                     name->getString().end());
        bytes.push_back(0);
        bytes.insert(bytes.end(), source->getString().begin(),
                     source->getString().end());
        global_bytes(m,
                     "reemotion_ee_descriptor_" + std::to_string(*image) + "_" +
                         std::to_string(*pc) + "_" + std::to_string(*stage),
                     ".reemotion.ee.blocks", bytes, 1);
      }
    if (auto *vu = m.getNamedMetadata("reemotion.vu.package"))
      for (auto *r : vu->operands()) {
        auto pc = number(r, 0), crc = number(r, 1), unit = number(r, 4);
        auto *name = r->getNumOperands() == 5
                         ? llvm::dyn_cast<llvm::MDString>(r->getOperand(2))
                         : nullptr;
        auto *source = r->getNumOperands() == 5
                           ? llvm::dyn_cast<llvm::MDString>(r->getOperand(3))
                           : nullptr;
        if (!pc || !crc || !name || !source || !unit || *unit > 1) {
          error(diagnostic, "Malformed VU package metadata");
          return llvm::PreservedAnalyses::none();
        }
        std::vector<std::uint8_t> bytes;
        auto put = [&](std::uint32_t n) {
          for (unsigned i = 0; i < 4; ++i)
            bytes.push_back(n >> (8 * i));
        };
        put(32 + name->getString().size() + 1 + source->getString().size());
        put(*pc);
        put(source->getString().size());
        put(*crc);
        put(7);
        put(*unit == 1 ? REEMOTION_VU1_NATIVE_SIGNATURE
                       : REEMOTION_VU0_NATIVE_SIGNATURE);
        put(1);
        put(name->getString().size() + 1);
        bytes.insert(bytes.end(), name->getString().begin(),
                     name->getString().end());
        bytes.push_back(0);
        bytes.insert(bytes.end(), source->getString().begin(),
                     source->getString().end());
        global_bytes(m, name->getString().str() + "_descriptor",
                     ".reemotion.vu.blocks", bytes, 1);
      }
    if (auto *iop = m.getNamedMetadata("reemotion.iop.package"))
      for (auto *r : iop->operands()) {
        auto *name = r->getNumOperands() == 2
                         ? llvm::dyn_cast<llvm::MDString>(r->getOperand(0))
                         : nullptr;
        auto *image = r->getNumOperands() == 2
                          ? llvm::dyn_cast<llvm::MDString>(r->getOperand(1))
                          : nullptr;
        if (!name || !image) {
          error(diagnostic, "Malformed IOP package metadata");
          return llvm::PreservedAnalyses::none();
        }
        std::vector<std::uint8_t> bytes;
        auto put = [&](std::uint32_t v) {
          for (unsigned j = 0; j < 4; ++j)
            bytes.push_back(v >> (j * 8));
        };
        auto raw = image->getString();
        put(16 + name->getString().size() + 1 + raw.size());
        put(raw.size());
        put(name->getString().size() + 1);
        put(runtime::guest_crc32c(
            {reinterpret_cast<const std::byte *>(raw.data()), raw.size()}));
        bytes.insert(bytes.end(), name->getString().begin(),
                     name->getString().end());
        bytes.push_back(0);
        bytes.insert(bytes.end(), raw.begin(), raw.end());
        global_bytes(m, name->getString().str() + "_package",
                     ".reemotion.iop.modules", bytes, 1);
      }
    return llvm::PreservedAnalyses::none();
  }
};
template <class Pass, class... Args>
Result<void, LoweringError> run(llvm::Module &m, Args... args) {
  Diagnostic diagnostic;
  llvm::ModuleAnalysisManager analyses;
  llvm::PassBuilder builder;
  builder.registerModuleAnalyses(analyses);
  llvm::ModulePassManager pipeline;
  pipeline.addPass(Pass(diagnostic, args...));
  pipeline.run(m, analyses);
  if (diagnostic)
    return failure(std::move(*diagnostic));
  std::string message;
  llvm::raw_string_ostream stream(message);
  if (llvm::verifyModule(m, &stream))
    return failure(
        LoweringError{LoweringErrorKind::llvm_verification, 0, message});
  return {};
}
} // namespace
Result<void, LoweringError> run_ee_code_guard_pass(llvm::Module &m,
                                                   bool specialize_pages) {
  return run<EeCodeGuardPass>(m, specialize_pages);
}
Result<void, LoweringError> run_ee_quota_pass(llvm::Module &m) {
  return run<EeQuotaPass>(m);
}
Result<void, LoweringError> run_package_metadata_pass(llvm::Module &m) {
  return run<PackageMetadataPass>(m);
}
} // namespace reemotion::aot::detail
