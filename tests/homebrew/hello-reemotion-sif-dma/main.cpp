#include <cstdint>
struct Descriptor {
  std::uint32_t source, destination, size, attributes;
};
static_assert(sizeof(Descriptor) == 16);
extern "C" {
int sif_set_dma(Descriptor *, int);
int isif_set_dma(Descriptor *, int);
int sif_dma_stat(int);
int isif_dma_stat(int);
void serial_puts(const char *);
void serial_hex32(const std::uint32_t *);
}
namespace {
alignas(16) std::uint32_t payload[8]{0x11223344, 0x55667788, 0x99aabbcc,
                                     0xddeeff00, 0x01234567, 0x89abcdef,
                                     0x76543210, 0xfedcba98};
unsigned failures;
void check(const char *name, std::uint32_t actual, std::uint32_t expected) {
  serial_puts(name);
  serial_puts(" actual=");
  serial_hex32(&actual);
  serial_puts(" expected=");
  serial_hex32(&expected);
  serial_puts(actual == expected ? " PASS\n" : " FAIL\n");
  failures += actual != expected;
}
} // namespace
extern "C" int serial_main() {
  const auto source = reinterpret_cast<std::uint32_t>(payload);
  Descriptor batch[2]{{source | 0xa0000000u, 0x1200, 20, 0},
                      {source | 0x20000000u, 0x1400, 7, 0x44}};
  const auto first = sif_set_dma(batch, 2);
  check("sif.first.accepted", first > 0, 1);
  check("sif.first.complete", sif_dma_stat(first), 0xffffffff);
  const auto second = isif_set_dma(batch, 2);
  check("sif.second.distinct", second > first, 1);
  check("sif.second.complete", isif_dma_stat(second), 0xffffffff);
  auto *scratchpad = reinterpret_cast<volatile std::uint32_t *>(0x70000000);
  for (unsigned i = 0; i < 4; ++i)
    scratchpad[i] = payload[i];
  Descriptor spr{0x70000000, 0x1800, 16, 2};
  const auto third = sif_set_dma(&spr, 1);
  check("sif.scratchpad.accepted", third > second, 1);
  check("sif.scratchpad.complete", sif_dma_stat(third), 0xffffffff);
  check("sif.unknown.complete", sif_dma_stat(0x76543210), 0xffffffff);
  check("sif.empty.notqueued", sif_set_dma(batch, 0), 0);
  check("sif.oversized.notqueued", sif_set_dma(batch, 33), 0);
  check("sif.channel.complete",
        *reinterpret_cast<volatile std::uint32_t *>(0x1000e010) & 0x40, 0x40);
  check("sif.channel.idle",
        *reinterpret_cast<volatile std::uint32_t *>(0x1000c400) & 0x100, 0);
  check("sif.peer.notfabricated",
        *reinterpret_cast<volatile std::uint32_t *>(0x1000f230), 0);
  check("sif.failures", failures, 0);
  return failures;
}
