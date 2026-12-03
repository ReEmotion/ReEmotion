#include "host_target.hpp"
#include "llvm_module.hpp"
#include "package_memory.bc.h"
#include "parallel_tasks.hpp"
#include "passes/pipeline.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/support/logger.hpp"
#include "template/stub_template.hpp"
#include <chrono>
#include <limits>
#include <llvm/ADT/DenseSet.h>
#include <llvm/Analysis/ModuleSummaryAnalysis.h>
#include <llvm/Analysis/ProfileSummaryInfo.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/DiagnosticInfo.h>
#include <llvm/IR/DiagnosticPrinter.h>
#include <llvm/IR/Verifier.h>
#include <llvm/LTO/LTO.h>
#include <llvm/LTO/LTOBackend.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

namespace reemotion::aot {
namespace {
using Object = std::vector<std::byte>;
struct UnitOutput {
  std::string error;
  CodegenErrorKind kind = CodegenErrorKind::llvm;
  std::unique_ptr<llvm::MemoryBuffer> bitcode;
  llvm::SmallVector<char, 0> object;
  Object final_ir;
  void fail(std::string message) {
    if (error.empty())
      error = std::move(message);
  }
};
// Reuse LLVM's in-process backend protocol and its pool, with task-owned
// diagnostics/results. LTO owns the shared input/index until wait() returns.
class ParallelBackend final : public llvm::lto::ThinBackendProc {
  llvm::AddStreamFn stream;
  std::vector<UnitOutput> &output;

public:
  ParallelBackend(
      const llvm::lto::Config &conf, llvm::ModuleSummaryIndex &index,
      const llvm::DenseMap<llvm::StringRef, llvm::GVSummaryMapTy> &defined,
      llvm::AddStreamFn add, std::vector<UnitOutput> &results,
      std::uint32_t threads)
      : ThinBackendProc(conf, index, defined, nullptr, false,
                        detail::worker_strategy(threads)),
        stream(std::move(add)), output(results) {}
  llvm::Error start(
      std::uint32_t task, llvm::BitcodeModule bc,
      const llvm::FunctionImporter::ImportMapTy &imports,
      const llvm::FunctionImporter::ExportSetTy &,
      const std::map<llvm::GlobalValue::GUID, llvm::GlobalValue::LinkageTypes>
          &,
      llvm::MapVector<llvm::StringRef, llvm::BitcodeModule> &modules) override {
    BackendThreadPool.async([this, task, bc, imports, &modules]() mutable {
      auto &slot = output[task];
      detail::TaskDiagnosticScope diagnostics(slot.error);
      const auto begin = std::chrono::steady_clock::now();
      llvm::LLVMContext context;
      context.setDiagnosticHandlerCallBack(
          [](const llvm::DiagnosticInfo *d, void *) {
            detail::task_diagnostic(*d);
          });
      auto module = bc.parseModule(context);
      if (!module) {
        slot.fail(llvm::toString(module.takeError()));
        return;
      }
      auto it = ModuleToDefinedGVSummaries.find(bc.getModuleIdentifier());
      if (it == ModuleToDefinedGVSummaries.end()) {
        slot.fail("Missing ThinLTO module summary");
        return;
      }
      if (auto result = llvm::lto::thinBackend(
              Conf, task, stream, **module, CombinedIndex, imports, it->second,
              &modules, Conf.CodeGenOnly))
        slot.fail(llvm::toString(std::move(result)));
      support::log(support::LogLevel::debug, "aot",
                   "ThinLTO unit complete; task={} elapsed_ms={}", task,
                   std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - begin)
                       .count());
    });
    return llvm::Error::success();
  }
};
} // namespace
Result<void, CodegenError>
detail::combine_guest_domain(llvm::Module &into,
                             std::unique_ptr<llvm::Module> source) {
  // Domain builders start from the same C seed. Only generated definitions
  // cross this boundary; helpers are supplied once by the EE seed.
  auto guest = [](const llvm::GlobalValue *v) {
    auto n = v->getName();
    return n.starts_with("reemotion_lowered_m") ||
           n.starts_with("reemotion_mapping_m") ||
           n.starts_with("reemotion_code_block_m") ||
           n.starts_with("reemotion_map_specialized_m") ||
           n.starts_with("reemotion_stub_guest_read_static_v1_m") ||
           n.starts_with("reemotion_stub_guest_write_static_v1_m") ||
           n.starts_with("reemotion_stub_read_static_v1_m") ||
           n.starts_with("reemotion_stub_write_static_v1_m") ||
           n.starts_with("reemotion_iop_m") ||
           (n.starts_with("reemotion_vu0_m") ||
            n.starts_with("reemotion_vu1_m"));
  };
  llvm::ValueToValueMapTy map;
  auto selected = llvm::CloneModule(*source, map, guest);
  for (auto &f : *selected)
    if (f.isDeclaration()) {
      f.setLinkage(llvm::GlobalValue::ExternalLinkage);
      if (!f.use_empty())
        if (auto *definition = into.getFunction(f.getName());
            definition && !definition->isDeclaration())
          definition->setLinkage(llvm::GlobalValue::ExternalLinkage);
    }
  llvm::SmallVector<char, 0> bytes;
  llvm::raw_svector_ostream out(bytes);
  llvm::WriteBitcodeToFile(*selected, out);
  auto parsed = llvm::parseBitcodeFile(
      llvm::MemoryBufferRef(llvm::StringRef(bytes.data(), bytes.size()),
                            "domain"),
      into.getContext());
  if (!parsed)
    return failure(CodegenError{CodegenErrorKind::llvm, 0,
                                llvm::toString(parsed.takeError())});
  if (llvm::Linker::linkModules(into, std::move(*parsed)))
    return failure(CodegenError{CodegenErrorKind::llvm, 0,
                                "Cannot combine guest domain definitions"});
  return {};
}
// Share every preparation/import/optimization step between object emission and
// final-IR inspection. The latter exits at LLVM's post-opt hook, before
// codegen.
static Result<std::vector<Object>, CodegenError>
compile_units(const ir::Module &source, const LoweringOptions &options,
              const ir::ProfileBindings &bindings,
              std::span<const ps2::VuBlock> vu,
              std::span<const iop::Module> iop, bool emit_ir,
              std::span<const ir::Module> additional_ee) {
  auto failure_text = [](std::string text, uint32_t pc = 0,
                         CodegenErrorKind kind = CodegenErrorKind::llvm)
      -> Result<std::vector<Object>, CodegenError> {
    return failure(CodegenError{kind, pc, std::move(text)});
  };
  if (options.module_output != LlvmModuleOutput::combined)
    return failure_text("ThinLTO emission requires combined AOT/stub IR", 0,
                        CodegenErrorKind::lowering);
  if (options.optimization != LlvmOptimization::none &&
      options.optimization != LlvmOptimization::ssa &&
      options.optimization != LlvmOptimization::o2 &&
      options.optimization != LlvmOptimization::o3)
    return failure_text("Unknown LLVM optimization mode", 0,
                        CodegenErrorKind::lowering);
  auto phase_start = std::chrono::steady_clock::now();
  auto phase_done = [&](const char *name) {
    auto now = std::chrono::steady_clock::now();
    support::log(
        support::LogLevel::info, "aot", "{} completed; elapsed_ms={}", name,
        std::chrono::duration_cast<std::chrono::milliseconds>(now - phase_start)
            .count());
    phase_start = now;
  };
  auto target = detail::create_host_target(options.target);
  if (!target)
    return failure_text(target.error().message, 0, CodegenErrorKind::target);
  llvm::LLVMContext context;
  auto raw = detail::lower_ee_raw(source, context, options, bindings);
  if (!raw)
    return failure_text(raw.error().message, raw.error().guest_pc,
                        CodegenErrorKind::lowering);
  auto ee = detail::add_ee_images(**raw, source, options, additional_ee);
  if (!ee)
    return failure_text(ee.error().message, ee.error().guest_pc,
                        CodegenErrorKind::lowering);
  for (auto &f : **raw)
    if (!f.isDeclaration())
      f.setLinkage(llvm::GlobalValue::ExternalLinkage);
  if (!vu.empty()) {
    llvm::LLVMContext vc;
    auto m = detail::lower_vu_raw(source.id, vu, vc, **target);
    if (!m)
      return failure_text(m.error().message, m.error().guest_pc,
                          CodegenErrorKind::lowering);
    auto merged = detail::combine_guest_domain(**raw, std::move(*m));
    if (!merged)
      return failure(merged.error());
  }
  llvm::DenseSet<uint64_t> ids;
  ids.reserve(iop.size());
  for (const auto &input : iop) {
    if (!ids.insert(input.id).second)
      return failure_text("Duplicate IOP module identity", 0,
                          CodegenErrorKind::lowering);
    llvm::LLVMContext ic;
    auto m = detail::lower_iop_raw(input, ic, options);
    if (!m)
      return failure_text(m.error().message, m.error().guest_pc,
                          CodegenErrorKind::lowering);
    auto merged = detail::combine_guest_domain(**raw, std::move(*m));
    if (!merged)
      return failure(merged.error());
  }
  phase_done("Raw domain lowering");
  if (options.optimization == LlvmOptimization::o2 ||
      options.optimization == LlvmOptimization::o3) {
    auto fast_path = detail::run_ee_quota_fast_path_pass(**raw);
    if (!fast_path)
      return failure_text(fast_path.error().message, fast_path.error().guest_pc,
                          CodegenErrorKind::lowering);
  }
  if (options.optimization != LlvmOptimization::none) {
    auto integer = detail::run_ee_integer_specialization_pass(**raw);
    if (!integer)
      return failure_text(integer.error().message, integer.error().guest_pc,
                          CodegenErrorKind::lowering);
    auto specialized = detail::run_ee_memory_specialization_pass(**raw);
    if (!specialized)
      return failure_text(specialized.error().message,
                          specialized.error().guest_pc,
                          CodegenErrorKind::lowering);
  }
  // Required semantic passes run once on the complete CFG, before partitioning.
  auto semantic = detail::run_ee_syscall_specialization_pass(**raw);
  if (!semantic)
    return failure_text(semantic.error().message, semantic.error().guest_pc,
                        CodegenErrorKind::lowering);
  semantic = detail::run_ee_code_guard_pass(
      **raw, options.optimization == LlvmOptimization::o2 ||
                 options.optimization == LlvmOptimization::o3);
  if (!semantic)
    return failure_text(semantic.error().message, semantic.error().guest_pc,
                        CodegenErrorKind::lowering);
  semantic = detail::run_ee_quota_pass(**raw);
  if (!semantic)
    return failure_text(semantic.error().message, semantic.error().guest_pc,
                        CodegenErrorKind::lowering);
  semantic = detail::run_iop_quota_pass(**raw);
  if (!semantic)
    return failure_text(semantic.error().message, semantic.error().guest_pc,
                        CodegenErrorKind::lowering);
  semantic = detail::partition_guest_functions(
      **raw, options.optimization != LlvmOptimization::none);
  if (!semantic)
    return failure_text(semantic.error().message, semantic.error().guest_pc,
                        CodegenErrorKind::lowering);
  phase_done("Semantic passes and partitioning");
  auto buffer = llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(reemotion_package_memory),
                      reemotion_package_memory_len),
      "package-memory", false);
  auto memory = llvm::parseBitcodeFile(buffer->getMemBufferRef(), context);
  if (!memory)
    return failure_text(llvm::toString(memory.takeError()));
  std::string error;
  if (!detail::bind_stub_template(**memory, (*raw)->getTargetTriple(),
                                  (*raw)->getDataLayout(), error))
    return failure_text(error);
  if (llvm::Linker::linkModules(**raw, std::move(*memory)))
    return failure_text("Cannot add freestanding memory support");
  // Remove seed APIs not reachable from this package before exporting helper
  // definitions between units. Otherwise merely retaining the whole C seed
  // would turn unused VU/HLE entrypoints into mandatory Runtime imports.
  for (auto &f : **raw)
    if (!f.isDeclaration() && !f.getName().starts_with("reemotion_lowered_m") &&
        !f.getName().starts_with("reemotion_iop_m") &&
        !(f.getName().starts_with("reemotion_vu0_m") ||
          f.getName().starts_with("reemotion_vu1_m")) &&
        f.getName() != "memcpy" && f.getName() != "memmove" &&
        f.getName() != "memset")
      f.setLinkage(llvm::GlobalValue::InternalLinkage);
  auto pruned =
      detail::optimize_module(**raw, **target, LlvmOptimization::none);
  if (!pruned)
    return failure_text(pruned.error().message);
  // A single prevailing definition owns every helper/global. Private symbols
  // become package-hidden so another ThinLTO unit can reference/import them.
  for (auto &g : (*raw)->globals())
    if (!g.isDeclaration()) {
      g.setLinkage(llvm::GlobalValue::ExternalLinkage);
      g.setVisibility(llvm::GlobalValue::HiddenVisibility);
    }
  std::vector<std::string> roots;
  llvm::DenseSet<const llvm::GlobalValue *> root_values;
  root_values.reserve((*raw)->size());
  for (auto &f : **raw)
    if (!f.isDeclaration()) {
      f.setLinkage(llvm::GlobalValue::ExternalLinkage);
      f.setVisibility(llvm::GlobalValue::HiddenVisibility);
      f.removeFnAttr(llvm::Attribute::UWTable);
      f.addFnAttr(llvm::Attribute::NoUnwind);
      f.addFnAttr("no-builtins");
      if (f.getName().starts_with("reemotion_lowered_m") ||
          f.getName().starts_with("reemotion_iop_m") ||
          (f.getName().starts_with("reemotion_vu0_m") ||
           f.getName().starts_with("reemotion_vu1_m"))) {
        // Proven small entry bodies are private importable helpers. Exporting
        // every clone as a root prevents DCE and creates hundreds of tiny
        // units.
        if (!(f.getName().contains("_region_") &&
              f.getName().contains("_entry_"))) {
          roots.push_back(f.getName().str());
          root_values.insert(&f);
        }
      }
    }
  // Group bounded functions without rebuilding a giant function. A unit can
  // share imported helpers across sixteen related regions instead of copying
  // the same helper body into a separate backend for every small region.
  llvm::MapVector<llvm::StringRef,
                  llvm::SmallVector<const llvm::GlobalValue *, 16>>
      domains;
  for (const auto &name : roots) {
    auto *f = (*raw)->getFunction(name);
    auto domain = f->getName().split("_region_").first;
    if ((domain.starts_with("reemotion_vu0_m") ||
         domain.starts_with("reemotion_vu1_m")))
      domain = domain.split("_b").first;
    domains[domain].push_back(f);
  }
  std::vector<llvm::SmallVector<const llvm::GlobalValue *, 16>> units;
  for (const auto &[domain, values] : domains)
    for (size_t n = 0; n < values.size(); n += 16) {
      const auto length = std::min<size_t>(16, values.size() - n);
      units.emplace_back(values.begin() + n, values.begin() + n + length);
    }
  // The required passes have already consumed per-instruction proof facts.
  // Retain only packaging facts; cloning the full analysis inventory into
  // every ThinLTO unit is both unnecessary and quadratic on large SDK images.
  for (auto it = (*raw)->named_metadata_begin();
       it != (*raw)->named_metadata_end();) {
    auto &md = *it++;
    auto name = md.getName();
    if (name.starts_with("reemotion.") && name != "reemotion.module" &&
        name != "reemotion.regions" && name != "reemotion.features" &&
        name != "reemotion.mapping" && name != "reemotion.dependencies" &&
        name != "reemotion.thread.entries" && name != "reemotion.vu.package" &&
        name != "reemotion.iop.package" && name != "reemotion.ee.package")
      (*raw)->eraseNamedMetadata(&md);
  }
  for (auto &f : **raw)
    for (auto &bb : f)
      for (auto &i : bb) {
        i.setMetadata("reemotion.atom", nullptr);
        i.setMetadata("reemotion.gpr.effects", nullptr);
      }
  support::log(support::LogLevel::info, "aot",
               "Partitioned compilation; functions={} guest_units={}",
               roots.size(), units.size());
  if (units.size() >= std::numeric_limits<std::uint32_t>::max())
    return failure_text("Too many compilation units");
  const std::uint32_t unit_count = static_cast<std::uint32_t>(units.size() + 1);
  const std::uint32_t threads =
      detail::compilation_threads(options.threads, unit_count);
  support::log(support::LogLevel::info, "aot",
               "Compiler parallelism; requested={} actual={}", options.threads,
               threads);
  std::vector<UnitOutput> prepared_units(unit_count);
  {
    detail::BoundedTasks workers(threads);
    for (std::uint32_t unit = 0; unit < unit_count; ++unit) {
      workers.submit([&, unit] {
        llvm::DenseSet<const llvm::GlobalValue *> selected;
        selected.reserve(16);
        if (unit)
          for (auto *value : units[unit - 1])
            selected.insert(value);
        llvm::ValueToValueMapTy values;
        auto m =
            llvm::CloneModule(**raw, values, [&](const llvm::GlobalValue *v) {
              if (unit == 0)
                return !root_values.contains(v);
              return selected.contains(v);
            });
        for (auto &f : *m)
          if (f.isDeclaration() && !f.isIntrinsic())
            f.setLinkage(llvm::GlobalValue::ExternalLinkage);
        if (unit != 0) {
          for (auto it = m->named_metadata_begin();
               it != m->named_metadata_end();) {
            auto &node = *it++;
            m->eraseNamedMetadata(&node);
          }
        }
        if (unit == 0) {
          llvm::SmallVector<llvm::GlobalValue *, 8> payloads, code;
          for (auto &g : m->globals())
            if (!g.isDeclaration()) {
              if (g.getName().starts_with("reemotion_image_m"))
                payloads.push_back(&g);
              if (g.getName().starts_with("reemotion_code_block_m"))
                code.push_back(&g);
            }
          llvm::appendToUsed(*m, payloads);
          // Compiler retention is enough: the self-linker includes all data.
          // llvm.used would emit GNU_RETAIN/OSABI extensions for these pools.
          llvm::appendToCompilerUsed(*m, code);
        }
        auto label = "reemotion.unit." + std::to_string(unit);
        m->setModuleIdentifier(label);
        for (auto it = m->begin(); it != m->end();) {
          auto &f = *it++;
          if (f.isDeclaration() && f.use_empty())
            f.eraseFromParent();
        }
        for (auto it = m->global_begin(); it != m->global_end();) {
          auto &g = *it++;
          if (g.isDeclaration() && g.use_empty())
            g.eraseFromParent();
        }
        // Serialization transfers ownership away from the producer's
        // LLVMContext. Workers never read m/raw/selected or the producer's
        // TargetMachine.
        llvm::SmallVector<char, 0> bytes;
        llvm::raw_svector_ostream encoded(bytes);
        llvm::WriteBitcodeToFile(*m, encoded);
        auto input = llvm::MemoryBuffer::getMemBufferCopy(
            llvm::StringRef(bytes.data(), bytes.size()), label);
        return [&, unit, input = std::move(input)] {
          auto &slot = prepared_units[unit];
          detail::TaskDiagnosticScope diagnostics(slot.error);
          llvm::LLVMContext local;
          local.setDiagnosticHandlerCallBack(
              [](const llvm::DiagnosticInfo *d, void *) {
                detail::task_diagnostic(*d);
              });
          auto module = llvm::parseBitcodeFile(input->getMemBufferRef(), local);
          if (!module) {
            slot.fail(llvm::toString(module.takeError()));
            return;
          }
          auto machine = detail::create_host_target(options.target);
          if (!machine) {
            slot.kind = CodegenErrorKind::target;
            slot.fail(machine.error().message);
            return;
          }
          // Summaries describe optimized bounded bodies, so import decisions
          // see simplified helpers rather than the original O0 C temporaries.
          auto result = detail::optimize_module(**module, **machine,
                                                options.optimization, true);
          if (!result) {
            slot.fail(result.error().message);
            return;
          }
          llvm::ProfileSummaryInfo psi(**module);
          auto index = llvm::buildModuleSummaryIndex(**module, {}, &psi);
          llvm::SmallVector<char, 0> bytes;
          llvm::raw_svector_ostream out(bytes);
          llvm::WriteBitcodeToFile(**module, out, false, &index);
          slot.bitcode = llvm::MemoryBuffer::getMemBufferCopy(
              llvm::StringRef(bytes.data(), bytes.size()),
              (*module)->getModuleIdentifier());
        };
      });
    }
    workers.wait();
  }
  // Drain before inspecting errors or releasing any captured input. The first
  // failed unit is selected by input order, independent of worker completion.
  for (std::uint32_t unit = 0; unit < unit_count; ++unit)
    if (!prepared_units[unit].error.empty())
      return failure_text("Prelink unit " + std::to_string(unit) + ": " +
                              prepared_units[unit].error,
                          0, prepared_units[unit].kind);
  phase_done("ThinLTO summary generation");
  llvm::lto::Config config;
  config.CPU = detail::host_cpu(options.target);
  if (options.target == HostTarget::aarch64)
    config.MAttrs = {"+neon"};
  else
    config.MAttrs = {"+avx2", "-fma"};
  config.Freestanding = true;
  config.RelocModel = llvm::Reloc::PIC_;
  config.OptLevel = options.optimization == LlvmOptimization::o3   ? 3
                    : options.optimization == LlvmOptimization::o2 ? 2
                                                                   : 0;
  config.CGOptLevel = options.optimization == LlvmOptimization::none
                          ? llvm::CodeGenOptLevel::None
                          : llvm::CodeGenOptLevel::Default;
  // Slots are sized once before run(); each task exclusively owns its slot.
  std::vector<UnitOutput> output;
  config.DiagHandler = detail::task_diagnostic;
  if (options.optimization == LlvmOptimization::ssa)
    config.PostImportModuleHook = [&](std::uint32_t task,
                                      const llvm::Module &view) {
      auto machine = detail::create_host_target(options.target);
      if (!machine) {
        output[task].kind = CodegenErrorKind::target;
        output[task].fail(machine.error().message);
        return false;
      }
      auto result = detail::optimize_module(const_cast<llvm::Module &>(view),
                                            **machine, LlvmOptimization::ssa);
      if (!result) {
        output[task].fail(result.error().message);
        return false;
      }
      return true;
    };
  config.PostOptModuleHook = [&](std::uint32_t task, const llvm::Module &view) {
    auto &m = const_cast<llvm::Module &>(view);
    if (options.optimization == LlvmOptimization::o2 ||
        options.optimization == LlvmOptimization::o3) {
      auto result = detail::run_ee_vector_call_pass(m);
      if (!result) {
        output[task].fail(result.error().message);
        return false;
      }
    }
    if (options.profiling) {
      auto result = detail::run_profiling_pass(m, options.profiling_accesses,
                                               options.profiling_points,
                                               options.profiling_helpers);
      if (!result) {
        output[task].fail(result.error().message);
        return false;
      }
    }
    if (m.getModuleIdentifier() == "reemotion.unit.0") {
      llvm::removeFromUsedLists(m, [](llvm::Constant *v) {
        return v->stripPointerCasts()->getName().starts_with(
            "reemotion_image_m");
      });
      auto result = detail::run_package_metadata_pass(m);
      if (!result) {
        output[task].fail(result.error().message);
        return false;
      }
    }
    std::string message;
    llvm::raw_string_ostream out(message);
    if (llvm::verifyModule(m, &out)) {
      output[task].fail(message);
      return false;
    }
    if (emit_ir) {
      std::string text;
      llvm::raw_string_ostream out(text);
      m.print(out, nullptr);
      const auto *begin = reinterpret_cast<const std::byte *>(text.data());
      output[task].final_ir.assign(begin, begin + text.size());
      // Returning false skips the remaining backend work for this unit. LLVM
      // treats this hook result as an intentional stop, not a codegen error.
      return false;
    }
    return true;
  };
  llvm::lto::ThinBackend backend(
      [&](const llvm::lto::Config &c, llvm::ModuleSummaryIndex &idx,
          const llvm::DenseMap<llvm::StringRef, llvm::GVSummaryMapTy> &defined,
          llvm::AddStreamFn stream, llvm::FileCache) {
        return std::make_unique<ParallelBackend>(
            c, idx, defined, std::move(stream), output, threads);
      },
      detail::worker_strategy(threads));
  llvm::lto::LTO lto(std::move(config), std::move(backend));
  for (auto &prepared : prepared_units) {
    auto input =
        llvm::lto::InputFile::create(prepared.bitcode->getMemBufferRef());
    if (!input)
      return failure_text(llvm::toString(input.takeError()));
    std::vector<llvm::lto::SymbolResolution> resolutions;
    for (const auto &symbol : (*input)->symbols()) {
      llvm::lto::SymbolResolution r;
      r.Prevailing = !symbol.isUndefined();
      r.FinalDefinitionInLinkageUnit = !symbol.isUndefined();
      // Package entry/metadata names and backend-created libc references must
      // survive LTO even when they have no direct IR caller.
      const auto name = symbol.getName();
      const bool private_entry =
          name.contains("_region_") && name.contains("_entry_");
      r.VisibleToRegularObj = !symbol.isUndefined() && !private_entry;
      resolutions.push_back(r);
    }
    if (auto e = lto.add(std::move(*input), resolutions))
      return failure_text(llvm::toString(std::move(e)));
  }
  output.resize(lto.getMaxTasks());
  auto add = [&](std::uint32_t task, const llvm::Twine &)
      -> llvm::Expected<std::unique_ptr<llvm::CachedFileStream>> {
    return std::make_unique<llvm::CachedFileStream>(
        std::make_unique<llvm::raw_svector_ostream>(output[task].object));
  };
  if (auto e = lto.run(add))
    return failure_text(llvm::toString(std::move(e)));
  for (std::uint32_t task = 0; task < output.size(); ++task)
    if (!output[task].error.empty())
      return failure_text("ThinLTO task " + std::to_string(task) + ": " +
                              output[task].error,
                          0, output[task].kind);
  std::vector<Object> result;
  for (auto &slot : output) {
    if (emit_ir) {
      if (!slot.final_ir.empty())
        result.push_back(std::move(slot.final_ir));
    } else if (!slot.object.empty()) {
      auto *p = reinterpret_cast<const std::byte *>(slot.object.data());
      result.emplace_back(p, p + slot.object.size());
    }
  }
  phase_done(emit_ir ? "ThinLTO optimization and final IR emission"
                     : "ThinLTO optimization and object emission");
  support::log(support::LogLevel::info, "aot",
               "Compilation complete; regions_and_entries={} units={}",
               roots.size(), result.size());
  if (result.empty())
    return failure_text("ThinLTO produced no output units");
  return result;
}

Result<std::vector<Object>, CodegenError> compile_module_to_objects(
    const ir::Module &source, const LoweringOptions &options,
    const ir::ProfileBindings &bindings, std::span<const ps2::VuBlock> vu,
    std::span<const iop::Module> iop,
    std::span<const ir::Module> additional_ee) {
  return compile_units(source, options, bindings, vu, iop, false,
                       additional_ee);
}

Result<std::vector<std::string>, CodegenError> compile_module_to_thinlto_llvm(
    const ir::Module &source, const LoweringOptions &options,
    const ir::ProfileBindings &bindings, std::span<const ps2::VuBlock> vu,
    std::span<const iop::Module> iop,
    std::span<const ir::Module> additional_ee) {
  auto units =
      compile_units(source, options, bindings, vu, iop, true, additional_ee);
  if (!units)
    return failure(units.error());
  std::vector<std::string> result;
  result.reserve(units->size());
  for (const auto &unit : *units)
    result.emplace_back(reinterpret_cast<const char *>(unit.data()),
                        unit.size());
  return result;
}
} // namespace reemotion::aot
