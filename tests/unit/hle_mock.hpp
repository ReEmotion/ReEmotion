#pragma once
#include "reemotion/runtime/hle_abi.h"
struct ReEmotionHleMachine {
  unsigned calls{}, action{}, progress{1}, flags{1}, defect{};
  uint32_t selector{}, code20{}, pc{}, control{};
  uint64_t target{}, token{}, argument{}, return_bits{0xffffffffffffffffULL};
  ReEmotionEeContextV1 *observed{};
  uint64_t *sequence{};
  uint64_t callback_calls{};
};
