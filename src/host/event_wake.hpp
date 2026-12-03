#pragma once

#include <SDL.h>
#include <atomic>

namespace reemotion::host::detail {
// Main owns registration/rounds and outlives every notifier. Queue/stop state,
// not this hint, is authoritative. A full/filtered SDL queue keeps its bounded
// timeout fallback. Reset before checking work, never while draining events.
class EventWake {
  Uint32 type_{};
  mutable std::atomic<bool> pending_{};

public:
  bool initialize() noexcept {
    type_ = SDL_RegisterEvents(1);
    return type_ != Uint32(-1);
  }
  void begin_round() noexcept { pending_.store(false); }
  void notify() const noexcept {
    if (pending_.exchange(true))
      return;
    SDL_Event event{};
    event.type = type_;
    if (SDL_PushEvent(&event) != 1)
      pending_.store(false);
  }
};
} // namespace reemotion::host::detail
