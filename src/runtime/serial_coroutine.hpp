#pragma once
#include "execution_control_internal.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/coroutine/channel.hpp"

namespace reemotion::runtime::detail {
using SerialOutcome = Result<SerialResult, SerialError>;
using SerialOutput = std::optional<SerialOutcome>;
using RuntimeScheduler = support::coroutine::Scheduler;
using RuntimeTask = support::coroutine::Task;
struct ChildExecution {
  SerialOutput result;
  bool finished{};
  support::coroutine::SpscChannel<bool, 2> completion;
};
// Frame parameter: completion is published only after body locals have been
// released, including an accepted task discarded before its first resume.
struct SerialCompletion {
  SerialOutput *output;
  RuntimeScheduler *scheduler;
  std::stop_token stop;
  ChildExecution *child{};
  SerialCompletion(SerialOutput &out, RuntimeScheduler &s,
                   std::stop_token token, ChildExecution *c = nullptr)
      : output(&out), scheduler(&s), stop(token), child(c) {}
  SerialCompletion(SerialCompletion &&other) noexcept
      : output(std::exchange(other.output, nullptr)),
        scheduler(other.scheduler), stop(other.stop), child(other.child) {}
  SerialCompletion(const SerialCompletion &) = delete;
  ~SerialCompletion() {
    if (!output)
      return;
    if (!*output)
      output->emplace(failure(
          SerialError{stop.stop_requested() || scheduler->stop_requested()
                          ? SerialErrorKind::stopped
                          : SerialErrorKind::execution,
                      "Runtime execution task did not start or complete"}));
    if (child) {
      child->finished = true;
      auto endpoint = child->completion.sender(*scheduler);
      if (!endpoint)
        std::abort();
      (void)endpoint->try_send(true);
    }
  }
  void set(SerialOutcome value) { output->emplace(std::move(value)); }
};
struct ExecutionClock {
  ClockSource &source;
  EeThreads *threads{};
  ClockWaitResult result = ClockWaitResult::ready;
  ExecutionControl *control{};
  std::uint64_t paused_ns{}, pause_begin{};
  bool frozen{};
  Result<std::uint64_t> now() {
    auto raw = source.now();
    if (!raw)
      return failure(raw.error());
    return (frozen ? pause_begin : *raw) - paused_ns;
  }
  Result<void> freeze(bool pause) {
    if (frozen == pause)
      return {};
    auto raw = source.now();
    if (!raw)
      return failure(raw.error());
    if (pause)
      pause_begin = *raw;
    else
      paused_ns += *raw - pause_begin;
    frozen = pause;
    return {};
  }
  static bool checkpoint(void *p) {
    auto &s = *static_cast<ExecutionClock *>(p);
    if (s.control && s.control->pause_requested() && s.threads &&
        s.threads->cooperative_running()) {
      s.threads->wait_runtime({EeRuntimeWaitKind::pause, 0});
      return s.result == ClockWaitResult::ready;
    }
    return true;
  }
  ClockSourceHost binding() {
    return {this,
            [](void *p) {
              auto value = static_cast<ExecutionClock *>(p)->now();
              return value ? *value : UINT64_MAX;
            },
            [](void *p, std::uint64_t deadline) {
              auto &s = *static_cast<ExecutionClock *>(p);
              if (s.threads && s.threads->cooperative_running()) {
                s.threads->wait_runtime({EeRuntimeWaitKind::time, deadline});
                return s.result;
              }
              if (deadline > INT64_MAX - s.paused_ns)
                return ClockWaitResult::failed;
              return s.source.wait_until(deadline + s.paused_ns);
            },
            [](void *p) { static_cast<ExecutionClock *>(p)->source.cancel(); }};
  }
};
} // namespace reemotion::runtime::detail
