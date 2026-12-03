#pragma once

#include "reemotion/host/window_options.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include <filesystem>

namespace reemotion::runtime {
// Host-owned startup settings, separate from the package ABI. Device formats
// and guest file-system mappings are not implied by these storage paths.
class LaunchConfig {
public:
  // Resolve paths once so later working-directory changes cannot redirect
  // persistent data. This never creates directories, images or other files.
  [[nodiscard]] static Result<LaunchConfig>
  create(std::filesystem::path package, SerialOptions execution = {},
         std::filesystem::path data_directory = "data",
         host::WindowOptions window = {});

  const host::WindowOptions &window() const noexcept { return window_; }

  const std::filesystem::path &package_path() const noexcept {
    return package_;
  }
  // Runtime game directory: the directory containing the selected host package.
  // This does not change the host process cwd or the guest host:/ root.
  std::filesystem::path runtime_directory() const {
    return package_.parent_path();
  }
  const SerialOptions &execution() const noexcept { return execution_; }
  const std::filesystem::path &data_directory() const noexcept { return data_; }
  // Both devices use one caller-selected directory without derived subtrees.
  const std::filesystem::path &nvram_directory() const noexcept {
    return data_;
  }
  const std::filesystem::path &memory_cards_directory() const noexcept {
    return data_;
  }

private:
  LaunchConfig(std::filesystem::path package, SerialOptions execution,
               std::filesystem::path data, host::WindowOptions window)
      : package_(std::move(package)), execution_(std::move(execution)),
        data_(std::move(data)), window_(std::move(window)) {}
  std::filesystem::path package_;
  SerialOptions execution_;
  std::filesystem::path data_;
  host::WindowOptions window_;
};
} // namespace reemotion::runtime
