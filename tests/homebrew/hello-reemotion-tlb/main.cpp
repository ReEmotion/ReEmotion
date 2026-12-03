#include <cstdint>
extern "C" void tlb_initialize();
namespace {
void character(char c) {
  while ((*reinterpret_cast<volatile const std::uint32_t *>(0x1000f130) &
          0xf000) == 0x8000) {
  }
  *reinterpret_cast<volatile std::uint8_t *>(0x1000f180) = c;
}
void text(const char *s) {
  while (*s)
    character(*s++);
}
void hex(std::uint32_t bits) {
  const char digits[] = "0123456789abcdef";
  for (int shift = 28; shift >= 0; shift -= 4)
    character(digits[(bits >> shift) & 15]);
}
unsigned check(const char *name, std::uint32_t actual, std::uint32_t expected) {
  text(name);
  text(" actual=");
  hex(actual);
  text(" expected=");
  hex(expected);
  text(actual == expected ? " PASS\r\n" : " FAIL\r\n");
  return actual != expected;
}
} // namespace
extern "C" int serial_main() {
  *reinterpret_cast<volatile std::uint32_t *>(0x00180000) = 0x12345678;
  tlb_initialize();
  unsigned failed =
      check("even", *reinterpret_cast<volatile std::uint32_t *>(0x40000000),
            0x12345678);
  *reinterpret_cast<volatile std::uint32_t *>(0x40001000) = 0x89abcdef;
  failed +=
      check("odd", *reinterpret_cast<volatile std::uint32_t *>(0x00181000),
            0x89abcdef);
  *reinterpret_cast<volatile std::uint32_t *>(0x40002000) = 0x76543210;
  failed +=
      check("second", *reinterpret_cast<volatile std::uint32_t *>(0x00182000),
            0x76543210);
  *reinterpret_cast<volatile std::uint32_t *>(0x50000000) = 0x10203040;
  failed += check("scratchpad",
                  *reinterpret_cast<volatile std::uint32_t *>(0x70000000),
                  0x10203040);
  *reinterpret_cast<volatile std::uint8_t *>(0x60000180) = '!';
  text(" MMIO PASS\r\n");
  return failed;
}
