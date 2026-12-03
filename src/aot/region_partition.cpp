#include "llvm_module.hpp"
#include "native_memory_scopes.hpp"
#include "region_gprs.hpp"
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SCCIterator.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Transforms/Utils/Local.h>
#include <llvm/Transforms/Utils/SSAUpdater.h>
#include <map>
#include <utility>

namespace reemotion::aot::detail {
namespace {
constexpr unsigned region_limit = 512;
// Keep normal regions small, while allowing a proven loop to retain its SSA
// values rather than spilling them at every trip through a region transfer.
constexpr unsigned loop_region_limit = 2048;
// Bound the private payload independently of guest register count. Values keep
// their IR types; a packed vector is not an integer pair ABI by accident.
constexpr unsigned value_parameter_limit = 4;

bool has_cycle(llvm::Function &f) {
  for (auto it = llvm::scc_begin(&f); !it.isAtEnd(); ++it)
    if (it.hasCycle())
      return true;
  return false;
}

bool local_context_candidate(llvm::Function &f) {
  if (!has_cycle(f))
    return false;
  // Keep multi-bank accumulator/FP loops on their existing representation.
  // Their extra live outputs can cost more spills than local scalarization
  // saves. This is a shape rule, independent of opcodes or guest addresses.
  constexpr auto gpr_end = offsetof(ReEmotionEeContextV1, lo0);
  for (auto &i : llvm::instructions(f))
    if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i)) {
      int64_t offset = 0;
      if (llvm::GetPointerBaseWithConstantOffset(store->getPointerOperand(),
                                                 offset, f.getDataLayout()) ==
              f.getArg(0) &&
          (offset < 0 ||
           uint64_t(offset) + f.getDataLayout().getTypeStoreSize(
                                  store->getValueOperand()->getType()) >
               gpr_end))
        return false;
    }
  return true;
}

// A bounded cyclic region owns its working record for the complete call. This
// exposes the allocation to SROA after ordinary seed inlining. The original
// owner record remains stable for frame recovery and inter-region transfers.
void localize_loop_context(llvm::Function &f, llvm::Type *context_type) {
  auto *incoming = f.getArg(0);
  llvm::SmallVector<llvm::Use *, 32> uses;
  for (auto &use : incoming->uses())
    uses.push_back(&use);
  llvm::IRBuilder<> b(&*f.getEntryBlock().getFirstInsertionPt());
  auto *local = b.CreateAlloca(context_type, nullptr, "loop.context");
  local->setAlignment(llvm::Align(64));
  const auto bytes = f.getDataLayout().getTypeAllocSize(context_type);
  b.CreateMemCpy(local, llvm::Align(64), incoming, llvm::MaybeAlign(), bytes);
  for (auto *use : uses)
    use->set(local);
  for (auto &bb : f) {
    auto *ret = llvm::dyn_cast<llvm::ReturnInst>(bb.getTerminator());
    if (!ret)
      continue;
    auto *call = llvm::dyn_cast_or_null<llvm::CallInst>(
        ret->getPrevNonDebugInstruction());
    if (call && call->isMustTailCall()) {
      // Never forward the address of a frame discarded by musttail.
      call->setArgOperand(0, incoming);
      llvm::IRBuilder<> at(call);
      at.CreateMemCpy(incoming, llvm::MaybeAlign(), local, llvm::Align(64),
                      bytes);
    } else {
      llvm::IRBuilder<> at(ret);
      at.CreateMemCpy(incoming, llvm::MaybeAlign(), local, llvm::Align(64),
                      bytes);
    }
  }
  f.addFnAttr("reemotion.local.context");
}
std::optional<uint64_t> atom(const llvm::Instruction &i) {
  auto *m = i.getMetadata("reemotion.atom");
  if (!m || !m->getNumOperands())
    return {};
  auto *n = llvm::mdconst::dyn_extract<llvm::ConstantInt>(m->getOperand(0));
  if (!n)
    return {};
  return n->getZExtValue();
}
// Large switches are dispatch trees, not indivisible guest instructions. Each
// shard forwards the original full-width key; it never truncates a JR target.
void split_switches(llvm::Function &f) {
  llvm::SmallVector<llvm::SwitchInst *, 16> work;
  for (auto &bb : f)
    if (auto *s = llvm::dyn_cast<llvm::SwitchInst>(bb.getTerminator()))
      if (s->getNumCases() > region_limit)
        work.push_back(s);
  for (size_t k = 0; k < work.size(); ++k) {
    auto *s = work[k];
    auto *old = s->getParent();
    auto *fallback = s->getDefaultDest();
    auto *next = llvm::BasicBlock::Create(f.getContext(), "dispatch.shard", &f);
    llvm::IRBuilder<> b(next);
    auto *tail = b.CreateSwitch(s->getCondition(), fallback);
    auto move_phi_edge = [&](llvm::BasicBlock *dest) {
      for (auto &phi : dest->phis()) {
        const int at = phi.getBasicBlockIndex(old);
        if (at >= 0)
          phi.setIncomingBlock(at, next);
      }
    };
    while (s->getNumCases() > region_limit) {
      auto c = s->case_begin() + region_limit;
      auto *dest = c->getCaseSuccessor();
      tail->addCase(c->getCaseValue(), dest);
      s->removeCase(c);
      move_phi_edge(dest);
    }
    s->setDefaultDest(next);
    // Each repeated switch destination owns one PHI entry per edge, including
    // the default edge. Move entries individually rather than deduplicating
    // predecessor blocks and losing their multiplicity.
    move_phi_edge(fallback);
    if (tail->getNumCases() > region_limit)
      work.push_back(tail);
  }
}
Result<void, LoweringError>
partition(llvm::Function &f, bool optimize_regions,
          llvm::DenseMap<llvm::Function *, llvm::Type *> &loops) {
  // Small modules retain the inspection-friendly single-function form.
  llvm::DenseMap<uint64_t, unsigned> weights;
  weights.reserve(f.size());
  for (const auto &i : llvm::instructions(f))
    if (auto a = atom(i)) {
      auto *md = i.getMetadata("reemotion.atom");
      const auto weight =
          md->getNumOperands() > 1
              ? llvm::mdconst::extract<llvm::ConstantInt>(md->getOperand(1))
                    ->getZExtValue()
              : 1;
      weights[*a] = std::max(weights.lookup(*a), unsigned(weight));
    }
  uint64_t instructions = 0;
  for (auto [key, weight] : weights)
    instructions += weight;
  if (instructions <= region_limit && f.size() <= region_limit)
    return {};
  split_switches(f);
  // Split at semantic atom boundaries before assigning regions. A branch and
  // its executed/annulled slot paths share one atom, including failure exits.
  llvm::SmallVector<llvm::Instruction *, 16> cuts;
  for (auto &bb : f) {
    std::optional<uint64_t> previous;
    for (auto &i : bb) {
      auto a = atom(i);
      if (!a || llvm::isa<llvm::AllocaInst>(i) || llvm::isa<llvm::PHINode>(i))
        continue;
      if (previous && previous != a)
        cuts.push_back(&i);
      previous = a;
    }
  }
  for (auto *i : cuts)
    i->getParent()->splitBasicBlock(i, "atom");
  const bool ee = f.getName().starts_with("reemotion_lowered_m");
  llvm::Value *cpu = ee ? nullptr : f.getArg(1);
  if (ee)
    for (auto &i : llvm::instructions(f))
      if (auto *a = llvm::dyn_cast<llvm::AllocaInst>(&i);
          a && a->getAllocatedType()->isStructTy() &&
          a->getAllocatedType()->getStructName() ==
              "struct.ReEmotionEeContextV1")
        cpu = a;
  if (ee && !cpu)
    return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                 "EE region has no working Context"});
  llvm::DenseMap<llvm::BasicBlock *, unsigned> groups;
  groups.reserve(f.size());
  // Same-atom blocks are indivisible. Coalesce bounded CFG SCCs for EE so a
  // short loop does not bounce between region entry dispatchers.
  llvm::DenseMap<llvm::BasicBlock *, unsigned> index;
  std::vector<unsigned> parent, weight;
  llvm::DenseMap<uint64_t, unsigned> atom_owner;
  llvm::DenseMap<uint64_t, uint32_t> atom_pcs;
  llvm::DenseSet<unsigned> loop_roots;
  for (auto &bb : f) {
    index[&bb] = parent.size();
    parent.push_back(parent.size());
    weight.push_back(0);
  }
  auto root = [&](unsigned n) {
    while (parent[n] != n) {
      parent[n] = parent[parent[n]];
      n = parent[n];
    }
    return n;
  };
  auto unite = [&](unsigned a, unsigned b) {
    a = root(a);
    b = root(b);
    if (a != b) {
      parent[b] = a;
      weight[a] += weight[b];
    }
  };
  for (auto &bb : f) {
    std::optional<uint64_t> a;
    for (auto &i : bb)
      if ((a = atom(i))) {
        auto *md = i.getMetadata("reemotion.atom");
        if (md->getNumOperands() > 2)
          atom_pcs[*a] =
              llvm::mdconst::extract<llvm::ConstantInt>(md->getOperand(2))
                  ->getZExtValue();
        break;
      }
    auto n = index.lookup(&bb);
    if (a && atom_owner.contains(*a))
      unite(atom_owner.lookup(*a), n);
    else {
      weight[n] = a ? weights.lookup(*a) : 1;
      if (a)
        atom_owner[*a] = n;
    }
  }
  if (ee && optimize_regions)
    for (auto it = llvm::scc_begin(&f); !it.isAtEnd(); ++it) {
      llvm::DenseSet<unsigned> roots;
      uint64_t total = 0;
      for (auto *bb : *it)
        if (roots.insert(root(index.lookup(bb))).second)
          total += weight[root(index.lookup(bb))];
      if (total <= loop_region_limit && !roots.empty()) {
        auto first = root(index.lookup(it->front()));
        for (auto *bb : *it)
          unite(first, index.lookup(bb));
        if (it.hasCycle())
          loop_roots.insert(root(first));
      }
    }
  // Shared dispatcher/recovery edges can obscure small guest loops in the
  // LLVM SCC graph. Source-backed intervals conservatively group their atoms;
  // code inside the interval is still executed with all original checks.
  std::map<uint32_t, std::vector<unsigned>> pc_owners;
  if (ee)
    for (auto [a, owner] : atom_owner)
      if (atom_pcs.contains(a))
        pc_owners[atom_pcs.lookup(a)].push_back(owner);
  if (ee && optimize_regions)
    if (auto *loops = f.getMetadata("reemotion.loop.intervals"))
      for (auto &record : loops->operands()) {
        auto *range = llvm::cast<llvm::MDNode>(record);
        auto lo =
            llvm::mdconst::extract<llvm::ConstantInt>(range->getOperand(0))
                ->getZExtValue();
        auto hi =
            llvm::mdconst::extract<llvm::ConstantInt>(range->getOperand(1))
                ->getZExtValue();
        llvm::DenseSet<unsigned> selected;
        uint64_t total = 0;
        for (auto it = pc_owners.lower_bound(lo);
             it != pc_owners.end() && it->first < hi; ++it)
          for (auto owner : it->second) {
            auto key = root(owner);
            if (selected.insert(key).second)
              total += weight[key];
          }
        if (total <= loop_region_limit && !selected.empty()) {
          unsigned first = *std::min_element(selected.begin(), selected.end());
          for (auto key : selected)
            unite(first, key);
          loop_roots.insert(root(first));
        }
      }
  unsigned count = 0, used = 0;
  llvm::DenseSet<unsigned> bounded_loops;
  for (auto key : loop_roots)
    bounded_loops.insert(root(key));
  bool previous_loop = false;
  llvm::DenseMap<unsigned, unsigned> assigned;
  for (auto &bb : f) {
    auto key = root(index.lookup(&bb));
    if (!assigned.contains(key)) {
      const bool loop = bounded_loops.contains(key);
      if (used &&
          (used + weight[key] > region_limit || loop || previous_loop)) {
        ++count;
        used = 0;
      }
      assigned[key] = count;
      used += weight[key];
      previous_loop = loop;
    }
    groups[&bb] = assigned.lookup(key);
  }
  ++count;
  if (count == 1)
    return {};
  // Keep internal loop PHIs. Only entry/cross-region PHIs need frame recovery;
  // adding a dispatch predecessor without rewriting them would be invalid SSA.
  llvm::SmallVector<llvm::PHINode *, 16> phis;
  llvm::SmallVector<llvm::Instruction *, 16> spills;
  llvm::SmallVector<llvm::Instruction *, value_parameter_limit> values;
  if (ee && optimize_regions)
    for (auto &i : llvm::instructions(f)) {
      auto *type = i.getType();
      const bool typed =
          type->isIntegerTy() && type->getIntegerBitWidth() <= 64;
      auto *vector = llvm::dyn_cast<llvm::FixedVectorType>(type);
      if ((!typed && !(vector && vector->getPrimitiveSizeInBits() <= 128)) ||
          llvm::isa<llvm::PHINode>(i))
        continue;
      if (llvm::any_of(i.users(), [&](llvm::User *user) {
            auto *use = llvm::dyn_cast<llvm::Instruction>(user);
            return use && groups.lookup(use->getParent()) !=
                              groups.lookup(i.getParent());
          })) {
        values.push_back(&i);
        if (values.size() == value_parameter_limit)
          break;
      }
    }
  std::vector<llvm::DenseSet<unsigned>> predecessors(count);
  for (auto &bb : f)
    for (auto *next : llvm::successors(&bb))
      if (groups.lookup(&bb) != groups.lookup(next))
        predecessors[groups.lookup(next)].insert(groups.lookup(&bb));
  llvm::SmallVector<llvm::DenseSet<unsigned>, value_parameter_limit> live_in(
      values.size());
  for (unsigned n = 0; n < values.size(); ++n) {
    const auto definition = groups.lookup(values[n]->getParent());
    llvm::SmallVector<unsigned, 16> work;
    for (auto *user : values[n]->users())
      if (auto *i = llvm::dyn_cast<llvm::Instruction>(user))
        work.push_back(groups.lookup(i->getParent()));
    while (!work.empty()) {
      const auto group = work.pop_back_val();
      if (group == definition || !live_in[n].insert(group).second)
        continue;
      for (auto previous : predecessors[group])
        work.push_back(previous);
    }
  }
  auto point = f.getEntryBlock().getFirstInsertionPt();
  for (auto &i : llvm::instructions(f))
    if (auto *p = llvm::dyn_cast<llvm::PHINode>(&i)) {
      const auto group = groups.lookup(p->getParent());
      if (!ee || !optimize_regions ||
          llvm::any_of(p->blocks(),
                       [&](llvm::BasicBlock *bb) {
                         return groups.lookup(bb) != group;
                       }) ||
          llvm::any_of(p->users(), [&](llvm::User *user) {
            auto *use = llvm::dyn_cast<llvm::Instruction>(user);
            return !use || groups.lookup(use->getParent()) != group;
          }))
        phis.push_back(p);
    }
  for (auto *p : phis)
    llvm::DemotePHIToStack(p, point);
  for (auto &i : llvm::instructions(f)) {
    if (!i.getType()->isVoidTy() && !llvm::isa<llvm::AllocaInst>(i) &&
        !llvm::is_contained(values, &i))
      for (auto *user : i.users())
        if (auto *use = llvm::dyn_cast<llvm::Instruction>(user))
          if (groups.lookup(use->getParent()) != groups.lookup(i.getParent())) {
            spills.push_back(&i);
            break;
          }
  }
  for (auto *i : spills)
    llvm::DemoteRegToStack(*i, false, point);
  // Demotion can split critical edges. Such an edge belongs to its source;
  // no guest work or additional quota boundary is introduced here.
  for (auto &bb : f)
    if (!groups.contains(&bb)) {
      auto *pred = bb.getSinglePredecessor();
      groups[&bb] = pred ? groups.lookup(pred) : 0;
    }
  auto &c = f.getContext();
  auto *ptr = llvm::PointerType::getUnqual(c);
  llvm::SmallVector<llvm::Value *, 16> captures;
  for (auto &a : f.args())
    captures.push_back(&a);
  llvm::SmallVector<llvm::AllocaInst *, 16> allocas;
  for (auto &i : llvm::instructions(f))
    if (auto *a = llvm::dyn_cast<llvm::AllocaInst>(&i)) {
      if (!a->isStaticAlloca())
        return failure(
            LoweringError{LoweringErrorKind::unsupported, 0,
                          "Region partition requires fixed entry storage"});
      allocas.push_back(a);
      captures.push_back(a);
    }
  llvm::SmallVector<llvm::Type *, 16> fields;
  for (auto *v : captures)
    fields.push_back(v->getType());
  auto *frame_type =
      llvm::StructType::create(c, fields, (f.getName() + ".frame").str());
  auto *original_entry = &f.getEntryBlock();
  auto *wrapper =
      llvm::BasicBlock::Create(c, "frame.owner", &f, original_entry);
  llvm::IRBuilder<> b(wrapper);
  auto *frame = b.CreateAlloca(frame_type, nullptr, "region.frame");
  frame->setAlignment(llvm::Align(64));
  for (auto *a : allocas)
    a->moveBefore(*wrapper, wrapper->end());
  for (unsigned n = 0; n < captures.size(); ++n)
    b.CreateStore(captures[n], b.CreateStructGEP(frame_type, frame, n));
  llvm::SmallVector<llvm::Type *, 10> parameters{ptr, ptr, ptr, b.getInt32Ty()};
  if (ee) {
    parameters.append({b.getInt128Ty(), b.getInt128Ty()});
    for (auto *value : values)
      parameters.push_back(value->getType());
  }
  auto *signature =
      llvm::FunctionType::get(f.getReturnType(), parameters, false);
  std::vector<llvm::Function *> regions;
  std::vector<llvm::SwitchInst *> entries;
  // These are private EE/IOP transfers, not Runtime callback boundaries. Keep
  // the C ABI on the frame owner and imports, and preserve its stack lifetime.
  for (unsigned n = 0; n < count; ++n) {
    auto *r = llvm::Function::Create(
        signature, llvm::GlobalValue::ExternalLinkage,
        f.getName() + "_region_" + std::to_string(n), f.getParent());
    r->setCallingConv(llvm::CallingConv::PreserveNone);
    r->setVisibility(llvm::GlobalValue::HiddenVisibility);
    r->addFnAttr(llvm::Attribute::NoInline);
    r->addFnAttr(llvm::Attribute::NoUnwind);
    if (f.hasFnAttribute(llvm::Attribute::StrictFP))
      r->addFnAttr(llvm::Attribute::StrictFP);
    auto *e = llvm::BasicBlock::Create(c, "region.entry", r);
    llvm::IRBuilder<> eb(e);
    auto *bad = llvm::BasicBlock::Create(c, "invalid.edge", r);
    llvm::IRBuilder<> fail(bad);
    fail.CreateUnreachable();
    entries.push_back(eb.CreateSwitch(r->getArg(3), bad));
    regions.push_back(r);
  }
  llvm::SmallVector<llvm::BasicBlock *, 16> body;
  llvm::DenseMap<llvm::BasicBlock *, unsigned> ids;
  ids.reserve(f.size());
  for (auto &bb : f)
    if (&bb != wrapper) {
      ids[&bb] = body.size();
      body.push_back(&bb);
    }
  llvm::SmallVector<llvm::Value *, 6> start_args;
  if (ee)
    start_args = {cpu,
                  f.getArg(0),
                  frame,
                  b.getInt32(ids.lookup(original_entry)),
                  llvm::ConstantInt::get(b.getInt128Ty(), 0),
                  llvm::ConstantInt::get(b.getInt128Ty(), 0)};
  else
    start_args = {cpu, f.getArg(0), frame,
                  b.getInt32(ids.lookup(original_entry))};
  for (auto *value : values)
    start_args.push_back(llvm::Constant::getNullValue(value->getType()));
  auto *start =
      b.CreateCall(regions[groups.lookup(original_entry)], start_args);
  start->setCallingConv(llvm::CallingConv::PreserveNone);
  start->setTailCallKind(llvm::CallInst::TCK_NoTail);
  b.CreateRet(start); // The frame owner deliberately remains on the stack.
  llvm::DenseSet<llvm::BasicBlock *> entry_blocks;
  entry_blocks.insert(original_entry);
  for (auto *bb : body)
    for (auto *dest : llvm::successors(bb))
      if (groups.lookup(bb) != groups.lookup(dest))
        entry_blocks.insert(dest);
  for (auto *bb : body) {
    auto g = groups.lookup(bb);
    bb->removeFromParent();
    bb->insertInto(regions[g]);
    if (entry_blocks.contains(bb))
      entries[g]->addCase(b.getInt32(ids.lookup(bb)), bb);
  }
  // Reload captures once per region. All addresses refer to the retained
  // wrapper frame, never a region's temporary stack after a musttail transfer.
  llvm::DenseMap<llvm::Function *, unsigned> region_indices;
  region_indices.reserve(count);
  for (unsigned g = 0; g < count; ++g)
    region_indices[regions[g]] = g;
  for (unsigned n = 0; n < captures.size(); ++n) {
    // Visit each use once, rather than scanning the complete CPU use list for
    // every region or materializing every scratch pointer in every region.
    llvm::SmallVector<llvm::Use *, 16> uses;
    for (auto &use : captures[n]->uses())
      if (auto *i = llvm::dyn_cast<llvm::Instruction>(use.getUser()))
        if (i->getFunction() != &f)
          uses.push_back(&use);
    llvm::DenseMap<llvm::Function *, llvm::Value *> reloads;
    reloads.reserve(count);
    for (auto *use : uses) {
      auto *owner =
          llvm::cast<llvm::Instruction>(use->getUser())->getFunction();
      if (captures[n] == cpu || captures[n] == f.getArg(0)) {
        use->set(owner->getArg(captures[n] == cpu ? 0 : 1));
        continue;
      }
      auto value = reloads.lookup(owner);
      if (!value) {
        llvm::IRBuilder<> eb(entries[region_indices.lookup(owner)]);
        value =
            eb.CreateLoad(captures[n]->getType(),
                          eb.CreateStructGEP(frame_type, owner->getArg(2), n));
        if (ee && llvm::isa<llvm::AllocaInst>(captures[n]))
          llvm::cast<llvm::Instruction>(value)->setMetadata(
              "reemotion.region.disjoint", llvm::MDNode::get(c, {}));
        reloads[owner] = value;
      }
      use->set(value);
    }
  }
  for (auto *bb : body) {
    auto *terminator = bb->getTerminator();
    for (unsigned n = 0; n < terminator->getNumSuccessors(); ++n) {
      auto *dest = terminator->getSuccessor(n);
      if (dest->getParent() == bb->getParent())
        continue;
      auto *edge =
          llvm::BasicBlock::Create(c, "region.transfer", bb->getParent());
      llvm::IRBuilder<> eb(edge);
      auto *owner = bb->getParent();
      llvm::SmallVector<llvm::Value *, 6> args;
      if (ee)
        args = {owner->getArg(0),
                owner->getArg(1),
                owner->getArg(2),
                eb.getInt32(ids.lookup(dest)),
                llvm::ConstantInt::get(eb.getInt128Ty(), 0),
                llvm::ConstantInt::get(eb.getInt128Ty(), 0)};
      else
        args = {owner->getArg(0), owner->getArg(1), owner->getArg(2),
                eb.getInt32(ids.lookup(dest))};
      for (unsigned n = 0; n < values.size(); ++n)
        args.push_back(
            live_in[n].contains(groups.lookup(dest))
                ? static_cast<llvm::Value *>(owner->getArg(6 + n))
                : llvm::Constant::getNullValue(values[n]->getType()));
      auto *call = eb.CreateCall(regions[groups.lookup(dest)], args);
      call->setCallingConv(llvm::CallingConv::PreserveNone);
      call->setTailCallKind(llvm::CallInst::TCK_MustTail);
      eb.CreateRet(call);
      terminator->setSuccessor(n, edge);
    }
  }
  if (ee && optimize_regions) {
    // Forward selected SSA values through intervening regions too. A value's
    // defining block may be bypassed by another region entry, so repair uses
    // with the incoming argument rather than assuming original dominance.
    for (unsigned n = 0; n < values.size(); ++n) {
      auto *value = values[n];
      for (auto *region : regions) {
        auto *incoming = region->getArg(6 + n);
        if (value->getFunction() != region) {
          value->replaceUsesWithIf(incoming, [&](llvm::Use &use) {
            auto *i = llvm::dyn_cast<llvm::Instruction>(use.getUser());
            return i && i->getFunction() == region;
          });
          continue;
        }
        llvm::SSAUpdater ssa;
        ssa.Initialize(value->getType(), "region.value");
        ssa.AddAvailableValue(&region->getEntryBlock(), incoming);
        ssa.AddAvailableValue(value->getParent(), value);
        llvm::SmallVector<llvm::Use *, 16> uses;
        for (auto &use : value->uses())
          if (auto *i = llvm::dyn_cast<llvm::Instruction>(use.getUser());
              i && i->getFunction() == region)
            uses.push_back(&use);
        for (auto *use : uses)
          ssa.RewriteUseAfterInsertions(*use);
        for (auto &bb : *region)
          if (auto *ret = llvm::dyn_cast<llvm::ReturnInst>(bb.getTerminator()))
            if (auto *call = llvm::dyn_cast_or_null<llvm::CallInst>(
                    ret->getPrevNonDebugInstruction());
                call && call->isMustTailCall() &&
                live_in[n].contains(
                    region_indices.lookup(call->getCalledFunction())))
              call->setArgOperand(6 + n, ssa.GetValueAtEndOfBlock(&bb));
      }
    }
    if (auto *allocation = llvm::dyn_cast<llvm::AllocaInst>(cpu))
      for (auto *region : regions)
        if (region != regions[groups.lookup(original_entry)] &&
            local_context_candidate(*region)) {
          loops[region] = allocation->getAllocatedType();
          region->addFnAttr("reemotion.loop.context.candidate");
        }
    promote_region_gprs(regions, regions[groups.lookup(original_entry)]);
  }
  return {};
}
// Direct-link proven region entries, like a native basic-block link. The shared
// dispatcher remains for unknown/multiple-entry paths. Bound construction and
// code growth; do not clone a whole large region for each of its entry keys.
void specialize_region_entries(llvm::Module &m) {
  using Key = std::pair<llvm::Function *, std::uint32_t>;
  std::map<Key, llvm::Function *> cache;
  llvm::SmallVector<llvm::CallInst *, 128> work;
  auto enqueue = [&](llvm::Function &f) {
    for (auto &bb : f)
      for (auto &i : bb)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
          if (auto *target = call->getCalledFunction();
              target && target->getName().starts_with("reemotion_lowered_m") &&
              target->getName().contains("_region_") &&
              !target->getName().contains("_entry_") && call->arg_size() >= 6 &&
              llvm::isa<llvm::ConstantInt>(call->getArgOperand(3)))
            work.push_back(call);
  };
  for (auto &f : m)
    if (!f.isDeclaration())
      enqueue(f);
  unsigned added = 0, clones = 0;
  for (std::size_t index = 0; index < work.size(); ++index) {
    auto *call = work[index];
    auto *target = call->getCalledFunction();
    auto *value = llvm::cast<llvm::ConstantInt>(call->getArgOperand(3));
    const Key key{target, std::uint32_t(value->getZExtValue())};
    if (auto it = cache.find(key); it != cache.end()) {
      if (it->second)
        call->setCalledFunction(it->second);
      continue;
    }
    cache[key] = nullptr;
    if (target->isDeclaration() || clones >= 16384 || added >= 1000000)
      continue;
    auto *dispatch = llvm::dyn_cast<llvm::SwitchInst>(
        target->getEntryBlock().getTerminator());
    if (!dispatch || dispatch->getCondition() != target->getArg(3))
      continue;
    const auto entry = dispatch->findCaseValue(value);
    if (entry == dispatch->case_default())
      continue;
    auto *start = entry->getCaseSuccessor();
    llvm::SmallVector<llvm::BasicBlock *, 16> blocks{start};
    llvm::DenseSet<llvm::BasicBlock *> selected{start};
    unsigned size = target->getEntryBlock().size() - 1;
    bool suitable = true;
    for (unsigned at = 0; at < blocks.size() && suitable; ++at) {
      auto *bb = blocks[at];
      size += bb->size();
      if (bb == &target->getEntryBlock() || blocks.size() > 96 || size > 1024) {
        suitable = false;
        break;
      }
      for (auto *next : llvm::successors(bb))
        if (selected.insert(next).second)
          blocks.push_back(next);
    }
    if (!suitable)
      continue;
    // Non-entry dependencies must be contained in the reachable subset.
    // Reject hidden cross-entry values instead of manufacturing undef state.
    for (auto *bb : blocks)
      for (auto &i : *bb) {
        if (llvm::isa<llvm::PHINode>(i))
          continue;
        for (auto &op : i.operands())
          if (auto *definition = llvm::dyn_cast<llvm::Instruction>(op))
            if (definition->getParent() != &target->getEntryBlock() &&
                !selected.contains(definition->getParent()))
              suitable = false;
      }
    if (!suitable)
      continue;
    auto *copy = llvm::Function::Create(
        target->getFunctionType(), llvm::GlobalValue::ExternalLinkage,
        target->getName() + "_entry_" + std::to_string(key.second), m);
    copy->copyAttributesFrom(target);
    copy->removeFnAttr(llvm::Attribute::NoInline);
    copy->addFnAttr(llvm::Attribute::InlineHint);
    copy->setVisibility(llvm::GlobalValue::HiddenVisibility);
    llvm::ValueToValueMapTy map;
    for (unsigned n = 0; n < target->arg_size(); ++n)
      map[target->getArg(n)] =
          n == 3 ? static_cast<llvm::Value *>(value) : copy->getArg(n);
    auto *head = llvm::BasicBlock::Create(m.getContext(), "entry", copy);
    map[&target->getEntryBlock()] = head;
    for (auto &i : target->getEntryBlock())
      if (!i.isTerminator()) {
        auto *instruction = i.clone();
        instruction->insertInto(head, head->end());
        map[&i] = instruction;
      }
    for (auto *bb : blocks)
      map[bb] = llvm::CloneBasicBlock(bb, map, "", copy);
    llvm::IRBuilder<> builder(head);
    builder.CreateBr(llvm::cast<llvm::BasicBlock>(map[start]));
    for (auto &bb : *copy)
      for (auto &i : bb) {
        if (auto *phi = llvm::dyn_cast<llvm::PHINode>(&i)) {
          // Replacing the entry switch leaves exactly one head -> start edge.
          // Other selected blocks no longer have the head as a predecessor;
          // repeated switch edges to start likewise become one PHI incoming.
          bool head_incoming = false;
          for (unsigned n = phi->getNumIncomingValues(); n-- > 0;)
            if (!map.count(phi->getIncomingBlock(n)) ||
                (phi->getIncomingBlock(n) == &target->getEntryBlock() &&
                 (&bb != map[start] || std::exchange(head_incoming, true))))
              phi->removeIncomingValue(n, false);
        }
        llvm::RemapInstruction(&i, map,
                               llvm::RF_NoModuleLevelChanges |
                                   llvm::RF_IgnoreMissingLocals);
      }
    cache[key] = copy;
    call->setCalledFunction(copy);
    ++clones;
    added += size;
    enqueue(*copy);
  }
}
} // namespace
Result<void, LoweringError> partition_guest_functions(llvm::Module &m,
                                                      bool optimize_regions) {
  llvm::SmallVector<llvm::Function *, 8> functions;
  llvm::DenseMap<llvm::Function *, llvm::Type *> loops;
  for (auto &f : m)
    if (!f.isDeclaration() &&
        (f.getName().starts_with("reemotion_lowered_m") ||
         f.getName().starts_with("reemotion_iop_m")) &&
        !f.getName().contains("_region_"))
      functions.push_back(&f);
  for (auto *f : functions) {
    auto r = partition(*f, optimize_regions, loops);
    if (!r)
      return r;
  }
  if (optimize_regions) {
    specialize_region_entries(m);
    // Only localize the bounded, single-entry loop bodies. The shared recovery
    // dispatcher retains the owner's record, avoiding copies on every generic
    // region entry and duplicate scalarization of a cold initialization path.
    for (auto &f : m)
      if (f.hasFnAttribute("reemotion.loop.context.candidate") &&
          f.getName().contains("_entry_") && has_cycle(f))
        if (auto *type =
                loops.lookup(m.getFunction(f.getName().split("_entry_").first)))
          localize_loop_context(f, type);
    annotate_private_context_calls(m);
  }
  return {};
}
} // namespace reemotion::aot::detail
