#pragma once
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/static_mapping.hpp"
// Isolated snippets explicitly own the same default plan as the compiler.
// Product loading never uses this test convenience or repairs a missing plan.
struct TestMemoryView : ReEmotionMemoryViewV1 {
  reemotion::runtime::StaticMappingPlan plan =
      reemotion::runtime::default_static_mapping_plan();
  reemotion::runtime::MappingBinding binding{plan};
  TestMemoryView(uint8_t *ram = nullptr, uint8_t *spr = nullptr,
                 const ReEmotionProtectedRangeV0 *protection = nullptr,
                 uint32_t count = 0, uint32_t reserved = 0,
                 uint8_t *micro = nullptr, uint8_t *data = nullptr)
      : ReEmotionMemoryViewV1{ram,   spr,  protection, count, reserved,
                              micro, data, nullptr,    0} {
    mapping = &binding.state;
  }
  TestMemoryView(const TestMemoryView &other) : TestMemoryView() {
    *this = other;
  }
  TestMemoryView &operator=(const TestMemoryView &other) {
    static_cast<ReEmotionMemoryViewV1 &>(*this) = other;
    if (other.mapping == &other.binding.state) {
      binding.state.stage = other.binding.state.stage;
      mapping = &binding.state;
    }
    return *this;
  }
};
