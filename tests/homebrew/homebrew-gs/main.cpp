#include "cases.hpp"
#include "groups.hpp"
#ifdef REEMOTION_IPU_FIXTURE
#include "ipu_cases.hpp"
#endif
#include <cstdint>

extern "C" {
alignas(16) gs_cases::Qword gs_reference_stream[gs_cases::capacity];
volatile std::uint32_t gs_reference_case, gs_reference_bytes;
alignas(16) volatile std::uint32_t gs_reference_readback[96];
alignas(16) gs_cases::ScanStep gs_reference_steps[3];
volatile std::uint32_t gs_reference_step_count;
void gs_case_complete();
}
namespace {
using U64 = std::uint64_t;
struct alignas(16) Qword {
  U64 lo, hi;
};
void reg(std::uintptr_t a, U64 value) {
  *reinterpret_cast<volatile U64 *>(a) = value;
}
U64 csr() { return *reinterpret_cast<volatile U64 *>(0x12001000); }
void wait_vblank() {
  reg(0x12001000, 8);
  while (!(csr() & 8))
    for (std::uint32_t n = 0; n < 4096; ++n)
      asm volatile("nop");
}
void scan_registers(const gs_cases::ScanStep &step) {
  reg(0x120000d0, 0);
  constexpr unsigned slots[]{0, 1, 2, 6, 7, 8, 9, 10, 11, 12, 14};
  for (auto slot : slots)
    reg(0x12000000 + slot * 16, step.priv[slot]);
}
void restore_display() {
  reg(0x120000d0, 0);
  reg(0x12000010, 0);
  reg(0x12000020, 0);
  reg(0x12000070, 1ULL << 9);
  reg(0x12000080, (63ULL << 32) | (63ULL << 44));
  reg(0x12000000, 1);
}
void send(const Qword *p, unsigned n) {
  for (unsigned i = 0; i < n; ++i) {
    // The FIFO accepts complete quadwords, independent of the DMA path that
    // the original SDL/gsKit fixture exercises.
    asm volatile("lq $8,0(%0)\n\tsq $8,0(%1)" ::"r"(p + i), "r"(0x10006000)
                 : "$8", "memory");
  }
}
void text(const char *p) {
  for (; *p; ++p)
    *reinterpret_cast<volatile unsigned char *>(0x1000f180) = *p;
}
void hex(std::uint32_t value) {
  const char digits[] = "0123456789abcdef";
  for (unsigned n = 0; n < 8; ++n) {
    const char byte[]{digits[(value >> ((7 - n) * 4)) & 15], 0};
    text(byte);
  }
}
} // namespace
#ifdef REEMOTION_GS_CASE_GROUPS
extern "C" int serial_main(int argc, char **argv) {
#ifdef REEMOTION_IPU_FIXTURE
  return ipu_cases::run();
#endif
  if (argc != 2 || !argv || !argv[1] || argv[1][0] < '0' || argv[1][0] > '8' ||
      argv[1][1]) {
    text("GS invalid group FAIL\r\n");
    return 1;
  }
  const unsigned group = unsigned(argv[1][0] - '0');
#else
extern "C" int serial_main() {
#ifdef REEMOTION_IPU_FIXTURE
  return ipu_cases::run();
#endif
#endif
  reg(0x12001000, 0x200);
  reg(0x12000020, 0);
  reg(0x12000070, 1ULL << 9);
  reg(0x12000080, (63ULL << 32) | (63ULL << 44));
  reg(0x12000000, 1);
  const Qword setup[]{{6ULL | (1ULL << 60), 14},
                      {1ULL << 16, 0x4c},
                      {(63ULL << 16) | (63ULL << 48), 0x40},
                      {1, 0x46},
                      {1ULL << 32, 0x4e},
                      {0, 0x47},
                      {0, 0x18}};
  send(setup, sizeof(setup) / sizeof(setup[0]));
  for (unsigned frame = 0; frame < 3; ++frame) {
    reg(0x12001000, 2);
    const Qword draw[]{
        {5ULL | (1ULL << 60), 14},   {6, 0},   {0x800000ff, 1}, {0, 5},
        {(1024ULL << 16) | 1024, 5}, {0, 0x61}};
    send(draw, sizeof(draw) / sizeof(draw[0]));
    while (!(csr() & 2)) {
    }
    text("GS FINISH actual=00000001 expected=00000001\r\n");
    reg(0x12001000, 8);
    while (!(csr() & 8)) {
    }
  }
  bool failed = false;
  for (std::uint32_t index = 0; index < gs_cases::count; ++index) {
#ifdef REEMOTION_GS_CASE_GROUPS
    if (!gs_cases::group_selected(group, index))
      continue;
#endif
    reg(0x12000070,
        (1ULL << 9) | (std::uint64_t((gs_cases::color_psm(index) & 15)) << 15));
    gs_cases::Packet packet{gs_reference_stream};
    gs_cases::ScanScript script;
    const bool scan = gs_cases::cases[index].kind == gs_cases::Kind::Scan;
    if (scan)
      gs_cases::build_scan(
          packet, index - gs_cases::first_kind(gs_cases::Kind::Scan), script);
    else
      gs_cases::build(packet, index);
    if (!packet.valid) {
      text("GS packet overflow FAIL\r\n");
      return 1;
    }
    gs_reference_case = index;
    gs_reference_bytes = packet.size * 16;
    gs_reference_step_count = script.count;
    for (unsigned n = 0; n < script.count; ++n)
      gs_reference_steps[n] = script.steps[n];
    reg(0x12001000, 2);
    bool field_correct = true;
    unsigned expected_field = 1;
    unsigned sent = 0;
    for (unsigned n = 0; n < script.count; ++n) {
      const auto &step = script.steps[n];
      reg(0x12001000, 16);
      scan_registers(step);
      send(reinterpret_cast<const Qword *>(packet.data) + sent,
           step.end_bytes / 16 - sent);
      sent = step.end_bytes / 16;
      if (!n && (step.priv[2] & 1)) {
        // Normalize only the initial field phase, with feedback disabled.
        // Publish the actual guard events for the controlled dump replayer.
        unsigned guards = 0;
        do {
          wait_vblank();
          ++guards;
        } while ((csr() & 0x2000) && guards < 2);
        field_correct &= (csr() & 0x2000) == 0;
        gs_reference_steps[n].fields |= guards << 8;
      }
      reg(0x120000d0, step.priv[13]);
      for (unsigned field = 0; field < step.fields; ++field) {
        wait_vblank();
        if (step.priv[2] & 1) {
          const unsigned actual = (csr() >> 13) & 1;
          text("GS ");
          text(gs_cases::cases[index].name);
          text(" FIELD actual=");
          hex(actual);
          text(" expected=");
          hex(expected_field);
          text("\r\n");
          field_correct &= actual == expected_field;
          expected_field ^= 1;
        }
      }
    }
    send(reinterpret_cast<const Qword *>(packet.data) + sent,
         packet.size - sent);
    while (!(csr() & 2)) {
    }
    text("GS ");
    text(gs_cases::cases[index].name);
    text(" FINISH actual=");
    hex((csr() & 2) ? 1 : 0);
    text(" expected=00000001\r\n");
    if (scan) {
      const unsigned expected = script.steps[script.count - 1].priv[13] ? 1 : 0;
      const unsigned actual = (csr() & 16) ? 1 : 0;
      text("GS ");
      text(gs_cases::cases[index].name);
      text(" EXTWINT actual=");
      hex(actual);
      text(" expected=");
      hex(expected);
      text("\r\n");
      const bool correct = actual == expected && field_correct;
      text("GS ");
      text(gs_cases::cases[index].name);
      text(correct ? " display events PASS\r\n" : " display events FAIL\r\n");
      failed |= !correct;
    }
    if (gs_cases::transfer_read(index)) {
      for (unsigned i = 0; i < 96; ++i)
        gs_reference_readback[i] = 0xdeadbeef;
      auto write32 = [](std::uintptr_t a, std::uint32_t value) {
        *reinterpret_cast<volatile std::uint32_t *>(a) = value;
      };
      auto read32 = [](std::uintptr_t a) {
        return *reinterpret_cast<volatile std::uint32_t *>(a);
      };
      write32(0x10003c00, 1u << 23);
      reg(0x12001040, 1);
      write32(0x1000e000, 1);
      write32(0x1000e010, 2);
      const auto address = std::uint32_t(reinterpret_cast<std::uintptr_t>(
                               gs_reference_readback)) &
                           0x1fffffff;
      write32(0x10009010, address);
      write32(0x10009020, 24);
      write32(0x10009000, 0x100);
      while (read32(0x10009000) & 0x100) {
      }
      const bool complete = read32(0x10009010) == address + 384 &&
                            read32(0x10009020) == 0 && (read32(0x1000e010) & 2);
      reg(0x12001040, 0);
      write32(0x10003c00, 0);
      bool correct = complete;
      for (unsigned i = 0; i < 96; ++i)
        correct &= gs_reference_readback[i] ==
                   gs_cases::transfer_expected_word(index, i);
      text("GS ");
      text(gs_cases::cases[index].name);
      text(" DMA actual=");
      hex(complete ? 1 : 0);
      text(" expected=00000001\r\n");
      constexpr unsigned samples[]{0, 1, 2, 95};
      for (unsigned i : samples) {
        text("GS ");
        text(gs_cases::cases[index].name);
        text(" read[");
        hex(i);
        text("] actual=");
        hex(gs_reference_readback[i]);
        text(" expected=");
        hex(gs_cases::transfer_expected_word(index, i));
        text("\r\n");
      }
      text("GS ");
      text(gs_cases::cases[index].name);
      text(correct ? " read PASS\r\n" : " read FAIL\r\n");
      failed |= !correct;
    }
    gs_case_complete();
    if (scan)
      restore_display();
  }
  text(failed ? "GS suite FAIL\r\n" : "GS suite PASS\r\n");
  return failed ? 1 : 0;
}
