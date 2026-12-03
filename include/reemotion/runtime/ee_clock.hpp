#pragma once

#include "reemotion/runtime/clock_source.hpp"
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/support/fixed_point.hpp"
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace reemotion::runtime {
// Three fractional bits: the C ABI stores this type's raw uint64_t value.
using EeClockTicks = support::FixedPoint<std::uint64_t, 3>;
inline constexpr std::uint32_t ee_clock_hz = 294912000;
struct EeClockOptions {
  std::uint32_t refresh_numerator = 60;
  std::uint32_t refresh_denominator = 1;
  // Host waits grant execution credit to a bound weighted Machine. Virtual
  // cost still comes from committed guest work; disabling waits is free-run.
  bool pace = true;
  std::uint32_t late_interval_limit = 4;
  // Policy1 diagnostic core uses 1; production weighted EE execution uses 8.
  std::uint32_t cost_units_per_tick = 1;
  // Paced, bound production execution refills from monotonic elapsed time in
  // batches. Default is1ms of EE ticks. Device event fences remain separate.
  std::uint64_t minimum_execution_ticks = ee_clock_hz / 1000;
};

using EeClockWaitResult = ClockWaitResult;

// Optional borrowed host-time binding, chiefly for deterministic tests. All
// times are monotonic nanoseconds in [0, INT64_MAX]. wait_until must block to
// the absolute deadline, distinguish cancellation from failure, and report
// ready only after reaching the deadline. cancel must be safe
// concurrently with wait_until and must release an outstanding wait. Callbacks
// and their opaque owner outlive the clock, including request_stop calls.
using EeClockHost = ClockSourceHost;

// Borrowed, single-owner time consumer. Callbacks and name outlive the clock.
// advance observes absolute accepted cost, including zero-delta
// synchronizations. Optional next returns an absolute cost deadline (0 means
// none), in the same units as this clock. Advance must consume every deadline
// through that time. next is a query only; it must not advance work. Callbacks
// cannot reenter the clock, execute EE callbacks or retain EE context.
struct EeClockTask {
  std::string_view name;
  void *opaque{};
  bool (*advance)(void *, std::uint64_t){};
  std::uint64_t (*next)(void *, std::uint64_t){};
  // Optional read-only INTC observation. True certifies no observable work
  // through this absolute cost; passive accounting must be exact/idempotent.
  // False leaves passive time unchanged. Idempotent input sampling is allowed.
  // Earlier successful callbacks may be
  // repeated by ordinary advancement. No guest work/publication is allowed.
  bool (*observe_intc)(void *, std::uint64_t){};
};

enum class EeClockErrorKind {
  invalid_options,
  overflow,
  host_time,
  stopped,
  task_failure
};
struct EeClockError {
  EeClockErrorKind kind;
  std::string message;
};
struct EeClockStats {
  std::uint64_t retired_instructions{}, virtual_ticks{}, completed_intervals{};
  std::uint64_t waits{}, rebases{};
  std::uint64_t cost_units{};
  // Included in cost_units/virtual_ticks, never counted as retired guest work.
  std::uint64_t idle_cost_units{};
  std::uint64_t execution_refills{}, execution_granted_cost{},
      execution_waits{}, execution_wait_ns{};
};

// One execution owner serializes charge/stats and keeps the clock alive until
// all execution calls have returned. Only request_stop is concurrently
// callable; stopping releases a wait but never authorizes unloading an active
// native stack. Diagnostic policy1 charges one tick per original instruction;
// production policy2 uses eight weighted units per tick. cost_key is a
// category, not a cycle count; VU availability steps remain independent. See
// doc/ee-clock.md.
class EeClock {
  Result<void, EeClockError> advance_committed(std::uint64_t);
  Result<void, EeClockError> refill_execution(bool maintain = true);
  template <bool Ipu>
  Result<void, EeClockError>
  synchronize_observation(std::uint64_t, std::uint64_t *, std::uint64_t *);
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit EeClock(std::unique_ptr<Impl>);

public:
  ~EeClock();
  EeClock(const EeClock &) = delete;
  EeClock &operator=(const EeClock &) = delete;
  [[nodiscard]] static Result<std::unique_ptr<EeClock>, EeClockError>
  create(const EeClockOptions & = {}, const EeClockHost * = nullptr);

  // Startup-only registration, sealed by bind or first time acceptance. Tasks
  // advance in registration order before host pacing. No execution-time storage
  // allocation or cross-thread registration/removal is supported.
  static constexpr std::size_t task_capacity = 16;
  [[nodiscard]] Result<void, EeClockError> register_task(const EeClockTask &);
  // Startup-only owner checkpoint after committed device accounting, including
  // passive observations. May retain this call while Runtime is paused.
  [[nodiscard]] bool set_execution_checkpoint(void *,
                                              bool (*)(void *)) noexcept;

  // Optional same-order composite proof for exactly the supplied registry.
  // Installation checks every task field and capability; later registration
  // revokes it. Failure leaves the generic per-consumer path available. Only
  // owner/callback are retained, with the same lifetime rules as task
  // callbacks.
  [[nodiscard]] bool
  set_intc_observer(std::span<const EeClockTask>, void *owner,
                    bool (*observe_all)(void *, std::uint64_t)) noexcept;

  // Accepts newly committed work exactly once. Stop/overflow before acceptance
  // leave counters unchanged. Cancellation or host-time failure after
  // acceptance retains charged ticks: callers must terminate, never replay that
  // prefix. With execution credit remaining, bookkeeping performs no host
  // query or wait. Empty credit is refilled from elapsed monotonic time only
  // after a complete minimum batch is available. Consumers retain their own
  // work costs; maintenance while awaiting credit accepts zero new EE cost.
  [[nodiscard]] Result<void, EeClockError> charge(std::uint64_t cost_units);
  // Synchronize observations (MMIO and completed SIF sends) through the same
  // task/accounting/pacing path. Repeated absolute times do not recharge work;
  // tasks still run so newly queued cooperative work can make progress.
  // Optional output reuses the deadline validation performed by this advance;
  // it is written only on success. Query again after changing device state.
  [[nodiscard]] Result<void, EeClockError>
  synchronize(std::uint64_t absolute_cost,
              std::uint64_t *next_boundary = nullptr);
  // B32 INTC_STAT, or the explicitly certified IPU_CTRL snapshot below. All
  // consumers must explicitly certify the interval; otherwise use ordinary
  // synchronization. Guest work/cost is never skipped. Other register
  // reads/writes must use synchronize(). Optional generation is published only
  // on success. Equal generations across INTC observations certify no
  // intervening ordinary advancement. Consumers may reuse device-derived hints;
  // UINT64_MAX disables reuse after saturation.
  [[nodiscard]] Result<void, EeClockError>
  synchronize_intc(std::uint64_t absolute_cost,
                   std::uint64_t *next_boundary = nullptr,
                   std::uint64_t *observation_generation = nullptr);
  // Same complete registry proof; IPU's consumer must certify no pending
  // command/DMA effect. This observes the EE-owned device state.
  [[nodiscard]] Result<void, EeClockError>
  synchronize_ipu_control(std::uint64_t absolute_cost,
                          std::uint64_t *boundary = nullptr,
                          std::uint64_t *generation = nullptr);
  // Absolute boundary in the configured units: the earlier of refresh and a
  // registered task deadline. Providers retain device state and pending causes.
  [[nodiscard]] Result<std::uint64_t, EeClockError> next_boundary() const;
  // A Clock accepts only one binding attempt after Machine validation, even
  // when no virtual cost has been consumed or initial funding later fails.
  // Bind a fresh Machine to this borrowed service; update accepts its already
  // accumulated cost once, including the final under-budget execution prefix.
  [[nodiscard]] Result<void, EeClockError> bind(ReEmotionMachineV1 &);
  [[nodiscard]] Result<void, EeClockError> update(ReEmotionMachineV1 &);
  // The scheduler calls this only with no ready EE thread and a real eligible
  // wake source. Accept pending work, then advance to the next device/frame
  // boundary using the same pacing/cancellation path. Accepted idle time is
  // retained on failure; the suspended syscall must never be replayed.
  [[nodiscard]] Result<void, EeClockError>
  idle(ReEmotionMachineV1 &, std::uint64_t max_cost_units = UINT64_MAX);
  [[nodiscard]] EeClockStats stats() const noexcept;
  void request_stop() noexcept;
};
} // namespace reemotion::runtime
