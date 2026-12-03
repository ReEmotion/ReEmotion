#pragma once
#include <cstdint>
namespace vu_flags_fixture {
struct Case {
  const char *name;
  std::uint32_t expected;
};
inline constexpr std::uint32_t inputs[4] = {0x40000000, 0, 0xc0400000,
                                            0x3f800000};
// Literal observations are independent of the shared execution core. Each
// integer observation is stored zero-extended into all four output lanes.
inline constexpr Case cases[] = {{"CLIP_EARLY", 0},
                                 {"CLIP_LATE", 0x21},
                                 {"CLIP_HISTORY", 0x840},
                                 {"FCSET_EARLY", 0x840},
                                 {"FCSET_LATE", 0xabc},
                                 {"FCAND", 1},
                                 {"FCEQ", 1},
                                 {"FCOR", 1},
                                 {"FCGET", 0xabc},
                                 {"MAC_EARLY", 0},
                                 {"MAC_LATE", 0x24},
                                 {"FMAND", 0x20},
                                 {"FMEQ", 1},
                                 {"FMOR", 0x25},
                                 {"FSAND", 0xc3},
                                 {"FSEQ", 1},
                                 {"FSOR", 0x1c3},
                                 {"FSSET_EARLY", 0xc3},
                                 {"FSSET_PAIRED", 0x401},
                                 {"FCSET_PAIRED", 0x123},
                                 {"FLAG_BRANCH_BYPASS", 1}};
inline constexpr unsigned case_count = sizeof(cases) / sizeof(cases[0]);
} // namespace vu_flags_fixture
