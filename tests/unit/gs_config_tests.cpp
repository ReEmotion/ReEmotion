#include "profiling.hpp"
#include "vulkan_config.hpp"
#include <cstring>
#include <doctest/doctest.h>
#include <vector>

using namespace reemotion;
TEST_CASE("GS present mode selection retains capability-based low-latency "
          "fallbacks") {
  CHECK(gs::select_present_mode(std::vector<VkPresentModeKHR>{
            VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR,
            VK_PRESENT_MODE_MAILBOX_KHR}) == VK_PRESENT_MODE_MAILBOX_KHR);
  CHECK(gs::select_present_mode(std::vector<VkPresentModeKHR>{
            VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR}) ==
        VK_PRESENT_MODE_IMMEDIATE_KHR);
  CHECK(gs::select_present_mode(std::vector<VkPresentModeKHR>{
            VK_PRESENT_MODE_FIFO_KHR}) == VK_PRESENT_MODE_FIFO_KHR);
}
namespace {
struct FeatureDevice {
  bool ordered_extension{}, ordered_feature{}, interlock_extension{},
      interlock_feature{};
  bool stores = true, extended_formats = true, image = true, swapchain = true,
       cpu{}, depth_image = true, index_image = true;
  std::uint32_t color_attachments = 4;
  std::uint32_t storage_range = 32U << 20, storage_bindings = 4,
                compute_width = 64, sampled_images = 16, samplers = 16;
};
FeatureDevice &fake(VkPhysicalDevice physical) {
  return *reinterpret_cast<FeatureDevice *>(physical);
}
VKAPI_ATTR VkResult VKAPI_CALL extensions(VkPhysicalDevice p, const char *,
                                          std::uint32_t *count,
                                          VkExtensionProperties *out) {
  auto &d = fake(p);
  std::vector<const char *> names;
  if (d.ordered_extension)
    names.push_back(
        VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME);
  if (d.interlock_extension)
    names.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
  if (d.swapchain)
    names.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  if (out)
    for (std::size_t n = 0; n < names.size(); ++n)
      std::strcpy(out[n].extensionName, names[n]);
  *count = names.size();
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL features(VkPhysicalDevice p,
                                    VkPhysicalDeviceFeatures2 *out) {
  auto &d = fake(p);
  out->features.fragmentStoresAndAtomics = d.stores;
  out->features.shaderStorageImageExtendedFormats = d.extended_formats;
  for (auto *next = static_cast<VkBaseOutStructure *>(out->pNext); next;
       next = next->pNext) {
    if (next->sType ==
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT)
      reinterpret_cast<VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT *>(
          next)
          ->fragmentShaderPixelInterlock = d.interlock_feature;
    if (next->sType ==
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT)
      reinterpret_cast<
          VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT *>(next)
          ->rasterizationOrderColorAttachmentAccess = d.ordered_feature;
  }
}
VKAPI_ATTR void VKAPI_CALL properties(VkPhysicalDevice p,
                                      VkPhysicalDeviceProperties *out) {
  out->deviceType = fake(p).cpu ? VK_PHYSICAL_DEVICE_TYPE_CPU
                                : VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
  std::strcpy(out->deviceName, "feature-test-device");
  out->limits.maxColorAttachments = fake(p).color_attachments;
  out->limits.maxStorageBufferRange = fake(p).storage_range;
  out->limits.maxPerStageDescriptorStorageBuffers = fake(p).storage_bindings;
  out->limits.maxComputeWorkGroupInvocations = fake(p).compute_width;
  out->limits.maxComputeWorkGroupSize[0] = fake(p).compute_width;
  out->limits.maxPerStageDescriptorSamplers = fake(p).samplers;
  out->limits.maxPerStageDescriptorSampledImages = fake(p).sampled_images;
}
VKAPI_ATTR VkResult VKAPI_CALL image(VkPhysicalDevice p, VkFormat format,
                                     VkImageType, VkImageTiling,
                                     VkImageUsageFlags, VkImageCreateFlags,
                                     VkImageFormatProperties *out) {
  out->maxExtent = {2048, 2048, 1};
  out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
  return fake(p).image &&
                 (format != VK_FORMAT_R32_UINT || fake(p).depth_image) &&
                 (format != VK_FORMAT_R8_UINT || fake(p).index_image)
             ? VK_SUCCESS
             : VK_ERROR_FORMAT_NOT_SUPPORTED;
}
auto query(FeatureDevice &device, bool presentation = false) {
  return gs::RenderConfig::query(reinterpret_cast<VkPhysicalDevice>(&device),
                                 extensions, features, properties, image,
                                 presentation);
}
} // namespace
TEST_CASE(
    "GS render config is derived from extensions, features and image usage") {
  FeatureDevice d;
  CHECK_FALSE(query(d));
  d.ordered_extension = true;
  CHECK_FALSE(query(d)); // Extension advertisement alone is insufficient.
  d.ordered_feature = true;
  auto ordered = query(d);
  REQUIRE(ordered);
  CHECK_FALSE(ordered->interlock());
  CHECK(ordered->destination_type() == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT);
  d.color_attachments = 1;
  CHECK_FALSE(query(d));
  d.color_attachments = 4;
  d.depth_image = false;
  CHECK_FALSE(query(d));
  d.depth_image = true;
  d.interlock_extension = d.interlock_feature = true;
  CHECK_FALSE(query(d)->interlock()); // Prefer tile-local attachment access.
  d.ordered_feature = false;
  auto interlock = query(d);
  REQUIRE(interlock);
  CHECK(interlock->interlock());
  CHECK(interlock->destination_type() == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
  CHECK(interlock->device_name() == "feature-test-device");
  SUBCASE("pixel feature required") { d.interlock_feature = false; }
  SUBCASE("extension required") { d.interlock_extension = false; }
  SUBCASE("fragment stores required") { d.stores = false; }
  SUBCASE("storage formats required") { d.extended_formats = false; }
  SUBCASE("image usage required") { d.image = false; }
  SUBCASE("depth image usage required") { d.depth_image = false; }
  SUBCASE("seven sampled images required") { d.sampled_images = 6; }
  SUBCASE("seven samplers required") { d.samplers = 6; }
  SUBCASE("bounded feedback snapshot range required") {
    d.storage_range = (32U << 20) - 1;
  }
  SUBCASE("CPU device rejected") { d.cpu = true; }
  SUBCASE("window needs swapchain") {
    d.swapchain = false;
    CHECK(query(d)); // Offscreen does not need a swapchain.
    CHECK_FALSE(query(d, true));
    return;
  }
  CHECK_FALSE(query(d));
}

TEST_CASE(
    "GS supports the recorded RK3566 ordered-attachment capability profile") {
  FeatureDevice rk;
  rk.ordered_extension = rk.ordered_feature = true;
  rk.interlock_extension = rk.interlock_feature = false;
  rk.storage_range = 2147483648u;
  rk.storage_bindings = 35;
  rk.compute_width = 384;
  rk.color_attachments = 8;
  rk.samplers = 128;
  rk.sampled_images = 256;
  auto config = query(rk);
  REQUIRE(config);
  CHECK_FALSE(config->interlock());
  CHECK(config->index_format() == VK_FORMAT_R8_UINT);
  // The retained probe did not test R8_UINT's combined usage. Its absence
  // must leave a fully GPU-based R32_UINT index path, without interlock.
  rk.index_image = false;
  rk.extended_formats = false;
  config = query(rk);
  REQUIRE(config);
  CHECK_FALSE(config->interlock());
  CHECK(config->index_format() == VK_FORMAT_R32_UINT);
  rk.depth_image = false;
  CHECK_FALSE(query(rk));
}

TEST_CASE(
    "GS GPU timestamps preserve valid-bit wrap and report unavailable bounds") {
  CHECK(gs::gpu_interval_ns(250, 4, 8, 2) == 20);
  CHECK(gs::gpu_interval_ns(UINT64_MAX - 4, 5, 64, 1) == 10);
  CHECK(gs::gpu_interval_ns(100, 100, 32, 1) == 0);
  CHECK_FALSE(gs::gpu_interval_ns(0, 10, 0, 1));
  CHECK_FALSE(gs::gpu_interval_ns(0, 10, 65, 1));
  CHECK_FALSE(gs::gpu_interval_ns(0, 10, 64, 0));
  CHECK_FALSE(gs::gpu_interval_ns(0, UINT64_MAX, 64, 2));
}
