#pragma once
#include <cstdint>
namespace vu_transfer_fixture {
struct Case {
  const char *name;
  std::uint32_t expected[4];
};
inline constexpr Case cases[] = {
    {"ROUNDTRIP", {0x3f800000, 0x40000000, 0x40400000, 0x40800000}},
    {"VF00", {0, 0, 0, 0x3f800000}},
    {"GPR_ZERO", {0, 0, 0, 0}},
    {"RAW_ALIAS", {0xff800001, 0x00000001, 0x7fc12345, 0x80000000}},
    {"BRANCH_WRITE", {0xff800001, 0x00000001, 0x7fc12345, 0x80000000}},
    {"BRANCH_READ", {0x3f800000, 0x40000000, 0x40400000, 0x40800000}},
    {"MICRO_RESULT", {0x40000000, 0x40800000, 0x40c00000, 0x41000000}},
    {"GPR_ZERO_DEST", {0, 0, 0, 0}},
    {"LQC_ZERO_DEST", {0, 0, 0, 0x3f800000}},
};
inline constexpr unsigned case_count = sizeof(cases) / sizeof(cases[0]);
} // namespace vu_transfer_fixture
