#pragma once
#include "reemotion/support/result.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace reemotion::gs {
// Borrowed device-only port; callbacks execute on the EE owner. No CPU state
// crosses this boundary. Accepted transfers own all source bytes.
struct Port {
  void *owner{};
  std::uint32_t (*read)(void *, std::uint64_t, std::uint32_t,
                        std::uint64_t &){};
  std::uint32_t (*write)(void *, std::uint64_t, std::uint32_t, std::uint64_t,
                         std::uint64_t){};
  bool (*gif)(void *, std::span<const std::byte>){};
  bool (*advance)(void *, std::uint64_t){};
  bool (*interrupt)(void *){};
  // Output borrows caller-owned host scratch, never guest RAM. An empty
  // span queries padded available bytes without consuming FIFO data.
  std::uint32_t (*read_fifo)(void *, std::span<std::byte>, std::uint32_t &){};
  bool (*gif_path)(void *, std::uint32_t, std::span<const std::byte>){};
  bool (*reset_gif)(void *){};
  // EE-owner proof: every submitted command has been acknowledged, no
  // unobserved failure or level IRQ remains. Missing capability means unknown.
  // This does not prove GPU retirement.
  bool (*quiescent)(void *){};
  // EE-only pause fence: poll existing replies without advancing guest time.
  // 0=drained, 5=pending, 4=failed. Callback wakes an owner waiter; passing
  // nullptr unregisters it and synchronizes any in-flight notification.
  // A registered drain confirms an ordered GPU marker. Unregistration alone
  // does not establish GPU completion.
  std::uint32_t (*drain)(void *, void *, void (*)(void *)){};
};
struct Vertex {
  float x{}, y{}, u{}, v{};
  std::uint32_t color{};
  std::uint32_t z{};
  float s{}, t{}, q = 1, fog{};
};
struct Draw {
  std::array<Vertex, 6> vertices{};
  unsigned count{};
  std::uint32_t primitive = 3;
  std::uint64_t frame{}, tex0{}, tex1{}, clamp{}, alpha{}, test{}, zbuf{};
  std::uint64_t texa = 128ULL << 32;
  std::uint64_t dimx{};
  std::array<std::uint64_t, 2> miptbp{};
  std::uint32_t fog_color{}, scan_mask{};
  unsigned scissor_x{}, scissor_y{}, scissor_w{}, scissor_h{};
  bool textured{}, blend{}, color_clamp = true, stq{}, pabe{}, fba{},
                            fog_enabled{}, dither{}, aa1{};
};
struct Scanout {
  std::uint64_t pmode{}, smode1{}, smode2{}, dispfb[2]{}, display[2]{},
      bgcolor{}, extbuf{}, extdata{}, extwrite{};
  std::uint32_t field{};
};
struct RendererStatistics {
  std::uint64_t uploaded_bytes{}, texture_decodes{}, clut_loads{},
      descriptor_updates{}, submissions{}, fence_waits{}, readback_bytes{};
  std::uint64_t primitives{}, graphics_draws{}, compute_dispatches{},
      pipeline_binds{}, descriptor_binds{}, vertex_binds{}, scissor_sets{},
      push_bytes{}, batches{}, batched_primitives{}, max_batch{}, pass_ends{},
      barriers{}, decode_pixels{}, alias_pixels{}, raw_pixels{}, gpu_ranges{},
      gpu_missing{};
  std::uint64_t async_submissions{}, slot_waits{}, retired_resources{},
      retired_peak{}, retired_bytes_peak{}, target_reuses{}, image_copies{},
      scanout_reuses{};
  // finish, present, arena, vertices, descriptors, eviction, readback, reset,
  // initialize, resize, teardown. Observation has no side effects.
  std::array<std::uint64_t, 11> submit_reasons{};
  // 1, 2, 3..4, ... 513..1024 accepted primitives per graphics batch.
  std::array<std::uint64_t, 11> batch_sizes{};
};
struct ClutLoad {
  std::uint64_t tex0{}, texclut{};
};
struct PixelLocation {
  std::uint32_t byte_offset{}, bit_shift{}, bit_width{};
};
enum class IndexCacheStorage { automatic, r32_uint };
// Host reconstruction only; guest feedback always samples the original field.
// weave retains the preceding opposite field for exact scanout observations.
// bob reconstructs missing lines from this field, avoiding temporal combing.
enum class ScanoutReconstruction { weave, bob };
// Renderer callbacks are main-thread-only. The parser and VRAM address model
// are independent of Vulkan, enabling reference and transport tests.
class Backend {
public:
  virtual ~Backend() = default;
  virtual bool draw(const Draw &) = 0;
  // Record an accepted prefix before its Transport acknowledgement. This does
  // not submit or wait; FINISH and observations retain their existing fences.
  virtual bool flush_draws() { return true; }
  virtual bool upload(std::uint64_t, std::uint64_t, std::uint64_t,
                      std::span<const std::byte>) = 0;
  // A range retains the original rectangle and addresses its row-major pixels.
  // Only explicit guest download crosses back to the execution owner.
  virtual bool upload_range(std::uint64_t, std::uint64_t, std::uint64_t,
                            std::uint32_t, std::uint32_t,
                            std::span<const std::byte>) {
    return false;
  }
  virtual bool move(std::uint64_t, std::uint64_t, std::uint64_t) {
    return false;
  }
  virtual bool download(std::uint64_t, std::uint64_t, std::uint64_t,
                        std::uint32_t, std::span<std::byte>) {
    return false;
  }
  virtual bool load_clut(const ClutLoad &) = 0;
  virtual bool texture_flush() = 0;
  virtual bool finish() = 0;
  virtual bool present(const Scanout &) = 0;
  virtual bool reset() = 0;
  virtual const std::string &error() const = 0;
};
// PSM-specific byte address within the 4 MiB local memory. CT24 uses the
// CT32 word layout; callers preserve its unused high byte.
[[nodiscard]] Result<std::uint32_t> pixel_address(unsigned psm, unsigned base,
                                                  unsigned width, unsigned x,
                                                  unsigned y);
[[nodiscard]] Result<PixelLocation> pixel_location(unsigned psm, unsigned base,
                                                   unsigned width, unsigned x,
                                                   unsigned y);
class Core {
  struct Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit Core(Backend &);
  ~Core();
  bool gif(std::span<const std::byte>);
  bool gif(std::uint32_t path, std::span<const std::byte>);
  void reset_gif();
  bool write(unsigned address, std::uint64_t value);
  bool present(std::uint32_t field = 0);
  bool finish();
  bool flush_draws();
  bool read_fifo(std::span<std::byte>);
  std::uint32_t readable_bytes() const;
  const std::string &error() const;
  std::uint32_t take_events();
  std::uint64_t signal_label() const;
};
// Two SPSC endpoints plus bounded, preallocated payload storage. The EE owner
// submits; the SDL owner pumps. Only cancel is callable by either owner.
// After an explicit FINISH clear and subsequent GIF submission, a low CSR
// observation may wait for those already accepted commands' actual replies.
// The SDL owner must continue pumping while EE waits; reset revokes that fence.
class Transport {
  struct Impl;
  std::unique_ptr<Impl> impl_;

public:
  Transport();
  ~Transport();
  Transport(const Transport &) = delete;
  Transport &operator=(const Transport &) = delete;
  Port port();
  void bind_wakeup(void *,
                   void (*)(void *)); // Before starting either endpoint.
  // Main-owner nonblocking queue visit (backend calls may wait for the GPU).
  // At most256 commands and one presentation, returning to SDL between fields.
  // A completed command's reply is retained on backpressure, never replayed.
  [[nodiscard]] Result<void> pump(Core &);
  void cancel() noexcept;
  std::uint64_t presented() const noexcept;
};
class VulkanRenderer final : public Backend {
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit VulkanRenderer(std::unique_ptr<Impl>);

public:
  ~VulkanRenderer();
  // window is an SDL_Window*, or null for offscreen verification.
  static Result<std::unique_ptr<VulkanRenderer>>
  create(void *window = nullptr,
         IndexCacheStorage = IndexCacheStorage::automatic,
         ScanoutReconstruction = ScanoutReconstruction::weave);
  bool draw(const Draw &) override;
  bool upload(std::uint64_t, std::uint64_t, std::uint64_t,
              std::span<const std::byte>) override;
  bool upload_range(std::uint64_t, std::uint64_t, std::uint64_t, std::uint32_t,
                    std::uint32_t, std::span<const std::byte>) override;
  bool move(std::uint64_t, std::uint64_t, std::uint64_t) override;
  bool download(std::uint64_t, std::uint64_t, std::uint64_t, std::uint32_t,
                std::span<std::byte>) override;
  bool load_clut(const ClutLoad &) override;
  bool texture_flush() override;
  bool finish() override;
  bool flush_draws() override;
  bool present(const Scanout &) override;
  bool reset() override;
  const std::string &error() const override;
  Result<std::vector<std::uint32_t>> readback();
  // Main-thread observation: finish GPU work and materialize dirty aliases.
  // This host read does not implement guest local-to-host GS transfers.
  Result<std::vector<std::byte>> read_local_memory(std::uint32_t offset,
                                                   std::uint32_t size);
  unsigned width() const;
  unsigned height() const;
  // Main-thread, nonblocking lifetime snapshot; zero when profiling is
  // disabled. Query profiling::enabled() to distinguish disabled collection
  // from no work.
  RendererStatistics statistics() const;
};
} // namespace reemotion::gs
