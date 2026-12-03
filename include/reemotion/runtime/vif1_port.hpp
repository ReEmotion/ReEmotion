#pragma once
#include "reemotion/runtime/ee_vif.hpp"
#include <array>

namespace reemotion::runtime {
// EE-owned observations copied from the worker, never shared VU backing.
struct Vif1Observation {
  std::array<std::uint32_t, 24> registers{};
  ReEmotionVuVifInputs inputs{};
  std::uint64_t starts{}, retired{}, native_blocks{}, interpreted_blocks{};
  bool busy{}, pending{};
};
struct Vif1InputProgress {
  std::uint32_t status{}, consumed{};
  bool complete{}, stalled{};
};
// Borrowed C++ device capability, not a guest/package ABI. Calls belong to the
// EE owner; only the session stop operation is cross-thread. Input is copied
// before success. The observation pointer belongs exclusively to the EE owner.
struct Vif1Port {
  void *owner{};
  std::uint32_t (*input)(void *, std::span<const std::byte>, bool fifo,
                         std::uint64_t cost, std::uint64_t &sequence){};
  std::uint32_t (*progress)(void *, std::uint64_t, Vif1InputProgress &){};
  std::uint32_t (*read)(void *, std::uint32_t, std::uint32_t &){};
  std::uint32_t (*write)(void *, std::uint32_t, std::uint32_t){};
  std::uint32_t (*memory_read)(void *, std::uint32_t, std::uint32_t,
                               unsigned __int128 &){};
  std::uint32_t (*memory_write)(void *, std::uint32_t, std::uint32_t,
                                std::uint64_t, std::uint64_t){};
  std::uint32_t (*poll)(void *, std::uint64_t cost){};
  std::uint32_t (*reset_vu)(void *){};
  std::uint32_t (*discard_input)(void *, Vif1InputProgress &){};
  std::uint32_t (*synchronize)(void *){};
  const Vif1Observation &(*observation)(void *){};
};
} // namespace reemotion::runtime
