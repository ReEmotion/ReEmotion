#include "ee_kernel_helpers.hpp"
#include "../aot/stub/kernel_dispatch.h"
#include "../aot/stub/static_mapping.h"
#include "ee_kernel_cycles.hpp"
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include "reemotion/runtime/ee_quota.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <cstring>

namespace reemotion::runtime::detail {
namespace {
constexpr std::uint32_t return_gate = 0xfffffff0;
constexpr std::uint32_t max_upload = 64U << 10;
constexpr std::size_t max_uploads = 32;
std::uint32_t hook_number(std::uint32_t selector) {
  // SDK interrupt alarm wrappers use distinct negative entries; they are not
  // aliases of the ordinary SetAlarm/ReleaseAlarm slots.
  return selector == std::uint32_t(-0xfd) || selector == std::uint32_t(-0xff)
             ? 0u - selector
             : selector;
}
std::uint32_t result(ReEmotionServiceReplyV1 &reply, std::uint32_t value) {
  reply.progress = REEMOTION_HLE_COMPLETED;
  reply.payload = 1;
  reply.result_lo = std::uint64_t(std::int64_t(std::int32_t(value)));
  return 0;
}
} // namespace
EeKernelHelpers::EeKernelHelpers(ReEmotionMemoryViewV1 &view,
                                 const GuestImage &image, MemoryExports devices,
                                 ReEmotionMachineV1 *timing_owner,
                                 std::uint64_t *kernel_cost)
    : view_(view), image_(image), devices_(devices),
      timing_owner_(timing_owner), kernel_cost_(kernel_cost) {
  // The table occupies reserved low kernel RAM, never an ELF image region.
  // HLE accesses its physical backing, independently of a guest TLB stage.
  // Guest scans/patches still use the ordinary checked memory translations.
  const auto overlap = std::any_of(
      image.regions.begin(), image.regions.end(), [](const auto &r) {
        return r.physical_address < syscall_table + syscall_count * 4 &&
               syscall_table <
                   std::uint64_t(r.physical_address) + r.memory_size;
      });
  if (!overlap) {
    auto *table = kernel_table(0, syscall_count * 4, true);
    if (table) {
      std::fill_n(table, syscall_count * 4, 0);
      table_ready_ = true;
    }
  }
  for (const auto &d : image.dependencies) {
    std::uint32_t offset;
    if (memory(d.guest_start, d.byte_count, 1, &offset))
      original_code_.push_back(
          {d.guest_start, offset, d.byte_count, 0, 0, 5, 4});
  }
  std::sort(original_code_.begin(), original_code_.end(),
            [](const auto &a, const auto &b) {
              return a.guest_start < b.guest_start;
            });
  std::vector<GuestRegion> coalesced;
  for (const auto &r : original_code_) {
    if (!coalesced.empty()) {
      auto &last = coalesced.back();
      const auto end = std::uint64_t(last.guest_start) + last.memory_size;
      const auto next_end = std::uint64_t(r.guest_start) + r.memory_size;
      if (r.guest_start <= end &&
          r.physical_address ==
              last.physical_address + (r.guest_start - last.guest_start) &&
          next_end - last.guest_start <= UINT32_MAX &&
          memory(last.guest_start, std::max(end, next_end) - last.guest_start,
                 1)) {
        last.memory_size = std::max(end, next_end) - last.guest_start;
        continue;
      }
    }
    coalesced.push_back(r);
  }
  original_code_ = std::move(coalesced);
}
interpreter::Environment EeKernelHelpers::kernel_environment() {
  interpreter::Environment environment;
  environment.memory = &view_;
  environment.mmio = devices_;
  if (timing_owner_ && timing_owner_->clock_service) {
    environment.kernel_cost_owner = this;
    environment.consume_kernel_cost = [](void *p, std::uint64_t fp8) {
      auto &self = *static_cast<EeKernelHelpers *>(p);
      const auto before = self.timing_owner_->ee_cost_fp8;
      const auto status =
          consume_ee_cost(*self.timing_owner_, fp8, reemotion_ee_clock_v2);
      const auto accepted = self.timing_owner_->ee_cost_fp8 - before;
      if (self.kernel_cost_)
        *self.kernel_cost_ += accepted;
#if REEMOTION_ENABLE_PROFILING
      if (accepted)
        profiling::point(profiling::PointKind::hle, accepted, 0x80000000);
#endif
      return status == 0;
    };
  }
  return environment;
}
std::uint8_t *EeKernelHelpers::memory(std::uint32_t address,
                                      std::uint32_t bytes, unsigned access,
                                      std::uint32_t *offset) const {
  std::uint32_t off;
  if (!bytes ||
      reemotion_view_address(&view_, address, bytes, access, &off) !=
          REEMOTION_STUB_RAM ||
      !view_.ram)
    return nullptr;
  if (access & 2) {
    if (view_.protected_count && !view_.protected_ranges)
      return nullptr;
    for (unsigned i = 0; i < view_.protected_count; ++i) {
      const auto &p = view_.protected_ranges[i];
      if (p.bank == REEMOTION_STUB_RAM && off < p.end && p.begin < off + bytes)
        return nullptr;
    }
  }
  if (offset)
    *offset = off;
  return view_.ram + off;
}
bool EeKernelHelpers::executable(std::uint32_t address) const {
  if (address & 3)
    return false;
  std::uint32_t offset;
  if (!memory(address, 4, 1, &offset))
    return false;
  auto contains = [&](std::uint32_t start, std::uint32_t bytes) {
    std::uint32_t begin;
    return memory(start, bytes, 1, &begin) && offset >= begin &&
           offset - begin <= bytes && bytes - (offset - begin) >= 4;
  };
  for (const auto &r : original_code_)
    if (contains(r.guest_start, r.memory_size))
      return true;
  for (const auto &u : uploads_)
    if (contains(u.guest_start, u.memory_size))
      return true;
  return false;
}
bool EeKernelHelpers::original(std::uint32_t address) const {
  std::uint32_t offset;
  if (!memory(address, 4, 1, &offset))
    return false;
  for (const auto &r : original_code_)
    if (offset >= r.physical_address &&
        offset - r.physical_address <= r.memory_size &&
        r.memory_size - (offset - r.physical_address) >= 4)
      return true;
  return false;
}
bool EeKernelHelpers::timer3_ready() const {
  return timer3_handler_ && executable(timer3_handler_) && handler(8) &&
         executable(handler(8));
}
std::uint32_t EeKernelHelpers::dispatch_timer3(ReEmotionEeContextV1 &cpu,
                                               std::uint32_t status,
                                               UserExecute execute,
                                               void *opaque) {
  if (!timer3_ready())
    return REEMOTION_HLE_UNSUPPORTED;
  GuestImage code;
  code.semantic_profile_id = image_.semantic_profile_id;
  code.mapping = image_.mapping;
  code.regions = original_code_;
  code.regions.insert(code.regions.end(), uploads_.begin(), uploads_.end());
  ReEmotionCop0StateV1 bank{};
  bank.layout_id = REEMOTION_COP0_LAYOUT;
  bank.status = status & ~0x1001bu;
  ReEmotionMachineV1 control_machine{};
  control_machine.memory = &view_;
  control_machine.cop0 = &bank;
  ReEmotionKernelDispatch control{};
  const auto initial_sp = cpu.gpr[29];
  cpu.pc = timer3_handler_;
  cpu.gpr[31] = std::uint64_t(std::int64_t(std::int32_t(return_gate)));
  auto environment = kernel_environment();
  interpreter::RunOptions options;
  options.instruction_limit = 1;
  options.return_pc = return_gate;
  auto fail = [&](const std::string &message) {
    error_ =
        "Kernel Timer3 dispatch failed; helper_pc=" + std::to_string(cpu.pc) +
        "; " + message;
    return REEMOTION_HLE_HOST_FAILURE;
  };
  // No per-step private Machine is exposed to memory or HLE providers. The
  // shared raw executor owns arithmetic and delayed control; this harness only
  // admits the scoped privileged transitions used by the uploaded dispatcher.
  for (unsigned steps = 0; steps < (1U << 20); ++steps) {
    if (cpu.pc == return_gate && !cpu.control_flags) {
      if (control.phase || cpu.gpr[29] != initial_sp)
        return fail("Unbalanced kernel dispatcher return");
      return 0;
    }
    if (control.phase == 1 && original(cpu.pc) && !cpu.control_flags) {
      const auto target = std::uint64_t(cpu.gpr[31]);
      if (target > UINT32_MAX || (target & 3) ||
          !executable(std::uint32_t(target)) || original(std::uint32_t(target)))
        return fail("Callback has no admitted uploaded return trampoline");
      const auto result = execute(opaque, cpu, bank.status, target);
      if (result || cpu.pc != target || cpu.control_flags ||
          cpu.pending_operation)
        return fail("Application callback did not return to its trampoline");
      control.phase = 2;
      continue;
    }
    if (!executable(cpu.pc))
      return fail("Instruction is outside admitted kernel code");
    const auto *bytes = memory(cpu.pc, 4, 1);
    if (!bytes)
      return fail("Kernel instruction backing is unavailable");
    auto instruction =
        ps2::decode_ee_bytes(std::as_bytes(std::span(bytes, 4)), cpu.pc);
    if (!instruction)
      return fail(instruction.error().message);
    using O = ps2::EeOpcode;
    const auto &i = *instruction;
    if ((control.phase && original(cpu.pc)) ||
        !reemotion_kernel_trampoline_opcode(control.phase,
                                            std::uint32_t(i.opcode)) ||
        reemotion_ee_address_status(&control_machine, cpu.pc, 4))
      return fail("Instruction is outside the scoped user trampoline profile");
    if (i.opcode == O::MFC0 || i.opcode == O::MTC0 || i.opcode == O::ERET ||
        i.opcode == O::EI || i.opcode == O::DI) {
      if (i.opcode == O::ERET &&
          (!executable(control.epc) || original(control.epc)))
        return fail("EPC does not name an admitted uploaded trampoline");
      if (reemotion_kernel_control(&control_machine, &cpu, &control,
                                   std::uint32_t(i.opcode), i.operands[0].index,
                                   i.operands[1].index))
        return fail("Unsupported privileged kernel transition");
      if (environment.consume_kernel_cost &&
          !environment.consume_kernel_cost(environment.kernel_cost_owner,
                                           ps2::ee_cost_fp8(i.opcode, 4)))
        return fail("Kernel EE tick budget failed after control transition");
    } else if (i.opcode == O::SYSCALL) {
      if (!timer3_ready() ||
          reemotion_kernel_resume(&control_machine, &cpu, &control,
                                  i.operands[0].value, handler(8)))
        return fail("Unsupported kernel resume syscall");
      if (environment.consume_kernel_cost &&
          !environment.consume_kernel_cost(environment.kernel_cost_owner,
                                           ps2::ee_cost_fp8(i.opcode, 4) +
                                               ee_kernel_cycles::admission))
        return fail("Kernel EE tick budget failed after resume");
    } else {
      const auto cost = cpu.published_cost;
      auto outcome =
          interpreter::execute_memory(code, cpu, environment, options);
      // Kernel plumbing charges the separate cost sink, not application
      // retirement. User callbacks retain their own ordinary Machine binding.
      cpu.published_cost = cost;
      if (!outcome ||
          (outcome->reason != interpreter::ExitReason::instruction_limit &&
           !(outcome->reason == interpreter::ExitReason::dispatch &&
             cpu.pc == return_gate)))
        return fail(outcome ? outcome->message : outcome.error().message);
    }
  }
  return fail("Kernel dispatcher instruction budget exhausted");
}
bool EeKernelHelpers::has(std::uint32_t selector) const noexcept {
  selector = hook_number(selector);
  return selector < syscall_count && handler(selector);
}
std::uint8_t *EeKernelHelpers::kernel_table(std::uint32_t offset,
                                            std::uint32_t bytes,
                                            bool write) const {
  if (!view_.ram || offset > syscall_count * 4 ||
      bytes > syscall_count * 4 - offset)
    return nullptr;
  if (write) {
    if (view_.protected_count && !view_.protected_ranges)
      return nullptr;
    for (unsigned i = 0; i < view_.protected_count; ++i) {
      const auto &p = view_.protected_ranges[i];
      if (p.bank == REEMOTION_STUB_RAM && syscall_table + offset < p.end &&
          p.begin < syscall_table + offset + bytes)
        return nullptr;
    }
  }
  return view_.ram + syscall_table + offset;
}
std::uint32_t EeKernelHelpers::handler(std::uint32_t selector) const {
  if (!table_ready_ || selector >= syscall_count)
    return 0;
  const auto *slot = kernel_table(selector * 4, 4, false);
  // Once admitted, losing the backing must fault, not retry a builtin.
  if (!slot)
    return UINT32_MAX;
  std::uint32_t address = 0;
  for (unsigned i = 0; i < 4; ++i)
    address |= std::uint32_t(slot[i]) << (8 * i);
  return address;
}
std::uint32_t EeKernelHelpers::install(std::uint32_t number,
                                       std::uint32_t address,
                                       ReEmotionServiceReplyV1 &reply) {
  if (number >= syscall_count && number != 0x12c)
    return REEMOTION_HLE_UNSUPPORTED;
  // These entry points have a terminal native contract. A returning guest
  // override would contradict the generated caller's termination protocol.
  if (address && (number == 4 || number == 0x23 || number == 0x24))
    return REEMOTION_HLE_UNSUPPORTED;
  if (address && !executable(address))
    return REEMOTION_HLE_GUEST_FAULT;
  if (number == 0x12c) {
    // The SDK uses SetSyscall's kernel-table extension for the timer3 handler.
    // Registration exposes the real mask; guest callback delivery is separate.
    if (!devices_.read || !devices_.write)
      return REEMOTION_HLE_UNSUPPORTED;
    ReEmotionB128 mask = 0;
    auto status = devices_.read(&view_, 0x1000f010, 4, &mask);
    if (status)
      return status <= 4 ? status : 4;
    if (address && !(mask & (1u << 12))) {
      status = devices_.write(&view_, 0x1000f010, 4, 1u << 12, 0);
      if (status)
        return status <= 4 ? status : 4;
    }
    timer3_handler_ = address;
  } else {
    auto *slot = table_ready_ ? kernel_table(number * 4, 4, true) : nullptr;
    if (!slot)
      return REEMOTION_HLE_GUEST_FAULT;
    for (unsigned i = 0; i < 4; ++i)
      slot[i] = address >> (8 * i);
  }
  return result(reply, 0);
}
std::optional<std::uint32_t>
EeKernelHelpers::invoke(std::uint32_t selector,
                        std::span<const std::uint32_t, 5> args,
                        ReEmotionServiceReplyV1 &reply,
                        std::optional<KernelCallRegisters> registers) {
  selector = hook_number(selector);
  if (!has(selector)) {
    if (selector == 0x74)
      return install(args[0], args[1], reply);
    return {};
  }
  // Direct RAM patches cannot bypass terminal-call contracts either.
  if (selector == 4 || selector == 0x23 || selector == 0x24)
    return REEMOTION_HLE_UNSUPPORTED;
  const auto entry = handler(selector);
  if (!executable(entry))
    return REEMOTION_HLE_GUEST_FAULT;
  if (registers && registers->sp) {
    std::uint32_t offset;
    // Preserve the complete B64 address check: truncation could turn a corrupt
    // SP into writable RAM. A leaf bootstrap may still have no stack yet.
    if ((registers->sp & 15) || registers->sp < 16 ||
        reemotion_view_address(&view_, registers->sp - 16, 16, 6, &offset) !=
            REEMOTION_STUB_RAM ||
        !memory(std::uint32_t(registers->sp - 16), 16, 6))
      return REEMOTION_HLE_GUEST_FAULT;
  }
  std::vector<std::byte> expected;
  std::uint32_t destination_offset = 0, length = 0;
  if (selector == 0x5a && std::int32_t(args[2]) > 3) {
    // Copy's SDK implementation rounds its word loop up to four bytes. Check
    // both complete extents first, then only authorize bytes actually copied.
    if (args[2] > max_upload || (args[0] & 3) || (args[1] & 3) ||
        uploads_.size() == max_uploads)
      return REEMOTION_HLE_UNSUPPORTED;
    length = (args[2] + 3u) & ~3u;
    std::uint32_t source_offset;
    const auto *source = memory(args[1], length, 4, &source_offset);
    if (!source || !memory(args[0], length, 2, &destination_offset))
      return REEMOTION_HLE_GUEST_FAULT;
    if (source_offset < destination_offset + length &&
        destination_offset < source_offset + length)
      return REEMOTION_HLE_UNSUPPORTED;
    expected.assign(reinterpret_cast<const std::byte *>(source),
                    reinterpret_cast<const std::byte *>(source + length));
  }
  GuestImage executable_image;
  executable_image.semantic_profile_id = image_.semantic_profile_id;
  executable_image.mapping = image_.mapping;
  // Restrict hook fetches to admitted original instructions and verified
  // uploads; an original RWE segment's stack/data never grants hook execution.
  executable_image.regions = original_code_;
  executable_image.regions.insert(executable_image.regions.end(),
                                  uploads_.begin(), uploads_.end());
  ReEmotionEeContextV1 cpu{};
  cpu.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  cpu.struct_bytes = sizeof(cpu);
  cpu.context_id = cpu.lifecycle_generation = cpu.control_generation = 1;
  cpu.state_features = 7;
  cpu.pc = entry;
  for (unsigned i = 0; i < args.size(); ++i)
    cpu.gpr[4 + i] = std::uint64_t(std::int64_t(std::int32_t(args[i])));
  if (registers) {
    cpu.gpr[28] = registers->gp;
    cpu.gpr[29] = cpu.gpr[30] = registers->sp;
  }
  cpu.gpr[31] = std::uint64_t(std::int64_t(std::int32_t(return_gate)));
  // Only explicit SP/GP values are borrowed from the caller, never its CPU or
  // Machine. Nested syscalls and privileged COP0 access remain unsupported.
  // Kernel-HLE work is not application EE instruction retirement.
  auto environment = kernel_environment();
  interpreter::RunOptions options;
  options.instruction_limit = 1U << 20;
  options.return_pc = return_gate;
  auto outcome =
      interpreter::execute_memory(executable_image, cpu, environment, options);
  if (!outcome || outcome->reason != interpreter::ExitReason::dispatch ||
      cpu.pc != return_gate || (registers && cpu.gpr[29] != registers->sp)) {
    error_ = "Kernel syscall helper did not return; selector=" +
             std::to_string(selector) +
             "; helper_pc=" + std::to_string(cpu.pc) + "; " +
             (outcome ? outcome->message : outcome.error().message);
    // Some helper stores may already have committed. There is no restoration
    // or built-in retry, even when its remaining operation is unsupported.
    if (!outcome)
      return REEMOTION_HLE_HOST_FAILURE;
    if (!outcome->retired)
      return outcome->reason == interpreter::ExitReason::guest_fault   ? 2u
             : outcome->reason == interpreter::ExitReason::unsupported ? 3u
                                                                       : 4u;
    reply.progress = REEMOTION_HLE_COMPLETED;
    return REEMOTION_HLE_HOST_FAILURE;
  }
  if (length) {
    const auto *destination = memory(args[0], length, 4);
    if (!destination ||
        std::memcmp(destination, expected.data(), length) != 0) {
      error_ = "Kernel Copy helper returned without the requested bytes";
      reply.progress = REEMOTION_HLE_COMPLETED;
      return REEMOTION_HLE_HOST_FAILURE;
    }
    uploads_.push_back({args[0], destination_offset, length, 0, 0, 5, 4});
  }
  return result(reply, std::uint32_t(cpu.gpr[2]));
}
} // namespace reemotion::runtime::detail
