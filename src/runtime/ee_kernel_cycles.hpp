#pragma once
#include <cstdint>

namespace reemotion::runtime::ee_kernel_cycles {
// EE policy2 uses eighth-tick units. Unknown built-in paths pay only a
// functional dispatcher admission; this is not a measured BIOS body cost.
inline constexpr std::uint64_t admission = 8;
// The fixed probe's empty JR/NOP cancels the return stub. Its excess still
// includes LI v1 and SYSCALL (9+9 units), already executed by guest code.
constexpr std::uint64_t body(unsigned excess_count_ticks) {
  return std::uint64_t(excess_count_ticks) * 8 - 18;
}
inline constexpr auto get_thread_id = body(67);
inline constexpr auto get_memory_size = body(66);
inline constexpr auto end_of_heap = body(74);
inline constexpr auto get_osd_config = body(114);
inline constexpr auto refer_current_thread = body(139);
inline constexpr auto create_sema = body(107);
inline constexpr auto delete_sema_no_waiter = body(501);
inline constexpr auto signal_sema_no_waiter = body(471);
inline constexpr auto wait_sema_available = body(382);
inline constexpr auto poll_sema_available = body(76);
inline constexpr auto poll_sema_empty = body(74);

constexpr bool builtin(std::uint32_t selector) {
  switch (selector) {
#define REEMOTION_HLE_SERVICE(number, name, arguments) case number:
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
  case 2:
  case 0x10:
  case 0x11:
  case 0x12:
  case 0x13:
  case 0x14:
  case 0x15:
  case 0x16:
  case 0x17:
  case 0x1a:
  case 0x1b:
  case 0x1c:
  case 0x1d:
  case 0x24:
  case 0x25:
  case 0x2d:
  case 0x30:
  case 0x37:
  case 0x39:
  case 0x47:
  case 0x5c:
  case 0x5d:
  case 0x5e:
  case 0x5f:
  case 0x6b:
  case 0x6f:
  case 0x70:
  case 0x71:
  case 0x74:
  case 0x76:
  case 0x77:
  case 0x78:
  case 0x79:
  case 0x7a:
  case 0x7c:
  case 0x80:
    return true;
  default:
    return false;
  }
}
} // namespace reemotion::runtime::ee_kernel_cycles
