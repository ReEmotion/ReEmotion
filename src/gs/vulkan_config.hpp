#pragma once
#include "reemotion/support/result.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace reemotion::gs {
VkPresentModeKHR select_present_mode(std::span<const VkPresentModeKHR>);
// Produced once from a physical device query, before logical-device creation.
// All draw resources use the same choice; no feature probing occurs per draw.
class RenderConfig {
public:
  enum class Path { ordered_attachment, pixel_interlock };
  static Result<RenderConfig>
  query(VkPhysicalDevice, PFN_vkEnumerateDeviceExtensionProperties,
        PFN_vkGetPhysicalDeviceFeatures2, PFN_vkGetPhysicalDeviceProperties,
        PFN_vkGetPhysicalDeviceImageFormatProperties, bool presentation,
        bool compact_indices = true);
  bool interlock() const { return path_ == Path::pixel_interlock; }
  const char *path_name() const {
    return interlock() ? "pixel-interlock" : "ordered-attachment";
  }
  const char *extension() const {
    return interlock()
               ? VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME
               : VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME;
  }
  VkDescriptorType destination_type() const {
    return interlock() ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                       : VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
  }
  const std::string &device_name() const { return device_name_; }
  VkFormat index_format() const { return index_format_; }
  std::uint64_t surface_budget() const { return 64ULL << 20; }
  std::uint64_t texture_budget() const { return 64ULL << 20; }

private:
  RenderConfig(Path path, std::string name, VkFormat index_format)
      : path_(path), device_name_(std::move(name)),
        index_format_(index_format) {}
  Path path_;
  std::string device_name_;
  VkFormat index_format_;
};
} // namespace reemotion::gs
