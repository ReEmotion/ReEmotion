#pragma once

#include <cstdint>
#include <string>

namespace reemotion::host {
// Host startup policy, never serialized into a guest package.
struct WindowOptions {
  bool enabled{};
  bool audio = true;
  bool graphics = true; // Package windows use Vulkan; shells need no renderer.
  std::uint32_t width = 640, height = 448;
  std::string title = "ReEmotion";
};
} // namespace reemotion::host
