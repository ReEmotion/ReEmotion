#pragma once
#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/hle_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/runtime/vu_executor.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace reemotion::runtime {
class EeThreads;
}

// Only the explicit HLE provider can access CPU state; never part of the view.
struct ReEmotionHleMachine {
  ReEmotionEeContextV1 *origin{};
  std::uint64_t context_id{}, lifecycle_generation{};
  bool terminated{};
  std::int32_t exit_code{};
  reemotion::runtime::EeThreads *threads{};
  reemotion::runtime::MemoryExports devices{};
  reemotion::runtime::EeDevices *sif_dma{};
  // Explicit scheduler event owner, not a CPU callback hidden in an MMIO view.
  // The clock/device binding and its borrowed scalars outlive all EE fibers.
  reemotion::runtime::EeDevices *events{};
  // Registered time synchronization after a completed logical SIF send.
  // This cannot invoke guest callbacks or borrow the current CPU record.
  void *time_sync_owner{};
  bool (*synchronize_time)(void *){};
  // Optional owner snapshot under the published device/IOP boundary. This
  // avoids routing the Runtime's controller query through three guest MMIOs.
  bool (*read_interrupt_sources)(void *, std::uint32_t &, std::uint32_t &){};
  std::uint64_t (*sif_input_next)(void *, std::uint64_t){};
};
namespace reemotion::runtime::detail {
// Provider-owned view prefix. Device state has no CPU pointer or callback.
struct SerialMemory {
  ReEmotionMemoryViewV1 view{};
  EeDevices devices{view};
  // Borrow virtual-time scalars only, never Machine or CPU state. The owner
  // keeps them alive until providers and retained native frames have returned.
  EeClock *clock{};
  const std::uint64_t *accepted_cost{};
  std::uint64_t *next_boundary{};
  std::uint64_t *interrupt_hint{};
  const SifPeer *sif_peer{};
  bool sif_peer_failed{};
  std::uint64_t intc_hint_generation{};
  // Enabled only after the product's complete clock registry is bound/sealed.
  // Standalone provider fixtures retain ordinary synchronization by default.
  bool local_device_io_enabled{};
  std::uint64_t local_device_until{};
  std::uint64_t next_sif_event(std::uint64_t now) const {
    return sif_peer && sif_peer->next_event && !sif_peer_failed
               ? sif_peer->next_event(sif_peer->owner, now)
               : 0;
  }
  bool poll_sif_peer() {
    if (sif_peer_failed)
      return false;
    if (sif_peer) {
      SifPeerPort port(devices);
      sif_peer_failed = sif_peer->poll(sif_peer->owner, port) != 0;
    }
    return !sif_peer_failed;
  }
  void refresh_interrupt_hint() {
    if (interrupt_hint)
      *interrupt_hint = devices.interrupt_lines();
  }
  // Time-sensitive observations and committed sends share the registered
  // clock path. No provider borrows Machine/CPU or runs a guest callback.
  bool synchronize_time() {
    if (!clock)
      return false;
    std::uint64_t boundary{};
    const auto cost = accepted_cost ? *accepted_cost : 0;
    auto synchronized = clock->synchronize(cost, &boundary);
    if (!synchronized) {
      mmio_failure = synchronized.error().message;
      return false;
    }
    // synchronize already queried every deadline after all consumers ran.
    // Reuse that immediate result only; writes still call schedule_event().
    refresh_interrupt_hint();
    if (next_boundary)
      *next_boundary = boundary;
    return true;
  }
  bool read_interrupt_sources(std::uint32_t &intc, std::uint32_t &dma) {
    // Product execution already publishes the earliest device/IOP quantum
    // boundary. Like RAM-only execution, an exception poll below that bound
    // observes accepted owner publications, without forcing another IOP turn.
    // Writes revoke/refresh the boundary; equality must synchronize normally.
    if (!local_device_io_enabled || !accepted_cost || !next_boundary ||
        *accepted_cost >= *next_boundary) {
      if (!synchronize_time())
        return false;
    }
    const auto sources = devices.interrupt_sources();
    intc = sources[0];
    dma = sources[1];
    return true;
  }
  // Like Play!'s device I/O handlers, service the EE-owned device without
  // running IOP on every register access. The normal clock accepts accumulated
  // EE cost at the next real deadline or a bounded cooperative quantum.
  bool synchronize_local_device_time() {
    if (!local_device_io_enabled || !clock || !accepted_cost || !next_boundary)
      return synchronize_time();
    const auto now = *accepted_cost;
    if (devices.ipu_owner_only() && now < local_device_until &&
        now < *next_boundary)
      return true;
    if (!synchronize_time())
      return false;
    // Same bounded1024-IOP-tick handoff used by the IOP/SIF deadline provider.
    constexpr std::uint64_t quantum = 64 * 1024;
    local_device_until =
        std::min(*next_boundary,
                 now > UINT64_MAX - quantum ? UINT64_MAX : now + quantum);
    return true;
  }
  bool settle_ipu() {
    // IPU has no autonomous tick delay in this functional profile. Service it
    // without moving the materialized device time ahead of the global clock;
    // Machine still owns every accepted EE cost unit and the trace time anchor.
    if (!devices.advance_ipu(devices.time_fp8())) {
      mmio_failure = "IPU owner service failed";
      return false;
    }
    refresh_interrupt_hint();
    if (!devices.ipu_owner_only())
      schedule_event();
    return true;
  }
  std::uint32_t read_intc(ReEmotionB128 &out) {
    if (!clock)
      return REEMOTION_HLE_HOST_FAILURE;
    std::uint64_t boundary{}, generation{};
    auto synchronized = clock->synchronize_intc(
        accepted_cost ? *accepted_cost : 0, &boundary, &generation);
    if (!synchronized) {
      mmio_failure = synchronized.error().message;
      return REEMOTION_HLE_HOST_FAILURE;
    }
    // All consumers still certify every read. Any ordinary (even zero-delta)
    // advance invalidates the hint, including work after the IOP/SIF consumer.
    if (generation == UINT64_MAX || generation != intc_hint_generation) {
      refresh_interrupt_hint();
      intc_hint_generation = generation;
    }
    if (next_boundary)
      *next_boundary = boundary;
    out = devices.intc_status();
    return 0;
  }
  std::uint32_t read_ipu_control(ReEmotionB128 &out) {
    if (!clock)
      return REEMOTION_HLE_HOST_FAILURE;
    std::uint64_t boundary{}, generation{};
    auto result = clock->synchronize_ipu_control(
        accepted_cost ? *accepted_cost : 0, &boundary, &generation);
    if (!result) {
      mmio_failure = result.error().message;
      return REEMOTION_HLE_HOST_FAILURE;
    }
    if (generation == UINT64_MAX || generation != intc_hint_generation) {
      refresh_interrupt_hint();
      intc_hint_generation = generation;
    }
    if (next_boundary)
      *next_boundary = boundary;
    return devices.read(0x10002010, 4, out);
  }
  void schedule_event() {
    refresh_interrupt_hint();
    if (!clock || !next_boundary || !accepted_cost)
      return;
    auto next = clock->next_boundary();
    // A newly armed invalid/due deadline must force a Runtime handoff rather
    // than leaving RAM-only guest loops on an obsolete frame budget.
    *next_boundary = devices.ipu_service_pending() ? *accepted_cost
                     : next                        ? *next
                                                   : *accepted_cost;
  }
  bool observe_sif_intc(std::uint64_t cost) {
    if (sif_peer_failed)
      return false;
    if (!sif_peer)
      return true;
    SifPeerPort port(devices);
    return sif_peer->observe_intc &&
           sif_peer->observe_intc(sif_peer->owner, port, cost);
  }
  Result<void, EeClockError> register_clock_tasks(EeClock &owner) {
    const std::array tasks{
        devices.clock_task(),
        EeClockTask{
            "vif1-vu1", this,
            [](void *p, std::uint64_t) {
              return static_cast<SerialMemory *>(p)->devices.advance_vif1();
            },
            [](void *p, std::uint64_t) {
              return static_cast<SerialMemory *>(p)->devices.next_vif1_event();
            },
            [](void *p, std::uint64_t) {
              return static_cast<SerialMemory *>(p)->devices.vif1_quiescent();
            }},
        EeClockTask{
            "ipu", this,
            [](void *p, std::uint64_t now) {
              return static_cast<SerialMemory *>(p)->devices.advance_ipu(now);
            },
            nullptr,
            [](void *p, std::uint64_t) {
              return static_cast<SerialMemory *>(p)->devices.ipu_quiescent();
            }},
        EeClockTask{
            "gs", this,
            [](void *p, std::uint64_t) {
              return static_cast<SerialMemory *>(p)->devices.advance_graphics();
            },
            nullptr,
            [](void *p, std::uint64_t) {
              return static_cast<SerialMemory *>(p)
                  ->devices.graphics_quiescent();
            }},
        EeClockTask{
            "iop-sif", this,
            [](void *p, std::uint64_t) {
              auto &memory = *static_cast<SerialMemory *>(p);
              if (!memory.poll_sif_peer())
                return false;
              memory.refresh_interrupt_hint();
              return true;
            },
            [](void *p, std::uint64_t cost) {
              return static_cast<SerialMemory *>(p)->next_sif_event(cost);
            },
            [](void *p, std::uint64_t cost) {
              return static_cast<SerialMemory *>(p)->observe_sif_intc(cost);
            }}};
    for (const auto &task : tasks) {
      auto registered = owner.register_task(task);
      if (!registered)
        return registered;
    }
    // Same four predicates and order as the registry. Extra consumers before
    // or after this binding automatically retain/restore generic observation.
    (void)owner.set_intc_observer(tasks, this, [](void *p, std::uint64_t cost) {
      auto &memory = *static_cast<SerialMemory *>(p);
      return memory.devices.observe_intc(cost) &&
             memory.devices.vif1_quiescent() &&
             memory.devices.graphics_quiescent() &&
             memory.devices.ipu_quiescent() && memory.observe_sif_intc(cost);
    });
    clock = &owner;
    intc_hint_generation = 0;
    return {};
  }
  std::string output;
  std::string mmio_failure;
  std::uint64_t status_reads{}, transmitted_bytes{};
  ReEmotionVuStateV7 vu_state{};
  std::span<const VuNativeBlock> vu_blocks{};
  std::uint64_t vu_pair_limit{}, vu_starts{}, vu_retired{}, vu_native_blocks{},
      vu_interpreted_blocks{};
  bool vu_busy{}, vu_failed{};
  // CCR27 belongs to the device, not EE GPRs or the micro interpreter state.
  // Deterministic startup zero is a selected profile, not hardware power-on
  // data.
  std::uint16_t vu_cmsar0{};
  SerialMemory(std::uint32_t n = 60, std::uint32_t d = 1,
               EeHsyncClock hsync = {})
      : devices(view, {}, n, d, hsync) {
    vu_state.vf[0][3] = 0x3f800000;
  }
};
static_assert(std::is_standard_layout_v<SerialMemory>);
static_assert(offsetof(SerialMemory, view) == 0);
inline constexpr std::size_t max_serial_bytes = 1U << 20;
// Requires validated package initialization; checks mapping before any effects.
Result<void, SerialError>
install_serial_image(const GuestImage &, ReEmotionMemoryViewV1 &,
                     std::vector<ReEmotionProtectedRangeV0> &);
} // namespace reemotion::runtime::detail
