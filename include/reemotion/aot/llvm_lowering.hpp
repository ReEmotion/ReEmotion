#pragma once

#include "reemotion/ir/iop_ir.hpp"
#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/ps2/cop1.hpp"
#include "reemotion/ps2/vu_block.hpp"
#include <cstdint>
#include <optional>
#include <vector>

namespace reemotion::aot {

enum class LlvmOptimization { none, ssa, o2, o3 };
enum class HostTarget { x86_64, aarch64 };
enum class LlvmModuleOutput { combined, aot, stub };
struct LoweringOptions {
  LlvmOptimization optimization = LlvmOptimization::ssa;
  // Absent means resolve the module's semantic binding. Explicit selection
  // rebinds output IR and native code together; IDs1..3 use numeric registry
  // v1.
  std::optional<ps2::Cop1Precision> fp_profile = {};
  // Select before binding/optimization; optimized IR cannot be retargeted.
#if defined(__aarch64__)
  HostTarget target = HostTarget::aarch64;
#else
  HostTarget target = HostTarget::x86_64;
#endif
  // Text-only views are split before optimization. Object emission requires
  // combined so package-local helpers cannot become Runtime imports.
  LlvmModuleOutput module_output = LlvmModuleOutput::combined;
  // ThinLTO outputs only: zero selects available physical cores, one is serial.
  // Early combined/AOT/stub text views do not start compiler workers.
  std::uint32_t threads = 0;
  // Opt-in, post-optimization host instrumentation; independent of Runtime
  // collection.
  bool profiling = false;
  // Separate count-only memory coverage; disabled for timestamp tracing.
  bool profiling_accesses = false;
  // When nonempty, emit only arrivals at selected source guest-block PCs,
  // instead of timing every native region/import. Requires profiling; source
  // side-effect markers preserve boundaries before post-optimization hooks.
  std::vector<std::uint32_t> profiling_points = {};
  // Post-optimization timing of selected surviving package helper bodies only.
  // Mutually exclusive with source points/access coverage; requires profiling.
  bool profiling_helpers = false;
};
enum class LoweringErrorKind {
  invalid_ir,
  unsupported,
  target,
  llvm_verification,
  stub_module
};
struct LoweringError {
  LoweringErrorKind kind;
  std::uint32_t guest_pc;
  std::string message;
};
[[nodiscard]] const char *lowering_error_name(LoweringErrorKind kind) noexcept;
// Transitional offline output, not the product native-entry or Runtime import
// ABI. The generated entry accepts Module.entry_pc and Pass-discovered thread
// roots; other PCs return Dispatch. Borrow inputs during this call and return
// owned text. Captured relative overlays use signature26 and a borrowed
// binding; fixed startup retains signature17. Each invocation uses independent
// LLVM storage and requires no runtime Clang/xxd process or file.
[[nodiscard]] Result<std::string, LoweringError>
lower_module_to_llvm(const ir::Module &module,
                     const LoweringOptions &options = {},
                     const ir::ProfileBindings &bindings = {},
                     std::span<const ir::Module> additional_ee = {});

enum class CodegenErrorKind { lowering, llvm, target };
struct CodegenError {
  CodegenErrorKind kind;
  std::uint32_t guest_pc;
  std::string message;
};
// Emits one inspection ET_REL; initialization data contains no PS2 IR.
// ReEmotion's linker resolves layout/imports later; this API performs no
// execution.
// Optional VU blocks are borrowed and revalidated; the returned object owns all
// required guest bytes. No pointer into an input Module is serialized.
[[nodiscard]] Result<std::vector<std::byte>, CodegenError>
compile_module_to_object(const ir::Module &, const LoweringOptions & = {},
                         const ir::ProfileBindings & = {},
                         std::span<const ps2::VuBlock> = {},
                         std::span<const iop::Module> = {},
                         std::span<const ir::Module> additional_ee = {});

// Ordered ThinLTO output; the self linker resolves cross-unit symbols.
[[nodiscard]] Result<std::vector<std::vector<std::byte>>, CodegenError>
compile_module_to_objects(const ir::Module &, const LoweringOptions & = {},
                          const ir::ProfileBindings & = {},
                          std::span<const ps2::VuBlock> = {},
                          std::span<const iop::Module> = {},
                          std::span<const ir::Module> additional_ee = {});

// Final per-unit text after the same ThinLTO imports, optimization and package
// metadata materialization as object emission. Stops before machine codegen;
// units retain cross-unit declarations and are not merged or reoptimized.
[[nodiscard]] Result<std::vector<std::string>, CodegenError>
compile_module_to_thinlto_llvm(const ir::Module &, const LoweringOptions & = {},
                               const ir::ProfileBindings & = {},
                               std::span<const ps2::VuBlock> = {},
                               std::span<const iop::Module> = {},
                               std::span<const ir::Module> additional_ee = {});
} // namespace reemotion::aot
