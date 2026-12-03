#include "reemotion/support/profiling_trace.hpp"
#include "profiling_trace_test.hpp"
#include "reemotion/runtime/profiling_abi.h"
#include "reemotion/support/binary_profiling.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <new>
#include <thread>
#include <time.h>
#include <unistd.h>

namespace reemotion::profiling {
const char *point_kind_name(std::uint32_t kind) noexcept {
  switch (static_cast<PointKind>(kind)) {
  case PointKind::ee_region:
    return "ee-region";
  case PointKind::iop_region:
    return "iop-region";
  case PointKind::mmio_read:
    return "mmio-read";
  case PointKind::mmio_write:
    return "mmio-write";
  case PointKind::clock:
    return "clock";
  case PointKind::interrupt:
    return "interrupt";
  case PointKind::hle:
    return "hle";
  case PointKind::vu0:
    return "vu0";
  case PointKind::execution:
    return "execution";
  case PointKind::ee_native:
    return "ee-native";
  case PointKind::ee_interpreter:
    return "ee-interpreter";
  case PointKind::devices:
    return "devices";
  case PointKind::vif1:
    return "vif1";
  case PointKind::gs:
    return "gs";
  case PointKind::iop:
    return "iop";
  case PointKind::ipu:
    return "ipu";
  case PointKind::deadlines:
    return "deadlines";
  case PointKind::pacing:
    return "pacing";
  case PointKind::ipu_decode:
    return "ipu-decode";
  case PointKind::ipu_convert:
    return "ipu-convert";
  case PointKind::audio:
    return "audio";
  case PointKind::cdvd:
    return "cdvd";
  case PointKind::iop_dispatch:
    return "iop-dispatch";
  case PointKind::runtime_mmio_read:
    return "runtime-mmio-read";
  case PointKind::runtime_mmio_write:
    return "runtime-mmio-write";
  case PointKind::ipu_blocks:
    return "ipu-blocks";
  case PointKind::ipu_layout:
    return "ipu-layout";
  case PointKind::spr_dma:
    return "spr-dma";
  case PointKind::iop_native_execute:
    return "iop-native-execute";
  case PointKind::iop_import:
    return "iop-import";
  case PointKind::package_helper:
    return "package-helper";
  case PointKind::package_helper_result:
    return "package-helper-result";
  case PointKind::iop_sync:
    return "iop-sync";
  case PointKind::iop_time:
    return "iop-time";
  case PointKind::iop_schedule:
    return "iop-schedule";
  case PointKind::iop_thread:
    return "iop-thread";
  case PointKind::iop_thread_time:
    return "iop-thread-time";
  case PointKind::iop_rpc:
    return "iop-rpc";
  case PointKind::iop_rpc_time:
    return "iop-rpc-time";
  case PointKind::iop_rpc_method:
    return "iop-rpc-method";
  case PointKind::ee_point:
    return "ee-point";
  }
  return "unknown";
}
#if REEMOTION_ENABLE_PROFILING
namespace {
std::atomic<std::uint64_t> sessions{1};
std::atomic<std::uint64_t> published_anchor{};
thread_local TraceSession::Impl *current = nullptr;
bool time(clockid_t clock, std::uint64_t &value) noexcept {
  timespec t{};
  if (::clock_gettime(clock, &t) || t.tv_sec < 0 || t.tv_nsec < 0 ||
      t.tv_nsec >= 1000000000 ||
      std::uint64_t(t.tv_sec) >
          (UINT64_MAX - std::uint64_t(t.tv_nsec)) / 1000000000)
    return false;
  value = std::uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
  return true;
}
} // namespace
struct TraceSession::Impl {
  TraceDiagnostics stats;
  bool finished{};
  struct Coverage {
    struct Address {
      std::uint64_t value{}, count{};
    };
    struct Site {
      std::uint32_t pc{};
      std::uint16_t kind{}, width{};
      std::uint64_t count{}, minimum{}, maximum{}, previous{}, repeated{},
          other{};
      std::array<Address, 4> addresses{};
    };
    std::array<Site, 32768> sites{};
    std::array<std::uint16_t, 65536> index{};
    unsigned used{};
    std::uint64_t dropped{};
    void access(unsigned kind, unsigned width, std::uint32_t pc,
                std::uint64_t address) {
      auto hash = (std::uint64_t(pc) << 16) | (kind << 8) | width;
      hash ^= hash >> 30;
      hash *= 0xbf58476d1ce4e5b9ULL;
      hash ^= hash >> 27;
      hash *= 0x94d049bb133111ebULL;
      hash ^= hash >> 31;
      for (unsigned probe = 0; probe < 64; ++probe) {
        auto &slot = index[(hash + probe) & 65535];
        if (!slot) {
          if (used == sites.size())
            break;
          slot = ++used;
          auto &r = sites[slot - 1];
          r.pc = pc;
          r.kind = kind;
          r.width = width;
          r.minimum = r.maximum = address;
        }
        auto &r = sites[slot - 1];
        if (r.pc != pc || r.kind != kind || r.width != width)
          continue;
        r.repeated += r.count && r.previous == address;
        ++r.count;
        r.previous = address;
        r.minimum = std::min(r.minimum, address);
        r.maximum = std::max(r.maximum, address);
        for (auto &sample : r.addresses)
          if (!sample.count || sample.value == address) {
            sample.value = address;
            ++sample.count;
            return;
          }
        ++r.other;
        return;
      }
      ++dropped;
    }
  };
  std::uint64_t trace_sequence{}, virtual_ns{};
  bool tracing = binary_active();
  CaptureWindow window = binary_window_bounds();
  const std::uint64_t *cost{};
  std::uint64_t rate{};
  std::uint64_t virtual_time() const {
    return cost ? std::uint64_t((__uint128_t(*cost) * 1000000000) / rate)
                : virtual_ns;
  }
  bool selected(std::uint32_t kind) const {
    return kind < 64 && (window.point_kinds & (std::uint64_t(1) << kind));
  }
  bool collecting() const {
    const auto ns = virtual_time();
    return ns >= window.start && ns < window.end;
  }
  std::unique_ptr<Coverage> coverage;
  bool coverage_requested{};
  void record(BinaryRecord r, std::uint64_t generation = 0) {
    r.stream = stats.session;
    if (!r.sequence)
      r.sequence = ++trace_sequence;
    publish_binary({&r, 1}, generation);
  }
  struct Span {
    std::uint64_t token{}, identity{}, generation{};
    std::uint32_t kind{}, site{};
  };
  std::array<Span, 64> spans{};
  std::uint64_t sequence{};
  const std::thread::id owner = std::this_thread::get_id();
  Impl *previous{};
};
#endif
void detail::TraceTestAccess::set_sequence(TraceSession &session,
                                           std::uint64_t value) {
#if REEMOTION_ENABLE_PROFILING
  if (!session.impl_ || current != session.impl_.get() ||
      value >= (std::uint64_t(1) << 42))
    std::abort();
  for (const auto &span : session.impl_->spans)
    if (span.token)
      std::abort();
  session.impl_->sequence = value;
#else
  (void)session;
  (void)value;
#endif
}
TraceClockContext::TraceClockContext(const std::uint64_t &cost,
                                     std::uint64_t rate) {
#if REEMOTION_ENABLE_PROFILING
  if (!current)
    return;
  if (!rate)
    std::abort();
  owner_ = current;
  previous_ = current->cost;
  previous_rate_ = current->rate;
  current->cost = &cost;
  current->rate = rate;
#else
  (void)cost;
  (void)rate;
#endif
}
TraceClockContext::~TraceClockContext() {
#if REEMOTION_ENABLE_PROFILING
  if (!owner_)
    return;
  if (current != owner_)
    std::abort();
  current->cost = previous_;
  current->rate = previous_rate_;
#endif
}
std::uint64_t last_virtual_anchor() noexcept {
#if REEMOTION_ENABLE_PROFILING
  return published_anchor.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}
void sync_trace_anchor() noexcept {
#if REEMOTION_ENABLE_PROFILING
  if (current && !current->cost) {
    current->virtual_ns = last_virtual_anchor();
    if (std::none_of(current->spans.begin(), current->spans.end(),
                     [](const auto &s) { return s.token != 0; })) {
      current->tracing = binary_active();
      current->window = binary_window_bounds();
    }
  }
#endif
}
bool trace_session_active() noexcept {
#if REEMOTION_ENABLE_PROFILING
  return current != nullptr;
#else
  return false;
#endif
}
TraceSession::TraceSession(bool enable, bool access_coverage) {
#if REEMOTION_ENABLE_PROFILING
  if (!enable)
    return;
  const auto id = sessions.fetch_add(1);
  if (!id || id > UINT16_MAX)
    return;
  impl_.reset(new (std::nothrow) Impl);
  if (!impl_)
    return;
  impl_->stats.session = id;
  impl_->coverage_requested = access_coverage && impl_->tracing;
  if (impl_->coverage_requested)
    impl_->coverage.reset(new (std::nothrow) Impl::Coverage);
  impl_->previous = current;
  current = impl_.get();
  impl_->record({.type = RecordType::configuration,
                 .kind = 2,
                 .identity = impl_->window.point_kinds});
  impl_->record({.type = RecordType::configuration,
                 .kind = 1,
                 .identity = std::uint64_t(::gettid())});
#else
  (void)enable;
  (void)access_coverage;
#endif
}
TraceSession::~TraceSession() { finish(); }
bool TraceSession::active() const noexcept {
#if REEMOTION_ENABLE_PROFILING
  return impl_ && !impl_->finished;
#else
  return false;
#endif
}
TraceDiagnostics TraceSession::snapshot() const {
#if REEMOTION_ENABLE_PROFILING
  if (impl_) {
    if (impl_->owner != std::this_thread::get_id() ||
        (!impl_->finished && current != impl_.get()))
      std::abort();
    auto stats = impl_->stats;
    if (!impl_->finished)
      for (const auto &span : impl_->spans)
        stats.unfinished += span.token != 0;
    return stats;
  }
#endif
  return {};
}
void TraceSession::finish() {
#if REEMOTION_ENABLE_PROFILING
  if (!impl_ || impl_->finished)
    return;
  if (impl_->owner != std::this_thread::get_id() || current != impl_.get())
    std::abort();
  for (const auto &s : impl_->spans)
    impl_->stats.unfinished += s.token != 0;
  if (impl_->coverage) {
    const auto &coverage = *impl_->coverage;
    for (unsigned i = 0; i < coverage.used; ++i) {
      const auto &r = coverage.sites[i];
      impl_->record({.type = RecordType::access,
                     .kind = r.kind,
                     .width = r.width,
                     .site = r.pc,
                     .identity = r.minimum,
                     .value0 = r.count,
                     .value1 = r.maximum,
                     .value2 = r.repeated});
      for (const auto &a : r.addresses)
        if (a.count)
          impl_->record({.type = RecordType::access_address,
                         .kind = r.kind,
                         .width = r.width,
                         .site = r.pc,
                         .identity = a.value,
                         .value0 = a.count});
      if (r.other)
        impl_->record({.type = RecordType::access_address,
                       .kind = r.kind,
                       .width = r.width,
                       .site = r.pc,
                       .flags = 1,
                       .value0 = r.other});
    }
    impl_->record({.type = RecordType::diagnostic,
                   .kind = 7,
                   .value0 = coverage.dropped});
  } else if (impl_->coverage_requested) {
    impl_->record({.type = RecordType::diagnostic,
                   .kind = 7,
                   .flags = 1,
                   .value0 = ENOMEM});
  }
  const auto &s = impl_->stats;
  const BinaryRecord unfinished{.type = RecordType::diagnostic,
                                .kind = 6,
                                .stream = s.session,
                                .value0 = s.unfinished};
  publish_binary({&unfinished, 1});
  const BinaryRecord diagnostic{.type = RecordType::diagnostic,
                                .stream = s.session,
                                .value0 = s.dropped_spans,
                                .value1 = s.invalid_tokens,
                                .value2 = s.clock_failures};
  publish_binary({&diagnostic, 1});
  current = impl_->previous;
  impl_->finished = true;
#endif
}
void trace_clock(std::uint64_t cost, std::uint64_t interval, std::uint64_t ns) {
#if REEMOTION_ENABLE_PROFILING
  published_anchor.store(ns, std::memory_order_relaxed);
  auto *s = current;
  if (!s || !s->tracing)
    return;
  s->virtual_ns = ns;
  if (!capture_enabled()) {
    poll_capture();
    return;
  }
  std::uint64_t host{};
  if (!time(CLOCK_MONOTONIC, host)) {
    ++s->stats.clock_failures;
    return;
  }
  s->virtual_ns = ns;
  s->record({.type = RecordType::clock,
             .identity = cost,
             .value0 = interval,
             .value1 = host,
             .value2 = ns});
#else
  (void)cost;
  (void)interval;
  (void)ns;
#endif
}
void point(PointKind kind, std::uint64_t identity, std::uint32_t site) {
#if REEMOTION_ENABLE_PROFILING
  auto *s = current;
  if (!s || !s->tracing || !s->selected(unsigned(kind)))
    return;
  const auto generation = capture_generation();
  if (!(generation & 1)) {
    poll_capture();
    return;
  }
  if (!s->collecting())
    return;
  std::uint64_t wall{}, cpu{};
  if (!time(CLOCK_MONOTONIC, wall) || !time(CLOCK_THREAD_CPUTIME_ID, cpu)) {
    ++s->stats.clock_failures;
    return;
  }
  ++s->stats.points;
  s->record({.type = RecordType::point,
             .kind = std::uint16_t(kind),
             .width = std::uint16_t(s->cost != nullptr),
             .site = site,
             .flags = 2,
             .identity = identity,
             .value0 = wall,
             .value1 = cpu,
             .value2 = s->virtual_time()},
            generation);
#else
  (void)kind;
  (void)identity;
  (void)site;
#endif
}
} // namespace reemotion::profiling

extern "C" std::uint64_t reemotion_profile_begin_v1(std::uint32_t kind,
                                                    std::uint64_t module,
                                                    std::uint32_t site) {
#if REEMOTION_ENABLE_PROFILING
  using namespace reemotion::profiling;
  auto *state = current;
  if (!state)
    return 0;
  if (kind == REEMOTION_PROFILE_EE_POINT ||
      kind == unsigned(PointKind::package_helper_result)) {
    point(static_cast<PointKind>(kind), module, site);
    return 0;
  }
  if ((kind & 65535) != REEMOTION_PROFILE_MEMORY_READ &&
      (kind & 65535) != REEMOTION_PROFILE_MEMORY_WRITE &&
      !state->selected(kind))
    return 0;
  const auto generation = capture_generation();
  if (!(generation & 1)) {
    poll_capture();
    return 0;
  }
  if ((kind & 65535) == REEMOTION_PROFILE_MEMORY_READ ||
      (kind & 65535) == REEMOTION_PROFILE_MEMORY_WRITE) {
    const auto width = kind >> 16;
    if (width != 1 && width != 2 && width != 4 && width != 8 && width != 16) {
      ++state->stats.invalid_tokens;
      return 0;
    }
    if (state->collecting() && state->coverage)
      state->coverage->access(kind & 65535, width, site, module);
    return 0;
  }
  if ((kind < 1 || kind > unsigned(PointKind::vu0)) &&
      kind != unsigned(PointKind::ee_point) &&
      (kind < unsigned(PointKind::execution) ||
       kind > unsigned(PointKind::iop_rpc_method))) {
    ++state->stats.invalid_tokens;
    return 0;
  }
  if (!state->collecting() && state->tracing)
    return 0;
  if (state->sequence == ((std::uint64_t(1) << 42) - 1)) {
    ++state->stats.dropped_spans;
    return 0;
  }
  for (unsigned index = 0; index < state->spans.size(); ++index) {
    auto &span = state->spans[index];
    if (span.token)
      continue;
    std::uint64_t wall{}, cpu{};
    if (!time(CLOCK_MONOTONIC, wall) || !time(CLOCK_THREAD_CPUTIME_ID, cpu)) {
      ++state->stats.clock_failures;
      return 0;
    }
    span = {(state->stats.session << 48) |
                (std::uint64_t(++state->sequence) << 6) | index,
            module, generation, kind, site};
    ++state->stats.points;
    if (state->tracing)
      state->record({.type = RecordType::point,
                     .kind = std::uint16_t(kind),
                     .width = std::uint16_t(state->cost != nullptr),
                     .site = site,
                     .sequence = span.token,
                     .identity = module,
                     .value0 = wall,
                     .value1 = cpu,
                     .value2 = state->virtual_time()},
                    generation);
    return span.token;
  }
  ++state->stats.dropped_spans;
#else
  (void)kind;
  (void)module;
  (void)site;
#endif
  return 0;
}
extern "C" void reemotion_profile_end_v1(std::uint64_t token) {
#if REEMOTION_ENABLE_PROFILING
  using namespace reemotion::profiling;
  if (!token)
    return;
  auto *state = current;
  if (!state)
    return;
  auto &span = state->spans[token & 63];
  if (span.token != token) {
    ++state->stats.invalid_tokens;
    return;
  }
  if (span.generation != capture_generation() || !capture_enabled()) {
    span.token = 0;
    poll_capture();
    return;
  }
  std::uint64_t wall{}, cpu{};
  if (time(CLOCK_MONOTONIC, wall) && time(CLOCK_THREAD_CPUTIME_ID, cpu)) {
    ++state->stats.completed_spans;
    ++state->stats.points;
    if (state->tracing)
      state->record({.type = RecordType::point,
                     .kind = std::uint16_t(span.kind),
                     .width = std::uint16_t(state->cost != nullptr),
                     .site = span.site,
                     .flags = 1,
                     .sequence = span.token,
                     .identity = span.identity,
                     .value0 = wall,
                     .value1 = cpu,
                     .value2 = state->virtual_time()},
                    span.generation);
  } else {
    ++state->stats.clock_failures;
  }
  span.token = 0;
#else
  (void)token;
#endif
}
