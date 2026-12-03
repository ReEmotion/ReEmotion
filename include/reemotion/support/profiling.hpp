#pragma once
#include <array>
#include <cstdint>

namespace reemotion::profiling {
// Immutable library build configuration. This query does not collect, submit,
// wait, or inspect another module's owner-confined state.
bool enabled() noexcept;
// Legacy sampled-duration IDs remain reserved for reading old captures.
// New duration evidence is appended through profiling_trace.hpp.
enum class RuntimeMetric : std::uint32_t {
  iop_advance_calls,
  iop_zero_budget,
  iop_one_budget,
  iop_budget_ticks,
  iop_iterations,
  iop_idle_iterations,
  iop_thread_visits,
  iop_deadline_queries,
  iop_work_queries,
  iop_native_calls,
  iop_sample_count,
  iop_sample_ns,
  iop_idle_fast_calls,
  iop_idle_fast_ticks,
  clock_advance_calls,
  clock_sample_count,
  clock_devices_ns,
  clock_vif1_ns,
  clock_gs_ns,
  clock_iop_ns,
  clock_deadlines_ns,
  clock_intc_observations,
  clock_intc_attempts,
  clock_intc_sample_count,
  clock_intc_sample_ns,
  clock_pacing_samples,
  clock_pacing_intervals,
  clock_pacing_nominal_ns,
  clock_pacing_work_ns,
  clock_pacing_slack_samples,
  clock_pacing_slack_ns,
  clock_pacing_late_samples,
  clock_pacing_late_ns,
  clock_pacing_wait_samples,
  clock_pacing_wait_ns,
  clock_pacing_wake_late_ns,
  clock_pacing_wait_cancelled,
  clock_pacing_rebases,
  clock_idle_advances,
  clock_idle_cost_units,
  audio_render_calls,
  audio_generated_frames,
  audio_output_blocks,
  audio_dropped_blocks,
  clock_ipu_observations,
  clock_ipu_attempts,
  clock_ipu_sample_count,
  clock_ipu_sample_ns,
  clock_ipu_ns,
  ipu_commands,
  ipu_macroblocks,
  ipu_input_bytes,
  ipu_output_bytes,
  ipu_decode_ns,
  ipu_convert_ns,
  ipu_wait_input,
  ipu_wait_output,
  ipu_sync_wait_ns,
  ipu_queue_high_water,
  ipu_write_batches,
  ipu_batched_writes,
  ipu_exchanges,
  ipu_local_batches,
  ipu_local_writes,
  ipu_local_exchanges,
  ipu_dma_accepted_bytes,
  ipu_dma_produced_bytes,
  cdvd_ready_sectors,
  cdvd_dma_sectors,
  cdvd_cache_high_water,
  cdvd_stream_read_calls,
  cdvd_stream_empty_reads,
  cdvd_stream_full_stalls,
  count
};
inline constexpr auto runtime_metric_count =
    static_cast<std::uint32_t>(RuntimeMetric::count);
using RuntimeStatistics = std::array<std::uint64_t, runtime_metric_count>;
// Process singleton receives owner-local snapshots only at reset/teardown.
// No atomic operations, mutexes or shared collection on the instruction path.
RuntimeStatistics runtime_statistics();
const char *metric_name(RuntimeMetric) noexcept;
class RuntimeCounters {
#if REEMOTION_ENABLE_PROFILING
  RuntimeStatistics values_{};
#endif
public:
  std::uint64_t add(RuntimeMetric metric, std::uint64_t value = 1) noexcept {
#if REEMOTION_ENABLE_PROFILING
    return values_[static_cast<std::uint32_t>(metric)] += value;
#else
    (void)metric;
    (void)value;
    return 0;
#endif
  }
  void maximum(RuntimeMetric metric, std::uint64_t value) noexcept {
#if REEMOTION_ENABLE_PROFILING
    auto &current = values_[static_cast<unsigned>(metric)];
    if (value > current)
      current = value;
#else
    (void)metric;
    (void)value;
#endif
  }
  RuntimeStatistics take() noexcept {
#if REEMOTION_ENABLE_PROFILING
    auto result = values_;
    values_ = {};
    return result;
#else
    return {};
#endif
  }
};
// Adds a completed snapshot to the singleton; no-op in disabled builds.
void publish(const RuntimeStatistics &);
} // namespace reemotion::profiling
