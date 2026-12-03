#include "reemotion/host/application.hpp"
#include <SDL_scancode.h>

namespace reemotion::host {
runtime::PadInput keyboard_pad(const InputSnapshot &input) noexcept {
  runtime::PadInput pad;
  pad.connected = true;
  pad.press_counts = input.pad_press_counts;
  pad.reset_generation = input.input_reset_generation;
  if (!input.focused)
    return pad;
  using runtime::PadButton;
  const auto bind = [&](SDL_Scancode key, PadButton button) {
    if (input.keys[key])
      pad.pressed |= static_cast<std::uint16_t>(button);
  };
  bind(SDL_SCANCODE_BACKSPACE, PadButton::select);
  bind(SDL_SCANCODE_C, PadButton::l3);
  bind(SDL_SCANCODE_V, PadButton::r3);
  bind(SDL_SCANCODE_RETURN, PadButton::start);
  bind(SDL_SCANCODE_UP, PadButton::up);
  bind(SDL_SCANCODE_RIGHT, PadButton::right);
  bind(SDL_SCANCODE_DOWN, PadButton::down);
  bind(SDL_SCANCODE_LEFT, PadButton::left);
  bind(SDL_SCANCODE_1, PadButton::l2);
  bind(SDL_SCANCODE_2, PadButton::r2);
  bind(SDL_SCANCODE_Q, PadButton::l1);
  bind(SDL_SCANCODE_W, PadButton::r1);
  bind(SDL_SCANCODE_S, PadButton::triangle);
  bind(SDL_SCANCODE_X, PadButton::circle);
  bind(SDL_SCANCODE_Z, PadButton::cross);
  bind(SDL_SCANCODE_A, PadButton::square);
  return pad;
}
} // namespace reemotion::host
