#include "reemotion/ps2/ee_cost.hpp"
#include "reemotion/runtime/ee_clock.hpp"
#include "reemotion/runtime/ee_quota.hpp"
#include "reemotion/support/profiling.hpp"
#include "serial_devices.hpp"
#include "serial_state.hpp"
#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <semaphore>
#include <thread>
#include <vector>

using namespace reemotion::runtime;
using ClockWait = reemotion::runtime::EeClockWaitResult;
TEST_CASE(
    "Independent clock source validates monotonic samples and due waits") {
  struct Backend {
    std::uint64_t time = 100;
    unsigned waits{}, cancelled{};
    static std::uint64_t now(void *p) {
      return static_cast<Backend *>(p)->time;
    }
    static ClockWait wait(void *p, std::uint64_t time) {
      auto &b = *static_cast<Backend *>(p);
      ++b.waits;
      b.time = time;
      return ClockWait::ready;
    }
    static void cancel(void *p) { ++static_cast<Backend *>(p)->cancelled; }
  } backend;
  ClockSourceHost host{&backend, Backend::now, Backend::wait, Backend::cancel};
  auto source = ClockSource::create(&host);
  REQUIRE(source);
  CHECK((*source)->now().value() == 100);
  CHECK((*source)->wait_until(0) == ClockWait::ready);
  CHECK(backend.waits == 0);
  CHECK((*source)->wait_until(200) == ClockWait::ready);
  CHECK((*source)->now().value() == 200);
  CHECK(backend.waits == 1);
  backend.time = 199;
  CHECK_FALSE((*source)->now());
  backend.time = UINT64_MAX;
  CHECK_FALSE((*source)->now());
  (*source)->cancel();
  (*source)->cancel();
  CHECK(backend.cancelled == 1);
  CHECK((*source)->wait_until(0) == ClockWait::cancelled);
  ClockSourceHost incomplete{};
  CHECK_FALSE(ClockSource::create(&incomplete));
}

TEST_CASE("Independent clock source cancellation interrupts the Linux wait") {
  auto source = ClockSource::create();
  REQUIRE(source);
  auto now = (*source)->now();
  REQUIRE(now);
  ClockWait result{};
  std::binary_semaphore entered(0);
  std::thread waiter([&] {
    entered.release();
    result = (*source)->wait_until(*now + 3600000000000ULL);
  });
  entered.acquire();
  (*source)->cancel();
  waiter.join();
  CHECK(result == ClockWait::cancelled);
}
namespace {
struct Host {
  std::uint64_t time = 1000000000;
  unsigned observations{}, cancellations{};
  bool cancelled{}, early{}, failed_wait{};
  std::uint64_t oversleep{};
  std::vector<std::uint64_t> deadlines;
  static std::uint64_t now(void *p) {
    auto &self = *static_cast<Host *>(p);
    ++self.observations;
    return self.time;
  }
  static ClockWait wait(void *p, std::uint64_t deadline) {
    auto &self = *static_cast<Host *>(p);
    self.deadlines.push_back(deadline);
    if (self.failed_wait)
      return EeClockWaitResult::failed;
    if (self.cancelled)
      return ClockWait::cancelled;
    if (!self.early)
      self.time = deadline + self.oversleep;
    return ClockWait::ready;
  }
  static void cancel(void *p) {
    auto &self = *static_cast<Host *>(p);
    ++self.cancellations;
    self.cancelled = true;
  }
  EeClockHost binding() { return {this, now, wait, cancel}; }
};
auto make_clock(Host &host, EeClockOptions options = {}) {
  const auto binding = host.binding();
  return EeClock::create(options, &binding);
}
} // namespace

namespace {
struct ClockTaskProbe {
  std::uint64_t time{}, deadline{}, period = 80;
  unsigned calls{};
  bool failed{}, stuck{};
  static bool advance(void *p, std::uint64_t cost) {
    auto &t = *static_cast<ClockTaskProbe *>(p);
    ++t.calls;
    t.time = cost;
    if (t.failed)
      return false;
    if (!t.stuck && t.deadline && t.deadline <= cost)
      t.deadline = cost + t.period;
    return true;
  }
  static std::uint64_t next(void *p, std::uint64_t now) {
    auto &t = *static_cast<ClockTaskProbe *>(p);
    CHECK(now >= t.time);
    return t.deadline;
  }
  EeClockTask task(std::string_view name, bool timed = true) {
    return {name, this, advance, timed ? next : nullptr};
  }
};
} // namespace

TEST_CASE("EE clock binding is single use before any virtual execution") {
  for (bool paced : {false, true}) {
    CAPTURE(paced);
    Host host;
    auto clock = make_clock(host, {60, 1, paced, 4, 8});
    REQUIRE(clock);
    ReEmotionMachineV1 invalid{}, first{}, second{};
    invalid.reserved = 1;
    CHECK_FALSE((*clock)->bind(invalid));
    REQUIRE((*clock)->bind(first)); // Invalid input did not consume admission.
    const auto stats = (*clock)->stats();
    const auto observations = host.observations;
    const auto waits = host.deadlines.size();
    auto repeated = (*clock)->bind(second);
    REQUIRE_FALSE(repeated);
    CHECK(repeated.error().kind == EeClockErrorKind::invalid_options);
    CHECK(second.clock_service == nullptr);
    CHECK(second.ee_next_boundary_fp8 == 0);
    CHECK(first.clock_service == clock->get());
    CHECK((*clock)->stats().cost_units == 0);
    CHECK((*clock)->stats().execution_granted_cost ==
          stats.execution_granted_cost);
    CHECK(host.observations == observations);
    CHECK(host.deadlines.size() == waits);
    CHECK_FALSE((*clock)->bind(first));
    first.ee_cost_fp8 = 8;
    REQUIRE((*clock)->update(first)); // Rejection did not stop the real owner.
    CHECK((*clock)->stats().cost_units == 8);
  }
}

TEST_CASE("EE host wait failures remain distinct from cancellation") {
  for (unsigned stage = 0; stage < 3; ++stage) {
    CAPTURE(stage);
    Host host;
    auto clock = make_clock(host, {60, 1, true, 4, stage == 2 ? 1u : 8u});
    REQUIRE(clock);
    ReEmotionMachineV1 machine{};
    if (stage == 1)
      REQUIRE((*clock)->bind(machine));
    host.failed_wait = true;
    if (stage == 0) {
      auto bound = (*clock)->bind(machine);
      REQUIRE_FALSE(bound);
      CHECK(bound.error().kind == EeClockErrorKind::host_time);
      CHECK(machine.clock_service == nullptr);
      CHECK(machine.ee_next_boundary_fp8 == 0);
      CHECK((*clock)->stats().cost_units == 0);
      CHECK((*clock)->stats().execution_refills == 0);
      ReEmotionMachineV1 retry{};
      auto rebound = (*clock)->bind(retry);
      REQUIRE_FALSE(rebound);
      CHECK(rebound.error().kind == EeClockErrorKind::invalid_options);
      CHECK(host.deadlines.size() == 1);
    } else {
      const auto cost = stage == 1 ? machine.ee_next_boundary_fp8 + 7
                                   : std::uint64_t{4915200};
      machine.ee_cost_fp8 = cost;
      auto result =
          stage == 1 ? (*clock)->update(machine) : (*clock)->charge(cost);
      REQUIRE_FALSE(result);
      CHECK(result.error().kind == EeClockErrorKind::host_time);
      CHECK((*clock)->stats().cost_units == cost);
      CHECK(machine.ee_cost_fp8 == cost);
      CHECK((*clock)->stats().execution_refills == unsigned(stage == 1));
      auto retry = (*clock)->charge(0);
      REQUIRE_FALSE(retry);
      CHECK(retry.error().kind == EeClockErrorKind::stopped);
      CHECK((*clock)->stats().cost_units == cost);
    }
    CHECK(host.cancellations == 1);
  }
}

TEST_CASE("EE execution refill includes work since the last successful grant") {
  Host host;
  auto clock = make_clock(host, {60, 1, true, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  CHECK(host.time == 1001000000);
  CHECK(machine.ee_next_boundary_fp8 == 2359296);
  CHECK((*clock)->stats().cost_units == 0);
  const auto observed = host.observations;
  host.time += 250000;
  machine.ee_cost_fp8 = 2359287;
  REQUIRE((*clock)->update(machine));
  CHECK(host.observations == observed); // Credit remains: no host-time read.
  CHECK((*clock)->stats().execution_refills == 1);
  machine.ee_cost_fp8 = 2359296;
  REQUIRE((*clock)->update(machine));
  REQUIRE(host.deadlines.size() == 2);
  CHECK(host.deadlines.back() == 1002000000); // Last grant+1ms, not now+1ms.
  CHECK(machine.ee_next_boundary_fp8 == 4718592);
  CHECK((*clock)->stats().cost_units == 2359296);
  host.time += 2500000;
  machine.ee_cost_fp8 = 4718592;
  REQUIRE((*clock)->update(machine));
  CHECK(host.deadlines.size() == 2); // Execution/host work already earned2.5ms.
  CHECK(machine.ee_next_boundary_fp8 == 10616832);
  CHECK((*clock)->stats().execution_refills == 3);
  CHECK((*clock)->stats().execution_granted_cost == 10616832);
  CHECK((*clock)->stats().execution_wait_ns == 1750000);
}

TEST_CASE("EE execution refill retains fractional credit and device fences") {
  Host host;
  EeClockOptions options{60, 1, true, 4, 8};
  options.minimum_execution_ticks = 1;
  auto clock = make_clock(host, options);
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  for (auto expected : {9u, 18u, 28u, 37u, 47u, 56u}) {
    CHECK(machine.ee_next_boundary_fp8 == expected);
    machine.ee_cost_fp8 = expected;
    REQUIRE((*clock)->update(machine));
  }
  Host event_host;
  auto events = make_clock(event_host, {60, 1, true, 4, 8});
  REQUIRE(events);
  ClockTaskProbe task;
  task.deadline = 64;
  REQUIRE((*events)->register_task(task.task("device")));
  ReEmotionMachineV1 device_machine{};
  REQUIRE((*events)->bind(device_machine));
  CHECK(task.calls == 0); // Initial grant cannot poll an unconnected peer.
  CHECK(device_machine.ee_next_boundary_fp8 == 64);
  const auto observations = event_host.observations;
  REQUIRE(consume_ee_cost(device_machine, 64, reemotion_ee_clock_v2) == 0);
  CHECK(task.time == 64);
  CHECK(device_machine.ee_next_boundary_fp8 == 144);
  CHECK(event_host.observations == observations);
  CHECK((*events)->stats().execution_refills == 1);
}

TEST_CASE(
    "EE empty credit processes maintenance without issuing virtual time") {
  Host host;
  struct Work {
    Host &host;
    std::vector<std::uint64_t> costs;
    static bool advance(void *owner, std::uint64_t cost) {
      auto &self = *static_cast<Work *>(owner);
      self.costs.push_back(cost);
      if (self.costs.size() == 2)
        self.host.time += 1500000;
      return true;
    }
  } work{host, {}};
  auto clock = make_clock(host, {60, 1, true, 4, 8});
  REQUIRE(clock);
  REQUIRE((*clock)->register_task({"maintenance", &work, Work::advance}));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  CHECK(work.costs.empty());
  machine.ee_cost_fp8 = 2359296;
  REQUIRE((*clock)->update(machine));
  REQUIRE(work.costs.size() == 2);
  CHECK(work.costs[0] == 2359296);
  CHECK(work.costs[1] == 2359296);
  CHECK((*clock)->stats().cost_units == 2359296);
  CHECK((*clock)->stats().idle_cost_units == 0);
  CHECK((*clock)->stats().execution_refills == 2);
  CHECK((*clock)->stats().execution_granted_cost == 5898240);
  CHECK(host.deadlines.size() == 1);
}

TEST_CASE("EE refill errors retain committed prefixes and reject bad time") {
  for (bool early : {false, true}) {
    Host host;
    auto clock = make_clock(host, {60, 1, true, 4, 8});
    REQUIRE(clock);
    ReEmotionMachineV1 machine{};
    REQUIRE((*clock)->bind(machine));
    host.early = early;
    host.cancelled = !early;
    machine.ee_cost_fp8 = 2359303;
    auto result = (*clock)->update(machine);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind ==
          (early ? EeClockErrorKind::host_time : EeClockErrorKind::stopped));
    CHECK(machine.ee_cost_fp8 == 2359303);
    CHECK((*clock)->stats().cost_units == 2359303);
    CHECK((*clock)->stats().execution_refills == 1);
    CHECK(machine.ee_next_boundary_fp8 == 2359296);
    CHECK_FALSE((*clock)->update(machine));
  }
  Host host;
  host.time = std::uint64_t(INT64_MAX) - 3;
  EeClockOptions options{60, 1, true, 4, 8};
  options.minimum_execution_ticks = 1;
  auto clock = make_clock(host, options);
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  auto bound = (*clock)->bind(machine);
  REQUIRE_FALSE(bound);
  CHECK(bound.error().kind == EeClockErrorKind::overflow);
  CHECK(machine.clock_service == nullptr);
  CHECK((*clock)->stats().execution_refills == 0);
}

TEST_CASE("EE refill wait is released by cross-thread stop before binding") {
  struct Blocking {
    std::mutex mutex;
    std::condition_variable changed;
    std::binary_semaphore entered{0};
    bool cancelled{};
    static std::uint64_t now(void *) { return 0; }
    static ClockWait wait(void *owner, std::uint64_t) {
      auto &self = *static_cast<Blocking *>(owner);
      std::unique_lock lock(self.mutex);
      self.entered.release();
      self.changed.wait(lock, [&] { return self.cancelled; });
      return ClockWait::cancelled;
    }
    static void cancel(void *owner) {
      auto &self = *static_cast<Blocking *>(owner);
      {
        std::lock_guard lock(self.mutex);
        self.cancelled = true;
      }
      self.changed.notify_one();
    }
  } host;
  EeClockHost binding{&host, Blocking::now, Blocking::wait, Blocking::cancel};
  auto clock = EeClock::create({60, 1, true, 4, 8}, &binding);
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  bool stopped{};
  std::thread owner([&] {
    auto result = (*clock)->bind(machine);
    stopped = !result && result.error().kind == EeClockErrorKind::stopped;
  });
  host.entered.acquire();
  (*clock)->request_stop();
  owner.join();
  CHECK(stopped);
  CHECK(machine.clock_service == nullptr);
  CHECK((*clock)->stats().cost_units == 0);
}

TEST_CASE(
    "EE clock profiling publishes counts and reserves old sampled metric IDs") {
  namespace profile = reemotion::profiling;
  using Metric = profile::RuntimeMetric;
  const auto before = profile::runtime_statistics();
  Host host;
  {
    auto clock = make_clock(host, {60, 1, false, 4, 8});
    REQUIRE(clock);
    ClockTaskProbe device, vif, gs, iop;
    REQUIRE((*clock)->register_task(device.task("ee-devices", false)));
    REQUIRE((*clock)->register_task(vif.task("vif1-vu1", false)));
    REQUIRE((*clock)->register_task(gs.task("gs", false)));
    REQUIRE((*clock)->register_task(iop.task("iop-sif", false)));
    for (unsigned i = 0; i < 1025; ++i)
      REQUIRE((*clock)->charge(1));
    CHECK(profile::runtime_statistics() == before);
    CHECK(device.calls == 1025);
    CHECK(iop.calls == 1025);
  }
  const auto after = profile::runtime_statistics();
  CHECK(after[unsigned(Metric::clock_advance_calls)] -
            before[unsigned(Metric::clock_advance_calls)] ==
        (profile::enabled() ? 1025u : 0u));
  CHECK(after[unsigned(Metric::clock_sample_count)] -
            before[unsigned(Metric::clock_sample_count)] ==
        0u);
  // Duration values are observations, with no latency threshold assertion.
  CHECK(profile::runtime_statistics() == after);
}

TEST_CASE(
    "EE pacing profiles margin before sleep or rebase at refresh boundaries") {
  namespace profile = reemotion::profiling;
  using M = profile::RuntimeMetric;
  const auto before = profile::runtime_statistics();
  Host host;
  {
    auto clock = make_clock(host);
    REQUIRE(clock);
    constexpr auto period = ee_clock_hz / 60;
    host.time += 10000000;
    REQUIRE((*clock)->charge(period));
    host.time += 20000000;
    REQUIRE((*clock)->charge(period));
    host.time += 100000000;
    REQUIRE((*clock)->charge(period));
    CHECK((*clock)->stats().rebases == 1);
    REQUIRE((*clock)->charge(0)); // A quota handoff is not another period.
    host.time += 5000000;
    REQUIRE((*clock)->charge(period * 2)); // One observation, two intervals.
    CHECK((*clock)->stats().waits == 2);
    CHECK((*clock)->stats().completed_intervals == 5);
    CHECK(host.observations == 7); // No extra clock reads for collection.
    CHECK(profile::runtime_statistics() == before);
  }
  const auto after = profile::runtime_statistics();
  const auto check = [&](M metric, std::uint64_t expected) {
    CHECK(after[unsigned(metric)] - before[unsigned(metric)] ==
          (profile::enabled() ? expected : 0));
  };
  check(M::clock_pacing_samples, 4);
  check(M::clock_pacing_intervals, 5);
  check(M::clock_pacing_nominal_ns, 83333333);
  check(M::clock_pacing_work_ns, 135000000);
  check(M::clock_pacing_slack_samples, 2);
  check(M::clock_pacing_slack_ns, 34999999);
  check(M::clock_pacing_late_samples, 2);
  check(M::clock_pacing_late_ns, 89999999);
  check(M::clock_pacing_wait_samples, 2);
  check(M::clock_pacing_wait_ns, 34999999);
  check(M::clock_pacing_wake_late_ns, 0);
  check(M::clock_pacing_wait_cancelled, 0);
  check(M::clock_pacing_rebases, 1);
  CHECK(profile::runtime_statistics() == after);
}

TEST_CASE("EE pacing profiles oversleep separately from cancelled waits") {
  namespace profile = reemotion::profiling;
  using M = profile::RuntimeMetric;
  for (bool cancel : {false, true}) {
    CAPTURE(cancel);
    const auto before = profile::runtime_statistics();
    Host host;
    host.oversleep = 7;
    host.cancelled = cancel;
    {
      auto clock = make_clock(host);
      REQUIRE(clock);
      CHECK(bool((*clock)->charge(ee_clock_hz / 60)) == !cancel);
      CHECK(profile::runtime_statistics() == before);
    }
    const auto after = profile::runtime_statistics();
    const auto check = [&](M metric, std::uint64_t expected) {
      CHECK(after[unsigned(metric)] - before[unsigned(metric)] ==
            (profile::enabled() ? expected : 0));
    };
    check(M::clock_pacing_slack_ns, 16666666);
    check(M::clock_pacing_wait_samples, cancel ? 0 : 1);
    check(M::clock_pacing_wait_ns, cancel ? 0 : 16666673);
    check(M::clock_pacing_wake_late_ns, cancel ? 0 : 7);
    check(M::clock_pacing_wait_cancelled, cancel ? 1 : 0);
  }
}

TEST_CASE("EE pacing collection excludes unpaced clocks and classifies exact "
          "deadlines") {
  namespace profile = reemotion::profiling;
  using M = profile::RuntimeMetric;
  for (bool pace : {false, true}) {
    const auto before = profile::runtime_statistics();
    Host host;
    {
      auto clock = make_clock(host, {60, 1, pace});
      REQUIRE(clock);
      host.time += 16666666;
      REQUIRE((*clock)->charge(ee_clock_hz / 60));
      CHECK((*clock)->stats().waits == 0);
      CHECK(host.observations == (pace ? 2 : 1));
    }
    const auto after = profile::runtime_statistics();
    const auto check = [&](M metric, std::uint64_t expected) {
      CHECK(after[unsigned(metric)] - before[unsigned(metric)] ==
            (profile::enabled() ? expected : 0));
    };
    check(M::clock_pacing_samples, pace ? 1 : 0);
    check(M::clock_pacing_slack_samples, 0);
    check(M::clock_pacing_late_samples, 0);
    check(M::clock_pacing_wait_ns, 0);
  }
}

TEST_CASE("EE clock profiling counts successful passive observations without "
          "publishing live counters") {
  namespace profile = reemotion::profiling;
  using Metric = profile::RuntimeMetric;
  const auto before = profile::runtime_statistics();
  Host host;
  bool available = false;
  {
    auto clock = make_clock(host, {60, 1, false, 4, 8});
    REQUIRE(clock);
    REQUIRE((*clock)->register_task(
        {"quiet", &available, [](void *, std::uint64_t) { return true; },
         nullptr,
         [](void *p, std::uint64_t) { return *static_cast<bool *>(p); }}));
    REQUIRE((*clock)->charge(0));
    REQUIRE((*clock)->synchronize_intc(1)); // Sampled attempt declines.
    available = true;
    for (std::uint64_t i = 2; i <= 1026; ++i)
      REQUIRE((*clock)->synchronize_intc(i));
    CHECK(profile::runtime_statistics() == before);
  }
  const auto after = profile::runtime_statistics();
  const auto delta = [&](Metric metric) {
    return after[unsigned(metric)] - before[unsigned(metric)];
  };
  CHECK(delta(Metric::clock_intc_attempts) ==
        (profile::enabled() ? 1026u : 0u));
  CHECK(delta(Metric::clock_intc_observations) ==
        (profile::enabled() ? 1025u : 0u));
  CHECK(delta(Metric::clock_intc_sample_count) == 0u);
  // Durations are evidence only, without a performance threshold.
  CHECK(profile::runtime_statistics() == after);
}

TEST_CASE(
    "EE clock registered tasks share deadlines and absolute synchronization") {
  Host host;
  ClockTaskProbe device, peer, cooperative;
  device.deadline = 80;
  peer.deadline = 40;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(device.task("device")));
  REQUIRE((*clock)->register_task(peer.task("peer")));
  REQUIRE((*clock)->register_task(cooperative.task("work", false)));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  CHECK(*(*clock)->next_boundary() == 40);
  machine.ee_cost_fp8 = 24;
  std::uint64_t synchronized_boundary{};
  REQUIRE((*clock)->synchronize(
      24, &synchronized_boundary)); // MMIO accepts the pending prefix.
  CHECK(synchronized_boundary == 40);
  CHECK(synchronized_boundary == *(*clock)->next_boundary());
  REQUIRE(
      (*clock)->update(machine)); // Quota does not charge that prefix twice.
  CHECK((*clock)->stats().cost_units == 24);
  CHECK(device.time == 24);
  CHECK(peer.time == 24);
  CHECK(cooperative.time == 24);
  CHECK(cooperative.calls ==
        2); // Same time may have newly queued logical work.
  REQUIRE((*clock)->idle(machine));
  CHECK(machine.ee_cost_fp8 == 40);
  CHECK(machine.ee_next_boundary_fp8 == 80);
  CHECK((*clock)->stats().idle_cost_units == 16);
  CHECK(peer.deadline == 120);
  CHECK_FALSE((*clock)->synchronize(39));
  CHECK((*clock)->stats().cost_units == 40);
  CHECK(host.deadlines.empty());
}

TEST_CASE("EE clock INTC observation accounts exact costs before exclusive "
          "device and pacing boundaries") {
  struct Quiet {
    std::uint64_t time{};
    unsigned ordinary{}, passive{}, queries{};
    bool available = true;
    EeClockTask task() {
      return {"quiet", this,
              [](void *p, std::uint64_t cost) {
                auto &s = *static_cast<Quiet *>(p);
                CHECK(cost >= s.time);
                s.time = cost;
                ++s.ordinary;
                return true;
              },
              [](void *p, std::uint64_t now) -> std::uint64_t {
                ++static_cast<Quiet *>(p)->queries;
                return now < 40 ? 40 : 80;
              },
              [](void *p, std::uint64_t cost) {
                auto &s = *static_cast<Quiet *>(p);
                ++s.passive;
                if (!s.available)
                  return false;
                CHECK(cost >= s.time);
                s.time = cost;
                return true;
              }};
    }
  } task;
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(task.task()));
  std::uint64_t next{}, generation{};
  REQUIRE((*clock)->synchronize_intc(8, &next,
                                     &generation)); // No initial certificate.
  CHECK(generation != 0);
  const auto initial_generation = generation;
  CHECK(task.ordinary == 1);
  CHECK(task.passive == 0);
  REQUIRE((*clock)->synchronize_intc(24, &next, &generation));
  REQUIRE((*clock)->synchronize_intc(24, &next,
                                     &generation)); // Zero delta is idempotent.
  CHECK(task.ordinary == 1);
  CHECK(task.passive == 2);
  CHECK(generation == initial_generation);
  CHECK(task.queries == 1);
  CHECK(task.time == 24);
  CHECK(next == 40);
  CHECK((*clock)->stats().cost_units == 24);
  CHECK((*clock)->stats().virtual_ticks == 3);
  CHECK(host.observations == 1);
  REQUIRE((*clock)->synchronize_intc(
      40, &next, &generation)); // Equality is never passive.
  CHECK(task.ordinary == 2);
  CHECK(generation != initial_generation);
  const auto boundary_generation = generation;
  CHECK(next == 80);
  task.available = false;
  REQUIRE((*clock)->synchronize_intc(48, &next, &generation));
  CHECK(task.ordinary == 3);
  CHECK(generation != boundary_generation);
  CHECK(task.time == 48);
  task.available = true;
  REQUIRE(
      (*clock)->synchronize(56)); // Non-INTC observation is always ordinary.
  CHECK(task.ordinary == 4);
  REQUIRE((*clock)->next_boundary()); // Invalidates after owner mutations.
  REQUIRE((*clock)->synchronize_intc(64));
  CHECK(task.ordinary == 5);
  CHECK_FALSE((*clock)->synchronize_intc(63));
  CHECK((*clock)->stats().cost_units == 64);
  (*clock)->request_stop();
  generation = 0xfeed;
  auto stopped = (*clock)->synchronize_intc(72, nullptr, &generation);
  CHECK(generation == 0xfeed);
  REQUIRE_FALSE(stopped);
  CHECK(stopped.error().kind == EeClockErrorKind::stopped);
  CHECK((*clock)->stats().cost_units == 64);
}

TEST_CASE("EE clock INTC observation requires every consumer capability and "
          "retains accepted prefixes on cancellation") {
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  ClockTaskProbe probe;
  auto task = probe.task("unsupported", false);
  REQUIRE((*clock)->register_task(task));
  REQUIRE((*clock)->synchronize_intc(8));
  REQUIRE((*clock)->synchronize_intc(16));
  CHECK(probe.calls == 2);
  struct Stop {
    EeClock *clock;
    std::uint64_t time{};
    bool accept{};
  } stop;
  auto second = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(second);
  stop.clock = second->get();
  REQUIRE((*second)->register_task(
      {"stop", &stop, [](void *, std::uint64_t) { return true; }, nullptr,
       [](void *p, std::uint64_t cost) {
         auto &s = *static_cast<Stop *>(p);
         if (s.accept)
           s.time = cost;
         s.clock->request_stop();
         return s.accept;
       }}));
  REQUIRE((*second)->synchronize_intc(8));
  SUBCASE("declined proof followed by cancelled ordinary advancement") {
    stop.accept = false;
  }
  SUBCASE("successful passive accounting followed by cancellation") {
    stop.accept = true;
  }
  std::uint64_t generation = 0xfeed;
  auto result = (*second)->synchronize_intc(16, nullptr, &generation);
  CHECK(generation == 0xfeed);
  REQUIRE_FALSE(result);
  CHECK(result.error().kind == EeClockErrorKind::stopped);
  CHECK((*second)->stats().cost_units == 16);
  CHECK(stop.time == (stop.accept ? 16 : 0));
}

TEST_CASE("EE clock passive INTC observations never bypass refresh pacing") {
  Host host;
  auto clock = make_clock(host);
  REQUIRE(clock);
  unsigned advances{};
  REQUIRE((*clock)->register_task(
      {"idle", &advances,
       [](void *p, std::uint64_t) {
         ++*static_cast<unsigned *>(p);
         return true;
       },
       nullptr, [](void *, std::uint64_t) { return true; }}));
  const auto period = ee_clock_hz / 60;
  REQUIRE((*clock)->synchronize_intc(period - 2));
  REQUIRE((*clock)->synchronize_intc(period - 1));
  CHECK(advances == 1);
  CHECK(host.deadlines.empty());
  REQUIRE((*clock)->synchronize_intc(period));
  CHECK(advances == 2);
  CHECK(host.deadlines.size() == 1);
  CHECK((*clock)->stats().retired_instructions == period);
  CHECK((*clock)->stats().completed_intervals == 1);
}

TEST_CASE("Runtime INTC observation preserves masked timer edges and "
          "materializes ordinary register reads and writes") {
  auto memory = std::make_unique<detail::SerialMemory>();
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  memory->accepted_cost = &machine.ee_cost_fp8;
  memory->next_boundary = &machine.ee_next_boundary_fp8;
  memory->interrupt_hint = &machine.ee_interrupt_pending;
  REQUIRE(memory->register_clock_tasks(**clock));
  REQUIRE((*clock)->bind(machine));
  auto write = [&](std::uint32_t address, std::uint32_t value) {
    REQUIRE(detail::mmio_write(&memory->view, address, 4, value, 0) == 0);
  };
  auto read = [&](std::uint32_t address) {
    ReEmotionB128 out{};
    REQUIRE(detail::mmio_read(&memory->view, address, 4, &out) == 0);
    return static_cast<std::uint32_t>(out);
  };
  write(0x10000020, 4); // COMPARE=4 BUSCLK ticks, pending while INTC masked.
  write(0x10000010, 0x180);
  CHECK(machine.ee_next_boundary_fp8 == 64);
  for (auto cost : {16u, 32u, 48u, 63u}) {
    machine.ee_cost_fp8 = cost;
    CHECK(read(0x1000f000) == 0);
    CHECK((*clock)->stats().cost_units == cost);
    CHECK(machine.ee_next_boundary_fp8 == 64);
  }
  CHECK(read(0x10000000) == 3); // Non-INTC read materializes deferred count.
  machine.ee_cost_fp8 = 64;
  CHECK(read(0x1000f000) == 0x200);
  CHECK(read(0x10000000) == 4);
  CHECK(machine.ee_interrupt_pending == 0); // Masking did not suppress status.
  write(0x1000f010, 0x200);
  CHECK(machine.ee_interrupt_pending == 0x400);
  write(0x1000f000, 0x200);
  write(0x10000020, 6);
  write(0x10000010, 0x580); // Acknowledge compare flag, preserve enable.
  CHECK(machine.ee_next_boundary_fp8 == 96);
  machine.ee_cost_fp8 = 95;
  CHECK(read(0x1000f000) == 0);
  machine.ee_cost_fp8 = 96;
  CHECK(read(0x1000f000) == 0x200);
  CHECK(read(0x10000000) == 6);
  CHECK((*clock)->stats().cost_units == 96);
}

TEST_CASE("EE clock advances registered tasks in order before host pacing") {
  struct Ordered {
    Host *host;
    unsigned sequence{};
    static bool first(void *p, std::uint64_t) {
      auto &s = *static_cast<Ordered *>(p);
      CHECK(s.sequence++ == 0);
      CHECK(s.host->deadlines.empty());
      return true;
    }
    static bool second(void *p, std::uint64_t) {
      auto &s = *static_cast<Ordered *>(p);
      CHECK(s.sequence++ == 1);
      CHECK(s.host->deadlines.empty());
      return true;
    }
  };
  Host host;
  Ordered tasks{&host};
  auto clock = make_clock(host);
  REQUIRE(clock);
  REQUIRE((*clock)->register_task({"device", &tasks, Ordered::first}));
  REQUIRE((*clock)->register_task({"peer", &tasks, Ordered::second}));
  REQUIRE((*clock)->charge(ee_clock_hz / 60));
  CHECK(tasks.sequence == 2);
  CHECK(host.deadlines.size() == 1);
}

TEST_CASE("EE clock validates deadlines after cooperative task effects") {
  Host host;
  ClockTaskProbe device;
  device.deadline = 40;
  device.stuck = true;
  auto clock = make_clock(host, {60, 1, false});
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(device.task("device")));
  REQUIRE((*clock)->register_task(
      {"completion", &device, [](void *p, std::uint64_t) {
         // Queued completion can acknowledge an earlier consumer's cause.
         static_cast<ClockTaskProbe *>(p)->deadline = 0;
         return true;
       }}));
  REQUIRE((*clock)->synchronize(40));
  CHECK(device.calls == 1);
  CHECK(*(*clock)->next_boundary() == ee_clock_hz / 60);
}

TEST_CASE("EE clock registration is bounded validated and startup only") {
  Host host;
  ClockTaskProbe probe;
  auto clock = make_clock(host);
  REQUIRE(clock);
  CHECK_FALSE((*clock)->register_task({"", &probe, ClockTaskProbe::advance}));
  CHECK_FALSE((*clock)->register_task({"missing", &probe}));
  std::array<std::string, EeClock::task_capacity> names;
  for (std::size_t i = 0; i < names.size(); ++i) {
    names[i] = "task-" + std::to_string(i);
    REQUIRE((*clock)->register_task(probe.task(names[i], false)));
  }
  CHECK_FALSE((*clock)->register_task(probe.task(names.front())));
  CHECK_FALSE((*clock)->register_task(probe.task("overflow")));
  REQUIRE((*clock)->charge(0));
  CHECK(probe.calls == EeClock::task_capacity);
  CHECK_FALSE((*clock)->register_task(probe.task("late")));
  auto bound = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(bound);
  ReEmotionMachineV1 machine{};
  REQUIRE((*bound)->bind(machine));
  CHECK_FALSE((*bound)->register_task(probe.task("after-bind")));
}

TEST_CASE("EE clock task failure preserves progress and forbids replay") {
  for (bool stuck : {false, true}) {
    Host host;
    ClockTaskProbe first, bad, last;
    bad.deadline = 40;
    bad.failed = !stuck;
    bad.stuck = stuck;
    auto clock = make_clock(host, {60, 1, false});
    REQUIRE(clock);
    REQUIRE((*clock)->register_task(first.task("first")));
    REQUIRE((*clock)->register_task(bad.task("broken")));
    REQUIRE((*clock)->register_task(last.task("last")));
    const auto result = (*clock)->synchronize(40);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == EeClockErrorKind::task_failure);
    CHECK(result.error().message.find("broken") != std::string::npos);
    CHECK((*clock)->stats().cost_units == 40);
    CHECK(first.time == 40);
    CHECK(last.calls == (stuck ? 1 : 0));
    CHECK_FALSE((*clock)->synchronize(40));
    CHECK(first.calls == 1);
    CHECK(bad.calls == 1);
    CHECK(host.cancellations == 1);
  }
}

TEST_CASE("EE clock rejects recursive task advancement without recharging") {
  struct Recursive {
    EeClock *clock;
    unsigned calls{};
    static bool advance(void *p, std::uint64_t cost) {
      auto &s = *static_cast<Recursive *>(p);
      ++s.calls;
      CHECK_FALSE(s.clock->synchronize(cost));
      return true;
    }
  };
  Host host;
  auto clock = make_clock(host);
  REQUIRE(clock);
  Recursive task{clock->get()};
  REQUIRE((*clock)->register_task({"recursive", &task, Recursive::advance}));
  CHECK_FALSE((*clock)->charge(10));
  CHECK((*clock)->stats().cost_units == 10);
  CHECK(task.calls == 1);
  CHECK_FALSE((*clock)->charge(1));
  CHECK(task.calls == 1);
}

TEST_CASE("EE clock uses explicit NTSC and PAL instruction budgets") {
  for (unsigned rate : {60u, 50u}) {
    Host host;
    auto clock = make_clock(host, {rate, 1});
    REQUIRE(clock);
    const auto budget = rate == 60 ? 4915200u : 5898240u;
    REQUIRE((*clock)->charge(budget - 1));
    CHECK((*clock)->stats().retired_instructions == budget - 1);
    CHECK((*clock)->stats().virtual_ticks == budget - 1);
    CHECK((*clock)->stats().completed_intervals == 0);
    CHECK(host.observations == 1);
    CHECK(host.deadlines.empty());
    REQUIRE((*clock)->charge(1));
    REQUIRE(host.deadlines.size() == 1);
    CHECK(host.deadlines[0] == (rate == 60 ? 1016666666u : 1020000000u));
    CHECK((*clock)->stats().completed_intervals == 1);
    REQUIRE((*clock)->charge(budget));
    REQUIRE(host.deadlines.size() == 2);
    CHECK(host.deadlines[1] == (rate == 60 ? 1033333333u : 1040000000u));
    CHECK((*clock)->stats().waits == 2);
  }
}
TEST_CASE("EE idle time advances device boundaries without retiring work") {
  struct Events {
    std::uint64_t time{}, next = 80;
    static std::uint64_t boundary(void *p, std::uint64_t) {
      return static_cast<Events *>(p)->next;
    }
    static bool advance(void *p, std::uint64_t time) {
      auto &e = *static_cast<Events *>(p);
      e.time = time;
      if (time >= e.next)
        e.next = time + 80;
      return true;
    }
  } events;
  Host host;
  auto binding = host.binding();
  EeClockTask callbacks{"events", &events, Events::advance, Events::boundary};
  auto clock = EeClock::create({60, 1, true, 4, 8}, &binding);
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(callbacks));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  machine.ee_cost_fp8 = 24;
  REQUIRE((*clock)->idle(machine));
  CHECK(machine.ee_cost_fp8 == 80);
  CHECK(machine.ee_next_boundary_fp8 == 160);
  CHECK(events.time == 80);
  CHECK((*clock)->stats().idle_cost_units == 56);
  CHECK((*clock)->stats().virtual_ticks == 10);
  CHECK((*clock)->stats().retired_instructions == 0);
  REQUIRE((*clock)->idle(machine));
  CHECK(machine.ee_cost_fp8 == 160);
  CHECK((*clock)->stats().idle_cost_units == 136);
  REQUIRE(host.deadlines.size() == 1); // Initial credit; no device-edge wait.
  CHECK(host.deadlines.front() == 1001000000);
  (*clock)->request_stop();
  CHECK_FALSE((*clock)->idle(machine));
  CHECK(machine.ee_cost_fp8 == 160);
}
TEST_CASE(
    "EE idle cancellation retains accepted time and rejects wrong owner") {
  Host host;
  auto clock = make_clock(host, {60, 1, true, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  CHECK_FALSE((*clock)->idle(machine));
  CHECK((*clock)->stats().cost_units == 0);
  REQUIRE((*clock)->bind(machine));
  const auto boundary = machine.ee_next_boundary_fp8;
  host.cancelled = true;
  CHECK_FALSE((*clock)->idle(machine));
  CHECK(machine.ee_cost_fp8 == boundary);
  CHECK((*clock)->stats().idle_cost_units == boundary);
  CHECK((*clock)->stats().cost_units == boundary);
  CHECK((*clock)->stats().retired_instructions == 0);
  CHECK_FALSE((*clock)->idle(machine));
  CHECK((*clock)->stats().idle_cost_units == boundary);
}

TEST_CASE("Weighted Machine quotas preserve fractions and refresh overshoot "
          "within credit") {
  for (const unsigned rate : {50U, 60U}) {
    Host host;
    // Keep enough host credit to isolate the unchanged refresh/overshoot fence.
    auto clock = make_clock(host, {rate, 1, true, 4, 8, ee_clock_hz});
    REQUIRE(clock);
    ReEmotionMachineV1 machine{};
    REQUIRE((*clock)->bind(machine));
    machine.ee_interrupt_pending = REEMOTION_EE_INTERRUPT_LINES;
    const auto budget = std::uint64_t(ee_clock_hz) * 8 / rate;
    CHECK(machine.ee_next_boundary_fp8 == budget);
    const auto observations = host.observations;
    REQUIRE(consume_ee_cost(machine, budget - 1, reemotion_ee_clock_v2) == 0);
    CHECK(host.observations == observations);
    REQUIRE(consume_ee_cost(machine, 18, reemotion_ee_clock_v2) == 0);
    CHECK(machine.ee_cost_fp8 == budget + 17);
    CHECK(machine.ee_next_boundary_fp8 == budget * 2);
    REQUIRE(host.deadlines.size() == 1);
    CHECK(host.deadlines[0] == 2000000000);
    REQUIRE(consume_ee_cost(machine, budget * 3, reemotion_ee_clock_v2) == 0);
    CHECK((*clock)->stats().completed_intervals == 4);
    CHECK(machine.ee_cost_fp8 == budget * 4 + 17);
    CHECK(machine.ee_next_boundary_fp8 == budget * 5);
    CHECK(host.deadlines.size() == 1);
    CHECK(host.observations == observations);
    REQUIRE((*clock)->update(machine));
    CHECK((*clock)->stats().cost_units == machine.ee_cost_fp8);
    CHECK((*clock)->stats().retired_instructions == 0);
    CHECK(machine.ee_interrupt_pending == REEMOTION_EE_INTERRUPT_LINES);
    machine.ee_interrupt_pending = 1;
    CHECK_FALSE((*clock)->update(machine));
    CHECK(reemotion_ee_clock_v2(&machine) == 4);
  }
  Host host;
  auto clock = make_clock(host, {60000, 1001, false, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  for (std::uint64_t frame = 1; frame <= 17; ++frame) {
    const auto boundary = std::uint64_t(static_cast<unsigned __int128>(frame) *
                                        ee_clock_hz * 8 * 1001 / 60000);
    CHECK(machine.ee_next_boundary_fp8 == boundary);
    REQUIRE(consume_ee_cost(machine, boundary - machine.ee_cost_fp8,
                            reemotion_ee_clock_v2) == 0);
    CHECK((*clock)->stats().completed_intervals == frame);
  }
}

TEST_CASE(
    "EE weighted costs refine categories without interpreting keys as cycles") {
  using O = reemotion::ps2::EeOpcode;
  using reemotion::ps2::ee_cost_fp8;
  CHECK(ee_cost_fp8(O::ADDIU, 1) == 9);
  CHECK(ee_cost_fp8(O::LW, 2) == 14);
  CHECK(ee_cost_fp8(O::BEQ, 3) == 11);
  CHECK(ee_cost_fp8(O::JAL, 3) == 9);
  CHECK(ee_cost_fp8(O::MULT1, 1) == 16);
  CHECK(ee_cost_fp8(O::DIVU1, 1) == 112);
  CHECK(ee_cost_fp8(O::ADD_S, 5) == 7);
  CHECK(ee_cost_fp8(O::MADD_S, 5) == 32);
  CHECK(ee_cost_fp8(O::DIV_S, 5) == 48);
  CHECK(ee_cost_fp8(O::RSQRT_S, 5) == 64);
  CHECK(ee_cost_fp8(O::VCALLMS, 6) == 9);
}

TEST_CASE("Weighted clock failures retain accepted cost and reject rebinding") {
  Host host;
  auto clock = make_clock(host, {60, 1, true, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  CHECK_FALSE((*clock)->bind(machine));
  host.cancelled = true;
  const auto boundary = machine.ee_next_boundary_fp8;
  CHECK(consume_ee_cost(machine, boundary + 7, reemotion_ee_clock_v2) == 4);
  CHECK(machine.ee_cost_fp8 == boundary + 7);
  CHECK((*clock)->stats().cost_units == boundary + 7);
  CHECK(machine.ee_next_boundary_fp8 == boundary);
}

TEST_CASE("Fractional EE refresh carries tick and deadline remainders") {
  Host host;
  auto clock = make_clock(host, {60000, 1001});
  REQUIRE(clock);
  // Independent first five NTSC fractional thresholds. The fifth interval
  // receives the carried extra tick; deadlines have their own nanosecond carry.
  constexpr std::uint64_t ticks[] = {4920115, 9840230, 14760345, 19680460,
                                     24600576};
  constexpr std::uint64_t ends[] = {1016683333, 1033366666, 1050050000,
                                    1066733333, 1083416666};
  std::uint64_t previous = 0;
  for (unsigned i = 0; i < 5; ++i) {
    REQUIRE((*clock)->charge(ticks[i] - previous - 1));
    CHECK((*clock)->stats().completed_intervals == i);
    REQUIRE((*clock)->charge(1));
    CHECK((*clock)->stats().completed_intervals == i + 1);
    CHECK(host.deadlines.back() == ends[i]);
    previous = ticks[i];
  }
  // Exactly60000 refresh intervals are1001 seconds, not1000 rounded seconds.
  REQUIRE((*clock)->charge(295206912000ULL - previous));
  CHECK((*clock)->stats().completed_intervals == 60000);
  CHECK(host.deadlines.back() == 1002000000000ULL);
  const auto observations = host.observations;
  REQUIRE((*clock)->charge(1));
  CHECK((*clock)->stats().virtual_ticks == 295206912001ULL);
  CHECK(host.observations == observations);
}

TEST_CASE("EE clock carries overshoot and waits once for a large prefix") {
  Host host;
  auto clock = make_clock(host);
  REQUIRE(clock);
  REQUIRE((*clock)->charge(14745617)); // Three budgets plus17 instructions.
  CHECK((*clock)->stats().completed_intervals == 3);
  CHECK((*clock)->stats().virtual_ticks == 14745617);
  REQUIRE(host.deadlines.size() == 1);
  CHECK(host.deadlines[0] == 1050000000);
  REQUIRE((*clock)->charge(4915182)); // One instruction short of budget4.
  CHECK((*clock)->stats().completed_intervals == 3);
  CHECK(host.deadlines.size() == 1);
  REQUIRE((*clock)->charge(1));
  CHECK((*clock)->stats().completed_intervals == 4);
  CHECK(host.deadlines.back() == 1066666666);
}

TEST_CASE("Host lateness rebases pacing without rewinding EE virtual time") {
  Host host;
  auto clock = make_clock(host);
  REQUIRE(clock);
  host.time = 1100000000;
  REQUIRE((*clock)->charge(4915200));
  CHECK((*clock)->stats().rebases == 1);
  CHECK((*clock)->stats().virtual_ticks == 4915200);
  CHECK((*clock)->stats().completed_intervals == 1);
  CHECK(host.deadlines.empty());
  REQUIRE((*clock)->charge(4915200));
  CHECK(host.deadlines.back() == 1116666667);
  CHECK((*clock)->stats().virtual_ticks == 9830400);
  CHECK((*clock)->stats().rebases == 1);
}

TEST_CASE("Small host lateness preserves the absolute EE frame schedule") {
  Host host;
  auto clock = make_clock(host);
  REQUIRE(clock);
  host.time = 1030000000;
  REQUIRE((*clock)->charge(4915200));
  CHECK(host.deadlines.empty());
  CHECK((*clock)->stats().rebases == 0);
  REQUIRE((*clock)->charge(4915200));
  CHECK(host.deadlines.back() == 1033333333);
}

TEST_CASE("EE lateness threshold preserves rational interval phase") {
  for (unsigned extra : {0u, 1u}) {
    Host host;
    auto clock = make_clock(host);
    REQUIRE(clock);
    host.time = 1083333332 + extra;
    REQUIRE((*clock)->charge(4915200));
    // After interval1, four more rational intervals end at83,333,333 ns.
    CHECK((*clock)->stats().rebases == extra);
  }
}

TEST_CASE(
    "The production EE host binding supports unpaced accounting and stop") {
  auto clock = EeClock::create({50, 1, false});
  REQUIRE(clock);
  REQUIRE((*clock)->charge(5898240));
  CHECK((*clock)->stats().completed_intervals == 1);
  (*clock)->request_stop();
  auto charged = (*clock)->charge(1);
  REQUIRE_FALSE(charged);
  CHECK(charged.error().kind == EeClockErrorKind::stopped);
}

TEST_CASE("Unpaced EE accounting does not query host throughput") {
  Host host;
  EeClockOptions options;
  options.pace = false;
  auto clock = make_clock(host, options);
  REQUIRE(clock);
  REQUIRE((*clock)->charge(4915200));
  REQUIRE((*clock)->charge(17));
  CHECK((*clock)->stats().virtual_ticks == 4915217);
  CHECK((*clock)->stats().completed_intervals == 1);
  CHECK(host.observations == 1);
  CHECK(host.deadlines.empty());
}

TEST_CASE("EE clock rejects invalid options and incomplete host bindings") {
  Host host;
  for (auto options :
       {EeClockOptions{0, 1}, EeClockOptions{60, 0},
        EeClockOptions{60, 1, true, 0}, EeClockOptions{ee_clock_hz + 1, 1},
        EeClockOptions{60, 1, false, 4, 2},
        EeClockOptions{60, 1, false, 4, 16}}) {
    auto clock = make_clock(host, options);
    REQUIRE_FALSE(clock);
    CHECK(clock.error().kind == EeClockErrorKind::invalid_options);
  }
  CHECK(host.observations == 0);
  auto binding = host.binding();
  binding.cancel = nullptr;
  auto clock = EeClock::create({}, &binding);
  REQUIRE_FALSE(clock);
  CHECK(clock.error().kind == EeClockErrorKind::invalid_options);
  host.time = std::uint64_t(std::numeric_limits<std::int64_t>::max()) + 1;
  clock = make_clock(host);
  REQUIRE_FALSE(clock);
  CHECK(clock.error().kind == EeClockErrorKind::host_time);
}

TEST_CASE("EE clock overflow rejects a new delta before accounting it") {
  for (unsigned scale : {1u, 8u}) {
    Host host;
    auto clock = make_clock(host, {60, 1, false, 4, scale});
    REQUIRE(clock);
    REQUIRE((*clock)->charge(std::numeric_limits<std::uint64_t>::max()));
    const auto before = (*clock)->stats();
    CHECK(before.cost_units == UINT64_MAX);
    CHECK(before.virtual_ticks ==
          (scale == 1 ? UINT64_MAX : UINT64_C(0x1fffffffffffffff)));
    auto charged = (*clock)->charge(1);
    REQUIRE_FALSE(charged);
    CHECK(charged.error().kind == EeClockErrorKind::overflow);
    CHECK((*clock)->stats().virtual_ticks == before.virtual_ticks);
    CHECK((*clock)->stats().completed_intervals == before.completed_intervals);
    CHECK(host.observations == 1);
  }
}

TEST_CASE("EE clock cancellation retains committed work without replay") {
  Host host;
  auto clock = make_clock(host);
  REQUIRE(clock);
  host.cancelled = true;
  auto charged = (*clock)->charge(4915200);
  REQUIRE_FALSE(charged);
  CHECK(charged.error().kind == EeClockErrorKind::stopped);
  CHECK((*clock)->stats().retired_instructions == 4915200);
  CHECK((*clock)->stats().completed_intervals == 1);
  charged = (*clock)->charge(1);
  REQUIRE_FALSE(charged);
  CHECK((*clock)->stats().virtual_ticks == 4915200);
  (*clock)->request_stop();
  CHECK(host.cancellations == 1);
}

TEST_CASE("Stopping an EE clock before a charge accepts no new work") {
  Host host;
  auto clock = make_clock(host);
  REQUIRE(clock);
  (*clock)->request_stop();
  (*clock)->request_stop();
  auto charged = (*clock)->charge(1);
  REQUIRE_FALSE(charged);
  CHECK(charged.error().kind == EeClockErrorKind::stopped);
  CHECK((*clock)->stats().virtual_ticks == 0);
  CHECK(host.cancellations == 1);
}

TEST_CASE(
    "EE clock detects backwards time, early waits and deadline overflow") {
  for (unsigned kind = 0; kind < 3; ++kind) {
    Host host;
    if (kind == 2)
      host.time = std::numeric_limits<std::int64_t>::max() - 10;
    auto clock = make_clock(host);
    REQUIRE(clock);
    if (kind == 0)
      --host.time;
    if (kind == 1)
      host.early = true;
    auto charged = (*clock)->charge(4915200);
    REQUIRE_FALSE(charged);
    CHECK(charged.error().kind == (kind == 2 ? EeClockErrorKind::overflow
                                             : EeClockErrorKind::host_time));
    CHECK((*clock)->stats().retired_instructions == 4915200);
    charged = (*clock)->charge(0);
    REQUIRE_FALSE(charged);
    CHECK(charged.error().kind == EeClockErrorKind::stopped);
  }
}

TEST_CASE("An EE stop releases an outstanding absolute host wait") {
  struct BlockingHost {
    std::binary_semaphore entered{0};
    std::mutex mutex;
    std::condition_variable wake;
    bool stopped{};
    static std::uint64_t now(void *) { return 0; }
    static ClockWait wait(void *p, std::uint64_t) {
      auto &self = *static_cast<BlockingHost *>(p);
      std::unique_lock lock(self.mutex);
      self.entered.release();
      self.wake.wait(lock, [&] { return self.stopped; });
      return ClockWait::cancelled;
    }
    static void cancel(void *p) {
      auto &self = *static_cast<BlockingHost *>(p);
      std::lock_guard lock(self.mutex);
      self.stopped = true;
      self.wake.notify_all();
    }
  } host;
  const EeClockHost binding{&host, BlockingHost::now, BlockingHost::wait,
                            BlockingHost::cancel};
  auto clock = EeClock::create({}, &binding);
  REQUIRE(clock);
  bool cancelled = false;
  std::thread worker([&] {
    auto charged = (*clock)->charge(4915200);
    cancelled = !charged && charged.error().kind == EeClockErrorKind::stopped;
  });
  const auto entered = host.entered.try_acquire_for(std::chrono::seconds(2));
  (*clock)->request_stop();
  worker.join();
  REQUIRE(entered);
  CHECK(cancelled);
  CHECK((*clock)->stats().virtual_ticks == 4915200);
}

TEST_CASE("Runtime INTC direct reads refresh hints after late zero-time device "
          "work") {
  auto memory = std::make_unique<detail::SerialMemory>();
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  memory->accepted_cost = &machine.ee_cost_fp8;
  memory->next_boundary = &machine.ee_next_boundary_fp8;
  memory->interrupt_hint = &machine.ee_interrupt_pending;
  REQUIRE(memory->register_clock_tasks(**clock));
  struct Late {
    detail::SerialMemory *memory;
    bool toggle{};
  } late{memory.get()};
  REQUIRE((*clock)->register_task({"late-mask", &late,
                                   [](void *p, std::uint64_t) {
                                     auto &s = *static_cast<Late *>(p);
                                     if (!s.toggle)
                                       return true;
                                     s.toggle = false;
                                     // Later than the usual IOP/SIF hint
                                     // publication, even at equal time.
                                     return s.memory->devices.write(
                                                0x1000f010, 4, 0x200, 0) == 0;
                                   },
                                   nullptr,
                                   [](void *p, std::uint64_t) {
                                     return !static_cast<Late *>(p)->toggle;
                                   }}));
  REQUIRE((*clock)->bind(machine));
  REQUIRE(detail::mmio_write(&memory->view, 0x10000020, 4, 1, 0) == 0);
  REQUIRE(detail::mmio_write(&memory->view, 0x10000010, 4, 0x180, 0) == 0);
  auto read = [&] {
    ReEmotionB128 out = ~ReEmotionB128(0);
    REQUIRE(detail::mmio_read(&memory->view, 0x1000f000, 4, &out) == 0);
    CHECK((out >> 32) == 0);
    return static_cast<std::uint32_t>(out);
  };
  machine.ee_cost_fp8 = 16;
  CHECK(read() == 0x200);
  CHECK(machine.ee_interrupt_pending == 0);
  late.toggle = true;
  REQUIRE((*clock)->charge(0));
  CHECK(machine.ee_interrupt_pending ==
        0); // The late consumer changed the mask.
  CHECK(read() == 0x200);
  CHECK(machine.ee_interrupt_pending == 0x400);
  machine.ee_cost_fp8 = 17;
  CHECK(read() == 0x200);
  CHECK(machine.ee_interrupt_pending == 0x400);
  // Ordinary writes and non-INTC reads still materialize all device work.
  REQUIRE(detail::mmio_write(&memory->view, 0x1000f010, 4, 0x200, 0) == 0);
  CHECK(read() == 0x200);
  CHECK(machine.ee_interrupt_pending == 0);
  REQUIRE(detail::mmio_write(&memory->view, 0x1000f000, 4, 0x200, 0) == 0);
  CHECK(read() == 0);
  ReEmotionB128 out = 0x123456;
  CHECK(detail::mmio_read(&memory->view, 0x1000f000, 8, &out) != 0);
  CHECK(out == 0x123456);
  (*clock)->request_stop();
  CHECK(detail::mmio_read(&memory->view, 0x1000f000, 4, &out) ==
        REEMOTION_HLE_HOST_FAILURE);
  CHECK(out == 0x123456);
}

TEST_CASE("Runtime interrupt snapshot synchronizes all consumers once") {
  auto memory = std::make_unique<detail::SerialMemory>();
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  memory->accepted_cost = &machine.ee_cost_fp8;
  memory->next_boundary = &machine.ee_next_boundary_fp8;
  memory->interrupt_hint = &machine.ee_interrupt_pending;
  REQUIRE(memory->register_clock_tasks(**clock));
  struct Late {
    detail::SerialMemory *memory;
    unsigned calls{};
  } late{memory.get()};
  REQUIRE((*clock)->register_task(
      {"late-interrupt", &late, [](void *p, std::uint64_t) {
         auto &s = *static_cast<Late *>(p);
         ++s.calls;
         // This consumer runs after the ordinary interrupt-hint publisher.
         return s.memory->devices.write(0x1000f010, 4, 0x200, 0) == 0;
       }}));
  REQUIRE((*clock)->bind(machine));
  REQUIRE(memory->devices.write(0x10000020, 4, 1) == 0);
  REQUIRE(memory->devices.write(0x10000010, 4, 0x180) == 0);
  machine.ee_cost_fp8 = 16;
  unsigned intc{}, dma{};
  REQUIRE(memory->read_interrupt_sources(intc, dma));
  CHECK(late.calls == 1);
  CHECK(intc == 0x200);
  CHECK(dma == 0);
  CHECK(machine.ee_interrupt_pending == 0x400);
  CHECK(machine.ee_next_boundary_fp8 > machine.ee_cost_fp8);
  // A same-time snapshot must still process newly accepted owner work.
  REQUIRE(memory->read_interrupt_sources(intc, dma));
  CHECK(late.calls == 2);
  CHECK(intc == 0);
  CHECK(machine.ee_interrupt_pending == 0);
  (*clock)->request_stop();
  intc = dma = 0x12345678;
  CHECK_FALSE(memory->read_interrupt_sources(intc, dma));
  CHECK(intc == 0x12345678);
  CHECK(dma == 0x12345678);
}

TEST_CASE("Product interrupt snapshot honors the published device deadline") {
  auto memory = std::make_unique<detail::SerialMemory>();
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  memory->accepted_cost = &machine.ee_cost_fp8;
  memory->next_boundary = &machine.ee_next_boundary_fp8;
  memory->interrupt_hint = &machine.ee_interrupt_pending;
  REQUIRE(memory->register_clock_tasks(**clock));
  REQUIRE((*clock)->bind(machine));
  REQUIRE(memory->devices.write(0x10000020, 4, 1) == 0);
  REQUIRE(memory->devices.write(0x10000010, 4, 0x180) == 0);
  REQUIRE(memory->devices.write(0x1000f010, 4, 0x200) == 0);
  memory->schedule_event();
  unsigned intc{}, dma{};
  REQUIRE(memory->read_interrupt_sources(intc, dma));
  CHECK(machine.ee_next_boundary_fp8 == 16);
  memory->local_device_io_enabled = true;
  machine.ee_cost_fp8 = 15;
  REQUIRE(memory->read_interrupt_sources(intc, dma));
  CHECK(intc == 0);
  CHECK(dma == 0);
  CHECK((*clock)->stats().cost_units == 0); // No premature registry/IOP turn.
  machine.ee_cost_fp8 = 16;
  REQUIRE(memory->read_interrupt_sources(intc, dma));
  CHECK(intc == 0x200);
  CHECK((*clock)->stats().cost_units == 16);
  CHECK(machine.ee_interrupt_pending == 0x400);
  REQUIRE(detail::mmio_write(&memory->view, 0x1000f000, 4, 0x200, 0) == 0);
  REQUIRE(memory->read_interrupt_sources(intc, dma));
  CHECK(intc == 0);
  CHECK(machine.ee_interrupt_pending == 0);
}

TEST_CASE(
    "INTC observation horizon preserves UINT64_MAX and wider rational edges") {
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  struct Edge {
    unsigned advances{}, observations{};
  } edge;
  REQUIRE((*clock)->register_task({"maximum", &edge,
                                   [](void *p, std::uint64_t) {
                                     ++static_cast<Edge *>(p)->advances;
                                     return true;
                                   },
                                   [](void *, std::uint64_t cost) {
                                     return cost < UINT64_MAX ? UINT64_MAX : 0;
                                   },
                                   [](void *p, std::uint64_t) {
                                     ++static_cast<Edge *>(p)->observations;
                                     return true;
                                   }}));
  // First crossing retains ordinary pacing-boundary semantics. Next advance
  // certifies the representable device edge, before a wider refresh edge.
  REQUIRE((*clock)->synchronize_intc(UINT64_MAX - 2));
  REQUIRE((*clock)->synchronize_intc(UINT64_MAX - 2));
  CHECK(edge.advances == 2);
  std::uint64_t boundary{};
  REQUIRE((*clock)->synchronize_intc(UINT64_MAX - 1, &boundary));
  CHECK(boundary == UINT64_MAX);
  CHECK(edge.observations == 1);
  REQUIRE((*clock)->synchronize_intc(UINT64_MAX));
  CHECK(edge.advances == 3); // Equality cannot reuse the interval.
  REQUIRE((*clock)->synchronize_intc(UINT64_MAX));
  CHECK(edge.advances == 4); // Unrepresentable future horizon stays ordinary.
  CHECK((*clock)->stats().cost_units == UINT64_MAX);
}

TEST_CASE(
    "INTC composite observation covers exactly the registered consumers") {
  struct Group {
    struct Part {
      Group *group;
      unsigned id;
      static bool advance(void *p, std::uint64_t) {
        auto &s = *static_cast<Part *>(p);
        s.group->events.push_back(10 + s.id);
        return true;
      }
      static bool observe(void *p, std::uint64_t) {
        auto &s = *static_cast<Part *>(p);
        s.group->events.push_back(s.id);
        return s.group->deny != s.id;
      }
    } parts[3]{{this, 1}, {this, 2}, {this, 3}};
    std::vector<unsigned> events;
    unsigned composites{}, deny{};
    static bool observe(void *p, std::uint64_t cost) {
      auto &s = *static_cast<Group *>(p);
      ++s.composites;
      return Part::observe(&s.parts[0], cost) &&
             Part::observe(&s.parts[1], cost);
    }
    static std::uint64_t next(void *, std::uint64_t) { return 0; }
  } group;
  bool earlier = false, later = false, missing = false;
  SUBCASE("exact coverage") {}
  SUBCASE("consumer registered earlier") { earlier = true; }
  SUBCASE("consumer registered later") { later = true; }
  SUBCASE("consumer without passive capability") { missing = true; }
  SUBCASE("decline preserves order and ordinary fallback") { group.deny = 2; }
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  const EeClockTask extra{"third", &group.parts[2], Group::Part::advance,
                          nullptr, Group::Part::observe};
  if (earlier)
    REQUIRE((*clock)->register_task(extra));
  const std::array tasks{
      EeClockTask{"first", &group.parts[0], Group::Part::advance, nullptr,
                  Group::Part::observe},
      EeClockTask{"second", &group.parts[1], Group::Part::advance, nullptr,
                  missing ? nullptr : Group::Part::observe}};
  for (const auto &task : tasks)
    REQUIRE((*clock)->register_task(task));
  // An omitted or altered task is never a certificate for this registry.
  CHECK_FALSE(
      (*clock)->set_intc_observer({tasks.data(), 1}, &group, Group::observe));
  for (unsigned field = 0; field < 5; ++field) {
    auto wrong = tasks;
    if (field == 0)
      wrong[0].name = "wrong";
    if (field == 1)
      wrong[0].opaque = nullptr;
    if (field == 2)
      wrong[0].advance = nullptr;
    if (field == 3)
      wrong[0].next = Group::next;
    if (field == 4)
      wrong[0].observe_intc = nullptr;
    CHECK_FALSE((*clock)->set_intc_observer(wrong, &group, Group::observe));
  }
  CHECK((*clock)->set_intc_observer(tasks, &group, Group::observe) ==
        (!earlier && !missing));
  if (later) {
    REQUIRE((*clock)->register_task(extra));
    CHECK_FALSE((*clock)->set_intc_observer(tasks, &group, Group::observe));
  }
  REQUIRE((*clock)->synchronize_intc(8));
  group.events.clear();
  REQUIRE((*clock)->synchronize_intc(16));
  CHECK(group.composites == (!earlier && !later && !missing ? 1 : 0));
  const auto expected = missing      ? std::vector<unsigned>{11, 12}
                        : earlier    ? std::vector<unsigned>{3, 1, 2}
                        : later      ? std::vector<unsigned>{1, 2, 3}
                        : group.deny ? std::vector<unsigned>{1, 2, 11, 12}
                                     : std::vector<unsigned>{1, 2};
  CHECK(group.events == expected);
  CHECK((*clock)->stats().cost_units == 16);
  CHECK_FALSE((*clock)->set_intc_observer(tasks, &group, Group::observe));
}

TEST_CASE(
    "Polling idle quantum bounds advancement without moving real deadlines") {
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  machine.ee_cost_fp8 = 16;
  const auto edge = machine.ee_next_boundary_fp8;
  auto no_time = (*clock)->idle(machine, 0);
  CHECK_FALSE(no_time);
  CHECK((*clock)->stats().cost_units == 0);
  REQUIRE((*clock)->idle(machine, 64 * 1024));
  CHECK(machine.ee_cost_fp8 == 16 + 64 * 1024);
  CHECK((*clock)->stats().idle_cost_units == 64 * 1024);
  CHECK(machine.ee_next_boundary_fp8 == edge);
  CHECK(machine.ee_cost_fp8 < machine.ee_next_boundary_fp8);
}

TEST_CASE(
    "Bounded polling import advances real events and caps owner handoff") {
  Host host;
  auto clock = make_clock(host, {60, 1, false, 4, 8});
  REQUIRE(clock);
  ClockTaskProbe device;
  device.deadline = 1000000;
  EeClockTask task{"poll-device", &device, ClockTaskProbe::advance,
                   ClockTaskProbe::next};
  REQUIRE((*clock)->register_task(task));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  std::uint64_t accepted = 123;
  CHECK(reemotion_ee_poll_wait_v1(&machine, 800000, &accepted) == 0);
  CHECK(accepted == 65536);
  CHECK(device.time == 65536);
  CHECK((*clock)->stats().idle_cost_units == 65536);
  CHECK((*clock)->stats().retired_instructions == 0);
  device.deadline = machine.ee_cost_fp8 + 37;
  CHECK(reemotion_ee_poll_wait_v1(&machine, 500, &accepted) == 0);
  CHECK(accepted == 37);
  CHECK(device.time == 65573);
  CHECK(device.deadline == 65653); // The real callback consumed the event.
  CHECK(reemotion_ee_poll_wait_v1(&machine, 11, &accepted) == 0);
  CHECK(accepted == 11);
  (*clock)->request_stop();
  CHECK(reemotion_ee_poll_wait_v1(&machine, 100, &accepted) != 0);
  CHECK(accepted == 0);
  CHECK(reemotion_ee_poll_wait_v1(nullptr, 100, &accepted) != 0);
  CHECK(reemotion_ee_poll_wait_v1(&machine, 100, nullptr) != 0);
}

TEST_CASE("EE clock pause checkpoints follow accounting including passive "
          "observations") {
  Host host;
  ClockTaskProbe device;
  auto clock = make_clock(host, {60, 1, false});
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(device.task("device")));
  struct Checkpoint {
    EeClock *clock;
    unsigned calls{};
    bool stop{};
    static bool call(void *p) {
      auto &s = *static_cast<Checkpoint *>(p);
      ++s.calls;
      CHECK(s.clock->stats().cost_units >= 10);
      return !s.stop;
    }
  } checkpoint{clock->get()};
  REQUIRE((*clock)->set_execution_checkpoint(&checkpoint, Checkpoint::call));
  CHECK_FALSE(
      (*clock)->set_execution_checkpoint(&checkpoint, Checkpoint::call));
  REQUIRE((*clock)->charge(10));
  CHECK(checkpoint.calls == 1);
  REQUIRE((*clock)->synchronize_intc(11));
  CHECK(checkpoint.calls == 2);
  REQUIRE((*clock)->synchronize_ipu_control(12));
  CHECK(checkpoint.calls == 3);
  checkpoint.stop = true;
  CHECK_FALSE((*clock)->synchronize_intc(13));
  CHECK((*clock)->stats().cost_units == 13);
}
