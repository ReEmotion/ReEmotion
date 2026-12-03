#include "reemotion/runtime/ee_clock.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <chrono>

#include <algorithm>
#include <atomic>
#include <etl/vector.h>
#include <limits>

namespace reemotion::runtime {
namespace {
using Wide = unsigned __int128;
constexpr std::uint64_t nanoseconds_per_second = 1000000000;
constexpr auto maximum_time =
    static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
Result<void, EeClockError> fail(EeClockErrorKind kind, const char *message) {
  return failure(EeClockError{kind, message});
}
} // namespace

struct EeClock::Impl {
  EeClockOptions options;
  // create accepts only cost scales1 and8. Keep the exact power-of-two
  // conversion explicit; a runtime integer divide is on every MMIO poll.
  unsigned cost_shift{};
  EeClockHost host;
  etl::vector<EeClockTask, EeClock::task_capacity> tasks;
  bool sealed{}, advancing{};
  EeClockStats counters;
  std::atomic<bool> stopped{false};
  std::unique_ptr<ClockSource> source;
  std::uint64_t anchor_time{}, anchor_interval{}, last_time{};
  void *checkpoint_owner{};
  bool (*checkpoint)(void *){};
  bool execution_bound{};
  std::uint64_t execution_refill_time{}, execution_remainder{},
      execution_authorized{};
  Wide tick_span{}, next_tick{};
  Wide synchronized_task_boundary = Wide(UINT64_MAX) + 1;
  mutable bool observation_ready{};
  std::uint64_t observation_until{};
  bool observation_supported = true;
  std::uint64_t observation_generation{};
  void *intc_observer_owner{};
  bool (*intc_observer)(void *, std::uint64_t){};
  Wide observed_boundary() const {
    auto boundary = std::min(next_tick, synchronized_task_boundary);
    if (execution_bound && options.pace)
      boundary = std::min(boundary, Wide(execution_authorized));
    return boundary;
  }

  profiling::RuntimeCounters profile;
#if REEMOTION_ENABLE_PROFILING
  std::uint64_t pacing_work_begin{};
#endif
  ~Impl() {
#if REEMOTION_ENABLE_PROFILING
    const auto snapshot = profile.take();
    profiling::publish(snapshot);

#endif
  }

  Wide elapsed(Wide interval) const {
    return Wide(interval) * nanoseconds_per_second *
           options.refresh_denominator / options.refresh_numerator;
  }
  Result<std::uint64_t, EeClockError> observe() {
    const auto now = host.now(host.opaque);
    if (now > maximum_time || now < last_time)
      return failure(EeClockError{EeClockErrorKind::host_time,
                                  "EE clock host time is out of range or moved "
                                  "backwards"});
    last_time = now;
    return now;
  }
};

EeClock::EeClock(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
EeClock::~EeClock() = default;
bool EeClock::set_execution_checkpoint(void *owner,
                                       bool (*callback)(void *)) noexcept {
  if (impl_->sealed || impl_->execution_bound || impl_->checkpoint || !callback)
    return false;
  impl_->checkpoint_owner = owner;
  impl_->checkpoint = callback;
  return true;
}

Result<std::unique_ptr<EeClock>, EeClockError>
EeClock::create(const EeClockOptions &options, const EeClockHost *host) {
  const Wide span = Wide(ee_clock_hz) * options.refresh_denominator *
                    options.cost_units_per_tick;
  if (!options.refresh_numerator || !options.refresh_denominator ||
      !options.late_interval_limit ||
      (options.cost_units_per_tick != 1 && options.cost_units_per_tick != 8) ||
      !options.minimum_execution_ticks ||
      Wide(options.minimum_execution_ticks) * options.cost_units_per_tick >
          UINT64_MAX ||
      span < options.refresh_numerator ||
      Wide(nanoseconds_per_second) * options.refresh_denominator <
          options.refresh_numerator)
    return failure(
        EeClockError{EeClockErrorKind::invalid_options,
                     "EE clock requires a positive rational refresh "
                     "rate, at least one tick and one nanosecond per interval "
                     "and a positive lateness limit"});
  if (host && (!host->now || !host->wait_until || !host->cancel))
    return failure(
        EeClockError{EeClockErrorKind::invalid_options,
                     "EE clock host binding requires now, wait_until "
                     "and cancel callbacks"});
  auto impl = std::make_unique<Impl>();
  if (!host) {
    auto source = ClockSource::create();
    if (!source)
      return failure(
          EeClockError{EeClockErrorKind::host_time, source.error().message});
    impl->source = std::move(*source);
  }
  impl->options = options;
  impl->cost_shift = options.cost_units_per_tick == 8 ? 3 : 0;
  impl->tick_span = span;
  impl->next_tick = span / options.refresh_numerator;
  impl->host = host ? *host : impl->source->binding();
  auto now = impl->observe();
  if (!now)
    return failure(now.error());
  impl->anchor_time = *now;
  impl->execution_refill_time = *now;
#if REEMOTION_ENABLE_PROFILING
  impl->pacing_work_begin = *now;
#endif
  return std::unique_ptr<EeClock>(new EeClock(std::move(impl)));
}

Result<void, EeClockError> EeClock::register_task(const EeClockTask &task) {
  auto &s = *impl_;
  if (s.sealed || s.stopped.load(std::memory_order_acquire))
    return fail(
        EeClockErrorKind::invalid_options,
        "EE clock tasks must be registered before binding or execution");
  if (task.name.empty() || !task.advance)
    return fail(EeClockErrorKind::invalid_options,
                "EE clock task requires a name and advance callback");
  for (const auto &registered : s.tasks)
    if (registered.name == task.name)
      return fail(EeClockErrorKind::invalid_options,
                  "EE clock task name is already registered");
  if (s.tasks.full())
    return fail(EeClockErrorKind::invalid_options,
                "EE clock task registration capacity exceeded");
  s.tasks.push_back(task);
  s.intc_observer = nullptr; // A composite must cover the complete registry.
  s.observation_supported &= task.observe_intc != nullptr;
  return {};
}

bool EeClock::set_intc_observer(std::span<const EeClockTask> covered,
                                void *owner,
                                bool (*observe_all)(void *,
                                                    std::uint64_t)) noexcept {
  auto &s = *impl_;
  if (s.sealed || s.stopped.load(std::memory_order_acquire) || !observe_all ||
      covered.empty() || covered.size() != s.tasks.size() ||
      !s.observation_supported)
    return false;
  for (std::size_t i = 0; i < covered.size(); ++i) {
    const auto &a = covered[i];
    const auto &b = s.tasks[i];
    if (a.name != b.name || a.opaque != b.opaque || a.advance != b.advance ||
        a.next != b.next || a.observe_intc != b.observe_intc)
      return false;
  }
  s.intc_observer_owner = owner;
  s.intc_observer = observe_all;
  return true;
}

Result<void, EeClockError>
EeClock::synchronize_intc(std::uint64_t cost, std::uint64_t *boundary,
                          std::uint64_t *generation) {
  return synchronize_observation<false>(cost, boundary, generation);
}
Result<void, EeClockError>
EeClock::synchronize_ipu_control(std::uint64_t cost, std::uint64_t *boundary,
                                 std::uint64_t *generation) {
  return synchronize_observation<true>(cost, boundary, generation);
}
template <bool Ipu>
Result<void, EeClockError>
EeClock::synchronize_observation(std::uint64_t absolute_cost,
                                 std::uint64_t *boundary,
                                 std::uint64_t *generation) {
  auto &s = *impl_;
  if (absolute_cost < s.counters.cost_units)
    return fail(EeClockErrorKind::invalid_options,
                "EE clock synchronization time moved backwards");
  auto ordinary = [&]() {
    auto result = synchronize(absolute_cost, boundary);
    if (result && generation)
      *generation = s.observation_generation;
    return result;
  };
  const auto next = s.observation_until;
  if (!s.observation_ready || absolute_cost >= next || s.advancing)
    return ordinary();
  if (s.stopped.load(std::memory_order_acquire))
    return fail(EeClockErrorKind::stopped, "EE clock execution was stopped");
#if REEMOTION_ENABLE_PROFILING
  using Metric = profiling::RuntimeMetric;
  s.profile.add(Ipu ? Metric::clock_ipu_attempts : Metric::clock_intc_attempts);
  profiling::SegmentScope passive(profiling::PointKind::clock, absolute_cost,
                                  Ipu ? 1 : 0);
#endif
  // Accept the already committed prefix before any passive accounting. A
  // declined proof then uses charge(0), retaining both time and earlier
  // idempotent accounting, including cancellation/error during fallback.
  const auto delta = absolute_cost - s.counters.cost_units;
  s.counters.cost_units = absolute_cost;
  s.counters.virtual_ticks = absolute_cost >> s.cost_shift;
  if (s.options.cost_units_per_tick == 1)
    s.counters.retired_instructions += delta;
  s.advancing = true;
  bool quiet = true;
  if (s.intc_observer)
    quiet = s.intc_observer(s.intc_observer_owner, absolute_cost);
  else
    for (const auto &task : s.tasks)
      if (!task.observe_intc(task.opaque, absolute_cost)) {
        quiet = false;
        break;
      }
  s.advancing = false;
  if (!quiet)
    return ordinary();
  if (s.checkpoint && !s.checkpoint(s.checkpoint_owner))
    request_stop();
  if (s.stopped.load(std::memory_order_acquire))
    return fail(EeClockErrorKind::stopped,
                "EE clock stopped after passive INTC accounting");
#if REEMOTION_ENABLE_PROFILING
  s.profile.add(Ipu ? Metric::clock_ipu_observations
                    : Metric::clock_intc_observations);
#endif
  if (boundary)
    *boundary = static_cast<std::uint64_t>(next);
  if (generation)
    *generation = s.observation_generation;
  return {};
}

Result<void, EeClockError> EeClock::synchronize(std::uint64_t absolute_cost,
                                                std::uint64_t *boundary) {
  if (absolute_cost < impl_->counters.cost_units)
    return fail(EeClockErrorKind::invalid_options,
                "EE clock synchronization time moved backwards");
  auto result = charge(absolute_cost - impl_->counters.cost_units);
  if (!result || !boundary)
    return result;
  const auto next = impl_->observed_boundary();
  if (next > UINT64_MAX || next <= impl_->counters.cost_units)
    return failure(
        EeClockError{EeClockErrorKind::overflow,
                     "EE next boundary is not representable or future"});
  *boundary = static_cast<std::uint64_t>(next);
  return {};
}

Result<void, EeClockError> EeClock::charge(std::uint64_t cost_units) {
  auto result = advance_committed(cost_units);
  if (!result)
    return result;
  if (impl_->checkpoint && !impl_->checkpoint(impl_->checkpoint_owner)) {
    request_stop();
    return fail(EeClockErrorKind::stopped, "EE execution checkpoint stopped");
  }
  return refill_execution();
}

Result<void, EeClockError> EeClock::refill_execution(bool maintain) {
  auto &s = *impl_;
  if (!s.execution_bound || !s.options.pace ||
      s.options.cost_units_per_tick != 8 ||
      s.counters.cost_units < s.execution_authorized)
    return {};
  const Wide rate = Wide(ee_clock_hz) * s.options.cost_units_per_tick;
  const Wide minimum =
      Wide(s.options.minimum_execution_ticks) * s.options.cost_units_per_tick;
  // Overshoot from an already committed block/idle prefix is paid first.
  // Preserve the last successful refill time through every insufficient poll.
  const Wide needed =
      Wide(s.counters.cost_units) - s.execution_authorized + minimum;
  for (;;) {
    if (s.stopped.load(std::memory_order_acquire))
      return fail(EeClockErrorKind::stopped, "EE execution refill was stopped");
    // Work already authorized by virtual time can complete while EE has no
    // execution credit. This never advances EE cost or resumes EE callbacks.
    if (maintain) {
      auto maintained = advance_committed(0);
      if (!maintained)
        return maintained;
    }
    auto now = s.observe();
    if (!now) {
      request_stop();
      return failure(now.error());
    }
    const Wide numerator =
        Wide(*now - s.execution_refill_time) * rate + s.execution_remainder;
    const Wide granted = numerator / nanoseconds_per_second;
    if (granted >= needed) {
      if (granted > UINT64_MAX - s.execution_authorized ||
          s.counters.execution_refills == UINT64_MAX ||
          granted > UINT64_MAX - s.counters.execution_granted_cost) {
        request_stop();
        return fail(EeClockErrorKind::overflow, "EE execution credit overflow");
      }
      s.execution_authorized += static_cast<std::uint64_t>(granted);
      s.execution_remainder = numerator % nanoseconds_per_second;
      s.execution_refill_time = *now;
      ++s.counters.execution_refills;
      s.counters.execution_granted_cost += static_cast<std::uint64_t>(granted);
      s.observation_ready = false;
#if REEMOTION_ENABLE_PROFILING
      profiling::point(profiling::PointKind::pacing,
                       static_cast<std::uint64_t>(granted), 1);
      profiling::point(profiling::PointKind::pacing, s.execution_authorized, 3);
      profiling::point(profiling::PointKind::pacing, *now, 4);
#endif
      return {};
    }
    const Wide elapsed_needed =
        (needed * nanoseconds_per_second - s.execution_remainder + rate - 1) /
        rate;
    const Wide deadline = Wide(s.execution_refill_time) + elapsed_needed;
    if (deadline > maximum_time) {
      request_stop();
      return fail(EeClockErrorKind::overflow, "EE execution wait overflow");
    }
    const auto wait_end = static_cast<std::uint64_t>(deadline);
    ++s.counters.execution_waits;
    ++s.counters.waits;
    const auto waited = [&] {
      profiling::SegmentScope segment(profiling::PointKind::pacing, wait_end,
                                      2);
      return s.host.wait_until(s.host.opaque, wait_end);
    }();
    if (waited != EeClockWaitResult::ready) {
      request_stop();
      return waited == EeClockWaitResult::cancelled
                 ? fail(EeClockErrorKind::stopped,
                        "EE execution refill wait cancelled")
                 : fail(EeClockErrorKind::host_time,
                        "EE execution refill host wait failed");
    }
    auto after = s.observe();
    if (!after) {
      request_stop();
      return failure(after.error());
    }
    if (*after < wait_end) {
      request_stop();
      return fail(EeClockErrorKind::host_time,
                  "EE execution wait returned before its deadline");
    }
    if (*after - *now > UINT64_MAX - s.counters.execution_wait_ns) {
      request_stop();
      return fail(EeClockErrorKind::overflow,
                  "EE execution wait total overflow");
    }
    s.counters.execution_wait_ns += *after - *now;
  }
}

Result<void, EeClockError>
EeClock::advance_committed(std::uint64_t cost_units) {
#if REEMOTION_ENABLE_PROFILING
  // One outer interval separates Runtime clock work from native EE work.
  // Existing nested device/audio/IOP categories remain independently
  // selectable.
  profiling::SegmentScope clock_work(profiling::PointKind::clock, cost_units,
                                     2);
#endif
  auto &s = *impl_;
  if (s.stopped.load(std::memory_order_acquire))
    return fail(EeClockErrorKind::stopped, "EE clock execution was stopped");
  if (s.advancing) {
    request_stop();
    return fail(EeClockErrorKind::task_failure,
                "EE clock task recursively entered time advancement");
  }
  s.sealed = true;
  s.observation_ready = false;
  // Zero-delta advances can publish new device effects too. Saturation never
  // wraps to an old certificate; callers then refresh on every observation.
  if (s.observation_generation != UINT64_MAX)
    ++s.observation_generation;
  const auto accepted = EeClockTicks::from_raw(s.counters.cost_units)
                            .checked_add(EeClockTicks::from_raw(cost_units));
  if (!accepted)
    return fail(EeClockErrorKind::overflow, "EE cost counter overflow");
  s.advancing = true;
  struct AdvanceScope {
    bool &active;
    ~AdvanceScope() { active = false; }
  } scope{s.advancing};
  // The accepted delta belongs to already committed guest work. Host pacing
  // errors below cannot roll it back or make a Runtime effect replayable.
  s.counters.cost_units = accepted->raw();
  s.counters.virtual_ticks = s.counters.cost_units >> s.cost_shift;
  if (s.options.cost_units_per_tick == 1)
    s.counters.retired_instructions += cost_units;
#if REEMOTION_ENABLE_PROFILING
  using Metric = profiling::RuntimeMetric;
  s.profile.add(Metric::clock_advance_calls);
#endif
  // All time consumers run here, before pacing. The stable startup registry
  // makes device -> IOP/SIF ordering explicit without locks or hot allocations.
  for (const auto &task : s.tasks) {
#if REEMOTION_ENABLE_PROFILING
    const auto kind = task.name == "ee-devices" ? profiling::PointKind::devices
                      : task.name == "vif1-vu1" ? profiling::PointKind::vif1
                      : task.name == "ipu"      ? profiling::PointKind::ipu
                      : task.name == "gs"       ? profiling::PointKind::gs
                      : task.name == "iop-sif"
                          ? profiling::PointKind::iop_dispatch
                          : profiling::PointKind::clock;
    profiling::SegmentScope segment(kind, s.counters.cost_units);
#endif
    if (!task.advance(task.opaque, s.counters.cost_units)) {
      request_stop();
      return failure(
          EeClockError{EeClockErrorKind::task_failure,
                       "EE clock task failed: " + std::string(task.name)});
    }
    if (s.stopped.load(std::memory_order_acquire))
      return fail(EeClockErrorKind::stopped,
                  "EE clock stopped after registered task advancement");
  }
  { // Deadline observation is a separate segment from device execution.
    profiling::SegmentScope deadlines(profiling::PointKind::deadlines,
                                      s.counters.cost_units);
    // Check after every consumer has run: later cooperative work can change an
    // earlier device's deadline. Failure retains accepted time and prior
    // effects; stopping forbids a retry from replaying any already advanced
    // consumer.
    s.synchronized_task_boundary = Wide(UINT64_MAX) + 1;
    for (const auto &task : s.tasks) {
      const auto next =
          task.next ? task.next(task.opaque, s.counters.cost_units) : 0;
      if (next && next < s.synchronized_task_boundary)
        s.synchronized_task_boundary = next;
      if (next && next <= s.counters.cost_units) {
        request_stop();
        return failure(
            EeClockError{EeClockErrorKind::task_failure,
                         "EE clock task did not advance its deadline: " +
                             std::string(task.name)});
      }
    }
  }
  if (Wide(s.counters.cost_units) < s.next_tick) {
    // The registry is sealed and all mutable deadlines were just validated.
    // Keep 128-bit rational arithmetic on advancement, not each INTC load.
    const auto horizon = s.observed_boundary();
    s.observation_ready = s.observation_supported && horizon <= UINT64_MAX &&
                          horizon > s.counters.cost_units;
    if (s.observation_ready)
      s.observation_until = static_cast<std::uint64_t>(horizon);
    return {};
  }

  // Greatest n with floor(n * tick_span / rate) <= ticks. This inverse of the
  // carried fractional budget avoids per-frame loops even for a large delta.
  const auto intervals = static_cast<std::uint64_t>(
      ((Wide(s.counters.cost_units) + 1) * s.options.refresh_numerator - 1) /
      s.tick_span);
#if REEMOTION_ENABLE_PROFILING
  const auto previous_intervals = s.counters.completed_intervals;
#endif
#if REEMOTION_ENABLE_PROFILING
  profiling::trace_clock(s.counters.cost_units, intervals,
                         static_cast<std::uint64_t>(s.elapsed(intervals)));
#endif
  s.counters.completed_intervals = intervals;
  s.next_tick =
      (Wide(intervals) + 1) * s.tick_span / s.options.refresh_numerator;
  if (!s.options.pace || s.execution_bound)
    return {};

  // Subtract absolute rational phases instead of rounding each interval. A
  // lateness rebase changes only the wall anchor, never ticks or phase.
  const Wide deadline =
      Wide(s.anchor_time) + s.elapsed(intervals) - s.elapsed(s.anchor_interval);
  if (deadline > maximum_time) {
    request_stop();
    return fail(EeClockErrorKind::overflow, "EE clock wall deadline overflow");
  }
  auto now = s.observe();
  if (!now) {
    request_stop();
    return failure(now.error());
  }
  const auto end = static_cast<std::uint64_t>(deadline);
#if REEMOTION_ENABLE_PROFILING
  // Record the signed margin as separate additive positive/negative sums.
  // Observe once per pacing boundary, before rebase or sleep. A large charge
  // may cover several intervals; it is still only one observed boundary.
  s.profile.add(Metric::clock_pacing_samples);
  s.profile.add(Metric::clock_pacing_intervals, intervals - previous_intervals);
  s.profile.add(Metric::clock_pacing_nominal_ns,
                static_cast<std::uint64_t>(s.elapsed(intervals) -
                                           s.elapsed(previous_intervals)));
  s.profile.add(Metric::clock_pacing_work_ns, *now - s.pacing_work_begin);
  s.pacing_work_begin = *now;
  const auto wait_begin = *now;
  if (*now < end) {
    s.profile.add(Metric::clock_pacing_slack_samples);
    s.profile.add(Metric::clock_pacing_slack_ns, end - *now);
  } else if (*now > end) {
    s.profile.add(Metric::clock_pacing_late_samples);
    s.profile.add(Metric::clock_pacing_late_ns, *now - end);
  }
#endif
  const Wide late_limit =
      s.elapsed(Wide(intervals) + s.options.late_interval_limit) -
      s.elapsed(intervals);
  if (*now >= end && Wide(*now - end) >= late_limit) {
    s.anchor_time = *now;
    s.anchor_interval = intervals;
    ++s.counters.rebases;
#if REEMOTION_ENABLE_PROFILING
    s.profile.add(Metric::clock_pacing_rebases);
#endif
    return {};
  }
  if (*now < end) {
    ++s.counters.waits;
    const auto waited = [&] {
      profiling::SegmentScope segment(profiling::PointKind::pacing, end);
      return s.host.wait_until(s.host.opaque, end);
    }();
    if (waited != EeClockWaitResult::ready) {
#if REEMOTION_ENABLE_PROFILING
      if (waited == EeClockWaitResult::cancelled)
        s.profile.add(Metric::clock_pacing_wait_cancelled);
#endif
      request_stop();
      return waited == EeClockWaitResult::cancelled
                 ? fail(EeClockErrorKind::stopped,
                        "EE clock wait was cancelled after committed work")
                 : fail(EeClockErrorKind::host_time,
                        "EE clock host wait failed after committed work");
    }
    now = s.observe();
    if (!now) {
      request_stop();
      return failure(now.error());
    }
    if (*now < end) {
      request_stop();
      return fail(EeClockErrorKind::host_time,
                  "EE clock host wait returned before its deadline");
    }
#if REEMOTION_ENABLE_PROFILING
    s.profile.add(Metric::clock_pacing_wait_samples);
    s.profile.add(Metric::clock_pacing_wait_ns, *now - wait_begin);
    s.profile.add(Metric::clock_pacing_wake_late_ns, *now - end);
    s.pacing_work_begin = *now;
#endif
  }
  if (s.stopped.load(std::memory_order_acquire))
    return fail(EeClockErrorKind::stopped,
                "EE clock execution stopped after committed work");
  return {};
}

EeClockStats EeClock::stats() const noexcept { return impl_->counters; }
Result<std::uint64_t, EeClockError> EeClock::next_boundary() const {
#if REEMOTION_ENABLE_PROFILING
  profiling::SegmentScope clock_query(profiling::PointKind::clock,
                                      impl_->counters.cost_units, 3);
#endif
  // Callers query again after writes or other owner mutations. Never carry an
  // observation certificate over that boundary refresh.
  impl_->observation_ready = false;
  auto boundary = impl_->next_tick;
  if (impl_->execution_bound && impl_->options.pace)
    boundary = std::min(boundary, Wide(impl_->execution_authorized));
  for (const auto &task : impl_->tasks) {
    const auto event =
        task.next ? task.next(task.opaque, impl_->counters.cost_units) : 0;
    if (event && event < boundary)
      boundary = event;
  }
  if (boundary > UINT64_MAX || boundary <= impl_->counters.cost_units)
    return failure(
        EeClockError{EeClockErrorKind::overflow,
                     "EE next boundary is not representable or future"});
  return static_cast<std::uint64_t>(boundary);
}
Result<void, EeClockError> EeClock::bind(ReEmotionMachineV1 &machine) {
  if (impl_->execution_bound)
    return fail(EeClockErrorKind::invalid_options,
                "EE clock binding has already been attempted");
  if (machine.reserved || machine.ee_interrupt_pending || machine.ee_cost_fp8 ||
      machine.clock_service || impl_->options.cost_units_per_tick != 8 ||
      impl_->counters.cost_units)
    return fail(
        EeClockErrorKind::invalid_options,
        "EE weighted clock requires a fresh Machine and eight units per tick");
  impl_->execution_bound = true;
  // Peer connection and native binding are not established yet. The initial
  // refill can wait/cancel, but cannot invoke registered device consumers.
  auto funded = refill_execution(false);
  if (!funded)
    return funded;
  auto boundary = next_boundary();
  if (!boundary)
    return failure(boundary.error());
  impl_->sealed = true;
  machine.clock_service = this;
  machine.ee_next_boundary_fp8 = *boundary;
  return {};
}
Result<void, EeClockError> EeClock::update(ReEmotionMachineV1 &machine) {
  if (machine.reserved ||
      (machine.ee_interrupt_pending & ~REEMOTION_EE_INTERRUPT_LINES) ||
      machine.clock_service != this ||
      impl_->options.cost_units_per_tick != 8 ||
      machine.ee_cost_fp8 < impl_->counters.cost_units)
    return fail(EeClockErrorKind::invalid_options,
                "Invalid EE Machine clock binding");
  auto result = synchronize(machine.ee_cost_fp8);
  if (!result)
    return result;
  auto boundary = next_boundary();
  if (!boundary) {
    request_stop();
    return failure(boundary.error());
  }
  machine.ee_next_boundary_fp8 = *boundary;
  return {};
}
Result<void, EeClockError> EeClock::idle(ReEmotionMachineV1 &machine,
                                         std::uint64_t max_cost_units) {
  if (!max_cost_units)
    return fail(EeClockErrorKind::invalid_options,
                "EE idle quantum must be positive");
  auto updated = update(machine);
  if (!updated)
    return updated;
  const auto before = impl_->counters.cost_units;
  const auto delta =
      std::min(machine.ee_next_boundary_fp8 - before, max_cost_units);
  auto advanced = charge(delta);
  // charge can fail after acceptance (for example a cancelled frame wait).
  // Publish precisely what it accepted, even on the terminal unwind path.
  const auto accepted = impl_->counters.cost_units - before;
  impl_->counters.idle_cost_units += accepted;
  impl_->profile.add(profiling::RuntimeMetric::clock_idle_advances);
  impl_->profile.add(profiling::RuntimeMetric::clock_idle_cost_units, accepted);
  machine.ee_cost_fp8 = impl_->counters.cost_units;
  if (!advanced)
    return advanced;
  auto boundary = next_boundary();
  if (!boundary) {
    request_stop();
    return failure(boundary.error());
  }
  machine.ee_next_boundary_fp8 = *boundary;
  return {};
}
void EeClock::request_stop() noexcept {
  if (!impl_->stopped.exchange(true, std::memory_order_acq_rel))
    impl_->host.cancel(impl_->host.opaque);
}
} // namespace reemotion::runtime
