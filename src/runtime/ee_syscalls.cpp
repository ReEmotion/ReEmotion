#include "../aot/stub/ee_access.h"
#include "reemotion/runtime/ee_clock.hpp"
#include "reemotion/runtime/ee_threads.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include "serial_devices.hpp"
#include "serial_state.hpp"
#include <array>
#include <bit>

// EE AOT-facing C ABI entrypoints live here. Keep domain execution in the
// scheduler, device providers and clock; these functions adapt and forward.
namespace {
uint32_t invoke(ReEmotionHleMachine *machine, uint64_t identity,
                uint64_t generation, uint32_t selector,
                std::span<const uint32_t, 5> args,
                ReEmotionServiceReplyV1 *reply,
                ReEmotionEeContextV1 *published = nullptr) {
  if (!reply)
    return REEMOTION_HLE_HOST_FAILURE;
  *reply = {};
  reply->struct_bytes = REEMOTION_SERVICE_REPLY_BYTES;
  reply->abi_version = REEMOTION_HLE_DIRECT_REPLY_VERSION;
  if (!machine || machine->terminated || machine->context_id != identity ||
      machine->lifecycle_generation != generation)
    return REEMOTION_HLE_HOST_FAILURE;
  if (selector == 4 && machine->threads && machine->threads->in_interrupt())
    return REEMOTION_HLE_UNSUPPORTED;
  if (selector == 4 && !machine->threads) {
    machine->exit_code = std::bit_cast<int32_t>(args[0]);
    machine->terminated = true;
    reemotion::support::log(reemotion::support::LogLevel::info, "hle",
                            "KExit accepted; exit_code={}", machine->exit_code);
    reply->progress = REEMOTION_HLE_COMPLETED;
    return REEMOTION_HLE_TERMINATED;
  }
  if (!machine->threads)
    return REEMOTION_HLE_UNSUPPORTED;
  return published ? machine->threads->syscall(*published, selector, *reply)
                   : machine->threads->service(identity, generation, selector,
                                               args, *reply);
}
} // namespace

extern "C" uint32_t reemotion_ee_interrupt_v1(ReEmotionMachineV1 *machine,
                                              ReEmotionEeContextV1 *cpu) {
  if (!machine || !cpu || !machine->hle || cpu != machine->hle->origin ||
      cpu->layout_id != REEMOTION_EE_CONTEXT_LAYOUT ||
      cpu->struct_bytes != REEMOTION_EE_CONTEXT_BYTES ||
      cpu->context_id != machine->hle->context_id ||
      cpu->lifecycle_generation != machine->hle->lifecycle_generation)
    return 4;
  // Product device publications already refresh this owner hint. Between
  // clock boundaries, no eligible line means there is no exception to deliver;
  // do not turn a quota poll into another complete device synchronization.
  // A due quota still takes the ordinary path, as do custom/untimed providers.
  if (machine->clock_service && machine->hle->read_interrupt_sources &&
      machine->ee_cost_fp8 < machine->ee_next_boundary_fp8 &&
      !reemotion_ee_interrupt_ready(machine))
    return 0;
#if REEMOTION_ENABLE_PROFILING
  const auto context = [&] {
    return (std::uint64_t(machine->cop0 ? machine->cop0->status : 0) << 32) |
           std::uint32_t(machine->ee_interrupt_pending);
  };
  const auto before = context();
  reemotion::profiling::SegmentScope segment(
      reemotion::profiling::PointKind::interrupt, before, cpu->pc);
#endif
  const auto result = machine->hle->threads
                          ? machine->hle->threads->dispatch_interrupts(*cpu)
                          : 0;
#if REEMOTION_ENABLE_PROFILING
  const auto after = context();
  if (after != before)
    reemotion::profiling::point(reemotion::profiling::PointKind::interrupt,
                                after, cpu->pc);
#endif
  return result;
}

extern "C" uint32_t reemotion_ee_syscall_v2(ReEmotionHleMachine *machine,
                                            ReEmotionEeContextV1 *context,
                                            uint32_t code20,
                                            ReEmotionServiceReplyV1 *reply) {
  if (!reply)
    return REEMOTION_HLE_HOST_FAILURE;
  *reply = {};
  reply->struct_bytes = REEMOTION_SERVICE_REPLY_BYTES;
  reply->abi_version = 0x10000;
  if (!machine || !context || context != machine->origin || code20 > 0xfffff ||
      context->layout_id != REEMOTION_EE_CONTEXT_LAYOUT ||
      context->struct_bytes != REEMOTION_EE_CONTEXT_BYTES ||
      context->context_id != machine->context_id ||
      context->lifecycle_generation != machine->lifecycle_generation ||
      machine->terminated)
    return REEMOTION_HLE_HOST_FAILURE;
  if (code20)
    return REEMOTION_HLE_UNSUPPORTED;
  std::array<uint32_t, 5> args{
      uint32_t(context->gpr[4]), uint32_t(context->gpr[5]),
      uint32_t(context->gpr[6]), uint32_t(context->gpr[7]),
      uint32_t(context->gpr[8])};
  const auto selector = uint32_t(context->gpr[3]);
  const auto action =
      invoke(machine, context->context_id, context->lifecycle_generation,
             selector, args, reply, context);
  // The generic transport publishes CPU results; direct transports return them.
  if (reply->payload) {
    context->gpr[2] =
        (context->gpr[2] & (~ReEmotionB128(0) << 64)) | reply->result_lo;
    reply->flags = REEMOTION_HLE_CONTEXT_WRITTEN;
  }
  reply->abi_version = 0x10000;
  reply->payload = 0;
  reply->result_lo = 0;
  return action;
}

extern "C" uint32_t reemotion_hle_kexit_v1(ReEmotionHleMachine *machine,
                                           uint64_t identity,
                                           uint64_t generation, uint32_t a0,
                                           ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x4, args, reply);
}

extern "C" uint32_t
reemotion_hle_create_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation, uint32_t a0,
                               ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x20, args, reply);
}

extern "C" uint32_t
reemotion_hle_delete_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation, uint32_t a0,
                               ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x21, args, reply);
}

extern "C" uint32_t
reemotion_hle_start_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                              uint64_t generation, uint32_t a0, uint32_t a1,
                              ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, a1, 0, 0, 0};
  return invoke(machine, identity, generation, 0x22, args, reply);
}

extern "C" uint32_t
reemotion_hle_exit_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation,
                             ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x23, args, reply);
}

extern "C" uint32_t reemotion_hle_change_thread_priority_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, uint32_t a1, ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, a1, 0, 0, 0};
  return invoke(machine, identity, generation, 0x29, args, reply);
}

extern "C" uint32_t reemotion_hle_rotate_thread_ready_queue_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x2b, args, reply);
}

extern "C" uint32_t
reemotion_hle_get_thread_id_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation,
                               ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x2f, args, reply);
}

extern "C" uint32_t
reemotion_hle_sleep_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                              uint64_t generation,
                              ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x32, args, reply);
}

extern "C" uint32_t
reemotion_hle_wakeup_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation, uint32_t a0,
                               ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x33, args, reply);
}

extern "C" uint32_t reemotion_hle_cancel_wakeup_thread_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x35, args, reply);
}

extern "C" uint32_t
reemotion_hle_setup_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                              uint64_t generation, uint32_t a0, uint32_t a1,
                              uint32_t a2, uint32_t a3, uint32_t a4,
                              ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, a1, a2, a3, a4};
  return invoke(machine, identity, generation, 0x3c, args, reply);
}

extern "C" uint32_t
reemotion_hle_create_sema_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x40, args, reply);
}

extern "C" uint32_t
reemotion_hle_delete_sema_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x41, args, reply);
}

extern "C" uint32_t
reemotion_hle_signal_sema_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x42, args, reply);
}

extern "C" uint32_t reemotion_hle_wait_sema_v1(ReEmotionHleMachine *machine,
                                               uint64_t identity,
                                               uint64_t generation, uint32_t a0,
                                               ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x44, args, reply);
}

extern "C" uint32_t reemotion_hle_poll_sema_v1(ReEmotionHleMachine *machine,
                                               uint64_t identity,
                                               uint64_t generation, uint32_t a0,
                                               ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x45, args, reply);
}

extern "C" uint32_t
reemotion_hle_setup_heap_v1(ReEmotionHleMachine *machine, uint64_t identity,
                            uint64_t generation, uint32_t a0, uint32_t a1,
                            ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, a1, 0, 0, 0};
  return invoke(machine, identity, generation, 0x3d, args, reply);
}

extern "C" uint32_t
reemotion_hle_end_of_heap_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation,
                             ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x3e, args, reply);
}

extern "C" uint32_t
reemotion_hle_flush_cache_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x64, args, reply);
}

extern "C" uint32_t
reemotion_hle_get_memory_size_v1(ReEmotionHleMachine *machine,
                                 uint64_t identity, uint64_t generation,
                                 ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x7f, args, reply);
}

extern "C" uint32_t reemotion_hle_set_osd_config_param_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x4a, args, reply);
}

extern "C" uint32_t reemotion_hle_get_osd_config_param_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  const std::array<uint32_t, 5> args{a0, 0, 0, 0, 0};
  return invoke(machine, identity, generation, 0x4b, args, reply);
}

extern "C" uint32_t reemotion_ee_clock_v2(ReEmotionMachineV1 *machine) {
  if (!machine || !machine->clock_service || machine->reserved ||
      (machine->ee_interrupt_pending & ~REEMOTION_EE_INTERRUPT_LINES))
    return 4;
  auto result =
      static_cast<reemotion::runtime::EeClock *>(machine->clock_service)
          ->update(*machine);
  return result ? 0 : 4;
}
extern "C" uint32_t reemotion_ee_intc_wait_v1(ReEmotionMachineV1 *machine) {
  if (!machine || !machine->clock_service)
    return REEMOTION_HLE_HOST_FAILURE;
  auto *clock =
      static_cast<reemotion::runtime::EeClock *>(machine->clock_service);
  // At most1024 IOP ticks per owner handoff (below the8192-tick budget),
  // even when a quiet peer advertises no pending event. Never defer a large
  // skipped EE interval into a later capped IOP update.
  return clock->idle(*machine, 64 * 1024) ? 0 : REEMOTION_HLE_HOST_FAILURE;
}

extern "C" uint32_t reemotion_ee_poll_wait_v1(ReEmotionMachineV1 *machine,
                                              uint64_t max_cost,
                                              uint64_t *accepted) {
  if (!accepted)
    return REEMOTION_HLE_HOST_FAILURE;
  *accepted = 0;
  if (!machine || !machine->clock_service || !max_cost)
    return REEMOTION_HLE_HOST_FAILURE;
  const auto before = machine->ee_cost_fp8;
  auto result =
      static_cast<reemotion::runtime::EeClock *>(machine->clock_service)
          ->idle(*machine, std::min(max_cost, UINT64_C(64) * 1024));
  *accepted = machine->ee_cost_fp8 - before;
  return result ? 0 : REEMOTION_HLE_HOST_FAILURE;
}

extern "C" uint32_t reemotion_mmio_read_v1(ReEmotionMemoryViewV1 *view,
                                           uint64_t address, uint32_t width,
                                           ReEmotionB128 *out) {
  return reemotion::runtime::detail::mmio_read(view, address, width, out);
}

extern "C" uint32_t reemotion_mmio_write_v1(ReEmotionMemoryViewV1 *view,
                                            uint64_t address, uint32_t width,
                                            uint64_t lo, uint64_t hi) {
  return reemotion::runtime::detail::mmio_write(view, address, width, lo, hi);
}

extern "C" uint32_t reemotion_vu0_macro_v1(ReEmotionMemoryViewV1 *view,
                                           uint32_t opcode,
                                           uint32_t destination,
                                           uint32_t source, uint32_t target,
                                           uint32_t mask) {
  return reemotion::runtime::detail::vu0_macro(view, opcode, destination,
                                               source, target, mask);
}

extern "C" uint32_t reemotion_vu0_control_read_v1(ReEmotionMemoryViewV1 *view,
                                                  uint32_t reg,
                                                  uint32_t interlock,
                                                  uint32_t *out) {
  return reemotion::runtime::detail::vu0_control_read(view, reg, interlock,
                                                      out);
}

extern "C" uint32_t reemotion_vu0_control_write_v1(ReEmotionMemoryViewV1 *view,
                                                   uint32_t reg,
                                                   uint32_t interlock,
                                                   uint32_t value) {
  return reemotion::runtime::detail::vu0_control_write(view, reg, interlock,
                                                       value);
}

extern "C" uint32_t reemotion_vu0_vector_read_v1(ReEmotionMemoryViewV1 *view,
                                                 uint32_t reg,
                                                 uint32_t interlock,
                                                 unsigned __int128 *out) {
  return reemotion::runtime::detail::vu0_vector_read(view, reg, interlock, out);
}

extern "C" uint32_t reemotion_vu0_vector_write_v1(ReEmotionMemoryViewV1 *view,
                                                  uint32_t reg,
                                                  uint32_t interlock,
                                                  uint64_t lo, uint64_t hi) {
  return reemotion::runtime::detail::vu0_vector_write(view, reg, interlock, lo,
                                                      hi);
}

extern "C" uint32_t reemotion_vu0_start_v1(ReEmotionMemoryViewV1 *view,
                                           uint32_t pc,
                                           ReEmotionVuReplyV1 *reply) {
  return reemotion::runtime::detail::vu0_start(view, pc, reply);
}
