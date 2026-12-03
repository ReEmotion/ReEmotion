#pragma once
#include <cstdint>
namespace vu_q_fixture {
struct Case {
  const char *name;
  std::uint32_t expected[4];
};
inline constexpr std::uint32_t inputs[3][4] = {
    {0x40c00000, 0x41000000, 0x41400000, 0xc0c00000},
    {0x40000000, 0x40800000, 0x41100000, 0x41800000},
    {0x3f800000, 0x40000000, 0x40400000, 0x40800000}};
// Literal expected bits are independent of the decoder/interpreter/native core.
inline constexpr Case cases[] = {
    {"ADDQ", {0x40800000, 0x40a00000, 0x40c00000, 0x40e00000}},
    {"SUBQ", {0xc0000000, 0xbf800000, 0, 0x3f800000}},
    {"MULQ", {0x40400000, 0x40c00000, 0x41100000, 0x41400000}},
    {"ADDAQ", {0x40800000, 0x40a00000, 0x40c00000, 0x40e00000}},
    {"SUBAQ", {0xc0000000, 0xbf800000, 0, 0x3f800000}},
    {"MULAQ", {0x40400000, 0x40c00000, 0x41100000, 0x41400000}},
    {"MADDAQ", {0x40c00000, 0x41400000, 0x41900000, 0x41c00000}},
    {"MADDQ", {0x41100000, 0x41900000, 0x41d80000, 0x42100000}},
    {"MSUBQ", {0x40400000, 0x40c00000, 0x41100000, 0x41400000}},
    {"MSUBAQ", {0, 0, 0, 0}},
    {"DIV_SELECTED", {0x40000000, 0x40800000, 0x40c00000, 0x41000000}},
    {"SQRT", {0x40400000, 0x40c00000, 0x41100000, 0x41400000}},
    {"RSQRT", {0x40400000, 0x40c00000, 0x41100000, 0x41400000}},
    {"EARLY_Q", {0x40400000, 0x40c00000, 0x41100000, 0x41400000}},
    {"WAITQ_PAIRED", {0x40400000, 0x40800000, 0x40a00000, 0x40c00000}},
    {"NEXT_DIV_PAIRED", {0x40000000, 0x40800000, 0x40c00000, 0x41000000}},
    {"NATURAL_DIV", {0x40000000, 0x40800000, 0x40c00000, 0x41000000}},
    {"NATURAL_RSQRT", {0x40400000, 0x40c00000, 0x41100000, 0x41400000}},
    {"MASK", {0x40000000, 0x40c00000, 0x40c00000, 0x41400000}},
    {"PAIR_OLD_VF", {0xc0400000, 0xc0c00000, 0xc1100000, 0xc1400000}}};
inline constexpr unsigned case_count = sizeof(cases) / sizeof(cases[0]);
} // namespace vu_q_fixture
