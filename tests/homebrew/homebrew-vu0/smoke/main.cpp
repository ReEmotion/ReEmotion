#include "../suite.hpp"
#include <cstdint>

namespace vu0_smoke {
// Reporting is deferred so the next upload does not traverse serial formatting.
alignas(16) static std::uint32_t observations[1024];
extern "C" const std::uint32_t vu0_smoke_code_start[];
extern "C" const std::uint32_t vu0_smoke_code_end[];
extern "C" void serial_puts(const char *);
extern "C" void serial_hex32(const volatile std::uint32_t *);

namespace {
constexpr std::uint32_t left[] = {0x3f800000, 0x40000000, 0x40400000,
                                  0x40800000};
constexpr std::uint32_t right[] = {0x40a00000, 0x40c00000, 0x40e00000,
                                   0x41000000};
constexpr std::uint32_t expected[] = {0x40c00000, 0x41000000, 0x41200000,
                                      0x41400000};
constexpr const char *labels[] = {"VU0.x actual=0x", "VU0.y actual=0x",
                                  "VU0.z actual=0x", "VU0.w actual=0x"};
} // namespace

extern "C" void vu0_run_smoke() {
  // Standalone direct-entry fixture: CU2 must already be enabled by the caller.
  asm volatile("ctc2 %0, $vi28" : : "r"(2) : "memory");
  auto *micro = reinterpret_cast<volatile std::uint32_t *>(0x11000000);
  const auto bytes = reinterpret_cast<std::uintptr_t>(vu0_smoke_code_end) -
                     reinterpret_cast<std::uintptr_t>(vu0_smoke_code_start);
  vu0_copy(micro, vu0_smoke_code_start, bytes);
  auto *data = reinterpret_cast<volatile std::uint32_t *>(0x11004000);
  for (unsigned i = 0; i < 4; ++i) {
    data[i] = left[i];
    data[4 + i] = right[i];
    data[8 + i] = 0;
  }
  asm volatile("sync.l\n\tvcallms 0" : : : "memory");
  std::uint32_t status;
  // Interlocked read waits for microprogram completion; busy is then checked.
  do {
    asm volatile("cfc2.i %0, $vi29" : "=r"(status) : : "memory");
  } while (status & 1);
  asm volatile("sync.l" : : : "memory");
  vu0_copy(observations, data, 48);
}

extern "C" int vu0_report_smoke() {
  const auto *data = observations;
  int failures = 0;
  for (unsigned i = 0; i < 4; ++i) {
    const std::uint32_t actual = data[8 + i];
    serial_puts(labels[i]);
    serial_hex32(&actual);
    serial_puts(" expected=0x");
    serial_hex32(&expected[i]);
    serial_puts("\r\n");
    failures += actual != expected[i];
  }
  serial_puts(failures ? "VU0 FAIL\r\n" : "VU0 PASS\r\n");
  return failures;
}

} // namespace vu0_smoke
