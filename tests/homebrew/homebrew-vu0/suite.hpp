#pragma once
#include <cstdint>

// The fixture snapshots DataMem before the next test uploads another program.
// Quadword copies keep the multi-program startup path small enough to analyze.
inline void vu0_copy(volatile std::uint32_t *destination,
                     const volatile std::uint32_t *source, unsigned bytes) {
  for (unsigned offset = 0; offset < bytes; offset += 16) {
    asm volatile("lq $8, 0(%0)\n\tsq $8, 0(%1)" ::"r"(source + offset / 4),
                 "r"(destination + offset / 4)
                 : "$8", "memory");
  }
}
inline void vu0_clear_data(volatile std::uint32_t *data) {
  for (unsigned offset = 0; offset < 4096; offset += 16)
    asm volatile("sq $0, 0(%0)" ::"r"(data + offset / 4) : "memory");
}
