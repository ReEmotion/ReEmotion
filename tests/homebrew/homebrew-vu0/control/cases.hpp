#pragma once
#include <cstdint>
namespace vu_control_fixture {
struct Case {
  const char *name;
  std::uint32_t marker, slot;
};
inline constexpr Case cases[] = {
    {"b_taken", 7u, 1u},
    {"ibeq_taken", 7u, 1u},
    {"ibeq_not_taken", 100u, 1u},
    {"ibne_taken", 7u, 1u},
    {"ibne_not_taken", 100u, 1u},
    {"ibltz_taken", 7u, 1u},
    {"ibltz_not_taken", 100u, 1u},
    {"ibgtz_taken", 7u, 1u},
    {"ibgtz_not_taken", 100u, 1u},
    {"iblez_taken", 7u, 1u},
    {"iblez_not_taken", 100u, 1u},
    {"ibgez_taken", 7u, 1u},
    {"ibgez_not_taken", 100u, 1u},
    {"loop", 3u, 3u},
    {"bal", 7u, 2u},
    {"jr", 7u, 1u},
    {"jalr_same_register", 7u, 3u},
    {"vi_adjacent_old", 7u, 1u},
    {"vi_four_step_window", 7u, 1u},
    {"vi_source_wait", 100u, 1u},
};
inline constexpr unsigned case_count = sizeof(cases) / sizeof(cases[0]);
} // namespace vu_control_fixture
