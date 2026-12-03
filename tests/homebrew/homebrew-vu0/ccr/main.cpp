#include "../suite.hpp"
#include "cases.hpp"
namespace vu0_ccr {
// Reporting is deferred so the next upload does not traverse serial formatting.
alignas(16) static std::uint32_t observations[1024];
static std::uint32_t actual[16];
extern "C" const std::uint32_t vu0_ccr_code_start[], vu0_ccr_code_end[];
extern "C" void serial_puts(const char *);
extern "C" void serial_hex32(const volatile std::uint32_t *);
template <unsigned Reg> static void put(std::uint32_t value) {
  asm volatile("ctc2 %0, $vi%1" ::"r"(value), "i"(Reg) : "memory");
}
template <unsigned Reg> static std::uint32_t get() {
  std::uint32_t value;
  asm volatile("cfc2.i %0, $vi%1" : "=r"(value) : "i"(Reg) : "memory");
  return value;
}
static int report(const char *name, const volatile std::uint32_t *actual,
                  const std::uint32_t *expected) {
  serial_puts("VU0.CCR.");
  serial_puts(name);
  serial_puts(" actual=0x");
  serial_hex32(actual);
  serial_puts(" expected=0x");
  serial_hex32(expected);
  serial_puts("\r\n");
  return *actual != *expected;
}
extern "C" void vu0_run_ccr() {
  put<28>(2);
  auto *micro = reinterpret_cast<volatile std::uint32_t *>(0x11000000);
  const auto size = reinterpret_cast<std::uintptr_t>(vu0_ccr_code_end) -
                    reinterpret_cast<std::uintptr_t>(vu0_ccr_code_start);
  vu0_copy(micro, vu0_ccr_code_start, size);
  auto *data = reinterpret_cast<volatile std::uint32_t *>(0x11004000);
  vu0_clear_data(data);
  put<0>(0xffff);
  put<1>(0x1234ffff);
  put<15>(0x12348001);
  put<16>(0xffffffff);
  put<17>(0xffffffff);
  put<18>(0xffffffff);
  put<20>(0xffaa1234);
  put<21>(0xff800001);
  put<22>(0x7fc12345);
  put<27>(0x12340002);
  const std::uint32_t captured[]{get<0>(),  get<1>(),  get<15>(), get<16>(),
                                 get<17>(), get<18>(), get<20>(), get<21>(),
                                 get<22>(), get<27>(), get<28>(), get<29>()};
  for (unsigned i = 0; i < 12; ++i)
    actual[i] = captured[i];
  // VCALLMSR is an EE slot here. CMSAR0=2 selects byte16, not module entry0.
  asm volatile(".set push\n\t.set noreorder\n\tsync.l\n\t"
               "beq $0, $0, 1f\n\tvcallmsr $vi27\n\t1: nop\n\t.set pop" ::
                   : "memory");
  actual[12] = get<26>();
  actual[13] = get<1>();
  actual[14] = get<15>();
  actual[15] = get<16>();
  vu0_copy(observations, data, 19 * 16);
}

extern "C" int vu0_report_ccr() {
  const auto *data = observations;
  int failures = 0;
  for (unsigned i = 0; i < 16; ++i)
    failures += report(vu_ccr_fixture::scalar[i].name, &actual[i],
                       &vu_ccr_fixture::scalar[i].expected);
  constexpr const char *lanes[] = {"x", "y", "z", "w"};
  for (unsigned i = 0; i < 3; ++i)
    for (unsigned c = 0; c < 4; ++c) {
      serial_puts("VU0.CCR.");
      serial_puts(vu_ccr_fixture::vector[i].name);
      serial_puts(".");
      serial_puts(lanes[c]);
      serial_puts(" actual=0x");
      const auto value = data[(16 + i) * 4 + c];
      serial_hex32(&value);
      serial_puts(" expected=0x");
      serial_hex32(&vu_ccr_fixture::vector[i].expected[c]);
      serial_puts("\r\n");
      failures += value != vu_ccr_fixture::vector[i].expected[c];
    }
  serial_puts(failures ? "VU0 CCR FAIL\r\n" : "VU0 CCR PASS\r\n");
  return failures;
}

} // namespace vu0_ccr
