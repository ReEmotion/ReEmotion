#include "event_wake.hpp"
#include "gs_task.hpp"
#include "reemotion/gs/gs.hpp"
#include <atomic>
#include <chrono>
#include <doctest/doctest.h>
#include <functional>
#include <semaphore>
#include <thread>

namespace {
using namespace reemotion;
struct Sink final : gs::Backend {
  unsigned uploads{}, finishes{}, frames{}, cluts{}, feedbacks{}, recorded{};
  std::uint32_t field{};
  gs::Scanout last_scan;
  bool valid = true;
  bool present_ok = true;
  bool finish_ok = true;
  bool record_ok = true;
  std::function<void()> on_finish;
  std::function<void()> on_present;
  std::string message;
  bool draw(const gs::Draw &) override { return true; }
  bool flush_draws() override {
    ++recorded;
    return record_ok;
  }
  bool load_clut(const gs::ClutLoad &load) override {
    ++cluts;
    valid &= load.texclut == uploads && cluts == uploads;
    return true;
  }
  bool texture_flush() override { return true; }
  bool upload(std::uint64_t, std::uint64_t, std::uint64_t,
              std::span<const std::byte> bytes) override {
    ++uploads;
    for (auto b : bytes)
      valid &= b == std::byte(uploads & 255);
    return true;
  }
  bool download(std::uint64_t, std::uint64_t, std::uint64_t, std::uint32_t at,
                std::span<std::byte> bytes) override {
    for (unsigned i = 0; i < bytes.size(); ++i)
      bytes[i] = std::byte((at + i) & 255);
    return true;
  }
  bool finish() override {
    ++finishes;
    if (on_finish)
      on_finish();
    return finish_ok;
  }
  bool present(const gs::Scanout &scan) override {
    last_scan = scan;
    field = scan.field;
    feedbacks += scan.extwrite & 1;
    if (uploads)
      valid &= field == (uploads & 1);
    ++frames;
    if (on_present)
      on_present();
    return present_ok;
  }
  bool reset() override { return true; }
  const std::string &error() const override { return message; }
};
void word(std::vector<std::byte> &p, std::uint64_t lo, std::uint64_t hi) {
  for (unsigned i = 0; i < 8; ++i)
    p.push_back(std::byte(lo >> (i * 8)));
  for (unsigned i = 0; i < 8; ++i)
    p.push_back(std::byte(hi >> (i * 8)));
}
} // namespace
TEST_CASE("GS pause drain inserts one ordered GPU completion marker") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  const auto port = transport.port();
  unsigned notified = 0;
  const auto notify = [](void *p) { ++*static_cast<unsigned *>(p); };
  REQUIRE(port.advance(port.owner, 1));
  REQUIRE(transport.pump(core));
  CHECK(sink.finishes ==
        0); // Normal presentation acknowledgement is not a fence.
  CHECK(port.drain(port.owner, &notified, notify) == 5);
  CHECK(port.drain(port.owner, &notified, notify) == 5);
  CHECK(sink.finishes == 0);
  REQUIRE(transport.pump(core));
  CHECK(sink.finishes == 1);
  CHECK(notified > 0);
  CHECK(port.drain(port.owner, &notified, notify) == 0);
  CHECK(port.drain(port.owner, &notified, notify) == 0);
  REQUIRE(transport.pump(core));
  CHECK(sink.finishes == 1);
  CHECK(port.drain(port.owner, nullptr, nullptr) == 0);
  REQUIRE(port.advance(port.owner, 2));
  CHECK(port.drain(port.owner, &notified, notify) == 5);
  sink.finish_ok = false;
  sink.message = "pause completion failed";
  REQUIRE(transport.pump(core)); // Presentation yields the main turn first.
  CHECK_FALSE(transport.pump(core));
  CHECK(port.drain(port.owner, &notified, notify) == 4);
  (void)port.drain(port.owner, nullptr, nullptr);
}

TEST_CASE("GS FINISH observation waits for real replies and cancellation") {
  for (unsigned outcome = 0; outcome < 3; ++outcome) {
    CAPTURE(outcome);
    gs::Transport transport;
    Sink sink;
    gs::Core core(sink);
    auto port = transport.port();
    std::vector<std::byte> packet;
    word(packet, 1ULL | (1ULL << 60), 14);
    word(packet, 0, 0x61);
    REQUIRE(port.write(port.owner, 0x12001000, 8, 2, 0) == 0);
    REQUIRE(port.gif(port.owner, packet));
    std::binary_semaphore entered{0}, returned{0};
    std::atomic<bool> done{};
    std::uint64_t csr = 0xabcdef0123456789;
    unsigned status{};
    std::thread producer([&] {
      entered.release();
      status = port.read(port.owner, 0x12001000, 8, csr);
      done.store(true, std::memory_order_release);
      returned.release();
    });
    entered.acquire();
    // Negative observation only: backend work has not been permitted to run.
    // This is not a completion-latency/performance threshold.
    CHECK_FALSE(returned.try_acquire_for(std::chrono::milliseconds(20)));
    sink.on_finish = [&] { CHECK_FALSE(done.load(std::memory_order_acquire)); };
    if (outcome == 1)
      transport.cancel();
    else {
      sink.finish_ok = outcome != 2;
      CHECK(bool(transport.pump(core)) == (outcome != 2));
    }
    producer.join();
    CHECK(done.load());
    CHECK(status == (outcome == 0 ? 0u : 4u));
    if (outcome == 0) {
      CHECK((csr & 2) == 2);
      CHECK(sink.finishes == 1);
    } else
      CHECK(csr == 0xabcdef0123456789); // No fabricated value on failure.
  }
}

TEST_CASE("GS FINISH observation preserves shadow reads and reset ordering") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  std::vector<std::byte> packet;
  word(packet, 1ULL | (1ULL << 60), 14);
  word(packet, 0, 0x61);
  REQUIRE(port.gif(port.owner, packet));
  std::uint64_t csr{};
  // Without an explicit FINISH clear this remains an ordinary async snapshot.
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 2) == 0);
  REQUIRE(transport.pump(core));
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 2) == 2);
  REQUIRE(port.write(port.owner, 0x12001000, 8, 2, 0) == 0);
  REQUIRE(port.gif(port.owner, packet));
  REQUIRE(port.read(port.owner, 0x12001004, 4, csr) == 0);
  CHECK(csr == 0); // Upper-half reads do not wait for the low FINISH event.
  REQUIRE(port.write(port.owner, 0x12001000, 8, 0x200, 0) == 0);
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 2) == 0); // Reset revokes the old FINISH observation fence.
  REQUIRE(transport.pump(core));
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 2) == 0); // A late pre-reset reply cannot resurrect it.

  REQUIRE(port.write(port.owner, 0x12001000, 8, 2, 0) == 0);
  packet.clear();
  word(packet, 1ULL | (1ULL << 60), 14);
  word(packet, 0, 0x00); // An ordinary PRIM write, no FINISH command.
  REQUIRE(port.gif(port.owner, packet));
  std::thread producer(
      [&] { CHECK(port.read(port.owner, 0x12001000, 8, csr) == 0); });
  REQUIRE(transport.pump(core));
  producer.join();
  CHECK((csr & 2) == 0); // Waiting for a batch never invents a FINISH.
}

TEST_CASE("GS quiescent proof requires acknowledged command sequences and no "
          "level interrupt or failure") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  REQUIRE(port.quiescent);
  REQUIRE(port.quiescent(port.owner));
  REQUIRE(port.write(port.owner, 0x12000000, 8, 0, 0) == 0);
  CHECK_FALSE(port.quiescent(port.owner)); // Zero-byte command is outstanding.
  REQUIRE(transport.pump(core));
  CHECK_FALSE(port.quiescent(port.owner)); // Reply has not reached EE yet.
  REQUIRE(port.advance(port.owner, 0));
  CHECK(port.quiescent(port.owner));
  SUBCASE("unmasked level IRQ cannot be cached away") {
    REQUIRE(port.write(port.owner, 0x12001010, 8, 0x7700, 0) == 0);
    REQUIRE(port.advance(port.owner, 1));
    REQUIRE(transport.pump(core));
    REQUIRE(port.advance(port.owner, 1));
    REQUIRE(port.interrupt(port.owner));
    CHECK_FALSE(port.quiescent(port.owner));
    REQUIRE(port.write(port.owner, 0x12001000, 8, 8, 0) == 0);
    REQUIRE(transport.pump(core));
    REQUIRE(port.advance(port.owner, 1));
    CHECK(port.quiescent(port.owner));
  }
  SUBCASE("backend failure is terminal") {
    sink.present_ok = false;
    REQUIRE(port.advance(port.owner, 1));
    CHECK_FALSE(transport.pump(core));
    CHECK_FALSE(port.advance(port.owner, 1));
    CHECK_FALSE(port.quiescent(port.owner));
  }
  transport.cancel();
  CHECK_FALSE(port.quiescent(port.owner));
}

TEST_CASE("GS SPSC owns uploads across payload wrap and queue backpressure") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  std::atomic<bool> done{};
  bool accepted = true;
  std::thread producer([&] {
    for (unsigned i = 1; i <= 1100 && accepted; ++i) {
      std::vector<std::byte> packet;
      word(packet, 4ULL | (1ULL << 60), 14); // PACKED A+D transfer registers
      word(packet, 2ULL << 48, 0x50);        // DBW=128, PSMCT32
      word(packet, 0, 0x51);
      word(packet, 128ULL | (64ULL << 32), 0x52);
      word(packet, 0, 0x53);
      word(packet, 2048ULL | (2ULL << 58), 0); // IMAGE, 32 KiB
      packet.resize(packet.size() + 32768, std::byte(i & 255));
      word(packet, 3ULL | (1ULL << 60), 14);
      word(packet, i, 0x1c);
      word(packet, (19ULL << 20) | (1ULL << 61), 6);
      word(packet, 0, 0x61);
      accepted = port.gif(port.owner, packet);
      // A borrowed input would observe this overwrite on the consumer.
      std::fill(packet.begin(), packet.end(), std::byte(0xee));
      accepted &= port.advance(port.owner, i);
    }
    std::uint64_t csr{};
    while (accepted && transport.presented() < 1100) {
      accepted = port.read(port.owner, 0x12001000, 8, csr) == 0;
      std::this_thread::yield();
    }
    done.store(true, std::memory_order_release);
  });
  bool pumped = true;
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (!done.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < end) {
    if (!transport.pump(core)) {
      pumped = false;
      transport.cancel();
      break;
    }
    std::this_thread::yield();
  }
  if (!done.load())
    transport.cancel();
  producer.join();
  // Drain only the commands already published; a zero-work visit is harmless.
  for (unsigned i = 0; i < 8; ++i)
    pumped &= bool(transport.pump(core));
  CHECK(accepted);
  CHECK(pumped);
  CHECK(sink.valid);
  CHECK(sink.uploads == 1100);
  CHECK(sink.cluts == 1100);
  CHECK(sink.finishes == 1100);
  CHECK(sink.frames == 1100);
}
TEST_CASE(
    "GS queued fields follow CSR parity across skipped fields and reset") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  REQUIRE(port.advance(port.owner, 1));
  REQUIRE(transport.pump(core));
  CHECK(sink.field == 1);
  REQUIRE(port.advance(port.owner, 4));
  REQUIRE(transport.pump(core));
  CHECK(sink.field == 0);
  REQUIRE(port.write(port.owner, 0x12001000, 8, 0x200, 0) == 0);
  REQUIRE(port.advance(port.owner, 6));
  REQUIRE(transport.pump(core));
  CHECK(sink.field == 0);
  REQUIRE(port.advance(port.owner, 7));
  REQUIRE(transport.pump(core));
  CHECK(sink.field == 1);
  CHECK(sink.frames == 4);
  std::uint64_t csr{};
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK(((csr >> 13) & 1) == sink.field);
}
TEST_CASE(
    "GS cancellation releases a producer blocked on the full command ring") {
  gs::Transport transport;
  auto port = transport.port();
  std::atomic<bool> entering{};
  bool cancelled = false;
  std::thread producer([&] {
    entering.store(true, std::memory_order_release);
    for (unsigned i = 0; i < 2000; ++i)
      if (port.write(port.owner, 0x12000000, 8, i, 0)) {
        cancelled = true;
        return;
      }
  });
  while (!entering.load(std::memory_order_acquire))
    std::this_thread::yield();
  transport.cancel();
  producer.join();
  CHECK(cancelled);
}
TEST_CASE("GS late completion cannot resurrect cleared CSR events") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  std::vector<std::byte> finish;
  word(finish, 1ULL | (1ULL << 60), 14);
  word(finish, 0, 0x61);
  REQUIRE(port.gif(port.owner, finish));
  REQUIRE(port.write(port.owner, 0x12001000, 8, 2, 0) == 0);
  REQUIRE(transport.pump(core));
  std::uint64_t csr{};
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 2) == 0);
  REQUIRE(port.gif(port.owner, finish));
  REQUIRE(transport.pump(core));
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 2) == 2);
  CHECK(sink.finishes == 2);
  REQUIRE(port.write(port.owner, 0x12001010, 8, 0x7d00, 0) == 0);
  CHECK(port.interrupt(port.owner));
  // Independent privileged registers must not alias the CSR's low index.
  REQUIRE(port.write(port.owner, 0x12000000, 8, 0x1234, 0) == 0);
  REQUIRE(port.write(port.owner, 0x12001004, 4, 0, 0) == 0);
  REQUIRE(port.read(port.owner, 0x12000000, 8, csr) == 0);
  CHECK(csr == 0x1234);
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 2) == 2); // Writing the upper half cannot acknowledge FINISH.
  CHECK(port.write(port.owner, 0x12001040, 8, 2, 0) == 3);
  CHECK(port.read(port.owner, 0x12001008, 8, csr) == 3);
  CHECK(port.write(port.owner, 0x12001008, 8, 2, 0) == 3);
}

TEST_CASE("GS feedback completion follows rendering and respects ack stop "
          "flush reset") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  REQUIRE(port.write(port.owner, 0x12001010, 8, 0x6f00, 0) == 0);
  REQUIRE(port.write(port.owner, 0x120000d0, 8, 1, 0) == 0);
  REQUIRE(port.advance(port.owner, 1));
  std::uint64_t csr{};
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 16) == 0); // Acceptance has not rendered the field.
  REQUIRE(transport.pump(core));
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 16) == 16);
  CHECK(port.interrupt(port.owner));
  CHECK(sink.feedbacks == 1);
  REQUIRE(port.advance(port.owner, 2));
  REQUIRE(port.write(port.owner, 0x12001000, 8, 16, 0) == 0);
  REQUIRE(transport.pump(core));
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 16) == 0); // Late completion cannot undo a newer W1C.
  REQUIRE(port.write(port.owner, 0x120000d0, 8, 0, 0) == 0);
  REQUIRE(port.advance(port.owner, 3));
  REQUIRE(transport.pump(core));
  CHECK(sink.feedbacks == 2);
  REQUIRE(port.write(port.owner, 0x120000d0, 8, 1, 0) == 0);
  REQUIRE(port.write(port.owner, 0x12001000, 8, 0x100, 0) == 0);
  REQUIRE(port.advance(port.owner, 4));
  REQUIRE(transport.pump(core));
  CHECK(sink.feedbacks == 2);
  CHECK(sink.finishes == 1);
  REQUIRE(port.write(port.owner, 0x120000d0, 8, 1, 0) == 0);
  REQUIRE(port.advance(port.owner, 5));
  REQUIRE(port.write(port.owner, 0x12001000, 8, 0x200, 0) == 0);
  REQUIRE(port.advance(port.owner, 6));
  REQUIRE(transport.pump(core));
  CHECK(sink.feedbacks == 3);
  REQUIRE(port.read(port.owner, 0x12001000, 8, csr) == 0);
  CHECK((csr & 16) == 0);
  CHECK_FALSE(port.interrupt(port.owner));
}
TEST_CASE(
    "GS reset clears private shadows before late replies and partial writes") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  for (unsigned slot : {0u, 1u, 2u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u})
    REQUIRE(port.write(port.owner, 0x12000000 + slot * 16, 8,
                       0x1234567800006000ULL + slot, 0) == 0);
  REQUIRE(port.write(port.owner, 0x10003000, 4, 9, 0) == 0);
  std::vector<std::byte> signal;
  word(signal, 2ULL | (1ULL << 60), 14);
  word(signal, 0xffffffff00000055ULL, 0x60);
  word(signal, 0xffffffff000000aaULL, 0x62);
  REQUIRE(port.gif(port.owner, signal));
  // Queue the reset before main-thread processing publishes the old SIGNAL.
  REQUIRE(port.write(port.owner, 0x12001000, 8, 0x200, 0) == 0);
  for (unsigned slot = 0; slot < 16; ++slot) {
    std::uint64_t value = ~0ULL;
    REQUIRE(port.read(port.owner, 0x12000000 + slot * 16, 8, value) == 0);
    CHECK(value == 0);
  }
  REQUIRE(port.write(port.owner, 0x12000014, 4, 0xaabbccdd, 0) == 0);
  REQUIRE(port.advance(port.owner, 1));
  REQUIRE(transport.pump(core));
  std::uint64_t value{};
  REQUIRE(port.read(port.owner, 0x12000010, 8, value) == 0);
  CHECK(value == 0xaabbccdd00000000ULL);
  CHECK(sink.last_scan.smode1 == value);
  CHECK(sink.last_scan.pmode == 0);
  CHECK(sink.last_scan.extwrite == 0);
  CHECK(sink.last_scan.bgcolor == 0);
  REQUIRE(port.read(port.owner, 0x12001080, 8, value) == 0);
  CHECK(value == 0);
  REQUIRE(port.read(port.owner, 0x12001000, 8, value) == 0);
  CHECK((value & 17) == 0);
  CHECK((value & 0x2000) == 0x2000);
  REQUIRE(port.read(port.owner, 0x10003000, 4, value) == 0);
  CHECK(value == 9); // CSR reset does not reset the independent GIF control.
  CHECK_FALSE(port.interrupt(port.owner));
}
TEST_CASE("GS reverse FIFO response publication survives ring reuse") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  std::atomic<bool> done{};
  bool correct = true;
  std::thread producer([&] {
    for (unsigned iteration = 0; iteration < 600 && correct; ++iteration) {
      std::vector<std::byte> p;
      word(p, 4ULL | (1ULL << 60), 14);
      word(p, 1ULL << 16, 0x50);
      word(p, 0, 0x51);
      word(p, 16 | (1ULL << 32), 0x52);
      word(p, 1, 0x53);
      correct &= port.gif(port.owner, p);
      correct &= port.write(port.owner, 0x12001040, 8, 1, 0) == 0;
      std::uint32_t available{};
      correct &=
          port.read_fifo(port.owner, {}, available) == 0 && available == 64;
      std::array<std::byte, 16> data{};
      for (unsigned chunk = 0; chunk < 4 && correct; ++chunk) {
        correct &= port.read_fifo(port.owner, data, available) == 0 &&
                   available == 48 - chunk * 16;
        for (unsigned i = 0; i < 16; ++i)
          correct &= data[i] == std::byte(chunk * 16 + i);
      }
      correct &= port.write(port.owner, 0x12001040, 8, 0, 0) == 0;
    }
    done.store(true, std::memory_order_release);
  });
  while (!done.load(std::memory_order_acquire)) {
    auto result = transport.pump(core);
    if (!result) {
      transport.cancel();
      break;
    }
    std::this_thread::yield();
  }
  producer.join();
  CHECK(correct);
  CHECK(core.error().empty());
}
TEST_CASE("GS cancellation releases a pending FIFO response") {
  gs::Transport transport;
  auto port = transport.port();
  std::atomic<bool> entered{};
  std::uint32_t status = 0;
  std::thread producer([&] {
    entered.store(true, std::memory_order_release);
    std::uint32_t available{};
    status = port.read_fifo(port.owner, {}, available);
  });
  while (!entered.load(std::memory_order_acquire))
    std::this_thread::yield();
  transport.cancel();
  producer.join();
  CHECK(status == 4);
}

TEST_CASE(
    "GS full replies preserve a completed command without blocking or replay") {
  for (bool failing : {false, true}) {
    CAPTURE(failing);
    gs::Transport transport;
    Sink sink;
    gs::Core core(sink);
    auto port = transport.port();
    unsigned wakes{};
    transport.bind_wakeup(&wakes,
                          [](void *p) { ++*static_cast<unsigned *>(p); });
    // During the first present there are not yet any replies. A producer can
    // admit one further command into the newly released command slot without
    // consuming replies. This deterministic interleaving fills all1024 replies
    // and leaves command1025 needing a retained reply.
    sink.on_present = [&] {
      if (sink.frames == 1)
        REQUIRE(port.advance(port.owner, 1025));
      if (sink.frames == 1025 && failing) {
        sink.present_ok = false;
        sink.message = "forced present failure";
      }
    };
    for (unsigned i = 1; i <= 1024; ++i)
      REQUIRE(port.advance(port.owner, i));
    for (unsigned visit = 0; visit < 1024; ++visit)
      REQUIRE(transport.pump(core));
    CHECK(sink.frames == 1024);
    auto last = transport.pump(core);
    CHECK(bool(last) == !failing);
    CHECK(sink.frames == 1025);
    if (!last)
      CHECK(last.error().message == "forced present failure");
    // No queue reader runs between visits. A blocked reply must return rather
    // than wait for this same thread, and must not call present a second time.
    auto retry = transport.pump(core);
    CHECK(bool(retry) == !failing);
    CHECK(sink.frames == 1025);
    const auto before = wakes;
    std::uint64_t csr{};
    CHECK(port.read(port.owner, 0x12001000, 8, csr) == (failing ? 4 : 0));
    CHECK(wakes == before + 1); // Returning reply space wakes the main owner.
    auto flushed = transport.pump(core);
    CHECK(bool(flushed) == !failing);
    CHECK(sink.frames == 1025);
    if (failing) {
      CHECK(flushed.error().message == "forced present failure");
      transport.cancel();
      CHECK_FALSE(transport.pump(core));
    } else {
      REQUIRE(port.advance(port.owner, 1026));
      REQUIRE(transport.pump(core));
      CHECK(sink.frames == 1026);
      CHECK(sink.field == 0);
    }
  }
}

TEST_CASE("GS coroutine yields to SDL after each queued presentation") {
  using namespace support::coroutine;
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  Scheduler scheduler;
  std::stop_source stop;
  std::optional<Error> error;
  const auto main = std::this_thread::get_id();
  sink.on_present = [&] { CHECK(std::this_thread::get_id() == main); };
  auto port = transport.port();
  for (unsigned i = 1; i <= 768; ++i)
    REQUIRE(port.advance(port.owner, i));
  REQUIRE(scheduler.post(
      host::detail::graphics_task(scheduler, transport, core, stop, error)));
  CHECK(sink.frames == 0);
  for (unsigned round = 1; round <= 768; ++round) {
    CHECK(scheduler.poll().value() == PollState::ready);
    CHECK(sink.frames == round);
    // Every queued field, including a backlog, returns control to SDL.
  }
  CHECK(scheduler.poll().value() == PollState::ready);
  CHECK(sink.frames == 768);
  CHECK_FALSE(error);
  stop.request_stop();
  transport.cancel();
  scheduler.stop();
  CHECK(scheduler.poll().value() == PollState::stopped);
  CHECK(sink.frames == 768);
}

TEST_CASE("GS bounded batches reschedule a coalesced main wake") {
  REQUIRE(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0);
  host::detail::EventWake wake;
  REQUIRE(wake.initialize());
  SDL_FlushEvents(SDL_USEREVENT, SDL_LASTEVENT);
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  transport.bind_wakeup(&wake, [](void *owner) {
    static_cast<host::detail::EventWake *>(owner)->notify();
  });
  const auto port = transport.port();
  for (unsigned i = 0; i < 768; ++i)
    REQUIRE(port.write(port.owner, 0x12000000, 8, i & 3, 0) == 0);
  REQUIRE(port.advance(port.owner, 1));
  REQUIRE(port.advance(port.owner, 2));
  // The producer submits nothing more. Host rounds must reach the final
  // presentation using notifications, without needing the idle timeout.
  for (unsigned round = 0; round < 8 && sink.frames != 2; ++round) {
    wake.begin_round();
    REQUIRE(transport.pump(core));
    if (sink.frames == 2)
      break;
    SDL_Event event{};
    CHECK(SDL_WaitEventTimeout(&event, 1000) == 1);
    SDL_FlushEvents(SDL_USEREVENT, SDL_LASTEVENT);
  }
  CHECK(sink.frames == 2);
  CHECK(sink.last_scan.pmode == 3);
  SDL_FlushEvents(SDL_USEREVENT, SDL_LASTEVENT);
  wake.begin_round();
  REQUIRE(transport.pump(core));
  SDL_Event event{};
  CHECK(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_USEREVENT,
                       SDL_LASTEVENT) == 0); // Empty visits do not busy-loop.
  SDL_QuitSubSystem(SDL_INIT_EVENTS);
}

TEST_CASE("GS coroutine reports backend failure through the application and "
          "stops work") {
  using namespace support::coroutine;
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  Scheduler scheduler;
  std::stop_source stop;
  const auto worker_stop = stop.get_token();
  std::optional<Error> error;
  sink.present_ok = false;
  sink.message = "forced coroutine failure";
  auto port = transport.port();
  REQUIRE(port.advance(port.owner, 1));
  REQUIRE(port.advance(port.owner, 2));
  REQUIRE(scheduler.post(
      host::detail::graphics_task(scheduler, transport, core, stop, error)));
  CHECK(scheduler.poll().value() == PollState::idle);
  REQUIRE(error);
  CHECK(error->message == "forced coroutine failure");
  CHECK(error->code == std::errc::io_error);
  CHECK(worker_stop.stop_requested());
  CHECK(sink.frames == 1);
  CHECK_FALSE(port.advance(port.owner, 3));
  scheduler.stop();
  CHECK(scheduler.poll().value() == PollState::stopped);
  CHECK(sink.frames == 1);
}

TEST_CASE("GS coroutine can be cancelled before its first host round") {
  using namespace support::coroutine;
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  Scheduler scheduler;
  std::stop_source stop;
  std::optional<Error> error;
  auto port = transport.port();
  REQUIRE(port.advance(port.owner, 1));
  REQUIRE(scheduler.post(
      host::detail::graphics_task(scheduler, transport, core, stop, error)));
  scheduler.stop();
  CHECK(scheduler.poll().value() == PollState::stopped);
  CHECK(sink.frames == 0);
  CHECK_FALSE(error);
}

TEST_CASE(
    "GS pause drain acknowledges accepted work independently of level IRQ") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  unsigned notifications{};
  const auto wake = [](void *p) { ++*static_cast<unsigned *>(p); };
  REQUIRE(port.write(port.owner, 0x12001010, 8, 0x6000, 0) == 0);
  std::vector<std::byte> packet;
  word(packet, 1ULL | (1ULL << 60), 14);
  word(packet, 0, 0x61); // FINISH level remains pending during pause.
  REQUIRE(port.gif(port.owner, packet));
  CHECK(port.drain(port.owner, &notifications, wake) == 5);
  CHECK(notifications == 0);
  REQUIRE(transport.pump(core));
  CHECK(notifications > 0);
  CHECK(port.drain(port.owner, &notifications, wake) == 0);
  CHECK(port.interrupt(port.owner));
  CHECK_FALSE(port.quiescent(port.owner));
  CHECK(sink.finishes == 2); // Guest FINISH followed by the pause GPU marker.
  CHECK(sink.recorded == 3); // Commands and marker recorded before replies.
  REQUIRE(port.drain(port.owner, nullptr, nullptr) == 0);
  const auto before = notifications;
  REQUIRE(port.advance(port.owner, 1));
  REQUIRE(transport.pump(core));
  CHECK(notifications == before);
  CHECK(port.drain(port.owner, nullptr, nullptr) == 0);
  transport.cancel();
  CHECK(port.drain(port.owner, nullptr, nullptr) == 4);
}

TEST_CASE(
    "GS recording failure cannot acknowledge a successful accepted prefix") {
  gs::Transport transport;
  Sink sink;
  gs::Core core(sink);
  auto port = transport.port();
  REQUIRE(port.write(port.owner, 0x12001010, 8, 0x6000, 0) == 0);
  sink.record_ok = false;
  sink.message = "Cannot record accepted geometry";
  CHECK_FALSE(transport.pump(core));
  CHECK(sink.recorded == 1);
  CHECK(sink.finishes == 0); // Recording adds no GPU submission or wait.
  CHECK(port.drain(port.owner, nullptr, nullptr) == 4);
}
