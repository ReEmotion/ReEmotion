#include "reemotion/support/memory_hash.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <doctest/doctest.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#if defined(__aarch64__) && defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

namespace {
using namespace reemotion;
struct GuardedMemory {
  std::size_t page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  void *base =
      ::mmap(nullptr, page * 4, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ~GuardedMemory() {
    if (base != MAP_FAILED)
      ::munmap(base, page * 4);
  }
};
} // namespace

TEST_CASE("Memory hashing selects only supported AES instructions") {
  bool aes = false;
#if defined(__x86_64__)
  aes = __builtin_cpu_supports("aes");
#elif defined(__aarch64__) && defined(__linux__)
  aes = ::getauxval(AT_HWCAP) & HWCAP_AES;
#endif
  CHECK((support::memory_hash_backend() ==
         support::MemoryHashBackend::gxhash128) == aes);
}

TEST_CASE(
    "Memory hash matches upstream GxHash 4 vectors across lane boundaries") {
  REQUIRE(support::memory_hash_backend() ==
          support::MemoryHashBackend::gxhash128);
  // Seed-zero low64 vectors from ogxd/gxhash 4.0.0 (MIT), also retained by the
  // C++ port's golden.hpp. Input byte i is (31*i + 7) modulo 256.
  const std::array<std::pair<std::uint32_t, std::uint64_t>, 22> vectors{{
      {0, 0x9e2a74d6323c1e7e},    {1, 0xbd1d4a1906c5d74a},
      {7, 0x7b52fc7f0b725c24},    {15, 0x102cac080b0aaa2f},
      {16, 0xe15d40b9c011ade5},   {17, 0x40791975698e21b9},
      {31, 0xf6b8d10583aff73d},   {32, 0xb5537031f3aac5e6},
      {33, 0x9b0f0e8ff1f2a1e3},   {48, 0xca85ec03c3b4c895},
      {49, 0xaf2aafa09a85e34d},   {64, 0x4ead24efb9175e7f},
      {65, 0xc15aa42eb759647e},   {96, 0x5445b21eb455d334},
      {97, 0x9a158f9c19c009d8},   {128, 0x1171957e32035f02},
      {129, 0xbe4a24e6191efca2},  {256, 0x34b670299cd81782},
      {257, 0x30f5d0e8c1a96b51},  {1024, 0x104643c594a0e8af},
      {1025, 0xa6f201c56698e466}, {4242, 0x5417103f34a4621a},
  }};
  std::array<std::byte, 4242 + 63> data{};
  for (std::uint32_t alignment = 0; alignment < 64; ++alignment) {
    for (std::uint32_t i = 0; i < 4242; ++i)
      data[alignment + i] = std::byte((i * 31 + 7) & 255);
    for (auto [length, expected] : vectors) {
      CAPTURE(alignment);
      CAPTURE(length);
      const auto bytes = std::span(data).subspan(alignment, length);
      const auto hash = support::memory_hash(bytes);
      CHECK(hash.low64 == expected);
    }
  }
  CHECK(support::memory_hash({}) ==
        support::memory_hash(std::span(data).first(0)));
  // Independent full128-bit upstream vector retained by the supplied port.
  std::array<std::byte, 11 + 63> greeting{};
  for (std::uint32_t alignment = 0; alignment < 64; ++alignment) {
    std::memcpy(greeting.data() + alignment, "Hello World", 11);
    const auto hash =
        support::memory_hash(std::span(greeting).subspan(alignment, 11));
    CHECK(hash.low64 == 0xaa07094dea48fd62);
    CHECK(hash.high64 == 0xc270913193acccf4);
    auto changed = hash;
    changed.high64 ^= 1;
    CHECK(changed != hash);
    changed = hash;
    changed.low64 ^= 1;
    CHECK(changed != hash);
  }
}

TEST_CASE("Memory hashing stays inside guarded and short source spans") {
  REQUIRE(support::memory_hash_backend() ==
          support::MemoryHashBackend::gxhash128);
  GuardedMemory memory;
  REQUIRE(memory.base != MAP_FAILED);
  auto *data = static_cast<std::byte *>(memory.base) + memory.page;
  const auto size = memory.page * 2;
  REQUIRE(::mprotect(data, size, PROT_READ | PROT_WRITE) == 0);
  for (std::size_t i = 0; i < size; ++i)
    data[i] = std::byte((i * 19 + 3) & 255);
  std::vector<std::uint32_t> lengths;
  for (std::uint32_t i = 0; i <= 129; ++i)
    lengths.push_back(i);
  for (auto i : {255u, 256u, 257u, 511u, 512u, 513u, 1024u, 1025u, 2048u, 2049u,
                 4095u, 4096u, 4097u, 8192u})
    if (i <= size)
      lengths.push_back(i);
  for (auto length : lengths) {
    for (auto *source : {data, data + size - length}) {
      CAPTURE(length);
      CAPTURE(source == data);
      const auto bytes = std::span(source, length);
      std::vector<std::byte> copy(length + 32, std::byte{42});
      std::copy(bytes.begin(), bytes.end(), copy.begin() + 16);
      const auto copied = std::span(copy).subspan(16, length);
      const auto hash = support::memory_hash(bytes);
      CHECK(hash == support::memory_hash(copied));
      copy[15] = std::byte{137};
      copy[16 + length] = std::byte{137};
      CHECK(hash == support::memory_hash(copied));
      if (length) {
        copy[16 + length / 2] ^= std::byte{1};
        CHECK(hash != support::memory_hash(copied));
      }
    }
  }
}
