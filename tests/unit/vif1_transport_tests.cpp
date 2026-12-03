#include "reemotion/runtime/ee_devices.hpp"
#include "serial_devices.hpp"
#include "serial_state.hpp"
#include "vif1_transport_internal.hpp"
#include <atomic>
#include <chrono>
#include <doctest/doctest.h>
#include <thread>

namespace reemotion::runtime::detail {
struct Vif1TransportTestAccess {
  static std::uint64_t ticket(Vif1Transport &s) { return s.impl_->ticket(); }
  static pthread_t thread(Vif1Transport &s) { return s.impl_->thread; }
  static Vif1Observation frozen_state(Vif1Transport &s) {
    REQUIRE(s.paused());
    return s.impl_->snapshot();
  }
  static std::uint64_t
  request_reset_without_consuming_replies(Vif1Transport &t) {
    auto &s = *t.impl_;
    const auto serial = s.control_sent.load() + 1;
    s.control = {vif1_message::ControlKind::reset_vu, ++s.generation,
                 s.sequence};
    s.control_sent.store(serial, std::memory_order_release);
    s.signal();
    return serial;
  }
  static bool acknowledged(Vif1Transport &t, std::uint64_t serial) {
    return t.impl_->control_done.load(std::memory_order_acquire) == serial;
  }
};
} // namespace reemotion::runtime::detail
namespace {
using namespace reemotion;
using namespace reemotion::runtime;
using Transport = runtime::detail::Vif1Transport;
using Access = runtime::detail::Vif1TransportTestAccess;
template <class F> bool await(F predicate) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!predicate() && std::chrono::steady_clock::now() < end)
    std::this_thread::yield();
  return predicate();
}
auto session(std::uint64_t limit = 0) {
  auto value = Transport::create(limit);
  REQUIRE(value);
  return std::move(*value);
}
void word(std::vector<std::byte> &bytes, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    bytes.push_back(std::byte(value >> (i * 8)));
}
void pair(Vif1Port p, std::uint32_t at, std::uint32_t lower,
          std::uint32_t upper = 0x2ff) {
  REQUIRE(p.memory_write(p.owner, 0x11008000 + at, 8,
                         (std::uint64_t(upper) << 32) | lower, 0) == 0);
}
void infinite(Vif1Port p) {
  pair(p, 0, 0x400007ff); // B -1: branch to this pair.
  pair(p, 8, 0x8000033c);
  std::vector<std::byte> start;
  word(start, 0x14000000);
  std::uint64_t sequence{};
  REQUIRE(p.input(p.owner, start, false, 0, sequence) == 0);
  REQUIRE(await(
      [&] { return p.poll(p.owner, 0) == 0 && p.observation(p.owner).busy; }));
}
} // namespace

TEST_CASE(
    "VIF1 worker owns execution and permits EE progress until explicit reset") {
  auto s = session();
  auto p = s->port();
  REQUIRE(p.synchronize(p.owner) == 0);
  CHECK_FALSE(::pthread_equal(Access::thread(*s), ::pthread_self()));
  char name[16]{};
  REQUIRE(::pthread_getname_np(Access::thread(*s), name, sizeof name) == 0);
  CHECK(std::string(name) == "reemotion-vu1");
  infinite(p);
  // The invocation cannot finish. Returning from input and reaching here is
  // real producer/worker overlap, independent of host scheduling speed.
  unsigned ee_work{};
  for (unsigned i = 0; i < 1000; ++i)
    ee_work += i;
  CHECK(ee_work == 499500);
  CHECK(p.observation(p.owner).busy);
  REQUIRE(p.reset_vu(p.owner) == 0);
  CHECK_FALSE(p.observation(p.owner).busy);
  CHECK(p.observation(p.owner).starts == 0);
  CHECK(p.observation(p.owner).retired % 256 == 0);
  // Reset preserves the actual uploaded program, not a second EE backing.
  unsigned __int128 bits{};
  REQUIRE(p.memory_read(p.owner, 0x11008000, 8, bits) == 0);
  CHECK(std::uint64_t(bits) == UINT64_C(0x000002ff400007ff));
  const auto final = s->finish();
  CHECK_FALSE(final.busy);
}

TEST_CASE("VIF1 worker separates interface reset from active VU reset") {
  auto s = session();
  auto p = s->port();
  std::vector<std::byte> setup;
  word(setup, 0x0300002a); // BASE=42.
  word(setup, 0x01000203); // CYCLE=0x203.
  std::uint64_t id{};
  REQUIRE(p.input(p.owner, setup, false, 0, id) == 0);
  REQUIRE(p.synchronize(p.owner) == 0);
  REQUIRE(p.memory_write(p.owner, 0x1100c000, 16, 0x1234, 0x5678) == 0);
  infinite(p);
  REQUIRE(p.write(p.owner, 0x10, 1) == 0); // VIF reset must not stop VU1.
  CHECK(p.observation(p.owner).busy);
  CHECK(p.observation(p.owner).registers[4] == 0x203);
  CHECK(p.observation(p.owner).registers[10] == 42);
  REQUIRE(p.reset_vu(p.owner) == 0);
  unsigned __int128 bits{};
  REQUIRE(p.memory_read(p.owner, 0x1100c000, 16, bits) == 0);
  CHECK(bits == (static_cast<unsigned __int128>(0x5678) << 64 | 0x1234));
  REQUIRE(p.input(p.owner, setup, false, 0, id) == 0);
  REQUIRE(p.synchronize(p.owner) == 0);
  REQUIRE(p.reset_vu(p.owner) == 0);
  CHECK(p.observation(p.owner).registers[4] == 0x203);
  CHECK(p.observation(p.owner).registers[10] == 42);
}

TEST_CASE("VIF1 worker stop releases command and payload capacity waits") {
  for (bool payload_full : {false, true}) {
    CAPTURE(payload_full);
    auto s = session();
    auto p = s->port();
    infinite(p);
    std::atomic<unsigned> accepted{};
    std::atomic<bool> attempting{};
    bool cancelled{};
    const auto capacity = payload_full ? 512u : 1024u;
    // Transfer the producer endpoint to this thread; only stop is concurrent.
    std::thread producer([&] {
      std::vector<std::byte> bytes(payload_full ? 65536 : 4);
      for (unsigned i = 0; i <= capacity; ++i) {
        if (i == capacity)
          attempting.store(true, std::memory_order_release);
        std::uint64_t id{};
        const auto status = p.input(p.owner, bytes, false, 0, id);
        if (status) {
          cancelled = true;
          return;
        }
        accepted.fetch_add(1, std::memory_order_release);
      }
    });
    const bool full =
        await([&] { return attempting.load(std::memory_order_acquire); });
    CHECK(full);
    CHECK(accepted.load(std::memory_order_acquire) == capacity);
    s->stop();
    producer.join();
    CHECK(cancelled);
    CHECK_FALSE(s->finish().busy);
  }
}

TEST_CASE("VIF1 worker copies input survives full replies and does not replay "
          "starts") {
  auto s = session();
  auto p = s->port();
  pair(p, 0, 0x10010801); // IADDIU VI1,VI1,1.
  pair(p, 8, 0x0b010000); // ISW.x VI1,0(VI0).
  pair(p, 16, 0x8000033c, 0x400002ff);
  pair(p, 24, 0x8000033c);
  REQUIRE(p.synchronize(p.owner) == 0);
  const auto before = Access::ticket(*s);
  std::vector<std::byte> commands;
  for (unsigned i = 0; i < 1000; ++i)
    word(commands, 0x14000000);
  std::uint64_t id{};
  REQUIRE(p.input(p.owner, commands, false, 0, id) == 0);
  std::fill(commands.begin(), commands.end(), std::byte(0xff));
  // One publication + one command pop +1024 reply publications. No producer
  // reply consumption occurs here, so this proves the reply ring became full.
  REQUIRE(await([&] { return Access::ticket(*s) >= before + 1026; }));
  REQUIRE(p.synchronize(p.owner) == 0);
  unsigned __int128 bits{};
  REQUIRE(p.memory_read(p.owner, 0x1100c000, 4, bits) == 0);
  CHECK(bits == 1000);
  CHECK(p.observation(p.owner).starts == 1000);
  CHECK(p.observation(p.owner).retired == 4000);
  CHECK(p.observation(p.owner).native_blocks == 0);
}

TEST_CASE("VIF1 worker reset discards old queued writes and old replies") {
  auto s = session();
  auto p = s->port();
  infinite(p);
  std::vector<std::byte> old;
  word(old, 0x6c010000); // UNPACK V4-32 to qword0.
  for (unsigned i = 0; i < 4; ++i)
    word(old, 0xdeadbeef);
  std::uint64_t id{};
  REQUIRE(p.input(p.owner, old, false, 0, id) == 0);
  REQUIRE(p.reset_vu(p.owner) == 0);
  unsigned __int128 bits = ~static_cast<unsigned __int128>(0);
  REQUIRE(p.memory_read(p.owner, 0x1100c000, 16, bits) == 0);
  CHECK(bits == 0);
  CHECK_FALSE(p.observation(p.owner).busy);
  // New-generation writes and IRQ state must survive late old replies.
  old.clear();
  word(old, 0x6c010000);
  for (unsigned i = 0; i < 4; ++i)
    word(old, i + 1);
  REQUIRE(p.input(p.owner, old, false, 0, id) == 0);
  REQUIRE(p.synchronize(p.owner) == 0);
  REQUIRE(p.memory_read(p.owner, 0x1100c000, 16, bits) == 0);
  CHECK(bits == ((static_cast<unsigned __int128>(4) << 96) |
                 (static_cast<unsigned __int128>(3) << 64) |
                 (static_cast<unsigned __int128>(2) << 32) | 1));
}

TEST_CASE("VIF1 worker urgent reset bypasses full command payload and reply "
          "storage") {
  for (unsigned storage = 0; storage < 3; ++storage) {
    CAPTURE(storage);
    auto s = session();
    auto p = s->port();
    if (storage < 2) {
      infinite(p);
      std::vector<std::byte> bytes;
      word(bytes, 0x6c010000);
      for (unsigned i = 0; i < 4; ++i)
        word(bytes, 0xdeadbeef);
      bytes.resize(storage == 0 ? 32 : 65536);
      const auto count = storage == 0 ? 1024u : 512u;
      for (unsigned i = 0; i < count; ++i) {
        std::uint64_t id{};
        REQUIRE(p.input(p.owner, bytes, false, 0, id) == 0);
      }
    } else {
      pair(p, 0, 0x8000033c, 0x400002ff);
      pair(p, 8, 0x8000033c);
      REQUIRE(p.synchronize(p.owner) == 0);
      const auto before = Access::ticket(*s);
      std::vector<std::byte> bytes;
      for (unsigned i = 0; i < 1000; ++i)
        word(bytes, 0x14000000);
      std::uint64_t id{};
      REQUIRE(p.input(p.owner, bytes, false, 0, id) == 0);
      REQUIRE(await([&] { return Access::ticket(*s) >= before + 1026; }));
    }
    // Exercise the real control mailbox without first returning reply space.
    const auto serial = Access::request_reset_without_consuming_replies(*s);
    REQUIRE(await([&] { return Access::acknowledged(*s, serial); }));
    unsigned __int128 value = 55;
    REQUIRE(p.memory_read(p.owner, 0x1100c000, 4, value) == 0);
    CHECK(value == 0);
    CHECK_FALSE(p.observation(p.owner).busy);
  }
}

TEST_CASE("VIF1 worker cancellation wakes a synchronous read and leaves its "
          "output unchanged") {
  auto s = session();
  auto p = s->port();
  infinite(p);
  const auto before = Access::ticket(*s);
  unsigned __int128 value = 123;
  std::uint32_t status{};
  std::thread reader(
      [&] { status = p.memory_read(p.owner, 0x1100c000, 4, value); });
  const bool queued = await([&] { return Access::ticket(*s) > before; });
  CHECK(queued);
  s->stop();
  reader.join();
  CHECK(status == 4);
  CHECK(value == 123);
  CHECK_FALSE(s->finish().busy);
}

TEST_CASE(
    "VIF1 worker bounds errors and diagnostic limits do not replay prefixes") {
  for (auto limit : {0u, 1u}) {
    auto s = session(limit);
    auto p = s->port();
    unsigned __int128 output = 77;
    CHECK(p.memory_read(p.owner, 0x1100bfff, 2, output) == 3);
    CHECK(output == 77);
    CHECK(p.write(p.owner, 0x10, 2) == 3);
    pair(p, 0, 0x03e00000); // SQ VF00 before unsupported/limit failure.
    pair(p, 8, 0xffffffff);
    std::vector<std::byte> commands;
    word(commands, 0x14000000);
    std::uint64_t id{};
    REQUIRE(p.input(p.owner, commands, false, 0, id) == 0);
    CHECK(p.synchronize(p.owner) == 4);
    const auto final = s->finish();
    CHECK(final.retired == 1);
    CHECK(final.starts == 0);
    CHECK_FALSE(s->error().empty());
  }
}

TEST_CASE("VIF1 worker DMA acknowledges actual prefixes and resumes STC") {
  auto s = session();
  std::vector<std::uint8_t> ram(65536);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  REQUIRE(devices.bind_vif1(s->port()));
  REQUIRE(s->port().synchronize(s->port().owner) == 0);
  CHECK(devices.vif1_quiescent());
  std::vector<std::byte> bytes;
  word(bytes, 0x80000000); // NOP with IRQ: consumes one word and stalls.
  word(bytes, 0x07001234); // MARK must still pass the stall.
  word(bytes, 0x6c010000);
  for (unsigned i = 0; i < 4; ++i)
    word(bytes, 0x100 + i);
  bytes.resize(32);
  std::memcpy(ram.data() + 0x1000, bytes.data(), bytes.size());
  REQUIRE(devices.write(0x10009010, 4, 0x1000) == 0);
  REQUIRE(devices.write(0x10009020, 4, 2) == 0);
  REQUIRE(devices.write(0x10009000, 4, 0x101) == 0);
  CHECK_FALSE(devices.vif1_quiescent());
  std::fill(ram.begin() + 0x1000, ram.begin() + 0x1020, 0xff);
  REQUIRE(await([&] {
    if (!devices.advance_vif1())
      return false;
    unsigned __int128 status{};
    return devices.read(0x10003c00, 4, status) == 0 && (status & 0x400);
  }));
  unsigned __int128 value{};
  REQUIRE(devices.read(0x10009000, 4, value) == 0);
  CHECK((value & 0x100) != 0);
  REQUIRE(devices.read(0x10009020, 4, value) == 0);
  CHECK(value == 2); // A partial quadword is not a complete DMA prefix.
  // IRQ stall holds the suffix deterministically. A short successful DMA may
  // already finish inside write(), so it cannot establish this waiting state.
  REQUIRE(devices.write(0x1000e010, 4, 1u << 17) == 0);
  CHECK(devices.vif1_dma_wake());
  CHECK(devices.next_vif1_event() > 0);
  CHECK_FALSE(devices.vif1_quiescent()); // IRQ stall and retained DMA suffix.
  REQUIRE(devices.read(0x1000e010, 4, value) == 0);
  CHECK((value & 2) == 0);
  REQUIRE(await([&] {
    if (!devices.advance_vif1())
      return false;
    return devices.read(0x10003c30, 4, value) == 0 && value == 0x1234;
  }));
  REQUIRE(devices.write(0x10003c10, 4, 8) == 0);
  REQUIRE(await([&] {
    if (!devices.advance_vif1())
      return false;
    return devices.read(0x10009000, 4, value) == 0 && !(value & 0x100);
  }));
  REQUIRE(devices.vu1_read(0x1100c000, 4, value) == 0);
  CHECK(value == 0x100);
  REQUIRE(devices.read(0x1000e010, 4, value) == 0);
  CHECK((value & 2) == 2);
}

TEST_CASE("VIF1 worker publishes accepted DMA prefixes while the controller is "
          "paused") {
  for (unsigned control = 0; control < 3; ++control) {
    CAPTURE(control);
    const auto address = control == 0   ? 0x1000e000u
                         : control == 1 ? 0x1000e020u
                                        : 0x1000f590u;
    auto s = session();
    std::vector<std::uint8_t> ram(65536);
    ReEmotionMemoryViewV1 view{};
    view.ram = ram.data();
    EeDevices devices(view);
    REQUIRE(devices.bind_vif1(s->port()));
    std::vector<std::byte> bytes;
    word(bytes, 0x80000000);
    bytes.resize(8192);
    std::memcpy(ram.data() + 0x1000, bytes.data(), bytes.size());
    REQUIRE(devices.write(0x10009010, 4, 0x1000) == 0);
    REQUIRE(devices.write(0x10009020, 4, 512) == 0);
    REQUIRE(devices.write(0x10009000, 4, 0x101) == 0);
    REQUIRE(await([&] {
      if (!devices.advance_vif1())
        return false;
      unsigned __int128 stat{};
      return devices.read(0x10003c00, 4, stat) == 0 && (stat & 0x400);
    }));
    REQUIRE(devices.write(address, 4,
                          control == 0   ? 0u
                          : control == 1 ? 0x80000000u
                                         : 0x10000u) == 0);
    REQUIRE(devices.write(0x10003c10, 4, 8) == 0);
    unsigned __int128 value{};
    REQUIRE(await([&] {
      if (!devices.advance_vif1())
        return false;
      return devices.read(0x10009010, 4, value) == 0 && value == 0x2000;
    }));
    REQUIRE(devices.read(0x10009020, 4, value) == 0);
    CHECK(value == 256);
    REQUIRE(devices.read(0x1000e010, 4, value) == 0);
    CHECK((value & 2) == 0);
    REQUIRE(devices.write(address, 4, control == 0 ? 1u : 0u) == 0);
    REQUIRE(await([&] {
      if (!devices.advance_vif1())
        return false;
      return devices.read(0x10009000, 4, value) == 0 && !(value & 0x100);
    }));
    REQUIRE(devices.read(0x10009020, 4, value) == 0);
    CHECK(value == 0);
  }
}

TEST_CASE(
    "VIF1 worker CTC2 RS1 and combined reset preserve separate VU ownership") {
  auto s = session();
  auto p = s->port();
  runtime::detail::SerialMemory memory;
  REQUIRE(memory.devices.bind_vif1(p));
  memory.vu_state.mac = 0xffff;
  memory.vu_state.vi[1] = 99;
  infinite(p);
  std::uint32_t status{};
  REQUIRE(runtime::detail::vu0_control_read(&memory.view, 29, 0, &status) == 0);
  CHECK((status & 0x100) != 0);
  REQUIRE(runtime::detail::vu0_control_write(&memory.view, 28, 0, 0x200) == 0);
  CHECK(memory.vu_state.mac == 0xffff);
  REQUIRE(runtime::detail::vu0_control_read(&memory.view, 29, 0, &status) == 0);
  CHECK((status & 0x100) == 0);
  REQUIRE(runtime::detail::vu0_control_write(&memory.view, 28, 0, 0x202) == 0);
  CHECK(memory.vu_state.mac == 0);
  CHECK(memory.vu_state.vi[1] == 99);
  CHECK(runtime::detail::vu0_control_write(&memory.view, 28, 0, 0x400) == 3);
}

TEST_CASE("VIF1 worker preserves partial UNPACK across the payload ring wrap") {
  auto s = session();
  auto p = s->port();
  std::vector<std::byte> prefix((32U << 20) - 8);
  std::uint64_t id{};
  REQUIRE(p.input(p.owner, prefix, false, 0, id) == 0);
  std::fill(prefix.begin(), prefix.end(), std::byte(0xff));
  REQUIRE(p.synchronize(p.owner) == 0);
  std::vector<std::byte> packet;
  word(packet, 0x6c010000);
  for (auto value : {0x11223344u, 0x55667788u, 0x99aabbccu, 0xddeeff00u})
    word(packet, value);
  REQUIRE(p.input(p.owner, packet, false, 0, id) == 0);
  std::fill(packet.begin(), packet.end(), std::byte(0xff));
  REQUIRE(p.synchronize(p.owner) == 0);
  unsigned __int128 value{};
  REQUIRE(p.memory_read(p.owner, 0x1100c000, 16, value) == 0);
  CHECK(value ==
        ((static_cast<unsigned __int128>(0xddeeff0099aabbccULL) << 64) |
         UINT64_C(0x5566778811223344)));
}

TEST_CASE("VIF1 worker DMA chain captures TTE before source reuse and "
          "publishes DMAC IRQ") {
  auto s = session();
  std::vector<std::uint8_t> ram(65536);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  REQUIRE(devices.bind_vif1(s->port()));
  std::vector<std::byte> bytes;
  word(bytes, 0x70000001); // END with one inline data quadword.
  word(bytes, 0);
  word(bytes, 0x60010020); // TTE: UNPACK S32, one vector at qword0x20.
  word(bytes, 0x12345678);
  bytes.resize(32);
  std::memcpy(ram.data() + 0x1000, bytes.data(), bytes.size());
  REQUIRE(devices.write(0x1000e010, 4, 1u << 17) == 0);
  REQUIRE(devices.write(0x10009030, 4, 0x1000) == 0);
  REQUIRE(devices.write(0x10009000, 4, 0x145) == 0);
  std::fill(ram.begin() + 0x1000, ram.begin() + 0x1020, 0xff);
  unsigned __int128 value{};
  REQUIRE(await([&] {
    if (!devices.advance_vif1())
      return false;
    return devices.read(0x10009000, 4, value) == 0 && !(value & 0x100);
  }));
  REQUIRE(devices.vu1_read(0x1100c200, 16, value) == 0);
  CHECK(value ==
        ((static_cast<unsigned __int128>(0x1234567812345678ULL) << 64) |
         UINT64_C(0x1234567812345678)));
  REQUIRE(devices.read(0x10009010, 4, value) == 0);
  CHECK(value == 0x1020);
  REQUIRE(devices.read(0x10009030, 4, value) == 0);
  CHECK(value == 0x1000);
  CHECK((devices.interrupt_lines() & 0x800) != 0);
}

TEST_CASE("VIF1 worker DMA stop retains its final consumed prefix without "
          "completion") {
  auto s = session();
  auto p = s->port();
  std::vector<std::uint8_t> ram(65536);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  REQUIRE(devices.bind_vif1(p));
  std::vector<std::byte> bytes;
  word(bytes, 0x60010000);
  word(bytes, 0x12345678);
  word(bytes, 0);
  word(bytes, 0);
  word(bytes, 0x80000000); // Commit20 bytes, then stall before a second UNPACK.
  word(bytes, 0x60010001);
  word(bytes, 0xdeadbeef);
  bytes.resize(48);
  std::memcpy(ram.data() + 0x1000, bytes.data(), bytes.size());
  REQUIRE(devices.write(0x10009010, 4, 0x1000) == 0);
  REQUIRE(devices.write(0x10009020, 4, 3) == 0);
  REQUIRE(devices.write(0x10009000, 4, 0x101) == 0);
  // Observe the worker, without publishing its cursor into EeDevices first.
  REQUIRE(await([&] {
    std::uint32_t status{};
    return p.read(p.owner, 0, status) == 0 && (status & 0x400);
  }));
  REQUIRE(devices.write(0x10009000, 4, 0) == 0);
  unsigned __int128 value{};
  REQUIRE(devices.read(0x10009010, 4, value) == 0);
  CHECK(value == 0x1010);
  REQUIRE(devices.read(0x10009020, 4, value) == 0);
  CHECK(value == 2);
  REQUIRE(devices.read(0x1000e010, 4, value) == 0);
  CHECK((value & 2) == 0);
  REQUIRE(devices.vu1_read(0x1100c000, 4, value) == 0);
  CHECK(value == 0x12345678);
  REQUIRE(devices.vu1_read(0x1100c010, 4, value) == 0);
  CHECK(value == 0);
}

TEST_CASE(
    "VIF1 worker mask controls retain copied DMA2 until real GIF consumption") {
  auto s = session();
  struct Sink {
    std::vector<std::byte> bytes;
  } sink;
  std::vector<std::uint8_t> ram(65536);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(
      view, {&sink, [](void *p, std::span<const std::byte> bytes) {
               auto &sink = *static_cast<Sink *>(p);
               sink.bytes.insert(sink.bytes.end(), bytes.begin(), bytes.end());
               return true;
             }});
  REQUIRE(devices.bind_vif1(s->port()));
  s->bind_gif(devices.gif_input());
  auto p = s->port();
  std::vector<std::byte> mask;
  word(mask, 0x06008000);
  std::uint64_t id{};
  REQUIRE(p.input(p.owner, mask, false, 0, id) == 0);
  REQUIRE(p.synchronize(p.owner) == 0);
  unsigned __int128 value{};
  REQUIRE(devices.read(0x10003020, 4, value) == 0);
  CHECK((value & 2) != 0);
  REQUIRE(devices.read(0x10003020, 8, value) == 0);
  CHECK(value == 2);
  REQUIRE(devices.read(0x10003024, 4, value) == 0);
  CHECK(value == 0);
  ram[0x1001] = 0x80;
  ram[0x1011] = 0x80; // Two zero-loop EOP packets.
  REQUIRE(devices.write(0x1000a010, 4, 0x1000) == 0);
  REQUIRE(devices.write(0x1000a020, 4, 2) == 0);
  REQUIRE(devices.write(0x1000a000, 4, 0x101) == 0);
  std::fill(ram.begin() + 0x1000, ram.begin() + 0x1020, 0xff);
  CHECK(sink.bytes.empty());
  REQUIRE(devices.read(0x1000a000, 4, value) == 0);
  CHECK((value & 0x100) != 0);
  REQUIRE(devices.read(0x1000e010, 4, value) == 0);
  CHECK((value & 4) == 0);
  mask.clear();
  word(mask, 0x06000000);
  word(mask, 0x13000000); // FLUSHA must drive DMA2 while the EE waits.
  REQUIRE(p.input(p.owner, mask, false, 0, id) == 0);
  REQUIRE(p.synchronize(p.owner) == 0);
  REQUIRE(devices.read(0x1000a020, 4, value) == 0);
  CHECK(value == 0);
  REQUIRE(devices.read(0x1000a000, 4, value) == 0);
  CHECK((value & 0x100) == 0);
  REQUIRE(devices.read(0x1000e010, 4, value) == 0);
  CHECK((value & 4) != 0);
  REQUIRE(sink.bytes.size() == 32);
  for (unsigned i = 0; i < 32; ++i)
    CHECK(sink.bytes[i] == std::byte(i % 16 == 1 ? 0x80 : 0));
}
TEST_CASE("VIF1 worker XGKICK copies wrapped packets before later VU stores") {
  auto s = session();
  auto p = s->port();
  struct Sink {
    std::vector<std::byte> bytes;
    bool ready{}, waiting{};
    std::thread::id owner = std::this_thread::get_id();
  } sink;
  s->bind_gif({&sink, [](void *p, GifOperation op, std::uint32_t,
                         std::span<const std::byte> bytes) {
                 auto &s = *static_cast<Sink *>(p);
                 CHECK(std::this_thread::get_id() == s.owner);
                 CHECK(op == GifOperation::path1);
                 s.waiting = true;
                 if (!s.ready)
                   return GifProgress{};
                 s.bytes.assign(bytes.begin(), bytes.end());
                 return GifProgress{0, static_cast<std::uint32_t>(bytes.size()),
                                    true};
               }});
  pair(p, 0, 0x100103ff);
  pair(p, 8, 0x80000efc);
  pair(p, 16, 0x03e00000);
  pair(p, 24, 0x8000033c, 0x400002ff);
  pair(p, 32, 0x8000033c);
  REQUIRE(p.memory_write(p.owner, 0x1100fff0, 16, (1ULL << 60) | 0x8001, 14) ==
          0);
  REQUIRE(p.memory_write(p.owner, 0x1100c000, 16, 0x12345678, 0x62) == 0);
  std::vector<std::byte> start;
  word(start, 0x14000000);
  std::uint64_t id{};
  REQUIRE(p.input(p.owner, start, false, 0, id) == 0);
  REQUIRE(await([&] { return p.poll(p.owner, 0) == 0 && sink.waiting; }));
  CHECK(p.observation(p.owner).busy);
  CHECK(sink.bytes.empty());
  sink.ready = true;
  REQUIRE(p.synchronize(p.owner) == 0);
  CHECK(sink.bytes.size() == 32);
  CHECK(sink.bytes[16] == std::byte(0x78));
  CHECK(sink.bytes[24] == std::byte(0x62));
  unsigned __int128 after{};
  REQUIRE(p.memory_read(p.owner, 0x1100c000, 16, after) == 0);
  CHECK(std::uint64_t(after) == 0);
  CHECK(std::uint64_t(after >> 64) == 0x3f80000000000000ULL);
  CHECK(p.observation(p.owner).starts == 1);
  CHECK(p.observation(p.owner).retired == 5);
}
TEST_CASE("VIF1 worker resets and stops pending GIF output without stale "
          "publication") {
  for (bool reset : {false, true}) {
    auto s = session();
    auto p = s->port();
    bool waiting{};
    s->bind_gif({&waiting, [](void *p, GifOperation, std::uint32_t,
                              std::span<const std::byte>) {
                   *static_cast<bool *>(p) = true;
                   return GifProgress{};
                 }});
    pair(p, 0, 0x800006fc);
    pair(p, 8, 0x8000033c, 0x400002ff);
    pair(p, 16, 0x8000033c);
    REQUIRE(p.memory_write(p.owner, 0x1100c000, 16, 0x8000, 0) == 0);
    std::vector<std::byte> start;
    word(start, 0x14000000);
    std::uint64_t id{};
    REQUIRE(p.input(p.owner, start, false, 0, id) == 0);
    REQUIRE(await([&] { return p.poll(p.owner, 0) == 0 && waiting; }));
    if (reset) {
      REQUIRE(p.reset_vu(p.owner) == 0);
      CHECK_FALSE(p.observation(p.owner).busy);
      CHECK(p.observation(p.owner).retired == 0);
      s->bind_gif({nullptr, [](void *, GifOperation, std::uint32_t,
                               std::span<const std::byte> bytes) {
                     return GifProgress{
                         0, static_cast<std::uint32_t>(bytes.size()), true};
                   }});
      REQUIRE(p.input(p.owner, start, false, 0, id) == 0);
      REQUIRE(p.synchronize(p.owner) == 0);
      CHECK(p.observation(p.owner).starts == 1);
      CHECK(p.observation(p.owner).retired == 3);
    } else {
      s->stop();
      CHECK(p.synchronize(p.owner) == 4);
      CHECK(s->finish().retired == 0);
    }
  }
}

TEST_CASE("GIF mask command applies before resuming a queued PATH3 packet") {
  struct Sink {
    std::vector<std::byte> bytes;
  } sink;
  std::vector<std::uint8_t> ram(65536);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(
      view, {&sink, [](void *p, std::span<const std::byte> bytes) {
               auto &s = *static_cast<Sink *>(p);
               s.bytes.insert(s.bytes.end(), bytes.begin(), bytes.end());
               return true;
             }});
  auto gif = devices.gif_input();
  std::vector<std::byte> header;
  word(header, 0x8001);
  word(header, 0x10000000);
  word(header, 14);
  word(header, 0);
  REQUIRE(gif.transfer(gif.owner, GifOperation::path1, 0, header).complete);
  ram[0x1001] = 0x80;
  REQUIRE(devices.write(0x1000a010, 4, 0x1000) == 0);
  REQUIRE(devices.write(0x1000a020, 4, 1) == 0);
  REQUIRE(devices.write(0x1000a000, 4, 0x101) == 0);
  std::vector<std::byte> payload(16);
  payload[8] = std::byte(0x62);
  REQUIRE(gif.transfer(gif.owner, GifOperation::path1, 0, payload).complete);
  REQUIRE(sink.bytes.size() == 32);
  REQUIRE(gif.transfer(gif.owner, GifOperation::mask3, 1, {}).complete);
  CHECK(sink.bytes.size() == 32);
  unsigned __int128 value{};
  REQUIRE(devices.read(0x1000a000, 4, value) == 0);
  CHECK((value & 0x100) != 0);
  REQUIRE(gif.transfer(gif.owner, GifOperation::mask3, 0, {}).complete);
  CHECK(sink.bytes.size() == 48);
  REQUIRE(devices.read(0x1000a000, 4, value) == 0);
  CHECK((value & 0x100) == 0);
}

TEST_CASE(
    "VIF1 pause preserves an infinite VU program and resumes without reset") {
  support::coroutine::Notification notice;
  auto created = Transport::create(0, {}, &notice);
  REQUIRE(created);
  auto s = std::move(*created);
  auto p = s->port();
  infinite(p);
  s->set_paused(true);
  REQUIRE(await([&] { return s->paused(); }));
  const auto before = Access::frozen_state(*s);
  CHECK(before.busy);
  CHECK(before.retired % 256 == 0);
  CHECK(before.starts == 0);
  // Owner visits and notifications must not execute a parked slice.
  for (unsigned i = 0; i < 32; ++i) {
    s->set_paused(true);
    CHECK(Access::frozen_state(*s).retired == before.retired);
  }
  const auto signal = notice.sequence();
  s->set_paused(false);
  REQUIRE(await([&] { return !s->paused(); }));
  REQUIRE(await([&] { return notice.sequence() != signal; }));
  s->set_paused(true);
  REQUIRE(await([&] { return s->paused(); }));
  CHECK(Access::frozen_state(*s).retired >= before.retired);
  CHECK(Access::frozen_state(*s).starts == 0);
  s->stop();
  CHECK_FALSE(s->finish().busy);
}

TEST_CASE("VIF1 stop overrides a parked worker and a full command queue") {
  auto s = session();
  auto p = s->port();
  infinite(p);
  s->set_paused(true);
  REQUIRE(await([&] { return s->paused(); }));
  const std::array<std::byte, 4> nop{};
  for (unsigned i = 0; i < 1024; ++i) {
    std::uint64_t id{};
    REQUIRE(p.input(p.owner, nop, false, 0, id) == 0);
  }
  std::atomic<bool> attempting{}, returned{};
  unsigned status{};
  std::thread producer([&] {
    std::uint64_t id{};
    attempting.store(true, std::memory_order_release);
    status = p.input(p.owner, nop, false, 0, id);
    returned.store(true, std::memory_order_release);
  });
  CHECK(await([&] { return attempting.load(std::memory_order_acquire); }));
  CHECK_FALSE(returned.load(std::memory_order_acquire));
  s->stop();
  producer.join();
  CHECK(status != 0);
  CHECK_FALSE(s->finish().busy);
}
