#pragma once
#include "../homebrew/homebrew-vu0/arithmetic/cases.hpp"
#include "reemotion/interpreter/vu_interpreter.hpp"
#include <array>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>

namespace vu_test {
using Memory = std::array<std::byte, 4096>;
inline Memory micro(const char *variable) {
  const auto *path = std::getenv(variable);
  REQUIRE(path);
  std::ifstream input(path, std::ios::binary);
  REQUIRE(input.good());
  Memory bytes{};
  input.read(reinterpret_cast<char *>(bytes.data()), bytes.size());
  REQUIRE(input.gcount() > 0);
  REQUIRE(input.gcount() <= 4096);
  return bytes;
}
inline void word(Memory &bytes, unsigned at, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    bytes[at + i] = std::byte(value >> (8 * i));
}
inline std::uint32_t word(const Memory &bytes, unsigned at) {
  std::uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i)
    value |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8 * i);
  return value;
}
inline void pair(Memory &bytes, unsigned at, std::uint32_t lower = 0x8000033c,
                 std::uint32_t upper = 0x2ff) {
  word(bytes, at, lower);
  word(bytes, at + 4, upper);
}
inline Memory inputs() {
  Memory data{};
  for (unsigned q = 0; q < 3; ++q)
    for (unsigned c = 0; c < 4; ++c)
      word(data, q * 16 + c * 4, vu_fixture::inputs[q][c]);
  return data;
}
inline void check_results(const Memory &data) {
  for (unsigned q = 0; q < std::size(vu_fixture::cases); ++q) {
    INFO(vu_fixture::cases[q].name);
    for (unsigned c = 0; c < 4; ++c)
      CHECK(word(data, (16 + q) * 16 + c * 4) ==
            vu_fixture::cases[q].expected[c]);
  }
}
inline auto run(const Memory &micro, Memory &data, ReEmotionVuStateV7 &state,
                std::uint64_t limit = 0) {
  return reemotion::interpreter::vu::execute(micro, data, state, {limit});
}
} // namespace vu_test
