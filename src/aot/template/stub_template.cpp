#include "stub_template.hpp"

#include <llvm/IR/Instructions.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Metadata.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>

namespace reemotion::aot::detail {
namespace {
constexpr llvm::StringLiteral marker = "reemotion.stub.template";
constexpr llvm::StringLiteral version = "portable64-le-v1";
constexpr llvm::StringLiteral target_attributes[]{
    "target-cpu",    "target-features",
    "tune-cpu",      "min-legal-vector-width",
    "frame-pointer", "stack-protector-buffer-size"};

bool supported_target(const llvm::Triple &target) {
  return target.str() == "x86_64-unknown-linux-gnu" ||
         target.str() == "aarch64-unknown-linux-gnu";
}
bool scalar_abi_type(llvm::Type *type) {
  if (type->isPointerTy())
    return type->getPointerAddressSpace() == 0;
  return type->isVoidTy() || type->isIntegerTy(1) || type->isIntegerTy(32) ||
         type->isIntegerTy(64);
}
bool check_ir(llvm::Module &module, std::string &error, bool neutral) {
  // Clearing a triple does not undo ABI decisions already made by Clang.
  // Accept only the controlled seed subset whose scalar calls can be rebound;
  // target intrinsics, hidden aggregate arguments and inline assembly fail.
  const auto fail = [&](llvm::Twine message) {
    error = message.str();
    return false;
  };
  if (!module.global_empty() || !module.alias_empty() ||
      !module.ifunc_empty() || !module.getModuleInlineAsm().empty())
    return fail("Shared stub must not contain globals, aliases, ifuncs or "
                "module assembly");
  for (auto &function : module) {
    const auto allowed_type = [&](llvm::Type *type) {
      if (function.isIntrinsic())
        if (auto *vector = llvm::dyn_cast<llvm::FixedVectorType>(type))
          return vector->getNumElements() == 4 &&
                 (vector->getElementType()->isFloatTy() ||
                  vector->getElementType()->isDoubleTy());
      return scalar_abi_type(type) ||
             ((function.hasLocalLinkage() || function.isIntrinsic()) &&
              (type->isFloatTy() || type->isDoubleTy())) ||
             (function.isIntrinsic() && type->isMetadataTy());
    };
    if (function.getCallingConv() != llvm::CallingConv::C ||
        function.isVarArg() || !allowed_type(function.getReturnType()))
      return fail("Shared stub requires scalar C signatures: " +
                  function.getName());
    if (function.isIntrinsic()) {
      switch (function.getIntrinsicID()) {
      case llvm::Intrinsic::memcpy:
      case llvm::Intrinsic::memmove:
      case llvm::Intrinsic::memset:
      case llvm::Intrinsic::trap:
      case llvm::Intrinsic::fabs:
      case llvm::Intrinsic::ctlz:
      case llvm::Intrinsic::experimental_constrained_fadd:
      case llvm::Intrinsic::experimental_constrained_fsub:
      case llvm::Intrinsic::experimental_constrained_fmul:
      case llvm::Intrinsic::experimental_constrained_fdiv:
      case llvm::Intrinsic::experimental_constrained_sqrt:
      case llvm::Intrinsic::experimental_constrained_fpext:
      case llvm::Intrinsic::experimental_constrained_fptrunc:
      case llvm::Intrinsic::experimental_constrained_sitofp:
      case llvm::Intrinsic::experimental_constrained_fptosi:
      case llvm::Intrinsic::experimental_constrained_fcmp:
      case llvm::Intrinsic::experimental_constrained_fcmps:
        break;
      default:
        return fail("Unsupported intrinsic in shared stub: " +
                    function.getName());
      }
    }
    for (auto &argument : function.args()) {
      // Scalar source types are insufficient if Clang already annotated a
      // hidden aggregate or register-extension ABI. Check attributes on both
      // declarations and call sites rather than trusting a matching type list.
      const auto attrs =
          function.getAttributes().getParamAttrs(argument.getArgNo());
      if ((!allowed_type(argument.getType()) &&
           !(function.isIntrinsic() && argument.getType()->isIntegerTy(8))) ||
          attrs.hasAttribute(llvm::Attribute::StructRet) ||
          attrs.hasAttribute(llvm::Attribute::ByVal) ||
          attrs.hasAttribute(llvm::Attribute::ByRef) ||
          attrs.hasAttribute(llvm::Attribute::InAlloca) ||
          attrs.hasAttribute(llvm::Attribute::Preallocated) ||
          attrs.hasAttribute(llvm::Attribute::InReg) ||
          attrs.hasAttribute(llvm::Attribute::SExt) ||
          attrs.hasAttribute(llvm::Attribute::ZExt))
        return fail("Target-dependent parameter ABI in shared stub: " +
                    function.getName());
    }
    if (function.hasRetAttribute(llvm::Attribute::SExt) ||
        function.hasRetAttribute(llvm::Attribute::ZExt))
      return fail("Target-dependent return ABI in shared stub: " +
                  function.getName());
    if (neutral) {
      for (const auto attr : function.getAttributes().getFnAttrs())
        if (attr.isStringAttribute() &&
            (attr.getKindAsString().starts_with("target-") ||
             attr.getKindAsString().starts_with("tune-")))
          return fail("Target attribute remains in shared stub: " +
                      attr.getKindAsString());
      for (const auto attr : target_attributes)
        if (function.hasFnAttribute(attr))
          return fail("Target attribute remains in shared stub: " + attr);
    }
    for (auto &block : function)
      for (auto &instruction : block) {
        // Fixed vector values are internal IR, never a C helper ABI. Keep
        // target intrinsics/scalable vectors out of the portable seed.
        const auto vector_type_ok = [](llvm::Type *type) {
          if (!type->isVectorTy())
            return true;
          auto *v = llvm::dyn_cast<llvm::FixedVectorType>(type);
          return v && v->getNumElements() == 4 &&
                 (v->getElementType()->isFloatTy() ||
                  v->getElementType()->isDoubleTy());
        };
        if (!vector_type_ok(instruction.getType()))
          return fail("Unsupported vector type in shared stub");
        for (const auto &operand : instruction.operands())
          if (!vector_type_ok(operand->getType()))
            return fail("Unsupported vector operand in shared stub");
        if (auto *allocation = llvm::dyn_cast<llvm::AllocaInst>(&instruction))
          if (!vector_type_ok(allocation->getAllocatedType()))
            return fail("Unsupported vector allocation in shared stub");
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(&instruction)) {
          if (call->isInlineAsm() ||
              call->getCallingConv() != llvm::CallingConv::C)
            return fail("Shared stub requires C calls without inline assembly");
          for (unsigned i = 0; i < call->arg_size(); ++i) {
            const auto attrs = call->getAttributes().getParamAttrs(i);
            if (attrs.hasAttribute(llvm::Attribute::StructRet) ||
                attrs.hasAttribute(llvm::Attribute::ByVal) ||
                attrs.hasAttribute(llvm::Attribute::ByRef) ||
                attrs.hasAttribute(llvm::Attribute::InAlloca) ||
                attrs.hasAttribute(llvm::Attribute::Preallocated) ||
                attrs.hasAttribute(llvm::Attribute::InReg) ||
                attrs.hasAttribute(llvm::Attribute::SExt) ||
                attrs.hasAttribute(llvm::Attribute::ZExt))
              return fail("Target-dependent call ABI in shared stub");
          }
        }
        if (auto *cast = llvm::dyn_cast<llvm::PtrToIntInst>(&instruction))
          if (!cast->getType()->isIntegerTy(64))
            return fail("Shared stub requires 64-bit pointer arithmetic");
        if (auto *cast = llvm::dyn_cast<llvm::IntToPtrInst>(&instruction))
          if (!cast->getOperand(0)->getType()->isIntegerTy(64))
            return fail("Shared stub requires 64-bit pointer arithmetic");
      }
  }
  llvm::raw_string_ostream diagnostic(error);
  return !llvm::verifyModule(module, &diagnostic);
}
} // namespace

bool normalize_stub_template(llvm::Module &module, std::string &error) {
  if (!supported_target(module.getTargetTriple()) ||
      !module.getDataLayout().isLittleEndian() ||
      module.getDataLayout().getPointerSizeInBits() != 64) {
    error =
        "Shared stub seed must use a supported little-endian Linux LP64 target";
    return false;
  }
  if (!check_ir(module, error, false))
    return false;
  for (auto &function : module) {
    // O0 adds noinline even to C inline definitions; let the later optimizer
    // decide.
    if (!function.isDeclaration() &&
        (function.getName().starts_with("cop1_") ||
         function.getName().starts_with("reemotion_cop1_") ||
         function.getName().starts_with("vu_") ||
         function.getName().starts_with("reemotion_vu_") ||
         function.getName().starts_with("reemotion_stub_") ||
         function.getName().starts_with("reemotion_iop_") ||
         function.getName() == "reemotion_map_address" ||
         function.getName() == "reemotion_view_address" ||
         function.getName() == "reemotion_ee_address_status" ||
         function.getName() == "reemotion_cop0_bank_valid" ||
         function.getName() == "reemotion_cop0_kernel" ||
         function.getName() == "reemotion_ee_interrupt_ready" ||
         function.getName() == "reemotion_fixed_address_v0" ||
         function.getName() == "clone_context" ||
         function.getName() == "sync_context")) {
      // Keep the complete manual source check shared. Otherwise pre-import
      // optimization can expand it into the always-inline guard wrapper and
      // duplicate the full mapping CFG at every guest instruction.
      // Share the page probe too, to bound per-block IR and entry-clone growth.
      if (function.getName() != "reemotion_stub_code_check_v1" &&
          function.getName() != "reemotion_stub_code_pages_clean_v1" &&
          !function.getName().ends_with("_slow_v1"))
        function.removeFnAttr(llvm::Attribute::NoInline);
      function.addFnAttr(llvm::Attribute::InlineHint);
      // Expand private constant IOP semantics and cycle policy. Admission is
      // checked once by compiled entries; no dynamic decoder or cycle helper
      // should remain for a known instruction after ordinary optimization.
      if (function.getName() == "reemotion_iop_execute_v1" ||
          function.getName() == "reemotion_iop_execute_word_v1" ||
          function.getName() == "reemotion_iop_execute_core_v1" ||
          function.getName() == "reemotion_iop_compiled_v1" ||
          function.getName() == "reemotion_iop_native_state_valid_v1" ||
          function.getName() == "reemotion_iop_instruction_cycles_v1")
        function.addFnAttr(llvm::Attribute::AlwaysInline);
    }
    for (const auto attr : target_attributes)
      function.removeFnAttr(attr);
    function.removeFnAttr(llvm::Attribute::UWTable);
    for (auto &block : function)
      for (auto &instruction : block)
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(&instruction)) {
          for (const auto attr : target_attributes)
            call->removeFnAttr(attr);
          call->removeFnAttr(llvm::Attribute::UWTable);
        }
  }
  for (const auto name : {"llvm.module.flags", "llvm.ident"})
    if (auto *metadata = module.getNamedMetadata(name))
      module.eraseNamedMetadata(metadata);
  // This produces an unoptimized template, not portable optimized machine IR.
  // Binding a target must reinstall its layout before any layout-aware passes.
  module.setTargetTriple(llvm::Triple());
  module.setDataLayout("");
  module.setSourceFileName("reemotion.shared.stub.v1");
  if (auto *previous = module.getNamedMetadata(marker))
    module.eraseNamedMetadata(previous);
  module.getOrInsertNamedMetadata(marker)->addOperand(llvm::MDNode::get(
      module.getContext(), llvm::MDString::get(module.getContext(), version)));
  return check_ir(module, error, true);
}

bool bind_stub_template(llvm::Module &module, const llvm::Triple &target,
                        const llvm::DataLayout &layout, std::string &error) {
  if (!supported_target(target) || !layout.isLittleEndian() ||
      layout.getPointerSizeInBits() != 64 ||
      layout.getIndexSizeInBits(0) != 64 ||
      layout.getABITypeAlign(llvm::Type::getInt128Ty(module.getContext())) !=
          llvm::Align(16)) {
    error = "Shared stub requires a supported little-endian Linux LP64 target "
            "with 16-byte i128 alignment";
    return false;
  }
  auto *metadata = module.getNamedMetadata(marker);
  // Require our normalized seed marker and empty target information. Binding
  // an already optimized/target-bound module a second time is not a supported
  // porting mechanism; changing DataLayout cannot repair prior ABI decisions.
  if (!module.getTargetTriple().empty() || !module.getDataLayoutStr().empty() ||
      module.getNamedMetadata("llvm.module.flags") || !metadata ||
      metadata->getNumOperands() != 1 ||
      metadata->getOperand(0)->getNumOperands() != 1) {
    error = "Expected an unbound portable64-le-v1 stub template";
    return false;
  }
  auto *tag =
      llvm::dyn_cast<llvm::MDString>(metadata->getOperand(0)->getOperand(0));
  if (!tag || tag->getString() != version || !check_ir(module, error, true)) {
    if (error.empty())
      error = "Unknown shared stub template version";
    return false;
  }
  module.setTargetTriple(target);
  // Install the concrete layout before struct-offset checks or optimization.
  // A compatible shared seed is still limited to the supported LP64 targets;
  // this does not make the package linker/loader architecture-independent.
  module.setDataLayout(layout);
  return true;
}
} // namespace reemotion::aot::detail
