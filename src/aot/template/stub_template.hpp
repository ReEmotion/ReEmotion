#pragma once

#include <llvm/IR/Module.h>
#include <string>

namespace reemotion::aot::detail {
// Restricted, unoptimized template for little-endian Linux LP64 targets.
// This is not a general Clang IR retargeting facility.
bool normalize_stub_template(llvm::Module &module, std::string &error);
bool bind_stub_template(llvm::Module &module, const llvm::Triple &target,
                        const llvm::DataLayout &layout, std::string &error);
} // namespace reemotion::aot::detail
