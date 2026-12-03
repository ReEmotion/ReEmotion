#pragma once
#include "reemotion/ps2/irx.hpp"
#include "reemotion/runtime/audio.hpp"
#include "reemotion/runtime/cdvd.hpp"
#include "reemotion/runtime/iop_abi.h"
#include "reemotion/runtime/pad_input.hpp"
#include "reemotion/runtime/rpc_registry.hpp"
#include <memory>

namespace reemotion::runtime {
class HostFileSystem;
struct IopStats {
  std::uint64_t retired{}, native_retired{}, interpreted_retired{}, rpc_calls{};
};
struct IopModuleInfo {
  std::uint32_t id{}, base{}, entry{}, gp{}, bytes{};
  bool started{};
  std::int32_t result{};
  bool entry_completed{};
};
struct IopNativeModule {
  std::span<const std::byte> source;
  ReEmotionIopNativeV1 entry{};
};
struct IopSifDma {
  std::uint32_t id{};
  std::vector<RpcWrite> writes;
};
struct IopMmio {
  void *owner{};
  std::uint32_t (*read)(void *, std::uint32_t, std::uint32_t,
                        std::uint32_t *){};
  std::uint32_t (*write)(void *, std::uint32_t, std::uint32_t, std::uint32_t){};
};
// One execution-owner instance, independent of LLVM or an EE CPU. Installation
// is separate from start. Guest state and module identity survive budget exits.
class IopRuntime {
public:
  // Optional files is borrowed on this same owner and must outlive Runtime.
  // Without it, only the supplied ISO has a filesystem binding; no host root
  // or storage directory is inferred or created.
  static Result<std::unique_ptr<IopRuntime>>
  create(RpcRegistry &, std::span<const IopNativeModule> native = {},
         bool force_interpreter = false, IopMmio mmio = {},
         std::shared_ptr<CdvdDrive> drive = {}, HostFileSystem *files = nullptr,
         std::shared_ptr<AudioBuffer> audio = {});
  ~IopRuntime();
  Result<std::uint32_t> load(std::span<const std::byte>);
  Result<void> start(std::uint32_t, std::span<const std::byte> arguments = {});
  Result<void> stop(std::uint32_t);
  Result<void> unload(std::uint32_t);
  // Budget is IOP cycles, not retired instructions. Short budgets retain the
  // bounded remainder of a multiply/divide charge across owner calls.
  Result<void> advance(std::uint64_t cycle_budget);
  std::uint64_t time_ticks() const noexcept;
  Result<void> advance_time(std::uint64_t absolute_tick, std::uint64_t budget);
  // Owner-only: account a proven idle prefix, preserving the budget cap.
  // False leaves time unchanged and requires ordinary advancement.
  bool try_advance_idle(std::uint64_t absolute_tick, std::uint64_t budget);
  // Unlike the prefix operation, refuse a budget-limited partial advance.
  // Used only when certifying an entire read-only EE observation interval.
  bool try_advance_idle_exact(std::uint64_t absolute_tick,
                              std::uint64_t budget);
  std::uint64_t next_deadline() const;
  // EE synchronization observes device/kernel events, not completion of an
  // internal CPU charge. The existing bounded peer quantum still runs active
  // IOP work; next_deadline() retains CPU boundaries for local advancement.
  std::uint64_t next_event_deadline() const;
  bool set_hsync(std::uint32_t numerator, std::uint32_t denominator);
  // Owner-only input installation, before advancing IOP serial transactions.
  // Optional actual EE field count retains coalesced taps across PADMAN polls.
  bool set_pad_input(std::uint32_t port, PadInput input,
                     std::uint64_t frame = UINT64_MAX);
  Result<void> attach_memory_cards(const std::filesystem::path &);
  // Explicit owner event, not architectural exception-vector execution.
  Result<void> notify_vblank(std::uint32_t phase, std::uint64_t at_tick = 0);
  Result<std::span<std::byte>> memory(std::uint32_t, std::size_t);
  Result<IopModuleInfo> module(std::uint32_t) const;
  Result<std::uint32_t> allocate(std::uint32_t, std::uint32_t fixed = 0);
  bool release(std::uint32_t);
  std::vector<std::pair<std::uint64_t, RpcReply>> take_replies();
  std::vector<IopSifDma> take_sif_dma();
  Result<void> complete_sif_dma(std::uint32_t id);
  const IopStats &stats() const;
  bool has_work() const;
  // Terminal owner operation after guest frames finish; retains counters.
  void finish_audio();
  void reset();
  struct Impl;

private:
  explicit IopRuntime(std::unique_ptr<Impl>);
  std::uint64_t query_deadline(bool include_cpu_completion) const;
  std::unique_ptr<Impl> impl_;
};
} // namespace reemotion::runtime
