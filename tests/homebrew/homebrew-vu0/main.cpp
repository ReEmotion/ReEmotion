#include <cstdint>

extern "C" void serial_puts(const char *);
extern "C" void vu0_run_arithmetic();
extern "C" int vu0_report_arithmetic();
extern "C" void vu0_run_smoke();
extern "C" int vu0_report_smoke();
extern "C" void vu0_run_control();
extern "C" int vu0_report_control();
extern "C" void vu0_run_memory();
extern "C" int vu0_report_memory();
extern "C" void vu0_run_upper();
extern "C" int vu0_report_upper();
extern "C" void vu0_run_q();
extern "C" int vu0_report_q();
extern "C" void vu0_run_flags();
extern "C" int vu0_report_flags();
extern "C" void vu0_run_random();
extern "C" int vu0_report_random();
extern "C" void vu0_run_transfers();
extern "C" int vu0_report_transfers();
extern "C" void vu0_run_ccr();
extern "C" int vu0_report_ccr();
extern "C" void vu0_run_macro();
extern "C" int vu0_report_macro();

extern "C" int serial_main() {
  // Execute before printing: each group owns its observations in ordinary RAM.
  vu0_run_arithmetic();
  vu0_run_smoke();
  vu0_run_control();
  vu0_run_memory();
  vu0_run_upper();
  vu0_run_q();
  vu0_run_flags();
  vu0_run_random();
  vu0_run_transfers();
  vu0_run_ccr();
  vu0_run_macro();
  int failures = 0;
  failures += vu0_report_arithmetic();
  failures += vu0_report_smoke();
  failures += vu0_report_control();
  failures += vu0_report_memory();
  failures += vu0_report_upper();
  failures += vu0_report_q();
  failures += vu0_report_flags();
  failures += vu0_report_random();
  failures += vu0_report_transfers();
  failures += vu0_report_ccr();
  failures += vu0_report_macro();
  serial_puts(failures ? "VU0 suite FAIL\r\n" : "VU0 suite PASS\r\n");
  return failures;
}
