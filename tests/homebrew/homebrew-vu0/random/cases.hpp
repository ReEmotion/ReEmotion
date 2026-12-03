#pragma once
#include <cstdint>
namespace vu_random_fixture {
struct Case {
  const char *name;
  std::uint32_t expected[4];
};
inline constexpr std::uint32_t inputs[] = {0xff800001, 0x7fc00000, 0x00800010,
                                           0x00400000};
inline constexpr Case cases[] = {
    {"zero_seed", {0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000}},
    {"raw_init", {0x3f800001, 0x3f800001, 0x3f800001, 0x3f800001}},
    {"next_two", {0x3f800002, 0x3f800002, 0x3f800002, 0x3f800002}},
    {"next_four", {0x3f800004, 0x3f800004, 0x3f800004, 0x3f800004}},
    {"xor_mantissa", {0x3f800014, 0x3f800014, 0x3f800014, 0x3f800014}},
    {"tap_four", {0x3f800029, 0x3f800029, 0x3f800029, 0x3f800029}},
    {"high_seed", {0x3fc00000, 0x3fc00000, 0x3fc00000, 0x3fc00000}},
    {"tap_twenty_two", {0x3f800001, 0x3f800001, 0x3f800001, 0x3f800001}},
    {"discard_vf00", {0x3f800002, 0x3f800002, 0x3f800002, 0x3f800002}},
    {"empty_mask", {0x3f800004, 0x3f800004, 0x3f800004, 0x3f800004}},
    {"upper_priority", {0x00000000, 0x00000000, 0x00000000, 0x3f800000}},
    {"priority_advances", {0x3f800008, 0x3f800008, 0x3f800008, 0x3f800008}},
    {"masked_copy", {0x3f800008, 0x00000000, 0x3f800008, 0x3f800000}},
    {"init_old_source", {0x3f800001, 0x3f800001, 0x3f800001, 0x3f800001}},
    {"xor_old_source", {0x3f800011, 0x3f800011, 0x3f800011, 0x3f800011}},
    {"zero_next", {0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000}},
    {"xor_constant", {0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000}},
    {"exponent_ignored", {0x3fc00000, 0x3fc00000, 0x3fc00000, 0x3fc00000}},
};
inline constexpr unsigned case_count = sizeof(cases) / sizeof(cases[0]);
} // namespace vu_random_fixture
