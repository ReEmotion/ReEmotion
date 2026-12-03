#pragma once

#include "reemotion/gs/gs.hpp"
#include "reemotion/host/window_options.hpp"
#include "reemotion/runtime/audio.hpp"
#include "reemotion/runtime/execution_control.hpp"
#include "reemotion/runtime/pad_input.hpp"
#include "reemotion/support/coroutine/scheduler.hpp"
#include "reemotion/support/result.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <stop_token>

namespace reemotion::host {
inline constexpr std::size_t keyboard_scancode_count = 512;
struct InputSnapshot {
  // SDL2 scancode indices; published through the existing atomic snapshot.
  std::array<bool, keyboard_scancode_count> keys{};
  std::uint32_t mouse_buttons{};
  std::int32_t mouse_x{}, mouse_y{};
  std::uint32_t width{}, height{};
  bool focused{};
  std::array<std::uint32_t, 16> pad_press_counts{};
  std::uint32_t input_reset_generation{};
};
// One virtual keyboard controller. Z/X/A/S = cross/circle/square/triangle;
// arrows, Return/Backspace, Q/W, 1/2 and C/V supply the remaining buttons.
[[nodiscard]] runtime::PadInput keyboard_pad(const InputSnapshot &) noexcept;
class Application;
struct ExecutionContext {
  std::stop_token stop;
  const Application &application;
  // Borrowed execution-owner scheduler, alive until startup and all accepted
  // Runtime tasks have drained. Drive calls remain owned by Application.
  support::coroutine::Scheduler &scheduler;
  // Only the execution owner consumes this mailbox.
  [[nodiscard]] InputSnapshot input() const noexcept;
  // Same consumer/publication as input(); unchanged publications reuse the
  // owner-local mapping, while every call checks for fresh SDL input.
  [[nodiscard]] runtime::PadInput pad_input() const noexcept;
};
struct ExecutionTask {
  void *owner{};
  void (*execute)(void *, const ExecutionContext &){};
};

// Create, run and destroy on the process main thread. One execution worker owns
// EE/IOP/SIF. Only request_stop() may be called from arbitrary threads;
// callbacks must return after cooperative cancellation before run() returns.
class Application {
  friend struct ExecutionContext;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit Application(std::unique_ptr<Impl>);

public:
  ~Application();
  Application(const Application &) = delete;
  Application &operator=(const Application &) = delete;
  [[nodiscard]] static Result<std::unique_ptr<Application>>
  create(const WindowOptions &);
  // With no task, run a window/input shell until closed. Completion of startup
  // and all posted Runtime tasks also ends the loop. SDL resources remain alive
  // until the worker is joined.
  // SDL drives the host loop and polls the GS coroutine once per iteration.
  // The worker posts a startup coroutine to its own Scheduler and drives it
  // with run_until_complete(), including Runtime tasks posted through context.
  [[nodiscard]] Result<void> run(ExecutionTask = {});
  // Main-thread view; execution tasks use ExecutionContext::input().
  [[nodiscard]] InputSnapshot input() const;
  void request_stop() const noexcept;
  // Requests/queries are cross-thread; bind only on the main thread before
  // run(). A borrowed control outlives the joined execution and UI loop.
  [[nodiscard]] Result<void>
  bind_execution_control(runtime::ExecutionControl &);
  runtime::ExecutionControl &execution_control() const noexcept;
  void set_paused(bool) const noexcept;
  bool pause_requested() const noexcept;
  bool paused() const noexcept;
  std::shared_ptr<runtime::AudioBuffer> enable_audio();
  [[nodiscard]] Result<gs::Port> enable_graphics();
};
} // namespace reemotion::host
