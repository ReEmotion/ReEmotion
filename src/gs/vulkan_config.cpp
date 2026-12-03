#include "vulkan_config.hpp"
#include <algorithm>
#include <string_view>
#include <vector>

namespace reemotion::gs {
VkPresentModeKHR select_present_mode(std::span<const VkPresentModeKHR> modes) {
  // Guest time is already paced by EeClock. Avoid accumulating another FIFO
  // behind the host compositor, especially on remote/virtual displays.
  for (auto preferred :
       {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR})
    for (auto mode : modes)
      if (mode == preferred)
        return mode;
  return VK_PRESENT_MODE_FIFO_KHR; // Required by VK_KHR_surface.
}
Result<RenderConfig>
RenderConfig::query(VkPhysicalDevice physical,
                    PFN_vkEnumerateDeviceExtensionProperties extensions,
                    PFN_vkGetPhysicalDeviceFeatures2 features,
                    PFN_vkGetPhysicalDeviceProperties properties,
                    PFN_vkGetPhysicalDeviceImageFormatProperties image_formats,
                    bool presentation, bool compact_indices) {
  VkPhysicalDeviceProperties device{};
  properties(physical, &device);
  if (device.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
    return failure(Error{{}, "GS requires a hardware Vulkan device"});
  std::uint32_t count = 0;
  if (extensions(physical, nullptr, &count, nullptr) != VK_SUCCESS)
    return failure(Error{{}, "Cannot enumerate Vulkan device extensions"});
  std::vector<VkExtensionProperties> available(count);
  if (extensions(physical, nullptr, &count, available.data()) != VK_SUCCESS)
    return failure(Error{{}, "Cannot read Vulkan device extensions"});
  available.resize(count);
  const auto has = [&](std::string_view name) {
    return std::any_of(available.begin(), available.end(),
                       [&](const auto &e) { return name == e.extensionName; });
  };
  if (presentation && !has(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
    return failure(Error{{}, "Vulkan device lacks swapchain support"});
  VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT order{};
  order.sType =
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT;
  VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT interlock{};
  interlock.sType =
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
  VkPhysicalDeviceFeatures2 supported{};
  supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  if (has(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME)) {
    interlock.pNext = supported.pNext;
    supported.pNext = &interlock;
  }
  if (has(VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME)) {
    order.pNext = supported.pNext;
    supported.pNext = &order;
  }
  features(physical, &supported);
  // Tile-local input attachments are preferred when the driver supports them.
  // Otherwise ordered pixel critical sections protect the integer storage
  // image.
  const auto usable_image = [&](VkFormat format,
                                VkImageUsageFlags destination) {
    VkImageFormatProperties image{};
    return image_formats(
               physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | destination,
               0, &image) == VK_SUCCESS &&
           image.maxExtent.width >= 2048 && image.maxExtent.height >= 2048 &&
           (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT);
  };
  const auto usable_pair = [&](VkImageUsageFlags usage) {
    return usable_image(VK_FORMAT_R8G8B8A8_UINT, usage) &&
           usable_image(VK_FORMAT_R32_UINT, usage);
  };
  const auto index_format =
      compact_indices && usable_image(VK_FORMAT_R8_UINT, 0)
          ? VK_FORMAT_R8_UINT
          : VK_FORMAT_R32_UINT;
  if (device.limits.maxStorageBufferRange < (32U << 20) ||
      device.limits.maxPerStageDescriptorSamplers < 7 ||
      device.limits.maxPerStageDescriptorSampledImages < 7 ||
      device.limits.maxPerStageDescriptorStorageBuffers < 4 ||
      device.limits.maxComputeWorkGroupInvocations < 64 ||
      device.limits.maxComputeWorkGroupSize[0] < 64 ||
      !usable_image(index_format, 0))
    return failure(
        Error{{},
              "GS requires 32 MiB compute buffers, seven sampled images "
              "and integer index sampling"});
  if (order.rasterizationOrderColorAttachmentAccess &&
      device.limits.maxColorAttachments >= 2 &&
      usable_pair(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                  VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT))
    return RenderConfig(Path::ordered_attachment, device.deviceName,
                        index_format);
  if (interlock.fragmentShaderPixelInterlock &&
      supported.features.fragmentStoresAndAtomics &&
      supported.features.shaderStorageImageExtendedFormats &&
      usable_pair(VK_IMAGE_USAGE_STORAGE_BIT))
    return RenderConfig(Path::pixel_interlock, device.deviceName, index_format);
  return failure(Error{{},
                       std::string(device.deviceName) +
                           ": GS requires ordered color attachment access or "
                           "pixel interlock with rgba8ui/r32ui images"});
}
} // namespace reemotion::gs
