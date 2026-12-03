#pragma once
#include "reemotion/gs/gs.hpp"
#include "reemotion/runtime/ee_clock.hpp"
#include "reemotion/runtime/ee_ipu.hpp"
#include "reemotion/runtime/ee_timers.hpp"
#include "reemotion/runtime/ee_vif.hpp"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/sif_registers.hpp"
#include "reemotion/runtime/vif1_port.hpp"
#include <array>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

namespace reemotion::runtime {
class EeDevices;
// Callback-scoped device capabilities. This port cannot access CPU state or
// guest pointers; incoming transfers use the same checked SIF0 DMA path.
class SifPeerPort {
  EeDevices &devices_;

public:
  explicit SifPeerPort(EeDevices &devices) : devices_(devices) {}
  std::uint32_t read_register(std::uint32_t, std::uint32_t &) const;
  std::uint32_t write_register(std::uint32_t, std::uint32_t);
  std::uint64_t ee_register_writes() const noexcept;
  std::uint32_t receive(std::span<const std::byte>);
  bool receive_ready() const;
  std::uint64_t time_fp8() const;
  std::uint64_t vblank_count() const;
  std::uint64_t vblank_end_count() const;
  Result<std::vector<std::byte>> capture_ee(std::uint32_t address,
                                            std::uint32_t bytes) const;
};
// Optional serialized lifecycle/input binding, independent of the outgoing
// Sif1Receiver. Lifecycle callbacks are required. A connect attempt is paired
// with disconnect, even on failure, after all guest/provider frames have
// returned. Port references and input spans must not escape a callback. A
// nonzero status is terminal: previously committed peer effects are never
// retried.
struct SifPeer {
  void *owner{};
  std::uint32_t (*connect)(void *, SifPeerPort &){};
  std::uint32_t (*poll)(void *, SifPeerPort &){};
  void (*disconnect)(void *){};
  // Optional future device work in absolute EE fp8 units, zero if none. This
  // is queried only by the owner and does not execute CPUs or publish effects.
  std::uint64_t (*next_event)(void *, std::uint64_t now){};
  // Optional passive accounting for read-only INTC observations. The
  // explicit time may be later than the lazily materialized device Port.
  // Active IOP credit may remain owed up to its published fixed event fence;
  // it must be paid once there, never classified as idle. False leaves time
  // unchanged; no guest work or publication is allowed.
  bool (*observe_intc)(void *, SifPeerPort &, std::uint64_t){};
};
// Single execution-owner device state. Backings and sink must outlive this
// object at a stable address. The sink accepts each owned qword fragment or
// rejects that fragment before effects; earlier stream fragments stay
// committed.
struct GifReceiver {
  void *owner{};
  bool (*accept)(void *, std::span<const std::byte>){};
};
// Host-normalized source: RAM offset, or bit31 plus a scratchpad offset. These
// are DMA addresses, not unchecked guest CPU pointers.
struct SifDmaDescriptor {
  std::uint32_t source{}, destination{}, size{}, attributes{};
};
struct SifTransfer {
  std::uint32_t destination{}, size{}, attributes{};
  // Captured source bytes, rounded up to a quadword as on the EE DMA path.
  std::span<const std::byte> bytes;
};
// Serialized, device-only peer. Accept the entire batch or reject before any
// effects; retain no spans, callback EE or reenter DMA. Only 0 (completed),
// 3 (unsupported) and 4 (host failure) are admitted. Owner outlives execution.
struct Sif1Receiver {
  void *owner{};
  std::uint32_t (*accept_dma)(void *, std::span<const SifTransfer>){};
  std::uint32_t (*accept_fifo)(void *, std::span<const std::byte>){};
};
class EeDevices {
  struct Channel {
    std::uint32_t chcr{}, madr{}, qwc{}, tadr{}, asr0{}, asr1{}, sadr{};
  };
  struct VifDmaSegment {
    std::uint32_t begin{}, end{};
    Channel before{}, after{};
    bool payload{};
  };
  struct VifDma {
    std::vector<std::byte> bytes;
    std::vector<VifDmaSegment> segments;
    Channel completed;
    std::uint32_t cursor{}, segment{};
    std::uint64_t remote_sequence{};
    std::uint32_t remote_begin{}, remote_size{};
  };
  ReEmotionMemoryViewV1 *view_;
  GifReceiver gif_;
  gs::Port graphics_{};
  std::array<std::byte, 65536> gs_readback_{};
  EeTimers timers_;
  EeIpu *ipu_{};
  const std::stop_token *ipu_stop_{};
  bool ipu_live_{}, ipu_chain_end_{}, ipu_service_pending_{};
  profiling::RuntimeCounters ipu_profile_;
  std::uint32_t stadr_{};
  struct IpuStallDrain {
    std::array<std::byte, 4096> bytes{};
    std::uint32_t size{}, cursor{}, begin{}, qwc{};
    std::uint64_t sequence{};
    bool active{}, tag{}, end{}, refs{}, blocked{};
  };
  std::array<IpuStallDrain, 3> ipu_drains_{}; // VIF1, GIF, SIF1
  bool ipu_drains_active_{};
  std::uint32_t transfer_ipu_drain(unsigned, const Channel &);
  std::uint32_t pump_ipu_drains();
  std::uint32_t transfer_ipu(unsigned, const Channel &);
  std::uint32_t transfer_spr_chain(const Channel &);
  std::uint32_t pump_ipu();
  void request_ipu_service();
  void finish_ipu_dma();
  std::uint8_t *ipu_memory(std::uint32_t, unsigned, bool) const;
  SifRegisters sif_;
  Sif1Receiver sif1_;
  std::uint32_t sif_transaction_{};
  std::array<Channel, 10> channels_{};
  std::array<bool, 10> deferred_dma_{};
  std::array<EeVif, 2> vif_{EeVif(0), EeVif(1)};
  std::array<std::optional<VifDma>, 3> vif_dma_{};
  GifPaths gif_paths_;
  std::array<std::byte, 256> gif_fifo_{};
  std::uint32_t gif_fifo_begin_{}, gif_fifo_size_{};
  Vif1Port vif1_{};
  std::uint32_t ctrl_ = 1, stat_{}, pcr_{}, enable_{}, intc_stat_{},
                intc_mask_{};
  bool dma_enabled() const noexcept {
    return (ctrl_ & 1) && !(enable_ & 0x10000);
  }
  std::uint32_t resume_dma();
  std::uint64_t cost_{}, frames_{}, vblank_ends_{};
  std::uint64_t video_epoch_cost_{}, video_epoch_frames_{}, smode1_{};
  std::uint64_t video_epoch_ends_{};
  bool video_epoch_in_blank_{};
  bool intc_observation_valid_{};
  std::uint64_t intc_observation_until_{};
  // Owner-local rational raster deadlines; invalidated on phase/rate changes.
  mutable bool video_deadlines_valid_{};
  mutable std::uint64_t video_start_deadline_{}, video_end_deadline_{};
  void update_video_deadlines() const noexcept;
  std::uint32_t refresh_num_, refresh_den_;
  std::uint64_t next_frame_event() const noexcept;
  std::uint64_t next_vblank_end_event() const noexcept;
  std::uint32_t transfer(unsigned, const Channel &);
  std::uint32_t arm_sif0(const Channel &);
  std::uint32_t transfer_sif1(const Channel &);
  std::uint32_t pump_vif(std::uint32_t);
  void publish_vif_progress(std::uint32_t);
  bool pump_gif();

public:
  explicit EeDevices(ReEmotionMemoryViewV1 &, GifReceiver = {},
                     std::uint32_t refresh_num = 60,
                     std::uint32_t refresh_den = 1, EeHsyncClock = {});
  ~EeDevices() { profiling::publish(ipu_profile_.take()); }
  bool bind_ipu(EeIpu &ipu, const std::stop_token *stop = nullptr) noexcept {
    if (ipu_)
      return false;
    ipu_ = &ipu;
    ipu_stop_ = stop;
    return true;
  }
  bool advance_ipu(std::uint64_t now);
  bool ipu_service_pending() const noexcept { return ipu_service_pending_; }
  bool ipu_owner_only() const noexcept { return !ipu_drains_active_; }
  // The product owner has already settled runnable work before taking this
  // side-effect-free register snapshot. PIO FIFO reads use the ordinary path.
  std::uint32_t read_ipu_state(std::uint64_t address, std::uint32_t width,
                               unsigned __int128 &out) const {
    return ipu_ ? ipu_->read(address, width, out) : 3;
  }
  bool ipu_quiescent() const noexcept {
    return !ipu_live_ && !ipu_drains_active_;
  }
  bool bind_vif(std::uint32_t unit, std::span<std::uint8_t> micro,
                std::span<std::uint8_t> data, VifExecutionPort execution = {}) {
    return unit < vif_.size() && vif_[unit].bind(micro, data, execution);
  }
  bool vif_inputs(std::uint32_t unit, ReEmotionVuVifInputs &out) const {
    if (unit >= vif_.size())
      return false;
    out = unit == 1 && vif1_.owner ? vif1_.observation(vif1_.owner).inputs
                                   : vif_[unit].inputs();
    return true;
  }
  bool bind_vif1(Vif1Port port) {
    if (!port.owner || !port.input || !port.progress || !port.read ||
        !port.write || !port.memory_read || !port.memory_write || !port.poll ||
        !port.reset_vu || !port.discard_input || !port.synchronize ||
        !port.observation)
      return false;
    vif1_ = port;
    return true;
  }
  std::uint32_t vu1_read(std::uint32_t a, std::uint32_t w,
                         unsigned __int128 &out) {
    return vif1_.owner ? vif1_.memory_read(vif1_.owner, a, w, out) : 3;
  }
  std::uint32_t vu1_write(std::uint32_t a, std::uint32_t w, std::uint64_t lo,
                          std::uint64_t hi) {
    return vif1_.owner ? vif1_.memory_write(vif1_.owner, a, w, lo, hi) : 3;
  }
  bool vu1_busy() const {
    return vif1_.owner && vif1_.observation(vif1_.owner).busy;
  }
  std::uint32_t reset_vu1();
  bool advance_vif1();
  bool vif1_quiescent() const noexcept;
  bool graphics_quiescent() const;
  std::uint64_t next_vif1_event() const noexcept;
  bool vif1_dma_wake() const noexcept;
  bool gif_dma_wake() const noexcept;
  GifInputPort gif_input() {
    return {this,
            [](void *p, GifOperation op, std::uint32_t value,
               std::span<const std::byte> bytes) {
              auto &s = *static_cast<EeDevices *>(p);
              if (op == GifOperation::mask3) {
                auto result = s.gif_paths_.transfer(op, value, bytes);
                if (!result.status && !s.pump_gif())
                  return GifProgress{4};
                return result;
              }
              if (op == GifOperation::path1)
                s.gif_paths_.request(1, true);
              if (op == GifOperation::path2 || op == GifOperation::direct_hl)
                s.gif_paths_.request(2, true);
              if (!s.pump_gif())
                return GifProgress{4};
              return s.gif_paths_.transfer(op, value, bytes);
            },
            [](void *p) {
              static_cast<EeDevices *>(p)->gif_paths_.cancel_request();
            }};
  }
  // Calls belong to the EE owner; VIF/GIF DMA can retain asynchronous progress.
  // Source validation rejects before effects; terminal streams retain prefixes.
  std::uint32_t read(std::uint64_t address, std::uint32_t width,
                     unsigned __int128 &out);
  std::uint32_t write(std::uint64_t address, std::uint32_t width,
                      std::uint64_t lo, std::uint64_t hi = 0);
  void bind_graphics(gs::Port port) noexcept {
    graphics_ = port;
    if (port.gif)
      gif_ = {port.owner, port.gif};
  }
  bool advance_graphics() {
    if (!pump_gif())
      return false;
    if (graphics_.advance && !graphics_.advance(graphics_.owner, frames_))
      return false;
    if (graphics_.interrupt && graphics_.interrupt(graphics_.owner))
      intc_stat_ |= 1;
    return true;
  }
  bool dma_condition() const noexcept;
  // Controller-masked INTC/DMAC lines in bits10/11; CPU masks are not sampled.
  std::uint32_t interrupt_lines() const noexcept;
  // Owner-only snapshot. Caller must synchronize guest time before observing.
  std::uint32_t intc_status() const noexcept { return intc_stat_; }
  std::array<std::uint32_t, 2> interrupt_sources() const noexcept {
    return {intc_stat_ & intc_mask_,
            ((stat_ & (stat_ >> 16)) & 0x63ff) | (stat_ & 0x8000)};
  }
  bool observe_intc(std::uint64_t cost) const noexcept {
    return intc_observation_valid_ && cost >= cost_ &&
           (!intc_observation_until_ || cost < intc_observation_until_);
  }
  bool interrupt_pending() const noexcept { return interrupt_lines() != 0; }
  // Borrowed register bank, valid while this device owner lives. A future
  // serialized IOP/provider may publish its own flags; reads never imply boot.
  SifRegisters &sif_registers() noexcept { return sif_; }
  const SifRegisters &sif_registers() const noexcept { return sif_; }
  // Serialized peer input: complete little-endian destination tags and their
  // quadword payloads. A rejected batch has no effects and remains
  // caller-owned. No input is queued, borrowed after return or treated as an
  // IOP boot event.
  std::uint32_t receive_sif0(std::span<const std::byte>);
  bool sif0_ready() const noexcept {
    return dma_enabled() && (channels_[5].chcr & 0x100) &&
           (!(pcr_ & 0x80000000) || (pcr_ & (1u << 21)));
  }
  // Bind before execution; this interface does not imply an initialized IOP.
  void bind_sif1(Sif1Receiver receiver) noexcept { sif1_ = receiver; }
  // Logical SDK batch. Transaction output changes only after acceptance; the
  // synchronous profile has no queued transaction or kernel-private tag table.
  std::uint32_t submit_sif1(std::span<const SifDmaDescriptor>,
                            std::uint32_t &transaction);
  std::int32_t sif_dma_status(std::uint32_t) const noexcept { return -1; }
  // Absolute fp8 costs, not host timestamps. Time never moves backwards.
  bool advance(std::uint64_t cost);
  std::uint64_t next_event() const noexcept;
  // Future INTC event with an unmasked, registered callback. CPU eligibility
  // is supplied by the scheduler; synchronous DMA has no future completion.
  std::uint64_t next_interrupt_event(std::uint32_t causes) const noexcept;
  std::uint64_t timer_system_time() const noexcept { return cost_ / 16; }
  EeClockTask clock_task() noexcept;
  std::uint64_t time_fp8() const noexcept { return cost_; }
  std::uint64_t vblank_count() const noexcept { return frames_; }
  std::uint64_t vblank_end_count() const noexcept { return vblank_ends_; }
  Result<std::vector<std::byte>> capture_sif_source(std::uint32_t,
                                                    std::uint32_t) const;
};
inline std::uint32_t SifPeerPort::read_register(std::uint32_t id,
                                                std::uint32_t &out) const {
  return devices_.sif_registers().read(id, out);
}
inline std::uint32_t SifPeerPort::write_register(std::uint32_t id,
                                                 std::uint32_t value) {
  return devices_.sif_registers().write_iop(id, value);
}
inline std::uint64_t SifPeerPort::ee_register_writes() const noexcept {
  return devices_.sif_registers().ee_writes();
}
inline std::uint32_t SifPeerPort::receive(std::span<const std::byte> bytes) {
  return devices_.receive_sif0(bytes);
}
inline bool SifPeerPort::receive_ready() const { return devices_.sif0_ready(); }
inline std::uint64_t SifPeerPort::time_fp8() const {
  return devices_.time_fp8();
}
inline std::uint64_t SifPeerPort::vblank_count() const {
  return devices_.vblank_count();
}
inline std::uint64_t SifPeerPort::vblank_end_count() const {
  return devices_.vblank_end_count();
}
inline Result<std::vector<std::byte>>
SifPeerPort::capture_ee(std::uint32_t address, std::uint32_t bytes) const {
  return devices_.capture_sif_source(address, bytes);
}
} // namespace reemotion::runtime
