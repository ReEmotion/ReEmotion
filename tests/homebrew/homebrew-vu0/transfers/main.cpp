#include "../suite.hpp"
#include "cases.hpp"
namespace vu0_transfers {
// Reporting is deferred so the next upload does not traverse serial formatting.
alignas(16) static std::uint32_t observations[1024];
extern "C" const std::uint32_t vu0_transfers_code_start[],
    vu0_transfers_code_end[];
extern "C" void serial_puts(const char *);
extern "C" void serial_hex32(const volatile std::uint32_t *);
extern "C" void vu0_run_transfers() {
  asm volatile("ctc2 %0, $vi28" ::"r"(2) : "memory");
  auto *micro = reinterpret_cast<volatile std::uint32_t *>(0x11000000);
  const auto size = reinterpret_cast<std::uintptr_t>(vu0_transfers_code_end) -
                    reinterpret_cast<std::uintptr_t>(vu0_transfers_code_start);
  vu0_copy(micro, vu0_transfers_code_start, size);
  auto *data = reinterpret_cast<volatile std::uint32_t *>(0x11004000);
  vu0_clear_data(data);
  for (unsigned c = 0; c < 4; ++c) {
    data[c] = vu_transfer_fixture::cases[0].expected[c];
    data[4 + c] = vu_transfer_fixture::cases[3].expected[c];
  }
  auto *alias = reinterpret_cast<volatile std::uint32_t *>(0xb1004010);
  // Explicit slots exercise captured branch control and both interlock
  // encodings.
  asm volatile(".set push\n\t.set noreorder\n\t.set noat\n\t.set nomacro\n\t"
               "lqc2 $vf1, 0(%0)\n\t"
               "qmfc2.i $8, $vf1\n\tqmtc2.i $8, $vf2\n\tsqc2 $vf2, 256(%0)\n\t"
               "qmtc2 $8, $vf0\n\tqmfc2 $8, $vf0\n\tqmtc2 $8, $vf3\n\tsqc2 "
               "$vf3, 272(%0)\n\t"
               "qmtc2 $0, $vf4\n\tsqc2 $vf4, 288(%0)\n\t"
               "lqc2 $vf7, 0(%1)\n\tsqc2 $vf7, 304(%0)\n\t"
               "qmfc2 $8, $vf7\n\tbeq $0, $0, 1f\n\tqmtc2 $8, $vf8\n\t"
               "1: sqc2 $vf8, 320(%0)\n\t"
               "beq $0, $0, 2f\n\tqmfc2.i $8, $vf1\n\t"
               "2: qmtc2 $8, $vf9\n\tsqc2 $vf9, 336(%0)\n\t"
               ".set pop" ::"r"(data),
               "r"(alias)
               : "$8", "memory");
  asm volatile("sync.l\n\tvcallms 0" ::: "memory");
  std::uint32_t status;
  do {
    asm volatile("cfc2.i %0, $vi29" : "=r"(status)::"memory");
  } while (status & 1);
  asm volatile("qmfc2.i $8, $vf5\n\tqmtc2 $8, $vf6\n\tsqc2 $vf6, 352(%0)\n\t"
               "qmfc2 $0, $vf7\n\tqmtc2 $0, $vf10\n\tsqc2 $vf10, 368(%0)\n\t"
               "lqc2 $vf0, 16(%0)\n\tsqc2 $vf0, 384(%0)" ::"r"(data)
               : "$8", "memory");
  vu0_copy(observations, data, (16 + vu_transfer_fixture::case_count) * 16);
}

extern "C" int vu0_report_transfers() {
  const auto *data = observations;
  int failures = 0;
  constexpr const char *lane[] = {".x actual=0x", ".y actual=0x",
                                  ".z actual=0x", ".w actual=0x"};
  for (unsigned i = 0; i < vu_transfer_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c) {
      const auto actual = data[(16 + i) * 4 + c];
      serial_puts("VU0.");
      serial_puts(vu_transfer_fixture::cases[i].name);
      serial_puts(lane[c]);
      serial_hex32(&actual);
      serial_puts(" expected=0x");
      serial_hex32(&vu_transfer_fixture::cases[i].expected[c]);
      serial_puts("\r\n");
      failures += actual != vu_transfer_fixture::cases[i].expected[c];
    }
  serial_puts(failures ? "VU0 TRANSFERS FAIL\r\n" : "VU0 TRANSFERS PASS\r\n");
  return failures;
}

} // namespace vu0_transfers
