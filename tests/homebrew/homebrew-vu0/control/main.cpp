#include "../suite.hpp"
#include "cases.hpp"
namespace vu0_control {
// Reporting is deferred so the next upload does not traverse serial formatting.
alignas(16) static std::uint32_t observations[1024];
extern "C" const std::uint32_t vu0_control_code_start[], vu0_control_code_end[];
extern "C" void serial_puts(const char *);
extern "C" void serial_hex32(const volatile std::uint32_t *);
extern "C" void vu0_run_control() {
  asm volatile("ctc2 %0, $vi28" ::"r"(2) : "memory");
  auto *micro = reinterpret_cast<volatile std::uint32_t *>(0x11000000);
  const auto size = reinterpret_cast<std::uintptr_t>(vu0_control_code_end) -
                    reinterpret_cast<std::uintptr_t>(vu0_control_code_start);
  vu0_copy(micro, vu0_control_code_start, size);
  auto *data = reinterpret_cast<volatile std::uint32_t *>(0x11004000);
  vu0_clear_data(data);

  asm volatile("sync.l\n\tvcallms 0" ::: "memory");
  std::uint32_t status;
  do {
    asm volatile("cfc2.i %0, $vi29" : "=r"(status)::"memory");
  } while (status & 1);
  asm volatile("sync.l" ::: "memory");
  vu0_copy(observations, data, (16 + vu_control_fixture::case_count * 2) * 16);
}

extern "C" int vu0_report_control() {
  const auto *data = observations;
  int failures = 0;
  constexpr const char *lane[] = {".x actual=0x", ".y actual=0x",
                                  ".z actual=0x", ".w actual=0x"};
  for (unsigned i = 0; i < vu_control_fixture::case_count; ++i)
    for (unsigned part = 0; part < 2; ++part)
      for (unsigned c = 0; c < 4; ++c) {
        const auto actual = data[(16 + i * 2 + part) * 4 + c];
        const auto expected = part ? vu_control_fixture::cases[i].slot
                                   : vu_control_fixture::cases[i].marker;
        serial_puts("VU0.");
        serial_puts(vu_control_fixture::cases[i].name);
        serial_puts(part ? ".slot" : ".marker");
        serial_puts(lane[c]);
        serial_hex32(&actual);
        serial_puts(" expected=0x");
        serial_hex32(&expected);
        serial_puts("\r\n");
        failures += actual != expected;
      }
  serial_puts(failures ? "VU0 control FAIL\r\n" : "VU0 control PASS\r\n");
  return failures;
}

} // namespace vu0_control
