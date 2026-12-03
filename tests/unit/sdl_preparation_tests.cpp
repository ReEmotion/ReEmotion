#include "compiler_fixture.hpp"
#include "llvm_module.hpp"
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "../../src/aot/stub/iop_stub.c"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/iop_lowering.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/ps2/irx.hpp"
#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/file_io.hpp"
#include <algorithm>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <filesystem>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <tuple>
#include <unistd.h>
using namespace reemotion;
using ClockWait = reemotion::runtime::EeClockWaitResult;
namespace {
ir::Module ee(std::initializer_list<std::uint32_t> words) {
  ir::SourceImage image;
  for (auto w : words)
    for (unsigned j = 0; j < 4; ++j)
      image.bytes.push_back(std::byte(w >> (8 * j)));
  image.regions.push_back({0x1000, static_cast<unsigned>(image.bytes.size()), 0,
                           static_cast<unsigned>(image.bytes.size()), 7, 4,
                           0x1000});
  const ir::CodeRange range{0x1000, static_cast<unsigned>(image.bytes.size())};
  auto m = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(m);
  return std::move(*m);
}
std::vector<std::byte> read(const char *env) {
  auto *path = std::getenv(env);
  REQUIRE_MESSAGE(path, env);
  auto b = support::file_io::read(path);
  REQUIRE(b);
  return std::move(*b);
}
void publish(const std::filesystem::path &p, std::span<const std::byte> b) {
  REQUIRE(support::file_io::publish(p, b));
}
std::vector<std::byte> sif_words(std::initializer_list<std::uint32_t> words) {
  std::vector<std::byte> bytes;
  for (auto value : words)
    for (unsigned j = 0; j < 4; ++j)
      bytes.push_back(std::byte(value >> (8 * j)));
  return bytes;
}
std::uint32_t device_word(runtime::EeDevices &device, std::uint32_t a) {
  ReEmotionB128 value{};
  REQUIRE(device.read(a, 4, value) == 0);
  return std::uint32_t(value);
}
std::uint32_t env_u32(const char *name) {
  const auto *text = std::getenv(name);
  REQUIRE_MESSAGE(text, name);
  std::uint32_t value{};
  const auto end = text + std::strlen(text);
  const auto parsed = std::from_chars(text, end, value);
  REQUIRE(parsed.ec == std::errc{});
  REQUIRE(parsed.ptr == end);
  return value;
}
} // namespace
TEST_CASE("SDL native waits for an absent SIF peer") {
  const auto *path = std::getenv("REEMOTION_TEST_SDL_HOST_ELF");
  REQUIRE(path);
  auto package = support::file_io::read(path);
  REQUIRE(package);
  struct Host {
    unsigned waits{};
    std::uint64_t time = 1000000000;
    static std::uint64_t now(void *opaque) {
      return static_cast<Host *>(opaque)->time;
    }
    static ClockWait wait(void *opaque, std::uint64_t deadline) {
      auto &host = *static_cast<Host *>(opaque);
      ++host.waits;
      host.time = deadline;
      return (host.waits == 1)
                 ? ClockWait::ready
                 : ClockWait::cancelled; // Fund entry, then cancel
                                         // actual native execution.
    }
    static void cancel(void *) {}
  } host;
  const runtime::EeClockHost binding{&host, Host::now, Host::wait,
                                     Host::cancel};
  runtime::SerialOptions options;
  options.engine = runtime::SerialEngine::automatic;
  options.clock_host = &binding;
  // Cancel through the exhausted-credit provider, after enough guest
  // work to reach the real SDK's CMDINIT polling loop. Native never falls back.
  auto result = runtime::execute_serial_package(*package, options);
  REQUIRE_FALSE(result);
  CHECK(host.waits == 2);
  CHECK(result.error().kind == runtime::SerialErrorKind::execution);
  const auto &message = result.error().message;
  CHECK(message.find("reason 4") != std::string::npos);
  const auto at = message.find("pc=");
  REQUIRE(at != std::string::npos);
  std::uint32_t pc{};
  const auto parsed = std::from_chars(message.data() + at + 3,
                                      message.data() + message.size(), pc);
  REQUIRE(parsed.ec == std::errc{});
  const auto begin = env_u32("REEMOTION_TEST_SDL_WAIT_BEGIN");
  const auto end = env_u32("REEMOTION_TEST_SDL_WAIT_END");
  const auto get_reg = env_u32("REEMOTION_TEST_SDL_GET_REG");
  CHECK(((pc >= begin && pc < end) || (pc >= get_reg && pc < get_reg + 16)));
  const auto report =
      "Native SIF wait cancelled at a quota boundary: " + message + "\n";
  publish(std::filesystem::path(path).parent_path() /
              "hello.native.sif-wait.txt",
          std::as_bytes(std::span(report.data(), report.size())));
}
TEST_CASE("SDL native reaches the GS boundary after product IOP startup") {
  const auto *path = std::getenv("REEMOTION_TEST_SDL_HOST_ELF");
  REQUIRE(path);
  auto package = support::file_io::read(path);
  REQUIRE(package);
  // This is an explicit launch choice, never a synthesized SDK argv[0].
  runtime::SerialOptions options;
  options.engine = runtime::SerialEngine::automatic;
  options.cop1 = interpreter::Cop1Access::enabled;
  options.cop2 = interpreter::Cop2Access::enabled;
  options.iop_services = true;
  REQUIRE(std::getenv("REEMOTION_TEST_IOP_DATA"));
  options.data_directory = std::getenv("REEMOTION_TEST_IOP_DATA");
  options.arguments = {"host:hello-reemotion.elf"};
  struct Host {
    unsigned waits{};
    std::uint64_t time = 1000000000;
    static std::uint64_t now(void *p) { return static_cast<Host *>(p)->time; }
    static ClockWait wait(void *p, std::uint64_t deadline) {
      auto &host = *static_cast<Host *>(p);
      host.time = deadline;
      ++host.waits;
      return (deadline < 3000000000)
                 ? ClockWait::ready
                 : ClockWait::cancelled; // Original two-second virtual limit.
    }
    static void cancel(void *) {}
  } host;
  const runtime::EeClockHost binding{&host, Host::now, Host::wait,
                                     Host::cancel};
  options.clock_host = &binding;
  auto result = runtime::execute_serial_package(*package, options);
  REQUIRE_FALSE(result);
  CHECK(result.error().kind == runtime::SerialErrorKind::execution);
  const auto &message = result.error().message;
  INFO(message);
  CHECK(message.find("reason 3") != std::string::npos);
  CHECK(
      message.find("MMIO write failed: address=0x12001000 width=8 status=3") !=
      std::string::npos);
  CHECK(host.time < 3000000000);
  const auto report =
      "Native SDK startup reached the unimplemented GS CSR: " + message + "\n";
  publish(std::filesystem::path(path).parent_path() /
              "hello.native.gs-boundary.txt",
          std::as_bytes(std::span(report.data(), report.size())));
}
TEST_CASE("Idle wake sources require registered unmasked future events") {
  ReEmotionMemoryViewV1 view{};
  runtime::EeDevices device(view);
  REQUIRE(device.write(0x10000020, 4, 1) == 0);
  REQUIRE(device.write(0x10000010, 4, 0x180) == 0);
  CHECK(device.next_event() == 16);
  CHECK(device.next_interrupt_event(1u << 9) == 0);
  REQUIRE(device.write(0x1000f010, 4, 1u << 9) == 0);
  CHECK(device.next_interrupt_event(1u << 9) == 16);
  CHECK(device.next_interrupt_event(1u << 10) == 0);
  CHECK(device.next_interrupt_event(0) == 0);
  REQUIRE(device.advance(16));
  CHECK(device.interrupt_pending());
  CHECK(device.next_interrupt_event(1u << 9) == 0);
  REQUIRE(device.write(0x1000f000, 4, 1u << 9) == 0);
  CHECK_FALSE(device.interrupt_pending());
  CHECK(device.next_interrupt_event(1u << 9) == 0);
  REQUIRE(device.write(0x1000f010, 4, 4) == 0);
  CHECK(device.next_interrupt_event(4) == 294912000ULL * 8 / 60);
  // A query cannot rearm the MODE flag or advance unrelated timer state.
  ReEmotionB128 mode{};
  REQUIRE(device.read(0x10000010, 4, mode) == 0);
  CHECK(mode == 0x580);
}

TEST_CASE("SIF1 logical batches snapshot all sources before peer acceptance") {
  std::vector<std::uint8_t> ram(0x02000000), spr(0x4000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = spr.data();
  runtime::EeDevices device(view);
  struct Peer {
    unsigned calls{};
    std::uint32_t status{};
    std::uint8_t *source{};
    static std::uint32_t accept(void *opaque,
                                std::span<const runtime::SifTransfer> batch) {
      auto &p = *static_cast<Peer *>(opaque);
      ++p.calls;
      if (p.status)
        return p.status;
      REQUIRE(batch.size() == 2);
      CHECK(batch[0].destination == 0x1200);
      CHECK(batch[0].size == 17);
      CHECK(batch[0].attributes == 0x44);
      REQUIRE(batch[0].bytes.size() == 32);
      CHECK(batch[0].bytes[31] == std::byte{0x5a});
      CHECK(batch[1].size == 4);
      CHECK(batch[1].attributes == 2);
      REQUIRE(batch[1].bytes.size() == 16);
      std::memset(p.source, 0, 32);
      CHECK(batch[1].bytes[0] == std::byte{0x5a});
      return 0;
    }
  } peer;
  peer.source = ram.data() + 0x100;
  std::fill_n(peer.source, 32, 0x5a);
  std::array<runtime::SifDmaDescriptor, 2> batch{
      {{0x100, 0x1200, 17, 0x44}, {0x100, 0x1400, 4, 2}}};
  std::uint32_t transaction = 0xdeadbeef;
  CHECK(device.submit_sif1(batch, transaction) == 3);
  CHECK(transaction == 0xdeadbeef);
  CHECK(device_word(device, 0x1000e010) == 0);
  device.bind_sif1({&peer, Peer::accept, nullptr});
  for (auto invalid : {runtime::SifDmaDescriptor{0x101, 0x1200, 16, 0},
                       {0x01fffff0, 0x1200, 17, 0},
                       {0x80003ff0, 0x1200, 17, 0},
                       {0x80004000, 0x1200, 16, 0},
                       {0x100, 0x1201, 16, 0},
                       {0x100, 0x1200, 16, 0x80},
                       {0x100, 0x1200, 0, 0},
                       {0x100, 0x1200, 0x100000, 0}}) {
    auto corrupt = batch;
    corrupt[1] = invalid;
    CHECK(device.submit_sif1(corrupt, transaction) == 3);
    CHECK(peer.calls == 0);
    CHECK(transaction == 0xdeadbeef);
  }
  std::array<runtime::SifDmaDescriptor, 33> too_many{};
  CHECK(device.submit_sif1(too_many, transaction) == 3);
  CHECK(device.submit_sif1({}, transaction) == 3);
  for (auto rejected : {3u, 4u, 1u, 2u, 99u}) {
    peer.status = rejected;
    CHECK(device.submit_sif1(batch, transaction) == (rejected == 3 ? 3 : 4));
    CHECK(transaction == 0xdeadbeef);
    CHECK(device_word(device, 0x1000e010) == 0);
    CHECK(device_word(device, 0x1000c410) == 0);
  }
  peer.status = 0;
  REQUIRE(device.submit_sif1(batch, transaction) == 0);
  CHECK(transaction == 1);
  CHECK(device.sif_dma_status(transaction) == -1);
  CHECK(device.sif_dma_status(0xdeadbeef) == -1);
  CHECK(device_word(device, 0x1000c410) == 0x110);
  CHECK(device_word(device, 0x1000e010) == 0x40);
  CHECK(device_word(device, 0x1000f230) == 0);
  std::fill_n(peer.source, 32, 0x5a);
  REQUIRE(device.submit_sif1(batch, transaction) == 0);
  CHECK(transaction == 2);
  REQUIRE(device.write(0x1000e000, 4, 0) == 0);
  const auto calls = peer.calls;
  CHECK(device.submit_sif1(batch, transaction) == 3);
  CHECK(peer.calls == calls);
  REQUIRE(device.write(0x1000e000, 4, 1) == 0);
  REQUIRE(device.write(0x1000e020, 4, 0x80000000) == 0);
  CHECK(device.submit_sif1(batch, transaction) == 3);
  CHECK(peer.calls == calls);
}

TEST_CASE(
    "SIF1 FIFO validates complete source chains and transfers TTE halves") {
  std::vector<std::uint8_t> ram(0x02000000), spr(0x4000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = spr.data();
  runtime::EeDevices device(view);
  struct Peer {
    unsigned calls{};
    unsigned status{};
    std::vector<std::byte> bytes;
    static unsigned accept(void *opaque, std::span<const std::byte> bytes) {
      auto &p = *static_cast<Peer *>(opaque);
      ++p.calls;
      if (p.status)
        return p.status;
      p.bytes.assign(bytes.begin(), bytes.end());
      return 0;
    }
  } peer;
  auto source = sif_words({1, 2, 3, 4});
  std::memcpy(ram.data() + 0x200, source.data(), source.size());
  REQUIRE(device.write(0x1000c410, 4, 0x200) == 0);
  REQUIRE(device.write(0x1000c420, 4, 1) == 0);
  CHECK(device.write(0x1000c400, 4, 0x101) == 3);
  CHECK(device_word(device, 0x1000c400) == 0);
  device.bind_sif1({&peer, nullptr, Peer::accept});
  REQUIRE(device.write(0x1000c400, 4, 0x101) == 0);
  CHECK(peer.bytes == source);
  CHECK(device_word(device, 0x1000c410) == 0x210);
  CHECK(device_word(device, 0x1000c420) == 0);
  CHECK(device_word(device, 0x1000e010) == 0x40);
  REQUIRE(device.write(0x1000e010, 4, 0x40) == 0);
  const auto chain = sif_words(
      {0x30000001, 0x200, 0x1234, 4, 0x70000001, 0, 0x5678, 4, 5, 6, 7, 8});
  std::memcpy(ram.data() + 0x100, chain.data(), chain.size());
  REQUIRE(device.write(0x1000c430, 4, 0x100) == 0);
  REQUIRE(device.write(0x1000c400, 4, 0x145) == 0);
  auto expected = sif_words({0x1234, 4, 1, 2, 3, 4, 0x5678, 4, 5, 6, 7, 8});
  CHECK(peer.bytes == expected);
  CHECK(device_word(device, 0x1000c410) == 0x130);
  CHECK(device_word(device, 0x1000c430) == 0x110);
  CHECK(device_word(device, 0x1000c400) == 0x70000045);
  REQUIRE(device.write(0x1000e010, 4, 0x40) == 0);
  REQUIRE(device.write(0x1000c430, 4, 0x100) == 0);
  const auto calls = peer.calls;
  // A valid first REF must not reach the peer when a later tag is invalid.
  for (auto tag : {0x40000000u, 0x50000000u, 0x60000000u, 0x74000001u}) {
    std::memcpy(ram.data() + 0x110, &tag, 4);
    CHECK(device.write(0x1000c400, 4, 0x145) == 3);
    CHECK(peer.calls == calls);
    CHECK(device_word(device, 0x1000e010) == 0);
    CHECK(device_word(device, 0x1000c430) == 0x100);
  }
  const auto loop = sif_words({0x20000000, 0x100, 0, 0});
  std::memcpy(ram.data() + 0x100, loop.data(), loop.size());
  CHECK(device.write(0x1000c400, 4, 0x145) == 3);
  CHECK(peer.calls == calls);
  const auto overflow = sif_words({0x70000001, 0, 0, 0});
  std::memcpy(ram.data() + 0x01fffff0, overflow.data(), overflow.size());
  REQUIRE(device.write(0x1000c430, 4, 0x01fffff0) == 0);
  CHECK(device.write(0x1000c400, 4, 0x145) == 3);
  CHECK(peer.calls == calls);
  REQUIRE(device.write(0x1000c430, 4, 0x100) == 0);
  std::memcpy(ram.data() + 0x100, chain.data(), chain.size());
  peer.status = 99;
  CHECK(device.write(0x1000c400, 4, 0x145) == 4);
  CHECK(device_word(device, 0x1000c430) == 0x100);
  CHECK(device_word(device, 0x1000e010) == 0);
  peer.status = 0;
  // IRQ+TIE terminates after the first tag even when its next tag is invalid.
  const auto irq =
      sif_words({0xb0000001, 0x200, 0x1234, 4, 0x40000000, 0, 0, 0});
  std::memcpy(ram.data() + 0x100, irq.data(), irq.size());
  REQUIRE(device.write(0x1000c400, 4, 0x185) == 0);
  CHECK(peer.bytes == source);
  CHECK(device_word(device, 0x1000c430) == 0x110);
  REQUIRE(device.write(0x1000e010, 4, 0x40) == 0);
  std::memcpy(spr.data() + 0x3ff0, source.data(), source.size());
  REQUIRE(device.write(0x1000c410, 4, 0x80003ff0) == 0);
  REQUIRE(device.write(0x1000c420, 4, 1) == 0);
  REQUIRE(device.write(0x1000c400, 4, 0x101) == 0);
  CHECK(peer.bytes == source);
  for (auto control : {0x100u, 0x149u, 0x155u, 0x141u})
    CHECK(device.write(0x1000c400, 4, control) == 3);
}

TEST_CASE(
    "SIF0 receive waits for real tags and completes after committed data") {
  std::vector<std::uint8_t> ram(0x02000000), spr(0x4000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = spr.data();
  runtime::EeDevices device(view);
  REQUIRE(device.write(0x1000e020, 4, 0x20) == 0);
  REQUIRE(device.write(0x1000e010, 4, 0x00200000) == 0);
  REQUIRE(device.write(0x1000c000, 4, 0x184) == 0);
  CHECK(device_word(device, 0x1000c000) == 0x184);
  CHECK(device_word(device, 0x1000e010) == 0x00200000);
  CHECK_FALSE(device.dma_condition());
  CHECK_FALSE(device.interrupt_pending());
  auto cnt = sif_words({0x10000001, 0x100, 0, 0, 0x11223344, 0x55667788,
                        0x99aabbcc, 0xddeeff00});
  REQUIRE(device.receive_sif0(cnt) == 0);
  CHECK(ram[0x100] == 0x44);
  CHECK(ram[0x10f] == 0xdd);
  CHECK(device_word(device, 0x1000c010) == 0x110);
  CHECK(device_word(device, 0x1000c020) == 0);
  CHECK(device_word(device, 0x1000c000) == 0x10000184);
  CHECK_FALSE(device.dma_condition());
  CHECK_FALSE(device.interrupt_pending());
  auto end = sif_words({0x70000001, 0x80003ff0, 0, 0, 1, 2, 3, 4});
  REQUIRE(device.receive_sif0(end) == 0);
  CHECK(spr[0x3ff0] == 1);
  CHECK(spr[0x3ffc] == 4);
  CHECK(device_word(device, 0x1000c010) == 0x80004000);
  CHECK(device_word(device, 0x1000c000) == 0x70000084);
  CHECK(device_word(device, 0x1000e010) == 0x00200020);
  CHECK(device.dma_condition());
  CHECK(device.interrupt_pending());
  CHECK(device.receive_sif0(end) == 3);
  // Rearming preserves the already pending completion until its explicit ack.
  REQUIRE(device.write(0x1000c000, 4, 0x184) == 0);
  CHECK(device_word(device, 0x1000e010) == 0x00200020);
  REQUIRE(device.write(0x1000e010, 4, 0x20) == 0);
  CHECK_FALSE(device.interrupt_pending());
  const auto irq = sif_words({0x90000001, 0x200, 0, 0, 5, 6, 7, 8});
  REQUIRE(device.receive_sif0(irq) == 0);
  CHECK(device_word(device, 0x1000c000) == 0x90000084);
  CHECK(device.interrupt_pending());
  REQUIRE(device.write(0x1000e010, 4, 0x20) == 0);
  REQUIRE(device.write(0x1000c000, 4, 0x104) == 0);
  REQUIRE(device.receive_sif0(irq) == 0);
  CHECK(device_word(device, 0x1000c000) == 0x90000104);
  CHECK_FALSE(device.interrupt_pending());
  const auto cnts = sif_words({0, 0x200, 0, 0});
  REQUIRE(device.receive_sif0(cnts) == 0);
  CHECK(device_word(device, 0x1000c000) == 0x104);
  REQUIRE(device.receive_sif0(sif_words({0x70000000, 0x200, 0, 0})) == 0);
  CHECK(device_word(device, 0x1000c000) == 0x70000004);
  CHECK(device.interrupt_pending());
  CHECK(device_word(device, 0x1000f230) == 0);
}

TEST_CASE("SIF0 validates whole batches and channel gates before effects") {
  std::vector<std::uint8_t> ram(0x02000000), spr(0x4000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = spr.data();
  runtime::EeDevices device(view);
  const auto valid = sif_words({0x70000001, 0x100, 0, 0, 1, 2, 3, 4});
  CHECK(device.receive_sif0(valid) == 3);
  for (auto control : {0x100u, 0x185u, 0x194u, 0x1c4u, 0x108u})
    CHECK(device.write(0x1000c000, 4, control) == 3);
  CHECK(device_word(device, 0x1000c000) == 0);
  REQUIRE(device.write(0x1000c020, 4, 1) == 0);
  CHECK(device.write(0x1000c000, 4, 0x184) == 3);
  REQUIRE(device.write(0x1000c020, 4, 0) == 0);
  REQUIRE(device.write(0x1000e020, 4, 0x80000000) == 0);
  CHECK(device.write(0x1000c000, 4, 0x184) == 3);
  REQUIRE(device.write(0x1000e020, 4, 0x80200000) == 0);
  REQUIRE(device.write(0x1000c000, 4, 0x184) == 0);
  for (auto invalid :
       {std::vector<std::byte>{}, std::vector<std::byte>(15),
        sif_words({0x70000002, 0x100, 0, 0, 1, 2, 3, 4}),
        sif_words({0x20000000, 0x100, 0, 0}),
        sif_words({0x74000000, 0x100, 0, 0}),
        sif_words({0x70000001, 0x101, 0, 0, 1, 2, 3, 4}),
        sif_words({0x70000002, 0x01fffff0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8}),
        sif_words({0x70000002, 0x80003ff0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8}),
        sif_words({0x70000001, 0x80004000, 0, 0, 1, 2, 3, 4}),
        sif_words({0x70000000, 0x100, 0, 0, 0x70000000, 0x200, 0, 0}),
        // An invalid later tag must not commit the earlier valid payload.
        sif_words(
            {0x10000001, 0x100, 0, 0, 1, 2, 3, 4, 0x20000000, 0x200, 0, 0})}) {
    CHECK(device.receive_sif0(invalid) == 3);
    CHECK(device_word(device, 0x1000c000) == 0x184);
    CHECK(device_word(device, 0x1000c010) == 0);
    CHECK(device_word(device, 0x1000e010) == 0);
    CHECK(ram[0x100] == 0);
    CHECK(spr[0x3ff0] == 0);
  }
  REQUIRE(device.write(0x1000e000, 4, 0) == 0);
  CHECK(device.receive_sif0(valid) == 3);
  REQUIRE(device.write(0x1000e000, 4, 1) == 0);
  REQUIRE(device.write(0x1000e020, 4, 0x80000000) == 0);
  CHECK(device.receive_sif0(valid) == 3);
  REQUIRE(device.write(0x1000e020, 4, 0x80200000) == 0);
  view.protected_count = 1;
  CHECK(device.receive_sif0(valid) == 3);
  view.protected_count = 0;
  view.ram = nullptr;
  CHECK(device.receive_sif0(valid) == 3);
  view.ram = ram.data();
  REQUIRE(device.receive_sif0(valid) == 0);
  CHECK(ram[0x100] == 1);
}

TEST_CASE(
    "SIF0 captures aliased input and protects original instruction bytes") {
  std::vector<std::uint8_t> ram(0x02000000), spr(0x4000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = spr.data();
  runtime::EeDevices device(view);
  const auto stream = sif_words({0x10000001, 0x130, 0, 0, 1, 2, 3, 4,
                                 0x70000001, 0x200, 0, 0, 5, 6, 7, 8});
  std::memcpy(ram.data() + 0x100, stream.data(), stream.size());
  REQUIRE(device.write(0x1000c000, 4, 0x184) == 0);
  REQUIRE(device.receive_sif0(
              {reinterpret_cast<const std::byte *>(ram.data()) + 0x100,
               stream.size()}) == 0);
  CHECK(ram[0x130] == 1);
  CHECK(ram[0x200] == 5);
  for (const auto bank : {1u, 2u}) {
    const auto child = fork();
    REQUIRE(child >= 0);
    if (!child) {
      std::signal(SIGABRT, SIG_DFL);
      const rlimit limit{0, 0};
      setrlimit(RLIMIT_CORE, &limit);
      const ReEmotionProtectedRangeV0 protection{bank, 0x100, 0x110};
      view.protected_count = 1;
      view.protected_ranges = &protection;
      device.write(0x1000c000, 4, 0x184);
      device.receive_sif0(sif_words(
          {0x70000001, bank == 1 ? 0x100u : 0x80000100u, 0, 0, 0, 0, 0, 0}));
      _exit(0);
    }
    int status{};
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGABRT);
  }
}

TEST_CASE("DMA transfers commit bytes before completion and preserve rejected "
          "starts") {
  std::vector<std::uint8_t> ram(0x02000000), spr(0x4000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = spr.data();
  struct Sink {
    std::vector<std::byte> bytes;
    runtime::EeDevices *devices{};
    bool reject{};
    bool early{};
  } sink;
  runtime::EeDevices dev(view,
                         {&sink, [](void *p, std::span<const std::byte> b) {
                            auto &s = *static_cast<Sink *>(p);
                            s.early = s.devices->dma_condition();
                            if (s.reject)
                              return false;
                            s.bytes.insert(s.bytes.end(), b.begin(), b.end());
                            return true;
                          }});
  sink.devices = &dev;
  REQUIRE(dev.write(0x1000e020, 4, 4) == 0);
  REQUIRE(dev.write(0x1000e000, 4, 0x203) == 0);
  for (auto address : {0x1000e030, 0x1000e040, 0x1000e050}) {
    CHECK(dev.write(address, 4, 0) == 0);
    CHECK(dev.write(address, 4, 1) == 3);
  }
  CHECK_FALSE(dev.dma_condition());
  for (unsigned j = 0; j < 32; ++j)
    ram[0x100 + j] = j;
  REQUIRE(dev.write(0x1000a010, 4, 0x100) == 0);
  REQUIRE(dev.write(0x1000a020, 4, 2) == 0);
  REQUIRE(dev.write(0x1000a000, 4, 0x101) == 0);
  CHECK_FALSE(sink.early);
  CHECK(dev.dma_condition());
  CHECK(sink.bytes.size() == 32);
  for (unsigned j = 0; j < 32; ++j)
    CHECK(sink.bytes[j] == std::byte(j));
  REQUIRE(dev.write(0x1000e010, 4, 4) == 0);
  CHECK_FALSE(dev.dma_condition());
  sink.reject = true;
  REQUIRE(dev.write(0x1000a010, 4, 0x100) == 0);
  REQUIRE(dev.write(0x1000a020, 4, 2) == 0);
  CHECK(dev.write(0x1000a000, 4, 0x101) == 4);
  unsigned __int128 out = 99;
  REQUIRE(dev.read(0x1000a020, 4, out) == 0);
  CHECK(out == 2);
  CHECK_FALSE(dev.dma_condition());
  sink.reject = false;
  // A failure after stream admission is terminal. Stop its retained suffix,
  // reset the GIF parser, then start a distinct transfer; no effects replay.
  REQUIRE(dev.write(0x1000a000, 4, 0) == 0);
  REQUIRE(dev.write(0x10003000, 4, 1) == 0);
  sink.bytes.clear();
  // CNT followed by END: tag bytes never become GIF payload.
  const std::uint32_t chain[]{0x10000001, 0, 0, 0, 0x11223344, 0, 0, 0,
                              0x70000001, 0, 0, 0, 0x55667788, 0, 0, 0};
  for (unsigned j = 0; j < 16; ++j)
    for (unsigned k = 0; k < 4; ++k)
      ram[0x200 + j * 4 + k] = chain[j] >> (8 * k);
  REQUIRE(dev.write(0x1000a030, 4, 0x200) == 0);
  REQUIRE(dev.write(0x1000a020, 4, 0) == 0);
  REQUIRE(dev.write(0x1000a000, 4, 0x105) == 0);
  CHECK(sink.bytes.size() == 32);
  CHECK(sink.bytes[0] == std::byte{0x44});
  CHECK(sink.bytes[16] == std::byte{0x88});
  REQUIRE(dev.read(0x1000a030, 4, out) == 0);
  CHECK(out == 0x220); // END retains the terminal tag, not the end of payload.
  // ToSPR then FromSPR share the same independent backing and wrap SADR.
  REQUIRE(dev.write(0x1000d410, 4, 0x100) == 0);
  REQUIRE(dev.write(0x1000d420, 4, 2) == 0);
  REQUIRE(dev.write(0x1000d480, 4, 0x3ff0) == 0);
  REQUIRE(dev.write(0x1000d400, 4, 0x101) == 0);
  CHECK(spr[0x3ff0] == 0);
  CHECK(spr[0] == 16);
  REQUIRE(dev.write(0x1000d010, 4, 0x300) == 0);
  REQUIRE(dev.write(0x1000d020, 4, 2) == 0);
  REQUIRE(dev.write(0x1000d080, 4, 0x3ff0) == 0);
  REQUIRE(dev.write(0x1000d000, 4, 0x100) == 0);
  CHECK(std::memcmp(ram.data() + 0x100, ram.data() + 0x300, 32) == 0);
  // An empty forward VIF0 transfer now completes. Reverse VIF1 still needs
  // the GS local-to-host/FIFO direction protocol.
  CHECK(dev.write(0x10008000, 4, 0x101) == 0);
  REQUIRE(dev.read(0x1000e010, 4, out) == 0);
  CHECK((out & 1) != 0);
  CHECK(dev.write(0x10009000, 4, 0x100) == 3);
  CHECK(dev.write(0x1000a000, 4, 0x109) == 3);
  CHECK(dev.read(0x1000e010, 1, out) == 3);
}
TEST_CASE("EE events follow virtual cost and retain masked pending VBlank") {
  ReEmotionMemoryViewV1 view{};
  runtime::EeDevices dev(view);
  CHECK(dev.advance(80));
  CHECK(dev.timer_system_time() == 5);
  CHECK_FALSE(dev.interrupt_pending());
  const auto next = dev.next_event();
  REQUIRE(next > 80);
  CHECK(dev.advance(next - 1));
  CHECK_FALSE(dev.interrupt_pending());
  CHECK(dev.advance(next));
  unsigned __int128 out = 0;
  REQUIRE(dev.read(0x1000f000, 4, out) == 0);
  CHECK(out == 4);
  CHECK(dev.read(0x1000f000, 8, out) == 3);
  CHECK(out == 4);
  CHECK(dev.read(0x1000f000, 2, out) == 3);
  CHECK(out == 4);
  CHECK_FALSE(dev.interrupt_pending());
  REQUIRE(dev.write(0x1000f010, 4, 4) == 0);
  CHECK(dev.interrupt_pending());
  REQUIRE(dev.write(0x1000f000, 4, 4) == 0);
  CHECK_FALSE(dev.interrupt_pending());
  CHECK_FALSE(dev.advance(1));
  CHECK(dev.next_event() > next);
  runtime::EeDevices pal(view, {}, 50, 1);
  CHECK(pal.next_event() > next);
  runtime::EeClockOptions options;
  options.pace = false;
  options.cost_units_per_tick = 8;
  auto events = pal.clock_task();
  auto clock = runtime::EeClock::create(options, nullptr);
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(events));
  REQUIRE((*clock)->charge(pal.next_event()));
  REQUIRE(pal.read(0x1000f000, 4, out) == 0);
  CHECK(out == 4);
}
TEST_CASE("EE automatic VBlank end follows start once at a checked functional "
          "deadline") {
  ReEmotionMemoryViewV1 view{};
  runtime::EeDevices device(view);
  runtime::SifPeerPort port(device);
  CHECK(port.vblank_count() == 0);
  CHECK(port.vblank_end_count() == 0);
  CHECK(device.next_event() == 39321600);
  REQUIRE(device.advance(39321599));
  CHECK(port.vblank_count() == 0);
  REQUIRE(device.advance(39321600));
  CHECK(port.vblank_count() == 1);
  CHECK(port.vblank_end_count() == 0);
  CHECK(device.next_event() == 43253760);
  REQUIRE(device.advance(43253759));
  CHECK(port.vblank_end_count() == 0);
  REQUIRE(device.advance(43253760));
  CHECK(port.vblank_end_count() == 1);
  REQUIRE(device.advance(43253760));
  CHECK(port.vblank_end_count() == 1);
  CHECK(device.next_event() == 78643200);
  REQUIRE(device.advance(78643200));
  CHECK(port.vblank_count() == 2);
  CHECK(port.vblank_end_count() == 1);
  REQUIRE(device.advance(82575360));
  CHECK(port.vblank_end_count() == 2);
  CHECK_FALSE(device.advance(82575359));
  CHECK(port.vblank_end_count() == 2);
  runtime::EeDevices ntsc(view, {}, 60000, 1001);
  REQUIRE(ntsc.advance(39360922));
  CHECK(ntsc.vblank_count() == 1);
  CHECK(ntsc.next_event() == 43297014);
  REQUIRE(ntsc.advance(43297013));
  CHECK(ntsc.vblank_end_count() == 0);
  REQUIRE(ntsc.advance(43297014));
  CHECK(ntsc.vblank_end_count() == 1);
  REQUIRE(ntsc.advance(UINT64_MAX));
  CHECK(ntsc.vblank_end_count() <= ntsc.vblank_count());
  CHECK(ntsc.vblank_count() - ntsc.vblank_end_count() <= 1);
  CHECK(ntsc.next_event() == 0);
}

TEST_CASE("EE raster deadlines retain exact fractional phase between edges") {
  ReEmotionMemoryViewV1 view{};
  runtime::EeDevices device(view, {}, 60000, 1001);
  using Wide = unsigned __int128;
  const Wide span = Wide(runtime::ee_clock_hz) * 8 * 1001;
  const auto ceil = [](Wide n, Wide d) {
    return std::uint64_t((n + d - 1) / d);
  };
  for (std::uint64_t frame = 1; frame <= 128; ++frame) {
    const auto start = ceil(Wide(frame) * span, 60000);
    const auto end = ceil((Wide(frame) * 10 + 1) * span, 600000);
    CHECK(device.next_event() == start);
    for (unsigned offset = 3; offset; --offset) {
      REQUIRE(device.advance(start - offset));
      CHECK(device.vblank_count() == frame - 1);
      CHECK(device.next_event() == start);
    }
    REQUIRE(device.advance(start));
    CHECK(device.vblank_count() == frame);
    CHECK(device.vblank_end_count() == frame - 1);
    CHECK(device.next_event() == end);
    REQUIRE(device.advance(end - 1));
    CHECK(device.vblank_end_count() == frame - 1);
    REQUIRE(device.advance(end));
    CHECK(device.vblank_end_count() == frame);
  }
  // A multi-period jump must retain the same rational phase.
  REQUIRE(device.advance(ceil(Wide(1000) * span, 60000)));
  CHECK(device.vblank_count() == 1000);
  CHECK(device.vblank_end_count() == 999);
  CHECK(device.next_event() == ceil(Wide(10001) * span, 600000));
}

TEST_CASE(
    "EE NTSC PAL selection preserves fields and commits only accepted writes") {
  ReEmotionMemoryViewV1 view{};
  runtime::EeDevices dev(view);
  struct PortState {
    bool reject{};
    std::uint64_t frames{};
  } state;
  gs::Port port;
  port.owner = &state;
  port.write = [](void *p, std::uint64_t, std::uint32_t, std::uint64_t,
                  std::uint64_t) -> std::uint32_t {
    return static_cast<PortState *>(p)->reject ? 3 : 0;
  };
  port.advance = [](void *p, std::uint64_t fields) {
    static_cast<PortState *>(p)->frames = fields;
    return true;
  };
  dev.bind_graphics(port);
  REQUIRE(dev.advance(1234567));
  REQUIRE(dev.write(0x12000010, 8, 0x1234567800004000ULL) == 0);
  CHECK(dev.next_event() == 40595489);
  REQUIRE(dev.write(0x1000f010, 4, 4) == 0);
  CHECK(dev.next_interrupt_event(4) == 40595489);
  REQUIRE(dev.advance(40595488));
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 0);
  REQUIRE(dev.advance(40595489));
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 1);
  REQUIRE(dev.write(0x1000f000, 4, 4) == 0);
  // A high-half write preserves CMOD and the running rational phase.
  REQUIRE(dev.write(0x12000014, 4, 0xaabbccdd) == 0);
  CHECK(dev.next_event() == 44531581); // End of the current blanking interval.
  CHECK(dev.next_interrupt_event(4) == 79956411);
  REQUIRE(dev.write(0x12000010, 4, 0x6000) == 0);
  CHECK(dev.next_event() == 45314081);
  CHECK(dev.next_interrupt_event(4) == 87781409);
  REQUIRE(dev.advance(87781408));
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 1);
  REQUIRE(dev.advance(87781409));
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 2);
  state.reject = true;
  CHECK(dev.write(0x12000010, 8, 0x4000) == 3);
  CHECK(dev.next_event() == 92500001);
  CHECK(dev.next_interrupt_event(4) == 134967329);
  state.reject = false;
  REQUIRE(dev.write(0x12000010, 4, 0x4000) == 0);
  CHECK(dev.next_event() == 91717502);
  CHECK(dev.next_interrupt_event(4) == 127142331);
  REQUIRE(dev.advance(127142331));
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 3);
  CHECK_FALSE(dev.advance(127142330));
  // CSR reset clears the SMODE1 latch, while CMOD=0 keeps the continuing
  // functional clock. Retired EE fields, timer phases and flags are not
  // replayed.
  REQUIRE(dev.write(0x10000010, 4, 0x80) == 0);
  REQUIRE(dev.advance(127142346));
  state.reject = true;
  CHECK(dev.write(0x12001000, 8, 0x200) == 3);
  CHECK(dev.next_event() == 131078423);
  state.reject = false;
  REQUIRE(dev.write(0x12001000, 8, 0x200) == 0);
  REQUIRE(dev.write(0x12000014, 4, 0xaabbccdd) == 0);
  CHECK(dev.next_event() == 131078423);
  REQUIRE(dev.advance(127142347));
  unsigned __int128 counter{};
  REQUIRE(dev.read(0x10000000, 4, counter) == 0);
  CHECK(counter == 1);
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 3);
  REQUIRE(dev.advance(166503252));
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 3);
  REQUIRE(dev.advance(166503253));
  REQUIRE(dev.advance_graphics());
  CHECK(state.frames == 4);
}
TEST_CASE(
    "BC0 CACHE native and interpretation agree on branches slots and costs") {
  for (auto word : {0x41010002u, 0x41000002u}) {
    for (auto selected : {0u, 4u}) {
      auto m = ee({0x3c081000, 0x3508e020, 0x24020000u | selected, 0xad020000,
                   word, 0x24040007, 0x24840003, 0x24030004, 0x0000000c});
      auto interpreted = runtime::execute_serial_ir(m);
      REQUIRE_MESSAGE(interpreted,
                      (interpreted ? "" : interpreted.error().message));
      CHECK(interpreted->exit_code ==
            ((word == 0x41010002) == (selected == 0) ? 7 : 10));
      {
        const auto mode = aot::LlvmOptimization::o3;
        aot::LoweringOptions o;
        o.optimization = mode;
        auto obj = reemotion::test::compile_object(m, o);
        REQUIRE_MESSAGE(obj, (obj ? "" : obj.error().message));
        auto package = aot::link_single_object(*obj);
        REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
        runtime::SerialOptions run;
        run.clock.pace = false;
        run.engine = runtime::SerialEngine::automatic;
        auto native = runtime::execute_serial_package(*package, run);
        REQUIRE_MESSAGE(native, (native ? "" : native.error().message));
        CHECK(native->exit_code == interpreted->exit_code);
        CHECK(native->clock.cost_units == interpreted->clock.cost_units);
      }
    }
  }
  auto m = ee({0x24021234, 0x4082e000, 0xbc100000, 0x4004e000, 0xbc140000,
               0xbc180000, 0x24030004, 0xc});
  auto out = runtime::execute_serial_ir(m);
  REQUIRE(out);
  CHECK(out->exit_code == 0);
  CHECK(out->cop0.tag_lo == 0);
  auto obj = reemotion::test::compile_object(m);
  REQUIRE(obj);
  auto p = aot::link_single_object(*obj);
  REQUIRE(p);
  auto native = runtime::execute_serial_package(*p);
  REQUIRE(native);
  CHECK(native->exit_code == 0);
  CHECK(native->cop0.tag_lo == 0);
  auto bad = ee({0xbc110000, 0x24030004, 0xc});
  CHECK_FALSE(runtime::execute_serial_ir(bad));
}
TEST_CASE("IOP opcode domain decodes independent literal encodings") {
  using O = iop::Opcode;
  for (auto [word, opcode] :
       {std::pair{0x001f17c0u, O::sll},    std::pair{0x001f17c2u, O::srl},
        std::pair{0x001f17c3u, O::sra},    std::pair{0x03e00008u, O::jr},
        std::pair{0x03e0f809u, O::jalr},   std::pair{0x00221821u, O::addu},
        std::pair{0x00221823u, O::subu},   std::pair{0x00221824u, O::bit_and},
        std::pair{0x00221825u, O::bit_or}, std::pair{0x00221826u, O::bit_xor},
        std::pair{0x0022182au, O::slt},    std::pair{0x0022182bu, O::sltu},
        std::pair{0x2422ffffu, O::addiu},  std::pair{0x30228000u, O::andi},
        std::pair{0x34228000u, O::ori},    std::pair{0x3c028000u, O::lui},
        std::pair{0x1022ffffu, O::beq},    std::pair{0x14220001u, O::bne},
        std::pair{0x08000004u, O::jump},   std::pair{0x0c000004u, O::jal},
        std::pair{0x8c22fffcu, O::lw},     std::pair{0xac22fffcu, O::sw}}) {
    auto d = iop::decode(word, 0x1000);
    REQUIRE(d);
    CHECK(d->opcode == opcode);
    CHECK(d->word == word);
    CHECK(d->pc == 0x1000);
  }
  auto shift = iop::decode(0x001f17c0, 0);
  REQUIRE(shift);
  CHECK(shift->rt == 31);
  CHECK(shift->rd == 2);
  CHECK(shift->immediate == 31);
  auto backward = iop::decode(0x1022ffff, 0x1000);
  auto wrapped = iop::decode(0x14220001, 0xfffffffc);
  auto jump = iop::decode(0x0c000004, 0x0ffffffc);
  REQUIRE(backward);
  REQUIRE(wrapped);
  REQUIRE(jump);
  CHECK(backward->target == 0x1000);
  CHECK(wrapped->target == 4);
  CHECK(jump->target == 0x10000010);
  auto imports = iop::decode(0x41e00000, 0);
  REQUIRE_FALSE(imports);
  CHECK(imports.error().message == "IOP import tables are unsupported");
  for (auto word : {0x002217c0u, 0x03e10008u, 0x00221861u, 0x3c228000u})
    CHECK_FALSE(iop::decode(word, 0));
}

TEST_CASE("IOP partition avoids a region transfer inside each instruction") {
  iop::Module source;
  constexpr unsigned words = 1000;
  source.image.resize(words * 4);
  source.regions.push_back({0, words * 4, words * 4, 5, 0});
  for (unsigned pc = 0; pc < words * 4; pc += 4)
    source.instructions.push_back({pc, 0, iop::Opcode::sll});
  llvm::LLVMContext context;
  auto raw = aot::detail::lower_iop_raw(source, context, {});
  REQUIRE(raw);
  REQUIRE(aot::detail::partition_guest_functions(**raw));
  CHECK_FALSE(llvm::verifyModule(**raw));
  unsigned entries{}, internal_transfers{}, regions{}, owner_calls{},
      tail_calls{};
  for (auto &function : **raw) {
    if (!function.getName().starts_with("reemotion_iop_m"))
      continue;
    const bool region = function.getName().contains("_region_");
    regions += region;
    CHECK(function.getCallingConv() ==
          (region ? llvm::CallingConv::PreserveNone : llvm::CallingConv::C));
    CHECK(function.arg_size() == (region ? 4 : 2));
    for (auto &block : function) {
      for (auto &instruction : block)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&instruction)) {
          auto *callee = call->getCalledFunction();
          REQUIRE(callee);
          if (callee->getName().starts_with("reemotion_iop_m") &&
              callee->getName().contains("_region_")) {
            CHECK(call->getCallingConv() == llvm::CallingConv::PreserveNone);
            if (region) {
              ++tail_calls;
              CHECK(call->isMustTailCall());
              CHECK(llvm::isa<llvm::ReturnInst>(call->getNextNode()));
              for (unsigned arg = 0; arg < 3; ++arg)
                CHECK(call->getArgOperand(arg) == function.getArg(arg));
            } else {
              ++owner_calls;
              CHECK(call->getTailCallKind() == llvm::CallInst::TCK_NoTail);
              CHECK(call->getArgOperand(0) == function.getArg(1)); // CPU
              CHECK(call->getArgOperand(1) == function.getArg(0)); // Machine
              // A tail call would invalidate the captured frame while a
              // private region still borrows it.
              CHECK(llvm::isa<llvm::AllocaInst>(call->getArgOperand(2)));
            }
          } else {
            CHECK(call->getCallingConv() == llvm::CallingConv::C);
            if (region &&
                callee->getName() == "reemotion_marker_iop_quota_v1") {
              CHECK(call->getArgOperand(0) == function.getArg(1));
              CHECK(call->getArgOperand(1) == function.getArg(0));
            }
          }
        }
      if (!block.getName().starts_with("pc_"))
        continue;
      ++entries;
      auto *branch = llvm::dyn_cast<llvm::BranchInst>(block.getTerminator());
      REQUIRE(branch);
      REQUIRE(branch->isConditional());
      // Count an outlined transfer on the nonzero-credit execution edge,
      // rather than the necessary quota-exit edge.
      for (auto &instruction : *branch->getSuccessor(1))
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&instruction))
          internal_transfers += call->isMustTailCall();
    }
  }
  CHECK(entries == words);
  CHECK(regions > 1);
  CHECK(internal_transfers <= regions);
  CHECK(owner_calls == 1);
  CHECK(tail_calls > 0);
}

TEST_CASE("IOP offline IRX round trips and packages verified native without "
          "executing it") {
  auto raw = read("REEMOTION_TEST_IOP_IRX");
  auto i = iop::read_irx(raw);
  REQUIRE_MESSAGE(i, (i ? "" : i.error().message));
  REQUIRE(i->instructions.size() == 8);
  CHECK(i->instructions[0].word == 0x24080004);
  CHECK(i->instructions[4].opcode == iop::Opcode::bne);
  CHECK(i->instructions[4].target == 8);
  CHECK(i->instructions[6].opcode == iop::Opcode::jr);
  {
    llvm::LLVMContext context;
    // CFG construction is the normal lowering, including default SSA mode.
    auto raw = aot::detail::lower_iop_raw(*i, context, {});
    REQUIRE(raw);
    auto *f = (*raw)->getFunction("reemotion_iop_m1_native_v1");
    REQUIRE(f);
    llvm::SwitchInst *entry{};
    llvm::CallBase *first{}, *slot{};
    unsigned admissions{}, compiled_steps{};
    for (auto &bb : *f) {
      if (auto *sw = llvm::dyn_cast<llvm::SwitchInst>(bb.getTerminator()))
        entry = sw;
      for (auto &instruction : bb)
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(&instruction))
          if (auto *callee = call->getCalledFunction()) {
            admissions +=
                callee->getName() == "reemotion_iop_native_state_valid_v1";
            if (callee->getName() != "reemotion_marker_iop_quota_v1")
              continue;
            ++compiled_steps;
            auto *word =
                llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(2));
            if (word && word->getZExtValue() == 0x24080004)
              first = call;
            if (word && word->isZero())
              slot = call;
          }
    }
    REQUIRE(entry);
    REQUIRE(first);
    REQUIRE(slot);
    CHECK(admissions == 1);
    CHECK(compiled_steps == 8);
    auto destination = [&](unsigned pc) -> llvm::BasicBlock * {
      for (auto item : entry->cases())
        if (item.getCaseValue()->getZExtValue() == pc)
          return item.getCaseSuccessor();
      return nullptr;
    };
    auto *first_ok = first->getParent()->getTerminator()->getSuccessor(0);
    CHECK(first_ok->getTerminator()->getSuccessor(1) == destination(4));
    auto *slot_ok = slot->getParent()->getTerminator()->getSuccessor(0);
    CHECK(slot_ok->getTerminator()->getSuccessor(0) == destination(8));
  }
  auto wire = iop::serialize(*i);
  REQUIRE(wire);
  auto restored = iop::parse(*wire);
  REQUIRE(restored);
  CHECK(iop::format(*restored) == iop::format(*i));
  auto invalid = raw;
  invalid[4] = std::byte{2};
  CHECK_FALSE(iop::read_irx(invalid));
  wire->back() ^= std::byte{1};
  CHECK_FALSE(iop::parse(*wire));
  CHECK_FALSE(iop::decode(0x0000000c, 0));
  CHECK_FALSE(iop::decode(0x20000000, 0));
  CHECK_FALSE(iop::decode(0x00220000, 0));
  CHECK_FALSE(iop::decode(0, 1));
  auto elf = aot::parse_ps2_elf(read("REEMOTION_TEST_ELF"));
  REQUIRE(elf);
  auto ee_module = ir::lift_elf(*elf);
  REQUIRE(ee_module);
  const auto dir = std::filesystem::path(std::getenv("REEMOTION_TEST_IOP_IRX"))
                       .parent_path();
  auto text = iop::format(*i);
  publish(dir / "minimal.iop.ir",
          std::as_bytes(std::span(text.data(), text.size())));
  auto valid_wire = iop::serialize(*i);
  REQUIRE(valid_wire);
  publish(dir / "minimal.iopir", *valid_wire);
  for (auto target : {aot::HostTarget::x86_64, aot::HostTarget::aarch64}) {
    const auto mode = aot::LlvmOptimization::o3;
    aot::LoweringOptions options;
    options.target = target;
    options.optimization = mode;
    auto ll = aot::lower_iop_to_llvm(*i, options);
    REQUIRE_MESSAGE(ll, (ll ? "" : ll.error().message));
    llvm::LLVMContext context;
    llvm::SMDiagnostic errors;
    auto parsed = llvm::parseAssemblyString(*ll, errors, context);
    REQUIRE(parsed);
    CHECK_FALSE(llvm::verifyModule(*parsed));
    // Constant IOP instruction words must specialize the shared C decoder.
    // An ABI attribute mismatch used to leave every instruction executing
    // through the generic decoder despite native-retirement accounting.
    for (const auto &function : *parsed)
      if (function.getName().starts_with("reemotion_iop_m"))
        for (const auto &block : function)
          for (const auto &instruction : block)
            if (const auto *call = llvm::dyn_cast<llvm::CallBase>(&instruction))
              if (const auto *callee = call->getCalledFunction()) {
                CHECK(callee->getName() != "reemotion_iop_execute_v1");
                CHECK(callee->getName() != "reemotion_iop_execute_word_v1");
                CHECK(callee->getName() != "reemotion_iop_execute_core_v1");
                CHECK(callee->getName() != "reemotion_iop_compiled_v1");
                CHECK(callee->getName() !=
                      "reemotion_iop_instruction_cycles_v1");
                CHECK(callee->getName() !=
                      "reemotion_iop_native_state_valid_v1");
              }
    const auto prefix =
        (target == aot::HostTarget::x86_64 ? "x86_64." : "aarch64.") +
        std::to_string(static_cast<unsigned>(mode));
    publish(dir / (prefix + ".ll"),
            std::as_bytes(std::span(ll->data(), ll->size())));
    auto obj =
        reemotion::test::compile_object(*ee_module, options, {}, {}, {&*i, 1});
    REQUIRE_MESSAGE(obj, (obj ? "" : obj.error().message));
    publish(dir / (prefix + ".o"), *obj);
    if (target == aot::HostTarget::aarch64)
      continue;
    auto package = aot::link_single_object(*obj);
    REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
    publish(dir / (prefix + ".host.elf"), *package);
    auto loaded = runtime::load_host_package(
        *package,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
         reemotion_ee_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
    REQUIRE(loaded->iop_modules().size() == 1);
    CHECK(loaded->iop_modules()[0].id == 1);
    CHECK(loaded->iop_modules()[0].entry == 0);
    CHECK_FALSE(loaded->iop_modules()[0].native_code.empty());
    auto image = iop::parse_image(loaded->iop_modules()[0].initialization);
    REQUIRE(image);
    CHECK(image->image == i->image);
    auto get = [&](std::size_t at, unsigned n) {
      std::uint64_t v = 0;
      for (unsigned k = 0; k < n; ++k)
        v |= std::uint64_t(std::to_integer<unsigned>((*package)[at + k]))
             << (8 * k);
      return v;
    };
    std::size_t manifest = 0;
    for (unsigned k = 0; k < 5; ++k)
      if (get(64 + k * 56, 4) == 4)
        manifest = get(get(64 + k * 56 + 8, 8) + 40, 8);
    REQUIRE(manifest);
    const auto directory = get(manifest + 208, 8);
    for (auto [at, value, n] :
         {std::tuple{manifest + 216, std::uint64_t{65}, 4u},
          std::tuple{manifest + 220, std::uint64_t{32}, 4u},
          std::tuple{std::size_t(directory), std::uint64_t{0}, 4u},
          std::tuple{std::size_t(directory + 4), std::uint64_t{4}, 4u},
          std::tuple{std::size_t(directory + 16), UINT64_MAX, 8u},
          std::tuple{std::size_t(directory + 24), get(directory + 8, 8), 8u},
          std::tuple{std::size_t(get(directory + 8, 8)), std::uint64_t{0},
                     4u}}) {
      auto corrupt = *package;
      for (unsigned k = 0; k < n; ++k)
        corrupt[at + k] = std::byte(value >> (8 * k));
      CHECK_FALSE(runtime::load_host_package(
          corrupt,
          {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
           reemotion_ee_clock_v2},
          reemotion::runtime::default_hle_exports()));
    }
  }
}

TEST_CASE("IOP seed uses 32-bit wrap, load delay and captured branch targets") {
  ReEmotionIopOfflineState s{};
  std::uint8_t ram[16]{0x78, 0x56, 0x34, 0x12};
  s.gpr[8] = 0xffffffff;
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x25080001, 0) == 0);
  CHECK(s.gpr[8] == 0);
  s.gpr[2] = 9;
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x8c020000, 4) == 0);
  CHECK(s.gpr[2] == 9);
  CHECK(s.load_pending == 1);
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x00401821, 8) == 0);
  CHECK(s.gpr[3] == 9);
  CHECK(s.gpr[2] == 0x12345678);
  s.gpr[31] = 64;
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x03e00008, 12) == 0);
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x241f0020, 16) == 0);
  CHECK(s.pc == 64);
  CHECK(s.gpr[31] == 32);
  CHECK(s.branch_pending == 0);
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x8c020000, 64) == 0);
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x24020007, 68) == 0);
  CHECK(s.gpr[2] == 7); // Following writeback wins over the delayed load.
  auto before = s;
  CHECK(reemotion_iop_step_v1(&s, ram, 16, 0xac02000f, 72) == 3);
  CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
  REQUIRE(reemotion_iop_step_v1(&s, ram, 16, 0x10000001, 72) == 0);
  before = s;
  CHECK(reemotion_iop_step_v1(&s, ram, 16, 0x10000001, 76) == 3);
  CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
}

TEST_CASE(
    "Multiple JR sites retain call continuations through shared dispatch") {
  auto m = ee({0x0c00040a, 0x24040001, 0x0c00040c, 0x24840001, 0x24030004, 0xc,
               0, 0, 0, 0, 0x03e00008, 0x24840002, 0x03e00008, 0x24840003});
  runtime::SerialOptions run;
  run.clock.pace = false;
  auto expected = runtime::execute_serial_ir(m);
  REQUIRE(expected);
  REQUIRE(expected->exit_code == 7);
  {
    const auto mode = aot::LlvmOptimization::o3;
    aot::LoweringOptions options;
    options.optimization = mode;
    auto object = reemotion::test::compile_object(m, options);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    run.engine = runtime::SerialEngine::automatic;
    auto actual = runtime::execute_serial_package(*package, run);
    REQUIRE(actual);
    CHECK(actual->exit_code == 7);
    CHECK(actual->clock.cost_units == expected->clock.cost_units);
    CHECK(actual->context.gpr[31] == expected->context.gpr[31]);
  }
}

TEST_CASE(
    "EE BUSCLK timers preserve fractional cost and reject unmodeled modes") {
  runtime::EeTimers timers;
  std::uint32_t value = 99;
  CHECK(timers.read(0x10001810, value) == 0);
  CHECK(value == 0);
  CHECK(timers.read(0x10001030, value) == 3);
  CHECK(value == 0);
  CHECK(timers.write(0x10001000, 0x12345678) == 0);
  CHECK(timers.read(0x10001000, value) == 0);
  CHECK(value == 0x5678);
  CHECK(timers.write(0x10001000, 0) == 0);
  CHECK(timers.write(0x10001010, 0x82) == 0);
  CHECK(timers.advance(4095) == 0);
  CHECK(timers.read(0x10001000, value) == 0);
  CHECK(value == 0);
  CHECK(timers.advance(4096) == 0);
  CHECK(timers.read(0x10001000, value) == 0);
  CHECK(value == 1);
  CHECK(timers.write(0x10001010, 0x86) == 3); // Gate enabled.
  CHECK(timers.write(0x10001010, 0x1000) == 3);
  CHECK(timers.read(0x10001010, value) == 0);
  CHECK(value == 0x82);
  CHECK(timers.write(0x10001010, 2) == 0);
  CHECK(timers.advance(8192) == 0);
  CHECK(timers.read(0x10001000, value) == 0);
  CHECK(value == 1);
  CHECK(timers.write(0x10001010, 0x81) == 0);
  CHECK(timers.advance(8447) == 0);
  CHECK(timers.read(0x10001000, value) == 0);
  CHECK(value == 1);
  CHECK(timers.advance(8448) == 0);
  CHECK(timers.read(0x10001000, value) == 0);
  CHECK(value == 2);
  CHECK(timers.write(0x10000030, 0x1234abcd) == 0);
  CHECK(timers.read(0x10000030, value) == 0);
  CHECK(value == 0xabcd);
  CHECK(timers.next_event() == 0);
}

TEST_CASE("EE H-SYNC timers share absolute edges across writes and stops") {
  runtime::EeTimers timers;
  std::uint32_t value;
  REQUIRE(timers.write(0x10001820, 3) == 0);
  REQUIRE(timers.write(0x10001810, 0x183) == 0);
  CHECK(timers.next_event() == 449840);
  CHECK(timers.advance(149946) == 0);
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 0);
  CHECK(timers.advance(149947) == 0);
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 1);
  CHECK(timers.advance(200000) == 0);
  REQUIRE(timers.write(0x10001800, 0) == 0);
  // COUNT resets only this counter. Its next three input edges are still
  // global edges2,3,4, not three newly phased horizontal periods.
  CHECK(timers.next_event() == 599786);
  REQUIRE(timers.write(0x10000810, 0x83) == 0);
  CHECK(timers.advance(299893) == 0);
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 1);
  REQUIRE(timers.read(0x10000800, value) == 0);
  CHECK(value == 1);
  REQUIRE(timers.write(0x10001810, 3) == 0);
  CHECK(timers.advance(449840) == 0);
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 1); // No count or catch-up while stopped.
  REQUIRE(timers.write(0x10001810, 0x183) == 0);
  CHECK(timers.next_event() == 749732);
  CHECK(timers.advance(599786) == 0);
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 2);
  CHECK(timers.advance(749732) == (1u << 12));
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 3);
  REQUIRE(timers.read(0x10000800, value) == 0);
  CHECK(value == 4);
  CHECK(timers.next_event() == 0);
  REQUIRE(timers.write(0x10001810, 0x583) == 0);
  REQUIRE(timers.write(0x10001800, 0xffff) == 0);
  REQUIRE(timers.write(0x10001810, 0x283) == 0);
  CHECK(timers.next_event() == 899679);
  CHECK(timers.advance(899678) == 0);
  CHECK(timers.advance(899679) == (1u << 12));
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 0);
}

TEST_CASE(
    "EE video clock changes preserve timer counts flags and BUSCLK phase") {
  runtime::EeTimers timers;
  REQUIRE(timers.write(0x10000010, 0x80) == 0);
  REQUIRE(timers.write(0x10001820, 2) == 0);
  REQUIRE(timers.write(0x10001810, 0x183) == 0);
  CHECK(timers.advance(200001) == 0);
  REQUIRE(timers.set_hsync({15625, 1}));
  CHECK(timers.next_event() == 350996);
  CHECK(timers.advance(350995) == 0);
  REQUIRE(timers.set_hsync({15625, 1})); // Same mode cannot shift an edge.
  CHECK(timers.next_event() == 350996);
  std::uint32_t value{};
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 1);
  CHECK(timers.advance(350996) == (1u << 12));
  REQUIRE(timers.read(0x10001800, value) == 0);
  CHECK(value == 2);
  REQUIRE(timers.read(0x10000000, value) == 0);
  CHECK(value == 21937);
  REQUIRE(timers.set_hsync({15750000, 1001}));
  REQUIRE(timers.read(0x10001810, value) == 0);
  CHECK(value == 0x583);
  CHECK(timers.next_event() == 0);
  CHECK_FALSE(timers.set_hsync({0, 1}));
  REQUIRE(timers.write(0x10001810, 0x583) == 0);
  REQUIRE(timers.write(0x10001820, 3) == 0);
  CHECK(timers.next_event() == 500943);
}
TEST_CASE(
    "EE cached H-SYNC edges preserve stopped gaps rate changes and BUSCLK") {
  runtime::EeTimers timers({15625, 1});
  auto word = [&](std::uint64_t address) {
    std::uint32_t value{};
    CHECK(timers.read(address, value) == 0);
    return value;
  };
  REQUIRE(timers.write(0x10000010, 0x80) == 0);
  REQUIRE(timers.write(0x10001820, 3) == 0);
  REQUIRE(timers.write(0x10001810, 0x183) == 0);
  CHECK(timers.next_event() == 452985);
  // Repeated observations inside one horizontal interval do not count an
  // edge early, and still advance the independent BUSCLK counter.
  for (std::uint64_t cost = 1; cost < 150995; cost += 997) {
    CHECK(timers.advance(cost) == 0);
    CHECK(word(0x10001800) == 0);
    CHECK(timers.next_event() == 452985);
  }
  CHECK(timers.advance(150995) == 0);
  CHECK(word(0x10001800) == 1);
  CHECK(word(0x10000000) == 9437);
  CHECK(timers.advance(250000) == 0);
  CHECK(word(0x10001800) == 1);
  CHECK(word(0x10000000) == 15625);
  REQUIRE(timers.write(0x10001810, 3) == 0); // All external timers stop.
  CHECK(timers.advance(600000) == 0);
  CHECK(word(0x10001800) == 1);
  CHECK(word(0x10000000) == 37500);
  REQUIRE(timers.write(0x10001810, 0x183) == 0);
  CHECK(timers.next_event() == 754975);
  CHECK(timers.advance(603979) == 0);
  CHECK(word(0x10001800) == 1);
  CHECK(timers.advance(603980) == 0);
  CHECK(word(0x10001800) == 2);
  CHECK(timers.advance(650000) == 0);
  CHECK(word(0x10000000) == 40625);
  REQUIRE(timers.set_hsync({15750000, 1001}));
  CHECK(timers.next_event() == 799947);
  CHECK(timers.advance(799946) == 0);
  CHECK(word(0x10001800) == 2);
  REQUIRE(timers.set_hsync({15750000, 1001})); // Same rate keeps the phase.
  CHECK(timers.advance(799947) == (1u << 12));
  CHECK(word(0x10001800) == 3);
  CHECK(word(0x10000000) == 49996);
  CHECK(timers.next_event() == 0);
}

TEST_CASE(
    "EE timer prescalers and external edges remain valid at maximum cost") {
  for (std::uint32_t mode : {0x80u, 0x81u, 0x82u}) {
    runtime::EeTimers timer;
    REQUIRE(timer.write(0x10000010, mode) == 0);
    CHECK(timer.advance(1) == 0);
    CHECK(timer.advance(UINT64_MAX - 1) == 0);
    CHECK(timer.advance(UINT64_MAX) == 0);
    std::uint32_t value{};
    REQUIRE(timer.read(0x10000000, value) == 0);
    CHECK(value == 0xffff);
  }
  runtime::EeTimers timer({1, UINT32_MAX});
  REQUIRE(timer.write(0x10001820, 2) == 0);
  REQUIRE(timer.write(0x10001810, 0x183) == 0);
  CHECK(timer.advance(UINT64_MAX - 1) == 0);
  CHECK(timer.next_event() == 0); // The second edge has no representable cost.
  CHECK(timer.advance(UINT64_MAX) == 0);
  CHECK(timer.advance(UINT64_MAX) == 0);
  std::uint32_t value{};
  REQUIRE(timer.read(0x10001800, value) == 0);
  CHECK(value == 1);
}

TEST_CASE(
    "EE timer observation and HOLD writes preserve absolute IRQ deadlines") {
  runtime::EeTimers timers;
  std::uint32_t value{};
  REQUIRE(timers.write(0x10000020, 10) == 0);
  REQUIRE(timers.write(0x10000010, 0x180) == 0);
  CHECK(timers.next_event() == 160);
  CHECK(timers.advance(79) == 0);
  REQUIRE(timers.read(0x10000000, value) == 0);
  CHECK(value == 4);
  REQUIRE(timers.write(0x10000030, 1234) == 0);
  REQUIRE(timers.read(0x10000030, value) == 0);
  CHECK(value == 1234);
  CHECK(timers.next_event(1) == 160);
  CHECK(timers.next_event(14) == 0);
  CHECK(timers.advance(159) == 0);
  REQUIRE(timers.read(0x10000000, value) == 0);
  CHECK(value == 9);
  CHECK(timers.advance(160) == (1u << 9));
  CHECK(timers.next_event() == 0);
  // Flags stay latched while counts keep advancing without another IRQ.
  CHECK(timers.advance(2000000) == 0);
  REQUIRE(timers.read(0x10000000, value) == 0);
  CHECK(value == 59464);
  REQUIRE(timers.read(0x10000010, value) == 0);
  CHECK(value == 0x580);
  REQUIRE(timers.write(0x10000010, 0x580) == 0);
  CHECK(timers.next_event() == 2097312);
  auto copied = timers;
  CHECK(copied.advance(2097312) == (1u << 9));
  CHECK(timers.advance(2097311) == 0);
  CHECK(timers.next_event() == 2097312);
  CHECK(timers.advance(2097312) == (1u << 9));
}

TEST_CASE("EE timer results do not depend on device observation partitions") {
  runtime::EeTimers whole, split;
  std::uint64_t now{};
  std::uint32_t random = 0x7198a361;
  auto next = [&] {
    random ^= random << 13;
    random ^= random >> 17;
    random ^= random << 5;
    return random;
  };
  for (unsigned step = 0; step < 512; ++step) {
    CAPTURE(step);
    const auto end = now + 1 + next() % 2000000;
    const auto expected = whole.advance(end);
    std::uint32_t actual{};
    while (now < end) {
      now = std::min(end, now + 1 + next() % 150000);
      actual |= split.advance(now);
    }
    CHECK(actual == expected);
    const auto index = next() % 4;
    const auto address = 0x10000000u + 0x800u * index;
    const auto value = next();
    const auto offset = step % 4 == 3 && index < 2 ? 0x30u
                        : step % 3 == 0            ? 0x10u
                        : step % 3 == 1            ? 0x20u
                                                   : 0u;
    const auto data = offset == 0x10 ? value & 0xfc3u : value;
    REQUIRE(whole.write(address + offset, data) == 0);
    REQUIRE(split.write(address + offset, data) == 0);
    if (step % 13 == 0) {
      const runtime::EeHsyncClock rate =
          step % 2 ? runtime::EeHsyncClock{15625, 1} : runtime::EeHsyncClock{};
      REQUIRE(whole.set_hsync(rate));
      REQUIRE(split.set_hsync(rate));
    }
    for (unsigned timer = 0; timer < 4; ++timer)
      for (auto reg : {0u, 0x10u, 0x20u, 0x30u}) {
        if (reg == 0x30 && timer >= 2)
          continue;
        std::uint32_t a{}, b{};
        REQUIRE(whole.read(0x10000000u + 0x800u * timer + reg, a) == 0);
        REQUIRE(split.read(0x10000000u + 0x800u * timer + reg, b) == 0);
        CHECK(a == b);
      }
    for (unsigned mask = 0; mask < 16; ++mask)
      CHECK(whole.next_event(mask) == split.next_event(mask));
  }
}

TEST_CASE("EE H-SYNC compare deadlines and flag rearming feed idle selection") {
  for (const auto hsync :
       {runtime::EeHsyncClock{}, runtime::EeHsyncClock{15625, 1}}) {
    CAPTURE(hsync.numerator);
    CAPTURE(hsync.denominator);
    ReEmotionMemoryViewV1 view{};
    runtime::EeDevices device(view, {}, 60, 1, hsync);
    REQUIRE(device.write(0x10001820, 4, 3) == 0);
    REQUIRE(device.write(0x10001810, 4, 0x1c3) == 0);
    const auto first = hsync.denominator == 1 ? 452985u : 449840u;
    const auto second = hsync.denominator == 1 ? 905970u : 899679u;
    CHECK(device.next_event() == first);
    CHECK(device.next_interrupt_event(1u << 12) == 0);
    REQUIRE(device.write(0x1000f010, 4, 1u << 12) == 0);
    CHECK(device.next_interrupt_event(1u << 11) == 0);
    CHECK(device.next_interrupt_event(1u << 12) == first);
    REQUIRE(device.advance(first - 1));
    CHECK_FALSE(device.interrupt_pending());
    REQUIRE(device.advance(first));
    CHECK(device.interrupt_pending());
    CHECK(device_word(device, 0x10001800) == 0);
    CHECK(device_word(device, 0x10001810) == 0x5c3);
    REQUIRE(device.write(0x1000f000, 4, 1u << 12) == 0);
    CHECK(device.next_interrupt_event(1u << 12) == 0);
    REQUIRE(device.write(0x10001810, 4, 0x5c3) == 0);
    CHECK(device.next_interrupt_event(1u << 12) == second);
    REQUIRE(device.advance(second));
    CHECK(device.interrupt_pending());
    CHECK(device_word(device, 0x10001800) == 0);
  }
}

TEST_CASE("EE H-SYNC rational time folds safely without partition drift") {
  for (const auto hsync :
       {runtime::EeHsyncClock{}, runtime::EeHsyncClock{15625, 1}}) {
    runtime::EeTimers whole(hsync), split(hsync);
    REQUIRE(whole.write(0x10001810, 0x83) == 0);
    REQUIRE(split.write(0x10001810, 0x83) == 0);
    // Literal one-second counts, followed by1001 seconds: no repeated
    // integer-period approximation may accumulate an extra/missing edge.
    const auto expected_second = hsync.denominator == 1 ? 15625u : 15734u;
    const auto expected_long = hsync.denominator == 1 ? 43057u : 21360u;
    constexpr auto second = 2359296000ULL;
    std::uint32_t value;
    CHECK(whole.advance(second) == 0);
    REQUIRE(whole.read(0x10001800, value) == 0);
    CHECK(value == expected_second);
    CHECK(whole.advance(second * 1001) == 0);
    REQUIRE(whole.read(0x10001800, value) == 0);
    CHECK(value == expected_long);
    for (std::uint64_t part = 1; part <= 1001; ++part)
      CHECK(split.advance(second * part) == 0);
    std::uint32_t split_value;
    REQUIRE(split.read(0x10001800, split_value) == 0);
    CHECK(split_value == value);
    CHECK(whole.advance(UINT64_MAX) == 0);
    CHECK(split.advance(UINT64_MAX) == 0);
    REQUIRE(whole.read(0x10001800, value) == 0);
    REQUIRE(split.read(0x10001800, split_value) == 0);
    CHECK(split_value == value);
    REQUIRE(whole.write(0x10001800, 0) == 0);
    REQUIRE(whole.write(0x10001820, 1) == 0);
    REQUIRE(whole.write(0x10001810, 0x183) == 0);
    CHECK(whole.next_event() == 0); // Next edge is beyond UINT64_MAX cost.
  }
  for (const auto bad :
       {runtime::EeHsyncClock{0, 1}, runtime::EeHsyncClock{1, 0},
        runtime::EeHsyncClock{UINT32_MAX, 1}}) {
    CHECK_FALSE(bad.valid());
    runtime::EeTimers timer(bad);
    REQUIRE(timer.write(0x10001810, 0x80) == 0);
    CHECK(timer.write(0x10001810, 0x83) == 3);
    std::uint32_t mode;
    REQUIRE(timer.read(0x10001810, mode) == 0);
    CHECK(mode == 0x80);
    CHECK(timer.advance(16) == 0);
  }
  runtime::EeTimers slow({1, UINT32_MAX});
  REQUIRE(slow.write(0x10001820, 2) == 0);
  REQUIRE(slow.write(0x10001810, 0x183) == 0);
  CHECK(slow.next_event() == 0);
  CHECK(slow.advance(UINT64_MAX) == 0);
  std::uint32_t count;
  REQUIRE(slow.read(0x10001800, count) == 0);
  CHECK(count == 1);
}
TEST_CASE(
    "EE timer interrupts latch once and MODE acknowledgements rearm them") {
  ReEmotionMemoryViewV1 view{};
  runtime::EeDevices dev(view);
  unsigned __int128 value = 0;
  REQUIRE(dev.write(0x10001020, 4, 3) == 0);
  REQUIRE(dev.write(0x10001010, 4, 0x1c0) == 0);
  CHECK(dev.next_event() == 48);
  CHECK(dev.interrupt_lines() == 0);
  CHECK(dev.advance(47));
  REQUIRE(dev.read(0x10001000, 4, value) == 0);
  CHECK(value == 2);
  CHECK(dev.advance(48));
  REQUIRE(dev.read(0x10001000, 4, value) == 0);
  CHECK(value == 0);
  REQUIRE(dev.read(0x10001010, 4, value) == 0);
  CHECK(value == 0x5c0);
  REQUIRE(dev.read(0x1000f000, 4, value) == 0);
  CHECK(value == (1u << 11));
  CHECK_FALSE(dev.interrupt_pending());
  REQUIRE(dev.write(0x1000f010, 4, 1u << 11) == 0);
  CHECK(dev.interrupt_pending());
  CHECK(dev.interrupt_lines() == 0x400);
  REQUIRE(dev.write(0x1000f000, 4, 1u << 11) == 0);
  CHECK(dev.advance(96));
  CHECK_FALSE(dev.interrupt_pending());
  CHECK(dev.interrupt_lines() == 0);
  REQUIRE(dev.write(0x10001010, 4, 0x5c0) == 0);
  CHECK(dev.next_event() == 144);
  CHECK(dev.advance(144));
  CHECK(dev.interrupt_pending());
  REQUIRE(dev.write(0x10001000, 4, 0xfffe) == 0);
  REQUIRE(dev.write(0x10001010, 4, 0xe80) == 0);
  CHECK(dev.next_event() == 176);
  CHECK(dev.advance(176));
  REQUIRE(dev.read(0x10001000, 4, value) == 0);
  CHECK(value == 0);
  REQUIRE(dev.read(0x10001010, 4, value) == 0);
  CHECK(value == 0xa80);
  CHECK(dev.read(0x10001000, 1, value) == 3);
  CHECK(dev.write(0x10001010, 4, 0x287) == 3);
  REQUIRE(dev.read(0x10001010, 4, value) == 0);
  CHECK(value == 0xa80);
}
TEST_CASE("EE timer folding handles multiple wraps and zero-return periods") {
  runtime::EeTimers timers;
  std::uint32_t value;
  REQUIRE(timers.write(0x10000020, 3) == 0);
  REQUIRE(timers.write(0x10000010, 0x3c0) == 0);
  CHECK(timers.advance(16 * 1000000ULL) == (1u << 9));
  REQUIRE(timers.read(0x10000000, value) == 0);
  CHECK(value == 1);
  REQUIRE(timers.read(0x10000010, value) == 0);
  CHECK(value == 0x7c0); // Zero-return prevents overflow.
  REQUIRE(timers.write(0x10000810, 0x380) == 0);
  CHECK(timers.advance(16 * 2000000ULL) == (1u << 10));
  REQUIRE(timers.read(0x10000800, value) == 0);
  CHECK(value == (1000000u & 0xffff));
  REQUIRE(timers.read(0x10000810, value) == 0);
  CHECK(value == 0xf80); // Compare-zero and overflow meet at the wrap.
  CHECK(timers.advance(UINT64_MAX) == 0);
  CHECK(timers.next_event() == 0);
}

TEST_CASE(
    "EE native and interpreter Timer reads observe accepted block costs") {
  // Five setup instructions cost50 fp8 units, then twenty ADDIU/BNE/slot
  // groups cost29 each (9 + 11 + 9). BUSCLK gives floor(630/16).
  auto m = ee({0x3c081000, 0x35081010, 0x34090080, 0xad090000, 0x240a0014,
               0x254affff, 0x1540fffe, 0, 0x8d0bfff0, 0x00002025, 0x24030004,
               0x0000000c});
  auto canonical = runtime::execute_serial_ir(m);
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  CHECK(std::uint64_t(canonical->context.gpr[11]) == 39);
  auto object = reemotion::test::compile_object(m, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto bytes = aot::link_single_object(*object);
  REQUIRE(bytes);
  for (auto engine :
       {runtime::SerialEngine::automatic, runtime::SerialEngine::interpreter}) {
    runtime::SerialOptions options;
    options.engine = engine;
    auto result = runtime::execute_serial_package(*bytes, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(std::uint64_t(result->context.gpr[11]) == 39);
    CHECK(result->clock.cost_units == canonical->clock.cost_units);
    CHECK(result->used_interpreter ==
          (engine == runtime::SerialEngine::interpreter));
  }
}

TEST_CASE("EE H-SYNC startup bindings agree in native and both interpreters") {
  // 50 setup units +15512*(9+11+9) =449898 units: just past NTSC edge3,
  // before PAL edge3. These are original guest costs, not host loop timing.
  auto m = ee({0x3c081000, 0x35081810, 0x34090083, 0xad090000, 0x240a3c98,
               0x254affff, 0x1540fffe, 0, 0x8d0bfff0, 0x00002025, 0x24030004,
               0x0000000c});
  auto object = reemotion::test::compile_object(m, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto bytes = aot::link_single_object(*object);
  REQUIRE(bytes);
  for (const auto hsync :
       {runtime::EeHsyncClock{}, runtime::EeHsyncClock{15625, 1}}) {
    auto canonical = runtime::execute_serial_ir(
        m, {1000000}, interpreter::Cop1Access::unknown,
        interpreter::Cop2Access::unknown, {}, hsync);
    REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
    const auto expected = hsync.denominator == 1 ? 2u : 3u;
    CHECK(canonical->context.gpr[11] == expected);
    for (auto engine : {runtime::SerialEngine::automatic,
                        runtime::SerialEngine::interpreter}) {
      runtime::SerialOptions options;
      options.engine = engine;
      options.hsync = hsync;
      auto result = runtime::execute_serial_package(*bytes, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(result->context.gpr[11] == expected);
      CHECK(result->clock.cost_units == canonical->clock.cost_units);
      CHECK(result->used_interpreter ==
            (engine == runtime::SerialEngine::interpreter));
    }
  }
  runtime::SerialOptions invalid;
  invalid.hsync = {0, 1};
  auto rejected = runtime::execute_serial_package(*bytes, invalid);
  REQUIRE_FALSE(rejected);
  CHECK(rejected.error().kind == runtime::SerialErrorKind::unsupported);
  CHECK(rejected.error().message.find("H-SYNC") != std::string::npos);
  auto rejected_ir =
      runtime::execute_serial_ir(m, {}, interpreter::Cop1Access::unknown,
                                 interpreter::Cop2Access::unknown, {}, {1, 0});
  REQUIRE_FALSE(rejected_ir);
  CHECK(rejected_ir.error().kind == runtime::SerialErrorKind::unsupported);
}

TEST_CASE("Initialized code-pointer tables select native internal targets") {
  for (bool replace : {false, true}) {
    ir::SourceImage image;
    image.bytes.resize(0x70);
    auto put = [&](unsigned at, std::uint32_t word) {
      for (unsigned i = 0; i < 4; ++i)
        image.bytes[at + i] = std::byte(word >> (8 * i));
    };
    put(0, 0x34043000); // ORI r4,r0,table
    put(4, 0x34051034);
    put(8, replace ? 0xac850000 : 0); // Runtime table mutation remains visible.
    put(12, 0x8c850000);
    put(16, 0x00a00008);
    put(20, 0x24060007); // Indirect slot must commit exactly once.
    put(0x30, 0x24c60001);
    put(0x34, 0x00c02025);
    put(0x38, 0x24030004);
    put(0x3c, 0x0000000c);
    put(0x50, 0x1030);
    put(0x54, 0x1034);
    put(0x58, 0x1030); // Deduplicate identical candidates.
    put(0x5c, 0x1031); // Misalignment and non-code values are not candidates.
    put(0x60, 0x3000);
    put(0x64, 0x1050);
    image.regions.push_back({0x1000, 0x50, 0, 0x50, 7, 4, 0x1000});
    image.regions.push_back({0x3000, 0x20, 0x50, 0x20, 6, 4, 0x3000});
    const ir::CodeRange range{0x1000, 0x50};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    auto canonical = runtime::execute_serial_ir(*source);
    REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
    if (!canonical)
      return;
    {
      const auto mode = aot::LlvmOptimization::o3;
      auto text = aot::lower_module_to_llvm(*source, {mode});
      REQUIRE(text);
      llvm::LLVMContext context;
      llvm::SMDiagnostic diagnostic;
      auto module = llvm::parseAssemblyString(*text, diagnostic, context);
      REQUIRE(module);
      CHECK_FALSE(llvm::verifyModule(*module));
      auto *targets = module->getNamedMetadata("reemotion.indirect.targets");
      REQUIRE(targets);
      CHECK(targets->getNumOperands() == 2);
      auto object = reemotion::test::compile_object(*source, {mode});
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      if (!object)
        return;
      auto bytes = aot::link_single_object(*object);
      REQUIRE(bytes);
      runtime::SerialOptions options;
      options.engine = runtime::SerialEngine::automatic;
      auto native = runtime::execute_serial_package(*bytes, options);
      REQUIRE_MESSAGE(native, (native ? "" : native.error().message));
      CHECK_FALSE(native->used_interpreter);
      CHECK(native->exit_code == (replace ? 7 : 8));
      CHECK(native->exit_code == canonical->exit_code);
      CHECK(native->clock.cost_units == canonical->clock.cost_units);
      CHECK(std::memcmp(native->context.gpr, canonical->context.gpr,
                        sizeof(native->context.gpr)) == 0);
    }
  }
}

TEST_CASE("Address hints never override a callee-updated indirect target") {
  ir::SourceImage image;
  image.bytes.resize(0xa8);
  auto put = [&](unsigned at, std::uint32_t word) {
    for (unsigned i = 0; i < 4; ++i)
      image.bytes[at + i] = std::byte(word >> (8 * i));
  };
  put(0, 0x3c160010);  // lui r22,0x10: a syntactic address base
  put(4, 0x0c040020);  // jal 0x100080
  put(12, 0x26c50040); // addiu r5,r22,0x40: hint says 0x100040
  put(16, 0x00a00008); // jr r5: actual target is 0x100060
  put(20, 0x24c60001); // exactly-once delay-slot effect
  put(0x40, 0x2404002a);
  put(0x44, 0x24030004);
  put(0x48, 0x0000000c);
  put(0x60, 0x24040018);
  put(0x64, 0x24030004);
  put(0x68, 0x0000000c);
  put(0x80, 0x34083000);
  put(0x84, 0x8d160000); // callee replaces r22 with current guest data
  put(0x88, 0x03e00008);
  put(0xa0, 0x100020);
  put(0xa4, 0x100060); // independent table candidate for the actual destination
  image.regions.push_back({0x100000, 0xa0, 0, 0xa0, 7, 4, 0x100000});
  image.regions.push_back({0x3000, 8, 0xa0, 8, 6, 4, 0x3000});
  const ir::CodeRange range{0x100000, 0xa0};
  auto source = ir::lift_image(std::move(image), 0x100000, {&range, 1});
  REQUIRE(source);
  auto canonical = runtime::execute_serial_ir(*source);
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  CHECK(canonical->exit_code == 24);
  CHECK(canonical->context.gpr[6] == 1);
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(*source, {mode});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    runtime::SerialOptions options;
    options.engine = runtime::SerialEngine::automatic;
    auto native = runtime::execute_serial_package(*package, options);
    REQUIRE_MESSAGE(native, (native ? "" : native.error().message));
    CHECK_FALSE(native->used_interpreter);
    CHECK(native->exit_code == canonical->exit_code);
    CHECK(native->clock.cost_units == canonical->clock.cost_units);
    CHECK(std::memcmp(native->context.gpr, canonical->context.gpr,
                      sizeof(native->context.gpr)) == 0);
  }
}

TEST_CASE("IOP native CFG keeps RAM execution and hands MMIO or source writes "
          "to owner") {
  const auto original = read("REEMOTION_TEST_IOP_IRX");
  auto decoded = iop::read_irx(original);
  REQUIRE(decoded);
  REQUIRE(decoded->regions.size() == 1);
  const auto &region = decoded->regions.front();
  REQUIRE(region.initialized == 32);
  auto pattern =
      std::span(decoded->image).subspan(region.offset, region.initialized);
  auto location = std::search(original.begin(), original.end(), pattern.begin(),
                              pattern.end());
  REQUIRE(location != original.end());
  const auto offset = std::size_t(location - original.begin());
  struct Memory {
    std::vector<std::byte> bytes =
        std::vector<std::byte>(iop::ram_bytes, std::byte{0xaa});
    unsigned writes{}, reject{}, mmio_reads{}, read_reject{};
    static unsigned read(void *owner, unsigned address, unsigned width,
                         unsigned *value) {
      auto &m = *static_cast<Memory *>(owner);
      if (m.read_reject)
        return m.read_reject;
      if (address >= 0x80000000 && address < 0xc0000000)
        address &= 0x1fffffff;
      if (address == 0x1f801800 && width == 4) {
        ++m.mmio_reads;
        *value = 0x24681357;
        return 0;
      }
      if (address > m.bytes.size() || width > m.bytes.size() - address)
        return 3;
      *value = 0;
      for (unsigned n = 0; n < width; ++n)
        *value |= std::to_integer<unsigned>(m.bytes[address + n]) << (8 * n);
      return 0;
    }
    static unsigned write(void *owner, unsigned address, unsigned width,
                          unsigned value) {
      auto &m = *static_cast<Memory *>(owner);
      if (m.reject)
        return m.reject;
      if (address >= 0x80000000 && address < 0xc0000000)
        address &= 0x1fffffff;
      if (address == 0x1f801800) {
        ++m.writes;
        return 0;
      }
      if (address > m.bytes.size() || width > m.bytes.size() - address)
        return 3;
      for (unsigned n = 0; n < width; ++n)
        m.bytes[address + n] = std::byte(value >> (8 * n));
      ++m.writes;
      return 0;
    }
  };
  auto compile = [](const iop::Module &source) {
    const aot::LoweringOptions options{aot::LlvmOptimization::o3};
    auto object = reemotion::test::compile_object(ee({0x24020001}), options, {},
                                                  {}, {&source, 1});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto linked = aot::link_single_object(*object);
    REQUIRE(linked);
    auto loaded = runtime::load_host_package(*linked,
                                             {reemotion_mmio_read_v1,
                                              reemotion_mmio_write_v1,
                                              reemotion_ee_clock_v2},
                                             runtime::default_hle_exports());
    REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
    REQUIRE(loaded->iop_modules().size() == 1);
    return std::move(*loaded);
  };
  for (auto [store, expected] : {std::pair{0xa0850000u, 0xaaaaaa78u},
                                 std::pair{0xa4850000u, 0xaaaa5678u},
                                 std::pair{0xac850000u, 0x12345678u},
                                 std::pair{0xa8850000u, 0xaaaaaa12u},
                                 std::pair{0xb8850000u, 0x12345678u}}) {
    CAPTURE(store);
    auto bytes = original;
    const std::array<unsigned, 8> program{store, 0x24020007, 0x03e00008, 0,
                                          0,     0,          0,          0};
    for (unsigned n = 0; n < program.size(); ++n)
      for (unsigned j = 0; j < 4; ++j)
        bytes[offset + n * 4 + j] = std::byte(program[n] >> (j * 8));
    auto source = iop::read_irx(bytes);
    auto image = iop::parse_irx(bytes);
    REQUIRE(source);
    REQUIRE(image);
    auto loaded = compile(*source);
    auto native = loaded.iop_modules().front().native_entry;
    REQUIRE(native);
    // The mock module has extra writable storage after its executable words.
    // It must not be confused with a source dependency, nor with MMIO.
    for (unsigned address : {0x800u, 0xffcu, 0x1080u, 0x2000u, 0x80002000u,
                             0xa0002000u, 0x1008u, 0x1f801800u}) {
      CAPTURE(address);
      Memory memory;
      REQUIRE(iop::install_irx(*image, memory.bytes, 0x1000));
      ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                    sizeof(ReEmotionIopMachineV1),
                                    &memory,
                                    Memory::read,
                                    Memory::write,
                                    0x1000,
                                    0x100,
                                    8,
                                    0,
                                    0};
      ReEmotionIopCpuV1 cpu{};
      cpu.pc = 0x1000;
      cpu.gpr[4] = address;
      cpu.gpr[5] = 0x12345678;
      cpu.gpr[31] = 0x4000;
      // In both directions the store address is the value BEFORE load-delay
      // completion. Deciding from gpr[4] after execution would be incorrect.
      cpu.load_pending = 1;
      cpu.load_reg = 4;
      cpu.load_value = address == 0x1008 ? 0x2000 : 0x1008;
      if (address == 0x1f801800 &&
          (store == 0xa8850000 || store == 0xb8850000)) {
        CHECK(native(&machine, &cpu) ==
              3); // Merged MMIO stores are unsupported.
        CHECK(memory.writes == 0);
        CHECK(machine.retired == 0);
        CHECK(cpu.pc == 0x1000);
        CHECK(cpu.load_pending == 1);
        continue;
      }
      unsigned before{};
      if (address != 0x1f801800)
        REQUIRE(Memory::read(&memory, address, 4, &before) == 0);
      CHECK(native(&machine, &cpu) == 1);
      CHECK(memory.writes == 1);
      const bool handoff = address == 0x1008 || address == 0x1f801800;
      CHECK(machine.retired == (handoff ? 1 : 4));
      CHECK(cpu.retired == machine.retired);
      CHECK(machine.remaining == 8 - machine.retired);
      CHECK(cpu.pc == (handoff ? 0x1004 : 0x4000));
      CHECK(cpu.gpr[2] == (handoff ? 0 : 7));
      CHECK(cpu.gpr[4] == (address == 0x1008 ? 0x2000 : 0x1008));
      if (address != 0x1f801800) {
        unsigned value{};
        REQUIRE(Memory::read(&memory, address, 4, &value) == 0);
        const unsigned literal =
            store == 0xa0850000   ? (before & 0xffffff00) | 0x78
            : store == 0xa4850000 ? (before & 0xffff0000) | 0x5678
            : store == 0xa8850000 ? (before & 0xffffff00) | 0x12
                                  : expected;
        CHECK(value == literal);
      }
    }
    for (unsigned reject : {0u, 3u}) {
      Memory memory;
      memory.reject = reject;
      ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                    sizeof(ReEmotionIopMachineV1),
                                    &memory,
                                    Memory::read,
                                    Memory::write,
                                    0x1000,
                                    0x100,
                                    1,
                                    0,
                                    0};
      ReEmotionIopCpuV1 cpu{};
      cpu.pc = 0x1000;
      cpu.gpr[4] = 0x2000;
      cpu.gpr[5] = 0x12345678;
      // A store in an already pending delay slot commits its captured target
      // once, and a failed callback leaves that slot and quota uncommitted.
      cpu.branch_pending = 1;
      cpu.branch_pc = 0xffc;
      cpu.branch_target = 0x4000;
      CHECK(native(&machine, &cpu) == reject);
      CHECK(cpu.pc == (reject ? 0x1000 : 0x4000));
      CHECK(cpu.branch_pending == (reject ? 1 : 0));
      CHECK(machine.retired == (reject ? 0 : 1));
      CHECK(machine.remaining == (reject ? 1 : 0));
      CHECK(memory.writes == (reject ? 0 : 1));
    }
    if (store == 0xac850000) {
      // Reuse this controlled ELF's relocation section for HI16 at an unused
      // LUI and LO16 at the executed store. The actual displacement includes
      // the installation base; using the original word would reverse both
      // admission decisions below.
      auto get = [&](unsigned at) {
        unsigned value{};
        for (unsigned n = 0; n < 4; ++n)
          value |= std::to_integer<unsigned>(bytes[at + n]) << (8 * n);
        return value;
      };
      auto put = [&](unsigned at, unsigned value) {
        for (unsigned n = 0; n < 4; ++n)
          bytes[at + n] = std::byte(value >> (8 * n));
      };
      const auto table = get(32);
      REQUIRE(table + 6 * 40 <= bytes.size());
      REQUIRE(get(table + 5 * 40 + 4) == 9);
      put(offset + 16, 0x3c040000);
      const unsigned relocations = (bytes.size() + 3) & ~3u;
      bytes.resize(relocations + 16);
      put(relocations, 16);
      put(relocations + 4, 5);
      put(relocations + 8, 0);
      put(relocations + 12, 6);
      put(table + 5 * 40 + 16, relocations);
      put(table + 5 * 40 + 20, 16);
      put(table + 5 * 40 + 28, 1); // .text, rather than the skipped .iopmod.
      source = iop::read_irx(bytes);
      image = iop::parse_irx(bytes);
      REQUIRE(source);
      REQUIRE(image);
      REQUIRE(image->relocations.size() == 2);
      auto relocated = compile(*source);
      for (unsigned a : {0u, 0x1000u}) {
        CAPTURE(a);
        Memory memory;
        REQUIRE(iop::install_irx(*image, memory.bytes, 0x1000));
        ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                      sizeof(ReEmotionIopMachineV1),
                                      &memory,
                                      Memory::read,
                                      Memory::write,
                                      0x1000,
                                      0x100,
                                      8,
                                      0,
                                      0};
        ReEmotionIopCpuV1 cpu{};
        cpu.pc = 0x1000;
        cpu.gpr[4] = a;
        cpu.gpr[5] = 0x12345678;
        cpu.gpr[31] = 0x4000;
        CHECK(relocated.iop_modules().front().native_entry(&machine, &cpu) ==
              1);
        CHECK(machine.retired == (a ? 4 : 1));
        CHECK(cpu.gpr[2] == (a ? 7 : 0));
        unsigned written{};
        REQUIRE(Memory::read(&memory, a + 0x1000, 4, &written) == 0);
        CHECK(written == 0x12345678);
      }
      aot::LoweringOptions cross{aot::LlvmOptimization::o3};
      cross.target = aot::HostTarget::aarch64;
      REQUIRE(reemotion::test::compile_object(ee({0x24020001}), cross, {}, {},
                                              {&*source, 1}));
    }
  }
  // RAM loads stay in native execution. A successful MMIO load commits its
  // delayed result then hands back before the following guest instruction.
  auto bytes = original;
  const std::array<unsigned, 8> loads{0x8c820000, 0x24030007, 0x03e00008, 0,
                                      0,          0,          0,          0};
  for (unsigned n = 0; n < loads.size(); ++n)
    for (unsigned j = 0; j < 4; ++j)
      bytes[offset + n * 4 + j] = std::byte(loads[n] >> (8 * j));
  auto source = iop::read_irx(bytes);
  REQUIRE(source);
  auto loaded = compile(*source);
  auto native = loaded.iop_modules().front().native_entry;
  REQUIRE(native);
  for (unsigned address : {0x2000u, 0x80002000u, 0xa0002000u, 0x1f801800u}) {
    CAPTURE(address);
    Memory memory;
    ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                  sizeof(machine),
                                  &memory,
                                  Memory::read,
                                  Memory::write,
                                  0x1000,
                                  0x100,
                                  8,
                                  0,
                                  0};
    ReEmotionIopCpuV1 cpu{};
    cpu.pc = 0x1000;
    cpu.gpr[4] = address;
    cpu.gpr[31] = 0x4000;
    cpu.load_pending = 1;
    cpu.load_reg = 4;
    cpu.load_value = address == 0x1f801800 ? 0x2000 : 0x1f801800;
    REQUIRE(native(&machine, &cpu) == 1);
    if (address == 0x1f801800) {
      CHECK(cpu.pc == 0x1004);
      CHECK(cpu.gpr[3] == 0);
      CHECK(cpu.load_pending == 1);
      CHECK(cpu.load_value == 0x24681357);
      CHECK(machine.retired == 1);
      CHECK(machine.remaining == 7);
      CHECK(memory.mmio_reads == 1);
      REQUIRE(native(&machine, &cpu) == 1);
    }
    CHECK(cpu.pc == 0x4000);
    CHECK(cpu.gpr[2] == (address == 0x1f801800 ? 0x24681357u : 0xaaaaaaaau));
    CHECK(cpu.gpr[3] == 7);
    CHECK(machine.retired == 4);
    CHECK(machine.remaining == 4);
  }
  {
    Memory memory;
    ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                  sizeof(machine),
                                  &memory,
                                  Memory::read,
                                  Memory::write,
                                  0x1000,
                                  0x100,
                                  3,
                                  0,
                                  0};
    ReEmotionIopCpuV1 cpu{};
    cpu.pc = 0x1000;
    cpu.gpr[4] = 0x2000;
    cpu.gpr[31] = 0x4000;
    REQUIRE(native(&machine, &cpu) == 0);
    CHECK(cpu.pc == 0x100c);
    CHECK(cpu.branch_pending == 1);
    CHECK(cpu.branch_target == 0x4000);
    cpu.gpr[31] =
        0x5000; // The JR target was already captured before quota exit.
    machine.remaining = 1;
    REQUIRE(native(&machine, &cpu) == 0);
    CHECK(cpu.pc == 0x4000);
    CHECK(cpu.branch_pending == 0);
    CHECK(cpu.retired == 4);
    cpu.pc = 0x1000;
    cpu.load_reg = 32;
    machine.remaining = 1;
    CHECK(native(&machine, &cpu) == 4);
    CHECK(cpu.pc == 0x1000);
    CHECK(cpu.retired == 4);
    machine.remaining = 0;
    CHECK(native(&machine, &cpu) == 0);
    cpu.load_reg = 4;
    cpu.load_pending = 1;
    cpu.load_value = 0x2000;
    cpu.gpr[4] = 0x1f801800;
    memory.read_reject = 3;
    machine.remaining = 8;
    CHECK(native(&machine, &cpu) == 3);
    CHECK(cpu.pc == 0x1000);
    CHECK(cpu.load_pending == 1);
    CHECK(cpu.gpr[4] == 0x1f801800);
    CHECK(cpu.retired == 4);
    CHECK(machine.remaining == 8);
  }
}
