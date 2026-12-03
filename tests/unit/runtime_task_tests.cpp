#include "mapping_test_view.hpp"
#include "mpsc_test_access.hpp"
#include "reemotion/host/application.hpp"
#include "reemotion/runtime/ee_threads.hpp"
#include "reemotion/runtime/hle_abi.h"
#include "reemotion/support/coroutine/channel.hpp"
#include "reemotion/support/coroutine/notification.hpp"
#include "serial_coroutine.hpp"
#include "serial_state.hpp"
#include <barrier>
#include <cerrno>
#include <csignal>
#include <doctest/doctest.h>
#include <future>
#include <semaphore>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using namespace reemotion;
using namespace reemotion::support::coroutine;
using namespace std::chrono_literals;

TEST_CASE(
    "Coroutine frames retain 64 byte aligned Runtime values across sleep") {
  Scheduler scheduler;
  bool aligned{};
  auto task = [](Scheduler &s, bool &aligned) -> Task {
    alignas(64) std::array<std::uint64_t, 8> value{};
    value[0] = 0x12345678;
    aligned = (reinterpret_cast<std::uintptr_t>(value.data()) & 63) == 0;
    CHECK(co_await s.sleep(0ns));
    aligned &= (reinterpret_cast<std::uintptr_t>(value.data()) & 63) == 0;
    CHECK(value[0] == 0x12345678);
  };
  REQUIRE(scheduler.post(task(scheduler, aligned)));
  REQUIRE(scheduler.run_until_complete());
  CHECK(aligned);
}

TEST_CASE("Runtime retained execution resumes on the coroutine owner and "
          "unwinds on stop") {
  for (bool cancel : {false, true}) {
    struct Session {
      std::vector<std::uint8_t> ram = std::vector<std::uint8_t>(32U << 20);
      TestMemoryView memory{ram.data()};
      ReEmotionEeContextV1 cpu{};
      ReEmotionCop0StateV1 cop0{};
      ReEmotionHleMachine hle{};
      ReEmotionMachineV1 machine{};
      reemotion::runtime::GuestImage image;
      std::unique_ptr<reemotion::runtime::EeThreads> threads;
      bool cancelled{}, unwound{};
      unsigned stages{};
      static unsigned execute(void *p, ReEmotionEeContextV1 &cpu) {
        auto &s = *static_cast<Session *>(p);
        struct Cleanup {
          Session &session;
          ~Cleanup() { session.unwound = true; }
        } cleanup{s};
        volatile std::uint64_t retained = UINT64_C(0x123456789abcdef0);
        ++s.stages;
        s.threads->wait_runtime(
            {reemotion::runtime::EeRuntimeWaitKind::time, 10});
        CHECK(retained == UINT64_C(0x123456789abcdef0));
        if (s.cancelled)
          return REEMOTION_HLE_HOST_FAILURE;
        ++s.stages;
        s.threads->wait_runtime(
            {reemotion::runtime::EeRuntimeWaitKind::guest_idle, 0});
        CHECK(retained == UINT64_C(0x123456789abcdef0));
        cpu.gpr[3] = 4;
        cpu.gpr[4] = 0;
        ReEmotionServiceReplyV1 reply{};
        return reemotion_ee_syscall_v2(&s.hle, &cpu, 0, &reply);
      }
    } session;
    session.cpu.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    session.cpu.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    session.cpu.context_id = session.cpu.lifecycle_generation = 1;
    session.cpu.control_generation = 1;
    session.cpu.pc = 0x1000;
    session.hle = {&session.cpu, 1, 1};
    session.machine.memory = &session.memory;
    session.machine.hle = &session.hle;
    session.machine.cop0 = &session.cop0;
    session.image.mapping = reemotion::runtime::default_static_mapping_plan();
    auto threads = reemotion::runtime::EeThreads::create(
        session.machine, session.cpu, session.image, Session::execute,
        &session);
    REQUIRE(threads);
    session.threads = std::move(*threads);
    session.hle.threads = session.threads.get();
    Scheduler scheduler;
    bool done{}, success{}, interleaved{};
    auto drive = [](Session &session, Scheduler &scheduler, bool &done,
                    bool &success, bool cancel) -> Task {
      for (;;) {
        auto progress = session.threads->resume();
        if (!progress) {
          done = true;
          co_return;
        }
        if (!*progress) {
          success = done = true;
          co_return;
        }
        auto wait = co_await scheduler.sleep(cancel ? 1h : 0ns);
        if (!wait)
          session.cancelled = true;
      }
    };
    auto other = [](Session &session, Scheduler &scheduler, bool &interleaved,
                    bool cancel) -> Task {
      interleaved = session.stages == 1 && !session.unwound;
      if (cancel)
        scheduler.stop();
      co_return;
    };
    REQUIRE(scheduler.post(drive(session, scheduler, done, success, cancel)));
    REQUIRE(scheduler.post(other(session, scheduler, interleaved, cancel)));
    REQUIRE(scheduler.run_until_complete());
    CHECK(done);
    CHECK(success == !cancel);
    CHECK(interleaved);
    CHECK(session.unwound);
    CHECK(session.stages == (cancel ? 1u : 2u));
  }
}

namespace reemotion::support::coroutine {
struct SchedulerTestAccess {
  struct Clock {
    std::uint64_t now{};
    int error{};
  };
  static void clock(Scheduler &s, Clock &clock) {
    s.clock_context_ = &clock;
    s.clock_now_ = [](void *p, std::uint64_t &value) {
      auto &clock = *static_cast<Clock *>(p);
      value = clock.now;
      return clock.error;
    };
  }
  static void *frame(Task &task) { return task.handle_.address(); }
  static bool empty(Task &task) { return !task.handle_; }
  static std::uint32_t used(Scheduler &s) { return s.used_.load(); }
  static bool running(Scheduler &s) {
    return s.phase_.load(std::memory_order_acquire) ==
               Scheduler::Phase::bound &&
           s.driving_.load(std::memory_order_acquire);
  }
  static void wake(Scheduler &s) { s.notify(); }
  static void initialization_failure(Scheduler &s) {
    s.initialization_error_ = EIO;
  }
  static bool begin_post(Scheduler &s) { return s.admit_publisher(); }
  static void finish_post(Scheduler &s) { s.finish_publisher(); }
  static void count_rounds(Scheduler &s, std::atomic<unsigned> &rounds) {
    s.clock_context_ = &rounds;
    s.clock_now_ = [](void *p, std::uint64_t &value) {
      static_cast<std::atomic<unsigned> *>(p)->fetch_add(
          1, std::memory_order_release);
      value = 1;
      return 0;
    };
  }
  // Tests split a post at its two publication phases, using the same credit
  // accounting as production. No product callback or public submission hook.
  static bool reserve(Scheduler &s, std::uint64_t &position) {
    return s.admit_publisher() && s.admit_task() &&
           MpscRingBufferTestAccess::reserve(s.incoming_, position);
  }
  static void publish(Scheduler &s, std::uint64_t position, Task &&task) {
    const auto handle = std::exchange(task.handle_, {});
    MpscRingBufferTestAccess::publish(s.incoming_, position, handle.address());
    s.finish_publisher();
  }
  static std::uint64_t notification(Scheduler &s) {
    ::pthread_mutex_lock(&s.wake_mutex_);
    const auto value = s.notification_;
    ::pthread_mutex_unlock(&s.wake_mutex_);
    return value;
  }
  struct RegistrationRace {
    Scheduler &scheduler;
    std::barrier<> &phase;
    bool &published;
    bool first = true;
    Scheduler::WaitOperation operation{this, poll};
    static bool poll(void *p, bool stopped) noexcept {
      auto &self = *static_cast<RegistrationRace *>(p);
      if (self.first) {
        self.first = false;
        self.phase.arrive_and_wait();
        self.phase.arrive_and_wait();
        // Force one empty result after the other thread has posted/stopped:
        // the cond handshake must retain that notification.
        return false;
      }
      return stopped || self.published;
    }
    bool await_ready() const noexcept { return false; }
    void await_suspend(Task::Handle handle) {
      scheduler.suspend(handle, operation);
    }
    void await_resume() const noexcept {}
  };
};
struct ChannelTestAccess {
  template <class C> static bool reserve(C &c, std::uint64_t &position) {
    return c.admit() && MpscRingBufferTestAccess::reserve(c.queue_, position);
  }
  template <class C>
  static void publish(C &c, std::uint64_t position, unsigned value) {
    MpscRingBufferTestAccess::publish(c.queue_, position, value);
    c.finish(true);
  }
};
} // namespace reemotion::support::coroutine
namespace {
using Access = SchedulerTestAccess;
struct Tracked {
  unsigned *destroyed;
  std::thread::id *thread{};
  explicit Tracked(unsigned &n, std::thread::id *owner = nullptr)
      : destroyed(&n), thread(owner) {}
  Tracked(Tracked &&other)
      : destroyed(std::exchange(other.destroyed, nullptr)),
        thread(other.thread) {}
  ~Tracked() {
    if (destroyed) {
      ++*destroyed;
      if (thread)
        *thread = std::this_thread::get_id();
    }
  }
};
Task counted(Tracked guard, unsigned &entered, Scheduler *stop = nullptr) {
  (void)guard;
  ++entered;
  if (stop)
    stop->stop();
  co_return;
}
Task ordered(Scheduler &s, std::vector<unsigned> &trace, unsigned n,
             unsigned &finished) {
  trace.push_back(n);
  if (!co_await s.yield())
    co_return;
  trace.push_back(n + 10);
  if (++finished == 2)
    s.stop();
}
Task recursive(Scheduler &s, bool &ok) {
  auto result = s.run();
  ok = !result && result.error().code == std::errc::operation_in_progress;
  s.stop();
  co_return;
}
Task stop_task(Scheduler &s) {
  s.stop();
  co_return;
}
} // namespace

TEST_CASE("Coroutine post is lazy preserves rejected ownership and reclaims "
          "frames on the run owner") {
  Scheduler s;
  unsigned destroyed{}, entered{};
  {
    auto task = counted(Tracked(destroyed), entered);
    CHECK(entered == 0);
  }
  CHECK(destroyed == 1);
  Task empty;
  auto invalid = s.post(std::move(empty));
  CHECK_FALSE(invalid);
  CHECK(invalid.error().code == std::errc::invalid_argument);
  auto oom = Task::promise_type::get_return_object_on_allocation_failure();
  auto allocation = s.post(std::move(oom));
  CHECK_FALSE(allocation);
  CHECK(allocation.error().code == std::errc::not_enough_memory);
  std::thread::id destroyed_on, run_on;
  auto task = counted(Tracked(destroyed, &destroyed_on), entered, &s);
  REQUIRE(s.post(std::move(task)));
  CHECK(Access::empty(task));
  CHECK(entered == 0);
  bool ok{};
  std::thread owner([&] {
    run_on = std::this_thread::get_id();
    ok = bool(s.run());
  });
  owner.join();
  CHECK(ok);
  CHECK(entered == 1);
  CHECK(destroyed == 2);
  CHECK(destroyed_on == run_on);
  CHECK(Access::used(s) == 0);
  CHECK_FALSE(s.run());
  auto rejected = counted(Tracked(destroyed), entered);
  auto *frame = Access::frame(rejected);
  auto stopped = s.post(std::move(rejected));
  CHECK_FALSE(stopped);
  CHECK(stopped.error().code == std::errc::operation_canceled);
  CHECK(Access::frame(rejected) == frame);
}

TEST_CASE(
    "Coroutine admission bounds queued publishing and active tasks together") {
  Scheduler s;
  unsigned entered{}, destroyed{};
  for (unsigned n = 0; n < 64; ++n)
    REQUIRE(s.post(counted(Tracked(destroyed), entered)));
  auto rejected = counted(Tracked(destroyed), entered);
  const auto *frame = Access::frame(rejected);
  auto full = s.post(std::move(rejected));
  CHECK_FALSE(full);
  CHECK(full.error().code == std::errc::no_buffer_space);
  CHECK(Access::frame(rejected) == frame);
  CHECK(Access::used(s) == 64);
  s.stop();
  s.stop();
  REQUIRE(s.run());
  CHECK(entered == 0);
  CHECK(destroyed == 64);
  CHECK(Access::used(s) == 0);

  Scheduler active;
  Access::Clock clock;
  Access::clock(active, clock);
  bool admitted_while_full = true, admitted_after_completion = false;
  auto sleeper = [](Scheduler &s) -> Task { (void)co_await s.sleep(100ns); };
  auto controller = [](Scheduler &s, Access::Clock &clock, bool &full,
                       bool &freed) -> Task {
    auto task = stop_task(s);
    full = bool(s.post(std::move(task)));
    clock.now = 100;
    (void)co_await s.sleep(0ns);
    // Due timers are collected at the next round boundary.
    (void)co_await s.sleep(0ns);
    freed = bool(s.post(std::move(task)));
  };
  for (unsigned n = 0; n < 63; ++n)
    REQUIRE(active.post(sleeper(active)));
  REQUIRE(active.post(controller(active, clock, admitted_while_full,
                                 admitted_after_completion)));
  REQUIRE(active.run());
  CHECK_FALSE(admitted_while_full);
  CHECK(admitted_after_completion);
  CHECK(Access::used(active) == 0);
}

TEST_CASE("Coroutine ready FIFO yields and run rejects recursion") {
  Scheduler s;
  std::vector<unsigned> trace;
  unsigned finished{};
  REQUIRE(s.post(ordered(s, trace, 1, finished)));
  REQUIRE(s.post(ordered(s, trace, 2, finished)));
  REQUIRE(s.run());
  CHECK(trace == std::vector<unsigned>{1, 2, 11, 12});
  Scheduler recursive_scheduler;
  bool ok{};
  REQUIRE(recursive_scheduler.post(recursive(recursive_scheduler, ok)));
  REQUIRE(recursive_scheduler.run());
  CHECK(ok);
}

TEST_CASE("Coroutine empty run stays available for posts and rejects "
          "concurrent run") {
  Scheduler s;
  std::promise<void> completed;
  auto future = completed.get_future();
  bool ok{};
  std::thread thread([&] {
    ok = bool(s.run());
    completed.set_value();
  });
  // No timing expectation: synchronise with ownership publication.
  while (!Access::running(s))
    std::this_thread::yield();
  CHECK(future.wait_for(0s) == std::future_status::timeout);
  auto concurrent = s.run();
  CHECK_FALSE(concurrent);
  auto poll = s.poll();
  CHECK_FALSE(poll);
  CHECK(poll.error().code == std::errc::operation_in_progress);
  unsigned entered{}, destroyed{};
  REQUIRE(s.post(counted(Tracked(destroyed), entered, &s)));
  thread.join();
  CHECK(ok);
  CHECK(entered == 1);
  CHECK(destroyed == 1);
}

TEST_CASE("Coroutine stop waits for a reserved MPSC head and discards all "
          "unstarted bodies") {
  Scheduler s;
  std::barrier phase(2);
  unsigned entered{}, destroyed{};
  bool reserved{}, ok{};
  std::thread publisher([&] {
    std::uint64_t position{};
    reserved = Access::reserve(s, position);
    phase.arrive_and_wait();
    phase.arrive_and_wait();
    if (reserved)
      Access::publish(s, position, counted(Tracked(destroyed), entered));
  });
  phase.arrive_and_wait();
  REQUIRE(reserved);
  REQUIRE(s.post(counted(Tracked(destroyed), entered)));
  s.stop();
  std::promise<void> done;
  auto completion = done.get_future();
  std::thread owner([&] {
    ok = bool(s.run());
    done.set_value();
  });
  while (!Access::running(s))
    std::this_thread::yield();
  CHECK(completion.wait_for(0s) == std::future_status::timeout);
  phase.arrive_and_wait();
  publisher.join();
  owner.join();
  CHECK(ok);
  CHECK(entered == 0);
  CHECK(destroyed == 2);
  CHECK(Access::used(s) == 0);
}

namespace {
struct Message {
  unsigned producer{}, sequence{};
  std::array<std::uint64_t, 8> words{};
  bool valid() const {
    for (auto value : words)
      if (value != (std::uint64_t(producer) << 32 | sequence))
        return false;
    return true;
  }
};
Task message_task(Scheduler &s, Message message, std::array<unsigned, 4> &next,
                  unsigned &count, bool &ok, std::thread::id &owner) {
  ok &= owner == std::this_thread::get_id() && message.valid();
  ok &= next[message.producer]++ == message.sequence;
  if (++count == 4000)
    s.stop();
  co_return;
}
} // namespace
TEST_CASE("Coroutine four-producer post preserves full data per-producer FIFO "
          "and consumer ownership") {
  Scheduler s;
  std::array<unsigned, 4> next{};
  unsigned count{};
  bool ok = true;
  std::thread::id owner;
  std::thread consumer([&] {
    owner = std::this_thread::get_id();
    ok &= bool(s.run());
  });
  std::array<std::thread, 4> producers;
  std::array<bool, 4> posted{true, true, true, true};
  for (unsigned p = 0; p < 4; ++p)
    producers[p] = std::thread([&, p] {
      for (unsigned n = 0; n < 1000; ++n) {
        Message message{p, n};
        message.words.fill(std::uint64_t(p) << 32 | n);
        auto task = message_task(s, message, next, count, ok, owner);
        for (;;) {
          auto result = s.post(std::move(task));
          if (result)
            break;
          if (result.error().code != std::errc::no_buffer_space) {
            posted[p] = false;
            return;
          }
          std::this_thread::yield();
        }
      }
    });
  for (auto &thread : producers)
    thread.join();
  consumer.join();
  CHECK(ok);
  CHECK(count == 4000);
  for (unsigned p = 0; p < 4; ++p) {
    CHECK(posted[p]);
    CHECK(next[p] == 1000);
  }
}

TEST_CASE("Coroutine sleep uses suspension time orders deadlines and does not "
          "wake early") {
  Scheduler s;
  Access::Clock clock{100};
  Access::clock(s, clock);
  std::vector<unsigned> trace;
  auto sleep_task = [](Scheduler &s, std::vector<unsigned> &trace, unsigned id,
                       std::chrono::nanoseconds duration) -> Task {
    auto result = co_await s.sleep(duration);
    if (result)
      trace.push_back(id);
  };
  // Registration order intentionally differs from deadline order.
  REQUIRE(s.post(sleep_task(s, trace, 30, 30ns)));
  REQUIRE(s.post(sleep_task(s, trace, 10, 10ns)));
  REQUIRE(s.post(sleep_task(s, trace, 20, 20ns)));
  REQUIRE(s.post(sleep_task(s, trace, 21, 20ns)));
  auto control = [](Scheduler &s, Access::Clock &clock,
                    std::vector<unsigned> &trace) -> Task {
    clock.now = 109;
    (void)co_await s.sleep(0ns);
    CHECK(trace.empty());
    clock.now = 110;
    (void)co_await s.sleep(0ns);
    (void)co_await s.sleep(0ns);
    CHECK(trace == std::vector<unsigned>{10});
    clock.now = 130;
    (void)co_await s.sleep(0ns);
    (void)co_await s.sleep(0ns);
    CHECK(trace == std::vector<unsigned>{10, 20, 21, 30});
    // Constructing an awaiter does not start its interval.
    auto wait = s.sleep(5ns);
    clock.now = 200;
    REQUIRE(co_await wait);
    CHECK(clock.now >= 205);
    s.stop();
  };
  // A second controller supplies time while the first waits at205.
  auto tick = [](Scheduler &s, Access::Clock &clock) -> Task {
    while (!s.stop_requested()) {
      if (clock.now == 200)
        clock.now = 204;
      else if (clock.now == 204)
        clock.now = 205;
      if (!co_await s.sleep(0ns))
        co_return;
    }
  };
  REQUIRE(s.post(control(s, clock, trace)));
  REQUIRE(s.post(tick(s, clock)));
  REQUIRE(s.run());
}

TEST_CASE("Coroutine sleep validates durations and infrastructure failures "
          "cancel live tasks") {
  Scheduler s;
  Access::Clock clock{0};
  Access::clock(s, clock);
  bool negative{}, overflow{}, zero{}, cancelled{};
  auto checks = [](Scheduler &s, Access::Clock &clock, bool &negative,
                   bool &overflow, bool &zero) -> Task {
    auto bad = co_await s.sleep(-1ns);
    negative = !bad && bad.error().code == std::errc::invalid_argument;
    zero = bool(co_await s.sleep(0ns));
    clock.now = UINT64_MAX - 2;
    auto large = co_await s.sleep(3ns);
    overflow = !large && large.error().code == std::errc::value_too_large;
    s.stop();
  };
  auto pending = [](Scheduler &s, bool &cancelled) -> Task {
    auto result = co_await s.sleep(1h);
    cancelled = !result && result.error().code == std::errc::operation_canceled;
  };
  REQUIRE(s.post(pending(s, cancelled)));
  REQUIRE(s.post(checks(s, clock, negative, overflow, zero)));
  REQUIRE(s.run());
  CHECK(negative);
  CHECK(overflow);
  CHECK(zero);
  CHECK(cancelled);

  Scheduler broken;
  Access::Clock bad_clock{1};
  Access::clock(broken, bad_clock);
  bool cleaned{};
  auto fail_clock = [](Scheduler &s, Access::Clock &clock) -> Task {
    clock.error = EIO;
    (void)co_await s.sleep(0ns);
  };
  REQUIRE(broken.post(pending(broken, cleaned)));
  REQUIRE(broken.post(fail_clock(broken, bad_clock)));
  auto result = broken.run();
  CHECK_FALSE(result);
  CHECK(result.error().code == std::errc::io_error);
  CHECK(cleaned);
  CHECK(Access::used(broken) == 0);
}

TEST_CASE("Coroutine real monotonic timed wait expires and stop interrupts "
          "long sleep") {
  Scheduler timer;
  bool expired{};
  auto wait = [](Scheduler &s, bool &expired) -> Task {
    expired = bool(co_await s.sleep(1ms));
    s.stop();
  };
  REQUIRE(timer.post(wait(timer, expired)));
  REQUIRE(timer.run());
  CHECK(expired);
  Scheduler s;
  std::promise<void> suspended;
  bool cancelled{};
  auto sleeper = [](Scheduler &s, std::promise<void> &ready,
                    bool &cancelled) -> Task {
    ready.set_value();
    auto result = co_await s.sleep(1h);
    cancelled = !result && result.error().code == std::errc::operation_canceled;
  };
  REQUIRE(s.post(sleeper(s, suspended, cancelled)));
  bool ran{};
  std::thread owner([&] { ran = bool(s.run()); });
  suspended.get_future().wait();
  s.stop();
  s.stop();
  owner.join();
  CHECK(ran);
  CHECK(cancelled);
}

TEST_CASE("Coroutine sleep zero yields FIFO and stop does not retract "
          "committed Channel operations") {
  Scheduler s;
  using Pipe = SpscChannel<unsigned, 2>;
  Pipe channel;
  bool sent{}, received{}, cancelled{};
  unsigned value = 99;
  auto receiver = [](Scheduler &s, Pipe &channel, bool &received,
                     unsigned &value) -> Task {
    auto input = channel.receiver(s).value();
    received = co_await input.receive(value) == ChannelStatus::success;
  };
  auto sender = [](Scheduler &s, Pipe &channel, bool &sent,
                   bool &cancelled) -> Task {
    auto output = channel.sender(s).value();
    sent = co_await output.send(42) == ChannelStatus::success;
    // Receiver has committed42 when scanned. Stop cancels the later zero sleep,
    // but must leave the earlier successful receive intact.
    auto result = co_await s.sleep(0ns);
    cancelled = !result && result.error().code == std::errc::operation_canceled;
  };
  auto stopper = [](Scheduler &s) -> Task {
    (void)co_await s.sleep(0ns);
    s.stop();
  };
  REQUIRE(s.post(receiver(s, channel, received, value)));
  REQUIRE(s.post(sender(s, channel, sent, cancelled)));
  REQUIRE(s.post(stopper(s)));
  REQUIRE(s.run());
  CHECK(sent);
  CHECK(received);
  CHECK(value == 42);
  CHECK(cancelled);
}

namespace {
template <class C>
Task producer(Scheduler &s, C &channel, unsigned p, unsigned count, bool &ok) {
  auto sender = channel.sender(s).value();
  for (unsigned n = 0; n < count; ++n) {
    Message message{p, n};
    message.words.fill(std::uint64_t(p) << 32 | n);
    if (co_await sender.send(message) != ChannelStatus::success) {
      ok = false;
      break;
    }
  }
  s.stop();
}
template <class C>
Task consumer(Scheduler &s, C &channel, unsigned expected, bool &ok) {
  auto receiver = channel.receiver(s).value();
  std::array<unsigned, 4> next{};
  for (unsigned n = 0; n < expected; ++n) {
    Message message;
    if (co_await receiver.receive(message) != ChannelStatus::success) {
      ok = false;
      s.stop();
      co_return;
    }
    ok &= message.valid() && message.producer < 4;
    if (message.producer < 4)
      ok &= next[message.producer]++ == message.sequence;
  }
  Message sentinel{9, 9};
  ok &= co_await receiver.receive(sentinel) == ChannelStatus::closed;
  ok &= sentinel.producer == 9 && sentinel.sequence == 9;
  s.stop();
}
template <class C> void streams(C &channel, unsigned producers) {
  std::array<Scheduler, 4> send_schedulers;
  Scheduler receive_scheduler;
  std::array<bool, 5> ok{true, true, true, true, true};
  constexpr unsigned count = 1000;
  REQUIRE(receive_scheduler.post(
      consumer(receive_scheduler, channel, count * producers, ok[4])));
  std::thread receiver([&] { ok[4] &= bool(receive_scheduler.run()); });
  std::array<std::thread, 4> senders;
  for (unsigned p = 0; p < producers; ++p) {
    REQUIRE(send_schedulers[p].post(
        producer(send_schedulers[p], channel, p, count, ok[p])));
    senders[p] =
        std::thread([&, p] { ok[p] &= bool(send_schedulers[p].run()); });
  }
  for (unsigned p = 0; p < producers; ++p)
    senders[p].join();
  channel.close();
  receiver.join();
  for (bool value : ok)
    CHECK(value);
}
} // namespace
TEST_CASE("Coroutine Channels retain complete SPSC and MPSC messages across "
          "run owners") {
  SpscChannel<Message, 8> spsc;
  streams(spsc, 1);
  MpscChannel<Message, 8, 4> mpsc;
  streams(mpsc, 4);
}

TEST_CASE("Coroutine Channel MPSC close waits for publishing head and releases "
          "backpressure") {
  Scheduler s;
  MpscChannel<unsigned, 2, 2> channel;
  std::barrier phase(2);
  std::uint64_t position{};
  REQUIRE(ChannelTestAccess::reserve(channel, position));
  bool ok{}, closed{};
  unsigned output{};
  auto operations = [](Scheduler &s, MpscChannel<unsigned, 2, 2> &channel,
                       std::barrier<> &phase, bool &ok, bool &closed,
                       unsigned &output) -> Task {
    auto sender = channel.sender(s).value();
    auto receiver = channel.receiver(s).value();
    ok = sender.try_send(22) == ChannelStatus::success;
    channel.close();
    unsigned unchanged = 99;
    ok &= receiver.try_receive(unchanged) == ChannelStatus::would_block &&
          unchanged == 99;
    phase.arrive_and_wait();
    ok &= co_await receiver.receive(output) == ChannelStatus::success &&
          output == 11;
    ok &= co_await receiver.receive(output) == ChannelStatus::success &&
          output == 22;
    closed = co_await receiver.receive(output) == ChannelStatus::closed;
    s.stop();
  };
  std::thread publisher([&] {
    phase.arrive_and_wait();
    ChannelTestAccess::publish(channel, position, 11);
  });
  REQUIRE(s.post(operations(s, channel, phase, ok, closed, output)));
  REQUIRE(s.run());
  publisher.join();
  CHECK(ok);
  CHECK(closed);
}

TEST_CASE("Coroutine Channel stop cancels uncommitted sends without retracting "
          "accepted values") {
  Scheduler s;
  SpscChannel<unsigned, 2> channel;
  bool cancelled{}, drained{};
  auto work = [](Scheduler &s, SpscChannel<unsigned, 2> &channel,
                 bool &cancelled, bool &drained) -> Task {
    auto sender = channel.sender(s).value();
    auto receiver = channel.receiver(s).value();
    REQUIRE(sender.try_send(11) == ChannelStatus::success);
    REQUIRE(sender.try_send(22) == ChannelStatus::success);
    // Keep endpoint lifetimes in this coroutine while a second task stops it.
    auto result = co_await sender.send(33);
    cancelled = result == ChannelStatus::cancelled;
    unsigned value{};
    drained =
        receiver.try_receive(value) == ChannelStatus::success && value == 11;
    drained &=
        receiver.try_receive(value) == ChannelStatus::success && value == 22;
    drained &= receiver.try_receive(value) == ChannelStatus::would_block;
  };
  auto stop = [](Scheduler &s) -> Task {
    (void)co_await s.yield();
    s.stop();
  };
  REQUIRE(s.post(work(s, channel, cancelled, drained)));
  REQUIRE(s.post(stop(s)));
  REQUIRE(s.run());
  CHECK(cancelled);
  CHECK(drained);
}

namespace {
template <class F> bool aborts(F action) {
  std::fflush(nullptr);
  const auto child = ::fork();
  if (child < 0)
    return false;
  if (!child) {
    std::signal(SIGABRT, SIG_DFL);
    rlimit limits{0, 0};
    ::setrlimit(RLIMIT_CORE, &limits);
    action();
    ::_exit(0);
  }
  int status{};
  return ::waitpid(child, &status, 0) == child && WIFSIGNALED(status) &&
         WTERMSIG(status) == SIGABRT;
}
} // namespace
TEST_CASE("Coroutine lifetime contracts reject pending frames endpoints and "
          "foreign endpoint use") {
  CHECK(aborts([] {
    Scheduler s;
    unsigned count{}, destroyed{};
    auto result = s.post(counted(Tracked(destroyed), count));
    (void)result;
  }));
  CHECK(aborts([] {
    Scheduler s;
    SpscChannel<unsigned, 2> channel;
    auto task = [](Scheduler &s, SpscChannel<unsigned, 2> &channel) -> Task {
      auto sender = channel.sender(s).value();
      std::thread wrong([&] { (void)sender.try_send(1); });
      wrong.join();
      s.stop();
      co_return;
    };
    auto result = s.post(task(s, channel));
    (void)result;
    (void)s.run();
  }));
  CHECK(aborts([] {
    Scheduler s;
    auto task = [](Scheduler &s) -> Task {
      auto channel = std::make_unique<SpscChannel<unsigned, 2>>();
      auto sender = channel->sender(s).value();
      channel.reset();
      co_return;
    };
    auto result = s.post(task(s));
    (void)result;
    (void)s.run();
  }));
}

TEST_CASE("Coroutine submission and stop notifications survive the "
          "wait-registration sleep gap") {
  for (bool stopping : {false, true}) {
    Scheduler s;
    std::barrier phase(2);
    bool published{}, resumed{}, posted = true;
    auto flag = [](Scheduler &s, bool &published) -> Task {
      published = true;
      Access::wake(s); // Notify the private test waiter's changed condition.
      co_return;
    };
    auto waiter = [](Scheduler &s, std::barrier<> &phase, bool &published,
                     bool &resumed) -> Task {
      Access::RegistrationRace race{s, phase, published};
      co_await race;
      resumed = true;
      s.stop();
    };
    REQUIRE(s.post(waiter(s, phase, published, resumed)));
    std::thread publisher([&] {
      phase.arrive_and_wait();
      if (stopping)
        s.stop();
      else
        posted = bool(s.post(flag(s, published)));
      phase.arrive_and_wait();
    });
    REQUIRE(s.run());
    publisher.join();
    CHECK(posted);
    CHECK(resumed);
    CHECK(published == !stopping);
  }
}

TEST_CASE("Coroutine Channel pending endpoints reject duplicate receives and "
          "cancellation leaves data intact") {
  Scheduler s;
  using Pipe = SpscChannel<unsigned, 2>;
  Pipe channel;
  bool busy{}, cancelled{}, intact{};
  auto duplicate = [](Scheduler &s, Pipe::Receiver &receiver,
                      bool &busy) -> Task {
    unsigned output = 99;
    busy = receiver.try_receive(output) == ChannelStatus::busy;
    busy &= co_await receiver.receive(output) == ChannelStatus::busy;
    busy &= output == 99;
    s.stop();
  };
  auto root = [&duplicate](Scheduler &s, Pipe &channel, bool &busy,
                           bool &cancelled, bool &intact) -> Task {
    auto input = channel.receiver(s).value();
    auto output = channel.sender(s).value();
    REQUIRE(s.post(duplicate(s, input, busy)));
    unsigned value = 99;
    cancelled = co_await input.receive(value) == ChannelStatus::cancelled;
    intact = value == 99;
    intact &= output.try_send(42) == ChannelStatus::success;
    intact &= input.try_receive(value) == ChannelStatus::success && value == 42;
  };
  REQUIRE(s.post(root(s, channel, busy, cancelled, intact)));
  REQUIRE(s.run());
  CHECK(busy);
  CHECK(cancelled);
  CHECK(intact);
}

TEST_CASE("Coroutine Channel close rejects a pending full sender and drains "
          "accepted values") {
  Scheduler s;
  using Pipe = SpscChannel<unsigned, 2>;
  Pipe channel;
  bool closed{}, intact{};
  auto closer = [](Pipe &channel) -> Task {
    channel.close();
    co_return;
  };
  auto root = [&closer](Scheduler &s, Pipe &channel, bool &closed,
                        bool &intact) -> Task {
    auto input = channel.receiver(s).value();
    auto output = channel.sender(s).value();
    REQUIRE(output.try_send(11) == ChannelStatus::success);
    REQUIRE(output.try_send(22) == ChannelStatus::success);
    REQUIRE(s.post(closer(channel)));
    closed = co_await output.send(33) == ChannelStatus::closed;
    unsigned value = 99;
    intact = input.try_receive(value) == ChannelStatus::success && value == 11;
    intact &= input.try_receive(value) == ChannelStatus::success && value == 22;
    intact &= input.try_receive(value) == ChannelStatus::closed && value == 22;
    s.stop();
  };
  REQUIRE(s.post(root(s, channel, closed, intact)));
  REQUIRE(s.run());
  CHECK(closed);
  CHECK(intact);
}

namespace {
struct AtomicTracked {
  std::atomic<unsigned> *destroyed;
  explicit AtomicTracked(std::atomic<unsigned> &value) : destroyed(&value) {}
  AtomicTracked(AtomicTracked &&other)
      : destroyed(std::exchange(other.destroyed, nullptr)) {}
  ~AtomicTracked() {
    if (destroyed)
      destroyed->fetch_add(1);
  }
};
Task concurrent_task(AtomicTracked guard, std::atomic<unsigned> &entered) {
  (void)guard;
  entered.fetch_add(1);
  co_return;
}
} // namespace
TEST_CASE("Coroutine stop racing concurrent posts reclaims every frame without "
          "executing rejected tasks") {
  Scheduler s;
  std::barrier start(5);
  std::atomic<unsigned> destroyed{}, entered{}, accepted{};
  bool ran{};
  std::thread owner([&] { ran = bool(s.run()); });
  std::array<std::thread, 4> publishers;
  std::array<bool, 4> valid{true, true, true, true};
  for (unsigned p = 0; p < 4; ++p)
    publishers[p] = std::thread([&, p] {
      start.arrive_and_wait();
      for (unsigned n = 0; n < 100; ++n) {
        auto task = concurrent_task(AtomicTracked(destroyed), entered);
        auto result = s.post(std::move(task));
        if (result)
          accepted.fetch_add(1);
        else
          valid[p] &= result.error().code == std::errc::no_buffer_space ||
                      result.error().code == std::errc::operation_canceled;
      }
    });
  start.arrive_and_wait();
  s.stop();
  for (auto &publisher : publishers)
    publisher.join();
  owner.join();
  CHECK(ran);
  CHECK(destroyed == 400);
  CHECK(entered <= accepted);
  CHECK(Access::used(s) == 0);
  for (bool value : valid)
    CHECK(value);
}

TEST_CASE("Coroutine backwards monotonic source is an infrastructure error "
          "with cooperative cleanup") {
  Scheduler s;
  Access::Clock clock{5};
  Access::clock(s, clock);
  bool cancelled{};
  auto pending = [](Scheduler &s, bool &cancelled) -> Task {
    auto result = co_await s.sleep(1h);
    cancelled = !result && result.error().code == std::errc::operation_canceled;
  };
  auto backwards = [](Scheduler &s, Access::Clock &clock) -> Task {
    clock.now = 4;
    (void)co_await s.sleep(0ns);
  };
  REQUIRE(s.post(pending(s, cancelled)));
  REQUIRE(s.post(backwards(s, clock)));
  auto result = s.run();
  CHECK_FALSE(result);
  CHECK(result.error().code == std::errc::invalid_argument);
  CHECK(cancelled);
  CHECK(Access::used(s) == 0);
}

TEST_CASE("Coroutine initialization failure rejects post without consuming its "
          "frame and stops run") {
  Scheduler s;
  Access::initialization_failure(s);
  unsigned entered{}, destroyed{};
  auto task = counted(Tracked(destroyed), entered);
  const auto address = Access::frame(task);
  auto post = s.post(std::move(task));
  CHECK_FALSE(post);
  CHECK(post.error().code == std::errc::io_error);
  CHECK(Access::frame(task) == address);
  auto run = s.run();
  CHECK_FALSE(run);
  CHECK(run.error().code == std::errc::io_error);
  CHECK(s.stop_requested());
  CHECK(entered == 0);
  CHECK(destroyed == 0);
}

TEST_CASE("Coroutine bound owner can release persistent endpoints after run "
          "before cross-thread destruction") {
  Scheduler s;
  using Pipe = SpscChannel<unsigned, 2>;
  Pipe pipe;
  bool released{};
  std::thread owner([&] {
    std::optional<Pipe::Receiver> receiver;
    auto setup = [](Scheduler &s, Pipe &pipe,
                    std::optional<Pipe::Receiver> &receiver) -> Task {
      receiver.emplace(pipe.receiver(s).value());
      s.stop();
      co_return;
    };
    const auto posted = s.post(setup(s, pipe, receiver));
    if (!posted || !s.run())
      return;
    receiver.reset();
    released = true;
  });
  owner.join();
  CHECK(released);
}

TEST_CASE("Coroutine poll separates current yield from next round zero sleep") {
  Scheduler s;
  std::vector<unsigned> trace;
  unsigned destroyed{};
  auto task = [](Scheduler &s, std::vector<unsigned> &trace, unsigned n,
                 Tracked guard) -> Task {
    (void)guard;
    trace.push_back(n);
    CHECK(co_await s.yield());
    trace.push_back(n + 10);
    CHECK(co_await s.sleep(0ns));
    trace.push_back(n + 20);
    CHECK(co_await s.sleep(0ns));
    trace.push_back(n + 30);
  };
  REQUIRE(s.poll().value() == PollState::idle);
  REQUIRE(s.post(task(s, trace, 1, Tracked(destroyed))));
  REQUIRE(s.post(task(s, trace, 2, Tracked(destroyed))));
  CHECK(s.poll().value() == PollState::ready);
  CHECK(trace == std::vector<unsigned>{1, 2, 11, 12});
  CHECK(destroyed == 0);
  CHECK(s.poll().value() == PollState::ready);
  CHECK(trace == std::vector<unsigned>{1, 2, 11, 12, 21, 22});
  CHECK(s.poll().value() == PollState::idle);
  CHECK(trace == std::vector<unsigned>{1, 2, 11, 12, 21, 22, 31, 32});
  CHECK(destroyed == 2);
  CHECK(Access::used(s) == 0);
  CHECK(s.poll().value() == PollState::idle);
  s.stop();
  CHECK(s.poll().value() == PollState::stopped);
  CHECK(s.poll().value() == PollState::stopped);
}

TEST_CASE("Coroutine poll has no implicit current round retry limit") {
  Scheduler s;
  unsigned retries{};
  auto busy = [](Scheduler &s, unsigned &retries) -> Task {
    for (; retries < 1024; ++retries)
      CHECK(co_await s.yield());
  };
  REQUIRE(s.post(busy(s, retries)));
  CHECK(s.poll().value() == PollState::idle);
  CHECK(retries == 1024);
  CHECK(Access::used(s) == 0);
  // An empty bound scheduler needs no stop to authorize destruction.
}

TEST_CASE("Coroutine poll defers owner and cross thread mid round posts") {
  Scheduler s;
  std::barrier phase(2);
  std::vector<unsigned> trace;
  const auto owner = std::this_thread::get_id();
  auto child = [](std::vector<unsigned> &trace, unsigned n,
                  std::thread::id owner) -> Task {
    CHECK(std::this_thread::get_id() == owner);
    trace.push_back(n);
    co_return;
  };
  auto parent = [](Scheduler &s, std::vector<unsigned> &trace,
                   std::barrier<> &phase, Task child) -> Task {
    trace.push_back(1);
    CHECK(s.post(std::move(child)));
    phase.arrive_and_wait();
    phase.arrive_and_wait();
    CHECK(co_await s.yield());
    trace.push_back(4);
    CHECK(co_await s.sleep(0ns));
    trace.push_back(5);
  };
  REQUIRE(s.post(parent(s, trace, phase, child(trace, 2, owner))));
  bool posted{};
  std::thread producer([&] {
    phase.arrive_and_wait();
    posted = bool(s.post(child(trace, 3, owner)));
    phase.arrive_and_wait();
  });
  const auto first = s.poll();
  producer.join();
  REQUIRE(first);
  CHECK(*first == PollState::ready);
  CHECK(posted);
  CHECK(trace == std::vector<unsigned>{1, 4});
  CHECK(s.poll().value() == PollState::idle);
  CHECK(trace == std::vector<unsigned>{1, 4, 5, 2, 3});
}

TEST_CASE(
    "Coroutine poll binds its first driver and permits owner poll to run") {
  Scheduler s;
  REQUIRE(s.poll().value() == PollState::idle);
  bool rejected{};
  std::thread foreign([&] {
    auto poll = s.poll();
    auto run = s.run();
    rejected = !poll && !run &&
               poll.error().code == std::errc::operation_not_permitted &&
               run.error().code == std::errc::operation_not_permitted;
  });
  foreign.join();
  CHECK(rejected);
  auto task = [](Scheduler &s) -> Task {
    auto poll = s.poll();
    auto run = s.run();
    CHECK_FALSE(poll);
    CHECK_FALSE(run);
    CHECK(poll.error().code == std::errc::operation_in_progress);
    CHECK(run.error().code == std::errc::operation_in_progress);
    CHECK(co_await s.sleep(0ns));
    s.stop();
  };
  REQUIRE(s.post(task(s)));
  REQUIRE(s.poll().value() == PollState::ready);
  REQUIRE(s.run());
  CHECK(s.poll().value() == PollState::stopped);
  auto again = s.run();
  CHECK_FALSE(again);
  CHECK(again.error().code == std::errc::operation_in_progress);
}

TEST_CASE("Coroutine poll checks sleep expiry only at the round boundary") {
  Scheduler s;
  Access::Clock clock{100};
  Access::clock(s, clock);
  bool expired{};
  auto timer = [](Scheduler &s, bool &expired) -> Task {
    CHECK(co_await s.sleep(10ns));
    expired = true;
  };
  auto advance = [](Scheduler &s, Access::Clock &clock, bool &expired) -> Task {
    clock.now = 110;
    for (unsigned n = 0; n < 100; ++n) {
      CHECK(co_await s.yield());
      CHECK_FALSE(expired);
    }
  };
  REQUIRE(s.post(timer(s, expired)));
  REQUIRE(s.poll().value() == PollState::idle);
  clock.now = 109;
  REQUIRE(s.post(advance(s, clock, expired)));
  CHECK(s.poll().value() == PollState::idle);
  CHECK_FALSE(expired);
  CHECK(s.poll().value() == PollState::idle);
  CHECK(expired);
}

TEST_CASE("Coroutine poll never waits for an unpublished MPSC head on stop") {
  Scheduler s;
  std::uint64_t position{};
  unsigned entered{}, destroyed{};
  REQUIRE(Access::reserve(s, position));
  REQUIRE(s.post(counted(Tracked(destroyed), entered)));
  s.stop();
  CHECK(s.poll().value() == PollState::idle);
  CHECK(Access::used(s) == 2);
  CHECK(destroyed == 0);
  Access::publish(s, position, counted(Tracked(destroyed), entered));
  CHECK(s.poll().value() == PollState::stopped);
  CHECK(entered == 0);
  CHECK(destroyed == 2);
}

TEST_CASE("Coroutine poll retains errors until cooperative cleanup completes") {
  Scheduler s;
  Access::Clock clock;
  Access::clock(s, clock);
  unsigned cleaned{};
  auto task = [](Scheduler &s, unsigned &cleaned) -> Task {
    auto wait = co_await s.sleep(1h);
    CHECK_FALSE(wait);
    CHECK(wait.error().code == std::errc::operation_canceled);
    // A stopped task may need another round to finish its cleanup.
    CHECK_FALSE(co_await s.sleep(0ns));
    ++cleaned;
  };
  REQUIRE(s.post(task(s, cleaned)));
  REQUIRE(s.poll().value() == PollState::idle);
  clock.error = EIO;
  CHECK(s.poll().value() == PollState::ready);
  CHECK(cleaned == 0);
  CHECK(s.stop_requested());
  CHECK(Access::used(s) == 1);
  auto final = s.poll();
  CHECK_FALSE(final);
  CHECK(final.error().code == std::errc::io_error);
  CHECK(cleaned == 1);
  CHECK(Access::used(s) == 0);
  auto again = s.poll();
  CHECK_FALSE(again);
  CHECK(again.error().code == std::errc::io_error);
}

TEST_CASE(
    "Coroutine poll commits Channel waits for the next round and preserves "
    "their result on stop") {
  Scheduler s;
  SpscChannel<unsigned, 2> channel;
  unsigned value = 99;
  bool resumed{}, sent{};
  auto receiver = [](Scheduler &s, SpscChannel<unsigned, 2> &channel,
                     unsigned &value, bool &resumed) -> Task {
    auto input = channel.receiver(s).value();
    CHECK(co_await input.receive(value) == ChannelStatus::success);
    resumed = true;
  };
  auto sender = [](Scheduler &s, SpscChannel<unsigned, 2> &channel,
                   bool &sent) -> Task {
    auto output = channel.sender(s).value();
    sent = output.try_send(42) == ChannelStatus::success;
    co_return;
  };
  REQUIRE(s.post(receiver(s, channel, value, resumed)));
  REQUIRE(s.post(sender(s, channel, sent)));
  CHECK(s.poll().value() == PollState::ready);
  CHECK(sent);
  CHECK(value == 42); // End-of-round readiness committed the receive.
  CHECK_FALSE(resumed);
  s.stop();
  CHECK(s.poll().value() == PollState::stopped);
  CHECK(resumed);
}

TEST_CASE("Coroutine run and consecutive polls use identical round ordering") {
  auto exercise = [](bool manual) {
    Scheduler s;
    std::vector<unsigned> trace;
    auto task = [](Scheduler &s, std::vector<unsigned> &trace,
                   unsigned n) -> Task {
      trace.push_back(n);
      CHECK(co_await s.yield());
      trace.push_back(n + 10);
      CHECK(co_await s.sleep(0ns));
      trace.push_back(n + 20);
      CHECK(co_await s.sleep(0ns));
      if (n == 2)
        s.stop();
    };
    CHECK(s.post(task(s, trace, 1)));
    CHECK(s.post(task(s, trace, 2)));
    if (manual) {
      for (unsigned round = 0; round < 3; ++round) {
        auto result = s.poll();
        CHECK(result);
        CHECK(*result == (round == 2 ? PollState::stopped : PollState::ready));
      }
    } else
      CHECK(s.run());
    return trace;
  };
  const std::vector<unsigned> expected{1, 2, 11, 12, 21, 22};
  CHECK(exercise(true) == expected);
  CHECK(exercise(false) == expected);
}

TEST_CASE(
    "Coroutine run_until_complete returns empty and can be reused before run") {
  Scheduler s;
  REQUIRE(s.run_until_complete());
  CHECK_FALSE(s.stop_requested());
  unsigned entered{}, destroyed{};
  for (unsigned batch = 0; batch < 3; ++batch) {
    REQUIRE(s.post(counted(Tracked(destroyed), entered)));
    REQUIRE(s.run_until_complete());
    CHECK(entered == batch + 1);
    CHECK(destroyed == batch + 1);
    CHECK(Access::used(s) == 0);
    CHECK_FALSE(s.stop_requested());
  }
  REQUIRE(s.poll().value() == PollState::idle);
  REQUIRE(s.post(counted(Tracked(destroyed), entered)));
  REQUIRE(s.poll().value() == PollState::idle);
  REQUIRE(s.run_until_complete());
  CHECK(entered == 4);
  CHECK(destroyed == 4);
  // Natural completion neither consumes the one persistent run nor closes post.
  REQUIRE(s.post(stop_task(s)));
  REQUIRE(s.run());
  REQUIRE(s.run_until_complete());
  CHECK_FALSE(s.run());
}

TEST_CASE("Coroutine run_until_complete drains later rounds and nested posts "
          "in FIFO") {
  Scheduler s;
  std::vector<unsigned> trace;
  unsigned entered{}, destroyed{};
  auto task = [](Scheduler &s, std::vector<unsigned> &trace, unsigned id,
                 unsigned &entered, unsigned &destroyed) -> Task {
    trace.push_back(id);
    CHECK(co_await s.yield());
    trace.push_back(id + 10);
    if (id == 1)
      CHECK(s.post(counted(Tracked(destroyed), entered)));
    CHECK(co_await s.sleep(0ns));
    trace.push_back(id + 20);
  };
  REQUIRE(s.post(task(s, trace, 1, entered, destroyed)));
  REQUIRE(s.post(task(s, trace, 2, entered, destroyed)));
  REQUIRE(s.run_until_complete());
  CHECK(trace == std::vector<unsigned>{1, 2, 11, 12, 21, 22});
  CHECK(entered == 1);
  CHECK(destroyed == 1);
  CHECK(Access::used(s) == 0);
  CHECK_FALSE(s.stop_requested());
}

TEST_CASE(
    "Coroutine run_until_complete waits for all timers without waking early") {
  Scheduler s;
  std::vector<unsigned> trace;
  auto timer = [](Scheduler &s, std::vector<unsigned> &trace, unsigned id,
                  std::chrono::nanoseconds duration) -> Task {
    const auto start = std::chrono::steady_clock::now();
    CHECK(co_await s.sleep(duration));
    CHECK(std::chrono::steady_clock::now() - start >= duration);
    trace.push_back(id);
  };
  REQUIRE(s.post(timer(s, trace, 1, 1ms)));
  REQUIRE(s.post(timer(s, trace, 2, 3ms)));
  REQUIRE(s.run_until_complete());
  CHECK(trace == std::vector<unsigned>{1, 2});
  CHECK(Access::used(s) == 0);
  CHECK_FALSE(s.stop_requested());
}

TEST_CASE(
    "Coroutine run_until_complete retains Channel waits and concurrent posts") {
  Scheduler receiver, sender;
  SpscChannel<unsigned, 2> channel;
  std::promise<void> listening;
  bool received = true, sent = true, ran{};
  unsigned entered{}, destroyed{};
  std::thread::id owner, destroyed_on;
  auto input = [](Scheduler &s, SpscChannel<unsigned, 2> &channel,
                  std::promise<void> &listening, bool &ok) -> Task {
    auto endpoint = channel.receiver(s).value();
    listening.set_value();
    for (unsigned n = 0; n < 512; ++n) {
      unsigned value = UINT32_MAX;
      ok &= co_await endpoint.receive(value) == ChannelStatus::success;
      ok &= value == n;
    }
    unsigned value = 99;
    ok &= co_await endpoint.receive(value) == ChannelStatus::closed;
    ok &= value == 99;
  };
  auto output = [](Scheduler &s, SpscChannel<unsigned, 2> &channel,
                   bool &ok) -> Task {
    auto endpoint = channel.sender(s).value();
    for (unsigned n = 0; n < 512; ++n)
      ok &= co_await endpoint.send(n) == ChannelStatus::success;
    channel.close();
  };
  REQUIRE(receiver.post(input(receiver, channel, listening, received)));
  std::thread worker([&] {
    owner = std::this_thread::get_id();
    ran = bool(receiver.run_until_complete());
  });
  listening.get_future().wait();
  const auto concurrent = receiver.run_until_complete();
  CHECK_FALSE(concurrent);
  CHECK(concurrent.error().code == std::errc::operation_in_progress);
  CHECK(receiver.post(counted(Tracked(destroyed, &destroyed_on), entered)));
  REQUIRE(sender.post(output(sender, channel, sent)));
  REQUIRE(sender.run_until_complete());
  worker.join();
  CHECK(ran);
  CHECK(received);
  CHECK(sent);
  CHECK(entered == 1);
  CHECK(destroyed == 1);
  CHECK(destroyed_on == owner);
  CHECK(Access::used(receiver) == 0);
  CHECK_FALSE(receiver.stop_requested());
  CHECK_FALSE(sender.stop_requested());
}

TEST_CASE(
    "Coroutine run_until_complete waits for publication before task credit") {
  Scheduler s;
  std::atomic<unsigned> rounds{};
  Access::count_rounds(s, rounds);
  REQUIRE(Access::begin_post(s));
  CHECK(Access::used(s) == 0);
  std::promise<void> finished;
  auto completion = finished.get_future();
  bool ran{};
  std::thread worker([&] {
    ran = bool(s.run_until_complete());
    finished.set_value();
  });
  // Require two observed rounds: a premature return after the first empty
  // round fails without relying on a host wakeup-latency threshold.
  while (rounds.load(std::memory_order_acquire) < 2 &&
         completion.wait_for(0s) != std::future_status::ready) {
    Access::wake(s);
    std::this_thread::yield();
  }
  CHECK(rounds.load(std::memory_order_acquire) >= 2);
  CHECK(completion.wait_for(0s) == std::future_status::timeout);
  // A producer may finish without a task (e.g. a rejected capacity attempt).
  Access::finish_post(s);
  worker.join();
  CHECK(ran);
  CHECK_FALSE(s.stop_requested());
}

TEST_CASE("Coroutine run_until_complete waits for an unpublished MPSC head") {
  Scheduler s;
  std::atomic<unsigned> rounds{};
  Access::count_rounds(s, rounds);
  std::uint64_t position{};
  unsigned entered{}, destroyed{};
  REQUIRE(Access::reserve(s, position));
  REQUIRE(s.post(counted(Tracked(destroyed), entered)));
  std::promise<void> finished;
  auto completion = finished.get_future();
  bool ran{};
  std::thread worker([&] {
    ran = bool(s.run_until_complete());
    finished.set_value();
  });
  while (rounds.load(std::memory_order_acquire) < 2 &&
         completion.wait_for(0s) != std::future_status::ready) {
    Access::wake(s);
    std::this_thread::yield();
  }
  CHECK(rounds.load(std::memory_order_acquire) >= 2);
  CHECK(completion.wait_for(0s) == std::future_status::timeout);
  Access::publish(s, position, counted(Tracked(destroyed), entered));
  worker.join();
  CHECK(ran);
  CHECK(entered == 2);
  CHECK(destroyed == 2);
  CHECK(Access::used(s) == 0);
}

TEST_CASE(
    "Coroutine run_until_complete rejects recursive and foreign driving") {
  Scheduler s;
  auto task = [](Scheduler &s) -> Task {
    auto complete = s.run_until_complete();
    auto run = s.run();
    auto poll = s.poll();
    CHECK_FALSE(complete);
    CHECK(complete.error().code == std::errc::operation_in_progress);
    CHECK_FALSE(run);
    CHECK(run.error().code == std::errc::operation_in_progress);
    CHECK_FALSE(poll);
    CHECK(poll.error().code == std::errc::operation_in_progress);
    co_return;
  };
  REQUIRE(s.post(task(s)));
  REQUIRE(s.run_until_complete());
  bool rejected{};
  std::thread foreign([&] {
    auto result = s.run_until_complete();
    rejected =
        !result && result.error().code == std::errc::operation_not_permitted;
  });
  foreign.join();
  CHECK(rejected);
  REQUIRE(s.run_until_complete());
}

TEST_CASE(
    "Coroutine run_until_complete stop cancels waits and drains cleanup") {
  Scheduler s;
  std::promise<void> started;
  bool cleaned{}, ran{};
  auto task = [](Scheduler &s, std::promise<void> &started,
                 bool &cleaned) -> Task {
    started.set_value();
    auto wait = co_await s.sleep(1h);
    CHECK_FALSE(wait);
    CHECK(wait.error().code == std::errc::operation_canceled);
    CHECK_FALSE(co_await s.sleep(0ns));
    cleaned = true;
  };
  REQUIRE(s.post(task(s, started, cleaned)));
  std::thread worker([&] { ran = bool(s.run_until_complete()); });
  started.get_future().wait();
  s.stop();
  s.stop();
  worker.join();
  CHECK(ran);
  CHECK(cleaned);
  CHECK(Access::used(s) == 0);

  Scheduler unstarted;
  unsigned entered{}, destroyed{};
  REQUIRE(unstarted.post(counted(Tracked(destroyed), entered)));
  unstarted.stop();
  REQUIRE(unstarted.run_until_complete());
  CHECK(entered == 0);
  CHECK(destroyed == 1);
}

TEST_CASE("Coroutine run_until_complete retains infrastructure failure after "
          "cleanup") {
  Scheduler s;
  Access::Clock clock;
  Access::clock(s, clock);
  bool cleaned{};
  auto task = [](Scheduler &s, Access::Clock &clock, bool &cleaned) -> Task {
    clock.error = EIO;
    CHECK_FALSE(co_await s.sleep(0ns));
    CHECK_FALSE(co_await s.sleep(0ns));
    cleaned = true;
  };
  REQUIRE(s.post(task(s, clock, cleaned)));
  auto result = s.run_until_complete();
  CHECK_FALSE(result);
  CHECK(result.error().code == std::errc::io_error);
  CHECK(cleaned);
  CHECK(Access::used(s) == 0);
  auto again = s.run_until_complete();
  CHECK_FALSE(again);
  CHECK(again.error().code == std::errc::io_error);
}

TEST_CASE("EE startup returns worker scheduler failure after joining") {
  reemotion::host::WindowOptions options;
  options.enabled = true;
  auto app = reemotion::host::Application::create(options);
  REQUIRE(app);
  struct Startup {
    Access::Clock clock{0, EIO};
    bool posted{}, entered{};
    static Task followup(Startup &startup) {
      startup.entered = true;
      co_return;
    }
    static void execute(void *p,
                        const reemotion::host::ExecutionContext &context) {
      auto &startup = *static_cast<Startup *>(p);
      Access::clock(context.scheduler, startup.clock);
      startup.posted = bool(context.scheduler.post(followup(startup)));
    }
  } startup;
  const auto result = (*app)->run({&startup, Startup::execute});
  CHECK_FALSE(result);
  CHECK(result.error().code == std::errc::io_error);
  CHECK(startup.posted);
  CHECK_FALSE(startup.entered);
}

TEST_CASE(
    "Coroutine notification wakes timed waits and preserves round deadlines") {
  Scheduler scheduler;
  SchedulerTestAccess::Clock clock{100};
  SchedulerTestAccess::clock(scheduler, clock);
  Notification notice;
  std::vector<WakeReason> results;
  auto task = [](Scheduler &s, Notification &n,
                 std::vector<WakeReason> &out) -> Task {
    auto seen = n.sequence();
    auto first = co_await n.wait_for(s, seen, 10ns);
    REQUIRE(first);
    out.push_back(*first);
    seen = n.sequence();
    auto second = co_await n.wait_for(s, seen, 10ns);
    REQUIRE(second);
    out.push_back(*second);
  };
  REQUIRE(scheduler.post(task(scheduler, notice, results)));
  REQUIRE(scheduler.poll());
  CHECK(results.empty());
  notice.notify();
  REQUIRE(scheduler.poll());
  REQUIRE(results.size() == 1);
  CHECK(results[0] == WakeReason::notified);
  clock.now = 109;
  REQUIRE(scheduler.poll());
  CHECK(results.size() == 1);
  clock.now = 110;
  REQUIRE(scheduler.poll());
  REQUIRE(results.size() == 2);
  CHECK(results[1] == WakeReason::timeout);

  results.clear();
  REQUIRE(scheduler.post(task(scheduler, notice, results)));
  REQUIRE(scheduler.poll());
  auto advance = [](SchedulerTestAccess::Clock &clock) -> Task {
    clock.now += 10;
    co_return;
  };
  REQUIRE(scheduler.post(advance(clock)));
  REQUIRE(scheduler.poll());
  CHECK(results.empty()); // Time changed inside a body, after the timeout pass.
  REQUIRE(scheduler.poll());
  REQUIRE(results.size() == 1);
  CHECK(results[0] == WakeReason::timeout);
  notice.notify();
  REQUIRE(scheduler.run_until_complete());
}

TEST_CASE("Coroutine notification retains pre-registration signals and cancels "
          "idle waits") {
  for (bool timed : {false, true}) {
    Scheduler scheduler;
    Notification notice;
    std::binary_semaphore entered(0), completed(0);
    unsigned received{};
    bool cancelled{};
    auto task = [](Scheduler &s, Notification &n,
                   std::binary_semaphore &entered, unsigned &received,
                   bool &cancelled, bool timed) -> Task {
      for (unsigned i = 0; i < 64; ++i) {
        const auto seen = n.sequence();
        entered.release();
        auto result =
            timed ? co_await n.wait_for(s, seen, 1h) : co_await n.wait(s, seen);
        if (!result) {
          cancelled = true;
          co_return;
        }
        CHECK(*result == WakeReason::notified);
        ++received;
      }
      entered.release();
      auto result = co_await n.wait(s, n.sequence());
      cancelled = !result;
    };
    REQUIRE(scheduler.post(
        task(scheduler, notice, entered, received, cancelled, timed)));
    std::thread owner([&] {
      CHECK(scheduler.run_until_complete());
      completed.release();
    });
    for (unsigned i = 0; i < 64; ++i) {
      CHECK(entered.try_acquire_for(5s));
      notice.notify();
    }
    CHECK(entered.try_acquire_for(5s));
    scheduler.stop();
    CHECK(completed.try_acquire_for(5s));
    owner.join();
    CHECK(received == 64);
    CHECK(cancelled);
  }
}

TEST_CASE(
    "Coroutine notification validates durations and detaches on completion") {
  Scheduler scheduler;
  SchedulerTestAccess::Clock clock{UINT64_MAX - 5};
  SchedulerTestAccess::clock(scheduler, clock);
  Notification notice;
  unsigned errors{};
  auto task = [](Scheduler &s, Notification &n, unsigned &errors) -> Task {
    auto negative = co_await n.wait_for(s, n.sequence(), -1ns);
    CHECK_FALSE(negative);
    errors += !negative;
    auto overflow = co_await n.wait_for(s, n.sequence(), 10ns);
    CHECK_FALSE(overflow);
    errors += !overflow;
  };
  REQUIRE(scheduler.post(task(scheduler, notice, errors)));
  REQUIRE(scheduler.run_until_complete());
  CHECK(errors == 2);
  // A late producer must not retain the scheduler through a completed waiter.
  notice.notify();
}

TEST_CASE("Runtime pause time projection preserves fractional host funding and "
          "rejects backwards time") {
  struct Backend {
    std::uint64_t time = 1000000000;
    static std::uint64_t now(void *p) {
      return static_cast<Backend *>(p)->time;
    }
    static runtime::ClockWaitResult wait(void *, std::uint64_t) {
      return runtime::ClockWaitResult::ready;
    }
    static void cancel(void *) {}
  } backend;
  runtime::ClockSourceHost host{&backend, Backend::now, Backend::wait,
                                Backend::cancel};
  auto source = runtime::ClockSource::create(&host);
  REQUIRE(source);
  runtime::detail::ExecutionClock clock{**source};
  REQUIRE(clock.now());
  backend.time += 123;
  REQUIRE(clock.freeze(true));
  CHECK(*clock.now() == 1000000123);
  backend.time += UINT64_C(3600000000000);
  CHECK(*clock.now() == 1000000123);
  REQUIRE(clock.freeze(false));
  CHECK(*clock.now() == 1000000123);
  backend.time += 7;
  CHECK(*clock.now() == 1000000130);
  REQUIRE(clock.freeze(true));
  backend.time += 15;
  REQUIRE(clock.freeze(false));
  CHECK(*clock.now() == 1000000130);
  --backend.time;
  CHECK_FALSE(clock.now());
}

TEST_CASE("Execution control coalesces requests and binds one session") {
  runtime::ExecutionControl control;
  CHECK((!control.paused() && !control.pause_requested()));
  control.set_paused(true);
  const auto sequence =
      runtime::detail::ControlAccess::notice(control).sequence();
  control.set_paused(true);
  CHECK(runtime::detail::ControlAccess::notice(control).sequence() == sequence);
  runtime::detail::ControlSession owner(&control);
  REQUIRE(owner.bound);
  CHECK_FALSE(runtime::detail::ControlAccess::bind(control));
  CHECK((control.pause_requested() && !control.paused()));
  REQUIRE(runtime::detail::ControlAccess::publish(control, true));
  CHECK(control.paused());
  control.set_paused(false);
  CHECK((!control.pause_requested() && control.paused()));
  CHECK_FALSE(runtime::detail::ControlAccess::publish(control, true));
  CHECK(runtime::detail::ControlAccess::publish(control, false));
  runtime::detail::ControlAccess::finish(control);
  control.set_paused(true);
  CHECK(runtime::detail::ControlAccess::finished(control));
}
