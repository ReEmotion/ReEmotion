#pragma once
#include <cstdint>
namespace ipu_cases {
alignas(16) inline std::uint8_t input[1024], output[1024];
inline void word(std::uintptr_t a, std::uint32_t v) {
  *reinterpret_cast<volatile std::uint32_t *>(a) = v;
}
inline std::uint32_t word(std::uintptr_t a) {
  return *reinterpret_cast<volatile std::uint32_t *>(a);
}
inline void text(const char *p) {
  while (*p)
    *reinterpret_cast<volatile char *>(0x1000f180) = *p++;
}
inline void hex(std::uint32_t n) {
  const char digits[] = "0123456789abcdef";
  for (int i = 7; i >= 0; --i)
    *reinterpret_cast<volatile char *>(0x1000f180) =
        digits[(n >> (i * 4)) & 15];
}
inline void reset() {
  word(0x10002010, 0x40000000);
  word(0x10002000, 0);
}
inline void execute(unsigned command, unsigned bytes, unsigned result) {
  for (auto &b : output)
    b = 0x55;
  if (result) {
    word(0x1000b010, std::uintptr_t(output) & 0x1fffffff);
    word(0x1000b020, result / 16);
    word(0x1000b000, 0x100);
  }
  word(0x10002000, command);
  if (bytes) {
    word(0x1000b410, std::uintptr_t(input) & 0x1fffffff);
    word(0x1000b420, bytes / 16);
    word(0x1000b400, 0x101);
  }
  while ((word(0x10002010) & 0x80000000) || (word(0x1000b400) & 0x100) ||
         (result && (word(0x1000b000) & 0x100)))
    asm volatile("nop");
}
inline int run() {
  bool failed = false;
  word(0x1000e000, 1);
  for (unsigned test = 0; test < 7; ++test) {
    reset();
    unsigned expected{}, actual{}, n{};
    if (test < 2) {
      for (unsigned i = 0; i < 384; ++i)
        input[i] = i < 256 ? (test ? 235 : 16) : 128;
      execute(0x70000001, 384, 1024);
      n = 1024;
      expected = test ? 0x80ffffff : 0x80000000;
      actual = *reinterpret_cast<std::uint32_t *>(output);
      for (unsigned i = 0; i < 256; ++i)
        failed |= reinterpret_cast<std::uint32_t *>(output)[i] != expected;
    } else if (test == 2 || test == 3) {
      // Intra DC128 with EOBs, followed by a real start code for IDEC.
      for (auto &b : input)
        b = 0;
      const char *bits = test == 2 ? "1001010010100101001000100010"
                                     "0000"
                                     "000000000000000000000001"
                                   : "1"
                                     "1001010010100101001000100010"
                                     "000"
                                     "000000000000000000000001";
      for (unsigned i = 0; bits[i]; ++i)
        if (bits[i] == '1')
          input[i / 8] |= 1u << (7 - i % 8);
      n = test == 2 ? 768 : 1024;
      execute(test == 2 ? 0x2c010000 : 0x10010000, 16, n);
      actual = *reinterpret_cast<std::uint32_t *>(output);
      expected = test == 2 ? 0x00800080 : 0x80828282;
    } else if (test == 6) {
      for (auto &b : input)
        b = 0;
      // CBP32, MPEG2 escape run1/level8, EOB, aligned start code.
      // The inverse cosine sum gives row 3,2,2,1,-1,-2,-2,-3.
      const char *bits = "1010"
                         "000001"
                         "000001"
                         "000000001000"
                         "10"
                         "00"
                         "000000000000000000000001";
      for (unsigned i = 0; bits[i]; ++i)
        if (bits[i] == '1')
          input[i / 8] |= 1u << (7 - i % 8);
      n = 768;
      execute(0x20010000, 16, n);
      actual = *reinterpret_cast<std::uint32_t *>(output);
      expected = 0x00020003;
      constexpr std::int16_t row[] = {3, 2, 2, 1, -1, -2, -2, -3};
      for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x)
          failed |= reinterpret_cast<std::int16_t *>(output)[y * 16 + x] !=
                    (y < 8 && x < 8 ? row[x] : 0);
      for (unsigned i = 256; i < 384; ++i)
        failed |= reinterpret_cast<std::int16_t *>(output)[i] != 0;
    } else {
      for (auto &b : input)
        b = 0;
      input[0] = test == 4 ? 0x80 : 0x12;
      input[1] = 0x34;
      input[2] = 0x56;
      input[3] = 0x78;
      execute(test == 4 ? 0x30000000 : 0x40000000, 16, 0);
      actual = word(0x10002000);
      expected = test == 4 ? 0x10001 : 0x12345678;
    }
    failed |= actual != expected;
    text("IPU case=");
    hex(test);
    text(" actual=");
    hex(actual);
    text(" expected=");
    hex(expected);
    text("\r\n");
    text("IPU bytes=");
    hex(n);
    text(" data=");
    for (unsigned i = 0; i < n; ++i) {
      const char digits[] = "0123456789abcdef";
      *reinterpret_cast<volatile char *>(0x1000f180) = digits[output[i] >> 4];
      *reinterpret_cast<volatile char *>(0x1000f180) = digits[output[i] & 15];
    }
    text("\r\n");
  }
  auto check = [&](unsigned test, unsigned actual, unsigned expected) {
    failed |= actual != expected;
    text("IPU async=");
    hex(test);
    text(" actual=");
    hex(actual);
    text(" expected=");
    hex(expected);
    text("\r\n");
  };
  auto wait4 = [&] {
    unsigned limit = 1000000;
    while ((word(0x1000b400) & 0x100) && --limit)
      asm volatile("nop");
    return limit != 0;
  };
  reset();
  for (unsigned i = 0; i < 256; ++i)
    input[i] = i < 128 ? 0x11 : 0x22;
  word(0x1000b410, std::uintptr_t(input) & 0x1fffffff);
  word(0x1000b420, 16);
  word(0x1000b400, 0x101);
  unsigned limit = 1000000;
  while (word(0x1000b420) != 8 && --limit)
    asm volatile("nop");
  check(0, word(0x1000b420), 8); // A full input FIFO stalls the DMA.
  check(1, word(0x1000b400) & 0x100, 0x100);
  for (unsigned i = 0; i < 256; ++i)
    input[i] = i < 128 ? 0 : 0x33;
  word(0x10002000, 0x40000000);
  while (word(0x10002010) & 0x80000000)
    asm volatile("nop");
  check(2, word(0x10002000), 0x11111111); // Accepted bytes are owned by IPU.
  word(0x10002000, 0); // Open new FIFO credit; capture the modified suffix.
  check(3, wait4(), 1);
  word(0x10002000, 0x40000000);
  while (word(0x10002010) & 0x80000000)
    asm volatile("nop");
  check(4, word(0x10002000), 0x33333333);
  reset();
  for (unsigned i = 0; i < 384; ++i)
    input[i] = i < 256 ? 235 : 128;
  word(0x10002000, 0x70000001);
  word(0x1000b410, std::uintptr_t(input) & 0x1fffffff);
  word(0x1000b420, 24);
  word(0x1000b400, 0x101);
  check(5, wait4(), 1);
  limit = 1000000;
  while (!(word(0x10002010) & 0xf0) && --limit)
    asm volatile("nop");
  check(6, word(0x10002010) & 0x800000f0, 0x80000080);
  // DMA4 is finished while output backpressure keeps the command BUSY.
  word(0x1000b010, std::uintptr_t(output) & 0x1fffffff);
  word(0x1000b020, 56);
  word(0x1000b000, 0x100);
  limit = 1000000;
  while ((word(0x1000b000) & 0x100) && --limit)
    asm volatile("nop");
  check(7, word(0x1000b020), 0);
  check(8, *reinterpret_cast<std::uint32_t *>(output), 0x80ffffff);
  // Command completion is distinct from draining the final FIFO contents.
  check(11, word(0x10002010) & 0x800000f0, 0x00000080);
  word(0x1000b020, 8);
  word(0x1000b000, 0x100);
  limit = 1000000;
  while ((word(0x1000b000) & 0x100) && --limit)
    asm volatile("nop");
  check(12, word(0x1000b020), 0);
  reset();
  word(0x1000b010, std::uintptr_t(output) & 0x1fffffff);
  word(0x1000b020, 1);
  word(0x1000b000, 0x100);
  for (unsigned i = 0; i < 32; ++i)
    asm volatile("nop");
  check(9, word(0x1000b020), 1); // DMA3 cannot complete without device output.
  check(10, word(0x1000b000) & 0x100, 0x100);
  word(0x1000b000, 0);
  reset();
  text(failed ? "IPU suite FAIL\r\n" : "IPU suite PASS\r\n");
  return failed ? 1 : 0;
}
} // namespace ipu_cases
