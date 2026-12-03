#pragma once
#include "cases.hpp"

namespace gs_cases {
// Group 0 retains all non-display cases in source order. The eight display
// groups start fresh and retain every step/history transition inside a case.
// Each display builder explicitly supplies its drawing state and source/depth
// bytes. No group depends on the preceding group's VRAM or field history.
inline constexpr U32 display_groups = 8;
inline constexpr U32 group_count = display_groups + 1;
inline constexpr U32 red_case = count - 1;
static_assert(cases[red_case].kind == Kind::Red);
inline constexpr U32 group_for(U32 index) {
  if (cases[index].kind != Kind::Scan)
    return 0;
  U32 ordinal = 0;
  for (U32 n = 0; n < index; ++n)
    ordinal += cases[n].kind == Kind::Scan;
  return 1 + ordinal % display_groups;
}
inline constexpr bool group_selected(U32 group, U32 index) {
  // Red is also a final-frame control in display groups, not extra coverage.
  return index == red_case || group_for(index) == group;
}
} // namespace gs_cases
