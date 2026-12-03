#include "memory.hpp"
#include "../aot/stub/ee_access.h"
#include "../aot/stub/static_mapping.h"
#include <cstdlib>
namespace reemotion::interpreter::detail {
namespace {
std::uint32_t locate(const Environment &e, std::uint64_t a, unsigned n,
                     std::uint32_t &offset, unsigned access = 4) {
  if (!e.memory || e.memory->reserved ||
      (n != 1 && n != 2 && n != 4 && n != 8 && n != 16))
    return 0;
  return reemotion_view_address(e.memory, a, n, access, &offset);
}
std::uint8_t *backing(const Environment &e, unsigned bank) {
  return bank == 1   ? e.memory->ram
         : bank == 2 ? e.memory->scratchpad
         : bank == 4 ? e.memory->vu0_micro
         : bank == 5 ? e.memory->vu0_data
                     : nullptr;
}
unsigned status(unsigned value) { return value <= 4 ? value : 4; }
} // namespace
std::uint32_t read(const Environment &e, std::uint64_t a, unsigned n, B128 &out,
                   std::uint16_t mask) {
  const auto permission = reemotion_ee_address_status(e.machine, a, n);
  if (permission)
    return permission;
  std::uint32_t offset;
  auto bank = locate(e, a, n, offset);
  if (!bank)
    return 2;
  if (bank == 3) {
    // Partial merge accesses have no declared device-byte-mask contract.
    // Reject them rather than widening to an access with extra side effects.
    if (mask != ((1U << n) - 1) || !e.mmio.read)
      return 3;
    B128 raw = 0;
    // Use a temporary so even a failing provider cannot overwrite the caller's
    // value. The provider contract separately forbids effects on failure.
    const auto result = status(e.mmio.read(e.memory, offset, n, &raw));
    if (!result)
      out = raw;
    return result;
  }
  const auto *bytes = backing(e, bank);
  if (!bytes)
    return 4;
  B128 bits = 0;
  // Assemble guest little-endian bytes explicitly. The byte mask implements
  // merge loads without reading unselected backing bytes or inventing MMIO
  // reads.
  for (unsigned i = 0; i < n; ++i)
    if (mask & (1U << i))
      bits |= B128(bytes[offset + i]) << (8 * i);
  out = bits;
  return 0;
}
std::uint32_t write(const Environment &e, std::uint64_t a, unsigned n,
                    B128 bits, std::uint16_t mask) {
  const auto permission = reemotion_ee_address_status(e.machine, a, n);
  if (permission)
    return permission;
  std::uint32_t offset;
  auto bank = locate(e, a, n, offset, 2);
  if (!bank)
    return 2;
  if (bank == 3) {
    // No invented MMIO read/modify/write and no partially applied transfers.
    if (mask != ((1U << n) - 1) || !e.mmio.write)
      return 3;
    if (n < 16)
      bits &= (B128(1) << (8 * n)) - 1;
    return status(e.mmio.write(e.memory, offset, n,
                               static_cast<std::uint64_t>(bits),
                               static_cast<std::uint64_t>(bits >> 64)));
  }
  auto *bytes = backing(e, bank);
  if (!bytes || (e.memory->protected_count && !e.memory->protected_ranges))
    return 4;
  // Masked merge stores still validate the full containing access range. Only
  // selected bytes participate in protection and commit; none trigger MMIO.
  // Check every selected byte before any write, including aliases/identical
  // values.
  for (std::uint32_t i = 0; i < e.memory->protected_count; ++i) {
    const auto &r = e.memory->protected_ranges[i];
    if (r.bank != bank)
      continue;
    for (unsigned j = 0; j < n; ++j)
      if ((mask & (1U << j)) && offset + j >= r.begin && offset + j < r.end)
        __builtin_trap();
  }
  for (unsigned j = 0; j < n; ++j)
    if (mask & (1U << j))
      bytes[offset + j] = static_cast<std::uint8_t>(bits >> (8 * j));
  return 0;
}
Result<bool, Error> source_matches(const Environment &e,
                                   const ir::GuestInstruction &ins) {
  // Returning false means stale packaged semantics, not an illegal opcode.
  // This guard never decodes/re-lifts changed memory or retries native code.
  std::uint32_t offset;
  const auto bank = locate(e, ins.guest_pc, 4, offset, 1);
  if (bank != 1 && bank != 2)
    return failure(
        Error{ErrorKind::invalid_environment, ins.guest_pc,
              "IR instruction storage is outside ordinary fixed memory"});
  const auto *bytes = backing(e, bank);
  if (!bytes)
    return failure(Error{ErrorKind::invalid_environment, ins.guest_pc,
                         "IR instruction backing is unavailable"});
  for (unsigned i = 0; i < 4; ++i)
    if (bytes[offset + i] != ((ins.source_encoding >> (8 * i)) & 255U))
      return false;
  return true;
}
} // namespace reemotion::interpreter::detail
