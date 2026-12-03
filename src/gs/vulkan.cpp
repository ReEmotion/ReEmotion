#define SDL_MAIN_HANDLED
#include "draw.frag.h"
#include "draw.interlock.frag.h"
#include "draw.vert.h"
#include "formats.hpp"
#include "memory.comp.h"
#include "profiling.hpp"
#include "raster.comp.h"
#include "reemotion/gs/gs.hpp"
#include "reemotion/support/logger.hpp"
#include "scan.frag.h"
#include "scan.vert.h"
#include "vulkan_config.hpp"
#include <SDL.h>
#include <SDL_vulkan.h>
#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

// Disabled collection is removed by preprocessing, including in Debug builds.
#if REEMOTION_ENABLE_PROFILING
#define REEMOTION_GS_RECORD(expression) expression
#else
#define REEMOTION_GS_RECORD(expression) ((void)0)
#endif

namespace reemotion::gs {
namespace {
template <class T> T info(VkStructureType t) {
  T v{};
  v.sType = t;
  return v;
}
unsigned field(std::uint64_t v, unsigned n, unsigned w) {
  return unsigned((v >> n) & ((1ULL << w) - 1));
}
constexpr unsigned local_bytes = 4U << 20;
struct AccessState {
  // Keep the last writer until every subsequent reader stage has visibility.
  VkPipelineStageFlags writer{}, readers{}, visible{};
  VkAccessFlags writes{};
  bool dependency(VkPipelineStageFlags stages, VkAccessFlags access,
                  VkPipelineStageFlags &from, VkAccessFlags &source) {
    constexpr VkAccessFlags write_bits =
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT |
        VK_ACCESS_MEMORY_WRITE_BIT;
    const bool write = access & write_bits;
    from = writer | (write ? readers : 0);
    source = writes;
    const bool needed =
        write ? from != 0 : writer && (visible & stages) != stages;
    if (write) {
      writer = stages;
      writes = access & write_bits;
      readers = visible = 0;
    } else {
      readers |= stages;
      visible |= stages;
    }
    return needed;
  }
};
struct Buffer {
  VkBuffer handle{};
  VkDeviceMemory memory{};
  void *mapped{};
  AccessState access;
};
struct Image {
  VkImage handle{};
  VkDeviceMemory memory{};
  VkImageView view{};
  unsigned w{}, h{};
  VkFormat format{};
  VkDeviceSize allocation_size{};
  VkFramebuffer framebuffer{};
  AccessState access;
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  std::uint64_t last_submission{};
};
struct Footprint {
  std::bitset<512> pages;
  unsigned lanes = 0xff;
  bool aliased{};
};
struct Surface {
  Image image;
  unsigned base{}, width{}, psm{};
  std::uint32_t dirty_mask{};
  std::array<unsigned, 4> dirty_rectangle{};
  Footprint dirty_footprint;
  bool valid = true, depth{};
  Footprint footprint;
  std::uint64_t last_use{};
};
struct Texture {
  Image image;
  std::uint64_t key{};
  bool valid{};
  Footprint footprint;
  std::uint64_t last_use{};
};
struct CachedSet {
  VkImageView target{}, depth{};
  std::array<VkImageView, 7> texture{};
  bool scan{};
  VkDescriptorSet handle{};
  bool raw{};
};
struct DrawFramebuffer {
  VkFramebuffer handle{};
  VkImageView color{}, depth{};
};
// Two bounded resource owners rotate; none of their CPU-written storage or
// descriptors may be reused until the associated queue submission retires.
struct CommandResources {
  VkCommandPool command_pool{};
  VkCommandBuffer command{};
  VkFence fence{};
  VkSemaphore acquired{};
  VkDescriptorPool descriptors{};
  std::array<VkDescriptorSet, 2> stable_compute_sets{};
  Buffer vertices{}, staging{};
  std::uint64_t serial{};
  bool in_flight{};
#if REEMOTION_ENABLE_PROFILING
  VkQueryPool queries{};
  unsigned query_count{};
  bool query_attempted{};
  struct GpuRange {
    unsigned phase{};
    std::uint64_t generation{};
    bool ended{};
  };
  std::array<GpuRange, 64> gpu{};
#endif
};
} // namespace
struct VulkanRenderer::Impl : CommandResources {
  // SDL owns the window loader. Offscreen verification loads the same public
  // loader through SDL's platform abstraction, without a system SDK link.
  void *loader{};
  PFN_vkGetInstanceProcAddr get_instance{};
#define GS_VK_GLOBAL(name) PFN_##name name{};
#define GS_VK_INSTANCE(name) GS_VK_GLOBAL(name)
#define GS_VK_DEVICE(name) GS_VK_GLOBAL(name)
#include "vulkan_functions.inc"
#undef GS_VK_GLOBAL
#undef GS_VK_INSTANCE
#undef GS_VK_DEVICE

  std::optional<RenderConfig> config;
  IndexCacheStorage index_storage = IndexCacheStorage::automatic;
  SDL_Window *window{};
  VkInstance instance{};
  VkPhysicalDevice physical{};
  VkDevice device{};
  VkQueue queue{};
  unsigned family{};
  VkSurfaceKHR surface{};
  VkSwapchainKHR swapchain{};
  VkFormat swap_format{};
  VkExtent2D swap_size{};
  std::vector<VkImage> swap_images;
  std::vector<VkSemaphore> render_done;
  CommandResources spare;
  std::uint64_t submitted_serial{}, completed_serial{};
  bool recording{};
  VkFramebuffer active_framebuffer{};
  VkRenderPass active_pass{};
  VkRenderPass draw_pass{}, scan_pass{};
  VkDescriptorSetLayout draw_set{}, scan_set{};
  VkDescriptorPool stable_descriptors{};
  VkPipelineLayout draw_layout{}, scan_layout{};
  std::array<VkPipeline, 8> draw_pipelines{};
  VkPipeline scan_pipeline{};
  VkDescriptorSetLayout compute_set{};
  VkPipelineLayout compute_layout{};
  VkPipeline compute_pipeline{};
  VkDescriptorSetLayout raster_set{};
  VkPipelineLayout raster_layout{};
  VkPipeline raster_pipeline{};
  VkSampler sampler{};
  Buffer read_buffer{};
  Buffer raw_memory{}, linear_memory{}, clut_memory{}, feedback_memory{};
  std::size_t vertex_at{};
  std::size_t upload_at{};
  unsigned allocated_sets{};
  std::array<CachedSet, 128> cached_sets{};
  unsigned cached_set_count{};
  struct ComputeSet {
    VkImageView source{};
    VkBuffer auxiliary{};
    VkDescriptorSet set{};
  };
  std::array<ComputeSet, 32> compute_sets{};
  unsigned compute_set_count{};
  std::bitset<1024> clut_known;
  std::uint64_t use_tick{};
  std::array<Surface, 16> surfaces{}; // Eight color and eight depth views.
  std::array<DrawFramebuffer, 16> framebuffers{};
  unsigned framebuffer_next{};
  std::array<Texture, 64> textures{};
  Image dummy{}, depth_dummy{}, output{};
  std::array<std::uint64_t, 6> scan_history{};
  bool scan_history_valid{};
  ScanoutReconstruction reconstruction = ScanoutReconstruction::weave;
  std::string message;
  struct Retired {
    Image image;
    std::array<VkFramebuffer, 16> dependent{};
    unsigned count{};
    // 1: surface budget, 2: texture budget, 0: other.
    unsigned category{};
    std::uint64_t serial{};
  };
  std::array<Retired, 128> retired{};
  unsigned retired_count{};
#if REEMOTION_ENABLE_PROFILING
  RendererStatistics statistics;
  std::uint64_t profile_generation{}, submit_sequence{};
  unsigned timestamp_bits{};
  float timestamp_period{};
  unsigned pass_query = UINT32_MAX;

  bool profile_capture() {
    if (!profiling::capture_enabled() || !profiling::binary_active())
      return false;
    const auto bounds = profiling::binary_window_bounds();
    const auto ns = profiling::last_virtual_anchor();
    return (bounds.point_kinds &
            (UINT64_C(1) << unsigned(profiling::PointKind::gs))) &&
           ns >= bounds.start && ns < bounds.end;
  }
  void profile_metrics(bool baseline = false,
                       SubmitReason reason = SubmitReason::finish) {
    if (!profile_capture())
      return;
    const auto generation = profiling::capture_generation();
    if (!baseline && generation != profile_generation)
      return;
    profile_generation = generation;
    const std::uint64_t values[] = {
        statistics.uploaded_bytes,     statistics.texture_decodes,
        statistics.clut_loads,         statistics.descriptor_updates,
        statistics.submissions,        statistics.fence_waits,
        statistics.readback_bytes,     statistics.primitives,
        statistics.graphics_draws,     statistics.compute_dispatches,
        statistics.pipeline_binds,     statistics.descriptor_binds,
        statistics.vertex_binds,       statistics.scissor_sets,
        statistics.push_bytes,         statistics.batches,
        statistics.batched_primitives, statistics.max_batch,
        statistics.pass_ends,          statistics.barriers,
        statistics.decode_pixels,      statistics.alias_pixels,
        statistics.raw_pixels,         statistics.gpu_ranges,
        statistics.gpu_missing,        statistics.async_submissions,
        statistics.slot_waits,         statistics.retired_resources,
        statistics.retired_peak,       statistics.retired_bytes_peak,
        statistics.target_reuses,      statistics.image_copies,
        statistics.scanout_reuses};
    std::array<profiling::BinaryRecord, 55> records{};
    unsigned n = 0;
    auto append = [&](unsigned site, std::uint64_t value) {
      records[n++] = {.type = profiling::RecordType::gs,
                      .kind = std::uint16_t(profiling::PointKind::gs),
                      .site = site,
                      .flags = baseline ? 4u : 0u,
                      .stream = std::uint64_t(std::uintptr_t(this)),
                      .sequence = submit_sequence,
                      .identity = unsigned(reason),
                      .value0 = value};
    };
    for (unsigned i = 0; i < std::size(values); ++i)
      append(i, values[i]);
    for (unsigned i = 0; i < statistics.submit_reasons.size(); ++i)
      append(64 + i, statistics.submit_reasons[i]);
    for (unsigned i = 0; i < statistics.batch_sizes.size(); ++i)
      append(128 + i, statistics.batch_sizes[i]);
    profiling::publish_binary(std::span(records).first(n), generation);
  }
  void profile_admit() {
    if (profile_capture() &&
        profile_generation != profiling::capture_generation())
      profile_metrics(true);
  }
  unsigned gpu_begin(Phase phase) {
    if (!profile_capture())
      return UINT32_MAX;
    if (!timestamp_bits || query_count == gpu.size()) {
      ++statistics.gpu_missing;
      return UINT32_MAX;
    }
    if (!query_attempted) {
      query_attempted = true;
      auto q =
          info<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
      q.queryType = VK_QUERY_TYPE_TIMESTAMP;
      q.queryCount = 128;
      if (vkCreateQueryPool(device, &q, nullptr, &queries) != VK_SUCCESS)
        queries = {};
    }
    if (!queries) {
      ++statistics.gpu_missing;
      return UINT32_MAX;
    }
    if (!query_count)
      vkCmdResetQueryPool(command, queries, 0, 128);
    auto at = query_count++;
    gpu[at] = {unsigned(phase), profiling::capture_generation(), false};
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries,
                        2 * at);
    return at;
  }
  void gpu_end(unsigned at) {
    if (at == UINT32_MAX)
      return;
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries,
                        2 * at + 1);
    gpu[at].ended = true;
  }
  void gpu_collect(CommandResources &resources) {
    auto &queries = resources.queries;
    auto &query_count = resources.query_count;
    auto &gpu = resources.gpu;
    std::array<std::array<std::uint64_t, 2>, 128> results{};
    const auto status =
        query_count
            ? vkGetQueryPoolResults(device, queries, 0, query_count * 2,
                                    sizeof(results), results.data(),
                                    sizeof(results[0]),
                                    VK_QUERY_RESULT_64_BIT |
                                        VK_QUERY_RESULT_WITH_AVAILABILITY_BIT)
            : VK_SUCCESS;
    for (unsigned i = 0; i < query_count; ++i) {
      if (gpu[i].generation != profiling::capture_generation() ||
          !profile_capture())
        continue;
      const bool available = status == VK_SUCCESS && gpu[i].ended &&
                             results[2 * i][1] && results[2 * i + 1][1];
      const auto mask = timestamp_bits == 64
                            ? UINT64_MAX
                            : ((UINT64_C(1) << timestamp_bits) - 1);
      const auto ns = gpu_interval_ns(results[2 * i][0], results[2 * i + 1][0],
                                      timestamp_bits, timestamp_period);
      const bool valid = available && ns.has_value();
      profiling::BinaryRecord r{.type = profiling::RecordType::gs,
                                .kind = std::uint16_t(profiling::PointKind::gs),
                                .width = std::uint16_t(valid ? 1 : 2),
                                .site = gpu[i].phase,
                                .stream = std::uint64_t(std::uintptr_t(this)),
                                .sequence = resources.serial,
                                .value0 = results[2 * i][0] & mask,
                                .value1 = results[2 * i + 1][0] & mask,
                                .value2 = valid ? *ns : 0};
      if (valid)
        ++statistics.gpu_ranges;
      else
        ++statistics.gpu_missing;
      profiling::publish_binary({&r, 1}, gpu[i].generation);
    }
    query_count = 0;
  }
#endif
  struct BindingState {
    VkPipeline pipeline{};
    VkPipelineLayout descriptor_layout{}, push_layout{};
    VkDescriptorSet descriptor{};
    VkShaderStageFlags push_stages{};
    unsigned push_size{};
    std::array<std::byte, 128> push{};
  };
  BindingState graphics_state{}, compute_state{};
  VkBuffer vertex_binding{};
  VkRect2D bound_scissor{};
  bool scissor_valid{};
  BindingState &bindings(VkPipelineBindPoint point) {
    return point == VK_PIPELINE_BIND_POINT_GRAPHICS ? graphics_state
                                                    : compute_state;
  }
  void bind_pipeline(VkPipelineBindPoint point, VkPipeline pipeline) {
    auto &state = bindings(point);
    if (state.pipeline == pipeline)
      return;
    vkCmdBindPipeline(command, point, pipeline);
    state.pipeline = pipeline;
    REEMOTION_GS_RECORD(++statistics.pipeline_binds);
  }
  void bind_descriptor(VkPipelineBindPoint point, VkPipelineLayout layout,
                       VkDescriptorSet set) {
    auto &state = bindings(point);
    if (state.descriptor == set && state.descriptor_layout == layout)
      return;
    vkCmdBindDescriptorSets(command, point, layout, 0, 1, &set, 0, nullptr);
    state.descriptor = set;
    state.descriptor_layout = layout;
    REEMOTION_GS_RECORD(++statistics.descriptor_binds);
  }
  void push_constants(VkPipelineBindPoint point, VkPipelineLayout layout,
                      VkShaderStageFlags stages, unsigned bytes,
                      const void *data) {
    auto &state = bindings(point);
    if (state.push_layout == layout && state.push_stages == stages &&
        state.push_size == bytes &&
        std::memcmp(state.push.data(), data, bytes) == 0)
      return;
    vkCmdPushConstants(command, layout, stages, 0, bytes, data);
    // Push-layout compatibility crosses bind points. A utility compute push
    // can invalidate the remembered graphics push even when its bytes match.
    graphics_state.push_layout = {};
    compute_state.push_layout = {};
    std::memcpy(state.push.data(), data, bytes);
    state.push_layout = layout;
    state.push_size = bytes;
    state.push_stages = stages;
    REEMOTION_GS_RECORD(statistics.push_bytes += bytes);
  }
  void bind_vertices() {
    if (vertex_binding == vertices.handle)
      return;
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(command, 0, 1, &vertices.handle, &zero);
    vertex_binding = vertices.handle;
    REEMOTION_GS_RECORD(++statistics.vertex_binds);
  }
  void set_scissor(const VkRect2D &scissor) {
    if (scissor_valid && bound_scissor.offset.x == scissor.offset.x &&
        bound_scissor.offset.y == scissor.offset.y &&
        bound_scissor.extent.width == scissor.extent.width &&
        bound_scissor.extent.height == scissor.extent.height)
      return;
    vkCmdSetScissor(command, 0, 1, &scissor);
    bound_scissor = scissor;
    scissor_valid = true;
    REEMOTION_GS_RECORD(++statistics.scissor_sets);
  }
  using DrawKey = std::array<std::uint64_t, 20>;
  static DrawKey draw_key(const Draw &d) {
    return {d.frame,
            d.zbuf,
            d.tex0,
            d.tex1,
            d.clamp,
            d.alpha,
            d.test,
            d.texa,
            d.dimx,
            d.miptbp[0],
            d.miptbp[1],
            d.fog_color,
            d.scan_mask,
            d.scissor_x,
            d.scissor_y,
            d.scissor_w,
            d.scissor_h,
            d.primitive,
            unsigned(d.textured) | (unsigned(d.blend) << 1) |
                (unsigned(d.color_clamp) << 2) | (unsigned(d.stq) << 3) |
                (unsigned(d.pabe) << 4) | (unsigned(d.fba) << 5) |
                (unsigned(d.fog_enabled) << 6) | (unsigned(d.dither) << 7) |
                (unsigned(d.aa1) << 8)};
  }
  struct PendingBatch {
    Surface *color{}, *depth{};
    Image *depth_image{};
    VkFramebuffer framebuffer{};
    VkPipeline pipeline{};
    VkDescriptorSet descriptor{};
    VkRect2D scissor{};
    std::array<std::array<std::uint32_t, 4>, 8> params{};
    DrawKey key{};
    std::array<unsigned, 4> rectangle{};
    unsigned first{}, vertices{}, items{};
    std::uint32_t color_mask{}, depth_mask{}, zmin{}, zmax{};
    std::uint64_t epoch{};
  } pending;
  static_assert(sizeof(PendingBatch) < 2048);
  DrawKey previous_key{};
  std::uint32_t previous_zmin{}, previous_zmax{};
  std::uint64_t resource_epoch{}, previous_epoch{};
  std::uint64_t previous_hint{};
  bool previous_seen{}, previous_valid{}, flushing{}, device_failed{};
  void record_batch([[maybe_unused]] unsigned items) {
    REEMOTION_GS_RECORD(++statistics.batches);
    REEMOTION_GS_RECORD(statistics.batched_primitives += items > 1 ? items : 0);
    REEMOTION_GS_RECORD(statistics.max_batch = std::max(statistics.max_batch,
                                                        std::uint64_t(items)));
    REEMOTION_GS_RECORD(++statistics.batch_sizes[std::bit_width(items - 1)]);
  }
  bool flush_batch() {
    if (!pending.vertices)
      return true;
    GS_SCOPE(profile_batch, record);
    const auto work = pending;
    pending = {};
    flushing = true;
    struct Guard {
      bool &value;
      ~Guard() { value = false; }
    } guard{flushing};
    const auto &r = work.rectangle;
    const auto color =
        footprint(work.color->psm, work.color->base, work.color->width, r[0],
                  r[1], r[2] - r[0], r[3] - r[1]);
    const auto depth = work.depth ? footprint(work.depth->psm, work.depth->base,
                                              work.depth->width, r[0], r[1],
                                              r[2] - r[0], r[3] - r[1])
                                  : std::optional<Footprint>{};
    if (!color || (work.depth && !depth) || !begin())
      return false;
    start_pass(work.color->image, draw_pass, work.framebuffer,
               work.depth_image);
    bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, work.pipeline);
    bind_vertices();
    set_scissor(work.scissor);
    bind_descriptor(VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout,
                    work.descriptor);
    push_constants(VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout,
                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                   sizeof(work.params), work.params.data());
    vkCmdDraw(command, work.vertices, 1, work.first, 0);
    REEMOTION_GS_RECORD(++statistics.graphics_draws);
    REEMOTION_GS_RECORD(record_batch(work.items));
    if (!dirty(*work.color, *color, r, work.color_mask))
      return false;
    if (work.depth && !dirty(*work.depth, *depth, r, work.depth_mask))
      return false;
    return true;
  }
  bool boundary() {
    if (pending.vertices && !flush_batch())
      return false;
    previous_valid = previous_seen = false;
    ++resource_epoch;
    return true;
  }
  void append_vertices(const std::array<Vertex, 6> &geometry, unsigned count,
                       unsigned items,
                       const std::array<unsigned, 4> &rectangle) {
    std::memcpy(static_cast<std::byte *>(vertices.mapped) + vertex_at,
                geometry.data(), sizeof(Vertex) * count);
    vertex_at += sizeof(Vertex) * count;
    pending.vertices += count;
    pending.items += items;
    auto &r = pending.rectangle;
    r = {std::min(r[0], rectangle[0]), std::min(r[1], rectangle[1]),
         std::max(r[2], rectangle[2]), std::max(r[3], rectangle[3])};
  }
  // Keep temporary full-state keys off the ordinary point/line/effect path.
  bool repeat_draw(const Draw &d, unsigned zmin, unsigned zmax) {
    // Only a cheap admission hint; collisions still require the complete key.
    const auto hint = d.frame ^ std::rotl(d.tex0, 27) ^
                      (std::uint64_t(d.scissor_x) << 48) ^
                      (std::uint64_t(d.scissor_y) << 32) ^
                      (std::uint64_t(d.scissor_w) << 16) ^ d.scissor_h;
    if (!previous_seen || previous_hint != hint) {
      previous_hint = hint;
      previous_seen = true;
      previous_valid = false;
      return false;
    }
    return repeat_key(d, zmin, zmax);
  }
  [[gnu::noinline]] bool repeat_key(const Draw &d, unsigned zmin,
                                    unsigned zmax) {
    const auto key = draw_key(d);
    const bool same = previous_valid && previous_key == key &&
                      previous_zmin == zmin && previous_zmax == zmax &&
                      previous_epoch == resource_epoch;
    previous_key = key;
    previous_zmin = zmin;
    previous_zmax = zmax;
    previous_epoch = resource_epoch;
    previous_valid = true;
    return same;
  }
  [[gnu::noinline]] bool extend_batch(const Draw &d,
                                      const std::array<Vertex, 6> &geometry,
                                      unsigned count, unsigned items,
                                      const std::array<unsigned, 4> &r,
                                      unsigned pitch) {
    if (pending.epoch != resource_epoch || r[2] > std::min(pitch, 2048u) ||
        r[2] > pending.color->image.w || r[3] > pending.color->image.h ||
        pending.vertices + count > 4096 || pending.items + items > 1024 ||
        vertex_at + sizeof(Vertex) * count > 4U << 20 ||
        pending.key != draw_key(d))
      return false;
    auto lo = d.vertices[0].z, hi = lo;
    for (unsigned i = 1; i < d.count; ++i) {
      lo = std::min(lo, d.vertices[i].z);
      hi = std::max(hi, d.vertices[i].z);
    }
    if (pending.zmin != lo || pending.zmax != hi)
      return false;
    append_vertices(geometry, count, items, r);
    return true;
  }
  bool fail(std::string m) {
    if (pending.vertices && !device_failed && !flushing)
      (void)flush_batch();
    if (message.empty())
      message = std::move(m);
    return false;
  }
  bool check(VkResult r, const char *where) {
    if (r == VK_SUCCESS)
      return true;
    device_failed = true;
    return fail(std::string(where) + " failed (VkResult " + std::to_string(r) +
                ")");
  }
  ~Impl() {
    if (device) {
      if (!device_failed)
        (void)submit(SubmitReason::teardown);
      if (vkDeviceWaitIdle)
        vkDeviceWaitIdle(device);
      completed_serial = submitted_serial;
      reclaim();
      for (auto &s : surfaces)
        destroy(s.image);
      for (auto &t : textures)
        destroy(t.image);
      destroy(dummy);
      destroy(depth_dummy);
      destroy(output);
      for (CommandResources *r :
           {static_cast<CommandResources *>(this), &spare}) {
        destroy(r->vertices);
        destroy(r->staging);
#if REEMOTION_ENABLE_PROFILING
        if (r->queries)
          vkDestroyQueryPool(device, r->queries, nullptr);
#endif
        if (r->descriptors)
          vkDestroyDescriptorPool(device, r->descriptors, nullptr);
        if (r->fence)
          vkDestroyFence(device, r->fence, nullptr);
        if (r->command_pool)
          vkDestroyCommandPool(device, r->command_pool, nullptr);
      }
      destroy(read_buffer);
      destroy(raw_memory);
      destroy(linear_memory);
      destroy(clut_memory);
      destroy(feedback_memory);
      for (auto p : draw_pipelines)
        if (p)
          vkDestroyPipeline(device, p, nullptr);
      for (auto p : {scan_pipeline, compute_pipeline, raster_pipeline})
        if (p)
          vkDestroyPipeline(device, p, nullptr);
      for (auto p : {draw_layout, scan_layout, compute_layout, raster_layout})
        if (p)
          vkDestroyPipelineLayout(device, p, nullptr);
      for (auto p : {draw_pass, scan_pass})
        if (p)
          vkDestroyRenderPass(device, p, nullptr);
      for (auto p : {draw_set, scan_set, compute_set, raster_set})
        if (p)
          vkDestroyDescriptorSetLayout(device, p, nullptr);
      if (stable_descriptors)
        vkDestroyDescriptorPool(device, stable_descriptors, nullptr);
      if (sampler)
        vkDestroySampler(device, sampler, nullptr);
      destroy_swapchain();
      if (vkDestroyDevice)
        vkDestroyDevice(device, nullptr);
    }
    if (surface)
      vkDestroySurfaceKHR(instance, surface, nullptr);
    if (instance && vkDestroyInstance)
      vkDestroyInstance(instance, nullptr);
    if (loader)
      SDL_UnloadObject(loader);
  }
  void destroy(Buffer &b) {
    if (b.mapped)
      vkUnmapMemory(device, b.memory);
    if (b.handle)
      vkDestroyBuffer(device, b.handle, nullptr);
    if (b.memory)
      vkFreeMemory(device, b.memory, nullptr);
    b = {};
  }
  void destroy(Image &i) {
    for (auto &f : framebuffers)
      if (f.handle && (f.color == i.view || f.depth == i.view)) {
        vkDestroyFramebuffer(device, f.handle, nullptr);
        f = {};
      }
    if (i.framebuffer)
      vkDestroyFramebuffer(device, i.framebuffer, nullptr);
    if (i.view)
      vkDestroyImageView(device, i.view, nullptr);
    if (i.handle)
      vkDestroyImage(device, i.handle, nullptr);
    if (i.memory)
      vkFreeMemory(device, i.memory, nullptr);
    i = {};
  }
  void reclaim() {
    for (unsigned n = 0; n < retired_count;) {
      auto &r = retired[n];
      if (r.serial > completed_serial) {
        ++n;
        continue;
      }
      for (unsigned j = 0; j < r.count; ++j)
        vkDestroyFramebuffer(device, r.dependent[j], nullptr);
      destroy(r.image);
      r = retired[--retired_count];
      retired[retired_count] = {};
    }
  }
  bool wait_until(std::uint64_t target) {
    if (target <= completed_serial)
      return true;
    CommandResources *chosen = nullptr;
    for (auto *r : {static_cast<CommandResources *>(this), &spare})
      if (r->in_flight && r->serial >= target &&
          (!chosen || r->serial < chosen->serial))
        chosen = r;
    if (!chosen)
      return fail("GS completion does not name a submitted command");
    REEMOTION_GS_RECORD(++statistics.fence_waits);
    {
      GS_SCOPE(profile_wait, wait);
      if (!check(
              vkWaitForFences(device, 1, &chosen->fence, VK_TRUE, UINT64_MAX),
              "vkWaitForFences"))
        return false;
    }
    completed_serial = chosen->serial;
    for (auto *r : {static_cast<CommandResources *>(this), &spare})
      if (r->in_flight && r->serial <= completed_serial) {
#if REEMOTION_ENABLE_PROFILING
        gpu_collect(*r);
#endif
        r->in_flight = false;
      }
    reclaim();
    return true;
  }
  bool retirement_space() {
    reclaim();
    if (retired_count < retired.size())
      return true;
    std::uint64_t oldest = UINT64_MAX;
    for (unsigned n = 0; n < retired_count; ++n)
      oldest = std::min(oldest, retired[n].serial);
    return wait_until(oldest);
  }
  bool retire(Image &image, unsigned category = 0) {
    if (!image.handle)
      return true;
    // Callers flush accepted geometry and submit before replacing an image.
    // The last actual image use also protects its views/framebuffer references.
    if (image.last_submission > submitted_serial)
      return fail("GS image retirement precedes submission");
    if (!retirement_space())
      return false;
    auto &r = retired[retired_count++];
    r.image = image;
    r.category = category;
    r.serial = image.last_submission;
    for (auto &f : framebuffers)
      if (f.handle && (f.color == image.view || f.depth == image.view)) {
        r.dependent[r.count++] = f.handle;
        f = {};
      }
    image = {};
    REEMOTION_GS_RECORD(++statistics.retired_resources);
    REEMOTION_GS_RECORD(statistics.retired_peak = std::max<std::uint64_t>(
                            statistics.retired_peak, retired_count));
    REEMOTION_GS_RECORD(
        statistics.retired_bytes_peak = std::max<std::uint64_t>(
            statistics.retired_bytes_peak,
            retired_bytes(0) + retired_bytes(1) + retired_bytes(2)));
    reclaim();
    return true;
  }
  VkDeviceSize retired_bytes(unsigned category) const {
    VkDeviceSize bytes = 0;
    for (unsigned n = 0; n < retired_count; ++n)
      if (retired[n].category == category)
        bytes += retired[n].image.allocation_size;
    return bytes;
  }
  bool reclaim_budget(unsigned category) {
    std::uint64_t oldest = UINT64_MAX;
    for (unsigned n = 0; n < retired_count; ++n)
      if (retired[n].category == category)
        oldest = std::min(oldest, retired[n].serial);
    return oldest != UINT64_MAX && wait_until(oldest);
  }
  unsigned memory_type(unsigned allowed, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties p;
    vkGetPhysicalDeviceMemoryProperties(physical, &p);
    for (unsigned n = 0; n < p.memoryTypeCount; ++n)
      if ((allowed & (1u << n)) &&
          (p.memoryTypes[n].propertyFlags & flags) == flags)
        return n;
    fail("No suitable Vulkan memory type");
    return UINT32_MAX;
  }
  bool buffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage,
              bool host = true) {
    auto c = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    c.size = size;
    c.usage = usage;
    c.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!check(vkCreateBuffer(device, &c, nullptr, &b.handle),
               "vkCreateBuffer"))
      return false;
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(device, b.handle, &r);
    auto a = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    a.allocationSize = r.size;
    a.memoryTypeIndex = memory_type(
        r.memoryTypeBits, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                               : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    return a.memoryTypeIndex != UINT32_MAX &&
           check(vkAllocateMemory(device, &a, nullptr, &b.memory),
                 "vkAllocateMemory") &&
           check(vkBindBufferMemory(device, b.handle, b.memory, 0),
                 "vkBindBufferMemory") &&
           (!host ||
            check(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped),
                  "vkMapMemory"));
  }
  bool begin() {
    if (recording)
      return true;
    if (in_flight) {
      REEMOTION_GS_RECORD(++statistics.slot_waits);
      if (!wait_until(serial))
        return false;
    }
    if (!check(vkResetDescriptorPool(device, descriptors, 0),
               "vkResetDescriptorPool"))
      return false;
    if (!check(vkResetCommandBuffer(command, 0), "vkResetCommandBuffer"))
      return false;
    auto b = info<VkCommandBufferBeginInfo>(
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    b.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!check(vkBeginCommandBuffer(command, &b), "vkBeginCommandBuffer"))
      return false;
    graphics_state = {};
    compute_state = {};
    vertex_binding = {};
    scissor_valid = false;
    recording = true;
    return true;
  }
  void end_pass() {
    if (!flushing)
      (void)flush_batch();
    if (active_framebuffer) {
      vkCmdEndRenderPass(command);
      REEMOTION_GS_RECORD(++statistics.pass_ends);
#if REEMOTION_ENABLE_PROFILING
      gpu_end(pass_query);
      pass_query = UINT32_MAX;
#endif
      active_framebuffer = {};
      active_pass = {};
    }
  }
  bool submit([[maybe_unused]] SubmitReason reason = SubmitReason::finish,
              VkSemaphore wait = {}, VkSemaphore signal = {}) {
    if (!boundary())
      return false;
    const bool synchronous =
        reason != SubmitReason::present && reason != SubmitReason::arena &&
        reason != SubmitReason::vertices &&
        reason != SubmitReason::descriptors && reason != SubmitReason::eviction;
    if (!recording)
      return !synchronous || wait_until(submitted_serial);
    REEMOTION_GS_RECORD(profile_admit());
    REEMOTION_GS_RECORD(++submit_sequence);
    REEMOTION_GS_RECORD(++statistics.submit_reasons[unsigned(reason)]);
    REEMOTION_GS_RECORD(++statistics.submissions);
    GS_SCOPE(profile_submit, record);
    end_pass();
    if (!check(vkEndCommandBuffer(command), "vkEndCommandBuffer"))
      return false;
    recording = false;
    auto s = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    s.commandBufferCount = 1;
    s.pCommandBuffers = &command;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (wait) {
      s.waitSemaphoreCount = 1;
      s.pWaitSemaphores = &wait;
      s.pWaitDstStageMask = &stage;
    }
    if (signal) {
      s.signalSemaphoreCount = 1;
      s.pSignalSemaphores = &signal;
    }
    if (!check(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !check(vkQueueSubmit(queue, 1, &s, fence), "vkQueueSubmit"))
      return false;
    serial = ++submitted_serial;
    in_flight = true;
    if (!synchronous)
      REEMOTION_GS_RECORD(++statistics.async_submissions);
    if (synchronous && !wait_until(serial))
      return false;
#if REEMOTION_ENABLE_PROFILING
    profile_metrics(false, reason);
#endif
    std::swap(static_cast<CommandResources &>(*this), spare);
    vertex_at = 0;
    upload_at = 0;
    allocated_sets = cached_set_count = compute_set_count = 0;
    return true;
  }
  void barrier(VkImage image, VkImageLayout from = VK_IMAGE_LAYOUT_GENERAL,
               VkImageLayout to = VK_IMAGE_LAYOUT_GENERAL) {
    end_pass();
    REEMOTION_GS_RECORD(++statistics.barriers);
    auto b = info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    // Swapchain images are used only for transfer writes before presentation.
    b.srcAccessMask =
        from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
                          ? 0
                          : VK_ACCESS_TRANSFER_WRITE_BIT;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    // Acquisition waits at TRANSFER. Even an UNDEFINED/discard transition
    // must join that execution dependency before writing the acquired image.
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         to == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
                             ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT
                             : VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &b);
  }
  void use_image(Image &image, VkPipelineStageFlags stages,
                 VkAccessFlags access) {
    image.last_submission = submitted_serial + 1;
    VkPipelineStageFlags from{};
    VkAccessFlags source{};
    const bool dependency =
        image.access.dependency(stages, access, from, source);
    if (!dependency && image.layout == VK_IMAGE_LAYOUT_GENERAL)
      return;
    end_pass();
    auto b = info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    b.oldLayout = image.layout;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image.handle;
    b.srcAccessMask = source;
    b.dstAccessMask = access;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command,
                         from ? from : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         stages, 0, 0, nullptr, 0, nullptr, 1, &b);
    image.layout = VK_IMAGE_LAYOUT_GENERAL;
    REEMOTION_GS_RECORD(++statistics.barriers);
  }
  void use_buffer(Buffer &buffer, VkPipelineStageFlags stages,
                  VkAccessFlags access) {
    VkPipelineStageFlags from{};
    VkAccessFlags source{};
    if (!buffer.access.dependency(stages, access, from, source))
      return;
    end_pass();
    auto b =
        info<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
    b.srcAccessMask = source;
    b.dstAccessMask = access;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.buffer = buffer.handle;
    b.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(command, from, stages, 0, 0, nullptr, 1, &b, 0,
                         nullptr);
    REEMOTION_GS_RECORD(++statistics.barriers);
  }
  bool image(Image &i, unsigned w, unsigned h, VkFormat format,
             VkRenderPass pass) {
    VkImageFormatProperties supported{};
    const auto usage =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        (format == VK_FORMAT_R8_UINT ? 0u
         : format == VK_FORMAT_R8G8B8A8_UINT || format == VK_FORMAT_R32_UINT
             ? (config->interlock() ? VK_IMAGE_USAGE_STORAGE_BIT
                                    : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                          VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)
             : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    if (!check(vkGetPhysicalDeviceImageFormatProperties(
                   physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                   usage, 0, &supported),
               "GS image format query"))
      return false;
    if (!w || !h || w > supported.maxExtent.width ||
        h > supported.maxExtent.height)
      return fail("GS image extent is unsupported");
    auto c = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    c.imageType = VK_IMAGE_TYPE_2D;
    c.format = format;
    c.extent = {w, h, 1};
    c.mipLevels = c.arrayLayers = 1;
    c.samples = VK_SAMPLE_COUNT_1_BIT;
    c.tiling = VK_IMAGE_TILING_OPTIMAL;
    c.usage = usage;
    c.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!check(vkCreateImage(device, &c, nullptr, &i.handle), "vkCreateImage"))
      return false;
    i.w = w;
    i.h = h;
    i.format = format;
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(device, i.handle, &r);
    i.allocation_size = r.size;
    auto a = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    a.allocationSize = r.size;
    a.memoryTypeIndex =
        memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (a.memoryTypeIndex == UINT32_MAX ||
        !check(vkAllocateMemory(device, &a, nullptr, &i.memory),
               "vkAllocateMemory") ||
        !check(vkBindImageMemory(device, i.handle, i.memory, 0),
               "vkBindImageMemory"))
      return false;
    auto v =
        info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    v.image = i.handle;
    v.viewType = VK_IMAGE_VIEW_TYPE_2D;
    v.format = format;
    v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (!check(vkCreateImageView(device, &v, nullptr, &i.view),
               "vkCreateImageView"))
      return false;
    if (pass && (pass != draw_pass || config->interlock())) {
      auto f = info<VkFramebufferCreateInfo>(
          VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
      f.renderPass = pass;
      const bool storage_target = pass == draw_pass && config->interlock();
      f.attachmentCount = storage_target ? 0 : 1;
      f.pAttachments = storage_target ? nullptr : &i.view;
      f.width = w;
      f.height = h;
      f.layers = 1;
      if (!check(vkCreateFramebuffer(device, &f, nullptr, &i.framebuffer),
                 "vkCreateFramebuffer"))
        return false;
    }
    if (!begin())
      return false;
    use_image(i, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(command, i.handle, VK_IMAGE_LAYOUT_GENERAL, &zero, 1,
                         &range);
    return true;
  }
  bool renderpass(VkRenderPass &p, bool draw) {
    const bool ordered = draw && !config->interlock();
    const bool storage_target = draw && config->interlock();
    VkAttachmentDescription a{};
    a.format = draw ? VK_FORMAT_R8G8B8A8_UINT : VK_FORMAT_R8G8B8A8_UNORM;
    a.samples = VK_SAMPLE_COUNT_1_BIT;
    a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    std::array<VkAttachmentDescription, 2> attachments{a, a};
    attachments[1].format = VK_FORMAT_R32_UINT;
    std::array<VkAttachmentReference, 2> colors{
        {{0, VK_IMAGE_LAYOUT_GENERAL}, {1, VK_IMAGE_LAYOUT_GENERAL}}};
    const unsigned attachment_count = storage_target ? 0 : ordered ? 2 : 1;
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = attachment_count;
    sub.pColorAttachments = storage_target ? nullptr : colors.data();
    if (ordered) {
      sub.flags =
          VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT;
      sub.inputAttachmentCount = 2;
      sub.pInputAttachments = colors.data();
    }
    std::array<VkSubpassDependency, 2> dep{};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT |
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT |
                           VK_ACCESS_SHADER_WRITE_BIT |
                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[0].dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT |
                           VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                           VK_ACCESS_SHADER_READ_BIT |
                           VK_ACCESS_SHADER_WRITE_BIT;
    dep[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    dep[1] = dep[0];
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    std::swap(dep[1].srcStageMask, dep[1].dstStageMask);
    std::swap(dep[1].srcAccessMask, dep[1].dstAccessMask);
    auto c =
        info<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    c.attachmentCount = attachment_count;
    c.pAttachments = storage_target ? nullptr : attachments.data();
    c.subpassCount = 1;
    c.pSubpasses = &sub;
    c.dependencyCount = 2;
    c.pDependencies = dep.data();
    return check(vkCreateRenderPass(device, &c, nullptr, &p),
                 "vkCreateRenderPass");
  }
  VkShaderModule shader(const unsigned char *bytes, std::size_t size) {
    std::vector<std::uint32_t> words(size / 4);
    std::memcpy(words.data(), bytes, size);
    auto c = info<VkShaderModuleCreateInfo>(
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    c.codeSize = size;
    c.pCode = words.data();
    VkShaderModule m{};
    check(vkCreateShaderModule(device, &c, nullptr, &m),
          "vkCreateShaderModule");
    return m;
  }
  bool pipeline(bool scan, std::uint32_t features = 0) {
    VkShaderModule vs =
        scan ? shader(reemotion_gs_scan_vert, reemotion_gs_scan_vert_len)
             : shader(reemotion_gs_draw_vert, reemotion_gs_draw_vert_len);
    VkShaderModule fs =
        scan ? shader(reemotion_gs_scan_frag, reemotion_gs_scan_frag_len)
        : config->interlock()
            ? shader(reemotion_gs_draw_interlock_frag,
                     reemotion_gs_draw_interlock_frag_len)
            : shader(reemotion_gs_draw_frag, reemotion_gs_draw_frag_len);
    if (!vs || !fs)
      return false;
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    for (unsigned n = 0; n < 2; ++n) {
      stages[n] = info<VkPipelineShaderStageCreateInfo>(
          VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
      stages[n].stage =
          n ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
      stages[n].module = n ? fs : vs;
      stages[n].pName = "main";
    }
    const std::array<VkBool32, 3> enabled{
        bool(features & 1), bool(features & 2), bool(features & 4)};
    const std::array<VkSpecializationMapEntry, 3> entries{
        {{0, 0, sizeof(VkBool32)},
         {1, sizeof(VkBool32), sizeof(VkBool32)},
         {2, 2 * sizeof(VkBool32), sizeof(VkBool32)}}};
    const VkSpecializationInfo specialization{3, entries.data(),
                                              sizeof(enabled), enabled.data()};
    stages[1].pSpecializationInfo = scan ? nullptr : &specialization;
    auto vi = info<VkPipelineVertexInputStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    VkVertexInputBindingDescription binding{0, sizeof(Vertex),
                                            VK_VERTEX_INPUT_RATE_VERTEX};
    std::array<VkVertexInputAttributeDescription, 6> attrs{
        {{0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, x)},
         {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, u)},
         {2, 0, VK_FORMAT_R32_UINT, offsetof(Vertex, color)},
         {3, 0, VK_FORMAT_R32_UINT, offsetof(Vertex, z)},
         {4, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, s)},
         {5, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, fog)}}};
    if (!scan) {
      vi.vertexBindingDescriptionCount = 1;
      vi.pVertexBindingDescriptions = &binding;
      vi.vertexAttributeDescriptionCount = attrs.size();
      vi.pVertexAttributeDescriptions = attrs.data();
    }
    auto ia = info<VkPipelineInputAssemblyStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = info<VkPipelineViewportStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = viewport.scissorCount = 1;
    auto raster = info<VkPipelineRasterizationStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1;
    auto samples = info<VkPipelineMultisampleStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    auto blend = info<VkPipelineColorBlendStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = 15;
    std::array<VkPipelineColorBlendAttachmentState, 2> blend_attachments{
        attachment, attachment};
    const bool storage_target = !scan && config->interlock();
    blend.attachmentCount = storage_target ? 0 : scan ? 1 : 2;
    blend.pAttachments = storage_target ? nullptr : blend_attachments.data();
    if (!scan && !config->interlock())
      blend.flags =
          VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;
    std::array<VkDynamicState, 2> dynamic{VK_DYNAMIC_STATE_VIEWPORT,
                                          VK_DYNAMIC_STATE_SCISSOR};
    auto ds = info<VkPipelineDynamicStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    ds.dynamicStateCount = dynamic.size();
    ds.pDynamicStates = dynamic.data();
    auto c = info<VkGraphicsPipelineCreateInfo>(
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    c.stageCount = 2;
    c.pStages = stages.data();
    c.pVertexInputState = &vi;
    c.pInputAssemblyState = &ia;
    c.pViewportState = &viewport;
    c.pRasterizationState = &raster;
    c.pMultisampleState = &samples;
    c.pColorBlendState = &blend;
    c.pDynamicState = &ds;
    c.layout = scan ? scan_layout : draw_layout;
    c.renderPass = scan ? scan_pass : draw_pass;
    auto status = vkCreateGraphicsPipelines(device, {}, 1, &c, nullptr,
                                            scan ? &scan_pipeline
                                                 : &draw_pipelines[features]);
    vkDestroyShaderModule(device, vs, nullptr);
    vkDestroyShaderModule(device, fs, nullptr);
    return check(status, "vkCreateGraphicsPipelines");
  }
  void destroy_swapchain() {
    for (auto s : render_done)
      vkDestroySemaphore(device, s, nullptr);
    render_done.clear();
    swap_images.clear();
    if (acquired)
      vkDestroySemaphore(device, acquired, nullptr);
    if (spare.acquired)
      vkDestroySemaphore(device, spare.acquired, nullptr);
    acquired = {};
    spare.acquired = {};
    if (swapchain)
      vkDestroySwapchainKHR(device, swapchain, nullptr);
    swapchain = {};
  }
  bool make_swapchain() {
    if (!surface)
      return true;
    if (!submit(SubmitReason::resize) ||
        !check(vkDeviceWaitIdle(device), "vkDeviceWaitIdle"))
      return false;
    destroy_swapchain();
    int w, h;
    SDL_Vulkan_GetDrawableSize(window, &w, &h);
    if (w <= 0 || h <= 0)
      return true;
    VkSurfaceCapabilitiesKHR caps{};
    if (!check(
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps),
            "surface capabilities"))
      return false;
    unsigned n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, formats.data());
    auto f = std::find_if(formats.begin(), formats.end(), [](auto v) {
      return v.format == VK_FORMAT_B8G8R8A8_UNORM ||
             v.format == VK_FORMAT_R8G8B8A8_UNORM;
    });
    if (f == formats.end())
      return fail("No UNORM swapchain format");
    swap_format = f->format;
    unsigned mode_count = 0;
    if (!check(vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface,
                                                         &mode_count, nullptr),
               "surface present mode count") ||
        !mode_count)
      return fail("Cannot enumerate surface present modes");
    std::vector<VkPresentModeKHR> modes(mode_count);
    if (!check(vkGetPhysicalDeviceSurfacePresentModesKHR(
                   physical, surface, &mode_count, modes.data()),
               "surface present modes"))
      return false;
    modes.resize(mode_count);
    const auto present_mode = select_present_mode(modes);
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
      return fail("Swapchain transfer destination is unsupported");
    swap_size =
        caps.currentExtent.width != UINT32_MAX
            ? caps.currentExtent
            : VkExtent2D{std::clamp(unsigned(w), caps.minImageExtent.width,
                                    caps.maxImageExtent.width),
                         std::clamp(unsigned(h), caps.minImageExtent.height,
                                    caps.maxImageExtent.height)};
    auto c = info<VkSwapchainCreateInfoKHR>(
        VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    c.surface = surface;
    c.minImageCount =
        std::max(present_mode == VK_PRESENT_MODE_MAILBOX_KHR ? 3u : 2u,
                 caps.minImageCount);
    if (caps.maxImageCount)
      c.minImageCount = std::min(c.minImageCount, caps.maxImageCount);
    c.imageFormat = f->format;
    c.imageColorSpace = f->colorSpace;
    c.imageExtent = swap_size;
    c.imageArrayLayers = 1;
    c.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    c.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    c.preTransform = caps.currentTransform;
    c.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & c.compositeAlpha))
      c.compositeAlpha = VkCompositeAlphaFlagBitsKHR(
          caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1));
    c.presentMode = present_mode;
    c.clipped = VK_TRUE;
    if (!check(vkCreateSwapchainKHR(device, &c, nullptr, &swapchain),
               "vkCreateSwapchainKHR"))
      return false;
    support::log(
        support::LogLevel::info, "gs",
        "Swapchain created; present_mode={} size={}x{} requested_images={}",
        present_mode == VK_PRESENT_MODE_MAILBOX_KHR     ? "mailbox"
        : present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate"
                                                        : "fifo",
        swap_size.width, swap_size.height, c.minImageCount);
    vkGetSwapchainImagesKHR(device, swapchain, &n, nullptr);
    swap_images.resize(n);
    vkGetSwapchainImagesKHR(device, swapchain, &n, swap_images.data());
    render_done.resize(n);
    auto sem =
        info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    if (!check(vkCreateSemaphore(device, &sem, nullptr, &acquired),
               "vkCreateSemaphore") ||
        !check(vkCreateSemaphore(device, &sem, nullptr, &spare.acquired),
               "vkCreateSemaphore"))
      return false;
    for (auto &s : render_done)
      if (!check(vkCreateSemaphore(device, &sem, nullptr, &s),
                 "vkCreateSemaphore"))
        return false;
    return true;
  }
  bool init() {
    if (window)
      get_instance = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
          SDL_Vulkan_GetVkGetInstanceProcAddr());
    else {
      loader = SDL_LoadObject("libvulkan.so.1");
      if (loader)
        get_instance = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            SDL_LoadFunction(loader, "vkGetInstanceProcAddr"));
    }
    if (!get_instance)
      return fail("Cannot load Vulkan: " + std::string(SDL_GetError()));
#define GS_VK_GLOBAL(name)                                                     \
  name = reinterpret_cast<PFN_##name>(get_instance({}, #name));                \
  if (!name)                                                                   \
    return fail("Missing Vulkan function " #name);
#define GS_VK_INSTANCE(name)
#define GS_VK_DEVICE(name)
#include "vulkan_functions.inc"
#undef GS_VK_GLOBAL
#undef GS_VK_INSTANCE
#undef GS_VK_DEVICE

    std::vector<const char *> instance_extensions;
    if (window) {
      unsigned n = 0;
      if (!SDL_Vulkan_GetInstanceExtensions(window, &n, nullptr))
        return fail(SDL_GetError());
      instance_extensions.resize(n);
      if (!SDL_Vulkan_GetInstanceExtensions(window, &n,
                                            instance_extensions.data()))
        return fail(SDL_GetError());
    }
    auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "ReEmotion";
    app.apiVersion = VK_API_VERSION_1_2;
    auto ic =
        info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ic.pApplicationInfo = &app;
    ic.enabledExtensionCount = instance_extensions.size();
    ic.ppEnabledExtensionNames = instance_extensions.data();
    if (!check(vkCreateInstance(&ic, nullptr, &instance), "vkCreateInstance"))
      return false;
#define GS_VK_GLOBAL(name)
#define GS_VK_INSTANCE(name)                                                   \
  name = reinterpret_cast<PFN_##name>(get_instance(instance, #name));          \
  if (!name && (window || std::string_view(#name).find("KHR") ==               \
                              std::string_view::npos))                         \
    return fail("Missing Vulkan function " #name);
#define GS_VK_DEVICE(name)
#include "vulkan_functions.inc"
#undef GS_VK_GLOBAL
#undef GS_VK_INSTANCE
#undef GS_VK_DEVICE
    if (window && !SDL_Vulkan_CreateSurface(window, instance, &surface))
      return fail(SDL_GetError());
    unsigned n = 0;
    if (!check(vkEnumeratePhysicalDevices(instance, &n, nullptr),
               "vkEnumeratePhysicalDevices"))
      return false;
    std::vector<VkPhysicalDevice> devices(n);
    if (!check(vkEnumeratePhysicalDevices(instance, &n, devices.data()),
               "vkEnumeratePhysicalDevices"))
      return false;
    devices.resize(n);
    std::string unsupported = "No Vulkan graphics device is available";
    for (auto p : devices) {
      auto queried = RenderConfig::query(
          p, vkEnumerateDeviceExtensionProperties, vkGetPhysicalDeviceFeatures2,
          vkGetPhysicalDeviceProperties,
          vkGetPhysicalDeviceImageFormatProperties, bool(surface),
          index_storage == IndexCacheStorage::automatic);
      if (!queried) {
        unsupported = queried.error().message;
        continue;
      }
      unsigned count = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(p, &count, nullptr);
      std::vector<VkQueueFamilyProperties> queues(count);
      vkGetPhysicalDeviceQueueFamilyProperties(p, &count, queues.data());
      for (unsigned q = 0; q < count; ++q) {
        VkBool32 present = VK_TRUE;
        if (surface && !check(vkGetPhysicalDeviceSurfaceSupportKHR(
                                  p, q, surface, &present),
                              "vkGetPhysicalDeviceSurfaceSupportKHR"))
          return false;
        if (queues[q].queueCount &&
            (queues[q].queueFlags &
             (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT) &&
            present) {
          physical = p;
          family = q;
#if REEMOTION_ENABLE_PROFILING
          timestamp_bits = std::min(queues[q].timestampValidBits, 64u);
          VkPhysicalDeviceProperties props{};
          vkGetPhysicalDeviceProperties(p, &props);
          timestamp_period = props.limits.timestampPeriod;
          if (!(timestamp_period > 0) || !std::isfinite(timestamp_period))
            timestamp_bits = 0;
#endif
          config = std::move(*queried);
          break;
        }
      }
      if (physical)
        break;
      unsupported =
          "Vulkan device has no combined graphics/compute/presentation queue";
    }
    if (!physical)
      return fail(unsupported);
    support::log(support::LogLevel::info, "gs",
                 "Vulkan device: {}; render path: {}", config->device_name(),
                 config->path_name());
    std::array<const char *, 2> extensions{config->extension(),
                                           VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    auto order = info<
        VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT);
    auto interlock = info<VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT);
    VkPhysicalDeviceFeatures enabled{};
    if (config->interlock()) {
      interlock.fragmentShaderPixelInterlock = VK_TRUE;
      enabled.fragmentStoresAndAtomics = VK_TRUE;
      enabled.shaderStorageImageExtendedFormats = VK_TRUE;
    } else {
      order.rasterizationOrderColorAttachmentAccess = VK_TRUE;
    }
    float priority = 1;
    auto qc = info<VkDeviceQueueCreateInfo>(
        VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qc.queueFamilyIndex = family;
    qc.queueCount = 1;
    qc.pQueuePriorities = &priority;
    auto dc = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    dc.pNext = config->interlock() ? static_cast<void *>(&interlock)
                                   : static_cast<void *>(&order);
    dc.pEnabledFeatures = &enabled;
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    dc.enabledExtensionCount = surface ? 2 : 1;
    dc.ppEnabledExtensionNames = extensions.data();
    if (!check(vkCreateDevice(physical, &dc, nullptr, &device),
               "vkCreateDevice"))
      return false;
    // Core trampolines are resolved only after device extensions are enabled.
#define GS_VK_GLOBAL(name)
#define GS_VK_INSTANCE(name)
#define GS_VK_DEVICE(name)                                                     \
  name = reinterpret_cast<PFN_##name>(get_instance(instance, #name));          \
  if (!name && (window || std::string_view(#name).find("KHR") ==               \
                              std::string_view::npos))                         \
    return fail("Missing Vulkan function " #name);
#include "vulkan_functions.inc"
#undef GS_VK_GLOBAL
#undef GS_VK_INSTANCE
#undef GS_VK_DEVICE
    vkGetDeviceQueue(device, family, 0, &queue);
    auto cp = info<VkCommandPoolCreateInfo>(
        VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    cp.queueFamilyIndex = family;
    cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    auto ca = info<VkCommandBufferAllocateInfo>(
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount = 1;
    auto fc = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    for (auto *r : {static_cast<CommandResources *>(this), &spare}) {
      if (!check(vkCreateCommandPool(device, &cp, nullptr, &r->command_pool),
                 "vkCreateCommandPool"))
        return false;
      ca.commandPool = r->command_pool;
      if (!check(vkAllocateCommandBuffers(device, &ca, &r->command),
                 "vkAllocateCommandBuffers") ||
          !check(vkCreateFence(device, &fc, nullptr, &r->fence),
                 "vkCreateFence"))
        return false;
    }
    std::array<VkDescriptorSetLayoutBinding, 5> b{
        {{0, config->destination_type(), 1, VK_SHADER_STAGE_FRAGMENT_BIT,
          nullptr},
         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 7,
          VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
         {2, config->destination_type(), 1, VK_SHADER_STAGE_FRAGMENT_BIT,
          nullptr},
         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
          nullptr},
         {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
          nullptr}}};
    auto sc = info<VkDescriptorSetLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    sc.bindingCount = b.size();
    sc.pBindings = b.data();
    if (!check(vkCreateDescriptorSetLayout(device, &sc, nullptr, &draw_set),
               "draw descriptor layout"))
      return false;
    b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
            VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    sc.bindingCount = 1;
    if (!check(vkCreateDescriptorSetLayout(device, &sc, nullptr, &scan_set),
               "scan descriptor layout"))
      return false;
    std::array<VkDescriptorPoolSize, 3> sizes{
        {{config->destination_type(), 16384},
         {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384},
         {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32768}}};
    auto pool = info<VkDescriptorPoolCreateInfo>(
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.maxSets = 8192;
    pool.poolSizeCount = sizes.size();
    pool.pPoolSizes = sizes.data();
    for (auto *r : {static_cast<CommandResources *>(this), &spare})
      if (!check(
              vkCreateDescriptorPool(device, &pool, nullptr, &r->descriptors),
              "vkCreateDescriptorPool"))
        return false;
    // Raw VRAM, upload/linear/CLUT buffers and the dummy sampler are stable for
    // the renderer's lifetime. Their two compute sets survive field
    // submissions; source-image sets retain the existing fence-scoped pool and
    // cache.
    const std::array<VkDescriptorPoolSize, 2> stable_sizes{
        {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16},
         {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}}};
    pool.maxSets = 4;
    pool.poolSizeCount = stable_sizes.size();
    pool.pPoolSizes = stable_sizes.data();
    if (!check(
            vkCreateDescriptorPool(device, &pool, nullptr, &stable_descriptors),
            "stable compute descriptor pool"))
      return false;
    VkPushConstantRange range{
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    auto pl = info<VkPipelineLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &draw_set;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    if (!check(vkCreatePipelineLayout(device, &pl, nullptr, &draw_layout),
               "draw pipeline layout"))
      return false;
    range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    pl.pSetLayouts = &scan_set;
    if (!check(vkCreatePipelineLayout(device, &pl, nullptr, &scan_layout),
               "scan pipeline layout"))
      return false;
    auto sa = info<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sa.magFilter = sa.minFilter = VK_FILTER_NEAREST;
    sa.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sa.addressModeU = sa.addressModeV = sa.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    for (auto *r : {static_cast<CommandResources *>(this), &spare})
      if (!buffer(r->vertices, 4U << 20, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) ||
          !buffer(r->staging, 16U << 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
        return false;
    if (!check(vkCreateSampler(device, &sa, nullptr, &sampler),
               "vkCreateSampler") ||
        !renderpass(draw_pass, true) || !renderpass(scan_pass, false) ||
        !pipeline(false, 0) || !pipeline(false, 1) || !pipeline(false, 2) ||
        !pipeline(false, 3) || !pipeline(false, 6) || !pipeline(false, 7) ||
        !pipeline(true) ||
        !buffer(read_buffer, 16U << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        !buffer(raw_memory, local_bytes,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                false) ||
        !buffer(linear_memory, 16U << 20,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                false) ||
        !buffer(clut_memory, 2048,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                false) ||
        !init_compute() || !init_raster() ||
        !image(dummy, 1, 1, VK_FORMAT_R8G8B8A8_UINT, {}) ||
        !image(depth_dummy, config->interlock() ? 1 : 2048,
               config->interlock() ? 1 : 2048, VK_FORMAT_R32_UINT, {}))
      return false;
    vkCmdFillBuffer(command, raw_memory.handle, 0, VK_WHOLE_SIZE, 0);
    vkCmdFillBuffer(command, clut_memory.handle, 0, VK_WHOLE_SIZE, 0);
    raw_memory.access = {VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         VK_ACCESS_TRANSFER_WRITE_BIT};
    clut_memory.access = raw_memory.access;
    return submit(SubmitReason::initialize) && make_swapchain();
  }
  bool init_compute() {
    std::array<VkDescriptorSetLayoutBinding, 5> bindings{};
    for (unsigned n = 0; n < bindings.size(); ++n)
      bindings[n] = {n,
                     n == 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                            : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                     1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    auto c = info<VkDescriptorSetLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    c.bindingCount = bindings.size();
    c.pBindings = bindings.data();
    if (!check(vkCreateDescriptorSetLayout(device, &c, nullptr, &compute_set),
               "compute descriptor layout"))
      return false;
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    auto l = info<VkPipelineLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    l.setLayoutCount = 1;
    l.pSetLayouts = &compute_set;
    l.pushConstantRangeCount = 1;
    l.pPushConstantRanges = &range;
    if (!check(vkCreatePipelineLayout(device, &l, nullptr, &compute_layout),
               "compute pipeline layout"))
      return false;
    auto module =
        shader(reemotion_gs_memory_comp, reemotion_gs_memory_comp_len);
    if (!module)
      return false;
    auto pipeline = info<VkComputePipelineCreateInfo>(
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    pipeline.stage = info<VkPipelineShaderStageCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = module;
    pipeline.stage.pName = "main";
    pipeline.layout = compute_layout;
    const bool ok = check(vkCreateComputePipelines(device, {}, 1, &pipeline,
                                                   nullptr, &compute_pipeline),
                          "compute pipeline");
    vkDestroyShaderModule(device, module, nullptr);
    return ok;
  }
  bool init_raster() {
    const std::array<VkDescriptorSetLayoutBinding, 4> bindings{
        {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
          nullptr},
         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 7,
          VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
          nullptr},
         {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
          nullptr}}};
    auto c = info<VkDescriptorSetLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    c.bindingCount = bindings.size();
    c.pBindings = bindings.data();
    if (!check(vkCreateDescriptorSetLayout(device, &c, nullptr, &raster_set),
               "raw raster descriptor layout"))
      return false;
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    auto layout = info<VkPipelineLayoutCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &raster_set;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!check(vkCreatePipelineLayout(device, &layout, nullptr, &raster_layout),
               "raw raster pipeline layout"))
      return false;
    auto module =
        shader(reemotion_gs_raster_comp, reemotion_gs_raster_comp_len);
    if (!module)
      return false;
    auto pipeline = info<VkComputePipelineCreateInfo>(
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    pipeline.stage = info<VkPipelineShaderStageCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = module;
    pipeline.stage.pName = "main";
    pipeline.layout = raster_layout;
    const bool ok = check(vkCreateComputePipelines(device, {}, 1, &pipeline,
                                                   nullptr, &raster_pipeline),
                          "raw raster pipeline");
    vkDestroyShaderModule(device, module, nullptr);
    return ok;
  }
  void
  memory_barrier(VkPipelineStageFlags from = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                 VkPipelineStageFlags to = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) {
    end_pass();
    REEMOTION_GS_RECORD(++statistics.barriers);
    auto b = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(command, from, to, 0, 1, &b, 0, nullptr, 0, nullptr);
  }
  bool reserve(std::size_t bytes = 0) {
    if (bytes > (16U << 20))
      return fail("GS upload exceeds arena capacity");
    if (upload_at + bytes > (16U << 20) || allocated_sets >= 8192)
      if (!submit(SubmitReason::arena))
        return false;
    return begin();
  }
  VkDescriptorSet allocate(VkDescriptorSetLayout layout, bool stable = false) {
    auto a = info<VkDescriptorSetAllocateInfo>(
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    a.descriptorPool = stable ? stable_descriptors : descriptors;
    a.descriptorSetCount = 1;
    a.pSetLayouts = &layout;
    VkDescriptorSet set{};
    if (!check(vkAllocateDescriptorSets(device, &a, &set),
               "vkAllocateDescriptorSets"))
      return {};
    if (!stable)
      ++allocated_sets;
    return set;
  }
  VkDescriptorSet compute_descriptor(Image *source, bool feedback = false) {
    if (!source && stable_compute_sets[unsigned(feedback)])
      return stable_compute_sets[unsigned(feedback)];
    const auto view = source ? source->view : dummy.view;
    const auto auxiliary =
        feedback ? feedback_memory.handle : clut_memory.handle;
    for (unsigned n = 0; n < compute_set_count; ++n)
      if (compute_sets[n].source == view &&
          compute_sets[n].auxiliary == auxiliary)
        return compute_sets[n].set;
    auto set = allocate(compute_set, !source);
    if (!set)
      return {};
    std::array<VkDescriptorBufferInfo, 4> buffers{
        {{raw_memory.handle, 0, local_bytes},
         {staging.handle, 0, 16U << 20},
         {linear_memory.handle, 0, 16U << 20},
         {auxiliary, 0, feedback ? 32U << 20 : 2048}}};
    VkDescriptorImageInfo image{sampler, view, VK_IMAGE_LAYOUT_GENERAL};
    std::array<VkWriteDescriptorSet, 5> writes{};
    for (unsigned n = 0; n < writes.size(); ++n) {
      writes[n] =
          info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
      writes[n].dstSet = set;
      writes[n].dstBinding = n;
      writes[n].descriptorCount = 1;
      writes[n].descriptorType = n == 4
                                     ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                     : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      if (n == 4)
        writes[n].pImageInfo = &image;
      else
        writes[n].pBufferInfo = &buffers[n];
    }
    vkUpdateDescriptorSets(device, writes.size(), writes.data(), 0, nullptr);
    REEMOTION_GS_RECORD(++statistics.descriptor_updates);
    if (!source)
      stable_compute_sets[unsigned(feedback)] = set;
    else if (compute_set_count < compute_sets.size())
      compute_sets[compute_set_count++] = {view, auxiliary, set};
    return set;
  }
  bool dispatch(const std::array<std::array<std::uint32_t, 4>, 8> &p,
                unsigned count, Image *source = nullptr,
                bool feedback = false) {
    REEMOTION_GS_RECORD(profile_admit());
    if (!boundary())
      return false;
    constexpr unsigned batch_limit = 65535u * 64u;
    const bool legacy = p[0][0] < 7;
    if (!count)
      return true;
    if (!legacy && count > batch_limit)
      return fail("Invalid GS compute dispatch extent");
    if (!reserve())
      return false;
    end_pass();
    const auto op = p[0][0];
    constexpr auto compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    constexpr auto read = VK_ACCESS_SHADER_READ_BIT;
    constexpr auto write = VK_ACCESS_SHADER_WRITE_BIT;
    use_buffer(raw_memory, compute,
               op == 0 || op == 3 || op == 5 || op == 8 ? read | write : read);
    if (op == 1 || op == 2 || op == 6 || op == 7)
      use_buffer(linear_memory, compute, write);
    if (op == 4)
      use_buffer(clut_memory, compute, read | write);
    if (op == 9)
      use_buffer(feedback_memory, compute, write);
    if (op == 8)
      use_buffer(feedback_memory, compute, read);
    if (source)
      use_image(*source, compute, read);
    const auto set = compute_descriptor(source, feedback);
    if (!set)
      return false;

    bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, compute_pipeline);

    bind_descriptor(VK_PIPELINE_BIND_POINT_COMPUTE, compute_layout, set);
#if REEMOTION_ENABLE_PROFILING
    const auto gpu_range = gpu_begin(
        p[0][0] >= 7 && p[0][0] <= 9 ? Phase::gpu_scan : Phase::gpu_convert);
#endif
    for (unsigned first = 0; first < count;) {
      const auto batch = std::min(batch_limit, count - first);
      auto parameters = p;
      if (legacy)
        parameters[7][3] += first;

      push_constants(VK_PIPELINE_BIND_POINT_COMPUTE, compute_layout,
                     VK_SHADER_STAGE_COMPUTE_BIT, 128, parameters.data());
      REEMOTION_GS_RECORD(statistics.compute_dispatches += 1);
      vkCmdDispatch(command, (batch + 63) / 64, 1, 1);
      first += batch;
    }
#if REEMOTION_ENABLE_PROFILING
    gpu_end(gpu_range);
#endif
    return true;
  }
  static unsigned lanes(std::uint32_t mask) {
    unsigned result = 0;
    for (unsigned n = 0; n < 8; ++n)
      if (mask & (15u << (n * 4)))
        result |= 1u << n;
    return result;
  }
  std::optional<Footprint> footprint(unsigned psm, unsigned base,
                                     unsigned width, unsigned x, unsigned y,
                                     unsigned w, unsigned h,
                                     std::bitset<512> *shared_tiles = nullptr,
                                     bool texture_zero_pitch = false) {
    const auto pw = page_width(psm), ph = page_height(psm);
    if ((!width && !texture_zero_pitch) || width % 64 || width > 4032 || !w ||
        !h || x + w > 8192 || y + h > 8192 || base >= local_bytes) {
      fail("Unsupported GS local-memory view dimensions/pitch");
      return {};
    }
    Footprint f;
    std::bitset<512> local_tiles;
    auto &tiles = shared_tiles ? *shared_tiles : local_tiles;
    f.lanes = source_lanes(psm);
    for (unsigned py = y / ph; py <= (y + h - 1) / ph; ++py)
      for (unsigned px = x / pw; px <= (x + w - 1) / pw; ++px) {
        const auto at = std::uint64_t(base) +
                        (std::uint64_t(py) * (width / pw) + px) * 8192;
        const auto tile = ((std::uint64_t(py) * (width / pw) + px) & 511u);
        if (tiles.test(tile))
          f.aliased = true;
        tiles.set(tile);
        f.pages.set((at / 8192) & 511u);
        f.pages.set(((at + 8191) / 8192) & 511u);
      }
    return f;
  }
  static bool intersects(const Footprint &a, const Footprint &b) {
    return (a.lanes & b.lanes) && (a.pages & b.pages).any();
  }
  void written(const Footprint &f, Surface *except = nullptr) {
    for (auto &t : textures)
      if (t.image.handle && intersects(f, t.footprint))
        t.valid = false;
    for (auto &s : surfaces)
      if (&s != except && s.image.handle && intersects(f, s.footprint))
        s.valid = false;
  }
  bool flush_surface(Surface &s) {
    if (pending.vertices && !flush_batch())
      return false;
    if (!s.dirty_mask)
      return true;
    REEMOTION_GS_RECORD(statistics.alias_pixels +=
                        (s.dirty_rectangle[2] - s.dirty_rectangle[0]) *
                        (s.dirty_rectangle[3] - s.dirty_rectangle[1]));
    std::array<std::array<std::uint32_t, 4>, 8> p{};
    p[0] = {3, s.psm, s.base, s.width};
    const auto &r = s.dirty_rectangle;
    p[1] = {r[0], r[1], r[2] - r[0], r[3] - r[1]};
    p[2][2] = !s.depth;
    p[2][3] = s.dirty_mask;
    if (!dispatch(p, p[1][2] * p[1][3], &s.image))
      return false;
    s.dirty_mask = 0;
    s.dirty_footprint = {};
    return true;
  }
  bool dirty(Surface &s, const Footprint &written_pixels,
             const std::array<unsigned, 4> &rectangle, std::uint32_t mask) {
    if (!mask)
      return true;
    if (!s.dirty_mask) {
      s.dirty_rectangle = rectangle;
      s.dirty_footprint = written_pixels;
    } else {
      auto &r = s.dirty_rectangle;
      const bool extends = rectangle[0] < r[0] || rectangle[1] < r[1] ||
                           rectangle[2] > r[2] || rectangle[3] > r[3];
      if (extends) {
        r[0] = std::min(r[0], rectangle[0]);
        r[1] = std::min(r[1], rectangle[1]);
        r[2] = std::max(r[2], rectangle[2]);
        r[3] = std::max(r[3], rectangle[3]);
        auto tracked = footprint(s.psm, s.base, s.width, r[0], r[1],
                                 r[2] - r[0], r[3] - r[1]);
        if (!tracked)
          return false;
        // A bounding flush also writes unchanged holes between dirty
        // rectangles. Retain those pages as dependencies before another alias
        // writes them.
        s.dirty_footprint = *tracked;
      }
    }
    s.dirty_mask |= mask;
    auto f = written_pixels;
    f.lanes = lanes(mask);
    s.dirty_footprint.lanes = lanes(s.dirty_mask);
    written(f, &s);
    return true;
  }
  bool trim_surfaces(Surface *first, Surface *second) {
    for (;;) {
      VkDeviceSize total = retired_bytes(1);
      Surface *victim = nullptr;
      for (auto &s : surfaces)
        if (s.image.handle) {
          total += s.image.allocation_size;
          if (&s != first && &s != second &&
              (!victim || s.last_use < victim->last_use))
            victim = &s;
        }
      if (total <= config->surface_budget())
        return true;
      if (retired_bytes(1)) {
        if (!reclaim_budget(1))
          return false;
        continue;
      }
      if (!victim)
        return fail("Active GS surfaces exceed the cache byte budget");
      if (!flush_surface(*victim) || !submit(SubmitReason::eviction))
        return false;
      if (!retire(victim->image, 1))
        return false;
    }
  }
  bool trim_textures(Texture *keep, std::span<Image *const> pinned = {}) {
    for (;;) {
      VkDeviceSize total = retired_bytes(2);
      Texture *victim = nullptr;
      for (auto &t : textures)
        if (t.image.handle) {
          total += t.image.allocation_size;
          if (&t != keep &&
              std::find(pinned.begin(), pinned.end(), &t.image) ==
                  pinned.end() &&
              (!victim || t.last_use < victim->last_use))
            victim = &t;
        }
      if (total <= config->texture_budget())
        return true;
      if (retired_bytes(2)) {
        if (!reclaim_budget(2))
          return false;
        continue;
      }
      if (!victim)
        return fail("GS texture exceeds the cache byte budget");
      if (!submit(SubmitReason::eviction))
        return false;
      if (!retire(victim->image, 2))
        return false;
    }
  }
  bool read_image(Image &i) {
    REEMOTION_GS_RECORD(statistics.readback_bytes +=
                        std::uint64_t(i.w) * i.h * 4);
    if (!begin())
      return false;
    use_image(i, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    use_buffer(read_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {i.w, i.h, 1};
    vkCmdCopyImageToBuffer(command, i.handle, VK_IMAGE_LAYOUT_GENERAL,
                           read_buffer.handle, 1, &copy);
    use_buffer(read_buffer, VK_PIPELINE_STAGE_HOST_BIT,
               VK_ACCESS_HOST_READ_BIT);
    return submit(SubmitReason::readback);
  }
  static bool overlap(unsigned a, unsigned n, unsigned b, unsigned m) {
    return std::uint64_t(a) < std::uint64_t(b) + m &&
           std::uint64_t(b) < std::uint64_t(a) + n;
  }
  unsigned extent(unsigned width, unsigned height, unsigned psm) {
    return ((height + page_height(psm) - 1) / page_height(psm)) *
           (width / page_width(psm)) * 8192;
  }
  bool resolve(const Footprint &f, Surface *except = nullptr) {
    GS_SCOPE(profile_resolve, resolve);
    if (pending.vertices && !flush_batch())
      return false;
    for (auto &s : surfaces) {
      if (&s != except && s.image.handle && s.dirty_mask &&
          intersects(f, s.dirty_footprint))
        if (!flush_surface(s))
          return false;
    }
    return message.empty();
  }
  bool resolve(unsigned base, unsigned bytes, Surface *except = nullptr) {
    Footprint f;
    if (bytes)
      for (unsigned page = base / 8192;
           page <= (base + bytes - 1) / 8192 && page < 512; ++page)
        f.pages.set(page);
    return resolve(f, except);
  }
  bool upload_image(Image &image, unsigned psm, unsigned base,
                    unsigned buffer_width) {
    const bool indexed = index_format(psm);
    std::array<std::array<std::uint32_t, 4>, 8> p{};
    p[0] = {indexed ? 2u : 1u, psm, base, buffer_width};
    p[1] = {0, 0, image.w, image.h};
    p[2][3] = image.format == VK_FORMAT_R8_UINT ? 8u : 32u;
    p[2][2] = image.format == VK_FORMAT_R8G8B8A8_UINT;
    const unsigned count = image.w * image.h;
    REEMOTION_GS_RECORD(statistics.decode_pixels += count);
    if (!dispatch(p, indexed && image.format == VK_FORMAT_R8_UINT
                         ? (count + 3) / 4
                         : count))
      return false;
    use_image(image, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_WRITE_BIT);
    use_buffer(linear_memory, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {image.w, image.h, 1};
    vkCmdCopyBufferToImage(command, linear_memory.handle, image.handle,
                           VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    return true;
  }
  Surface *target(unsigned base, unsigned width, unsigned psm, unsigned height,
                  Surface *keep = nullptr, bool depth_view = false) {
    GS_SCOPE(profile_target, cache);
    if (!width || width > 4032 || !height || height > 2048 ||
        !frame_format(psm) || (depth_view && !depth_format(psm))) {
      fail("Unsupported GS framebuffer dimensions/format");
      return nullptr;
    }
    const auto view_width = std::min(width, 2048u);
    Surface *existing = nullptr;
    for (auto &s : surfaces)
      if (s.image.handle && s.base == base && s.width == width &&
          s.psm == psm && s.depth == depth_view && s.image.h >= height &&
          (!existing || s.image.h > existing->image.h))
        existing = &s;
    if (existing) {
      existing->last_use = ++use_tick;
      if (!resolve(existing->footprint, existing))
        return nullptr;
      if (!existing->valid) {
        if (!flush_surface(*existing) ||
            !upload_image(existing->image, psm, base, width))
          return nullptr;
        existing->valid = true;
      }
      return existing;
    }
    auto f = footprint(psm, base, width, 0, 0, view_width, height);
    if (f && f->aliased) {
      fail("Self-aliasing active GS surface requires ordered raw rendering");
      return nullptr;
    }
    if (!f)
      return nullptr;
    if (!resolve(*f))
      return nullptr;
    auto first = surfaces.begin() + (depth_view ? 8 : 0);
    auto &s = *std::min_element(first, first + 8,
                                [](const Surface &a, const Surface &b) {
                                  return (a.image.handle ? a.last_use : 0) <
                                         (b.image.handle ? b.last_use : 0);
                                });
    if (s.image.handle) {
      if (!flush_surface(s) || !submit(SubmitReason::eviction))
        return nullptr;
      if (!retire(s.image, 1))
        return nullptr;
    }
    s.base = base;
    s.width = width;
    s.psm = psm;
    s.depth = depth_view;
    s.dirty_mask = 0;
    s.dirty_footprint = {};
    s.valid = true;
    s.footprint = *f;
    s.last_use = ++use_tick;
    if (!image(s.image, view_width, height,
               depth_view ? VK_FORMAT_R32_UINT : VK_FORMAT_R8G8B8A8_UINT,
               depth_view ? VkRenderPass{} : draw_pass) ||
        !trim_surfaces(&s, keep) || !upload_image(s.image, psm, base, width))
      return nullptr;
    return &s;
  }
  Image *texture(std::uint64_t tex0, unsigned w, unsigned h, bool decode,
                 std::span<Image *const> pinned = {}, Surface *active = nullptr,
                 Surface *active_depth = nullptr, bool target_source = false) {
    GS_SCOPE(profile_texture, cache);
    constexpr std::uint64_t data_key_mask = (1ULL << 34) - 1;
    const auto key = tex0 & data_key_mask;
    Texture *chosen = nullptr;
    for (auto &t : textures)
      if (t.image.handle && t.key == key && t.image.w == w && t.image.h == h) {
        chosen = &t;
        break;
      }
    if (chosen && (!decode || chosen->valid)) {
      // An admitted cache hit cannot change the allocation budget. In
      // particular, seven stable mip views must not rescan all 64 allocations
      // on every draw or recompute footprints for unselected levels.
      chosen->last_use = ++use_tick;
      return &chosen->image;
    }
    const unsigned psm = field(tex0, 20, 6), base = field(tex0, 0, 14) * 256,
                   width = field(tex0, 14, 6) * 64;
    auto f = footprint(psm, base, width, 0, 0, w, h, nullptr, true);
    if (!f)
      return nullptr;
    // Re-evaluate the current surface at each lookup, rather than retaining a
    // borrowed cache pointer across mutation/eviction generations. Existing
    // valid texture snapshots above retain precedence.
    if (target_source && decode && psm == 0 && !f->aliased)
      for (auto &s : surfaces)
        if (s.image.handle && s.valid && !s.depth && s.psm == 0 &&
            s.base == base && s.width == width && s.image.w == w &&
            s.image.h == h && !s.footprint.aliased &&
            (!active || !intersects(s.footprint, active->footprint)) &&
            (!active_depth ||
             !intersects(s.footprint, active_depth->footprint))) {
          s.last_use = ++use_tick;
          REEMOTION_GS_RECORD(++statistics.target_reuses);
          return &s.image;
        }
    if (!chosen) {
      for (auto &candidate : textures)
        if (std::find(pinned.begin(), pinned.end(), &candidate.image) ==
                pinned.end() &&
            (!chosen || (candidate.image.handle ? candidate.last_use : 0) <
                            (chosen->image.handle ? chosen->last_use : 0)))
          chosen = &candidate;
      if (!chosen) {
        fail("Active GS mip textures exceed cache capacity");
        return nullptr;
      }
      if (chosen->image.handle && !submit(SubmitReason::eviction))
        return nullptr;
      if (!retire(chosen->image, 2))
        return nullptr;
      if (!image(chosen->image, w, h,
                 index_format(psm) ? config->index_format()
                                   : VK_FORMAT_R8G8B8A8_UINT,
                 {}))
        return nullptr;
      chosen->valid = false;
      chosen->key = key;
      chosen->footprint = *f;
    }
    auto &t = *chosen;
    t.last_use = ++use_tick;
    if (!trim_textures(&t, pinned))
      return nullptr;
    // Allocate all immutable views, but only materialize sampled data. Dynamic
    // Q conservatively selects all levels; fixed LOD selects one or two.
    if (decode && !t.valid) {
      if (!resolve(t.footprint) || !upload_image(t.image, psm, base, width))
        return nullptr;
      REEMOTION_GS_RECORD(++statistics.texture_decodes);
      t.valid = true;
    }
    return &t.image;
  }
  VkFramebuffer draw_framebuffer(Image &color, Image &depth) {
    if (config->interlock())
      return color.framebuffer;
    for (auto &f : framebuffers)
      if (f.handle && f.color == color.view && f.depth == depth.view)
        return f.handle;
    auto &f = framebuffers[framebuffer_next++ % framebuffers.size()];
    if (f.handle) {
      if (!submit(SubmitReason::eviction))
        return {};
      if (!retirement_space())
        return {};
      auto &r = retired[retired_count++];
      r.serial = submitted_serial;
      r.dependent[r.count++] = f.handle;
      f = {};
    }
    std::array<VkImageView, 2> views{color.view, depth.view};
    auto create = info<VkFramebufferCreateInfo>(
        VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
    create.renderPass = draw_pass;
    create.attachmentCount = views.size();
    create.pAttachments = views.data();
    create.width = color.w;
    create.height = color.h;
    create.layers = 1;
    if (!check(vkCreateFramebuffer(device, &create, nullptr, &f.handle),
               "vkCreateFramebuffer"))
      return {};
    f.color = color.view;
    f.depth = depth.view;
    return f.handle;
  }
  VkDescriptorSet set(bool scan, Image &target, Image &tex,
                      Image *depth = nullptr,
                      std::span<Image *const> chain = {}, bool raw = false) {
    const auto stages = raw ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                            : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    const auto prepare_sources = [&] {
      use_image(tex, stages, VK_ACCESS_SHADER_READ_BIT);
      for (auto *image : chain)
        if (image != &tex)
          use_image(*image, stages, VK_ACCESS_SHADER_READ_BIT);
      if (!scan)
        use_buffer(clut_memory, stages, VK_ACCESS_SHADER_READ_BIT);
    };
    const auto depth_view = depth ? depth->view : depth_dummy.view;
    std::array<VkImageView, 7> views;
    views.fill(tex.view);
    for (unsigned n = 0; n < chain.size(); ++n)
      views[n] = chain[n]->view;
    for (unsigned n = 0; n < cached_set_count; ++n) {
      const auto &c = cached_sets[n];
      if (c.scan == scan && c.raw == raw && c.target == target.view &&
          c.texture == views && c.depth == depth_view) {
        prepare_sources();
        return c.handle;
      }
    }
    if (cached_set_count == cached_sets.size())
      if (!submit(SubmitReason::descriptors))
        return {};
    if (!reserve())
      return {};
    prepare_sources();
    const auto result = allocate(raw ? raster_set : scan ? scan_set : draw_set);
    if (!result)
      return {};
    std::array<VkDescriptorImageInfo, 3> images{
        {{{}, target.view, VK_IMAGE_LAYOUT_GENERAL},
         {sampler, tex.view, VK_IMAGE_LAYOUT_GENERAL},
         {{}, depth_view, VK_IMAGE_LAYOUT_GENERAL}}};
    std::array<VkDescriptorImageInfo, 7> mip_images;
    for (unsigned n = 0; n < mip_images.size(); ++n)
      mip_images[n] = {sampler, views[n], VK_IMAGE_LAYOUT_GENERAL};
    const std::array<VkDescriptorBufferInfo, 3> buffers{
        {{clut_memory.handle, 0, 2048},
         {staging.handle, 0, 16U << 20},
         {raw_memory.handle, 0, local_bytes}}};
    std::array<VkWriteDescriptorSet, 5> w{};
    for (unsigned i = 0; i < w.size(); ++i) {
      w[i] = info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
      w[i].dstSet = result;
      w[i].dstBinding = i;
      w[i].descriptorCount = 1;
      w[i].descriptorType = i >= 3   ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                            : i == 1 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                     : config->destination_type();
      if (i >= 3)
        w[i].pBufferInfo = &buffers[i - 3];
      else
        w[i].pImageInfo = &images[i];
      if (i == 1) {
        w[i].descriptorCount = mip_images.size();
        w[i].pImageInfo = mip_images.data();
      }
    }
    if (scan) {
      w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      w[0].pImageInfo = &images[1];
    }
    if (raw) {
      w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[0].pImageInfo = nullptr;
      w[0].pBufferInfo = &buffers[2];
      const std::array<VkWriteDescriptorSet, 4> writes{w[0], w[1], w[3], w[4]};
      vkUpdateDescriptorSets(device, writes.size(), writes.data(), 0, nullptr);
    } else
      vkUpdateDescriptorSets(device, scan ? 1 : w.size(), w.data(), 0, nullptr);
    REEMOTION_GS_RECORD(++statistics.descriptor_updates);
    cached_sets[cached_set_count++] = {target.view, depth_view, views,
                                       scan,        result,     raw};
    return result;
  }
  bool palette_valid(std::uint64_t tex0) {
    const auto psm = field(tex0, 20, 6), cpsm = field(tex0, 51, 4),
               csa = field(tex0, 56, 5), csm = field(tex0, 55, 1);
    if (!index_format(psm))
      return true;
    if ((cpsm != 0 && cpsm != 2 && cpsm != 10) || (csm && (cpsm != 2 || csa)))
      return fail("Unsupported GS CLUT storage format/mode");
    const auto count = index8_format(psm) ? 256u : 16u;
    for (unsigned i = 0; i < count; ++i) {
      unsigned at =
          cpsm == 0 ? (index8_format(psm)
                           ? std::min((i & 240u) + (csa & 15u) * 16u, 240u) +
                                 (i & 15u)
                           : (csa & 15u) * 16u + i)
                    : csa * 16u + i;
      if (!clut_known[at] || (cpsm == 0 && !clut_known[at + 256]))
        return fail("GS texture references unloaded CLUT entries");
    }
    return true;
  }
  bool load_clut(const ClutLoad &load) {
    if (!boundary())
      return false;
    const auto tex0 = load.tex0;
    const unsigned psm = field(tex0, 20, 6), cpsm = field(tex0, 51, 4),
                   csa = field(tex0, 56, 5), csm = field(tex0, 55, 1),
                   base = field(tex0, 37, 14) * 256;
    if (!index_format(psm) || (cpsm != 0 && cpsm != 2 && cpsm != 10) ||
        (csm && (cpsm != 2 || csa)))
      return fail("Unsupported GS CLUT storage format/mode");
    const bool eight = index8_format(psm);
    const unsigned count = eight ? 256 : 16,
                   width = csm ? field(load.texclut, 0, 6) * 64 : 64,
                   x = csm ? field(load.texclut, 6, 6) * 16 : 0,
                   y = csm ? field(load.texclut, 12, 10) : 0;
    auto f = footprint(cpsm, base, width, x, y,
                       csm     ? count
                       : eight ? 16
                               : 8,
                       csm     ? 1
                       : eight ? 16
                               : 2);
    if (!f || !resolve(*f))
      return false;
    std::array<std::array<std::uint32_t, 4>, 8> p{};
    p[0] = {4, 0, base, width};
    p[1] = {x, y, count, csm};
    p[2] = {csa, cpsm, eight, 0};
    if (!dispatch(p, count))
      return false;
    for (unsigned i = 0; i < count; ++i) {
      if (eight && cpsm == 0 && i < (csa & 15) * 16)
        continue;
      const auto at =
          cpsm == 0 ? (eight ? i : (csa & 15) * 16 + i) : csa * 16 + i;
      clut_known.set(at);
      if (cpsm == 0)
        clut_known.set(at + 256);
    }
    REEMOTION_GS_RECORD(++statistics.clut_loads);
    return true;
  }
  void start_pass(Image &image, VkRenderPass pass,
                  VkFramebuffer framebuffer = {}, Image *depth = nullptr) {
    // Keep successive primitives on the same target in one tile render pass.
    // Texture uploads, aliases and scanout explicitly end it before barriers.
    if (!framebuffer)
      framebuffer = image.framebuffer;
    if (active_framebuffer == framebuffer && active_pass == pass)
      return;
    const bool scan = pass == scan_pass;
    const auto stages =
        scan ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
             : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                   (config->interlock()
                        ? 0u
                        : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    const auto access =
        scan ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
        : config->interlock()
            ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
            : VK_ACCESS_INPUT_ATTACHMENT_READ_BIT |
                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    use_image(image, stages, access);
    if (depth)
      use_image(*depth, stages, access);
    auto b =
        info<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    b.renderPass = pass;
    b.framebuffer = framebuffer;
    b.renderArea = {{0, 0}, {image.w, image.h}};
#if REEMOTION_ENABLE_PROFILING
    pass_query = gpu_begin(scan ? Phase::gpu_scan : Phase::gpu_draw);
#endif
    vkCmdBeginRenderPass(command, &b, VK_SUBPASS_CONTENTS_INLINE);
    active_framebuffer = framebuffer;
    active_pass = pass;
    VkViewport viewport{0, 0, float(image.w), float(image.h), 0, 1};
    vkCmdSetViewport(command, 0, 1, &viewport);
  }
  struct TriangleEdge {
    std::array<std::array<std::int32_t, 4>, 2> clips{};
    std::array<bool, 2> inclusive{};
    bool top_left{}, side{}, positive{};
  };
  static std::uint64_t mip_tex0(const Draw &d, unsigned level) {
    if (!level)
      return d.tex0;
    const unsigned tw = field(d.tex0, 26, 4), th = field(d.tex0, 30, 4);
    constexpr auto layout_mask = 0xfffffULL | (0xffULL << 26);
    return (d.tex0 & ~layout_mask) |
           ((d.miptbp[(level - 1) / 3] >> (((level - 1) % 3) * 20)) &
            0xfffffULL) |
           (std::uint64_t(tw > level ? tw - level : 0) << 26) |
           (std::uint64_t(th > level ? th - level : 0) << 30);
  }
  bool draw(const Draw &d, const TriangleEdge *triangle_edge = nullptr) {
    // Keep fog out of batch preparation and its native register pressure.
    // Only two fixed implementations are emitted, without per-state clones.
    if (d.fog_enabled) {
      if (pending.vertices && !flush_batch())
        return false;
      previous_valid = previous_seen = false;
      return draw_impl<false>(d, triangle_edge);
    }
    return draw_impl<true>(d, triangle_edge);
  }
  template <bool Batching>
  bool draw_impl(const Draw &d, const TriangleEdge *triangle_edge) {
    GS_SCOPE(profile_geometry, geometry);
    REEMOTION_GS_RECORD(profile_admit());
    if ((d.primitive == 0 && d.count != 1) ||
        (d.primitive >= 1 && d.primitive <= 2 && d.count != 2) ||
        (d.primitive >= 3 && d.primitive <= 5 && d.count != 3 &&
         d.count != 6) ||
        (d.primitive == 6 && d.count != 6) || d.primitive > 6)
      return fail("Invalid GS primitive vertex count");
    if (d.scissor_x > 2048 || d.scissor_y > 2048 ||
        d.scissor_w > 2048 - d.scissor_x || d.scissor_h > 2048 - d.scissor_y)
      return fail("Invalid GS raster scissor");
    for (unsigned i = 0; i < d.count; ++i)
      if (!std::isfinite(d.vertices[i].x) || !std::isfinite(d.vertices[i].y) ||
          std::abs(d.vertices[i].x) > 4096 || std::abs(d.vertices[i].y) > 4096)
        return fail("Invalid GS raster position");
    if (d.textured && !d.stq)
      for (unsigned i = 0; i < d.count; ++i)
        if (!std::isfinite(d.vertices[i].u) ||
            !std::isfinite(d.vertices[i].v) ||
            std::abs(d.vertices[i].u) > 2047 ||
            std::abs(d.vertices[i].v) > 2047)
          return fail("Unsupported GS UV coordinates");
    bool tiny_stq = false;
    int q_min_exponent = 127, q_max_exponent = -126;
    if (d.stq)
      for (unsigned n = 0; n < d.count; ++n) {
        const auto &v = d.vertices[n];
        if (!std::isfinite(v.s) || !std::isfinite(v.t) || !std::isnormal(v.q) ||
            v.q <= 0)
          return fail("Unsupported GS STQ coordinates");
        q_min_exponent = std::min(q_min_exponent, std::ilogb(v.q));
        q_max_exponent = std::max(q_max_exponent, std::ilogb(v.q));
        const double u = double(v.s) / v.q, t = double(v.t) / v.q;
        if (std::abs(u * (1u << field(d.tex0, 26, 4))) > 2047 ||
            std::abs(t * (1u << field(d.tex0, 30, 4))) > 2047)
          return fail("Unsupported GS STQ coordinates");
        tiny_stq |= (u != 0 && std::abs(u) < 0x1p-120) ||
                    (t != 0 && std::abs(t) < 0x1p-120);
      }
    if (d.fog_enabled)
      for (unsigned n = 0; n < d.count; ++n)
        if (!std::isfinite(d.vertices[n].fog) || d.vertices[n].fog < 0 ||
            d.vertices[n].fog > 255)
          return fail("Invalid GS fog coefficient");
    const bool wide_stq = d.stq && q_max_exponent - q_min_exponent > 16;
    const unsigned minification = field(d.tex1, 6, 3);
    if (d.textured && minification > 5)
      return fail("Reserved GS texture minification filter");
    const bool mip_controls = d.textured && field(d.tex1, 2, 3);
    const unsigned mip_levels = mip_controls && minification >= 2
                                    ? std::min(field(d.tex1, 2, 3), 6u)
                                    : 0;
    std::array<std::array<unsigned, 2>, 7> texture_extents{};
    unsigned decoded_levels = 1;
    if (d.textured) {
      const unsigned psm = field(d.tex0, 20, 6);
      if (field(d.tex0, 26, 4) > 10 || field(d.tex0, 30, 4) > 10 ||
          (!color_format(psm) && !depth_format(psm) && !index_format(psm)))
        return fail("Unsupported GS texture format/dimensions");
      const std::array<unsigned, 2> modes{field(d.clamp, 0, 2),
                                          field(d.clamp, 2, 2)},
          lo{field(d.clamp, 4, 10), field(d.clamp, 24, 10)},
          hi{field(d.clamp, 14, 10), field(d.clamp, 34, 10)};
      for (unsigned axis = 0; axis < 2; ++axis)
        if (modes[axis] == 2 && lo[axis] > hi[axis])
          return fail("Inverted GS texture region clamp");
      for (unsigned level = 0; level <= mip_levels; ++level)
        for (unsigned axis = 0; axis < 2; ++axis) {
          const unsigned exponent = field(d.tex0, axis ? 30 : 26, 4);
          unsigned required = 1u << (exponent > level ? exponent - level : 0);
          if (modes[axis] == 2)
            required = std::max(required, (hi[axis] >> level) + 1);
          else if (modes[axis] == 3)
            required = std::max(required, ((lo[axis] | hi[axis]) >> level) + 1);
          texture_extents[level][axis] = required;
        }
      if (mip_levels) {
        if (d.stq && !(d.tex1 & 1))
          decoded_levels = (1u << (mip_levels + 1)) - 1;
        else {
          const unsigned raw_k = field(d.tex1, 32, 12);
          const int k = raw_k & 0x800 ? int(raw_k) - 4096 : int(raw_k);
          const unsigned fixed =
              unsigned(std::clamp(k, 0, int(mip_levels * 16)));
          if (minification & 1) {
            const unsigned first = fixed / 16;
            decoded_levels =
                (1u << first) | (1u << std::min(first + 1, mip_levels));
            // The magnification/zero-LOD branch fetches level 0 only.
            if (k <= 0)
              decoded_levels = 1;
          } else
            decoded_levels = 1u << std::min((fixed + 8) / 16, mip_levels);
        }
      }
    }
    if (d.aa1 && (d.primitive == 0 || d.primitive == 6)) {
      Draw plain = d;
      plain.aa1 = false;
      return draw(plain);
    }
    if ((d.aa1 || wide_stq) && d.primitive >= 3 && d.primitive <= 5 &&
        d.count == 6) {
      // Edge effects of the first primitive precede the second primitive.
      for (unsigned first = 0; first < 6; first += 3) {
        Draw triangle = d;
        triangle.count = 3;
        std::copy_n(d.vertices.begin() + first, 3, triangle.vertices.begin());
        if (!draw(triangle))
          return false;
      }
      return true;
    }
    // Fixed-size GPU geometry, independent of the number of covered pixels.
    // Vulkan line coverage is not the GS diamond-exit/DDA coverage contract.
    auto geometry = d.vertices;
    unsigned vertex_count = d.count;
    std::array<std::int32_t, 4> line_range{}, line_step{};
    const bool line = d.primitive == 1 || d.primitive == 2;
    bool step_x = false;
    if (d.primitive <= 2) {
      for (unsigned i = 0; i < d.count; ++i)
        if (!std::isfinite(d.vertices[i].x) ||
            !std::isfinite(d.vertices[i].y) ||
            std::abs(d.vertices[i].x) > 4096 ||
            std::abs(d.vertices[i].y) > 4096)
          return fail("Invalid GS point/line position");
      float x0, y0, x1, y1, x2, y2, x3, y3;
      if (!line) {
        x0 = x3 = std::floor(d.vertices[0].x + .5f);
        y0 = y1 = std::floor(d.vertices[0].y + .5f);
        x1 = x2 = x0 + 1;
        y2 = y3 = y0 + 1;
      } else {
        const auto &a = d.vertices[0], &b = d.vertices[1];
        const int ax = std::lround(a.x * 16), ay = std::lround(a.y * 16),
                  bx = std::lround(b.x * 16), by = std::lround(b.y * 16);
        const int dx = bx - ax, dy = by - ay;
        if (!dx && !dy)
          return true;
        step_x = std::abs(dx) >= std::abs(dy);
        const int major0 = step_x ? ax : ay, major1 = step_x ? bx : by,
                  minor0 = step_x ? ay : ax, minor1 = step_x ? by : bx,
                  sign = major1 >= major0 ? 1 : -1;
        const auto rounded = [](int v) {
          return int(std::floor((v + 8) / 16.0));
        };
        const auto endpoint = [&](int major, int minor) {
          const int dm = major - rounded(major) * 16,
                    dn = minor - rounded(minor) * 16,
                    distance = std::abs(dm) + std::abs(dn);
          return distance >= 8 && sign * dm > 0 && (distance > 8 || dn >= 0);
        };
        const auto edge_start = [](int v, bool positive) {
          return int(positive ? std::ceil(v / 16.0 - 1)
                              : std::floor(v / 16.0 + 1));
        };
        const auto edge_end = [](int v, bool positive) {
          return int(positive ? std::floor(v / 16.0 + 1)
                              : std::ceil(v / 16.0 - 1));
        };
        const int first = triangle_edge
                              ? edge_start(major0, sign > 0)
                              : rounded(major0) +
                                    (endpoint(major0, minor0) ? sign : 0),
                  last = triangle_edge
                             ? edge_end(major1, sign > 0)
                             : rounded(major1) -
                                   (endpoint(major1, minor1) ? 0 : sign);
        if (sign * (last - first) < 0)
          return true;
        if (d.stq) {
          // Diamond/AA prestep can lie outside the submitted interval. Check
          // its extrema as well as the two vertices before accepting the draw.
          for (const int at : {first, last}) {
            const double t = double(at * 16 - major0) / (major1 - major0),
                         q = double(a.q) * (1 - t) + double(b.q) * t,
                         ss = double(a.s) * (1 - t) + double(b.s) * t,
                         tt = double(a.t) * (1 - t) + double(b.t) * t;
            if (!std::isnormal(float(q)) || q <= 0 ||
                !std::isfinite(float(ss)) || !std::isfinite(float(tt)) ||
                std::abs(ss * (1u << field(d.tex0, 26, 4)) / q) > 2047 ||
                std::abs(tt * (1u << field(d.tex0, 30, 4)) / q) > 2047)
              return fail("Unsupported GS line STQ prestep");
          }
        } else if (d.textured) {
          for (const int at : {first, last}) {
            const double t = double(at * 16 - major0) / (major1 - major0),
                         u = a.u + (double(b.u) - a.u) * t,
                         v = a.v + (double(b.v) - a.v) * t;
            if (!std::isfinite(u) || !std::isfinite(v) || std::abs(u) > 2047 ||
                std::abs(v) > 2047)
              return fail("Unsupported GS line UV prestep");
          }
        }
        line_range = {first, last,
                      triangle_edge ? edge_start(minor0, minor1 >= minor0)
                                    : rounded(minor0),
                      sign};
        line_step = {major0, minor0, std::abs(major1 - major0),
                     minor1 - minor0};
        const float lo = float(std::min(first, last)),
                    hi = float(std::max(first, last) + 1);
        const auto center = [&](float major) {
          return float(minor0) / 16 +
                 (major - float(major0) / 16) * float(minor1 - minor0) /
                     float(major1 - major0) +
                 .5f;
        };
        // Candidate triangles only bound the integer diamond-exit shader.
        // Include both AA neighbors (including a defined zero-coverage one)
        // without shading four whole rows for an ordinary one-pixel line.
        const float radius = d.aa1 ? 1.5625f : 1.0625f;
        x0 = x3 = lo;
        x1 = x2 = hi;
        y0 = center(lo) - radius;
        y1 = center(hi) - radius;
        y2 = center(hi) + radius;
        y3 = center(lo) + radius;
        if (!step_x) {
          std::swap(x0, y0);
          std::swap(x1, y1);
          std::swap(x2, y2);
          std::swap(x3, y3);
        }
      }
      std::fill(geometry.begin(), geometry.end(), d.vertices[0]);
      const std::array<std::array<float, 2>, 6> positions{
          {{x0, y0}, {x1, y1}, {x2, y2}, {x0, y0}, {x2, y2}, {x3, y3}}};
      for (unsigned i = 0; i < 6; ++i) {
        geometry[i].x = positions[i][0];
        geometry[i].y = positions[i][1];
      }
      vertex_count = 6;
    }
    const unsigned base = field(d.frame, 0, 9) * 8192,
                   pitch = field(d.frame, 16, 6) * 64,
                   fpsm = field(d.frame, 24, 6),
                   zbase = field(d.zbuf, 0, 9) * 8192,
                   zpsm = 0x30 | field(d.zbuf, 24, 4);
    if (!pitch || !frame_format(fpsm))
      return fail("Unsupported GS framebuffer dimensions/format");
    float min_x = geometry[0].x, max_x = min_x, min_y = geometry[0].y,
          max_y = min_y;
    for (unsigned i = 1; i < vertex_count; ++i) {
      min_x = std::min(min_x, geometry[i].x);
      max_x = std::max(max_x, geometry[i].x);
      min_y = std::min(min_y, geometry[i].y);
      max_y = std::max(max_y, geometry[i].y);
    }
    const unsigned left = std::max(d.scissor_x,
                                   unsigned(std::max(0.f, std::floor(min_x)))),
                   top = std::max(d.scissor_y,
                                  unsigned(std::max(0.f, std::floor(min_y)))),
                   right = std::min(d.scissor_x + d.scissor_w,
                                    unsigned(std::max(0.f, std::ceil(max_x)))),
                   bottom = std::min(d.scissor_y + d.scissor_h,
                                     unsigned(std::max(0.f, std::ceil(max_y))));
    if (right <= left || bottom <= top)
      return true;
    const bool depth_enabled = d.test & (1u << 16);
    const unsigned method = field(d.test, 17, 2);
    const bool depth_write =
        depth_enabled && !(d.zbuf & (1ULL << 32)) && !(line && d.aa1);
    const bool depth_used =
        depth_enabled && method && (method > 1 || depth_write);
    const bool batch_shape =
        d.primitive >= 3 && !d.aa1 && !triangle_edge && !d.fog_enabled &&
        !d.dither && !d.scan_mask && !mip_controls && !wide_stq && !tiny_stq &&
        (!d.stq || (q_min_exponent >= -32 && q_max_exponent <= 32));
    const unsigned items =
        d.primitive >= 3 && d.primitive <= 5 ? d.count / 3 : 1;
    if constexpr (Batching)
      if (pending.vertices) {
        if (batch_shape && extend_batch(d, geometry, vertex_count, items,
                                        {left, top, right, bottom}, pitch))
          return true;
        if (pending.vertices && !flush_batch())
          return false;
      }
    const unsigned view_width = std::max(std::min(pitch, 2048u), right);
    unsigned view_height = std::max(pitch <= 2048 ? 448u : 1u, bottom);
    // target() may reuse a taller cached image. Include its complete footprint
    // in admission so a later, smaller draw cannot hide an active image alias.
    const Surface *cached_color = nullptr, *cached_depth = nullptr;
    for (const auto &cached : surfaces) {
      if (!cached.image.handle || cached.width != pitch)
        continue;
      if (!cached.depth && cached.base == base && cached.psm == fpsm) {
        view_height = std::max(view_height, cached.image.h);
        if (!cached_color || cached.image.h > cached_color->image.h)
          cached_color = &cached;
      } else if (depth_used && cached.depth && cached.base == zbase &&
                 cached.psm == zpsm) {
        view_height = std::max(view_height, cached.image.h);
        if (!cached_depth || cached.image.h > cached_depth->image.h)
          cached_depth = &cached;
      }
    }
    const auto view_footprint = [&](const Surface *cached, unsigned psm,
                                    unsigned address) {
      // Admitted layout footprints survive data invalidation. Reuse only an
      // exact full-view extent; growth and geometry beyond FBW still recheck
      // the physical page mapping before selecting the ordinary raster path.
      return cached && cached->image.w == view_width &&
                     cached->image.h == view_height
                 ? std::optional<Footprint>{cached->footprint}
                 : footprint(psm, address, pitch, 0, 0, view_width,
                             view_height);
    };
    auto color_footprint = view_footprint(cached_color, fpsm, base);
    if (!color_footprint)
      return false;
    std::optional<Footprint> depth_footprint;
    if (depth_used) {
      if (!depth_format(zpsm))
        return fail("Unsupported GS depth format");
      depth_footprint = view_footprint(cached_depth, zpsm, zbase);
      if (!depth_footprint)
        return false;
    }
    const auto color_pixels =
        footprint(fpsm, base, pitch, left, top, right - left, bottom - top);
    const auto depth_pixels = depth_used
                                  ? footprint(zpsm, zbase, pitch, left, top,
                                              right - left, bottom - top)
                                  : std::optional<Footprint>{};
    if (!color_pixels || (depth_used && !depth_pixels))
      return false;
    const bool raw_raster =
        right > std::min(pitch, 2048u) || color_footprint->aliased ||
        (depth_footprint && (depth_footprint->aliased ||
                             intersects(*color_footprint, *depth_footprint)));
    Surface *s = nullptr, *z = nullptr;
    if (raw_raster) {
      // Resolve complete cached aliases before the immutable texture snapshot.
      // The raw raster writes canonical memory and invalidates these views.
      if (!resolve(*color_footprint) ||
          (depth_footprint && !resolve(*depth_footprint)))
        return false;
    } else {
      s = target(base, pitch, fpsm, view_height);
      if (!s)
        return false;
      if (depth_used) {
        z = target(zbase, pitch, zpsm, view_height, s, true);
        if (!z)
          return false;
      }
    }
    auto &depth = z ? z->image : depth_dummy;
    int q_exponent = 0;
    bool normalize_stq = false;
    if (d.stq && !wide_stq) {
      // Common binary scaling retains the screen-space interpolation and Q
      // derivative. Wide exponent spans use bounded explicit interpolation.
      normalize_stq = q_min_exponent < -32 || q_max_exponent > 32 || tiny_stq;
      if (normalize_stq)
        q_exponent = q_max_exponent;
    }
    const auto normalized_vertex = [&](Vertex v) {
      if (normalize_stq) {
        const auto component = [&](float value) {
          const double scaled = std::scalbn(double(value), -q_exponent);
          // Retain a tiny coordinate's sign for nearest repeat at zero. This
          // bound is far below one float subtexel and remains normal on GPUs.
          return float(scaled != 0 && std::abs(scaled) < 0x1p-120
                           ? std::copysign(0x1p-120, scaled)
                           : scaled);
        };
        v.s = component(v.s);
        v.t = component(v.t);
        v.q = std::scalbn(v.q, -q_exponent);
      }
      return v;
    };
    if (normalize_stq)
      for (unsigned n = 0; n < vertex_count; ++n)
        geometry[n] = normalized_vertex(geometry[n]);
    if (d.textured && !palette_valid(d.tex0))
      return false;
    std::array<Image *, 7> texture_chain;
    texture_chain.fill(&dummy);
    if (d.textured)
      for (unsigned level = 0; level <= mip_levels; ++level) {
        texture_chain[level] = texture(
            mip_tex0(d, level), texture_extents[level][0],
            texture_extents[level][1], (decoded_levels & (1u << level)) != 0,
            std::span(texture_chain).first(level), s, z,
            !raw_raster && mip_levels == 0);
        if (!texture_chain[level])
          return false;
      }
    auto *tex = texture_chain[0];
    const auto framebuffer =
        raw_raster ? VkFramebuffer{} : draw_framebuffer(s->image, depth);
    if (!raw_raster && !framebuffer)
      return false;
    if (vertex_at + sizeof(Vertex) * vertex_count > 4U << 20)
      if (!submit(SubmitReason::vertices))
        return false;
    if (!begin())
      return false;
    // Match the pinned SW reference's IsSolidRect shortcut, which omits DTHE.
    const bool plain_sprite =
        d.primitive == 6 && !d.textured && !d.blend && !d.fog_enabled &&
        !(d.test & (1u << 14)) && (!(d.test & 1) || field(d.test, 1, 3) <= 1) &&
        (!(d.test & (1u << 16)) || field(d.test, 17, 2) <= 1);
    const bool dither = d.dither && !plain_sprite;
    const bool effects = raw_raster || d.fog_enabled || dither || d.scan_mask ||
                         line || d.aa1 || mip_controls || wide_stq;
    if (d.scan_mask == 1 || d.scan_mask > 3)
      return fail("Invalid GS SCANMSK mode");
    const unsigned primitive_state_size = triangle_edge ? 192 : line ? 144 : 16;
    const unsigned projected_state_offset =
        primitive_state_size + (mip_controls ? 16 : 0);
    const unsigned state_size = projected_state_offset + (wide_stq ? 112 : 0);
    const unsigned raw_state_size = raw_raster ? 48 + 48 * vertex_count : 0;
    if (effects && !reserve(state_size + raw_state_size + 30))
      return false;
    const auto descriptor =
        set(false, raw_raster ? dummy : s->image, *tex, &depth,
            std::span(texture_chain).first(mip_levels + 1), raw_raster);
    if (!descriptor)
      return false;
    std::array<std::array<std::uint32_t, 4>, 8> p{};
    p[0] = {
        raw_raster ? 0u : s->image.w, raw_raster ? 0u : s->image.h, d.textured,
        unsigned(d.blend) | (unsigned(d.pabe) << 1) | (unsigned(d.fba) << 2)};
    if (effects) {
      const auto offset = (upload_at + 15) & ~std::size_t(15);
      std::memset(static_cast<std::byte *>(staging.mapped) + offset, 0,
                  state_size);
      const std::array<std::uint32_t, 4> state{
          std::uint32_t(d.dimx), std::uint32_t(d.dimx >> 32), d.fog_color,
          unsigned(line) | (unsigned(d.aa1) << 1) | (unsigned(step_x) << 5) |
              (triangle_edge
                   ? 4u | (unsigned(triangle_edge->top_left) << 3) |
                         (unsigned(triangle_edge->side) << 4) |
                         (unsigned(triangle_edge->inclusive[0]) << 6) |
                         (unsigned(triangle_edge->inclusive[1]) << 7) |
                         (unsigned(triangle_edge->positive) << 8)
                   : 0u) |
              (mip_controls ? 512u | ((primitive_state_size / 16) << 10) : 0u) |
              (wide_stq ? 32768u | ((projected_state_offset / 16) << 16) : 0u)};
      std::memcpy(static_cast<std::byte *>(staging.mapped) + offset,
                  state.data(), sizeof(state));
      if (line) {
        for (unsigned i = 0; i < 2; ++i) {
          const auto vertex = normalized_vertex(d.vertices[i]);
          std::memcpy(static_cast<std::byte *>(staging.mapped) + offset + 16 +
                          48 * i,
                      &vertex, sizeof(Vertex));
        }
        std::memcpy(static_cast<std::byte *>(staging.mapped) + offset + 112,
                    line_range.data(), sizeof(line_range));
        std::memcpy(static_cast<std::byte *>(staging.mapped) + offset + 128,
                    line_step.data(), sizeof(line_step));
        if (triangle_edge) {
          std::memcpy(static_cast<std::byte *>(staging.mapped) + offset + 144,
                      triangle_edge->clips.data(),
                      sizeof(triangle_edge->clips));
          const auto &a = d.vertices[0], &b = d.vertices[1];
          const std::array<std::int32_t, 4> bounds{
              int(std::floor(std::min(a.x, b.x))),
              int(std::ceil(std::min(a.y, b.y) - 1)),
              int(std::ceil(std::max(a.x, b.x))),
              int(std::floor(std::max(a.y, b.y) + 1))};
          std::memcpy(static_cast<std::byte *>(staging.mapped) + offset + 176,
                      bounds.data(), sizeof(bounds));
        }
      }
      if (mip_controls) {
        const std::array<std::uint32_t, 4> mip{
            std::uint32_t(d.tex1), std::uint32_t(d.tex1 >> 32), 0, 0};
        std::memcpy(static_cast<std::byte *>(staging.mapped) + offset +
                        primitive_state_size,
                    mip.data(), sizeof(mip));
      }
      if (wide_stq) {
        // Rare positive-Q exponent spans cannot use relative float subtraction:
        // Qmin + (Qmax-Qmin)*t loses the small-Q vertex on some Vulkan devices.
        // Publish only per-vertex mantissas, exponents and projected ratios;
        // the shader still performs the actual pixel interpolation/sampling.
        std::array<std::array<std::uint32_t, 4>, 7> projected{};
        projected[0] = {unsigned(line), unsigned(step_x),
                        unsigned(line_range[0]), unsigned(line_range[1])};
        for (unsigned i = 0; i < (line ? 2u : 3u); ++i) {
          const auto &v = d.vertices[i];
          double q = v.q, ss = v.s, tt = v.t;
          if (line) {
            const auto &a = d.vertices[0], &b = d.vertices[1];
            const double t = double(line_range[i] * 16 - line_step[0]) /
                             (line_range[3] * line_step[2]);
            q = double(a.q) * (1 - t) + double(b.q) * t;
            ss = double(a.s) * (1 - t) + double(b.s) * t;
            tt = double(a.t) * (1 - t) + double(b.t) * t;
          }
          const int exponent = std::ilogb(q);
          const auto ratio = [&](double component) {
            const double value = component / q;
            return float(value != 0 && std::abs(value) < 0x1p-120
                             ? std::copysign(0x1p-120, value)
                             : value);
          };
          projected[1 + 2 * i] = {
              unsigned(int(std::lround(v.x * 16))),
              unsigned(int(std::lround(v.y * 16))), unsigned(exponent),
              std::bit_cast<unsigned>(float(std::scalbn(q, -exponent)))};
          projected[2 + 2 * i] = {std::bit_cast<unsigned>(ratio(ss)),
                                  std::bit_cast<unsigned>(ratio(tt)), 0, 0};
        }
        std::memcpy(static_cast<std::byte *>(staging.mapped) + offset +
                        projected_state_offset,
                    projected.data(), sizeof(projected));
      }
      upload_at = offset + state_size;
      p[0][3] |= (unsigned(offset / 16) << 8) | (unsigned(d.fog_enabled) << 3) |
                 (unsigned(dither) << 4) | (d.scan_mask << 5) |
                 (unsigned(line || d.aa1) << 7);
    }
    p[1] = {field(d.tex0, 35, 2), field(d.tex0, 34, 1), unsigned(d.frame >> 32),
            color_kind(fpsm)};
    p[2] = {unsigned(d.test), field(d.test, 4, 8), field(d.alpha, 32, 8),
            d.color_clamp};
    p[3] = {field(d.alpha, 0, 2), field(d.alpha, 2, 2), field(d.alpha, 4, 2),
            field(d.alpha, 6, 2)};
    if (p[3][0] > 2 || p[3][1] > 2 || p[3][2] > 2 || p[3][3] > 2)
      return fail("Reserved GS ALPHA selector");
    p[4] = {field(d.clamp, 0, 2), field(d.clamp, 2, 2), field(d.clamp, 4, 10),
            field(d.clamp, 24, 10)};
    p[5] = {field(d.clamp, 14, 10), field(d.clamp, 34, 10), field(d.tex1, 5, 1),
            unsigned(d.stq) | (unsigned(d.primitive >= 3) << 1)};
    p[6] = {field(d.texa, 0, 8), field(d.texa, 32, 8), field(d.texa, 15, 1),
            field(d.tex0, 20, 6) | (field(d.tex0, 51, 4) << 6) |
                (field(d.tex0, 56, 5) << 10) | (field(d.tex0, 26, 4) << 15) |
                (field(d.tex0, 30, 4) << 19) |
                ((unsigned(q_exponent) & 511u) << 23)};
    std::uint32_t zmin = d.vertices[0].z, zmax = zmin;
    for (unsigned n = 1; n < d.count; ++n) {
      zmin = std::min(zmin, d.vertices[n].z);
      zmax = std::max(zmax, d.vertices[n].z);
    }
    p[7] = {zmin, zmax - zmin, depth_mask(zpsm), depth_write};
    if constexpr (Batching) {
      const bool repeated =
          batch_shape && !raw_raster && !effects && repeat_draw(d, zmin, zmax);
      if (!batch_shape || raw_raster || effects)
        previous_valid = previous_seen = false;
      bool independent = repeated;
      if (independent && d.textured) {
        independent = false;
        bool matched = false;
        for (const auto &t : textures)
          if (&t.image == tex) {
            matched = true;
            independent =
                !intersects(t.footprint, s->footprint) &&
                (!z || !depth_write || !intersects(t.footprint, z->footprint));
            break;
          }
        // Preserve the same full-footprint batching proof for a target-backed
        // texture; primitive/effect admission and mutation flushes are
        // unchanged.
        if (!matched)
          for (const auto &source : surfaces)
            if (&source.image == tex) {
              independent = source.valid &&
                            !intersects(source.footprint, s->footprint) &&
                            (!z || !depth_write ||
                             !intersects(source.footprint, z->footprint));
              break;
            }
      }
      if (independent) {
        const bool alpha_controls =
            (d.test & (1u << 14)) || d.fba || (d.pabe && d.blend);
        pending.color = s;
        pending.depth = z && depth_write ? z : nullptr;
        pending.depth_image = &depth;
        pending.framebuffer = framebuffer;
        pending.pipeline = draw_pipelines[unsigned(alpha_controls)];
        pending.descriptor = descriptor;
        pending.params = p;
        pending.key = previous_key;
        pending.epoch = resource_epoch;
        pending.first = unsigned(vertex_at / sizeof(Vertex));
        pending.rectangle = {left, top, right, bottom};
        pending.zmin = zmin;
        pending.zmax = zmax;
        const auto x = std::min(d.scissor_x, s->image.w),
                   y = std::min(d.scissor_y, s->image.h);
        pending.scissor = {{int(x), int(y)},
                           {std::min(d.scissor_w, s->image.w - x),
                            std::min(d.scissor_h, s->image.h - y)}};
        pending.color_mask = ~std::uint32_t(d.frame >> 32);
        if (color_kind(fpsm) == 1)
          pending.color_mask &= 0xffffff;
        if (color_kind(fpsm) == 2)
          pending.color_mask =
              (pending.color_mask & 0x80f8f8f8) ? 0xffffffffu : 0;
        if (depth_enabled && !method)
          pending.color_mask = 0;
        pending.depth_mask = half_format(zpsm) ? 0xffffffffu : depth_mask(zpsm);
        append_vertices(geometry, vertex_count, items,
                        {left, top, right, bottom});
        return true;
      }
    }

    if (raw_raster) {
      const auto offset = (upload_at + 15) & ~std::size_t(15);
      std::memset(static_cast<std::byte *>(staging.mapped) + offset, 0,
                  raw_state_size);
      const std::array<std::array<std::uint32_t, 4>, 3> record{
          {{left, top, right - left, bottom - top},
           {base, pitch, fpsm, zbase},
           {zpsm, unsigned(depth_used), vertex_count, d.primitive}}};
      std::memcpy(static_cast<std::byte *>(staging.mapped) + offset,
                  record.data(), sizeof(record));
      // The private shader record rounds each 40-byte vertex to three uvec4s;
      // the public Vertex and ordinary vertex-buffer stride remain unchanged.
      for (unsigned i = 0; i < vertex_count; ++i)
        std::memcpy(static_cast<std::byte *>(staging.mapped) + offset +
                        sizeof(record) + 48 * i,
                    &geometry[i], sizeof(Vertex));
      upload_at = offset + raw_state_size;
      p[0][0] = unsigned(offset / 16);
      use_buffer(raw_memory, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
      REEMOTION_GS_RECORD(statistics.raw_pixels +=
                          (right - left) * (bottom - top));
#if REEMOTION_ENABLE_PROFILING
      const auto raw_query = gpu_begin(Phase::gpu_draw);
#endif

      bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, raster_pipeline);

      bind_descriptor(VK_PIPELINE_BIND_POINT_COMPUTE, raster_layout,
                      descriptor);
      const unsigned triangles =
          d.primitive >= 3 && d.primitive != 6 ? vertex_count / 3 : 1;
      const unsigned count = (right - left) * (bottom - top);
      for (unsigned triangle = 0; triangle < triangles; ++triangle)
        for (unsigned first = 0; first < count; first += 1024) {
          p[0][1] = first | (triangle << 22);

          push_constants(VK_PIPELINE_BIND_POINT_COMPUTE, raster_layout,
                         VK_SHADER_STAGE_COMPUTE_BIT, sizeof(p), p.data());
          REEMOTION_GS_RECORD(statistics.compute_dispatches += 1);
          vkCmdDispatch(command, 1, 1, 1);
          memory_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
#if REEMOTION_ENABLE_PROFILING
      gpu_end(raw_query);
#endif
      written(*color_pixels);
      if (depth_pixels && depth_write)
        written(*depth_pixels);
    } else {
      GS_SCOPE(profile_record, record);
      std::memcpy(static_cast<std::byte *>(vertices.mapped) + vertex_at,
                  geometry.data(), sizeof(Vertex) * vertex_count);
      start_pass(s->image, draw_pass, framebuffer, &depth);
      const bool alpha_controls =
          (d.test & (1u << 14)) || d.fba || (d.pabe && (d.blend || d.aa1));

      bind_pipeline(
          VK_PIPELINE_BIND_POINT_GRAPHICS,
          draw_pipelines[unsigned(alpha_controls) | (unsigned(effects) << 1) |
                         (unsigned(mip_controls) << 2)]);
      const unsigned first_vertex = unsigned(vertex_at / sizeof(Vertex));
      bind_vertices();
      vertex_at += sizeof(Vertex) * vertex_count;
      const unsigned x = std::min(d.scissor_x, s->image.w),
                     y = std::min(d.scissor_y, s->image.h);
      VkRect2D scissor{{int(x), int(y)},
                       {std::min(d.scissor_w, s->image.w - x),
                        std::min(d.scissor_h, s->image.h - y)}};

      set_scissor(scissor);

      bind_descriptor(VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout, descriptor);

      push_constants(VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout,
                     VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                     sizeof(p), p.data());
      REEMOTION_GS_RECORD(statistics.graphics_draws += 1);
      vkCmdDraw(command, vertex_count, 1, first_vertex, 0);
      REEMOTION_GS_RECORD(record_batch(items));
      std::uint32_t color_mask = ~std::uint32_t(d.frame >> 32);
      if (color_kind(fpsm) == 1)
        color_mask &= 0xffffff;
      if (color_kind(fpsm) == 2)
        color_mask = (color_mask & 0x80f8f8f8) ? 0xffffffffu : 0;
      if (depth_enabled && !method)
        color_mask = 0;
      const std::array<unsigned, 4> rectangle{left, top, right, bottom};
      if (!dirty(*s, *color_pixels, rectangle, color_mask))
        return false;
      if (z && depth_write)
        if (!dirty(*z, *depth_pixels, rectangle,
                   half_format(zpsm) ? 0xffffffffu : depth_mask(zpsm)))
          return false;
    }
    if (d.aa1 && !line && d.primitive != 0 && d.primitive != 6) {
      std::array<Vertex, 3> sorted{d.vertices[0], d.vertices[1], d.vertices[2]};
      // The primary software reference generates edge passes in this Y order.
      for (unsigned i = 1; i < 3; ++i)
        for (unsigned j = i; j && sorted[j].y < sorted[j - 1].y; --j)
          std::swap(sorted[j], sorted[j - 1]);
      const double cross =
          double(sorted[1].x - sorted[0].x) * (sorted[2].y - sorted[0].y) -
          double(sorted[1].y - sorted[0].y) * (sorted[2].x - sorted[0].x);
      if (cross != 0) {
        const bool positive = cross > 0;
        const std::array<bool, 3> top_left{
            sorted[0].y == sorted[1].y || !positive, positive,
            sorted[1].y != sorted[2].y && !positive};
        constexpr unsigned ends[3][2]{{0, 1}, {0, 2}, {1, 2}};
        constexpr unsigned clips[3][2]{{1, 2}, {2, 0}, {0, 1}};
        // Clipping edge 1 is directed from vertex 2 to vertex 0.
        constexpr unsigned clip_ends[3][2]{{0, 1}, {2, 0}, {1, 2}};
        for (unsigned i = 0; i < 3; ++i) {
          Draw edge = d;
          edge.primitive = 1;
          edge.count = 2;
          edge.vertices[0] = sorted[ends[i][0]];
          edge.vertices[1] = sorted[ends[i][1]];
          const float dx = edge.vertices[1].x - edge.vertices[0].x,
                      dy = edge.vertices[1].y - edge.vertices[0].y;
          TriangleEdge record;
          record.top_left = top_left[i];
          record.side = top_left[i] ^ (std::abs(dx) >= std::abs(dy) &&
                                       dy != 0 && ((dx >= 0) == (dy >= 0)));
          record.positive = positive;
          for (unsigned j = 0; j < 2; ++j) {
            const auto c = clips[i][j];
            const auto &a = sorted[clip_ends[c][0]],
                       &b = sorted[clip_ends[c][1]];
            record.clips[j] = {int(a.x * 16), int(a.y * 16), int(b.x * 16),
                               int(b.y * 16)};
            record.inclusive[j] = top_left[c];
          }
          if (!draw(edge, &record))
            return false;
        }
      }
    }
    return true;
  }
  bool present(const Scanout &scan) {
    GS_SCOPE(profile_present, display);
    REEMOTION_GS_RECORD(profile_admit());
    if (!boundary())
      return false;
    if (scan.field > 1)
      return fail("Invalid GS scanout field");
    struct Circuit {
      unsigned base{}, width{}, psm{}, x{}, y{}, dx{}, dy{}, magh{1}, magv{1},
          clocks{}, lines{};
      bool enabled{};
    };
    std::array<Circuit, 2> circuits;
    unsigned hdiv = 16, vdiv = 4, dx = 4095, dy = 2047;
    for (unsigned n = 0; n < 2; ++n) {
      auto &c = circuits[n];
      c.enabled = scan.pmode & (1u << n);
      if (!c.enabled)
        continue;
      const auto fb = scan.dispfb[n], disp = scan.display[n];
      c.base = field(fb, 0, 9) * 8192;
      c.width = field(fb, 9, 6) * 64;
      c.psm = field(fb, 15, 5);
      c.x = field(fb, 32, 11);
      c.y = field(fb, 43, 11);
      c.dx = field(disp, 0, 12);
      c.dy = field(disp, 12, 11);
      c.magh = field(disp, 23, 4) + 1;
      c.magv = field(disp, 27, 2) + 1;
      c.clocks = field(disp, 32, 12) + 1;
      c.lines = field(disp, 44, 11) + 1;
      if (c.psm != 0 && c.psm != 1 && c.psm != 2 && c.psm != 10 &&
          !(n == 0 && c.psm == 0x12))
        return fail("Unsupported GS display format for read circuit");
      hdiv = std::min(hdiv, c.magh);
      vdiv = std::min(vdiv, c.magv);
      dx = std::min(dx, c.dx);
      dy = std::min(dy, c.dy);
    }
    const bool interlaced = scan.smode2 & 1, frame_mode = scan.smode2 & 2,
               feedback = scan.extwrite & 1;
    const bool bob = interlaced && reconstruction == ScanoutReconstruction::bob;
    unsigned w = 0, h = 0;
    if (!(scan.pmode & 3)) {
      hdiv = vdiv = 1;
      dx = dy = 0;
      w = 640;
      h = (((scan.smode1 >> 13) & 3) == 3 ? 256 : 224) * (interlaced ? 2 : 1);
    }
    std::array<std::array<std::uint32_t, 4>, 8> p{};
    std::array<std::optional<Footprint>, 2> sources;
    for (unsigned n = 0; n < 2; ++n) {
      const auto &c = circuits[n];
      if (!c.enabled)
        continue;
      const unsigned ox = c.dx - dx, oy = c.dy - dy;
      w = std::max(w, (ox + c.clocks + hdiv - 1) / hdiv);
      h = std::max(h, (oy + c.lines + vdiv - 1) / vdiv);
      unsigned sw = (c.clocks + c.magh - 1) / c.magh,
               sh = (c.lines + c.magv - 1) / c.magv;
      if (interlaced)
        sh = frame_mode ? (sh + 1) / 2 : (sh + 1) & ~1u;
      if (c.psm == 0x12)
        sw = (sw * 3 + 1) / 2 + 1;
      sources[n] = footprint(c.psm == 0x12 ? 2 : c.psm, c.base, c.width, c.x,
                             c.y, sw, sh, nullptr, true);
      if (!sources[n])
        return false;
      p[2 + n * 2] = {c.base, c.width, c.psm, c.x | (c.y << 16)};
      p[3 + n * 2] = {ox, oy, c.clocks, c.lines};
    }
    if (!w || !h || w > 2048 || h > 2048)
      return fail("Unsupported GS scanout dimensions");
    const unsigned fbbase = field(scan.extbuf, 0, 14) * 256,
                   fbbw = field(scan.extbuf, 14, 6) * 64,
                   fbx = field(scan.extbuf, 32, 11),
                   fby = field(scan.extbuf, 43, 11),
                   fw = field(scan.extdata, 32, 12) + 1,
                   fh = field(scan.extdata, 44, 11) + 1;
    const bool field_write = interlaced && !field(scan.extbuf, 22, 1);
    std::optional<Footprint> destination;
    if (feedback) {
      if (field(scan.extbuf, 20, 2) > 1)
        return fail("Reserved GS feedback source");
      destination = footprint(0, fbbase, fbbw, fbx, fby, fw,
                              field_write ? fh * 2 : fh, nullptr, true);
      if (!destination)
        return false;
      if (!feedback_memory.handle &&
          !buffer(feedback_memory, 32U << 20,
                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false))
        return false;
    }
    Image *scan_source = nullptr;
    const auto &first = circuits[0];
    if (!interlaced && !feedback && (scan.pmode & 3) == 1 &&
        (scan.pmode & 32) && field(scan.pmode, 8, 8) == 255 && first.psm == 0 &&
        first.clocks % first.magh == 0 && first.lines % first.magv == 0)
      for (auto &s : surfaces)
        if (s.image.handle && s.valid && !s.depth && s.psm == 0 &&
            s.base == first.base && s.width == first.width &&
            !s.footprint.aliased && first.x + w <= s.image.w &&
            first.y + h <= s.image.h) {
          scan_source = &s.image;
          s.last_use = ++use_tick;
          break;
        }
    // Resolve every read/write alias before producing the immutable feedback
    // snapshot. Later feedback stores cannot alter any source of this field.
    for (const auto &f : sources)
      if (!scan_source && f && !resolve(*f))
        return false;
    if (destination && !resolve(*destination))
      return false;
    if (output.w != w || output.h != h) {
      if (!submit(SubmitReason::resize))
        return false;
      if (!retire(output))
        return false;
      if (!image(output, w, h, VK_FORMAT_R8G8B8A8_UNORM, scan_pass))
        return false;
      scan_history_valid = false;
    }
    const std::array<std::uint64_t, 6> history{scan.smode1 & (3ULL << 13),
                                               scan.smode2 & 3,
                                               scan.display[0],
                                               scan.display[1],
                                               scan.pmode & 3,
                                               (std::uint64_t(hdiv) << 32) |
                                                   vdiv};
    if (!begin())
      return false;
    if (!scan_history_valid || scan_history != history) {
      use_image(output, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT);
      VkClearColorValue color{};
      for (unsigned n = 0; n < 3; ++n)
        color.float32[n] = float(field(scan.bgcolor, n * 8, 8)) / 255;
      color.float32[3] = 1;
      const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                          1};
      vkCmdClearColorImage(command, output.handle, VK_IMAGE_LAYOUT_GENERAL,
                           &color, 1, &range);
      scan_history = history;
      scan_history_valid = true;
    }
    unsigned feedback_record = 0;
    if (feedback) {
      if (!reserve(32 + 15))
        return false;
      const auto offset = (upload_at + 15) & ~std::size_t(15);
      const std::array<std::uint32_t, 8> sampling{
          std::uint32_t(std::int32_t(field(scan.extdata, 0, 12)) -
                        std::int32_t(dx)),
          std::uint32_t(std::int32_t(field(scan.extdata, 12, 11)) -
                        std::int32_t(dy)),
          field(scan.extdata, 23, 4) + 1,
          field(scan.extdata, 27, 2) + 1,
          fw,
          fh,
          0,
          0};
      std::memcpy(static_cast<std::byte *>(staging.mapped) + offset,
                  sampling.data(), sizeof(sampling));
      upload_at = offset + sizeof(sampling);
      feedback_record = unsigned(offset / 4);
    }
    if (scan_source) {
      const auto descriptor = set(true, output, *scan_source);
      if (!descriptor)
        return false;
      start_pass(output, scan_pass);
      bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, scan_pipeline);
      bind_descriptor(VK_PIPELINE_BIND_POINT_GRAPHICS, scan_layout, descriptor);
      set_scissor({{0, 0}, {w, h}});
      const std::array<unsigned, 4> area{w, h, first.x, first.y};
      push_constants(VK_PIPELINE_BIND_POINT_GRAPHICS, scan_layout,
                     VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(area), area.data());
      vkCmdDraw(command, 3, 1, 0, 0);
      REEMOTION_GS_RECORD(++statistics.graphics_draws);
      REEMOTION_GS_RECORD(++statistics.scanout_reuses);
    } else {
      p[0][0] = 7;
      p[1] = {w, h, std::uint32_t(scan.pmode), std::uint32_t(scan.bgcolor)};
      p[6] = {circuits[0].magh, circuits[0].magv, circuits[1].magh,
              circuits[1].magv};
      p[7] = {hdiv, vdiv,
              unsigned(interlaced) | (unsigned(frame_mode) << 1) |
                  (unsigned(feedback) << 2) | (field(scan.extbuf, 20, 1) << 3) |
                  (unsigned(bob) << 4),
              scan.field};
      // Vulkan 1.1 guarantees 65535 workgroups in X, not 65536.
      for (unsigned first = 0; first < w * h; first += 65535 * 64) {
        p[0][2] = first;
        if (!dispatch(p, std::min(65535 * 64u, w * h - first)))
          return false;
      }
      use_image(output, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT);
      use_buffer(linear_memory, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT);
      std::array<VkBufferImageCopy, 64> regions{};
      unsigned region_count = 0;
      auto copy_regions = [&] {
        if (region_count)
          vkCmdCopyBufferToImage(command, linear_memory.handle, output.handle,
                                 VK_IMAGE_LAYOUT_GENERAL, region_count,
                                 regions.data());
        region_count = 0;
      };
      if (interlaced && !bob) {
        // Deterministic weave: preserve the last completed opposite field.
        for (unsigned row = scan.field; row < h; row += 2) {
          auto &r = regions[region_count++];
          r.bufferOffset = std::uint64_t(row) * w * 4;
          r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          r.imageOffset = {0, int(row), 0};
          r.imageExtent = {w, 1, 1};
          if (region_count == regions.size())
            copy_regions();
        }
        copy_regions();
      } else {
        regions[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        regions[0].imageExtent = {w, h, 1};
        region_count = 1;
        copy_regions();
      }
    }
    if (feedback) {
      // Feedback samples VCK/scanline coordinates directly, independently of
      // the host image's pixel grid. Snapshot the entire input before stores.
      p[0] = {9, feedback_record, 0, 0};
      for (unsigned first = 0; first < fw * fh; first += 65535 * 64) {
        p[0][2] = first;
        if (!dispatch(p, std::min(65535 * 64u, fw * fh - first), nullptr, true))
          return false;
      }
      p = {};
      p[0] = {8, 0, fbbase, fbbw};
      p[1] = {fbx, fby, fw, fh};
      p[5] = {field(scan.extbuf, 23, 2), field(scan.extbuf, 25, 2),
              unsigned(destination->aliased), unsigned(field_write)};
      p[6][0] = scan.field;
      const unsigned batch = destination->aliased ? 1024 : 65536;
      for (unsigned first = 0; first < fw * fh; first += batch) {
        p[7] = {first, std::min(batch, fw * fh - first), 0, 0};
        if (!dispatch(p, destination->aliased ? 1 : p[7][1], nullptr, true))
          return false;
      }
      written(*destination);
    }
    if (!surface)
      return submit(SubmitReason::present);
    int dw, dh;
    SDL_Vulkan_GetDrawableSize(window, &dw, &dh);
    if (dw <= 0 || dh <= 0)
      return submit(SubmitReason::present);
    if (!swapchain || unsigned(dw) != swap_size.width ||
        unsigned(dh) != swap_size.height)
      if (!make_swapchain())
        return false;
    unsigned index = 0;
    auto acquired_status = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                                 acquired, {}, &index);
    if (acquired_status == VK_ERROR_OUT_OF_DATE_KHR)
      return make_swapchain();
    if (acquired_status != VK_SUBOPTIMAL_KHR &&
        !check(acquired_status, "vkAcquireNextImageKHR"))
      return false;
    if (!begin())
      return false;
    use_image(output, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
    barrier(swap_images[index], VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue black{};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(command, swap_images[index],
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1,
                         &range);
    barrier(swap_images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const float scale =
        std::min(float(swap_size.width) / w, float(swap_size.height) / h);
    const int out_w = int(w * scale), out_h = int(h * scale),
              x = (int(swap_size.width) - out_w) / 2,
              y = (int(swap_size.height) - out_h) / 2;
    VkImageBlit blit{};
    blit.srcSubresource =
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int(w), int(h), 1};
    blit.dstOffsets[0] = {x, y, 0};
    blit.dstOffsets[1] = {x + out_w, y + out_h, 1};
    vkCmdBlitImage(command, output.handle, VK_IMAGE_LAYOUT_GENERAL,
                   swap_images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &blit, VK_FILTER_NEAREST);
    barrier(swap_images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (!submit(SubmitReason::present, acquired, render_done[index]))
      return false;
    auto pi = info<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &render_done[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &index;
    auto r = vkQueuePresentKHR(queue, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR)
      return make_swapchain();
    return check(r, "vkQueuePresentKHR");
  }
};
VulkanRenderer::VulkanRenderer(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
VulkanRenderer::~VulkanRenderer() = default;
Result<std::unique_ptr<VulkanRenderer>>
VulkanRenderer::create(void *window, IndexCacheStorage indices,
                       ScanoutReconstruction reconstruction) {
  auto p = std::make_unique<Impl>();
  p->index_storage = indices;
  p->window = static_cast<SDL_Window *>(window);
  p->reconstruction = reconstruction;
  if (!p->init())
    return failure(Error{{}, p->message});
  return std::unique_ptr<VulkanRenderer>(new VulkanRenderer(std::move(p)));
}
bool VulkanRenderer::draw(const Draw &d) {
  const bool accepted = impl_->message.empty() && impl_->draw(d);
  if (accepted) {
    REEMOTION_GS_RECORD(impl_->statistics.primitives +=
                        d.primitive >= 3 && d.primitive <= 5 ? d.count / 3 : 1);
  }
  return accepted;
}
bool VulkanRenderer::upload(std::uint64_t blit, std::uint64_t position,
                            std::uint64_t size,
                            std::span<const std::byte> bytes) {
  return upload_range(blit, position, size, 0,
                      field(size, 0, 12) * field(size, 32, 12), bytes);
}
bool VulkanRenderer::upload_range(std::uint64_t blit, std::uint64_t position,
                                  std::uint64_t size, std::uint32_t first_pixel,
                                  std::uint32_t pixel_count,
                                  std::span<const std::byte> bytes) {
  auto &s = *impl_;
  if (!s.boundary())
    return false;
  REEMOTION_GS_RECORD(s.profile_admit());
  const unsigned base = field(blit, 32, 14) * 256,
                 width = field(blit, 48, 6) * 64, psm = field(blit, 56, 6),
                 w = field(size, 0, 12), h = field(size, 32, 12),
                 x = field(position, 32, 11), y = field(position, 48, 11);
  if (!s.message.empty())
    return false;
  if (!upload_format(psm) || !pixel_count || first_pixel > w * h ||
      pixel_count > w * h - first_pixel ||
      bytes.size() != (std::uint64_t(pixel_count) * transfer_bits(psm) + 7) / 8)
    return s.fail("Invalid GS host-to-local transfer");
  auto f = s.footprint(psm, base, width, x, y, w, h);
  if (!f || !s.resolve(*f))
    return false;
  const auto padded = (bytes.size() + 3) & ~std::size_t(3);
  if (!s.reserve(padded))
    return false;
  const auto offset = s.upload_at;
  std::memset(static_cast<std::byte *>(s.staging.mapped) + offset, 0, padded);
  std::memcpy(static_cast<std::byte *>(s.staging.mapped) + offset, bytes.data(),
              bytes.size());
  s.upload_at += padded;
  std::array<std::array<std::uint32_t, 4>, 8> p{};
  p[0] = {0, psm, base, width};
  p[1] = {x, y, w, h};
  p[2][0] = offset;
  p[3] = {first_pixel, pixel_count, 0, 0};
  bool aliased = f->aliased;
  if (first_pixel || pixel_count != w * h) {
    const auto row = first_pixel / w,
               last = (first_pixel + pixel_count - 1) / w;
    auto range =
        s.footprint(psm, base, width, x + (row == last ? first_pixel % w : 0),
                    y + row, row == last ? pixel_count : w, last - row + 1);
    if (!range)
      return false;
    aliased = range->aliased;
  }
  if (aliased) {
    const std::uint32_t count = pixel_count;
    for (std::uint32_t first = 0; first < count; first += 1024) {
      p[2][1] = first;
      p[2][2] = std::min(first + 1024, count);
      p[2][3] = 1;
      if (!s.dispatch(p, 1))
        return false;
      s.upload_at = std::max(s.upload_at, offset + padded);
    }
  } else {
    // Bounded dispatch dimensions also cover direct host API transfers. The
    // queue barrier orders wrapping between chunks without serializing an
    // otherwise injective chunk's pixels.
    for (std::uint32_t first = 0; first < pixel_count; first += 65536) {
      p[2][0] = offset + std::uint64_t(first) * transfer_bits(psm) / 8;
      p[3] = {first_pixel + first, std::min(65536u, pixel_count - first), 0, 0};
      if (!s.dispatch(p, p[3][1]))
        return false;
      s.upload_at = std::max(s.upload_at, offset + padded);
    }
  }
  REEMOTION_GS_RECORD(s.statistics.uploaded_bytes += bytes.size());
  s.written(*f);
  return true;
}
bool VulkanRenderer::move(std::uint64_t blit, std::uint64_t position,
                          std::uint64_t size) {
  auto &s = *impl_;
  if (!s.boundary())
    return false;
  const unsigned sp = field(blit, 24, 6), dp = field(blit, 56, 6),
                 sb = field(blit, 0, 14) * 256, db = field(blit, 32, 14) * 256,
                 sw = field(blit, 16, 6) * 64, dw = field(blit, 48, 6) * 64,
                 sx = field(position, 0, 11), sy = field(position, 16, 11),
                 dx = field(position, 32, 11), dy = field(position, 48, 11),
                 w = field(size, 0, 12), h = field(size, 32, 12);
  if (!s.message.empty())
    return false;
  if (!upload_format(sp) || !upload_format(dp) ||
      transfer_bits(sp) != transfer_bits(dp))
    return s.fail("Invalid GS local-copy format pair");
  if (!w || !h)
    return true;
  auto copy_footprint = [&](unsigned psm, unsigned base, unsigned pitch,
                            unsigned x,
                            unsigned y) -> std::optional<Footprint> {
    Footprint result;
    result.lanes = source_lanes(psm);
    result.aliased = w > 2048;
    std::bitset<512> tiles;
    for (unsigned first = 0; first < w;) {
      const unsigned column = (x + first) & 2047,
                     count = std::min(w - first, 2048 - column);
      auto part = s.footprint(psm, base, pitch, column, y, count, h, &tiles);
      if (!part)
        return {};
      result.pages |= part->pages;
      result.aliased |= part->aliased;
      first += count;
    }
    return result;
  };
  auto source = copy_footprint(sp, sb, sw, sx, sy);
  auto destination = copy_footprint(dp, db, dw, dx, dy);
  if (!source || !destination || !s.resolve(*source) ||
      !s.resolve(*destination))
    return false;
  const bool rectangles =
      sb == db && sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h;
  bool reverse_x = field(position, 60, 1) && (!rectangles || sx < dx);
  bool reverse_y = field(position, 59, 1) && (!rectangles || sy < dy);
  // Pinned software GS models the same-page buffered overlap shortcut with
  // backward traversal. Preserve that empirical policy separately from DIR.
  const unsigned start_y = sy + (reverse_y ? h - 1 : 0),
                 dest_y = dy + (reverse_y ? h - 1 : 0);
  if (!reverse_x && rectangles) {
    const bool xpage = sx < dx && sx / page_width(dp) == dx / page_width(dp);
    const bool ypage = start_y < dest_y &&
                       start_y / page_height(dp) == dest_y / page_height(dp);
    if (xpage)
      reverse_x = true;
    if (ypage && !reverse_y)
      reverse_y = true;
  }
  // Even disjoint nibble lanes can share SSBO words. Keep source reads and
  // destination RMW ordered whenever physical pages overlap.
  const bool serial =
      (source->pages & destination->pages).any() || destination->aliased;
  std::array<std::array<std::uint32_t, 4>, 8> p{};
  p[0] = {5, sp, sb, sw};
  p[1] = {sx, sy, w, h};
  p[2] = {dp, db, dw,
          unsigned(reverse_x) | (unsigned(reverse_y) << 1) |
              (unsigned(serial) << 2)};
  const unsigned batch = serial ? 1024 : 65536, count = w * h;
  for (unsigned first = 0; first < count; first += batch) {
    p[3] = {dx, dy, first, std::min(batch, count - first)};
    if (!s.dispatch(p, serial ? 1 : p[3][3]))
      return false;
  }
  s.written(*destination);
  return true;
}
bool VulkanRenderer::download(std::uint64_t blit, std::uint64_t position,
                              std::uint64_t size, std::uint32_t byte_offset,
                              std::span<std::byte> bytes) {
  auto &s = *impl_;
  if (!s.boundary())
    return false;
  const unsigned psm = field(blit, 24, 6), base = field(blit, 0, 14) * 256,
                 width = field(blit, 16, 6) * 64, x = field(position, 0, 11),
                 y = field(position, 16, 11), w = field(size, 0, 12),
                 h = field(size, 32, 12);
  if (!s.message.empty())
    return false;
  if (!upload_format(psm) || bytes.size() > 65536 || byte_offset % 4)
    return s.fail("Invalid GS download range");
  if (bytes.empty())
    return true;
  const unsigned total = (w * h * transfer_bits(psm) + 7) / 8;
  const auto available = (total + 15) & ~15u;
  if (byte_offset >= available || bytes.size() > available - byte_offset)
    return s.fail("GS download range exceeds the transfer");
  auto f = s.footprint(psm, base, width, x, y, w, h);
  if (!f || !s.resolve(*f))
    return false;
  const auto padded = (bytes.size() + 3) & ~std::size_t(3);
  std::array<std::array<std::uint32_t, 4>, 8> p{};
  p[0] = {6, psm, base, width};
  p[1] = {x, y, w, h};
  p[2] = {byte_offset, total, unsigned(bytes.size()), 0};
  if (!s.dispatch(p, padded / 4))
    return false;
  VkBufferCopy copy{0, 0, padded};
  s.use_buffer(s.linear_memory, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_ACCESS_TRANSFER_READ_BIT);
  s.use_buffer(s.read_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_ACCESS_TRANSFER_WRITE_BIT);
  s.vkCmdCopyBuffer(s.command, s.linear_memory.handle, s.read_buffer.handle, 1,
                    &copy);
  s.use_buffer(s.read_buffer, VK_PIPELINE_STAGE_HOST_BIT,
               VK_ACCESS_HOST_READ_BIT);
  if (!s.submit(SubmitReason::readback))
    return false;
  std::memcpy(bytes.data(), s.read_buffer.mapped, bytes.size());
  REEMOTION_GS_RECORD(s.statistics.readback_bytes += padded);
  return true;
}
bool VulkanRenderer::load_clut(const ClutLoad &load) {
  return impl_->message.empty() && impl_->load_clut(load);
}
bool VulkanRenderer::texture_flush() {
  auto &s = *impl_;
  if (!s.boundary() || !s.message.empty() || !s.reserve())
    return false;
  // All subsequent consumers establish their resource-specific dependencies.
  return true;
}
bool VulkanRenderer::finish() { return impl_->submit(); }
bool VulkanRenderer::flush_draws() {
  return !impl_->pending.vertices || impl_->flush_batch();
}
bool VulkanRenderer::present(const Scanout &s) {
  return impl_->message.empty() && impl_->present(s);
}
bool VulkanRenderer::reset() {
  auto &s = *impl_;
  if (!s.resolve(0, local_bytes) || !s.submit(SubmitReason::reset))
    return false;
  for (auto &t : s.textures)
    s.destroy(t.image);
  for (auto &t : s.surfaces)
    s.destroy(t.image);
  s.destroy(s.output);
  s.scan_history_valid = false;
  s.clut_known.reset();
  return true;
}
const std::string &VulkanRenderer::error() const { return impl_->message; }
Result<std::vector<std::uint32_t>> VulkanRenderer::readback() {
  auto &s = *impl_;
  if (!s.output.handle)
    return failure(Error{{}, "No GS scanout is available"});
  if (!s.read_image(s.output))
    return failure(Error{{}, s.message});
  std::vector<std::uint32_t> result(std::size_t(s.output.w) * s.output.h);
  std::memcpy(result.data(), s.read_buffer.mapped, result.size() * 4);
  return result;
}
Result<std::vector<std::byte>>
VulkanRenderer::read_local_memory(std::uint32_t offset, std::uint32_t size) {
  auto &s = *impl_;
  if (offset > local_bytes || size > local_bytes - offset)
    return failure(Error{{}, "GS local-memory observation exceeds VRAM"});
  if (!size)
    return std::vector<std::byte>{};
  if (!s.message.empty() || !s.resolve(offset, size) || !s.reserve())
    return failure(Error{{}, s.message});
  const unsigned first = offset & ~3u, end = (offset + size + 3) & ~3u;
  s.use_buffer(s.raw_memory, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_ACCESS_TRANSFER_READ_BIT);
  s.use_buffer(s.read_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_ACCESS_TRANSFER_WRITE_BIT);
  VkBufferCopy copy{first, 0, end - first};
  s.vkCmdCopyBuffer(s.command, s.raw_memory.handle, s.read_buffer.handle, 1,
                    &copy);
  s.use_buffer(s.read_buffer, VK_PIPELINE_STAGE_HOST_BIT,
               VK_ACCESS_HOST_READ_BIT);
  if (!s.submit(SubmitReason::readback))
    return failure(Error{{}, s.message});
  REEMOTION_GS_RECORD(s.statistics.readback_bytes += end - first);
  std::vector<std::byte> result(size);
  std::memcpy(result.data(),
              static_cast<const std::byte *>(s.read_buffer.mapped) + offset -
                  first,
              size);
  return result;
}
unsigned VulkanRenderer::width() const { return impl_->output.w; }
unsigned VulkanRenderer::height() const { return impl_->output.h; }
RendererStatistics VulkanRenderer::statistics() const {
#if REEMOTION_ENABLE_PROFILING
  return impl_->statistics;
#else
  return {};
#endif
}
} // namespace reemotion::gs

#undef REEMOTION_GS_RECORD
