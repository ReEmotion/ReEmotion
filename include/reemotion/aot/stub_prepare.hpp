#pragma once
#include "reemotion/support/result.hpp"
#include <filesystem>
namespace reemotion::aot {
// Build-time preparation only; this interface does not participate in Runtime
// execution.
Result<void> prepare_stub_template(const std::filesystem::path &input,
                                   const std::filesystem::path &output);
} // namespace reemotion::aot
