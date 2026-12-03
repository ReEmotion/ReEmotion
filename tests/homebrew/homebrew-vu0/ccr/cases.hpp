#pragma once
#include <cstdint>
namespace vu_ccr_fixture {
struct Scalar {
  const char *name;
  std::uint32_t expected;
};
inline constexpr Scalar scalar[] = {
    {"VI_ZERO", 0},
    {"VI1", 0xffff},
    {"VI15", 0x8001},
    {"STATUS_STICKY", 0xfc0},
    {"MAC_READONLY", 0},
    {"CLIP", 0xffffff},
    {"R", 0x2a1234},
    {"I_RAW", 0xff800001},
    {"Q_RAW", 0x7fc12345},
    {"CMSAR0", 2},
    {"FBRST", 0},
    {"VPU_STAT", 0},
    {"TPC", 19},
    {"VI1_AFTER", 0xffff},
    {"VI15_AFTER", 0x8001},
    {"STATUS_AFTER", 0xfc0},
};
struct Vector {
  const char *name;
  std::uint32_t expected[4];
};
inline constexpr Vector vector[] = {
    {"MFIR1", {0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff}},
    {"MFIR15", {0xffff8001, 0xffff8001, 0xffff8001, 0xffff8001}},
    {"RGET", {0x3faa1234, 0x3faa1234, 0x3faa1234, 0x3faa1234}},
};
} // namespace vu_ccr_fixture
