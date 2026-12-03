#include "reemotion/support/profiling.hpp"
#include "reemotion/support/binary_profiling.hpp"
#include <algorithm>
#include <mutex>

namespace reemotion::profiling {
bool enabled() noexcept { return REEMOTION_ENABLE_PROFILING != 0; }
namespace {
#if REEMOTION_ENABLE_PROFILING
struct Collector {
  std::mutex mutex;
  RuntimeStatistics totals{};
  static Collector &instance() {
    static Collector collector;
    return collector;
  }
};
#endif
} // namespace
RuntimeStatistics runtime_statistics() {
#if REEMOTION_ENABLE_PROFILING
  auto &collector = Collector::instance();
  std::lock_guard lock(collector.mutex);
  return collector.totals;
#else
  return {};
#endif
}
void publish(const RuntimeStatistics &values) {
#if REEMOTION_ENABLE_PROFILING
  std::array<BinaryRecord, runtime_metric_count> records{};
  for (std::uint32_t i = 0; i < runtime_metric_count; ++i)
    records[i] = {.type = RecordType::metric, .site = i, .value0 = values[i]};
  publish_binary(records);
  auto &collector = Collector::instance();
  std::lock_guard lock(collector.mutex);
  for (std::uint32_t i = 0; i < runtime_metric_count; ++i)
    if (i == static_cast<unsigned>(RuntimeMetric::ipu_queue_high_water) ||
        i == static_cast<unsigned>(RuntimeMetric::cdvd_cache_high_water))
      collector.totals[i] = std::max(collector.totals[i], values[i]);
    else
      collector.totals[i] += values[i];
#else
  (void)values;
#endif
}
const char *metric_name(RuntimeMetric metric) noexcept {
  constexpr const char *names[]{"iop.advance_calls",
                                "iop.zero_budget",
                                "iop.one_budget",
                                "iop.budget_ticks",
                                "iop.iterations",
                                "iop.idle_iterations",
                                "iop.thread_visits",
                                "iop.deadline_queries",
                                "iop.work_queries",
                                "iop.native_calls",
                                "iop.sample_count",
                                "iop.sample_ns",
                                "iop.idle_fast_calls",
                                "iop.idle_fast_ticks",
                                "clock.advance_calls",
                                "clock.sample_count",
                                "clock.devices_ns",
                                "clock.vif1_ns",
                                "clock.gs_ns",
                                "clock.iop_ns",
                                "clock.deadlines_ns",
                                "clock.intc_observations",
                                "clock.intc_attempts",
                                "clock.intc_sample_count",
                                "clock.intc_sample_ns",
                                "clock.pacing_samples",
                                "clock.pacing_intervals",
                                "clock.pacing_nominal_ns",
                                "clock.pacing_work_ns",
                                "clock.pacing_slack_samples",
                                "clock.pacing_slack_ns",
                                "clock.pacing_late_samples",
                                "clock.pacing_late_ns",
                                "clock.pacing_wait_samples",
                                "clock.pacing_wait_ns",
                                "clock.pacing_wake_late_ns",
                                "clock.pacing_wait_cancelled",
                                "clock.pacing_rebases",
                                "clock.idle_advances",
                                "clock.idle_cost_units",
                                "audio.render_calls",
                                "audio.generated_frames",
                                "audio.output_blocks",
                                "audio.dropped_blocks",
                                "clock.ipu_observations",
                                "clock.ipu_attempts",
                                "clock.ipu_sample_count",
                                "clock.ipu_sample_ns",
                                "clock.ipu_ns",
                                "ipu.commands",
                                "ipu.macroblocks",
                                "ipu.input_bytes",
                                "ipu.output_bytes",
                                "ipu.decode_ns",
                                "ipu.convert_ns",
                                "ipu.wait_input",
                                "ipu.wait_output",
                                "ipu.sync_wait_ns",
                                "ipu.queue_high_water",
                                "ipu.write_batches",
                                "ipu.batched_writes",
                                "ipu.exchanges",
                                "ipu.local_batches",
                                "ipu.local_writes",
                                "ipu.local_exchanges",
                                "ipu.dma_accepted_bytes",
                                "ipu.dma_produced_bytes",
                                "cdvd.ready_sectors",
                                "cdvd.dma_sectors",
                                "cdvd.cache_high_water",
                                "cdvd.stream_read_calls",
                                "cdvd.stream_empty_reads",
                                "cdvd.stream_full_stalls"};
  static_assert(std::size(names) == runtime_metric_count);
  const auto i = static_cast<std::uint32_t>(metric);
  return i < runtime_metric_count ? names[i] : "unknown";
}
} // namespace reemotion::profiling
