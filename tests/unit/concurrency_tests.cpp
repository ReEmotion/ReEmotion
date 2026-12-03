#include "mpsc_test_access.hpp"
#include "reemotion/runtime/profiling_abi.h"
#include "reemotion/support/latest_snapshot.hpp"
#include "reemotion/support/mpsc_ring_buffer.hpp"
#include "reemotion/support/profiling.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include "reemotion/support/spsc_ring_buffer.hpp"
#include <array>
#include <atomic>
#include <barrier>
#include <doctest/doctest.h>
#include <limits>
#include <thread>

using reemotion::support::LatestSnapshot;
using reemotion::support::MpscRingBuffer;
using reemotion::support::SpscRingBuffer;
namespace {
struct Message {
  std::uint64_t sequence{};
  std::array<std::uint64_t, 16> words{};
  explicit Message(std::uint64_t n = 0) : sequence(n) {
    for (std::size_t i = 0; i < words.size(); ++i)
      words[i] = n ^ (0x0123456789abcdefULL + i);
  }
  bool valid() const {
    for (std::size_t i = 0; i < words.size(); ++i)
      if (words[i] != (sequence ^ (0x0123456789abcdefULL + i)))
        return false;
    return true;
  }
};
} // namespace

TEST_CASE("SPSC uses every slot and preserves FIFO across slot wrap") {
  SpscRingBuffer<unsigned, 4> queue;
  CHECK(queue.capacity() == 4);
  unsigned output = 999;
  CHECK_FALSE(queue.try_pop(output));
  CHECK(output == 999);
  for (unsigned round = 0; round < 1000; ++round) {
    for (unsigned i = 0; i < 4; ++i)
      REQUIRE(queue.try_push(round * 4 + i));
    CHECK_FALSE(queue.try_push(123456));
    for (unsigned i = 0; i < 4; ++i) {
      REQUIRE(queue.try_pop(output));
      CHECK(output == round * 4 + i);
    }
    CHECK_FALSE(queue.try_pop(output));
    CHECK(output == round * 4 + 3);
  }
}

TEST_CASE("SPSC concurrent endpoints preserve message bytes and order") {
  SpscRingBuffer<Message, 8> queue;
  constexpr unsigned count = 100000;
  std::barrier start(2);
  bool intact = true;
  std::thread consumer([&] {
    start.arrive_and_wait();
    Message message;
    for (unsigned i = 1; i <= count; ++i) {
      while (!queue.try_pop(message))
        std::this_thread::yield();
      intact &= message.valid() && message.sequence == i;
      if (i % 101 == 0)
        std::this_thread::yield();
    }
  });
  start.arrive_and_wait();
  for (unsigned i = 1; i <= count; ++i) {
    while (!queue.try_push(Message(i)))
      std::this_thread::yield();
  }
  consumer.join();
  CHECK(intact);
}

TEST_CASE("Latest snapshot initializes and coalesces without a reader") {
  LatestSnapshot<Message> snapshots(Message(7));
  CHECK(snapshots.read_latest().sequence == 7);
  for (unsigned i = 8; i <= 100; ++i)
    snapshots.publish(Message(i));
  auto value = snapshots.read_latest();
  CHECK(value.sequence == 100);
  CHECK(value.valid());
  CHECK(snapshots.read_latest().sequence == 100);
}

TEST_CASE("Latest snapshot retains ownership during overlapping publication") {
  LatestSnapshot<Message> snapshots;
  constexpr unsigned count = 100000;
  std::barrier start(2);
  std::atomic<bool> done{false};
  bool intact = true;
  std::thread reader([&] {
    start.arrive_and_wait();
    std::uint64_t previous = 0;
    do {
      auto value = snapshots.read_latest();
      intact &= value.valid() && value.sequence >= previous;
      previous = value.sequence;
      if (previous % 101 == 0)
        std::this_thread::yield();
    } while (!done.load(std::memory_order_acquire));
    // This read follows the final publication, without a timeout assumption.
    auto last = snapshots.read_latest();
    intact &= last.valid() && last.sequence == count;
  });
  start.arrive_and_wait();
  for (unsigned i = 1; i <= count; ++i)
    snapshots.publish(Message(i));
  done.store(true, std::memory_order_release);
  reader.join();
  CHECK(intact);
}

TEST_CASE(
    "Latest snapshot conditional reads preserve output until publication") {
  LatestSnapshot<Message> snapshots(Message(7));
  Message output(999);
  CHECK_FALSE(snapshots.try_read_latest(output));
  CHECK(output.sequence == 999);
  snapshots.publish(Message(8));
  snapshots.publish(Message(9));
  REQUIRE(snapshots.try_read_latest(output));
  CHECK(output.sequence == 9);
  CHECK(output.valid());
  REQUIRE_FALSE(snapshots.try_read_latest(output));
  CHECK(output.sequence == 9);
  snapshots.publish(Message(10));
  CHECK(snapshots.read_latest().sequence == 10);
  CHECK_FALSE(snapshots.try_read_latest(output));
  CHECK(output.sequence == 9);
}

TEST_CASE("Latest snapshot conditional reader retains a complete owned value") {
  LatestSnapshot<Message> snapshots;
  constexpr unsigned count = 100000;
  std::barrier start(2);
  std::atomic<bool> done{false};
  bool intact = true;
  std::thread reader([&] {
    start.arrive_and_wait();
    Message value;
    std::uint64_t previous = 0;
    do {
      (void)snapshots.try_read_latest(value);
      intact &= value.valid() && value.sequence >= previous;
      previous = value.sequence;
      if (previous % 101 == 0)
        std::this_thread::yield();
    } while (!done.load(std::memory_order_acquire));
    (void)snapshots.try_read_latest(value);
    intact &= value.valid() && value.sequence == count;
  });
  start.arrive_and_wait();
  for (unsigned i = 1; i <= count; ++i)
    snapshots.publish(Message(i));
  done.store(true, std::memory_order_release);
  reader.join();
  CHECK(intact);
}

TEST_CASE("Latest snapshot transfers each synchronized publication") {
  LatestSnapshot<Message> snapshots;
  std::barrier phase(2);
  bool intact = true;
  std::thread reader([&] {
    for (unsigned i = 1; i <= 1000; ++i) {
      phase.arrive_and_wait();
      auto value = snapshots.read_latest();
      intact &= value.valid() && value.sequence == i;
      // Hold the front for repeated reads before releasing the next producer.
      intact &= snapshots.read_latest().sequence == i;
      phase.arrive_and_wait();
    }
  });
  for (unsigned i = 1; i <= 1000; ++i) {
    snapshots.publish(Message(i));
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
  reader.join();
  CHECK(intact);
}

TEST_CASE(
    "MPSC uses every slot and preserves messages through full and empty") {
  MpscRingBuffer<std::uint32_t, 4> q;
  CHECK(q.capacity() == 4);
  std::uint32_t output = 999;
  CHECK_FALSE(q.try_pop(output));
  CHECK(output == 999);
  for (std::uint32_t round = 0; round < 1000; ++round) {
    for (std::uint32_t i = 0; i < 4; ++i)
      REQUIRE(q.try_push(round * 4 + i));
    CHECK_FALSE(q.try_push(123456));
    for (std::uint32_t i = 0; i < 4; ++i) {
      REQUIRE(q.try_pop(output));
      CHECK(output == round * 4 + i);
    }
    CHECK_FALSE(q.try_pop(output));
    CHECK(output == round * 4 + 3);
  }
}

TEST_CASE(
    "MPSC reservation FIFO holds later publications behind a paused head") {
  using Access = reemotion::support::MpscRingBufferTestAccess;
  MpscRingBuffer<std::uint32_t, 2> q;
  std::barrier phase(2);
  bool reserved = false;
  std::thread stalled([&] {
    std::uint64_t position{};
    reserved = Access::reserve(q, position);
    phase.arrive_and_wait();
    phase.arrive_and_wait();
    if (reserved)
      Access::publish(q, position, std::uint32_t{11});
  });
  phase.arrive_and_wait();
  const bool later = q.try_push(22);
  const bool full = !q.try_push(33);
  std::uint32_t output = 99;
  const bool no_readable_head = !q.try_pop(output);
  const bool untouched = output == 99;
  phase.arrive_and_wait();
  stalled.join();
  REQUIRE(reserved);
  CHECK(later);
  CHECK(full);
  CHECK(no_readable_head);
  CHECK(untouched);
  REQUIRE(q.try_pop(output));
  CHECK(output == 11);
  REQUIRE(q.try_pop(output));
  CHECK(output == 22);
  CHECK_FALSE(q.try_pop(output));
  REQUIRE(q.try_push(33));
  REQUIRE(q.try_pop(output));
  CHECK(output == 33);
}

TEST_CASE("MPSC counters and publication survive unsigned rollover") {
  MpscRingBuffer<std::uint32_t, 4> q;
  reemotion::support::MpscRingBufferTestAccess::initialize_idle(
      q, std::numeric_limits<std::uint64_t>::max() - 2);
  std::uint32_t output = 99;
  for (std::uint32_t round = 0; round < 16; ++round) {
    for (std::uint32_t i = 0; i < 4; ++i)
      REQUIRE(q.try_push(round * 4 + i));
    CHECK_FALSE(q.try_push(99));
    for (std::uint32_t i = 0; i < 4; ++i) {
      REQUIRE(q.try_pop(output));
      CHECK(output == round * 4 + i);
    }
    CHECK_FALSE(q.try_pop(output));
    CHECK(output == round * 4 + 3);
  }
}

TEST_CASE("MPSC concurrent producers preserve whole messages and per-producer "
          "order") {
  constexpr std::uint32_t producers = 4, per_producer = 25000;
  MpscRingBuffer<Message, 8> q;
  std::barrier start(producers + 1);
  std::atomic<std::uint32_t> done{0};
  std::array<std::thread, producers> threads;
  for (std::uint32_t producer = 0; producer < producers; ++producer)
    threads[producer] = std::thread([&, producer] {
      start.arrive_and_wait();
      for (std::uint32_t i = 1; i <= per_producer; ++i) {
        const Message message(std::uint64_t(producer) * per_producer + i);
        while (!q.try_push(message))
          std::this_thread::yield();
        if (i % 101 == 0)
          std::this_thread::yield();
      }
      done.fetch_add(1, std::memory_order_release);
    });
  start.arrive_and_wait();
  bool intact = true;
  std::array<std::uint32_t, producers> received{};
  std::uint32_t total = 0;
  Message message;
  for (;;) {
    if (!q.try_pop(message)) {
      if (done.load(std::memory_order_acquire) != producers) {
        std::this_thread::yield();
        continue;
      }
      // All publishers have finished: no reserved head can still be pending.
      if (!q.try_pop(message))
        break;
    }
    ++total;
    intact &= message.valid();
    if (!message.sequence || message.sequence > producers * per_producer) {
      intact = false;
      continue;
    }
    const auto producer = (message.sequence - 1) / per_producer;
    const auto sequence = (message.sequence - 1) % per_producer + 1;
    intact &= sequence == ++received[producer];
  }
  for (auto &thread : threads)
    thread.join();
  CHECK(intact);
  CHECK(total == producers * per_producer);
  for (const auto count : received)
    CHECK(count == per_producer);
  CHECK_FALSE(q.try_pop(message));
}

TEST_CASE("MPSC drains all messages after every producer has stopped") {
  constexpr std::uint32_t producers = 4, count = 4;
  MpscRingBuffer<Message, producers * count> q;
  std::barrier start(producers + 1);
  std::array<std::thread, producers> threads;
  std::array<bool, producers> accepted{};
  for (std::uint32_t p = 0; p < producers; ++p)
    threads[p] = std::thread([&, p] {
      accepted[p] = true;
      start.arrive_and_wait();
      for (std::uint32_t i = 1; i <= count; ++i)
        accepted[p] &= q.try_push(Message(p * count + i));
    });
  start.arrive_and_wait();
  for (auto &thread : threads)
    thread.join();
  for (const auto ok : accepted)
    CHECK(ok);
  CHECK_FALSE(q.try_push(Message(999)));
  std::array<std::uint32_t, producers> received{};
  Message value;
  for (std::uint32_t i = 0; i < producers * count; ++i) {
    REQUIRE(q.try_pop(value));
    REQUIRE(value.sequence >= 1);
    REQUIRE(value.sequence <= producers * count);
    CHECK(value.valid());
    const auto p = (value.sequence - 1) / count;
    CHECK(value.sequence == p * count + ++received[p]);
  }
  CHECK_FALSE(q.try_pop(value));
}

TEST_CASE("Profiling singleton merges completed owner snapshots concurrently") {
  using namespace reemotion::profiling;
  const auto before = runtime_statistics();
  std::array<std::thread, 4> owners;
  for (auto &owner : owners)
    owner = std::thread([] {
      RuntimeCounters counters;
      for (unsigned i = 0; i < 1000; ++i)
        counters.add(RuntimeMetric::iop_budget_ticks, 7);
      publish(counters.take());
      publish(counters.take()); // Empty second publication is not a replay.
    });
  for (auto &owner : owners)
    owner.join();
  const auto after = runtime_statistics();
  for (std::uint32_t i = 0; i < runtime_metric_count; ++i) {
    const auto expected = enabled() && i == static_cast<std::uint32_t>(
                                                RuntimeMetric::iop_budget_ticks)
                              ? 28000u
                              : 0u;
    CHECK(after[i] - before[i] == expected);
  }
}

TEST_CASE("Trace probes append every timestamp without timing aggregation") {
  using namespace reemotion::profiling;
  CHECK(reemotion_profile_begin_v1(1, 42, 7) == 0);
  TraceSession session(true);
  CHECK(session.active() == enabled());
  for (unsigned i = 0; i < 2049; ++i) {
    const auto token = reemotion_profile_begin_v1(1, 42, 7);
    CHECK((token != 0) == enabled());
    reemotion_profile_end_v1(token);
  }
  session.finish();
  session.finish();
  const auto stats = session.snapshot();
  CHECK(stats.completed_spans == (enabled() ? 2049 : 0));
  CHECK(stats.points == (enabled() ? 4098 : 0));
  CHECK(stats.unfinished == 0);
  CHECK(stats.invalid_tokens == 0);
  CHECK(stats.clock_failures == 0);
}
TEST_CASE(
    "Trace sessions bound live spans, reject stale tokens and isolate owners") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  TraceSession outer(true);
  const auto token = reemotion_profile_begin_v1(1, 0, 0);
  REQUIRE(token);
  {
    TraceSession inner(true);
    reemotion_profile_end_v1(token);
    std::array<std::uint64_t, 64> tokens{};
    for (unsigned i = 0; i < tokens.size(); ++i) {
      tokens[i] = reemotion_profile_begin_v1(2, 9, i);
      REQUIRE(tokens[i]);
    }
    CHECK(reemotion_profile_begin_v1(2, 9, 64) == 0);
    // Fibers may finish out of stack order; tokens still pair explicitly.
    for (auto t : tokens)
      reemotion_profile_end_v1(t);
    reemotion_profile_end_v1(tokens[0]);
    inner.finish();
    const auto stats = inner.snapshot();
    CHECK(stats.dropped_spans == 1);
    CHECK(stats.invalid_tokens == 2);
    CHECK(stats.completed_spans == 64);
    CHECK(stats.unfinished == 0);
  }
  std::thread other([] {
    CHECK(reemotion_profile_begin_v1(1, 123, 0) == 0);
    TraceSession own(true);
    const auto t = reemotion_profile_begin_v1(1, 456, 0);
    reemotion_profile_end_v1(t);
    own.finish();
    CHECK(own.snapshot().completed_spans == 1);
  });
  other.join();
  CHECK(outer.snapshot().unfinished == 1);
  reemotion_profile_end_v1(token);
  outer.finish();
  CHECK(outer.snapshot().invalid_tokens == 0);
  CHECK(outer.snapshot().completed_spans == 1);
  TraceSession unfinished(true);
  reemotion_profile_begin_v1(1, 1, 1);
  unfinished.finish();
  CHECK(unfinished.snapshot().unfinished == 1);
}
