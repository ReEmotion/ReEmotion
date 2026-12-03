#include "iop_sif_state.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/aot/ps2_elf.hpp"
#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/file_io.hpp"
#include "serial_state.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>

using ClockWait = reemotion::runtime::EeClockWaitResult;
namespace {
using namespace reemotion;
using namespace reemotion::runtime;
std::filesystem::path path_from(const char *name) {
  const auto *path = std::getenv(name);
  REQUIRE_MESSAGE(path, name);
  return path;
}
std::vector<std::byte> read(const std::filesystem::path &path) {
  auto result = support::file_io::read(path);
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  return std::move(*result);
}
std::uint32_t word(std::span<const std::byte> bytes, unsigned at) {
  std::uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i)
    value |= std::uint32_t(std::to_integer<unsigned char>(bytes[at + i]))
             << (i * 8);
  return value;
}
void put(std::vector<std::byte> &bytes, unsigned at, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    bytes[at + i] = std::byte(value >> (8 * i));
}
// A deliberately fixed test server, not a Runtime implementation of IOP.
// Requests/replies are checked against independently written wire offsets.
struct RpcPeer {
  bool connected{}, accepting{}, failed{};
  unsigned connects{}, disconnects{}, polls{}, init_cmd{}, init_rpc{}, binds{},
      calls{}, received{}, defer_input{};
  std::uint32_t ee_buffer{};
  std::deque<std::vector<std::byte>> pending;
  std::string error;
  std::uint32_t reject(const char *message) {
    failed = true;
    error = message;
    return 4;
  }
  static std::uint32_t connect(void *owner, SifPeerPort &port) {
    auto &p = *static_cast<RpcPeer *>(owner);
    if (p.connected)
      return p.reject("Duplicate connection");
    ++p.connects;
    p.connected = true;
    // Only this explicit test peer publishes its own receive address/readiness.
    if (port.write_register(2, 0x1000) || port.write_register(4, 0x20000))
      return p.reject("Cannot publish peer CMD readiness");
    return 0;
  }
  static std::uint32_t poll(void *owner, SifPeerPort &port) {
    auto &p = *static_cast<RpcPeer *>(owner);
    ++p.polls;
    if (!p.connected || p.accepting || p.failed)
      return p.reject("Peer polling reentered or followed failure");
    if (p.pending.empty())
      return 0;
    if (p.defer_input) {
      --p.defer_input;
      return 0;
    }
    const auto status = port.receive(p.pending.front());
    if (status)
      return p.reject("Checked SIF0 receive rejected the queued reply");
    p.pending.pop_front();
    ++p.received;
    return 0;
  }
  static void disconnect(void *owner) {
    auto &p = *static_cast<RpcPeer *>(owner);
    ++p.disconnects;
    p.connected = false;
  }
  // Restrict the test's packet destinations to ordinary RAM and its uncached
  // alias. The product receive path independently enforces DMA
  // bounds/protection.
  static std::uint32_t ram_address(std::uint32_t address) {
    if (address >= 0x20000000 && address < 0x22000000)
      address -= 0x20000000;
    return address < 0x02000000 && !(address & 15) ? address : 0;
  }
  static void append(std::vector<std::byte> &chain, std::uint32_t destination,
                     std::span<const std::byte> bytes, bool end) {
    const auto at = chain.size();
    chain.resize(at + 16 + bytes.size());
    put(chain, at, (end ? 7u << 28 : 1u << 28) | (bytes.size() / 16));
    put(chain, at + 4, destination);
    std::copy(bytes.begin(), bytes.end(), chain.begin() + at + 16);
  }
  std::uint32_t accept(std::span<const SifTransfer> batch) {
    if (!connected || !pending.empty() || batch.empty())
      return reject("Invalid outgoing request lifecycle");
    const auto &packet = batch.back();
    if (packet.destination != 0x1000 || packet.attributes != 0x44 ||
        packet.size < 16 || packet.bytes.size() < packet.size ||
        (word(packet.bytes, 0) & 255) != packet.size)
      return reject("Malformed SDK command envelope");
    const auto bytes = packet.bytes;
    const auto cid = word(bytes, 8);
    std::vector<std::byte> reply, chain;
    if (cid == 0x80000002) {
      if (batch.size() != 1)
        return reject("Unexpected initialization payload");
      if (word(bytes, 12) == 0) {
        if (packet.size != 20 || init_cmd || !ram_address(word(bytes, 16)))
          return reject("Malformed CMD initialization");
        ee_buffer = ram_address(word(bytes, 16));
        ++init_cmd;
      } else {
        if (packet.size != 16 || word(bytes, 12) != 1 || !init_cmd || init_rpc)
          return reject("Malformed RPC initialization");
        reply.resize(32);
        put(reply, 0, 24);
        put(reply, 8, 0x80000001); // SET_SREG, index0 = RPCINIT.
        put(reply, 20, 1);
        append(chain, ee_buffer, reply, true);
        ++init_rpc;
      }
    } else if (cid == 0x80000009 || cid == 0x8000000a) {
      if (!init_rpc || packet.size != 64 || !word(bytes, 20) ||
          !word(bytes, 24) || !word(bytes, 28))
        return reject("Malformed RPC packet identity");
      reply.resize(64);
      put(reply, 0, 64);
      put(reply, 8, 0x80000008); // RPC_END, with original command in body.
      for (unsigned at : {16, 20, 24, 28})
        put(reply, at, word(bytes, at));
      put(reply, 32, cid);
      if (cid == 0x80000009) {
        if (batch.size() != 1 || word(bytes, 32) != 0x52454d4f || binds)
          return reject("Unexpected RPC binding");
        put(reply, 36, 0x2000);
        put(reply, 40, 0x3000);
        put(reply, 44, 0x4000);
        ++binds;
      } else {
        if (!binds || calls >= 2 || batch.size() != 2 ||
            batch[0].destination != 0x3000 || batch[0].size != 16 ||
            batch[0].attributes || batch[0].bytes.size() != 16 ||
            word(bytes, 32) != 7 + calls || word(bytes, 36) != 16 ||
            word(bytes, 44) != 16 || word(bytes, 48) != 1 ||
            word(bytes, 52) != 0x2000 || !ram_address(word(bytes, 40)) ||
            (word(bytes, 0) >> 8) != 16 || word(bytes, 4) != 0x3000)
          return reject("Unexpected RPC call arguments");
        const std::array<std::uint32_t, 4> expected{0x12345678, 0x89abcdef,
                                                    0x10203040, 0xfedcba98};
        for (unsigned i = 0; i < 4; ++i)
          if (word(batch[0].bytes, i * 4) != expected[i])
            return reject("Wrong outgoing RPC payload");
        std::vector<std::byte> data(16);
        put(data, 0, 0x76543210 + calls);
        put(data, 4, 0xdeadbeef);
        put(data, 8, 0x80000001);
        put(data, 12, 0xffffffff);
        append(chain, ram_address(word(bytes, 40)), data, false);
        ++calls;
      }
      append(chain, ee_buffer, reply, true);
      // Defer the post-send poll so synchronous bind/call reaches its real
      // semaphore wait. Idle clock synchronization can then deliver the reply.
      defer_input = 1;
    } else
      return reject("Unrecognized test-server command");
    if (!chain.empty())
      pending.push_back(std::move(chain));
    return 0;
  }
  static std::uint32_t accept_dma(void *owner,
                                  std::span<const SifTransfer> batch) {
    auto &p = *static_cast<RpcPeer *>(owner);
    if (p.accepting)
      return p.reject("Outgoing DMA reentered");
    p.accepting = true;
    auto status = p.accept(batch);
    p.accepting = false;
    return status;
  }
  SifPeer binding() { return {this, connect, poll, disconnect}; }
  Sif1Receiver outgoing() { return {this, accept_dma, nullptr}; }
};
// A broken guest wait must unwind through the production quota path instead
// of hanging the test process. Successful requests finish before this bound.
struct Clock {
  std::uint64_t time = 1000000000;
  unsigned waits{};
  static std::uint64_t now(void *owner) {
    return static_cast<Clock *>(owner)->time;
  }
  static ClockWait wait(void *owner, std::uint64_t deadline) {
    auto &clock = *static_cast<Clock *>(owner);
    clock.time = deadline;
    return (++clock.waits < 4) ? ClockWait::ready : ClockWait::cancelled;
  }
  static void cancel(void *) {}
  EeClockHost binding() { return {this, now, wait, cancel}; }
};
void completed(const SerialResult &r, const SerialResult &canonical,
               const std::string &expected, const RpcPeer &p,
               bool interpreted) {
  INFO(p.error);
  INFO(r.output);
  CHECK(r.output == expected);
  CHECK(r.exit_code == 0);
  CHECK(r.used_interpreter == interpreted);
  CHECK(r.clock.cost_units == canonical.clock.cost_units);
  CHECK(r.context.pc == canonical.context.pc);
  CHECK(r.context.service_sequence == canonical.context.service_sequence);
  CHECK(std::memcmp(r.context.gpr, canonical.context.gpr,
                    sizeof(r.context.gpr)) == 0);
  CHECK(r.threads.handlers == canonical.threads.handlers);
  CHECK(r.threads.waits == canonical.threads.waits);
  CHECK(r.threads.handlers >= 4);
  CHECK(r.threads.waits >= 4); // Kernel helper wait plus three SDK RPC waits.
  CHECK(p.init_cmd == 1);
  CHECK(p.init_rpc == 1);
  CHECK(p.binds == 1);
  CHECK(p.calls == 2);
  CHECK(p.received == 4);
  CHECK(p.connects == 1);
  CHECK(p.disconnects == 1);
  CHECK_FALSE(p.connected);
  CHECK_FALSE(p.failed);
  CHECK(p.pending.empty());
}
} // namespace

TEST_CASE("Real SDK SIF CMD and synchronous RPC complete native first") {
  auto elf = aot::parse_ps2_elf(read(path_from("REEMOTION_TEST_SIF_RPC_ELF")));
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  auto expected_bytes = read(path_from("REEMOTION_TEST_SIF_RPC_OUTPUT"));
  std::string expected;
  for (const auto b : expected_bytes) {
    if (b == std::byte{'\n'})
      expected += '\r';
    expected += std::to_integer<char>(b);
  }
  RpcPeer canonical_peer;
  auto binding = canonical_peer.binding();
  auto canonical =
      execute_serial_ir(*module, {500000}, interpreter::Cop1Access::unknown,
                        interpreter::Cop2Access::unknown,
                        canonical_peer.outgoing(), {}, {}, &binding);
  INFO(canonical_peer.error);
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  completed(*canonical, *canonical, expected, canonical_peer, true);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  const auto directory =
      path_from("REEMOTION_TEST_SIF_RPC_HOST_ELF").parent_path();
  {
    const char *mode = "O3";
    const auto bytes =
        read(directory / (std::string("sif-rpc.") + mode + ".host.elf"));
    for (const auto engine :
         {SerialEngine::automatic, SerialEngine::interpreter}) {
      CAPTURE(mode);
      CAPTURE(int(engine));
      RpcPeer peer;
      auto binding = peer.binding();
      Clock clock;
      auto clock_binding = clock.binding();
      SerialOptions options;
      options.engine = engine;
      options.clock_host = &clock_binding;
      options.interpreter.instruction_limit = 500000;
      options.sif1 = peer.outgoing();
      options.sif_peer = &binding;
      auto result = execute_serial_package(bytes, options);
      INFO(peer.error);
      CAPTURE(peer.init_cmd);
      CAPTURE(peer.init_rpc);
      CAPTURE(peer.binds);
      CAPTURE(peer.calls);
      CAPTURE(peer.received);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      completed(*result, *canonical, expected, peer,
                engine == SerialEngine::interpreter);
      if (engine != SerialEngine::interpreter)
        CHECK(result->interpreted_retired == 0);
      std::ofstream report(
          directory /
              (std::string("sif-rpc.") + mode + "." +
               (engine == SerialEngine::automatic ? "auto" : "interpreter") +
               ".serial.txt"),
          std::ios::binary);
      REQUIRE(report.good());
      report << result->output;
      REQUIRE(report.good());
    }
  }
#endif
}

TEST_CASE(
    "SIF peer input failure is latched and cannot replay committed data") {
  runtime::detail::SerialMemory memory;
  struct Peer {
    unsigned polls{};
    static std::uint32_t poll(void *owner, SifPeerPort &port) {
      auto &p = *static_cast<Peer *>(owner);
      ++p.polls;
      if (port.write_register(4, 0x20000))
        return 3;
      return 99; // Unknown statuses are terminal too, never accepted as
                 // success.
    }
  } peer;
  SifPeer binding{&peer, nullptr, Peer::poll, nullptr};
  memory.sif_peer = &binding;
  auto clock = runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(memory.register_clock_tasks(**clock));
  CHECK_FALSE(memory.synchronize_time());
  CHECK_FALSE(memory.synchronize_time());
  CHECK_FALSE((*clock)->synchronize(0));
  CHECK(peer.polls == 1);
  std::uint32_t flags{};
  CHECK(memory.devices.sif_registers().read(4, flags) == 0);
  CHECK(flags == 0x20000);
}

#ifdef REEMOTION_TEST_NATIVE_SERIAL
TEST_CASE(
    "SIF peer lifecycle rejects incomplete bindings and drains on error") {
  const auto bytes = read(path_from("REEMOTION_TEST_SIF_RPC_HOST_ELF"));
  struct Peer {
    unsigned connects{}, disconnects{}, polls{};
    std::uint32_t connect_status{}, poll_status{};
    static std::uint32_t connect(void *owner, SifPeerPort &) {
      auto &p = *static_cast<Peer *>(owner);
      ++p.connects;
      return p.connect_status;
    }
    static std::uint32_t poll(void *owner, SifPeerPort &) {
      auto &p = *static_cast<Peer *>(owner);
      ++p.polls;
      return p.poll_status;
    }
    static void disconnect(void *owner) {
      ++static_cast<Peer *>(owner)->disconnects;
    }
  } peer;
  auto binding = SifPeer{&peer, Peer::connect, Peer::poll, Peer::disconnect};
  SerialOptions options;
  options.engine = SerialEngine::automatic;
  options.sif_peer = &binding;
  SUBCASE("missing callback rejects before connection") {
    binding.poll = nullptr;
    auto result = execute_serial_package(bytes, options);
    REQUIRE_FALSE(result);
    CHECK(result.error().message.find("requires connect") != std::string::npos);
    CHECK(peer.connects == 0);
    CHECK(peer.disconnects == 0);
  }
  SUBCASE("failed connection releases attempted session") {
    peer.connect_status = 3;
    auto result = execute_serial_package(bytes, options);
    REQUIRE_FALSE(result);
    CHECK(result.error().message.find("before EE entry") != std::string::npos);
    CHECK(peer.connects == 1);
    CHECK(peer.disconnects == 1);
    CHECK(peer.polls == 0);
  }
  SUBCASE("failed polling terminates and disconnects once") {
    peer.poll_status = 4;
    auto result = execute_serial_package(bytes, options);
    REQUIRE_FALSE(result);
    CHECK(result.error().message.find("SIF peer input failed") !=
          std::string::npos);
    CHECK(peer.connects == 1);
    CHECK(peer.disconnects == 1);
    CHECK(peer.polls == 1);
  }
}
#endif

TEST_CASE("RPC write batching preserves aligned edges overlaps and ordered "
          "payloads") {
  using namespace reemotion;
  using namespace reemotion::runtime;
  std::vector<std::uint8_t> ram(32 * 1024 * 1024, 0x5a), spr(16384);
  TestMemoryView view(ram.data(), spr.data());
  EeDevices device(view);
  SifPeerPort port(device);
  IopSifPeer::Impl peer({}, {});
  peer.port = &port;
  std::vector<RpcWrite> writes{
      {0x20001003, std::vector<std::byte>(130001, std::byte{0x31})},
      {0x1027, std::vector<std::byte>(37, std::byte{0x72})},
      {0x300000, std::vector<std::byte>(3, std::byte{0x99})}};
  std::vector<std::byte> chain;
  REQUIRE(peer.append_writes(chain, writes));
  unsigned tags = 0;
  for (std::size_t at = 0; at < chain.size();) {
    const auto count = (word(chain, at) & 0xffff) * 16;
    const auto address = word(chain, at + 4);
    REQUIRE(count > 0);
    CHECK(count <= 65536);
    CHECK(((word(chain, at) >> 28) & 7) == 1);
    CHECK(count <= chain.size() - at - 16);
    for (unsigned n = 0; n < count; ++n) {
      const auto cursor = address + n;
      const auto expected = cursor >= 0x1027 && cursor < 0x1027 + 37 ? 0x72
                            : cursor >= 0x1003 && cursor < 0x1003 + 130001
                                ? 0x31
                            : cursor >= 0x300000 && cursor < 0x300003 ? 0x99
                                                                      : 0x5a;
      CHECK(std::to_integer<unsigned>(chain[at + 16 + n]) ==
            unsigned(expected));
    }
    at += 16 + count;
    ++tags;
  }
  CHECK(tags == 3);
  CHECK(std::all_of(ram.begin(), ram.end(), [](auto v) { return v == 0x5a; }));
  const auto previous = chain;
  const std::array bad{RpcWrite{0x1ffffff, {std::byte{1}, std::byte{2}}}};
  CHECK_FALSE(peer.append_writes(chain, bad));
  CHECK(chain == previous);
}
