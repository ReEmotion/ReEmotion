#pragma once
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/ir/iop_ir.hpp"
namespace reemotion::aot {
// Base-relative IOP native code shares the C semantic core with interpretation.
// Runtime installation and source guards bind it to a matching relocatable IRX.
Result<std::string, LoweringError>
lower_iop_to_llvm(const iop::Module &, const LoweringOptions & = {});
} // namespace reemotion::aot
