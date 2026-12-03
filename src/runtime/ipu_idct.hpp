#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace reemotion::runtime::detail {
// Exact factorization of the project's rounded integer cosine basis. No
// intermediate rounding: paired outputs share their even/odd sums.
template <class Wide, class Input>
inline void ipu_idct_line(const Input *input, unsigned stride, Wide *output) {
  const Wide x0 = input[0], x1 = input[stride], x2 = input[2 * stride],
             x3 = input[3 * stride], x4 = input[4 * stride],
             x5 = input[5 * stride], x6 = input[6 * stride],
             x7 = input[7 * stride];
  const Wide a = 5793 * (x0 + x4), b = 5793 * (x0 - x4);
  const Wide c = 7568 * x2 + 3135 * x6, d = 3135 * x2 - 7568 * x6;
  const Wide e0 = a + c, e1 = b + d, e2 = b - d, e3 = a - c;
  const Wide o0 = 8035 * x1 + 6811 * x3 + 4551 * x5 + 1598 * x7;
  const Wide o1 = 6811 * x1 - 1598 * x3 - 8035 * x5 - 4551 * x7;
  const Wide o2 = 4551 * x1 - 8035 * x3 + 1598 * x5 + 6811 * x7;
  const Wide o3 = 1598 * x1 - 4551 * x3 + 6811 * x5 - 8035 * x7;
  output[0] = e0 + o0;
  output[7] = e0 - o0;
  output[1] = e1 + o1;
  output[6] = e1 - o1;
  output[2] = e2 + o2;
  output[5] = e2 - o2;
  output[3] = e3 + o3;
  output[4] = e3 - o3;
}

inline void ipu_idct(std::array<std::int16_t, 64> &block) {
  if (std::all_of(block.begin() + 1, block.end(),
                  [](auto v) { return v == 0; })) {
    block.fill((int(block[0]) + 4) >> 3);
    return;
  }
  // Each basis column's absolute coefficient sum is43284. All first-pass
  // intermediates fit signed32 bits even for arbitrary signed16 input.
  static_assert(INT64_C(43284) * 32768 < INT32_MAX);
  std::int32_t rows[64];
  for (unsigned y = 0; y < 8; ++y)
    ipu_idct_line(block.data() + y * 8, 1, rows + y * 8);
  for (unsigned x = 0; x < 8; ++x) {
    std::int64_t column[8];
    ipu_idct_line(rows + x, 8, column);
    for (unsigned y = 0; y < 8; ++y)
      block[y * 8 + x] = std::clamp<std::int64_t>(
          (column[y] + (INT64_C(1) << 27)) >> 28, -32768, 32767);
  }
}
} // namespace reemotion::runtime::detail
