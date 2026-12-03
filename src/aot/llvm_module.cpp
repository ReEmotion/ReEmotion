#include "llvm_module.hpp"
#include "native_memory_scopes.hpp"
#include "passes/pipeline.hpp"
#include "reemotion/ir/static_tlb.hpp"
#include <llvm/ADT/DenseSet.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/SROA.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Transforms/Utils/Mem2Reg.h>
#include <vector>

namespace reemotion::aot::detail {
namespace {
bool guest_definition(const llvm::GlobalValue *value) {
  // These namespaces are assigned by our EE/VU generators, not inferred guest
  // function boundaries. Other definitions belong to the compiled C seed.
  const auto name = value->getName();
  return name.starts_with("reemotion_lowered_m") ||
         (name.starts_with("reemotion_vu0_m") ||
          name.starts_with("reemotion_vu1_m")) ||
         name.starts_with("reemotion_iop_m") ||
         name.starts_with("reemotion_image_m") ||
         name.starts_with("reemotion_mapping_m") ||
         name.starts_with("reemotion_code_block_m");
}
Result<void, LoweringError> verify(const llvm::Module &module) {
  std::string error;
  llvm::raw_string_ostream out(error);
  if (llvm::verifyModule(module, &out))
    return failure(
        LoweringError{LoweringErrorKind::llvm_verification, 0, error});
  return {};
}
Result<void, LoweringError> optimize(llvm::Module &module,
                                     llvm::TargetMachine &target,
                                     LlvmOptimization mode,
                                     bool prelink = false) {
  auto checked = verify(module);
  if (!checked)
    return checked;
  if (mode == LlvmOptimization::o2 || mode == LlvmOptimization::o3)
    annotate_native_memory_scopes(module);
  llvm::LoopAnalysisManager loops;
  llvm::FunctionAnalysisManager functions;
  llvm::CGSCCAnalysisManager calls;
  llvm::ModuleAnalysisManager modules;
  llvm::PassBuilder passes(&target);
  passes.registerLoopAnalyses(loops);
  passes.registerFunctionAnalyses(functions);
  passes.registerCGSCCAnalyses(calls);
  passes.registerModuleAnalyses(modules);
  passes.crossRegisterProxies(loops, functions, calls, modules);
  llvm::ModulePassManager pipeline;
  pipeline.addPass(llvm::GlobalDCEPass());
  if (mode == LlvmOptimization::ssa) {
    llvm::FunctionPassManager ssa;
    ssa.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
    ssa.addPass(llvm::PromotePass());
    ssa.addPass(llvm::InstCombinePass());
    ssa.addPass(llvm::SimplifyCFGPass());
    pipeline.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(ssa)));
  } else if (mode == LlvmOptimization::o2 || mode == LlvmOptimization::o3)
    pipeline.addPass(
        prelink
            ? passes.buildThinLTOPreLinkDefaultPipeline(
                  mode == LlvmOptimization::o3 ? llvm::OptimizationLevel::O3
                                               : llvm::OptimizationLevel::O2)
            : passes.buildPerModuleDefaultPipeline(
                  mode == LlvmOptimization::o3 ? llvm::OptimizationLevel::O3
                                               : llvm::OptimizationLevel::O2));
  pipeline.run(module, modules);
  if (!prelink &&
      (mode == LlvmOptimization::o2 || mode == LlvmOptimization::o3)) {
    auto result = run_ee_vector_call_pass(module);
    if (!result)
      return result;
  }
  return verify(module);
}
void prune_declarations(llvm::Module &module) {
  for (auto it = module.begin(); it != module.end();) {
    auto &function = *it++;
    if (function.isDeclaration() && function.use_empty())
      function.eraseFromParent();
  }
  for (auto it = module.global_begin(); it != module.global_end();) {
    auto &global = *it++;
    if (global.isDeclaration() && global.use_empty())
      global.eraseFromParent();
  }
}
} // namespace
Result<void, LoweringError> add_ee_images(llvm::Module &into,
                                          const ir::Module &startup,
                                          const LoweringOptions &options,
                                          std::span<const ir::Module> images) {
  if (images.empty())
    return {};
  if (images.size() >= 4096)
    return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                 "Excessive EE image count"});
  auto mapping = ir::analyze_static_tlb(startup);
  if (!mapping)
    return failure(LoweringError{LoweringErrorKind::unsupported,
                                 mapping.error().guest_pc,
                                 mapping.error().message});
  llvm::DenseSet<std::uint64_t> ids, sources;
  ids.reserve(images.size() + 1);
  sources.reserve(images.size() + 1);
  ids.insert(startup.id);
  sources.insert(startup.image.id);
  for (const auto &image : images) {
    if (!ids.insert(image.id).second ||
        !sources.insert(image.image.id).second ||
        (!options.fp_profile &&
         image.semantic_profile_id != startup.semantic_profile_id) ||
        image.timing_profile_id != startup.timing_profile_id)
      return failure(LoweringError{
          LoweringErrorKind::invalid_ir, image.entry_pc,
          "Duplicate EE image identity or incompatible profiles"});
    const ir::ProfileBindings bindings{image.id, image.semantic_profile_id,
                                       image.timing_profile_id, image.image.id};
    auto valid = ir::verify_module(image, bindings);
    if (!valid)
      return failure(LoweringError{LoweringErrorKind::invalid_ir,
                                   image.entry_pc, valid.error().message});
    if (!image.has_entry) {
      if (!image.instructions.empty())
        return failure(
            LoweringError{LoweringErrorKind::invalid_ir, 0,
                          "An executable overlay requires an explicit entry"});
      continue;
    }
    llvm::LLVMContext context;
    auto raw = lower_ee_raw(image, context, options, bindings, &*mapping);
    if (!raw)
      return failure(raw.error());
    // Only the first image installs guest bytes. Keep overlay executable
    // descriptors and callback capability, never append its initialization
    // regions/dependencies to the startup image or infer cross-image roots.
    if (auto *entries = (*raw)->getNamedMetadata("reemotion.thread.entries")) {
      auto *callbacks =
          (*raw)->getOrInsertNamedMetadata("reemotion.overlay.thread.entries");
      for (auto *entry : entries->operands())
        callbacks->addOperand(entry);
    }
    for (auto it = (*raw)->named_metadata_begin();
         it != (*raw)->named_metadata_end();) {
      auto &metadata = *it++;
      if (metadata.getName().starts_with("reemotion.") &&
          metadata.getName() != "reemotion.ee.package" &&
          metadata.getName() != "reemotion.overlay.thread.entries")
        (*raw)->eraseNamedMetadata(&metadata);
    }
    auto merged = combine_guest_domain(into, std::move(*raw));
    if (!merged)
      return failure(LoweringError{LoweringErrorKind::llvm_verification,
                                   image.entry_pc, merged.error().message});
  }
  return {};
}
Result<void, LoweringError> optimize_module(llvm::Module &m,
                                            llvm::TargetMachine &t,
                                            LlvmOptimization mode,
                                            bool prelink) {
  return optimize(m, t, mode, prelink);
}
Result<std::unique_ptr<llvm::Module>, LoweringError>
finish_llvm_module(llvm::Module &raw, llvm::TargetMachine &target,
                   const LoweringOptions &options) {
  if (options.module_output != LlvmModuleOutput::combined &&
      options.module_output != LlvmModuleOutput::aot &&
      options.module_output != LlvmModuleOutput::stub)
    return failure(LoweringError{LoweringErrorKind::unsupported, 0,
                                 "Unknown LLVM module output"});
  if (options.optimization != LlvmOptimization::none &&
      options.optimization != LlvmOptimization::ssa &&
      options.optimization != LlvmOptimization::o2 &&
      options.optimization != LlvmOptimization::o3)
    return failure(LoweringError{LoweringErrorKind::unsupported, 0,
                                 "Unknown LLVM optimization mode"});
  if (options.optimization == LlvmOptimization::o2 ||
      options.optimization == LlvmOptimization::o3) {
    auto fast_path = run_ee_quota_fast_path_pass(raw);
    if (!fast_path)
      return failure(fast_path.error());
  }
  if (options.optimization != LlvmOptimization::none) {
    auto integer = run_ee_integer_specialization_pass(raw);
    if (!integer)
      return failure(integer.error());
    auto specialized = run_ee_memory_specialization_pass(raw);
    if (!specialized)
      return failure(specialized.error());
  }
  auto valid = run_ee_syscall_specialization_pass(raw);
  if (!valid)
    return failure(valid.error());
  valid = run_ee_code_guard_pass(
      raw, options.optimization == LlvmOptimization::o2 ||
               options.optimization == LlvmOptimization::o3);
  if (!valid)
    return failure(valid.error());
  valid = run_ee_quota_pass(raw);
  if (!valid)
    return failure(valid.error());
  valid = run_iop_quota_pass(raw);
  if (!valid)
    return failure(valid.error());
  valid = verify(raw);
  if (!valid)
    return failure(valid.error());
  std::vector<std::pair<llvm::StructType *, std::string>> type_names;
  for (auto *type : raw.getIdentifiedStructTypes())
    if (type->hasName())
      type_names.emplace_back(type, type->getName().str());
  llvm::ValueToValueMapTy aot_map, stub_map;
  auto aot = llvm::CloneModule(raw, aot_map, guest_definition);
  auto stub = llvm::CloneModule(raw, stub_map, [](const auto *value) {
    return !guest_definition(value);
  });
  // Both halves are freestanding package code. A mismatched no-builtins policy
  // blocks LLVM's ordinary cross-module inlining, even for trivial helpers.
  // Keep the policy consistent without forcing any inline decision.
  for (auto *module : {aot.get(), stub.get()})
    for (auto &function : *module)
      if (!function.isDeclaration())
        function.addFnAttr("no-builtins");
  for (auto it = stub->named_metadata_begin();
       it != stub->named_metadata_end();) {
    auto &metadata = *it++;
    if (metadata.getName() != "reemotion.stub.template")
      stub->eraseNamedMetadata(&metadata);
  }
  // Only explicit AOT references export seed definitions. Private numeric
  // routines remain internal; unused seed entry points can be eliminated.
  for (auto &function : *aot) {
    if (!function.isDeclaration() || function.isIntrinsic())
      continue;
    auto *implementation = stub->getFunction(function.getName());
    if (!implementation || implementation->isDeclaration())
      continue;
    function.setLinkage(llvm::GlobalValue::ExternalLinkage);
    function.setAttributes({});
    for (auto *user : function.users())
      if (auto *call = llvm::dyn_cast<llvm::CallBase>(user)) {
        const auto facts = call->getAttributes();
        call->setAttributes({});
        if (options.profiling) {
          for (const char *key :
               {"reemotion.memory.pc", "reemotion.memory.width",
                "reemotion.memory.write", "reemotion.memory.constant"})
            if (facts.hasFnAttr(key))
              call->addFnAttr(facts.getFnAttr(key));
          if (facts.hasParamAttr(3, "reemotion.memory.address"))
            call->addParamAttr(
                3, facts.getParamAttr(3, "reemotion.memory.address"));
        }
      }
    if (!function.use_empty())
      implementation->setLinkage(llvm::GlobalValue::ExternalLinkage);
  }
  prune_declarations(*aot);
  prune_declarations(*stub);
  valid = partition_guest_functions(*aot, options.optimization !=
                                              LlvmOptimization::none);
  if (!valid)
    return failure(valid.error());
  // Helpers are genuinely absent here, including during O3. No post-optimized
  // body hiding or unproven memory/alias promises replace this boundary.
  if (options.module_output == LlvmModuleOutput::aot) {
    valid = optimize(*aot, target, options.optimization);
    if (!valid)
      return failure(valid.error());
  }
  std::unique_ptr<llvm::Module> output;
  if (options.module_output == LlvmModuleOutput::aot)
    output = std::move(aot);
  else if (options.module_output == LlvmModuleOutput::stub) {
    valid = optimize(*stub, target, options.optimization);
    if (!valid)
      return failure(valid.error());
    output = std::move(stub);
  } else {
    if (llvm::Linker::linkModules(*aot, std::move(stub)))
      return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                   "Cannot merge AOT and stub Modules"});
    for (auto &function : *aot)
      if (!function.isDeclaration() && !guest_definition(&function))
        function.setLinkage(llvm::GlobalValue::InternalLinkage);
    valid = optimize(*aot, target, options.optimization);
    if (!valid)
      return failure(valid.error());
    output = std::move(aot);
  }
  if (options.profiling) {
    valid =
        run_profiling_pass(*output, options.profiling_accesses,
                           options.profiling_points, options.profiling_helpers);
    if (!valid)
      return failure(valid.error());
  }
  prune_declarations(*output);
  // Linking clones in one LLVMContext can clear shared identified-type names.
  // Restore their original display names; layouts and type identity are intact.
  for (const auto &[type, name] : type_names)
    if (!type->hasName())
      type->setName(name);
  const char *view = options.module_output == LlvmModuleOutput::aot ? "aot"
                     : options.module_output == LlvmModuleOutput::stub
                         ? "stub"
                         : "combined";
  output->setModuleIdentifier(raw.getModuleIdentifier() + "." + view);
  if (auto *metadata = output->getNamedMetadata("reemotion.llvm_view"))
    output->eraseNamedMetadata(metadata);
  output->getOrInsertNamedMetadata("reemotion.llvm_view")
      ->addOperand(llvm::MDNode::get(
          raw.getContext(), llvm::MDString::get(raw.getContext(), view)));
  valid = verify(*output);
  if (!valid)
    return failure(valid.error());
  return output;
}
} // namespace reemotion::aot::detail
