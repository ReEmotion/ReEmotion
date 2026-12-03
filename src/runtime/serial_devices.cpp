#include "serial_devices.hpp"
#include "reemotion/runtime/vu_macro.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include "serial_state.hpp"
#include <cstring>

namespace reemotion::runtime::detail {

uint32_t mmio_read(ReEmotionMemoryViewV1 *view, uint64_t address,
                   uint32_t width, ReEmotionB128 *out) {
  // Bound only to views owned by SerialMemory, not arbitrary memory views.
  if (!view || !out || view->reserved)
    return REEMOTION_HLE_HOST_FAILURE;
#if REEMOTION_ENABLE_PROFILING
  profiling::SegmentScope segment(profiling::PointKind::runtime_mmio_read,
                                  address, width);
#endif
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (address == 0x1000f000 && width == 4)
    return device->read_intc(*out);
  if (address == 0x10002010 && width == 4 && !device->local_device_io_enabled)
    return device->read_ipu_control(*out);
  if (device->local_device_io_enabled &&
      ((address >= 0x10002000 && address < 0x10002040) ||
       address == 0x10007000 ||
       (address >= 0x1000b000 && address < 0x1000b090) ||
       (address >= 0x1000b400 && address < 0x1000b490) ||
       (address >= 0x1000d400 && address < 0x1000d490) ||
       (address == 0x10000000 && width == 4))) {
    if (!device->synchronize_local_device_time())
      return REEMOTION_HLE_HOST_FAILURE;
    if (device->devices.ipu_service_pending() && !device->settle_ipu())
      return REEMOTION_HLE_HOST_FAILURE;
    // Timer values still correspond to the exact accepted EE time. Other
    // consumers catch up once at the published boundary, never backwards.
    if (address == 0x10000000 &&
        !device->devices.advance(*device->accepted_cost))
      return REEMOTION_HLE_HOST_FAILURE;
    const bool snapshot = address >= 0x10002000 && address < 0x10002040 &&
                          device->devices.ipu_owner_only() &&
                          !device->devices.ipu_service_pending();
    const auto status =
        snapshot ? device->devices.read_ipu_state(address, width, *out)
                 : device->devices.read(address, width, *out);
    if (status) {
      device->mmio_failure =
          fmt::format("MMIO read failed: address={:#x} width={} status={}",
                      address, width, status);
      return status;
    }
    // EeDevices::read already services the IPU, including PIO output IRQs.
    if (device->devices.ipu_owner_only())
      device->refresh_interrupt_hint();
    else
      device->schedule_event();
    return 0;
  }
  if (!device->synchronize_time())
    return REEMOTION_HLE_HOST_FAILURE;
  if (address >= 0x11008000 && address < 0x11010000)
    return device->devices.vu1_read(static_cast<std::uint32_t>(address), width,
                                    *out);
  if (address != 0x1000f130 || width != 4) {
    const auto status = device->devices.read(address, width, *out);
    // PIO output reads can finish an IPU command. Publish its new line before
    // returning to RAM-only EE execution, without changing accepted time.
    if (!status && address == 0x10007000)
      device->schedule_event();
    if (status)
      device->mmio_failure =
          fmt::format("MMIO read failed: address={:#x} width={} status={}",
                      address, width, status);
    return status;
  }
  // Selected synchronous debug profile: no RX/IRQ state, TX never full.
  *out = 0;
  ++device->status_reads;
  return 0;
}
uint32_t mmio_write(ReEmotionMemoryViewV1 *view, uint64_t address,
                    uint32_t width, uint64_t lo, uint64_t hi) {
  (void)hi;
  if (!view || view->reserved)
    return REEMOTION_HLE_HOST_FAILURE;
#if REEMOTION_ENABLE_PROFILING
  profiling::SegmentScope segment(profiling::PointKind::runtime_mmio_write,
                                  address, width);
#endif
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (device->local_device_io_enabled &&
      ((address >= 0x10002000 && address < 0x10002040) ||
       address == 0x10007010 ||
       (address >= 0x1000b000 && address < 0x1000b090) ||
       (address >= 0x1000b400 && address < 0x1000b490) ||
       (address >= 0x1000d400 && address < 0x1000d490))) {
    if (!device->synchronize_local_device_time())
      return REEMOTION_HLE_HOST_FAILURE;
    const auto status = device->devices.write(address, width, lo, hi);
    if (status) {
      device->mmio_failure = fmt::format("MMIO write failed: address={:#x} "
                                         "width={} status={} lo={:#x} hi={:#x}",
                                         address, width, status, lo, hi);
      return status;
    }
    return device->settle_ipu() ? 0 : REEMOTION_HLE_HOST_FAILURE;
  }
  if (!device->synchronize_time())
    return REEMOTION_HLE_HOST_FAILURE;
  if (address >= 0x11008000 && address < 0x11010000)
    return device->devices.vu1_write(static_cast<std::uint32_t>(address), width,
                                     lo, hi);
  if (address != 0x1000f180 || width != 1) {
    const auto status = device->devices.write(address, width, lo, hi);
    if (!status)
      device->schedule_event();
    else
      device->mmio_failure = fmt::format("MMIO write failed: address={:#x} "
                                         "width={} status={} lo={:#x} hi={:#x}",
                                         address, width, status, lo, hi);
    return status;
  }
  // Check the output bound before accepting the byte. No partial error effects.
  if (device->output.size() >= reemotion::runtime::detail::max_serial_bytes)
    return REEMOTION_HLE_HOST_FAILURE;
  device->output.push_back(static_cast<char>(lo & 255));
  ++device->transmitted_bytes;
  return 0;
}
uint32_t vu0_macro(ReEmotionMemoryViewV1 *view, uint32_t opcode,
                   uint32_t destination, uint32_t source, uint32_t target,
                   uint32_t mask) {
  if (!view || view->reserved)
    return 4;
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (device->vu_busy || device->vu_failed)
    return 4;
  if (!view->vu0_data)
    return 4;
  auto result = reemotion::runtime::execute_vu0_macro(
      std::as_writable_bytes(std::span(view->vu0_data, 4096)), device->vu_state,
      opcode, destination, source, target, mask);
  if (!result)
    return result.error().kind ==
                   reemotion::runtime::VuMacroErrorKind::unsupported
               ? 3
               : 4;
  return 0;
}

uint32_t vu0_control_read(ReEmotionMemoryViewV1 *view, uint32_t reg,
                          uint32_t interlock, uint32_t *out) {
  if (!view || !out || view->reserved)
    return 4;
  if (reg >= 32 || interlock > 1)
    return 3;
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (device->vu_failed)
    return 4;
  // Busy is observable, but this synchronous owner cannot expose live scalar
  // state without implementing the macro/micro interlock and pipeline contract.
  if (reg == 29) {
    if (!device->devices.advance_vif1())
      return 4;
    *out = (device->vu_busy ? 1u : 0u) |
           (device->devices.vu1_busy() ? 0x100u : 0u);
    return 0;
  }
  if (device->vu_busy)
    return 4;
  const auto &s = device->vu_state;
  uint32_t value;
  if (reg < 16)
    value = reg ? s.vi[reg] : 0;
  else
    switch (reg) {
    case 16:
      value = s.status & 0xfff;
      break;
    case 17:
      value = s.mac & 0xffff;
      break;
    case 18:
      value = s.clip & 0xffffff;
      break;
    case 20:
      value = s.scalar_r & 0x7fffff;
      break;
    case 21:
      value = s.scalar_i;
      break;
    case 22:
      value = s.scalar_q;
      break;
    case 26:
      value = (s.micro_pc / 8) & 0xffff;
      break;
    case 27:
      value = device->vu_cmsar0;
      break;
    case 28:
      value = 0;
      break; // Reset is a command; no enabled D/T controls yet.
    default:
      return 3; // Reserved CCRs and VU1 are not invented zero registers.
    }
  *out = value;
  return 0;
}
uint32_t vu0_control_write(ReEmotionMemoryViewV1 *view, uint32_t reg,
                           uint32_t interlock, uint32_t value) {
  if (!view || view->reserved)
    return 4;
  if (reg >= 32 || interlock > 1 || (reg == 28 && (value & ~0x202u)))
    return 3;
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (device->vu_busy || device->vu_failed)
    return 4;
  if (reg == 28 && (value & 0x200)) {
    if (const auto status = device->devices.reset_vu1())
      return status;
  }
  auto &s = device->vu_state;
  if (reg < 16) {
    if (reg) {
      s.vi[reg] = static_cast<uint16_t>(value);
      s.vi_ready[reg] = s.vi_branch_ready[reg] = 0;
      // The next micro start cannot consume a conditional old-value image from
      // before this external write. Replace that register in every history row.
      for (auto &row : s.vi_history)
        row[reg] = s.vi[reg];
    }
    return 0;
  }
  switch (reg) {
  case 16:
    s.status = (s.status & 0x3f) | (value & 0xfc0);
    return 0;
  case 17:
  case 26:
  case 29:
    return 0; // Architectural read-only writes are discarded, not faults.
  case 18:
    s.clip = s.clip_working = value & 0xffffff;
    return 0;
  case 20:
    s.scalar_r = value & 0x7fffff;
    return 0;
  case 21:
    s.scalar_i = value;
    return 0;
  case 22:
    // A stopped synchronous VU has drained FDIV. Raw EE Q replacement has no
    // arithmetic normalization or D/I effect and must not retain a stale
    // result.
    s.scalar_q = value;
    s.q_pending = s.q_ready = s.q_flags = 0;
    return 0;
  case 27:
    device->vu_cmsar0 = static_cast<uint16_t>(value);
    return 0;
  case 28:
    break;
  default:
    return 3;
  }
  if (value & 2) {
    // FBRST clears execution bookkeeping, preserving uploaded programs and
    // working values. Only architectural constant registers are normalized.
    reemotion::support::log(reemotion::support::LogLevel::debug, "vu0",
                            "Resetting execution controls; interlock={}",
                            interlock);
    s.micro_pc = s.end_pending = s.branch_pending = s.branch_target =
        s.branch_pc = 0;
    s.mac = s.status = 0;
    std::memset(s.vf_ready, 0, sizeof(s.vf_ready));
    std::memset(s.acc_ready, 0, sizeof(s.acc_ready));
    std::memset(s.vi_ready, 0, sizeof(s.vi_ready));
    std::memset(s.vi_branch_ready, 0, sizeof(s.vi_branch_ready));
    std::memset(s.reserved, 0, sizeof(s.reserved));
    std::memset(s.vi_history, 0, sizeof(s.vi_history));
    s.vi_history_count = s.vi_history_cursor = 0;
    std::memset(s.history_reserved, 0, sizeof(s.history_reserved));
    std::memset(s.scalar_reserved, 0, sizeof(s.scalar_reserved));
    std::memset(s.random_reserved, 0, sizeof(s.random_reserved));
    s.q_pending = s.q_ready = s.q_flags = 0;
    s.clip = s.clip_working = s.flag_count = s.flag_reserved = 0;
    std::memset(s.flag_pending, 0, sizeof(s.flag_pending));
    std::memset(s.vf[0], 0, sizeof(s.vf[0]));
    s.vf[0][3] = 0x3f800000;
    s.vi[0] = 0;
  }
  return 0;
}
uint32_t vu0_vector_read(ReEmotionMemoryViewV1 *view, uint32_t reg,
                         uint32_t interlock, unsigned __int128 *out) {
  if (!view || view->reserved || !out || reg >= 32 || interlock > 1)
    return 3;
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (device->vu_busy || device->vu_failed)
    return 4;
  // Constant-register reads synthesize architectural bits even when a caller
  // has not yet normalized its state storage. No pipeline/device effect here.
  unsigned __int128 bits = 0;
  for (unsigned c = 0; c < 4; ++c) {
    const auto lane = reg      ? device->vu_state.vf[reg][c]
                      : c == 3 ? 0x3f800000u
                               : 0;
    bits |= static_cast<unsigned __int128>(lane) << (32 * c);
  }
  *out = bits;
  return 0;
}
uint32_t vu0_vector_write(ReEmotionMemoryViewV1 *view, uint32_t reg,
                          uint32_t interlock, uint64_t lo, uint64_t hi) {
  if (!view || view->reserved || reg >= 32 || interlock > 1)
    return 3;
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (device->vu_busy || device->vu_failed)
    return 4;
  if (reg) {
    const unsigned __int128 bits =
        (static_cast<unsigned __int128>(hi) << 64) | lo;
    // EE and VU execution are serialized. A completed external write is ready
    // for the next VCALLMS; this does not model macro/micro overlap or M
    // stalls.
    for (unsigned c = 0; c < 4; ++c) {
      device->vu_state.vf[reg][c] = static_cast<uint32_t>(bits >> (32 * c));
      device->vu_state.vf_ready[reg][c] = 0;
    }
  }
  return 0;
}
uint32_t vu0_start(ReEmotionMemoryViewV1 *view, uint32_t pc,
                   ReEmotionVuReplyV1 *reply) {
  if (!view || !reply || view->reserved)
    return 4;
  *reply = {};
  reply->stop_pc = pc;
  if (pc > 4088 || (pc & 7))
    return 3;
  if (!view->vu0_micro || !view->vu0_data)
    return 4;
  auto *device =
      reinterpret_cast<reemotion::runtime::detail::SerialMemory *>(view);
  if (device->vu_busy || device->vu_failed)
    return 4;
  const auto before = device->vu_state;
  // Snapshot before replacing entry controls so an unstarted Unsupported call
  // can restore state without undoing any committed instruction effects.
  // Rollback is legal only for Unsupported before the first committed pair.
  // Once execution starts, effects are retained and an incomplete run is
  // terminal.
  reemotion::support::log(reemotion::support::LogLevel::debug, "vu0",
                          "Starting microprogram; micro_pc={:#x}", pc);
  auto &state = device->vu_state;
  state.micro_pc = pc;
  state.end_pending = state.branch_pending = state.branch_target =
      state.branch_pc = 0;
  device->vu_busy = true;
  ReEmotionVuVifInputs vif_inputs{};
  device->devices.vif_inputs(0, vif_inputs);
  // The selected profile is synchronous: EE remains inside VCALLMS until VU
  // completes, so upload/start/readback share storage without a second CPU
  // thread.
  auto result = reemotion::runtime::execute_vu0(
      {reinterpret_cast<const std::byte *>(view->vu0_micro), 4096},
      {reinterpret_cast<std::byte *>(view->vu0_data), 4096}, state,
      device->vu_blocks,
      {device->vu_pair_limit, {}, ps2::VuUnit::vu0, &vif_inputs});
  device->vu_busy = false;
  if (!result) {
    device->vu_failed = true;
    return 4;
  }
  reply->retired = result->execution.retired;
  reply->stop_pc = result->execution.micro_pc;
  if (!reply->retired &&
      result->execution.reason ==
          reemotion::interpreter::vu::ExitReason::unsupported) {
    state = before;
    return 3;
  }
  device->vu_retired += reply->retired;
  // Preserve committed counters even when a later pair fails. The EE caller
  // must terminate rather than retry the upload/start sequence.
  device->vu_native_blocks += result->native_blocks;
  device->vu_interpreted_blocks += result->interpreted_blocks;
  reemotion::support::log(reemotion::support::LogLevel::debug, "vu0",
                          "Microprogram stopped; reason={} stop_pc={:#x} "
                          "retired={} native_blocks={} interpreted_blocks={}",
                          static_cast<unsigned>(result->execution.reason),
                          reply->stop_pc, reply->retired, result->native_blocks,
                          result->interpreted_blocks);
  if (result->execution.reason ==
      reemotion::interpreter::vu::ExitReason::completed) {
    ++device->vu_starts;
    return 0;
  }
  // Committed VU effects are terminal for this instance. Never resume/replay
  // EE.
  device->vu_failed = true;
  return 4;
}

} // namespace reemotion::runtime::detail
