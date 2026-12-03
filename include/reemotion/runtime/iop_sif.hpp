#pragma once
#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/iop_reboot.hpp"
#include "reemotion/runtime/iop_runtime.hpp"
#include <filesystem>
#include <memory>

namespace reemotion::runtime {
// Product HLE boot/services plus real IRX execution. The caller owns this
// instance through peer disconnect; transport acceptance only captures bytes.
class IopSifPeer {
public:
  static Result<std::unique_ptr<IopSifPeer>>
  create(const std::filesystem::path &data_directory,
         std::span<const IopNativeModule> native = {}, bool interpreter = false,
         const std::filesystem::path &iso = {}, PadInputSource input = {},
         std::shared_ptr<AudioBuffer> audio = {});
  ~IopSifPeer();
  SifPeer input();
  Sif1Receiver output();
  const std::string &error() const;
  const IopStats &stats() const;
  const IopBootInfo &boot_info() const;
  void finish_audio(); // Terminal, after peer disconnect.
  struct Impl;

private:
  explicit IopSifPeer(std::unique_ptr<Impl>);
  std::unique_ptr<Impl> impl_;
};
} // namespace reemotion::runtime
