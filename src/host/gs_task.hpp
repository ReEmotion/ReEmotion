#pragma once

#include "reemotion/gs/gs.hpp"
#include "reemotion/support/coroutine/scheduler.hpp"
#include <chrono>
#include <optional>
#include <stop_token>

namespace reemotion::host::detail {
// Borrowed main-thread owners outlive the task. SDL, not Scheduler::run(),
// drives rounds and host waiting. GS failure belongs to Application.
inline support::coroutine::Task
graphics_task(support::coroutine::Scheduler &scheduler,
              gs::Transport &transport, gs::Core &core, std::stop_source &stop,
              std::optional<Error> &error) {
  while (!stop.stop_requested()) {
    auto pumped = transport.pump(core);
    if (!pumped) {
      if (!error) {
        error = pumped.error();
        error->code = std::make_error_code(std::errc::io_error);
      }
      stop.request_stop();
      transport.cancel();
      co_return;
    }
    if (!co_await scheduler.sleep(std::chrono::nanoseconds::zero()))
      co_return;
  }
}
} // namespace reemotion::host::detail
