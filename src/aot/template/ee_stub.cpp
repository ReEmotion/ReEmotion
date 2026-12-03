#include "ee_stub.hpp"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/hle_abi.h"
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include "stub_template.hpp"
#include <llvm/ADT/SmallVector.h>

#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBufferRef.h>
#include <llvm/Support/raw_ostream.h>
#include <tuple>
#include <vector>

namespace {
// xxd definitions have internal linkage and are exposed only as a const view.
#include "ee_context_stub.bc.h"
} // namespace

namespace reemotion::aot::detail {
std::span<const unsigned char> embedded_ee_stub() {
  return {reemotion_ee_stub_bitcode, reemotion_ee_stub_bitcode_len};
}
Result<EeStub, LoweringError>
load_ee_stub(std::span<const unsigned char> bytes, llvm::LLVMContext &context,
             const llvm::DataLayout &expected_layout,
             const llvm::Triple &target) {
  const auto fail = [](std::string message) {
    return failure(
        LoweringError{LoweringErrorKind::stub_module, 0, std::move(message)});
  };
  // MemoryBufferRef borrows the embedded bytes only during eager parsing.
  // The returned Module owns its IR; it does not depend on a .bc file,
  // mutable singleton template, or the build-time Clang/xxd executables.
  auto parsed = llvm::parseBitcodeFile(
      llvm::MemoryBufferRef(
          llvm::StringRef(reinterpret_cast<const char *>(bytes.data()),
                          bytes.size()),
          "reemotion.ee.stub.v1"),
      context);
  if (!parsed)
    return fail("Cannot parse embedded EE stub: " +
                llvm::toString(parsed.takeError()));
  auto module = std::move(*parsed);
  std::string message;
  llvm::raw_string_ostream diagnostic(message);
  if (llvm::verifyModule(*module, &diagnostic))
    return fail("Invalid EE stub: " + message);
  if (!bind_stub_template(*module, target, expected_layout, message))
    return fail(message);
  // DataLayout caches StructType pointers. Keep those caches with this Module's
  // context instead of populating a caller's layout across independent
  // contexts.
  const auto &bound_layout = module->getDataLayout();
  auto *entry = module->getFunction("reemotion_lowering_template_v1");
  // Opaque LLVM pointers do not describe pointee layout. Check the callable
  // scalar signature here, then independently check the named context struct;
  // either mismatch rejects the seed before generating a typed GEP.
  if (!entry || entry->isDeclaration() || entry->isVarArg() ||
      entry->arg_size() != 2 || !entry->getReturnType()->isIntegerTy(32) ||
      entry->getCallingConv() != llvm::CallingConv::C ||
      !entry->getArg(0)->getType()->isPointerTy() ||
      !entry->getArg(1)->getType()->isPointerTy() ||
      entry->getArg(0)->getType()->getPointerAddressSpace() != 0 ||
      entry->getArg(1)->getType()->getPointerAddressSpace() != 0 ||
      entry->getParamAlign(0) != llvm::Align(REEMOTION_MACHINE_ALIGNMENT))
    return fail("EE stub requires a defined C entry i32 (Machine ptr align16, "
                "context ptr)");
  llvm::StructType *type = nullptr;
  for (auto *candidate : module->getIdentifiedStructTypes())
    if (candidate->getName() == "struct.ReEmotionEeContextV1")
      type = candidate;
  if (!type || type->isOpaque() || type->isPacked() ||
      type->getNumElements() != field_count)
    return fail("EE stub is missing the complete named EE context type");
  // These offsets are the shared layout1 contract, not a guessed reconstruction
  // of Clang padding. Validate them after binding the selected target layout.
  constexpr unsigned offsets[]{
      offsetof(ReEmotionEeContextV1, layout_id),
      offsetof(ReEmotionEeContextV1, struct_bytes),
      offsetof(ReEmotionEeContextV1, pc),
      offsetof(ReEmotionEeContextV1, control_flags),
      offsetof(ReEmotionEeContextV1, branch_pc),
      offsetof(ReEmotionEeContextV1, after_delay_pc),
      offsetof(ReEmotionEeContextV1, captured_target),
      offsetof(ReEmotionEeContextV1, context_id),
      offsetof(ReEmotionEeContextV1, lifecycle_generation),
      offsetof(ReEmotionEeContextV1, control_generation),
      offsetof(ReEmotionEeContextV1, service_sequence),
      offsetof(ReEmotionEeContextV1, gpr),
      offsetof(ReEmotionEeContextV1, lo0),
      offsetof(ReEmotionEeContextV1, hi0),
      offsetof(ReEmotionEeContextV1, lo1),
      offsetof(ReEmotionEeContextV1, hi1),
      offsetof(ReEmotionEeContextV1, sa),
      offsetof(ReEmotionEeContextV1, reserved0),
      offsetof(ReEmotionEeContextV1, published_cost),
      offsetof(ReEmotionEeContextV1, pending_operation),
      offsetof(ReEmotionEeContextV1, state_features),
      offsetof(ReEmotionEeContextV1, fpr),
      offsetof(ReEmotionEeContextV1, fpu_acc),
      offsetof(ReEmotionEeContextV1, fcsr),
      offsetof(ReEmotionEeContextV1, unit_state_generation),
      offsetof(ReEmotionEeContextV1, reserved1)};
  constexpr unsigned widths[]{32, 32, 32,  32, 32, 32, 64, 64, 64,
                              64, 64, 128, 64, 64, 64, 64, 32, 32,
                              64, 64, 64,  32, 32, 32, 64, 8};
  for (unsigned i = 0; i < field_count; ++i) {
    auto *element = type->getElementType(i);
    const unsigned count = i == gpr || i == fpr ? 32 : i == reserved1 ? 48 : 0;
    if (count) {
      auto *array = llvm::dyn_cast<llvm::ArrayType>(element);
      if (!array || array->getNumElements() != count)
        return fail("EE stub context has an incorrect register/reserved array");
      element = array->getElementType();
    }
    if (!element->isIntegerTy(widths[i]))
      return fail("EE stub context has an incorrect field type");
  }
  const auto *layout = bound_layout.getStructLayout(type);
  if (layout->getSizeInBytes() != REEMOTION_EE_CONTEXT_BYTES)
    return fail("EE stub context size must be " +
                std::to_string(REEMOTION_EE_CONTEXT_BYTES) + " bytes");
  for (unsigned i = 0; i < field_count; ++i)
    if (layout->getElementOffset(i) != offsets[i])
      return fail("EE stub context field offset differs from layout v1");
  auto *pointer = llvm::PointerType::getUnqual(context);
  auto *i32 = llvm::Type::getInt32Ty(context);
  auto *i64 = llvm::Type::getInt64Ty(context);
  auto *read_type =
      llvm::FunctionType::get(i32, {pointer, i64, i32, pointer}, false);
  // Source signatures explicitly pass low/high halves on every supported
  // target.
  auto *write_type =
      llvm::FunctionType::get(i32, {pointer, i64, i32, i64, i64}, false);
  auto *read = module->getFunction("reemotion_stub_read_v0");
  auto *write = module->getFunction("reemotion_stub_write_v0");
  for (auto pair : {std::pair{read, read_type}, std::pair{write, write_type}}) {
    auto *helper = pair.first;
    if (!helper || helper->isDeclaration() ||
        helper->getFunctionType() != pair.second ||
        helper->getCallingConv() != llvm::CallingConv::C ||
        helper->hasFnAttribute(llvm::Attribute::OptimizeNone))
      return fail("EE stub requires defined memory helpers with "
                  "v0 signatures");
  }
  for (auto pair : {std::pair{"reemotion_mmio_read_v1", read_type},
                    std::pair{"reemotion_mmio_write_v1", write_type}}) {
    auto *import = module->getFunction(pair.first);
    if (!import || !import->isDeclaration() ||
        import->getFunctionType() != pair.second ||
        import->getCallingConv() != llvm::CallingConv::C)
      return fail("EE stub requires context-free external MMIO providers with "
                  "v1 signatures");
  }
  auto *clone = module->getFunction("clone_context");
  // Copy helpers use explicit destination/source pointers. Struct return or
  // by-value context parameters would bake target-specific ABI lowering into
  // the supposedly shared seed even after its triple was removed.
  auto *sync = module->getFunction("sync_context");
  auto *copy_type = llvm::FunctionType::get(llvm::Type::getVoidTy(context),
                                            {pointer, pointer}, false);
  for (auto *helper : {clone, sync}) {
    if (!helper || helper->isDeclaration() ||
        helper->getFunctionType() != copy_type ||
        helper->getCallingConv() != llvm::CallingConv::C ||
        helper->hasFnAttribute(llvm::Attribute::OptimizeNone))
      return fail("EE stub requires clone/sync context definitions");
  }
  // The output pointer is explicit; struct returns and hidden sret are
  // forbidden.
  llvm::StructType *view = nullptr;
  llvm::StructType *range = nullptr;
  for (auto *candidate : module->getIdentifiedStructTypes()) {
    if (candidate->getName() == "struct.ReEmotionMemoryViewV1")
      view = candidate;
    if (candidate->getName() == "struct.ReEmotionProtectedRangeV0")
      range = candidate;
  }
  if (!view || view->isOpaque() || view->isPacked() ||
      view->getNumElements() != 9 || !range || range->isOpaque() ||
      range->isPacked() || range->getNumElements() != 3)
    return fail(
        "EE stub is missing the private memory view/protection records");
  const auto *view_layout = bound_layout.getStructLayout(view);
  // Appended VU backings preserve the original field offsets but change the
  // declared view layout/size. Do not bind a helper compiled against an older
  // shorter view just because its first RAM pointer still happens to match.
  constexpr unsigned view_offsets[]{
      offsetof(ReEmotionMemoryViewV1, ram),
      offsetof(ReEmotionMemoryViewV1, scratchpad),
      offsetof(ReEmotionMemoryViewV1, protected_ranges),
      offsetof(ReEmotionMemoryViewV1, protected_count),
      offsetof(ReEmotionMemoryViewV1, reserved),
      offsetof(ReEmotionMemoryViewV1, vu0_micro),
      offsetof(ReEmotionMemoryViewV1, vu0_data),
      offsetof(ReEmotionMemoryViewV1, mapping),
      offsetof(ReEmotionMemoryViewV1, reserved2)};
  if (view_layout->getSizeInBytes() != REEMOTION_MEMORY_VIEW_BYTES ||
      bound_layout.getStructLayout(range)->getSizeInBytes() !=
          REEMOTION_PROTECTED_RANGE_BYTES)
    return fail("EE stub memory view/protection record size mismatch");
  for (unsigned i = 0; i < 9; ++i) {
    if (view->getElementType(i) != (i == 8 ? static_cast<llvm::Type *>(i64)
                                    : (i < 3 || i >= 5)
                                        ? static_cast<llvm::Type *>(pointer)
                                        : i32) ||
        view_layout->getElementOffset(i) != view_offsets[i])
      return fail("EE stub memory view field type/offset mismatch");
  }
  for (unsigned i = 0; i < 3; ++i)
    if (range->getElementType(i) != i32 ||
        bound_layout.getStructLayout(range)->getElementOffset(i) != i * 4)
      return fail("EE stub protection record field type/offset mismatch");
  auto *machine =
      llvm::StructType::getTypeByName(context, "struct.ReEmotionMachineV1");
  if (!machine || machine->isOpaque() || machine->isPacked() ||
      machine->getNumElements() != 10 ||
      bound_layout.getStructLayout(machine)->getSizeInBytes() !=
          REEMOTION_MACHINE_BYTES)
    return fail("EE stub requires Machine layout" +
                std::to_string(REEMOTION_MACHINE_LAYOUT) + "/" +
                std::to_string(REEMOTION_MACHINE_BYTES) + " bytes");
  for (unsigned i = 0; i < 10; ++i)
    if (machine->getElementType(i) != ((i < 2 || i == 4 || i == 6 || i == 8)
                                           ? static_cast<llvm::Type *>(pointer)
                                           : i64) ||
        bound_layout.getStructLayout(machine)->getElementOffset(i) != i * 8)
      return fail("EE stub Machine field type/offset mismatch");
  auto *code =
      llvm::StructType::getTypeByName(context, "struct.ReEmotionEeCodeStateV1");
  if (!code || code->isOpaque() || code->isPacked() ||
      code->getNumElements() != 6 ||
      bound_layout.getStructLayout(code)->getSizeInBytes() !=
          REEMOTION_EE_CODE_STATE_BYTES)
    return fail("EE stub requires the complete code-state layout");
  const std::array<llvm::Type *, 6> code_types{i64,     i32,     i32,
                                               pointer, pointer, pointer};
  const std::array<unsigned, 6> code_offsets{0, 8, 12, 16, 24, 32};
  for (unsigned i = 0; i < code_types.size(); ++i)
    if (code->getElementType(i) != code_types[i] ||
        bound_layout.getStructLayout(code)->getElementOffset(i) !=
            code_offsets[i])
      return fail("EE stub code-state field type/offset mismatch");
  auto *cop0 =
      llvm::StructType::getTypeByName(context, "struct.ReEmotionCop0StateV1");
  if (!cop0 || cop0->isOpaque() || cop0->isPacked() ||
      cop0->getNumElements() != 13 ||
      bound_layout.getStructLayout(cop0)->getSizeInBytes() !=
          REEMOTION_COP0_BYTES)
    return fail("EE stub requires COP0 register-bank layout" +
                std::to_string(REEMOTION_COP0_LAYOUT) + "/" +
                std::to_string(REEMOTION_COP0_BYTES) + " bytes");
  for (unsigned i = 0; i < 5; ++i)
    if (cop0->getElementType(i) != i32 ||
        bound_layout.getStructLayout(cop0)->getElementOffset(i) != i * 4)
      return fail("EE stub COP0 scalar field type/offset mismatch");
  if (cop0->getElementType(5) != llvm::ArrayType::get(i32, 3) ||
      bound_layout.getStructLayout(cop0)->getElementOffset(5) != 20)
    return fail("EE stub COP0 reserved field type/offset mismatch");
  for (unsigned i = 6; i < 11; ++i)
    if (cop0->getElementType(i) != i32 ||
        bound_layout.getStructLayout(cop0)->getElementOffset(i) !=
            32 + (i - 6) * 4)
      return fail("EE stub COP0 TLB register type/offset mismatch");
  if (cop0->getElementType(11) != llvm::ArrayType::get(i32, 3) ||
      bound_layout.getStructLayout(cop0)->getElementOffset(11) != 52 ||
      cop0->getElementType(12) !=
          llvm::ArrayType::get(llvm::ArrayType::get(i32, 4), 48) ||
      bound_layout.getStructLayout(cop0)->getElementOffset(12) != 64)
    return fail("EE stub COP0 TLB table layout mismatch");
  auto *map_range = llvm::StructType::getTypeByName(
      context, "struct.ReEmotionMappingRangeV1");
  if (!map_range || map_range->isOpaque() || map_range->isPacked() ||
      map_range->getNumElements() != 7 ||
      bound_layout.getStructLayout(map_range)->getSizeInBytes() !=
          REEMOTION_MAPPING_RANGE_BYTES)
    return fail("EE stub mapping range layout mismatch");
  for (unsigned i = 0; i < 7; ++i)
    if (map_range->getElementType(i) != i32 ||
        bound_layout.getStructLayout(map_range)->getElementOffset(i) != i * 4)
      return fail("EE stub mapping range field mismatch");
  for (const auto &[name, types, offsets, size] :
       {std::tuple<const char *, llvm::SmallVector<llvm::Type *, 8>,
                   llvm::SmallVector<unsigned, 8>, unsigned>{
            "struct.ReEmotionMappingStepV1",
            llvm::SmallVector<llvm::Type *, 8>(8, i32),
            {0, 4, 8, 12, 16, 20, 24, 28},
            REEMOTION_MAPPING_STEP_BYTES},
        {"struct.ReEmotionMappingStageV1",
         {pointer, i32, i32},
         {0, 8, 12},
         REEMOTION_MAPPING_STAGE_BYTES},
        {"struct.ReEmotionMappingStateV1",
         {pointer, pointer, i32, i32, i32, i32, i64},
         {0, 8, 16, 20, 24, 28, 32},
         REEMOTION_MAPPING_STATE_BYTES}}) {
    auto *type = llvm::StructType::getTypeByName(context, name);
    if (!type || type->isOpaque() || type->isPacked() ||
        type->getNumElements() != types.size() ||
        bound_layout.getStructLayout(type)->getSizeInBytes() != size)
      return fail("EE stub mapping state/table layout mismatch");
    for (unsigned i = 0; i < types.size(); ++i)
      if (type->getElementType(i) != types[i] ||
          bound_layout.getStructLayout(type)->getElementOffset(i) != offsets[i])
        return fail("EE stub mapping state/table field mismatch");
  }
  auto *binding_type =
      llvm::StructType::getTypeByName(context, "struct.ReEmotionEeBindingV1");
  if (!binding_type || binding_type->isOpaque() || binding_type->isPacked() ||
      binding_type->getNumElements() != 4 ||
      bound_layout.getStructLayout(binding_type)->getSizeInBytes() !=
          REEMOTION_EE_BINDING_BYTES)
    return fail("EE relative binding requires four u32 fields/16 bytes");
  for (unsigned i = 0; i < 4; ++i)
    if (!binding_type->getElementType(i)->isIntegerTy(32) ||
        bound_layout.getStructLayout(binding_type)->getElementOffset(i) !=
            4 * i)
      return fail("EE relative binding field layout mismatch");
  auto *consume = module->getFunction("reemotion_stub_consume_v1");
  auto *clock = module->getFunction("reemotion_ee_clock_v2");
  auto *interrupt = module->getFunction("reemotion_ee_interrupt_v1");
  if (!interrupt || !interrupt->isDeclaration() ||
      interrupt->getFunctionType() !=
          llvm::FunctionType::get(i32, {pointer, pointer}, false) ||
      interrupt->getCallingConv() != llvm::CallingConv::C)
    return fail("EE stub requires signature23 explicit interrupt provider");
  if (!consume || consume->isDeclaration() ||
      consume->getFunctionType() !=
          llvm::FunctionType::get(i32, {pointer, i64}, false) ||
      consume->getCallingConv() != llvm::CallingConv::C ||
      consume->hasFnAttribute(llvm::Attribute::OptimizeNone) || !clock ||
      !clock->isDeclaration() ||
      clock->getFunctionType() !=
          llvm::FunctionType::get(i32, {pointer}, false) ||
      clock->getCallingConv() != llvm::CallingConv::C)
    return fail("EE stub requires an ordinary inline consume helper and "
                "signature18 clock");
  const std::pair<const char *, llvm::FunctionType *> execution_helpers[]{
      {"reemotion_stub_consume_boundary_v1",
       llvm::FunctionType::get(i32, {pointer}, false)},
      {"reemotion_stub_fetch_v1",
       llvm::FunctionType::get(i32, {pointer, i64}, false)},
      {"reemotion_stub_bc0_v1",
       llvm::FunctionType::get(i32, {pointer, pointer}, false)},
      {"reemotion_stub_cop0_v1",
       llvm::FunctionType::get(i32, {pointer, pointer, i32, i32, i32, i32},
                               false)},
      {"reemotion_stub_mapping_guard_v1",
       llvm::FunctionType::get(i32, {pointer, i64, i32}, false)},
      {"reemotion_stub_guest_read_static_v1",
       llvm::FunctionType::get(i32, {pointer, pointer, i32, i64, i32, pointer},
                               false)},
      {"reemotion_stub_guest_write_static_v1",
       llvm::FunctionType::get(i32, {pointer, pointer, i32, i64, i32, i64, i64},
                               false)},
      {"reemotion_stub_guest_merge_static_v1",
       llvm::FunctionType::get(
           i32, {pointer, pointer, i32, pointer, i32, i32, i32, i32, i64},
           false)},
      {"reemotion_stub_integer_v1",
       llvm::FunctionType::get(i32, {pointer, i32, i32, i32, i32, i64}, false)},
      {"reemotion_stub_merge_v1",
       llvm::FunctionType::get(i32, {pointer, pointer, i32, i32, i32, i32, i64},
                               false)},
      {"reemotion_stub_entry_v1",
       llvm::FunctionType::get(i32, {pointer, pointer, pointer, i32, i32},
                               false)},
      {"reemotion_stub_relative_entry_v1",
       llvm::FunctionType::get(
           i32, {pointer, pointer, pointer, pointer, pointer, i32, i32, i32},
           false)},
      {"reemotion_stub_relative_base_v1",
       llvm::FunctionType::get(i32, {pointer}, false)},
      {"reemotion_stub_zero_v1",
       llvm::FunctionType::get(llvm::Type::getVoidTy(context), {pointer},
                               false)},
      {"reemotion_stub_position_v1",
       llvm::FunctionType::get(llvm::Type::getVoidTy(context),
                               {pointer, i32, i32, i32, i64}, false)},
      {"reemotion_stub_access_v1",
       llvm::FunctionType::get(i32, {pointer, i64, i64}, false)},
      {"reemotion_stub_quota_point_v1",
       llvm::FunctionType::get(
           i32, {pointer, pointer, pointer, i64, i32, i32, i32, i32, i64},
           false)},
      {"reemotion_stub_quota_events_v1",
       llvm::FunctionType::get(
           i32, {pointer, pointer, pointer, i64, i32, i32, i32, i32, i64},
           false)},
      {"reemotion_stub_memory_status_v1",
       llvm::FunctionType::get(i32, {i32}, false)},
      {"reemotion_stub_vu_status_v1",
       llvm::FunctionType::get(i32, {i32, i32}, false)},
      {"reemotion_stub_syscall_handoff_v1",
       llvm::FunctionType::get(i32, {pointer, pointer, pointer, i32, pointer},
                               false)},
      {"reemotion_stub_syscall_cost_v1",
       llvm::FunctionType::get(i64, {pointer, i64}, false)},
      {"reemotion_stub_vu0_start_register_v1",
       llvm::FunctionType::get(i32, {pointer, pointer}, false)}};
  for (const auto &[name, signature] : execution_helpers) {
    auto *helper = module->getFunction(name);
    if (!helper || helper->isDeclaration() ||
        helper->getFunctionType() != signature ||
        helper->getCallingConv() != llvm::CallingConv::C ||
        helper->hasFnAttribute(llvm::Attribute::OptimizeNone))
      return fail(std::string("EE stub execution helper mismatch: ") + name);
  }
  // Each direct service has a scalar public ABI and a CPU-local C adapter.
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  {                                                                            \
    auto *helper = module->getFunction("reemotion_stub_hle_" #name "_v1");     \
    auto *provider = module->getFunction("reemotion_hle_" #name "_v1");        \
    llvm::SmallVector<llvm::Type *, 8> args{pointer, i64, i64};                \
    for (unsigned n = 0; n < count; ++n)                                       \
      args.push_back(i32);                                                     \
    args.push_back(pointer);                                                   \
    if (!helper || helper->isDeclaration() ||                                  \
        helper->getFunctionType() !=                                           \
            llvm::FunctionType::get(i32, {pointer, pointer, pointer, pointer}, \
                                    false) ||                                  \
        !provider || !provider->isDeclaration() ||                             \
        provider->getFunctionType() !=                                         \
            llvm::FunctionType::get(i32, args, false))                         \
      return fail("EE direct HLE template mismatch: " #name);                  \
  }
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
  auto *syscall = module->getFunction("reemotion_stub_syscall_v2");
  auto *provider = module->getFunction("reemotion_ee_syscall_v2");
  auto *syscall_type =
      llvm::FunctionType::get(i32, {pointer, pointer, i32, pointer}, false);
  if (!syscall || syscall->isDeclaration() ||
      syscall->getFunctionType() != syscall_type ||
      syscall->hasFnAttribute(llvm::Attribute::OptimizeNone) || !provider ||
      !provider->isDeclaration() || provider->getFunctionType() != syscall_type)
    return fail("EE stub requires the explicit syscall v2 signature");
  auto *reply = llvm::StructType::getTypeByName(
      context, "struct.ReEmotionServiceReplyV1");
  constexpr unsigned reply_offsets[]{0, 4, 8, 12, 16, 24, 32, 40, 48, 52, 56};
  constexpr unsigned reply_widths[]{32, 32, 32, 32, 64, 64, 64, 64, 32, 32, 64};
  if (!reply || reply->isOpaque() || reply->isPacked() ||
      reply->getNumElements() != std::size(reply_offsets) ||
      bound_layout.getStructLayout(reply)->getSizeInBytes() !=
          REEMOTION_SERVICE_REPLY_BYTES)
    return fail("EE stub requires the complete 64-byte service reply");
  for (unsigned i = 0; i < std::size(reply_offsets); ++i)
    if (!reply->getElementType(i)->isIntegerTy(reply_widths[i]) ||
        bound_layout.getStructLayout(reply)->getElementOffset(i) !=
            reply_offsets[i])
      return fail("EE stub service reply field type/offset mismatch");
  auto *numeric_type =
      llvm::StructType::getTypeByName(context, "struct.ReEmotionCop1ResultV1");
  if (!numeric_type || numeric_type->isOpaque() || numeric_type->isPacked() ||
      numeric_type->getNumElements() != 4 ||
      bound_layout.getStructLayout(numeric_type)->getSizeInBytes() !=
          REEMOTION_COP1_RESULT_BYTES)
    return fail("EE stub requires the COP1 result v1 record");
  for (unsigned i = 0; i < 4; ++i)
    if (numeric_type->getElementType(i) != i32 ||
        bound_layout.getStructLayout(numeric_type)->getElementOffset(i) !=
            i * 4)
      return fail("EE stub COP1 result field layout mismatch");
  llvm::Function *cop1[3];
  const char *numeric_names[]{"reemotion_cop1_compatible_v1",
                              "reemotion_cop1_fast_v1",
                              "reemotion_cop1_accurate_v1"};
  // Numeric results use an explicit small output record. Profile selection
  // chooses a definition in this Module, not another Runtime import, so
  // ordinary inline hints can expose arithmetic to offline optimization.
  auto *numeric_signature = llvm::FunctionType::get(
      llvm::Type::getVoidTy(context), {pointer, i32, i32, i32, i32}, false);
  for (unsigned i = 0; i < 3; ++i) {
    cop1[i] = module->getFunction(numeric_names[i]);
    if (!cop1[i] || cop1[i]->isDeclaration() ||
        cop1[i]->getFunctionType() != numeric_signature ||
        cop1[i]->hasFnAttribute(llvm::Attribute::OptimizeNone))
      return fail("EE stub requires defined numeric profile helpers");
  }
  auto *enter = module->getFunction("reemotion_cop1_env_enter_v1");
  auto *leave = module->getFunction("reemotion_cop1_env_leave_v1");
  if (!enter || enter->isDeclaration() ||
      enter->getFunctionType() != llvm::FunctionType::get(i64, {i32}, false) ||
      !leave || leave->isDeclaration() ||
      leave->getFunctionType() !=
          llvm::FunctionType::get(llvm::Type::getVoidTy(context), {i64}, false))
    return fail("EE stub requires C FP environment policy helpers");
  for (const auto &[name, signature] :
       {std::pair{"reemotion_stub_fp_save_v1",
                  llvm::FunctionType::get(i64, {}, false)},
        std::pair{"reemotion_stub_fp_restore_v1",
                  llvm::FunctionType::get(llvm::Type::getVoidTy(context), {i64},
                                          false)},
        std::pair{"reemotion_stub_fp_arch_v1",
                  llvm::FunctionType::get(i32, {}, false)}}) {
    auto *adapter = module->getFunction(name);
    if (!adapter || !adapter->isDeclaration() ||
        adapter->getFunctionType() != signature ||
        adapter->getCallingConv() != llvm::CallingConv::C)
      return fail(std::string("EE stub FP adapter mismatch: ") + name);
  }
  const char *vu_names[]{
      "reemotion_vu0_start_v1",         "reemotion_vu0_control_read_v1",
      "reemotion_vu0_control_write_v1", "reemotion_vu0_vector_read_v1",
      "reemotion_vu0_vector_write_v1",  "reemotion_vu0_macro_v1"};
  llvm::FunctionType *vu_types[]{
      llvm::FunctionType::get(i32, {pointer, i32, pointer}, false),
      llvm::FunctionType::get(i32, {pointer, i32, i32, pointer}, false),
      llvm::FunctionType::get(i32, {pointer, i32, i32, i32}, false),
      llvm::FunctionType::get(i32, {pointer, i32, i32, pointer}, false),
      llvm::FunctionType::get(i32, {pointer, i32, i32, i64, i64}, false),
      llvm::FunctionType::get(i32, {pointer, i32, i32, i32, i32, i32}, false)};
  for (unsigned i = 0; i < 6; ++i) {
    auto *provider = module->getFunction(vu_names[i]);
    if (!provider || !provider->isDeclaration() ||
        provider->getFunctionType() != vu_types[i] ||
        provider->getCallingConv() != llvm::CallingConv::C)
      return fail("EE stub requires context-free VU0 scalar v1 providers");
  }
  auto *vu_reply =
      llvm::StructType::getTypeByName(context, "struct.ReEmotionVuReplyV1");
  if (!vu_reply || vu_reply->isOpaque() || vu_reply->isPacked() ||
      vu_reply->getNumElements() != 3 || vu_reply->getElementType(0) != i64 ||
      vu_reply->getElementType(1) != i32 ||
      vu_reply->getElementType(2) != i32 ||
      bound_layout.getStructLayout(vu_reply)->getSizeInBytes() !=
          REEMOTION_VU_REPLY_BYTES ||
      bound_layout.getStructLayout(vu_reply)->getElementOffset(1) != 8 ||
      bound_layout.getStructLayout(vu_reply)->getElementOffset(2) != 12)
    return fail("EE stub VU reply must have layout1/16 bytes");
  module->setSourceFileName("reemotion.ee.stub.v1");
  return EeStub{std::move(module),
                type,
                entry,
                read,
                write,
                clone,
                sync,
                machine,
                consume,
                syscall,
                reply,
                {cop1[0], cop1[1], cop1[2]},
                numeric_type};
}
} // namespace reemotion::aot::detail
