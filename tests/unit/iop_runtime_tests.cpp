#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "iop_counters.hpp"
#include "iop_hardware.hpp"
#include "iop_sif_state.hpp"
#include "iop_state.hpp"
#include "reemotion/interpreter/iop_interpreter.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/runtime/host_filesystem.hpp"
#include "reemotion/runtime/iop_runtime.hpp"
#include "reemotion/runtime/iop_sif.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/file_io.hpp"
#include "reemotion/support/profiling.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <unistd.h>

using namespace reemotion;
using namespace reemotion::runtime;
TEST_CASE("Two raw PS2 cards persist NAND pages and preserve existing images") {
  char path[] = "/tmp/reemotion-cards-XXXXXX";
  const auto directory = ::mkdtemp(path);
  REQUIRE(directory);
  const auto root = std::filesystem::path(directory);
  struct Cleanup {
    std::filesystem::path root;
    ~Cleanup() { std::filesystem::remove_all(root); }
  } cleanup{root};
  auto first = IopMemoryCard::open(root / "Mcd001.ps2");
  auto second = IopMemoryCard::open(root / "Mcd002.ps2");
  REQUIRE(first);
  REQUIRE(second);
  CHECK(std::filesystem::file_size(root / "Mcd001.ps2") == 8650752);
  CHECK(std::filesystem::file_size(root / "Mcd002.ps2") == 8650752);
  CHECK_FALSE(IopMemoryCard::open(root / "Mcd001.ps2")); // Exclusive ownership.
  auto exchange = [&](IopMemoryCard &card,
                      std::initializer_list<unsigned> values, unsigned length) {
    std::vector<std::byte> in(length), out(length, std::byte{0xee});
    unsigned i{};
    for (auto v : values)
      in[i++] = std::byte(v);
    REQUIRE(card.exchange(in, out) == 0);
    return out;
  };
  CHECK(exchange(*first, {0x81, 0x26}, 13) ==
        std::vector<std::byte>{std::byte{}, std::byte{}, std::byte{0x2b},
                               std::byte{}, std::byte{2}, std::byte{16},
                               std::byte{}, std::byte{}, std::byte{0x40},
                               std::byte{}, std::byte{}, std::byte{0x52},
                               std::byte{0x55}});
  exchange(*first, {0x81, 0x22, 16, 0, 0, 0, 16}, 9);
  auto response = exchange(*first, {0x81, 0x42, 3, 0x12, 0x34, 0x56, 0x70}, 9);
  CHECK(response[7] == std::byte{0x70});
  CHECK(response[8] == std::byte{0x55});
  exchange(*first, {0x81, 0x81}, 4);
  // Reset protocol does not erase storage. Reopen verifies actual persistence.
  first->reset();
  first = IopMemoryCard{};
  first = IopMemoryCard::open(root / "Mcd001.ps2");
  REQUIRE(first);
  exchange(*first, {0x81, 0x23, 16, 0, 0, 0, 16}, 9);
  response = exchange(*first, {0x81, 0x43, 3}, 9);
  CHECK(response[4] == std::byte{0x12});
  CHECK(response[5] == std::byte{0x34});
  CHECK(response[6] == std::byte{0x56});
  exchange(*second, {0x81, 0x23, 16, 0, 0, 0, 16}, 9);
  CHECK(exchange(*second, {0x81, 0x43, 3}, 9)[4] == std::byte{0xff});
  exchange(*first, {0x81, 0x22, 16, 0, 0, 0, 16}, 9);
  exchange(*first, {0x81, 0x42, 3, 255, 255, 255, 255}, 9);
  exchange(*first, {0x81, 0x23, 16, 0, 0, 0, 16}, 9);
  CHECK(exchange(*first, {0x81, 0x43, 3}, 9)[4] ==
        std::byte{0x12}); // Cannot set NAND bits.
  exchange(*first, {0x81, 0x21, 16, 0, 0, 0, 16}, 9);
  exchange(*first, {0x81, 0x82}, 4);
  CHECK(exchange(*first, {0x81, 0x43, 3}, 9)[4] == std::byte{0xff});
  std::array<std::byte, 9> bad{std::byte{0x81}, std::byte{0x22}, std::byte{1}};
  std::array<std::byte, 9> out{};
  CHECK(first->exchange(bad, out) == 3); // Wrong sector checksum rejected.
  bad[1] = std::byte{0x42};
  bad[2] = std::byte{1};
  bad[3] = std::byte{0x12};
  CHECK(first->exchange(bad, out) == 3); // Wrong data checksum rejected.
  {
    std::ofstream invalid(root / "bad.ps2");
    invalid << "keep me";
  }
  CHECK_FALSE(IopMemoryCard::open(root / "bad.ps2"));
  CHECK(std::filesystem::file_size(root / "bad.ps2") == 7);
  std::filesystem::create_symlink(root / "bad.ps2", root / "link.ps2");
  CHECK_FALSE(IopMemoryCard::open(root / "link.ps2"));
}

TEST_CASE(
    "SIO2 memory-card PIO and DMA validate batches before persistent writes") {
  char path[] = "/tmp/reemotion-sio-cards-XXXXXX";
  const auto directory = ::mkdtemp(path);
  REQUIRE(directory);
  const auto root = std::filesystem::path(directory);
  struct Cleanup {
    std::filesystem::path root;
    ~Cleanup() { std::filesystem::remove_all(root); }
  } cleanup{root};
  IopSio2 serial;
  REQUIRE(serial.attach_cards(root));
  REQUIRE(serial.write(0x1f808200, 4, 4 << 8 | 4 << 18) == 0);
  for (auto byte : {0x81, 0x11, 0, 0})
    REQUIRE(serial.write(0x1f808260, 1, byte) == 0);
  for (auto expected : {0, 0, 0x2b, 0x55}) {
    unsigned value{};
    REQUIRE(serial.read(0x1f808264, 1, value) == 0);
    CHECK(value == unsigned(expected));
  }
  REQUIRE(serial.write(0x1f808200, 4, 9 << 8 | 9 << 18) == 0);
  REQUIRE(serial.write(0x1f808204, 4, 9 << 8 | 9 << 18) == 0);
  REQUIRE(serial.write(0x1f808208, 4, 4 << 8 | 4 << 18) == 0);
  std::array<std::byte, 48> data{};
  data[0] = std::byte{0x81};
  data[1] = std::byte{0x22};
  data[16] = std::byte{0x81};
  data[17] = std::byte{0x42};
  data[18] = std::byte{1};
  data[19] = std::byte{0x12};
  data[20] = std::byte{0x12};
  data[32] = std::byte{0x81};
  data[33] = std::byte{0xab}; // Unsupported later command.
  unsigned consumed{};
  CHECK(serial.dma(true, data, 16, consumed) == 3);
  CHECK(consumed == 0);
  {
    std::ifstream image(root / "Mcd001.ps2", std::ios::binary);
    CHECK(image.get() == 255);
  }
  data[33] = std::byte{0x81};
  REQUIRE(serial.dma(true, data, 16, consumed) == 0);
  CHECK(consumed == 48);
  {
    std::ifstream image(root / "Mcd001.ps2", std::ios::binary);
    CHECK(image.get() == 0x12);
  }
  serial.reset();
  CHECK(serial.card_connected(0));
  CHECK(serial.card_connected(1));
}

TEST_CASE("IOP profiling publishes owner counters at reset without changing "
          "guest work") {
  const auto before = profiling::runtime_statistics();
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry);
  REQUIRE(runtime);
  REQUIRE((*runtime)->advance(0));
  REQUIRE((*runtime)->advance(1));
  REQUIRE((*runtime)->advance(4));
  CHECK((*runtime)->stats().retired == 0);
  const auto live = profiling::runtime_statistics();
  CHECK(live == before); // No instruction-path publication to the singleton.
  (*runtime)->reset();
  const auto after = profiling::runtime_statistics();
  const auto delta = [&](profiling::RuntimeMetric metric) {
    const auto i = static_cast<std::uint32_t>(metric);
    return after[i] - before[i];
  };
  using profiling::RuntimeMetric;
  if (profiling::enabled()) {
    CHECK(delta(RuntimeMetric::iop_advance_calls) == 3);
    CHECK(delta(RuntimeMetric::iop_zero_budget) == 1);
    CHECK(delta(RuntimeMetric::iop_one_budget) == 1);
    CHECK(delta(RuntimeMetric::iop_budget_ticks) == 5);
    CHECK(delta(RuntimeMetric::iop_idle_iterations) == 2);
    // Duration observation moved to append-only SegmentScope timestamp
    // records. Owner counters must not revive the old sampled-time totals.
    CHECK(delta(RuntimeMetric::iop_sample_count) == 0);
    CHECK(delta(RuntimeMetric::iop_sample_ns) == 0);
  } else
    CHECK(after == before);
  (*runtime)->reset();
  CHECK(profiling::runtime_statistics() == after); // No duplicate publication.
}
TEST_CASE("IOP quiescent advancement preserves guest time and invalidates on "
          "module work") {
  const auto directory =
      std::filesystem::path(std::getenv("REEMOTION_TEST_IOP_SERVER_IRX"))
          .parent_path();
  auto kernel = support::file_io::read(directory / "kernel.irx");
  REQUIRE(kernel);
  std::array<std::uint32_t, 2> observed{};
  for (unsigned optimized = 0; optimized < 2; ++optimized) {
    RpcRegistry registry;
    auto runtime = IopRuntime::create(registry);
    REQUIRE(runtime);
    CHECK_FALSE((*runtime)->try_advance_idle(1000000, 1));
    REQUIRE((*runtime)->advance(1));
    for (unsigned tick = 2; tick <= 4096; ++tick) {
      if (optimized)
        REQUIRE((*runtime)->try_advance_idle(tick, 1));
      else
        REQUIRE((*runtime)->advance(1));
      CHECK_FALSE((*runtime)->has_work());
    }
    CHECK((*runtime)->stats().retired == 0);
    auto module = (*runtime)->load(*kernel);
    REQUIRE(module);
    constexpr char args[] = "clock-probe";
    REQUIRE((*runtime)->start(*module, std::as_bytes(std::span(args))));
    CHECK_FALSE((*runtime)->try_advance_idle(1000000, 8192));
    REQUIRE((*runtime)->advance_time(16384, 8192));
    auto info = (*runtime)->module(*module);
    REQUIRE(info);
    CHECK(info->entry_completed);
    CHECK(info->result == 0);
    auto bytes = (*runtime)->memory(0x6200, 8);
    REQUIRE(bytes);
    unsigned low{};
    for (unsigned i = 0; i < 4; ++i)
      low |= std::to_integer<unsigned>((*bytes)[i]) << (8 * i);
    observed[optimized] = low;
    CHECK(low >= 4096);
    for (unsigned i = 4; i < 8; ++i)
      CHECK((*bytes)[i] == std::byte{});
    CHECK((*runtime)->stats().retired > 0);
    // Reset must discard cached time and wake/deadline state.
    const auto retired = (*runtime)->stats().retired;
    (*runtime)->reset();
    CHECK_FALSE((*runtime)->try_advance_idle(1000000, 1));
    REQUIRE((*runtime)->advance_time(1, 1));
    REQUIRE((*runtime)->advance_time(2, 1));
    CHECK((*runtime)->stats().retired ==
          retired); // Lifetime evidence survives reset.
  }
  CHECK(observed[0] == observed[1]);
}

TEST_CASE("IOP exact quiescent accounting declines partial budgets without "
          "advancing time") {
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry);
  REQUIRE(runtime);
  CHECK_FALSE((*runtime)->try_advance_idle_exact(1, 1));
  REQUIRE((*runtime)->advance(1));
  CHECK_FALSE((*runtime)->try_advance_idle_exact(9000, 8192));
  REQUIRE((*runtime)->try_advance_idle_exact(2, 1));
  CHECK_FALSE((*runtime)->try_advance_idle_exact(3, 0));
  REQUIRE((*runtime)->try_advance_idle_exact(2, 0));
  CHECK_FALSE((*runtime)->try_advance_idle_exact(1, 8192));
  CHECK((*runtime)->stats().retired == 0);
  (*runtime)->reset();
  CHECK_FALSE((*runtime)->try_advance_idle_exact(2, 2));
}

namespace {
std::vector<std::byte> fixture() {
  auto *path = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  return std::move(*bytes);
}
Result<RpcReply> echo(void *owner, const RpcRequest &r) {
  ++*static_cast<unsigned *>(owner);
  return RpcReply{r.arguments, {}, false};
}
} // namespace
namespace reemotion::runtime {
template <> struct RpcService<0x12345678> {
  static Result<RpcReply> invoke(unsigned &owner, const RpcRequest &request) {
    return echo(&owner, request);
  }
};
} // namespace reemotion::runtime
namespace {
std::vector<std::byte> reboot_image() {
  // Four ROMDIR records plus terminator; FILEIO is a 17-byte literal marker.
  std::vector<std::byte> bytes(97);
  const auto put = [&](unsigned at, unsigned value) {
    for (unsigned i = 0; i < 4; ++i)
      bytes[at + i] = std::byte(value >> (i * 8));
  };
  for (const auto &[at, name] :
       std::array<std::pair<unsigned, const char *>, 4>{
           {{0, "RESET"}, {16, "ROMDIR"}, {32, "EXTINFO"}, {48, "FILEIO"}}})
    std::memcpy(bytes.data() + at, name, std::strlen(name));
  put(28, 80);
  put(60, 17);
  std::memcpy(bytes.data() + 80, "PsIIfileio  2540", 17);
  return bytes;
}
} // namespace
TEST_CASE("IOPRP validates exact directory extents and content generation") {
  auto bytes = reboot_image();
  const auto original = bytes;
  auto image = parse_iop_reboot(bytes);
  REQUIRE(image);
  CHECK(image->version == 2540);
  REQUIRE(image->files.size() == 4);
  CHECK(image->files[3].offset == 80);
  CHECK(image->files[3].bytes == 17);
  CHECK(image->files[3].name == "FILEIO");
  CHECK(bytes == original);
  bytes[60] = std::byte{18};
  CHECK_FALSE(parse_iop_reboot(bytes));
  bytes = original;
  bytes[28] = std::byte{64};
  CHECK_FALSE(parse_iop_reboot(bytes));
  bytes = original;
  bytes[10] = std::byte{4}; // EXTINFO extent must account for every record.
  CHECK_FALSE(parse_iop_reboot(bytes));
  bytes = original;
  std::memcpy(bytes.data() + 48, "ROMDIR", 6);
  CHECK_FALSE(parse_iop_reboot(bytes));
  bytes = original;
  bytes[64] = std::byte{1};
  CHECK_FALSE(parse_iop_reboot(bytes));
  bytes = original;
  bytes.push_back(
      std::byte{}); // Only declared payload and padding are admitted.
  bytes.resize(113);
  CHECK_FALSE(parse_iop_reboot(bytes));
  CHECK_FALSE(parse_iop_reboot(std::span(original).first(47)));
  const char arguments[] = "rom0:UDNL host:boot.img";
  auto path = iop_reboot_path(std::as_bytes(std::span(arguments)));
  REQUIRE(path);
  CHECK(*path == "host:boot.img");
  auto counted = iop_reboot_path(
      std::as_bytes(std::span(arguments)).first(sizeof(arguments) - 1));
  REQUIRE(counted);
  CHECK(*counted == "host:boot.img");
  const char extra[] = "rom0:UDNL host:boot.img ignored";
  CHECK_FALSE(iop_reboot_path(std::as_bytes(std::span(extra))));
}

TEST_CASE("IOP image reset validates before revoking the previous boot") {
  char pattern[] = "/tmp/reemotion-reboot-XXXXXX";
  const auto *directory = mkdtemp(pattern);
  REQUIRE(directory);
  const std::filesystem::path root(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{root};
  auto bytes = reboot_image();
  {
    std::ofstream out(root / "boot.img", std::ios::binary);
    out.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    REQUIRE(out.good());
  }
  ReEmotionMemoryViewV1 view{};
  EeDevices devices(view);
  SifPeerPort port(devices);
  auto peer = IopSifPeer::create(root);
  REQUIRE(peer);
  auto input = (*peer)->input();
  auto output = (*peer)->output();
  REQUIRE(input.connect(input.owner, port) == 0);
  const auto send = [&](const char *arguments) {
    std::array<std::byte, 112> packet{};
    const auto put = [&](unsigned at, unsigned value) {
      for (unsigned i = 0; i < 4; ++i)
        packet[at + i] = std::byte(value >> (i * 8));
    };
    put(0, 104);
    put(8, 0x80000003);
    const auto length = std::strlen(arguments) + 1;
    REQUIRE(length <= 80);
    put(16, length);
    std::memcpy(packet.data() + 24, arguments, length);
    const SifTransfer transfer{0x1000, 104, 0x44, packet};
    REQUIRE(output.accept_dma(output.owner, {&transfer, 1}) == 0);
    return input.poll(input.owner, port);
  };
  REQUIRE(send("rom0:UDNL host:boot.img") == 0);
  CHECK((*peer)->boot_info().generation == 1);
  CHECK((*peer)->boot_info().image_version == 2540);
  REQUIRE((*peer)->boot_info().components.size() == 1);
  CHECK((*peer)->boot_info().components[0].provider == IopBootProvider::hle);
  CHECK((*peer)->boot_info().components[0].module == 0);
  CHECK_FALSE((*peer)->boot_info().completed);
  REQUIRE(devices.sif_registers().write_ee(4, 0x70000) == 0);
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK((*peer)->boot_info().completed);
  CHECK(send("rom0:UDNL host:missing.img") != 0);
  CHECK((*peer)->boot_info().generation == 1);
  CHECK((*peer)->boot_info().completed);
  input.disconnect(input.owner);
}

TEST_CASE(
    "IOPRP guest components finish before readiness and discard reset suffix") {
  auto guest = fixture();
  auto image = reboot_image();
  image.resize(128 + guest.size());
  std::fill(image.begin() + 64, image.end(), std::byte{});
  auto put = [&](unsigned at, unsigned value) {
    for (unsigned i = 0; i < 4; ++i)
      image[at + i] = std::byte(value >> (8 * i));
  };
  put(28, 96);
  std::memcpy(image.data() + 64, "USER", 4);
  put(76, guest.size());
  std::memcpy(image.data() + 96, "PsIIfileio  2540", 17);
  std::copy(guest.begin(), guest.end(), image.begin() + 128);
  char pattern[] = "/tmp/reemotion-guest-boot-XXXXXX";
  const auto *directory = mkdtemp(pattern);
  REQUIRE(directory);
  const std::filesystem::path root(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{root};
  {
    std::ofstream file(root / "boot.img", std::ios::binary);
    file.write(reinterpret_cast<const char *>(image.data()), image.size());
    REQUIRE(file.good());
  }
  ReEmotionMemoryViewV1 view{};
  EeDevices devices(view);
  SifPeerPort port(devices);
  auto peer = IopSifPeer::create(root);
  REQUIRE(peer);
  auto input = (*peer)->input();
  auto output = (*peer)->output();
  REQUIRE(input.connect(input.owner, port) == 0);
  std::array<std::byte, 112> packet{};
  std::array<std::byte, 16> stale{};
  const auto word = [](auto &bytes, unsigned at, unsigned value) {
    for (unsigned i = 0; i < 4; ++i)
      bytes[at + i] = std::byte(value >> (8 * i));
  };
  constexpr char command[] = "rom0:UDNL host:boot.img";
  word(packet, 0, 104);
  word(packet, 8, 0x80000003);
  word(packet, 16, sizeof(command) - 1); // Commercial SDK excludes the NUL.
  std::memcpy(packet.data() + 24, command, sizeof(command) - 1);
  word(stale, 0, 16);
  word(stale, 8, 0xdeadbeef);
  const std::array<SifTransfer, 2> batch{
      {{0x1000, 104, 0x44, packet}, {0x1000, 16, 0x44, stale}}};
  REQUIRE(output.accept_dma(output.owner, batch) == 0);
  REQUIRE(input.poll(input.owner, port) == 0);
  REQUIRE(devices.sif_registers().write_ee(4, 0x70000) == 0);
  REQUIRE(input.poll(input.owner, port) == 0);
  unsigned flags{};
  REQUIRE(port.read_register(4, flags) == 0);
  CHECK(flags == 0); // The raw guest entry has not yet retired anything.
  CHECK_FALSE((*peer)->boot_info().completed);
  for (unsigned n = 1; n <= 20 && !(*peer)->boot_info().completed; ++n) {
    REQUIRE(devices.advance(n * 8192 * 64));
    REQUIRE(input.poll(input.owner, port) == 0);
  }
  CHECK((*peer)->boot_info().completed);
  REQUIRE((*peer)->boot_info().components.size() == 2);
  CHECK((*peer)->boot_info().components[1].provider == IopBootProvider::guest);
  CHECK((*peer)->boot_info().components[1].module > 0);
  CHECK((*peer)->stats().interpreted_retired > 0);
  REQUIRE(port.read_register(4, flags) == 0);
  CHECK(flags == 0x70000);
  input.disconnect(input.owner);
}

TEST_CASE("IOP sound initialization retains control without fabricating DMA") {
  IopHardware hardware;
  REQUIRE(hardware.initialize());
  const auto read = [&](unsigned address, unsigned expected) {
    unsigned value = 0x55555555;
    REQUIRE(hardware.read(address, 2, value) == 0);
    CHECK(value == expected);
  };
  REQUIRE(hardware.write(0x1f801404, 4, 0xbf900000) == 0);
  unsigned value{};
  REQUIRE(hardware.read(0x1f801404, 4, value) == 0);
  CHECK(value == 0xbf900000);
  REQUIRE(hardware.write(0x1f8010f0, 4, 0x000b0000) == 0);
  CHECK(hardware.dma_configuration[4] == 11);
  hardware.dma_configuration[4] = 3;
  REQUIRE(hardware.read(0x1f8010f0, 4, value) == 0);
  CHECK(value == 0x00030000);
  REQUIRE(hardware.write(0x1f801570, 4, 0x0a) == 0);
  CHECK(hardware.dma_configuration[7] == 10);
  REQUIRE(hardware.write(0x1f90019a, 2, 0xc010) == 0);
  read(0x1f90019a, 0xc010);
  read(0x1f900344, 0x80);
  read(0x1f90059a, 0);
  REQUIRE(hardware.write(0x1f9001a8, 2, 15) == 0);
  REQUIRE(hardware.write(0x1f9001aa, 2, 0xffff) == 0);
  REQUIRE(hardware.write(0x1f9001ac, 2, 0x1234) == 0);
  read(0x1f9001a8, 0);
  read(0x1f9001aa, 0);
  REQUIRE(hardware.write(0x1f9001ac, 2, 0xabcd) == 0);
  read(0x1f9001aa, 1);
  REQUIRE(hardware.write(0x1f90059a, 2, 0xc030) == 0);
  REQUIRE(hardware.write(0x1f9005a8, 2, 15) == 0);
  REQUIRE(hardware.write(0x1f9005aa, 2, 0xffff) == 0);
  read(0x1f9005ac, 0x1234);
  read(0x1f9005ac, 0xabcd); // Two cores share one sound RAM, separate cursors.
  value = 0x55555555;
  CHECK(hardware.read(0x1f9007ff, 4, value) == REEMOTION_RUNTIME_UNSUPPORTED);
  CHECK(value == 0x55555555);
  REQUIRE(hardware.write(0x1f9001a0, 2, 1) == 0);
  read(0x1f9001a0, 1);
  read(0x1f900340, 0); // Key-on never manufactures an end/completion.
  REQUIRE(hardware.write(0x1f9001a4, 2, 1) == 0);
  read(0x1f9001a4, 1);
  CHECK(hardware.write(0x1f9001b0, 2, 1) ==
        0); // Initial PCM ADMA already implemented.
  CHECK(hardware.write(0x1f9001b0, 2, 2) == REEMOTION_RUNTIME_UNSUPPORTED);
  read(0x1f9001b0, 1); // Rejecting a different core's mode preserves state.
  CHECK(hardware.write(0x1f8010c8, 4, 0x1000001) ==
        REEMOTION_RUNTIME_UNSUPPORTED);
  hardware.reset();
  read(0x1f90019a, 0);
  read(0x1f900344, 0);
  CHECK(hardware.dma_configuration[4] == 0);
}

TEST_CASE(
    "SPU DMA owns prefixes, virtual deadlines, masks and sound-RAM wrap") {
  IopHardware hardware;
  REQUIRE(hardware.initialize());
  std::vector<std::byte> ram(2 * 1024 * 1024, std::byte{0x55});
  for (unsigned i = 0; i < 8192; ++i)
    ram[0x10000 + i] = std::byte(i % 251);
  std::uint64_t tick = 100;
  const auto write = [&](unsigned at, unsigned value, unsigned width = 4) {
    REQUIRE(hardware.write(at, width, value, tick) == 0);
  };
  const auto read = [&](unsigned at, unsigned width = 4) {
    unsigned value = 0x55555555;
    REQUIRE(hardware.read(at, width, value) == 0);
    return value;
  };
  write(0x1f90019a, 0xc020, 2);
  write(0x1f9001a8, 15, 2);
  write(0x1f9001aa, 0xffff, 2);
  write(0x1f8010c0, 0x10000);
  write(0x1f8010c4, 16, 2);
  write(0x1f8010c6, 128, 2);
  CHECK(read(0x1f8010c4) == 0x00800010);
  write(0x1f8010c8, 0x01000201);
  CHECK(hardware.dma_deadline() == 0); // Channel remains disabled.
  REQUIRE(hardware.advance_dma(1000, ram) == 0);
  CHECK(read(0x1f8010c0) == 0x10000);
  hardware.dma_configuration[4] = 8;
  CHECK(hardware.dma_deadline() == 1124);
  REQUIRE(hardware.advance_dma(1123, ram) == 0);
  CHECK(read(0x1f8010c0) == 0x10000);
  REQUIRE(hardware.advance_dma(1124, ram) == 0);
  CHECK(read(0x1f8010c0) == 0x11000);
  CHECK(read(0x1f8010c4) == 0x00400010);
  CHECK(read(0x1f8010c8) == 0x01000201);
  CHECK(hardware.dma_interrupts() == 0);
  // The already accepted first half survives source overwrite and DPCR pause.
  std::fill_n(ram.begin() + 0x10000, 4096, std::byte{0xaa});
  hardware.dma_configuration[4] = 0;
  REQUIRE(hardware.advance_dma(3000, ram) == 0);
  CHECK(read(0x1f8010c0) == 0x11000);
  hardware.dma_configuration[4] = 8;
  REQUIRE(hardware.advance_dma(3000, ram) == 0);
  CHECK(read(0x1f8010c0) == 0x12000);
  CHECK(read(0x1f8010c4) == 16);
  CHECK(read(0x1f8010c8) == 0x201);
  CHECK((read(0x1f8010f4) & 0x10000000) != 0);
  CHECK(hardware.dma_interrupts() == 0); // Completion retained while masked.
  hardware.enable_dma_interrupt(36, true);
  CHECK(hardware.dma_interrupts() == (UINT64_C(1) << 36));
  CHECK(read(0x1f8010f4) == 0x90900000);
  write(0x1f8010f4, 0x10900000); // W1C completion flag; preserve enable.
  CHECK(hardware.dma_interrupts() == 0);
  CHECK(read(0x1f8010f4) == 0x00900000);
  // Core1 reads the same physical sound RAM through an independent cursor.
  tick = 3000;
  write(0x1f90059a, 0xc030, 2);
  write(0x1f9005a8, 15, 2);
  write(0x1f9005aa, 0xffff, 2);
  write(0x1f801500, 0x20000);
  write(0x1f801504, 0x00800010);
  write(0x1f801508, 0x01000200);
  hardware.dma_configuration[7] = 8;
  hardware.enable_dma_interrupt(40, true);
  REQUIRE(hardware.advance_dma(4024, ram) == 0);
  CHECK(ram[0x20fff] == std::byte(4095 % 251));
  CHECK(ram[0x21000] == std::byte{0x55}); // Unaccepted suffix untouched.
  REQUIRE(hardware.advance_dma(5048, ram) == 0);
  for (unsigned i = 0; i < 8192; ++i)
    CHECK(ram[0x20000 + i] == std::byte(i % 251));
  CHECK(ram[0x1ffff] == std::byte{0x55});
  CHECK(ram[0x22000] == std::byte{0x55});
  CHECK(hardware.dma_interrupts() == (UINT64_C(1) << 40));
  hardware.acknowledge_dma_interrupt(40);
  CHECK(hardware.dma_interrupts() == 0);
  hardware.reset();
  CHECK(hardware.dma_deadline() == 0);
  CHECK(read(0x1f8010c8) == 0);
  CHECK(read(0x1f801574) == 0);
}

TEST_CASE("SPU ordinary DMA remains active with sound IRQ enabled") {
  // The retail stream uses ATTR=c0e0. IRQ enable must not turn a valid
  // ordinary transfer into UNSUPPORTED; DMAC completion is still separate.
  for (const unsigned core : {0u, 1u}) {
    IopHardware hardware;
    REQUIRE(hardware.initialize());
    std::vector<std::byte> ram(2 * 1024 * 1024, std::byte{0x55});
    for (unsigned i = 0; i < 8192; ++i)
      ram[0x10000 + i] = std::byte(i % 251);
    const auto regs = 0x1f900000u + core * 0x400;
    const auto dma = core ? 0x1f801500u : 0x1f8010c0u;
    const auto channel = core ? 7u : 4u;
    const auto line = core ? 40u : 36u;
    const auto write = [&](unsigned at, unsigned width, unsigned value,
                           std::uint64_t tick = 0) {
      REQUIRE(hardware.write(at, width, value, tick) == 0);
    };
    const auto read = [&](unsigned at, unsigned width = 4) {
      unsigned value = 0x55555555;
      REQUIRE(hardware.read(at, width, value) == 0);
      return value;
    };
    write(regs + 0x19a, 2, 0xc0e0);
    write(regs + 0x1a8, 2, 0);
    write(regs + 0x1aa, 2, 0x2808); // Actual failing byte address0x5010.
    hardware.dma_configuration[channel] = 8;
    hardware.enable_dma_interrupt(line, true);
    write(dma, 4, 0x10000);
    write(dma + 4, 4, 0x00800010);
    write(dma + 8, 4, 0x01000201);
    REQUIRE(hardware.advance_dma(1023, ram) == 0);
    CHECK(read(dma) == 0x10000);
    CHECK(hardware.dma_interrupts() == 0);
    REQUIRE(hardware.advance_dma(1024, ram) == 0);
    CHECK(read(dma) == 0x11000);
    CHECK(read(dma + 4) == 0x00400010);
    CHECK(read(dma + 8) == 0x01000201);
    CHECK(hardware.dma_interrupts() == 0);
    std::fill_n(ram.begin() + 0x10000, 4096, std::byte{0xaa});
    REQUIRE(hardware.advance_dma(2048, ram) == 0);
    CHECK(read(dma) == 0x12000);
    CHECK(read(dma + 8) == 0x201);
    CHECK(hardware.dma_interrupts() == (UINT64_C(1) << line));
    CHECK(read(regs + 0x19a, 2) == 0xc0e0);
    // An unset IRQA must not manufacture a sound IRQ from DMA completion.
    CHECK(hardware.sound_interrupt() == 0);
    CHECK(read(0x1f9007c2, 2) == 0);
    hardware.acknowledge_dma_interrupt(line);
    CHECK(hardware.dma_interrupts() == 0);

    // Read the same sound bytes back through IRQ-enabled ordinary DMA.
    write(regs + 0x19a, 2, 0xc0f0, 2048);
    write(regs + 0x1a8, 2, 0, 2048);
    write(regs + 0x1aa, 2, 0x2808, 2048);
    write(dma, 4, 0x20000, 2048);
    write(dma + 4, 4, 0x00800010, 2048);
    write(dma + 8, 4, 0x01000200, 2048);
    REQUIRE(hardware.advance_dma(3072, ram) == 0);
    CHECK(read(dma) == 0x21000);
    CHECK(ram[0x21000] == std::byte{0x55});
    CHECK(hardware.dma_interrupts() == 0);
    REQUIRE(hardware.advance_dma(4096, ram) == 0);
    CHECK(read(dma) == 0x22000);
    CHECK(read(dma + 8) == 0x200);
    CHECK(hardware.dma_interrupts() == (UINT64_C(1) << line));
    for (unsigned i = 0; i < 8192; ++i)
      CHECK(ram[0x20000 + i] == std::byte(i % 251));
    CHECK(ram[0x1ffff] == std::byte{0x55});
    CHECK(ram[0x22000] == std::byte{0x55});
    CHECK(hardware.sound_interrupt() == 0);
  }
}

TEST_CASE(
    "SPU DMA rejects invalid admission and stops without fake completion") {
  IopHardware hardware;
  REQUIRE(hardware.initialize());
  std::vector<std::byte> ram(2 * 1024 * 1024, std::byte{0x5a});
  hardware.dma_configuration[4] = 8;
  REQUIRE(hardware.write(0x1f8010c0, 4, 0x1ffffc) == 0);
  REQUIRE(hardware.write(0x1f8010c4, 4, 0x00010002) == 0);
  CHECK(hardware.write(0x1f8010c8, 4, 0x01000201) ==
        REEMOTION_RUNTIME_UNSUPPORTED);
  unsigned value{};
  REQUIRE(hardware.read(0x1f8010c8, 4, value) == 0);
  CHECK(value == 0);
  REQUIRE(hardware.write(0x1f8010c0, 4, 0x10000) == 0);
  REQUIRE(hardware.write(0x1f8010c4, 4, 0x00800010) == 0);
  REQUIRE(hardware.write(0x1f8010c8, 4, 0x01000201, 0) == 0);
  REQUIRE(hardware.advance_dma(1024, ram) == 0); // Transfer mode is stopped.
  CHECK(hardware.dma_deadline() == 0);
  REQUIRE(hardware.read(0x1f8010c0, 4, value) == 0);
  CHECK(value == 0x10000);
  REQUIRE(hardware.write(0x1f90019a, 2, 0xc020, 2000) == 0);
  CHECK(hardware.dma_deadline() == 3024);
  REQUIRE(hardware.advance_dma(2000, ram) == 0); // Rearm at this guest tick.
  REQUIRE(hardware.advance_dma(3024, ram) == 0);
  REQUIRE(hardware.read(0x1f8010c0, 4, value) == 0);
  CHECK(value == 0x11000);
  REQUIRE(hardware.write(0x1f8010c8, 4, 0x201) == 0);
  REQUIRE(hardware.advance_dma(10000, ram) == 0);
  REQUIRE(hardware.read(0x1f8010f4, 4, value) == 0);
  CHECK(value == 0); // Explicit stop never completes the discarded suffix.
  REQUIRE(hardware.read(0x1f8010c0, 4, value) == 0);
  CHECK(value == 0x11000);
  REQUIRE(hardware.write(0x1f8010c8, 4, 0x01000201) == 0);
  hardware.finish();
  CHECK(hardware.advance_dma(20000, ram) == REEMOTION_RUNTIME_HOST_FAILURE);
  CHECK_FALSE(hardware.initialize());
}

TEST_CASE("SIO2 PIO completes actual absent-port transactions and IRQ once") {
  IopSio2 serial;
  const auto read = [&](unsigned address, unsigned width = 4) {
    unsigned value = 0x55555555;
    REQUIRE(serial.read(address, width, value) == 0);
    return value;
  };
  REQUIRE(serial.write(0x1f808268, 4, 0x3bc) == 0);
  CHECK(read(0x1f808268) == 0x3bc);
  CHECK(read(0x1f808270) == 15);
  REQUIRE(serial.write(0x1f808200, 4, (9u << 18) | (9u << 8)) == 0);
  REQUIRE(serial.write(0x1f808204, 4, (9u << 18) | (9u << 8) | 1) == 0);
  REQUIRE(serial.write(0x1f808244, 4, 0x0002005a) == 0);
  CHECK(read(0x1f808244) == 0x0002005a);
  REQUIRE(serial.write(0x1f808268, 4, 1) == 0);
  CHECK_FALSE(serial.take_interrupt());
  for (unsigned i = 0; i < 9; ++i)
    REQUIRE(serial.write(0x1f808260, 1, i ? 0x42 : 1) == 0);
  CHECK_FALSE(serial.take_interrupt()); // Port1 is still waiting for input.
  CHECK(read(0x1f80826c) == 0x1d100);
  for (unsigned i = 0; i < 9; ++i)
    REQUIRE(serial.write(0x1f808260, 1, i ? 0x42 : 1) == 0);
  CHECK(serial.take_interrupt());
  CHECK_FALSE(serial.take_interrupt());
  CHECK(read(0x1f80826c) == 0x3d200);
  CHECK(read(0x1f808280) == 1);
  CHECK(read(0x1f808278) == 18);
  for (unsigned i = 0; i < 18; ++i)
    CHECK(read(0x1f808264, 1) == 0xff);
  CHECK(read(0x1f80827c) == 18);
  unsigned untouched = 0x55555555;
  CHECK(serial.read(0x1f808264, 1, untouched) == REEMOTION_RUNTIME_UNSUPPORTED);
  CHECK(untouched == 0x55555555);
  REQUIRE(serial.write(0x1f808280, 4, 1) == 0);
  CHECK(read(0x1f808280) == 0);
  CHECK_FALSE(serial.take_interrupt());
  serial.reset();
  CHECK(read(0x1f808268) == 0);
  CHECK(read(0x1f80826c) == 0);
}

namespace {
std::vector<unsigned> pad_transaction(IopSio2 &bus,
                                      std::initializer_list<unsigned> request,
                                      unsigned output = 9, unsigned port = 0) {
  REQUIRE(bus.write(0x1f808200, 4,
                    (output << 18) | (request.size() << 8) | port) == 0);
  REQUIRE(bus.write(0x1f808204, 4, 0) == 0);
  for (auto byte : request)
    REQUIRE(bus.write(0x1f808260, 1, byte) == 0);
  std::vector<unsigned> reply(output);
  for (auto &byte : reply)
    REQUIRE(bus.read(0x1f808264, 1, byte) == 0);
  return reply;
}
} // namespace
TEST_CASE("SIO2 attached DS2 reports literal keys and real SDK configuration") {
  IopSio2 bus;
  REQUIRE(bus.set_pad_input(0, {true, 0x4000})); // Cross.
  CHECK_FALSE(bus.set_pad_input(2, {}));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xff, 0xbf});
  unsigned status{};
  REQUIRE(bus.read(0x1f80826c, 4, status) == 0);
  CHECK(status == 0x1100);
  CHECK(pad_transaction(bus, {1, 0x43, 0, 1, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0, 0});
  CHECK(pad_transaction(bus, {1, 0x45, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 3, 2, 0, 2, 1, 0});
  CHECK(pad_transaction(bus, {1, 0x40, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 0, 2, 0, 0, 0x5a});
  CHECK(pad_transaction(bus, {1, 0x46, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 0, 1, 2, 0, 10});
  CHECK(pad_transaction(bus, {1, 0x46, 0, 1, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 0, 1, 1, 1, 20});
  CHECK(pad_transaction(bus, {1, 0x47, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 0, 2, 0, 1, 0});
  CHECK(pad_transaction(bus, {1, 0x4c, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 0, 0, 4, 0, 0});
  CHECK(pad_transaction(bus, {1, 0x4c, 0, 1, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 0, 0, 7, 0, 0});
  CHECK(pad_transaction(bus, {1, 0x44, 0, 1, 3, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 0, 0, 0, 0, 0});
  CHECK(pad_transaction(bus, {1, 0x45, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 3, 2, 1, 2, 1, 0});
  CHECK(pad_transaction(bus, {1, 0x41, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0xff, 0xff, 3, 0, 0, 0x5a});
  CHECK(pad_transaction(bus, {1, 0x4d, 0, 0, 1, 0xff, 0xff, 0xff, 0xff}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0xff, 0xff, 0xff, 0xff, 0xff,
                              0xff});
  CHECK(pad_transaction(bus, {1, 0x4d, 0, 1, 0, 0xff, 0xff, 0xff, 0xff}) ==
        std::vector<unsigned>{0xff, 0xf3, 0x5a, 0, 1, 0xff, 0xff, 0xff, 0xff});
  (void)pad_transaction(bus, {1, 0x43, 0, 0, 0, 0, 0, 0, 0});
  REQUIRE(bus.set_pad_input(0, {true, 0x4020, {1, 2, 254, 255}}));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0, 0, 0, 0, 0}) ==
        std::vector<unsigned>{0xff, 0x73, 0x5a, 0xdf, 0xbf, 1, 2, 254, 255});
  (void)pad_transaction(bus, {1, 0x43, 0, 1, 0, 0, 0, 0, 0});
  (void)pad_transaction(bus, {1, 0x4f, 0, 0xff, 0xff, 3, 0, 0, 0});
  (void)pad_transaction(bus, {1, 0x43, 0, 0, 0, 0, 0, 0, 0});
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0, 0, 0, 0, 0}, 21) ==
        std::vector<unsigned>{0xff, 0x79, 0x5a, 0xdf, 0xbf, 1, 2,
                              254,  255,  255,  0,    0,    0, 0,
                              0,    255,  0,    0,    0,    0, 0});
  REQUIRE(bus.set_pad_input(0, {true, 0}));
  const auto released = pad_transaction(bus, {1, 0x42, 0, 0, 0}, 21);
  CHECK(released[3] == 0xff);
  CHECK(released[4] == 0xff);
  CHECK(std::all_of(released.begin() + 9, released.end(),
                    [](auto b) { return b == 0; }));
  // Cards and port 2 remain physically absent, despite an attached port 1 pad.
  CHECK(pad_transaction(bus, {0x81, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>(5, 0xff));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5, 1) ==
        std::vector<unsigned>(5, 0xff));
  REQUIRE(bus.set_pad_input(0, {}));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>(5, 0xff));
  REQUIRE(bus.set_pad_input(0, {true, 0}));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xff, 0xff});
}

TEST_CASE("SIO2 retains coalesced taps until button delivery and revokes focus "
          "loss") {
  IopSio2 bus;
  PadInput input{true, 0};
  REQUIRE(bus.set_pad_input(0, input));
  input.press_counts[4] = 1;
  REQUIRE(
      bus.set_pad_input(0, input)); // Key already released in this snapshot.
  REQUIRE(bus.set_pad_input(0, input)); // Same count must not enqueue twice.
  CHECK(pad_transaction(bus, {1, 0x42, 0}, 3) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a});
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xef, 0xff});
  REQUIRE(bus.set_pad_input(0, input));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xff, 0xff});
  ++input.press_counts[4];
  REQUIRE(bus.set_pad_input(0, input));
  input.press_counts.fill(0);
  ++input.reset_generation;
  REQUIRE(bus.set_pad_input(0, input));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xff, 0xff});
  ++input.press_counts[4];
  REQUIRE(bus.set_pad_input(0, input));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xef, 0xff});
  bus.reset(); // Reset must not replay an already consumed press count.
  REQUIRE(bus.set_pad_input(0, input));
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xff, 0xff});
}

TEST_CASE("SIO2 tap survives repeated PADMAN polls within two guest fields") {
  IopSio2 bus;
  PadInput input{true, 0};
  input.press_counts[6] = 1;
  const auto query = [&] {
    return pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5);
  };
  REQUIRE(bus.set_pad_input(0, input, 100));
  for (unsigned poll = 0; poll < 4; ++poll) {
    REQUIRE(bus.set_pad_input(0, input, 100));
    CHECK(query() == std::vector<unsigned>{0xff, 0x41, 0x5a, 0xbf, 0xff});
  }
  REQUIRE(bus.set_pad_input(0, input, 101));
  CHECK(query()[3] == 0xbf);
  REQUIRE(bus.set_pad_input(0, input, 102));
  CHECK(query()[3] == 0xff);
  ++input.press_counts[6];
  REQUIRE(bus.set_pad_input(0, input, 102));
  CHECK(query()[3] == 0xbf);
  ++input.reset_generation;
  input.press_counts.fill(0);
  REQUIRE(bus.set_pad_input(0, input, 102));
  CHECK(query()[3] == 0xff); // Focus loss cancels without waiting two fields.
  ++input.press_counts[6];
  REQUIRE(bus.set_pad_input(0, input, 200));
  REQUIRE(bus.set_pad_input(0, input, 205)); // First poll was delayed.
  CHECK(query()[3] == 0xbf);
  REQUIRE(bus.set_pad_input(0, input, 206));
  CHECK(query()[3] == 0xbf);
  REQUIRE(bus.set_pad_input(0, input, 207));
  CHECK(query()[3] == 0xff);
}

TEST_CASE("SIO2 DS2 DMA preserves padding and rejects malformed batches before "
          "effects") {
  IopSio2 bus;
  REQUIRE(bus.set_pad_input(0, {true, 8})); // Start.
  std::array<std::byte, 256> bytes{};
  bytes[0] = bytes[128] = std::byte{1};
  bytes[1] = std::byte{0x44};
  bytes[3] = std::byte{1};
  bytes[129] = std::byte{0x99}; // Unsupported second transaction.
  for (unsigned i = 0; i < 2; ++i)
    REQUIRE(bus.write(0x1f808200 + 4 * i, 4, (9u << 18) | (9u << 8)) == 0);
  unsigned consumed = 123;
  CHECK(bus.dma(true, bytes, 128, consumed) == REEMOTION_RUNTIME_UNSUPPORTED);
  CHECK(consumed == 0);
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5) ==
        std::vector<unsigned>{0xff, 0x41, 0x5a, 0xf7, 0xff});
  REQUIRE(bus.write(0x1f808200, 4, (5u << 18) | (5u << 8)) == 0);
  REQUIRE(bus.write(0x1f808204, 4, 0) == 0);
  bytes[1] = std::byte{0x42};
  REQUIRE(bus.dma(true, std::span(bytes).first(128), 128, consumed) == 0);
  CHECK(consumed == 128);
  bytes.fill(std::byte{0x55});
  REQUIRE(bus.dma(false, std::span(bytes).first(128), 128, consumed) == 0);
  CHECK(consumed == 128);
  constexpr std::array<unsigned, 5> expected{0xff, 0x41, 0x5a, 0xf7, 0xff};
  for (unsigned i = 0; i < 5; ++i)
    CHECK(std::to_integer<unsigned>(bytes[i]) == expected[i]);
  for (unsigned i = 5; i < 128; ++i)
    CHECK(bytes[i] == std::byte{0x55});
  bus.reset(); // Bus reset clears negotiation, retains the physical attachment.
  CHECK(pad_transaction(bus, {1, 0x42, 0, 0, 0}, 5)[1] == 0x41);
}

TEST_CASE(
    "SIO2 DMA11 and DMA12 retain actual blocks padding and independent IRQs") {
  IopHardware hardware;
  REQUIRE(hardware.initialize());
  std::vector<std::byte> ram(2 * 1024 * 1024, std::byte{0x55});
  const auto write = [&](unsigned address, unsigned value, unsigned tick = 0) {
    REQUIRE(hardware.write(address, 4, value, tick) == 0);
  };
  const auto read = [&](unsigned address) {
    unsigned value{};
    REQUIRE(hardware.read(address, 4, value) == 0);
    return value;
  };
  write(0x1f808200, (9u << 18) | (9u << 8));
  write(0x1f808204, (9u << 18) | (9u << 8) | 1);
  write(0x1f808268, 1);
  hardware.dma_configuration[11] = hardware.dma_configuration[12] = 8;
  hardware.enable_dma_interrupt(44, true);
  hardware.enable_dma_interrupt(45, true);
  write(0x1f801550, 0x20000);
  write(0x1f801554, 0x00020020); // Two 128-byte output blocks.
  write(0x1f801558, 0x01000200);
  REQUIRE(hardware.advance_dma(64, ram) == 0);
  CHECK(read(0x1f801550) == 0x20000);
  CHECK(hardware.dma_interrupts() == 0);
  CHECK_FALSE(hardware.take_sio2_interrupt());
  write(0x1f801540, 0x10000);
  write(0x1f801544, 0x00020020);
  write(0x1f801548, 0x01000201, 64);
  REQUIRE(hardware.advance_dma(128, ram) == 0);
  CHECK(read(0x1f801548) == 0x201);
  CHECK(read(0x1f801558) == 0x01000200);
  CHECK(hardware.dma_interrupts() == (UINT64_C(1) << 44));
  CHECK(hardware.take_sio2_interrupt());
  CHECK_FALSE(hardware.take_sio2_interrupt());
  hardware.dma_configuration[12] = 0;
  REQUIRE(hardware.advance_dma(192, ram) == 0);
  CHECK(ram[0x20000] == std::byte{0x55});
  hardware.dma_configuration[12] = 8;
  REQUIRE(hardware.advance_dma(200, ram) == 0);
  CHECK(read(0x1f801550) == 0x20100);
  CHECK(read(0x1f801554) == 0x20);
  CHECK(read(0x1f801558) == 0x200);
  CHECK(hardware.dma_interrupts() ==
        ((UINT64_C(1) << 44) | (UINT64_C(1) << 45)));
  for (unsigned block = 0; block < 2; ++block) {
    for (unsigned i = 0; i < 9; ++i)
      CHECK(ram[0x20000 + block * 128 + i] == std::byte{0xff});
    for (unsigned i = 9; i < 128; ++i)
      CHECK(ram[0x20000 + block * 128 + i] == std::byte{0x55});
  }
  hardware.acknowledge_dma_interrupt(44);
  CHECK(hardware.dma_interrupts() == (UINT64_C(1) << 45));
  hardware.reset();
  CHECK(hardware.dma_interrupts() == 0);
  CHECK(read(0x1f801558) == 0);
}

TEST_CASE("IOP counters use literal HLINE and divided-clock boundaries") {
  IopCounters counters;
  CHECK(counters.allocate(4, 16, 1) == 2);
  CHECK(counters.allocate(4, 16, 1) < 0);
  CHECK(counters.refer(4, 16, 0, 0) == 2);
  REQUIRE(counters.write(0x1f801118, 4, 66) == 0);
  REQUIRE(counters.write(0x1f801114, 4, 0x158) == 0);
  CHECK(counters.next_event(1u << 5) == 154633);
  CHECK(counters.advance(154632) == 0);
  unsigned count{}, mode{};
  REQUIRE(counters.read(0x1f801110, 4, count) == 0);
  CHECK(count == 65);
  CHECK(counters.advance(154633) == (1u << 5));
  REQUIRE(counters.read(0x1f801110, 4, count) == 0);
  CHECK(count == 0);
  REQUIRE(counters.read(0x1f801114, 4, mode) == 0);
  CHECK(mode == 0x958);
  REQUIRE(counters.read(0x1f801114, 4, mode) == 0);
  CHECK(mode == 0x158);
  CHECK(counters.advance(154633) == 0);
  // ceil(132 * 36864000 * 1001 / 15750000), retaining raster phase.
  CHECK(counters.next_event(1u << 5) == 309265);
  REQUIRE(counters.set_hsync(15625, 1));
  CHECK(counters.next_event(1u << 5) == 310347);
  CHECK(counters.advance(154633 + 36864000) == (1u << 5));
  REQUIRE(counters.read(0x1f801110, 4, count) == 0);
  CHECK(count == 49);
  CHECK_FALSE(counters.set_hsync(0, 1));
  CHECK_FALSE(counters.release(1));
  CHECK(counters.release(2));
  CHECK_FALSE(counters.release(2));
  counters.reset();
  CHECK(counters.allocate(1, 32, 256) == 6);
  CHECK(counters.allocate(1, 32, 256) == 5);
  CHECK(counters.allocate(1, 32, 256) < 0);
  REQUIRE(counters.write(0x1f8014a8, 4, 3) == 0);
  REQUIRE(counters.write(0x1f8014a4, 4, 0x6058) == 0);
  CHECK(counters.next_event(1u << 16) == 768);
  CHECK(counters.advance(767) == 0);
  REQUIRE(counters.read(0x1f8014a0, 4, count) == 0);
  CHECK(count == 2);
  CHECK(counters.advance(768) == (1u << 16));
  REQUIRE(counters.read(0x1f8014a0, 4, count) == 0);
  CHECK(count == 0);
  CHECK(counters.write(0x1f8014a4, 4, 1) == REEMOTION_RUNTIME_UNSUPPORTED);
  REQUIRE(counters.read(0x1f8014a4, 4, mode) == 0);
  CHECK(mode == 0x6858);
  counters.reset();
  REQUIRE(counters.write(0x1f8014a4, 4, 0x60) == 0);
  REQUIRE(counters.write(0x1f8014a0, 4, 0xfffffffe) == 0);
  CHECK(counters.advance(2) == (1u << 16));
  REQUIRE(counters.read(0x1f8014a0, 4, count) == 0);
  CHECK(count == 0);
  REQUIRE(counters.read(0x1f8014a4, 4, mode) == 0);
  CHECK(mode == 0x1860);
  counters.reset();
  counters.advance(UINT64_MAX - 1);
  REQUIRE(counters.write(0x1f8014a4, 4, 0x58) == 0);
  REQUIRE(counters.write(0x1f8014a8, 4, 3) == 0);
  CHECK(counters.next_event(1u << 16) == 0);
}

TEST_CASE("IOP counter observations retain deferred flags and masked IRQs") {
  IopCounters counters;
  // No IRQ is enabled, but target/reset/overflow flags and counts remain real.
  REQUIRE(counters.write(0x1f801108, 4, 5) == 0);
  REQUIRE(counters.write(0x1f801104, 4, 8) == 0);
  CHECK(counters.next_event(UINT32_MAX) == 0);
  CHECK(counters.advance(17) == 0);
  unsigned value{};
  REQUIRE(counters.read(0x1f801100, 4, value) == 0);
  CHECK(value == 2);
  REQUIRE(counters.read(0x1f801104, 4, value) == 0);
  CHECK(value == 0x808);
  REQUIRE(counters.read(0x1f801104, 4, value) == 0);
  CHECK(value == 8);
  // Query masking cannot suppress the counter's actual interrupt generation.
  REQUIRE(counters.write(0x1f8014a8, 4, 3) == 0);
  REQUIRE(counters.write(0x1f8014a4, 4, 0x18) == 0);
  CHECK(counters.next_event(0) == 0);
  CHECK(counters.next_event(1u << 16) == 20);
  CHECK(counters.advance(19) == 0);
  CHECK(counters.advance(20) == (1u << 16));
  CHECK(counters.advance(20) == 0);
  CHECK(counters.next_event(UINT32_MAX) == 0); // One-shot IRQ already fired.
  REQUIRE(counters.read(0x1f8014a4, 4, value) == 0);
  CHECK(value == 0x818);
  counters.reset();
  CHECK(counters.next_event(UINT32_MAX) == 0);
  CHECK(counters.advance(65537) == 0);
  REQUIRE(counters.read(0x1f801100, 4, value) == 0);
  CHECK(value == 1);
  REQUIRE(counters.read(0x1f801104, 4, value) == 0);
  CHECK(value == 0x1800);
}

TEST_CASE("IOP counter mutations retain elapsed phase and replace deadlines") {
  IopCounters counters;
  REQUIRE(counters.write(0x1f801498, 4, 4) == 0);
  REQUIRE(counters.write(0x1f801494, 4, 0x2058) == 0); // Divisor8.
  CHECK(counters.next_event(1u << 15) == 32);
  REQUIRE(counters.advance(7) == 0);
  REQUIRE(counters.write(0x1f801498, 4, 2) ==
          0); // Retain seven elapsed phases.
  CHECK(counters.next_event(1u << 15) == 16);
  REQUIRE(counters.advance(9) == 0);
  REQUIRE(counters.write(0x1f801490, 4, 1) == 0); // Count writes reset phase.
  CHECK(counters.next_event(1u << 15) == 17);
  REQUIRE(counters.write(0x1f801494, 4, 0x6058) ==
          0); // Divisor256, reset count.
  CHECK(counters.next_event(1u << 15) == 521);
  CHECK(counters.advance(520) == 0);
  CHECK(counters.advance(521) == (1u << 15));
  counters.reset();
  REQUIRE(counters.set_hsync(9216000, 1)); // One edge per four IOP cycles.
  REQUIRE(counters.write(0x1f801114, 4, 0x100) == 0);
  REQUIRE(counters.advance(15) == 0);
  REQUIRE(counters.set_hsync(4608000, 1)); // Settle old rate; new epoch15.
  REQUIRE(counters.advance(22) == 0);
  unsigned value{};
  REQUIRE(counters.read(0x1f801110, 4, value) == 0);
  CHECK(value == 3);
  REQUIRE(counters.advance(23) == 0);
  REQUIRE(counters.read(0x1f801110, 4, value) == 0);
  CHECK(value == 4);
}

TEST_CASE("IOP counter event traces are independent of register observation "
          "density") {
  IopCounters eager, deferred;
  for (auto *c : {&eager, &deferred}) {
    REQUIRE(c->write(0x1f801108, 4, 7) == 0);
    REQUIRE(c->write(0x1f801104, 4, 0x58) == 0);
    REQUIRE(c->write(0x1f801498, 4, 3) == 0);
    REQUIRE(c->write(0x1f801494, 4, 0x6058) == 0);
    REQUIRE(c->write(0x1f801114, 4, 0x100) == 0);
  }
  for (unsigned tick = 1; tick <= 1800; ++tick) {
    CAPTURE(tick);
    CHECK(eager.advance(tick) == deferred.advance(tick));
    unsigned ignored{};
    REQUIRE(eager.read(0x1f801110, 4, ignored) == 0);
    // Reading target materializes counts without clearing target/overflow
    // flags.
    REQUIRE(eager.read(0x1f801108, 4, ignored) == 0);
    CHECK(eager.next_event(UINT32_MAX) == deferred.next_event(UINT32_MAX));
    if (!(tick % 113))
      for (unsigned i = 0; i < 6; ++i)
        for (unsigned offset : {0, 4, 8}) {
          unsigned a{}, b{};
          REQUIRE(eager.read(IopCounters::address(i) + offset, 4, a) == 0);
          REQUIRE(deferred.read(IopCounters::address(i) + offset, 4, b) == 0);
          CHECK(a == b);
        }
  }
}

TEST_CASE("RPC startup fallbacks cannot mask the first actual provider") {
  RpcRegistry registry;
  unsigned fallback_calls{}, guest_calls{}, duplicate_calls{};
  const auto fallback =
      registry.subscribe_fallback(0x12345678, &fallback_calls, echo);
  REQUIRE(fallback.active);
  auto old = registry.bind(0x12345678);
  REQUIRE(old);
  RpcRequest request{7, 0, 4, {std::byte{1}}, 1};
  REQUIRE(registry.call(*old, request));
  CHECK(fallback_calls == 1);
  auto guest = registry.subscribe(0x12345678, &guest_calls, echo);
  REQUIRE(guest.active);
  CHECK_FALSE(registry.call(*old, request));
  CHECK_FALSE(registry.unsubscribe(fallback));
  auto duplicate = registry.subscribe(0x12345678, &duplicate_calls, echo);
  CHECK_FALSE(duplicate.active);
  CHECK_FALSE(registry.unsubscribe(duplicate));
  CHECK_FALSE(
      registry.subscribe_fallback(0x12345678, &fallback_calls, echo).active);
  auto binding = registry.bind(0x12345678);
  REQUIRE(binding);
  REQUIRE(registry.call(*binding, request));
  CHECK(guest_calls == 1);
  CHECK(duplicate_calls == 0);
  CHECK(fallback_calls == 1);
  REQUIRE(registry.unsubscribe(guest));
  CHECK_FALSE(registry.bind(0x12345678)); // No silent HLE resurrection.
}

TEST_CASE("RPC specialization is explicit and bindings cannot survive reset") {
  RpcRegistry registry;
  unsigned calls = 0, other = 0;
  CHECK_FALSE(registry.bind(0x12345678));
  auto subscriptions = registry.subscribe(calls, RpcServiceList<0x12345678>{});
  REQUIRE(subscriptions[0].active);
  auto duplicate = registry.subscribe(0x12345678, &other, echo);
  CHECK_FALSE(duplicate.active);
  CHECK_FALSE(registry.unsubscribe(duplicate));
  auto binding = registry.bind(0x12345678);
  REQUIRE(binding);
  RpcRequest request{7, 0, 4, {std::byte{1}}, 1};
  REQUIRE(registry.call(*binding, request));
  CHECK(calls == 1);
  CHECK(other == 0);
  registry.reset();
  registry.subscribe<0x12345678>(other);
  CHECK_FALSE(registry.call(*binding, request));
}

TEST_CASE("IOP reset publishes readiness after the SDK clears old init flags") {
  ReEmotionMemoryViewV1 view{};
  EeDevices devices(view);
  SifPeerPort port(devices);
  auto peer = IopSifPeer::create({});
  REQUIRE(peer);
  const auto input = (*peer)->input();
  const auto output = (*peer)->output();
  REQUIRE(input.connect(input.owner, port) == 0);
  auto flags = [&] {
    unsigned value{};
    REQUIRE(port.read_register(4, value) == 0);
    return value;
  };
  auto clear = [&](unsigned value) {
    REQUIRE(devices.sif_registers().write_ee(4, value) == 0);
  };
  std::array<std::byte, 112> packet{};
  auto put = [&](unsigned at, unsigned value) {
    for (unsigned i = 0; i < 4; ++i)
      packet[at + i] = std::byte(value >> (i * 8));
  };
  put(0, 104);
  put(8, 0x80000003);
  const SifTransfer transfer{0x1000, 104, 0x44, packet};
  for (unsigned reboot = 0; reboot < 2; ++reboot) {
    CHECK(flags() == 0x70000);
    clear(0x40000);
    REQUIRE(output.accept_dma(output.owner, {&transfer, 1}) == 0);
    REQUIRE(input.poll(input.owner, port) == 0);
    CHECK(flags() == 0x30000);
    REQUIRE(input.poll(input.owner, port) == 0);
    CHECK(flags() == 0x30000);
    clear(0x10000);
    REQUIRE(input.poll(input.owner, port) == 0);
    CHECK(flags() == 0x20000);
    clear(0x20000);
    CHECK(flags() == 0);
    REQUIRE(input.poll(input.owner, port) == 0);
    CHECK(flags() == 0x70000);
    REQUIRE(input.poll(input.owner, port) == 0);
    clear(0x20000);
    REQUIRE(input.poll(input.owner, port) == 0);
    CHECK(flags() == 0x50000); // No implicit reassertion after boot completed.
    REQUIRE(port.write_register(4, 0x20000) == 0);
  }
  input.disconnect(input.owner);
}

TEST_CASE(
    "SIF command reinitialization routes replies to the replacement buffer") {
  std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  SifPeerPort port(devices);
  auto peer = IopSifPeer::create({});
  REQUIRE(peer);
  const auto input = (*peer)->input();
  const auto output = (*peer)->output();
  REQUIRE(input.connect(input.owner, port) == 0);
  auto send = [&](unsigned command, unsigned option, unsigned address) {
    std::array<std::byte, 32> packet{};
    auto put = [&](unsigned at, unsigned value) {
      for (unsigned i = 0; i < 4; ++i)
        packet[at + i] = std::byte(value >> (i * 8));
    };
    put(0, 20);
    put(8, command);
    put(12, option);
    put(16, address);
    const SifTransfer transfer{0x1000, 20, 0x44, packet};
    REQUIRE(output.accept_dma(output.owner, {&transfer, 1}) == 0);
    packet.fill(std::byte{0xff}); // Accepted packets are owned snapshots.
    REQUIRE(input.poll(input.owner, port) == 0);
  };
  send(0x80000002, 0, 0x2000);
  send(0x80000000, 0, 0xa0003000);
  send(0x80000002, 1, 0);
  REQUIRE(devices.write(0x1000c000, 4, 0x184) == 0);
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(ram[0x2000] == 0);
  CHECK(ram[0x3000] == 24);
  CHECK(ram[0x3008] == 1);
  CHECK(ram[0x300b] == 0x80);
  CHECK(ram[0x3014] == 1);
  input.disconnect(input.owner);
}
TEST_CASE("IRX relocations are validated before installation") {
  auto image = iop::parse_irx(fixture());
  REQUIRE_MESSAGE(image.has_value(), (image ? "" : image.error().message));
  CHECK_FALSE(image->relocations.empty());
  std::vector<std::byte> ram(iop::ram_bytes, std::byte{0x55});
  auto installed = iop::install_irx(*image, ram, 0x20000);
  REQUIRE(installed);
  CHECK(installed->entry == image->entry + 0x20000);
  CHECK(installed->imports.size() == 3);
  auto broken = *image;
  broken.relocations.push_back({iop::ram_bytes, 2, 0});
  const auto before = ram;
  CHECK_FALSE(iop::install_irx(broken, ram, 0x40000));
  CHECK(ram == before);
  auto annotations = *image;
  for (auto &segment : annotations.segments)
    segment.flags |= 0x10000030; // GP-relative, mergeable string data.
  REQUIRE(iop::install_irx(annotations, ram, 0x40000));
  annotations.segments.back().flags |= 0x400; // Unsupported TLS storage.
  const auto annotated_before = ram;
  CHECK_FALSE(iop::install_irx(annotations, ram, 0x60000));
  CHECK(ram == annotated_before);
}
TEST_CASE("IRX load memory reserves unsectioned BSS before later modules") {
  auto bytes = fixture();
  auto original = iop::parse_irx(bytes);
  REQUIRE(original);
  const auto table = static_cast<unsigned>((bytes.size() + 15) & ~15u);
  bytes.resize(table + 32);
  const auto put = [&](unsigned at, unsigned value) {
    for (unsigned n = 0; n < 4; ++n)
      bytes[at + n] = std::byte(value >> (8 * n));
  };
  put(28, table);
  put(40, 52 | (32u << 16));
  // Preserve the section-header entry size in the high half.
  put(44, 1 | (40u << 16));
  put(table, 1);
  put(table + 20, original->memory + 0x8000);
  put(table + 24, 6);
  put(table + 28, 16);
  auto image = iop::parse_irx(bytes);
  REQUIRE(image);
  CHECK(image->memory == original->memory + 0x8000);
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry);
  REQUIRE(runtime);
  auto first = (*runtime)->load(bytes);
  auto second = (*runtime)->load(fixture());
  REQUIRE(first);
  REQUIRE(second);
  auto a = (*runtime)->module(*first), b = (*runtime)->module(*second);
  REQUIRE(a);
  REQUIRE(b);
  CHECK(b->base >= a->base + image->memory);
  auto bss = (*runtime)->memory(a->base + original->memory, 0x8000);
  REQUIRE(bss);
  CHECK(std::all_of(bss->begin(), bss->end(),
                    [](auto v) { return v == std::byte{}; }));
  put(table + 20, iop::ram_bytes + 1);
  CHECK_FALSE(iop::parse_irx(bytes));
  put(table + 20, 16);
  put(table + 16, 17);
  CHECK_FALSE(iop::parse_irx(bytes));
  put(table + 16, 0);
  put(table + 28, 3);
  CHECK_FALSE(iop::parse_irx(bytes));
}
TEST_CASE("SIF other-data copies actual mirrored IOP RAM without replay") {
  std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES, 0x55);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  SifPeerPort port(devices);
  auto peer = IopSifPeer::create({});
  REQUIRE(peer);
  const auto input = (*peer)->input();
  const auto output = (*peer)->output();
  REQUIRE(input.connect(input.owner, port) == 0);
  std::array<std::byte, 64> packet{};
  auto put = [&](unsigned at, unsigned value) {
    for (unsigned n = 0; n < 4; ++n)
      packet[at + n] = std::byte(value >> (8 * n));
  };
  auto send = [&](unsigned size) {
    put(0, size);
    const SifTransfer transfer{0x1000, size, 0x44, packet};
    REQUIRE(output.accept_dma(output.owner, {&transfer, 1}) == 0);
    packet.fill(std::byte{0xff});
    return input.poll(input.owner, port);
  };
  put(8, 0x80000002);
  put(16, 0x2000);
  REQUIRE(send(20) == 0);
  packet.fill(std::byte{});
  put(8, 0x80000002);
  put(12, 1);
  REQUIRE(send(16) == 0);
  REQUIRE(devices.write(0x1000c000, 4, 0x184) == 0);
  REQUIRE(input.poll(input.owner, port) == 0);
  const std::array<std::byte, 16> source{
      std::byte{0x78}, std::byte{0x56}, std::byte{0x34}, std::byte{0x12},
      std::byte{0xef}, std::byte{0xcd}, std::byte{0xab}};
  const SifTransfer upload{0x10000, 16, 0, source};
  REQUIRE(output.accept_dma(output.owner, {&upload, 1}) == 0);
  REQUIRE(input.poll(input.owner, port) == 0);
  packet.fill(std::byte{});
  put(8, 0x8000000c);
  put(16, 7);
  put(20, 0x5000);
  put(24, 9);
  put(28, 0x6000);
  put(32, 0xffe10000);
  put(36, 0xa0004001);
  put(40, 7);
  SUBCASE("accepted bytes and completion identities are retained") {
    REQUIRE(send(64) == 0);
    CHECK(ram[0x4001] == 0x55); // Effects await the queued SIF0 receive.
    REQUIRE(devices.write(0x1000c000, 4, 0x184) == 0);
    REQUIRE(input.poll(input.owner, port) == 0);
    for (unsigned n = 0; n < 7; ++n)
      CHECK(ram[0x4001 + n] == std::to_integer<unsigned>(source[n]));
    CHECK(ram[0x4000] == 0x55);
    CHECK(ram[0x4008] == 0x55);
    CHECK(ram[0x2010] == 7);
    CHECK(ram[0x2018] == 9);
    CHECK(ram[0x2020] == 12); // RPC_END.cid = SIF_CMD_RPC_RDATA.
    const auto before = ram;
    REQUIRE(input.poll(input.owner, port) == 0);
    CHECK(ram == before);
  }
  SUBCASE("a RAM-end crossing fails before any EE write") {
    put(32, 0xffffffff);
    put(40, 2);
    const auto before = ram;
    CHECK(send(64) != 0);
    CHECK(ram == before);
    CHECK_FALSE((*peer)->error().empty());
  }
  input.disconnect(input.owner);
}
namespace {
constexpr std::array<unsigned, 9> cycle_words{
    0x34080064, 0x34090007, 0x0109001b, // 100 / 7
    0x00001012, 0x03e00008, 0,          // mflo v0; jr ra; slot
    0x34020000, 0x03e00008, 0};         // callback
std::vector<std::byte> cycle_irx() {
  // Minimal ELF32 IRX: null, module header, executable text. No relocation,
  // import, host toolchain or installed SDK dependency for this boundary test.
  std::vector<std::byte> bytes(212 + sizeof(cycle_words));
  const auto put = [&](unsigned at, unsigned value) {
    for (unsigned n = 0; n < 4; ++n)
      bytes[at + n] = std::byte(value >> (8 * n));
  };
  std::memcpy(bytes.data(), "\177ELF\1\1\1", 7);
  put(16, 0x0008ff80);
  put(20, 1);
  put(32, 52);
  put(40, 52);
  put(44, 40u << 16);
  put(48, 3);
  put(96, 0x70000080);
  put(108, 172);
  put(112, 40);
  put(136, 1);
  put(140, 6);
  put(148, 212);
  put(152, sizeof(cycle_words));
  put(164, 4);
  std::memcpy(bytes.data() + 198, "cycles", 7);
  for (unsigned n = 0; n < cycle_words.size(); ++n)
    put(212 + 4 * n, cycle_words[n]);
  return bytes;
}
// A constant-word native-entry mock exercises the owner credit/dispatch
// contract. The real generated entry is separately covered by the PSS run.
thread_local IopRuntime::Impl *cycle_owner;
unsigned cycle_native(ReEmotionIopMachineV1 *m, ReEmotionIopCpuV1 *s) {
  cycle_owner = static_cast<IopRuntime::Impl *>(m->owner);
  while (m->remaining) {
    const auto offset = s->pc - m->module_base;
    if (offset % 4 || offset / 4 >= cycle_words.size())
      return 1;
    const auto status = iop::execute_word(*m, *s, cycle_words[offset / 4]);
    if (status)
      return status;
  }
  return 0;
}
} // namespace
TEST_CASE("IOP peer preserves owed CPU credit until its fixed event fence") {
  ReEmotionMemoryViewV1 view{};
  EeDevices devices(view);
  SifPeerPort port(devices);
  auto peer = IopSifPeer::create({});
  REQUIRE(peer);
  const auto input = (*peer)->input();
  const auto output = (*peer)->output();
  REQUIRE(input.connect(input.owner, port) == 0);
  auto &p = *static_cast<IopSifPeer::Impl *>(input.owner);
  auto bytes = cycle_irx();
  const unsigned words[]{0x25080001, 0x1000fffe, 0}; // Increment; branch; slot.
  for (unsigned n = 0; n < 3; ++n)
    for (unsigned byte = 0; byte < 4; ++byte)
      bytes[212 + 4 * n + byte] = std::byte(words[n] >> (8 * byte));
  auto module = p.iop->load(bytes);
  REQUIRE(module);
  REQUIRE(p.iop->start(*module));
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->time_ticks() == 0);
  CHECK(p.iop->stats().retired == 0);
  CHECK(input.next_event(input.owner, 0) == 65536);
  for (auto cost : {64u, 32000u, 65535u}) {
    REQUIRE(devices.advance(cost));
    REQUIRE(input.poll(input.owner, port) == 0);
    CHECK(input.observe_intc(input.owner, port, cost));
    CHECK(input.next_event(input.owner, cost) == 65536);
    CHECK(p.iop->time_ticks() == 0);
    CHECK(p.iop->stats().retired == 0); // Credit is owed, not idle/retired.
  }
  CHECK_FALSE(input.observe_intc(input.owner, port, 65536));
  REQUIRE(devices.advance(65536));
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->time_ticks() == 1024);
  CHECK(p.iop->stats().retired == 1024);
  CHECK(input.next_event(input.owner, 65536) == 131072);
  CHECK_FALSE(input.observe_intc(input.owner, port, 64)); // No backward proof.
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->stats().retired == 1024); // No double-charged catchup.

  // Same-value accepted EE writes must still notify the IOP, unlike reads,
  // rejected writes or IOP-side communication register updates.
  const auto generation = port.ee_register_writes();
  REQUIRE(port.write_register(2, 0x1000) == 0);
  CHECK(port.ee_register_writes() == generation);
  CHECK(devices.sif_registers().write_ee(2, 0) != 0);
  CHECK(port.ee_register_writes() == generation);
  REQUIRE(devices.advance(65600));
  REQUIRE(devices.sif_registers().write_ee(1, 0) == 0);
  CHECK(port.ee_register_writes() == generation + 1);
  CHECK_FALSE(input.observe_intc(input.owner, port, 65600));
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->time_ticks() == 1025);
  CHECK(p.iop->stats().retired == 1025);

  // A copied SIF packet takes effect before the next CPU quantum.
  std::array<std::byte, 32> packet{};
  const auto put = [&](unsigned at, unsigned value) {
    for (unsigned byte = 0; byte < 4; ++byte)
      packet[at + byte] = std::byte(value >> (byte * 8));
  };
  put(0, 20);
  put(8, 0x80000002);
  put(16, 0x2000);
  const SifTransfer transfer{0x1000, 20, 0x44, packet};
  REQUIRE(output.accept_dma(output.owner, {&transfer, 1}) == 0);
  REQUIRE(devices.advance(65664));
  CHECK_FALSE(input.observe_intc(input.owner, port, 65664));
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.ee_buffer == 0x2000);
  CHECK(p.iop->time_ticks() == 1026);
  CHECK(p.iop->stats().retired == 1026);

  // The shared drive may reset independently of an IOP CPU turn.
  p.drive->reset();
  REQUIRE(devices.advance(65728));
  CHECK_FALSE(input.observe_intc(input.owner, port, 65728));
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->time_ticks() == 1027);
  CHECK(p.iop->stats().retired == 1027);
  input.disconnect(input.owner);
}

TEST_CASE("IOP peer batches stop at real counter events before the quantum") {
  ReEmotionMemoryViewV1 view{};
  EeDevices devices(view);
  SifPeerPort port(devices);
  auto peer = IopSifPeer::create({});
  REQUIRE(peer);
  const auto input = (*peer)->input();
  REQUIRE(input.connect(input.owner, port) == 0);
  auto &p = *static_cast<IopSifPeer::Impl *>(input.owner);
  auto bytes = cycle_irx();
  const unsigned words[]{
      0x3c081f80, 0x34090028, 0xad091108, // Counter0 target40.
      0x34090058, 0xad091104,             // Reset/target IRQ/repeat at tick4.
      0x340a0010, 0xad0a1074,             // Unmask counter0.
      0x1000ffff, 0};                     // Busy branch and slot.
  for (unsigned n = 0; n < 9; ++n)
    for (unsigned byte = 0; byte < 4; ++byte)
      bytes[212 + 4 * n + byte] = std::byte(words[n] >> (8 * byte));
  auto module = p.iop->load(bytes);
  REQUIRE(module);
  REQUIRE(p.iop->start(*module));
  REQUIRE(input.poll(input.owner, port) == 0);
  REQUIRE(devices.advance(7 * 64));
  REQUIRE(devices.sif_registers().write_ee(1, 0) == 0); // Early owner turn.
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->time_ticks() == 7);
  CHECK(p.iop->next_event_deadline() == 44);
  CHECK(input.next_event(input.owner, 7 * 64) == 44 * 64);
  REQUIRE(devices.advance(44 * 64 - 1));
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->time_ticks() == 7);
  CHECK(input.observe_intc(input.owner, port, 44 * 64 - 1));
  CHECK_FALSE(input.observe_intc(input.owner, port, 44 * 64));
  REQUIRE(devices.advance(44 * 64));
  REQUIRE(input.poll(input.owner, port) == 0);
  CHECK(p.iop->time_ticks() == 44);
  CHECK(p.iop->stats().retired == 44);
  input.disconnect(input.owner);
}

TEST_CASE("IOP cycle credit is independent of retirement at tiny quotas") {
  const auto bytes = cycle_irx();
  for (bool force : {false, true})
    for (unsigned quota : {1u, 7u, 8u, 40u, 41u, 64u}) {
      CAPTURE(force);
      CAPTURE(quota);
      RpcRegistry registry;
      const IopNativeModule native{bytes, cycle_native};
      auto made = IopRuntime::create(registry, {&native, 1}, force);
      REQUIRE(made);
      auto &runtime = **made;
      auto id = runtime.load(bytes);
      REQUIRE_MESSAGE(id, (id ? "" : id.error().message));
      REQUIRE(runtime.start(*id));
      while (runtime.time_ticks() < 46) {
        const auto before = runtime.time_ticks();
        const auto count = std::min<std::uint64_t>(quota, 46 - before);
        REQUIRE(runtime.advance_time(before + count, count));
        CHECK(runtime.time_ticks() == before + count);
        CHECK_FALSE(runtime.module(*id)->entry_completed);
        if (runtime.time_ticks() >= 3 && runtime.time_ticks() < 44)
          CHECK(runtime.stats().retired == 3);
      }
      CHECK(runtime.stats().retired == 6);
      REQUIRE(runtime.advance(1));
      CHECK(runtime.module(*id)->entry_completed);
      CHECK(runtime.module(*id)->result == 14);
      CHECK(runtime.stats().retired == 6);
      CHECK(runtime.stats().native_retired == (force ? 0 : 6));
      CHECK(runtime.stats().interpreted_retired == (force ? 6 : 0));
      runtime.reset();
      CHECK(runtime.time_ticks() == 0);
      CHECK_FALSE(runtime.has_work());
    }
}
TEST_CASE("IOP long instruction preserves device deadlines before callbacks") {
  const auto bytes = cycle_irx();
  RpcRegistry registry;
  const IopNativeModule native{bytes, cycle_native};
  auto made = IopRuntime::create(registry, {&native, 1});
  REQUIRE(made);
  auto &runtime = **made;
  auto id = runtime.load(bytes);
  REQUIRE(id);
  REQUIRE(runtime.start(*id));
  REQUIRE(runtime.advance(3));
  REQUIRE(cycle_owner);
  auto &p = *cycle_owner;
  CHECK(p.instruction_debt == 40);
  CHECK(runtime.next_deadline() == 43);
  const auto external = runtime.next_event_deadline();
  CHECK((external == 0 || external > 43));
  const auto base = runtime.module(*id)->base;
  // A real counter IRQ lands inside DIVU's outstanding charge.
  REQUIRE(p.counters.write(0x1f801104, 4, 0x10) == 0);
  REQUIRE(p.counters.write(0x1f801108, 4, 7) == 0);
  p.interrupt_mask = 1u << 4;
  p.interrupt_handlers[4] = {*id, base + 24, 0, 0, 1};
  CHECK(runtime.next_deadline() == 10);
  CHECK(runtime.next_event_deadline() == 10);
  REQUIRE(runtime.advance(7));
  CHECK(runtime.time_ticks() == 10);
  CHECK((p.interrupt_status & (1u << 4)) != 0);
  CHECK_FALSE(p.callback);
  CHECK(p.instruction_debt == 33);
  CHECK(runtime.next_event_deadline() != 43);
  CHECK_FALSE(runtime.try_advance_idle_exact(42, 32));
  REQUIRE(runtime.advance(32));
  CHECK_FALSE(p.callback);
  CHECK(p.instruction_debt == 1);
  REQUIRE(runtime.advance(1));
  CHECK(p.instruction_debt == 0);
  CHECK(runtime.stats().retired == 3);
  REQUIRE(runtime.advance(1));
  REQUIRE(p.callback);
  CHECK(p.callback->cpu.pc == base + 28);
  CHECK(p.ready_head->cpu.pc == base + 12);
  REQUIRE(runtime.advance(10));
  CHECK(runtime.module(*id)->entry_completed);
  CHECK(runtime.module(*id)->result == 14);
  CHECK(runtime.stats().retired == 9);
  CHECK(runtime.stats().interpreted_retired == 0);
  runtime.reset();
  CHECK(p.instruction_debt == 0);
  CHECK(p.active_machine == nullptr);
}
TEST_CASE("IOP zero quota and reset do not hide a partial instruction charge") {
  const auto bytes = cycle_irx();
  RpcRegistry registry;
  const IopNativeModule native{bytes, cycle_native};
  auto made = IopRuntime::create(registry, {&native, 1});
  REQUIRE(made);
  auto &runtime = **made;
  auto id = runtime.load(bytes);
  REQUIRE(id);
  REQUIRE(runtime.start(*id));
  REQUIRE(runtime.advance(3));
  REQUIRE(cycle_owner);
  auto &p = *cycle_owner;
  CHECK(p.instruction_debt == 40);
  REQUIRE(runtime.advance_time(43, 0));
  CHECK(runtime.time_ticks() == 3);
  CHECK(p.instruction_debt == 40);
  REQUIRE(runtime.advance_time(43, 1));
  CHECK(runtime.time_ticks() == 4);
  CHECK(p.instruction_debt == 39);
  CHECK(runtime.stats().retired == 3);
  runtime.reset();
  CHECK(p.instruction_debt == 0);
  REQUIRE(runtime.advance(43));
  CHECK(runtime.time_ticks() == 43);
  CHECK(runtime.stats().retired == 3);
  CHECK_FALSE(runtime.has_work());
}
TEST_CASE("IOP HLE service charges retain measured paths and actual effects") {
  RpcRegistry registry;
  IopRuntime::Impl p(registry);
  auto &t = p.threads[7];
  t.id = 7;
  t.cpu.gpr[31] = 0x3000;
  std::uint32_t cycles{};
  auto call = [&](const char *library, unsigned ordinal, unsigned a = 0,
                  unsigned b = 0, unsigned c = 0) {
    t.cpu.gpr[4] = a;
    t.cpu.gpr[5] = b;
    t.cpu.gpr[6] = c;
    REQUIRE(p.invoke(t, {1, ordinal, library, 0x0101}, cycles));
    CHECK(t.cpu.pc == 0x3000);
  };
  call("thbase", 20);
  CHECK(t.cpu.gpr[2] == 7);
  CHECK(cycles == 32);
  call("intrman", 17, 0x2000);
  CHECK(iop_get(p.ram, 0x2000) == 1);
  CHECK(cycles == 12);
  call("intrman", 17, 0x2000);
  CHECK(iop_get(p.ram, 0x2000) == 0);
  CHECK(cycles == 13);
  call("intrman", 18, 1);
  CHECK(cycles == 7);
  p.semaphores.emplace(1, IopRuntime::Impl::Sema{0, 1, {}});
  call("thsemap", 6, 1);
  CHECK(cycles == 70);
  call("thsemap", 6, 1);
  CHECK(cycles == 70);
  CHECK(t.cpu.gpr[2] == UINT32_MAX);
  call("thsemap", 8, 1);
  CHECK(cycles == 88);
  call("thsemap", 9, 1);
  CHECK(cycles == 64);
  CHECK(t.cpu.gpr[2] == UINT32_MAX);
  call("thsemap", 6, 1);
  call("thsemap", 9, 1);
  CHECK(cycles == 63);
  call("thsemap", 8, 1); // Actual blocking CPU work is not measured.
  CHECK(cycles == 1);
  CHECK(t.wait == IopRuntime::Impl::Wait::semaphore);
  call("thsemap", 6, 1); // Wake path is not the no-waiter70-cycle path.
  CHECK(cycles == 1);
  CHECK(t.wait == IopRuntime::Impl::Wait::ready);
  std::fill_n(p.ram.begin() + 0x14000, 8192, std::byte{0x65});
  // Captured raw windows minus empty25 plus import-path JR/NOP2.
  constexpr unsigned lengths[] = {0, 16, 64, 256, 2048, 8192};
  constexpr unsigned copied[] = {25, 41, 77, 221, 1565, 6173};
  constexpr unsigned filled[] = {14, 78, 270, 1038, 8206, 32782};
  for (unsigned n = 0; n < 6; ++n) {
    call("sysclib", 12, 0x10000, 0x14000, lengths[n]);
    CHECK(cycles == copied[n]);
    CHECK(std::equal(p.ram.begin() + 0x10000,
                     p.ram.begin() + 0x10000 + lengths[n],
                     p.ram.begin() + 0x14000));
    call("sysclib", 14, 0x10000, 0x5a, lengths[n]);
    CHECK(cycles == filled[n]);
    CHECK(std::all_of(p.ram.begin() + 0x10000,
                      p.ram.begin() + 0x10000 + lengths[n],
                      [](auto v) { return v == std::byte{0x5a}; }));
  }
  // Source-counted byte and residual-word paths, distinct from captured rows.
  call("sysclib", 12, 0x10001, 0x14001, 5);
  CHECK(cycles == 48);
  call("sysclib", 12, 0x10000, 0x14000, 20);
  CHECK(cycles == 50);
  call("sysclib", 14, 0x10000, 0, 20);
  CHECK(cycles == 43);
  call("sysclib", 14, 0x10001, 0, 5);
  CHECK(cycles == 38);
  CHECK(p.ram[0x10005] == std::byte{});
  // Original BIOS memmove byte loops and bcopy/bzero wrapper instruction
  // counts.
  call("sysclib", 13, 0x10000, 0x14000, 0);
  CHECK(cycles == 11);
  call("sysclib", 13, 0x14000, 0x10000, 0);
  CHECK(cycles == 12);
  std::fill_n(p.ram.begin() + 0x10000, 6, std::byte{0x35});
  p.ram[0x10005] = std::byte{0x55};
  call("sysclib", 13, 0x10001, 0x10000, 6);
  CHECK(cycles == 48);
  CHECK(p.ram[0x10006] == std::byte{0x55}); // Backward overlapping move.
  call("sysclib", 16, 0x10001, 0x11000, 6);
  CHECK(cycles == 58);
  CHECK(p.ram[0x11005] == std::byte{0x55});
  call("sysclib", 17, 0x11001, 5);
  CHECK(cycles == 47);
  CHECK(std::all_of(p.ram.begin() + 0x11001, p.ram.begin() + 0x11006,
                    [](auto value) { return value == std::byte{}; }));
  const auto before = p.ram;
  t.cpu.gpr[4] = p.ram.size() - 4;
  t.cpu.gpr[5] = 0x5a;
  t.cpu.gpr[6] = 8;
  CHECK_FALSE(p.invoke(t, {1, 14, "sysclib", 0x0101}, cycles));
  CHECK(p.ram == before); // Failed validation does not partially fill.
}
TEST_CASE(
    "IOP actual guest providers do not receive a second HLE body charge") {
  RpcRegistry registry;
  IopRuntime::Impl p(registry);
  auto &t = p.threads[1];
  t.cpu.gpr[31] = 0x3000;
  t.cpu.gpr[4] = 0x10000;
  t.cpu.gpr[5] = 0x5a;
  t.cpu.gpr[6] = 8192;
  iop::IrxLibrary provider{"sysclib", 0x0101, 0x2000, {}, {}};
  provider.functions.resize(15, 0x4000);
  p.libraries.emplace("sysclib", IopRuntime::Impl::Library{1, provider});
  iop_put(p.ram, 0x2008, 0x0101);
  iop_put(p.ram, 0x2000 + 20 + 14 * 4, 0x4000);
  std::uint32_t cycles{};
  REQUIRE(p.invoke(t, {1, 14, "sysclib", 0x0101}, cycles));
  CHECK(cycles == 1);
  CHECK(t.cpu.pc == 0x4000);
  CHECK(p.ram[0x10000] == std::byte{}); // Body still belongs to guest CPU.
}
TEST_CASE("IOP HLE cycle remainder respects EE targets device IRQ and reset") {
  const auto bytes = cycle_irx();
  RpcRegistry registry;
  const IopNativeModule native{bytes, cycle_native};
  auto made = IopRuntime::create(registry, {&native, 1});
  REQUIRE(made);
  auto &runtime = **made;
  auto id = runtime.load(bytes);
  REQUIRE(id);
  REQUIRE(runtime.start(*id));
  REQUIRE(runtime.advance(1));
  REQUIRE(cycle_owner);
  auto &p = *cycle_owner;
  const auto base = runtime.module(*id)->base;
  auto &t = *p.ready_head;
  t.cpu.gpr[31] = base + 12;
  p.gates.emplace(base + 4, IopRuntime::Impl::Gate{*id, 20, "thbase", 0x0101});
  p.counters.advance(1);
  REQUIRE(p.counters.write(0x1f801104, 4, 0x10) == 0);
  REQUIRE(p.counters.write(0x1f801108, 4, 7) == 0);
  p.interrupt_mask = 1u << 4;
  p.interrupt_handlers[4] = {*id, base + 24, 0, 0, 1};
  REQUIRE(runtime.advance_time(2, 1));
  CHECK(runtime.time_ticks() == 2);
  CHECK(p.instruction_debt == 31);
  CHECK(t.cpu.pc == base + 12);
  CHECK(t.cpu.gpr[2] == t.id);
  CHECK(runtime.stats().retired == 1);
  REQUIRE(runtime.advance_time(33, 0));
  CHECK(p.instruction_debt == 31);
  CHECK_FALSE(runtime.try_advance_idle_exact(33, 31));
  REQUIRE(runtime.advance_time(8, 6));
  CHECK(runtime.time_ticks() == 8);
  CHECK(p.instruction_debt == 25);
  CHECK((p.interrupt_status & (1u << 4)) != 0);
  CHECK_FALSE(p.callback);
  REQUIRE(runtime.advance_time(33, 25));
  CHECK(p.instruction_debt == 0);
  CHECK_FALSE(p.callback);
  CHECK(runtime.stats().retired == 1);
  REQUIRE(runtime.advance_time(34, 1));
  REQUIRE(p.callback);
  CHECK(t.cpu.pc == base + 12); // Callback only after complete service cost.
  runtime.reset();
  CHECK(p.instruction_debt == 0);
  CHECK_FALSE(runtime.has_work());
}
TEST_CASE(
    "IOP long HLE copy is charged once across small credit and source writes") {
  const auto bytes = cycle_irx();
  RpcRegistry registry;
  const IopNativeModule native{bytes, cycle_native};
  auto made = IopRuntime::create(registry, {&native, 1});
  REQUIRE(made);
  auto &runtime = **made;
  auto id = runtime.load(bytes);
  REQUIRE(id);
  REQUIRE(runtime.start(*id));
  REQUIRE(runtime.advance(1));
  REQUIRE(cycle_owner);
  auto &p = *cycle_owner;
  auto &t = *p.ready_head;
  const auto base = runtime.module(*id)->base;
  t.cpu.gpr[31] = base + 12;
  t.cpu.gpr[4] = 0x180000;
  t.cpu.gpr[5] = 0x190000;
  t.cpu.gpr[6] = 8192;
  std::fill_n(p.ram.begin() + 0x190000, 8192, std::byte{0x65});
  p.gates.emplace(base + 4, IopRuntime::Impl::Gate{*id, 12, "sysclib", 0x0101});
  REQUIRE(runtime.advance_time(2, 1));
  CHECK(p.instruction_debt == 6172);
  CHECK(runtime.stats().retired == 1);
  std::fill_n(p.ram.begin() + 0x190000, 8192, std::byte{0x33});
  REQUIRE(runtime.advance_time(6174, 0));
  CHECK(p.instruction_debt == 6172);
  CHECK_FALSE(runtime.try_advance_idle_exact(6174, 6172));
  for (unsigned credit : {1u, 7u, 4096u, 2068u}) {
    const auto now = runtime.time_ticks();
    REQUIRE(runtime.advance_time(now + credit, credit));
    CHECK(runtime.time_ticks() == now + credit);
    CHECK(runtime.stats().retired == 1);
    CHECK(t.cpu.pc == base + 12);
  }
  CHECK(runtime.time_ticks() == 6174);
  CHECK(p.instruction_debt == 0);
  CHECK(std::all_of(p.ram.begin() + 0x180000, p.ram.begin() + 0x182000,
                    [](auto value) { return value == std::byte{0x65}; }));
  t.cpu.pc = base + 4;
  REQUIRE(runtime.advance(1));
  CHECK(p.instruction_debt == 6172);
  runtime.reset();
  CHECK(p.instruction_debt == 0);
  REQUIRE(runtime.advance_time(8, 8));
  CHECK(runtime.time_ticks() == 8);
  CHECK_FALSE(runtime.has_work());
}
TEST_CASE("IOP alarm occupancy follows capacity rearm cancellation and stale "
          "callbacks") {
  const auto bytes = cycle_irx();
  RpcRegistry registry;
  const IopNativeModule native{bytes, cycle_native};
  auto made = IopRuntime::create(registry, {&native, 1});
  REQUIRE(made);
  auto &runtime = **made;
  auto id = runtime.load(bytes);
  REQUIRE(id);
  REQUIRE(runtime.start(*id));
  REQUIRE(runtime.advance(1));
  REQUIRE(cycle_owner);
  auto &p = *cycle_owner;
  auto &t = *p.ready_head;
  const auto base = runtime.module(*id)->base;
  t.cpu.gpr[31] = base + 12;
  std::uint32_t cycles{};
  auto arm = [&](unsigned delay, unsigned argument) {
    iop_put(p.ram, 0x180000, delay);
    iop_put(p.ram, 0x180004, 0);
    t.cpu.gpr[4] = 0x180000;
    t.cpu.gpr[5] = base + 24;
    t.cpu.gpr[6] = argument;
    REQUIRE(p.invoke(t, {*id, 35, "thbase", 0x0101}, cycles));
    return t.cpu.gpr[2];
  };
  auto cancel = [&](unsigned argument) {
    t.cpu.gpr[4] = base + 24;
    t.cpu.gpr[5] = argument;
    REQUIRE(p.invoke(t, {*id, 37, "thbase", 0x0101}, cycles));
    return t.cpu.gpr[2];
  };
  CHECK(p.alarm_count == 0);
  for (unsigned n = 0; n < 64; ++n) {
    CHECK(arm(50, n) == 0);
    CHECK(p.alarm_count == n + 1);
  }
  CHECK(arm(50, 64) == UINT32_MAX);
  CHECK(p.alarm_count == 64);
  CHECK(cancel(64) == std::uint32_t(-105));
  CHECK(p.alarm_count == 64);
  for (unsigned n = 64; n; --n) {
    CHECK(cancel(n - 1) == 0);
    CHECK(p.alarm_count == n - 1);
  }
  CHECK(arm(0, 70) == 0);
  REQUIRE(runtime.advance(3));
  REQUIRE(p.callback);
  CHECK(p.callback->cpu.pc == IopRuntime::Impl::callback_return);
  CHECK(p.alarm_count == 1);
  p.callback->cpu.gpr[2] =
      10; // Exercise a repeating return after real callback words.
  REQUIRE(runtime.advance(1));
  CHECK_FALSE(p.callback);
  CHECK(p.alarm_count == 1);
  CHECK_FALSE(p.alarms[0]->queued);
  CHECK(p.alarms[0]->handler.due_tick == 14);
  CHECK(cancel(70) == 0);
  CHECK(p.alarm_count == 0);
  CHECK(arm(0, 71) == 0);
  REQUIRE(runtime.advance(3));
  REQUIRE(p.callback);
  const auto old = p.callback->alarm_generation;
  CHECK(cancel(71) == 0);
  CHECK(p.alarm_count == 0);
  CHECK(arm(50, 72) == 0);
  CHECK(p.alarm_count == 1);
  CHECK(p.alarms[0]->handler.generation != old);
  p.callback->cpu.gpr[2] = 0;
  REQUIRE(runtime.advance(1));
  CHECK_FALSE(p.callback);
  CHECK(p.alarm_count == 1);
  CHECK_FALSE(p.alarms[0]->queued);
  runtime.reset();
  CHECK(p.alarm_count == 0);
  CHECK(std::none_of(p.alarms.begin(), p.alarms.end(),
                     [](const auto &alarm) { return bool(alarm); }));
}
TEST_CASE("IOP device observations use consumed credit within a native call") {
  RpcRegistry registry;
  IopRuntime::Impl p(registry);
  p.ticks = 3;
  p.counters.advance(3);
  ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                sizeof(ReEmotionIopMachineV1),
                                &p,
                                IopRuntime::Impl::read,
                                IopRuntime::Impl::write,
                                0x10000,
                                1024,
                                100,
                                0,
                                0};
  p.active_machine = &machine;
  p.active_credit = 100;
  machine.remaining = 59; // One completed DIVU before the device read.
  unsigned count{};
  REQUIRE(machine.read(&p, 0x1f801100, 4, &count) == 0);
  CHECK(count == 44);
  CHECK(p.ticks == 3); // Owner accounting is published only at native return.
  REQUIRE(machine.write(&p, 0x1f801104, 4, 0) == 0);
  machine.remaining = 58;
  REQUIRE(machine.read(&p, 0x1f801100, 4, &count) == 0);
  CHECK(count == 1);
  p.active_machine = nullptr;
}
TEST_CASE(
    "Generated IOP multiply and divide debit cycles without partial effects") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_NATIVE_HOST_ELF");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  auto package = load_host_package(
      *bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      default_hle_exports());
  REQUIRE(package);
  REQUIRE(package->iop_modules().size() == 1);
  const auto &native = package->iop_modules().front();
  auto irx = iop::parse_irx(native.source);
  REQUIRE(irx);
  const std::array<std::byte, 16> pattern{
      std::byte{0x18}, std::byte{0}, std::byte{9}, std::byte{1},
      std::byte{0x19}, std::byte{0}, std::byte{9}, std::byte{1},
      std::byte{0x1a}, std::byte{0}, std::byte{9}, std::byte{1},
      std::byte{0x1b}, std::byte{0}, std::byte{9}, std::byte{1}};
  unsigned offset = UINT32_MAX;
  for (const auto &segment : irx->segments) {
    const auto at = std::search(segment.bytes.begin(), segment.bytes.end(),
                                pattern.begin(), pattern.end());
    if (at != segment.bytes.end())
      offset = segment.address + (at - segment.bytes.begin());
  }
  REQUIRE(offset != UINT32_MAX);
  // Independent literal arithmetic, including zero divisors and signed
  // overflow.
  struct Example {
    unsigned a, b, mhi, mlo, umhi, umlo, dhi, dlo, udhi, udlo;
  };
  const std::array<Example, 4> examples{
      {{100, 7, 0, 700, 0, 700, 2, 14, 2, 14},
       {0xfffffff9, 3, 0xffffffff, 0xffffffeb, 2, 0xffffffeb, 0xffffffff,
        0xfffffffe, 0, 0x55555553},
       {0x80000000, 0xffffffff, 0, 0x80000000, 0x7fffffff, 0x80000000, 0,
        0x80000000, 0x80000000, 0},
       {0xfffffff9, 0, 0, 0, 0, 0, 0xfffffff9, 1, 0xfffffff9, 0xffffffff}}};
  for (unsigned op = 0; op < 4; ++op)
    for (const auto &e : examples)
      for (bool short_budget : {false, true}) {
        CAPTURE(op);
        CAPTURE(e.a);
        CAPTURE(e.b);
        CAPTURE(short_budget);
        const unsigned cycles = op < 2 ? 8 : 41;
        ReEmotionIopCpuV1 cpu{};
        cpu.pc = 0x10000 + offset + op * 4;
        cpu.gpr[8] = e.a;
        cpu.gpr[9] = e.b;
        cpu.hi = 0x1234;
        cpu.lo = 0x5678;
        cpu.load_pending = 1;
        cpu.load_reg = 8;
        cpu.load_value = 42;
        cpu.branch_pending = 1;
        cpu.branch_target = 0x10000 + offset;
        cpu.branch_pc = cpu.pc - 4;
        auto expected = cpu;
        ReEmotionIopMachineV1 machine{
            REEMOTION_IOP_MACHINE_LAYOUT,
            sizeof(ReEmotionIopMachineV1),
            nullptr,
            [](void *, unsigned, unsigned, unsigned *) -> unsigned {
              return 4;
            },
            [](void *, unsigned, unsigned, unsigned) -> unsigned { return 4; },
            0x10000,
            irx->memory,
            cycles - unsigned(short_budget),
            0,
            0};
        auto interpreted = machine;
        const auto status = native.native_entry(&machine, &cpu);
        CHECK(status == (short_budget ? 1 : 0));
        CHECK(iop::execute_word(interpreted, expected, 0x01090018 + op) ==
              status);
        CHECK(std::memcmp(&cpu, &expected, sizeof(cpu)) == 0);
        CHECK(machine.remaining == interpreted.remaining);
        CHECK(machine.retired == unsigned(!short_budget));
        if (!short_budget) {
          const std::array hi{e.mhi, e.umhi, e.dhi, e.udhi};
          const std::array lo{e.mlo, e.umlo, e.dlo, e.udlo};
          CHECK(cpu.hi == hi[op]);
          CHECK(cpu.lo == lo[op]);
          CHECK(cpu.gpr[8] == 42);
          CHECK(cpu.pc == cpu.branch_target);
          CHECK_FALSE(cpu.branch_pending);
          CHECK(machine.remaining == 0);
        }
      }
}
TEST_CASE("R3000 load delay captures sources and faults do not repeat stores") {
  struct Memory {
    std::array<std::byte, 16> bytes{};
    unsigned reads{}, writes{};
    bool reject{};
    static unsigned read(void *owner, unsigned at, unsigned width,
                         unsigned *out) {
      auto &m = *static_cast<Memory *>(owner);
      if (m.reject || at > m.bytes.size() || width > m.bytes.size() - at)
        return 3;
      ++m.reads;
      *out = 0;
      for (unsigned n = 0; n < width; ++n)
        *out |= std::to_integer<unsigned>(m.bytes[at + n]) << (8 * n);
      return 0;
    }
    static unsigned write(void *owner, unsigned at, unsigned width,
                          unsigned value) {
      auto &m = *static_cast<Memory *>(owner);
      if (m.reject || at > m.bytes.size() || width > m.bytes.size() - at)
        return 3;
      ++m.writes;
      for (unsigned n = 0; n < width; ++n)
        m.bytes[at + n] = std::byte(value >> (8 * n));
      return 0;
    }
  } memory;
  memory.bytes[0] = std::byte{42};
  ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                sizeof(ReEmotionIopMachineV1),
                                &memory,
                                Memory::read,
                                Memory::write,
                                0,
                                16,
                                100,
                                0,
                                0};
  ReEmotionIopCpuV1 cpu{};
  cpu.gpr[8] = 7;
  REQUIRE(iop::execute_word(machine, cpu, 0x8c080000) == 0); // lw t0,0(zero)
  CHECK(cpu.gpr[8] == 7);
  REQUIRE(iop::execute_word(machine, cpu, 0x25090001) == 0); // addiu t1,t0,1
  CHECK(cpu.gpr[8] == 42);
  CHECK(cpu.gpr[9] == 8);
  cpu.pc = 0x100;
  cpu.gpr[31] = 0x200;
  REQUIRE(iop::execute_word(machine, cpu, 0x03e00008) == 0); // jr ra
  REQUIRE(iop::execute_word(machine, cpu, 0x241f0300) == 0);
  CHECK(cpu.pc == 0x200);
  CHECK(cpu.gpr[31] == 0x300);
  cpu.gpr[8] = 0x80000000;
  cpu.gpr[9] = UINT32_MAX;
  REQUIRE(iop::execute_word(machine, cpu, 0x0109001a) == 0);
  CHECK(cpu.lo == 0x80000000);
  CHECK(cpu.hi == 0);
  memory.reject = true;
  auto before = cpu;
  CHECK(iop::execute_word(machine, cpu, 0xac080004) == 3);
  CHECK(std::memcmp(&before, &cpu, sizeof(cpu)) == 0);
  CHECK(memory.writes == 0);
  memory.reject = false;
  REQUIRE(iop::execute_word(machine, cpu, 0xac080004) == 0);
  CHECK(memory.writes == 1);
  before = cpu;
  CHECK(iop::execute_word(machine, cpu, 0xffffffff) == 3);
  CHECK(std::memcmp(&before, &cpu, sizeof(cpu)) == 0);
}
TEST_CASE(
    "Real IRX registers a service and executes repeated guest RPC callbacks") {
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry);
  REQUIRE(runtime);
  auto id = (*runtime)->load(fixture());
  REQUIRE_MESSAGE(id.has_value(), (id ? "" : id.error().message));
  CHECK_FALSE(registry.bind(0x52454d4f));
  REQUIRE((*runtime)->start(*id));
  REQUIRE((*runtime)->advance(1000));
  auto binding = registry.bind(0x52454d4f);
  REQUIRE(binding);
  // Method9 waits on a semaphore and resumes after another guest thread signals
  // it. That overwrites wait_id, which must not destroy the retained RPC owner.
  for (unsigned n = 0; n < 3; ++n) {
    RpcRequest request{7 + n, 0, 4, {std::byte{10}, {}, {}, {}}, 42 + n};
    auto reply = registry.call(*binding, request);
    REQUIRE(reply);
    CHECK(reply->pending);
    REQUIRE((*runtime)->advance(1000));
    auto completed = (*runtime)->take_replies();
    REQUIRE(completed.size() == 1);
    CHECK(completed[0].first == 42 + n);
    REQUIRE(completed[0].second.result.size() == 4);
    CHECK(completed[0].second.result[0] == std::byte(17 + n));
  }
  CHECK((*runtime)->stats().interpreted_retired > 0);
  // Registering a second guest record must not displace the first server.
  auto duplicate = (*runtime)->load(fixture());
  REQUIRE(duplicate);
  REQUIRE((*runtime)->start(*duplicate));
  REQUIRE((*runtime)->advance(1000));
  auto still_bound = registry.bind(0x52454d4f);
  REQUIRE(still_bound);
  CHECK(still_bound->generation == binding->generation);
  (*runtime)->reset();
  CHECK_FALSE(registry.call(*binding, {}));
}
TEST_CASE("Host files are confined and startup does not create storage") {
  const auto root = std::filesystem::temp_directory_path() /
                    ("reemotion-iop-files-" + std::to_string(::getpid()));
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  {
    HostFileSystem missing(root);
    CHECK(missing.open("host:no-file", 0x203) < 0);
    CHECK_FALSE(std::filesystem::exists(root));
  }
  REQUIRE(std::filesystem::create_directory(root));
  {
    HostFileSystem files(root);
    const auto fd = files.open("host:report.bin", 0x603);
    REQUIRE(fd >= 3);
    const std::array<std::byte, 3> data{std::byte{1}, std::byte{2},
                                        std::byte{3}};
    CHECK(files.write(fd, data) == 3);
    CHECK(files.seek(fd, 0, 0) == 0);
    auto read = files.read(fd, 4);
    CHECK(read.result == 3);
    CHECK(read.bytes == std::vector<std::byte>(data.begin(), data.end()));
    CHECK(files.close(fd) == 0);
    CHECK(files.open("host:../escape", 0x203) < 0);
    std::filesystem::create_directory_symlink(root.parent_path(), root / "link",
                                              ec);
    REQUIRE_FALSE(ec);
    CHECK(files.open("host:link/escape", 0x203) < 0);
    const auto dir = files.dopen("host:");
    REQUIRE(dir >= 3);
    auto entry = files.dread(dir);
    CHECK(entry.result == 1);
    CHECK(entry.bytes.size() == 300);
    CHECK(files.close(dir) == 0);
  }
  std::filesystem::remove_all(root, ec);
}
TEST_CASE("IRX stop invokes the removable entry before unloading its storage") {
  auto path = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(path);
  auto bytes = support::file_io::read(
      std::filesystem::path(path).parent_path() / "lifecycle.irx");
  REQUIRE(bytes);
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry);
  REQUIRE(runtime);
  auto id = (*runtime)->load(*bytes);
  REQUIRE(id);
  REQUIRE((*runtime)->start(*id));
  REQUIRE((*runtime)->advance(100));
  auto info = (*runtime)->module(*id);
  REQUIRE(info);
  CHECK(info->result == 2);
  CHECK_FALSE((*runtime)->release(info->base));
  CHECK_FALSE((*runtime)->unload(*id));
  REQUIRE((*runtime)->stop(*id));
  CHECK_FALSE((*runtime)->unload(*id));
  REQUIRE((*runtime)->advance(100));
  info = (*runtime)->module(*id);
  REQUIRE(info);
  CHECK(info->result == 1);
  CHECK_FALSE(info->started);
  REQUIRE((*runtime)->unload(*id));
  CHECK_FALSE((*runtime)->module(*id));
}

TEST_CASE("Custom IRX instructions use checked physical MMIO instead of RAM") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(path);
  auto bytes = support::file_io::read(
      std::filesystem::path(path).parent_path() / "mmio.irx");
  REQUIRE(bytes);
  struct Device {
    unsigned reads{};
    std::vector<std::pair<unsigned, unsigned>> writes;
    static unsigned read(void *owner, unsigned address, unsigned width,
                         unsigned *out) {
      auto &d = *static_cast<Device *>(owner);
      if (address != 0x1f801800 || width != 4)
        return 3;
      ++d.reads;
      *out = 0x55aa;
      return 0;
    }
    static unsigned write(void *owner, unsigned address, unsigned width,
                          unsigned value) {
      if ((address != 0x1f801800 && address != 0x1f801804) || width != 4)
        return 3;
      static_cast<Device *>(owner)->writes.emplace_back(address, value);
      return 0;
    }
  } device;
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry, {}, false,
                                    {&device, Device::read, Device::write});
  REQUIRE(runtime);
  auto id = (*runtime)->load(*bytes);
  REQUIRE(id);
  REQUIRE((*runtime)->start(*id));
  REQUIRE((*runtime)->advance(100));
  auto info = (*runtime)->module(*id);
  REQUIRE(info);
  CHECK(info->entry_completed);
  CHECK(info->result == 0x55aa);
  CHECK(device.reads == 1);
  REQUIRE(device.writes.size() == 2);
  CHECK(device.writes[0] == std::pair{0x1f801800u, 0x1234u});
  CHECK(device.writes[1] == std::pair{0x1f801804u, 0x55aau});
  CHECK_FALSE((*runtime)->memory(0x1f801800, 4));
}

TEST_CASE("IRX imports dispatch registered guest library exports by version "
          "and ordinal") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(path);
  const auto directory = std::filesystem::path(path).parent_path();
  auto library = support::file_io::read(directory / "library.irx");
  auto client = support::file_io::read(directory / "client.irx");
  REQUIRE(library);
  REQUIRE(client);
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry);
  REQUIRE(runtime);
  auto provider = (*runtime)->load(*library);
  REQUIRE(provider);
  REQUIRE((*runtime)->start(*provider));
  REQUIRE((*runtime)->advance(1000));
  auto consumer = (*runtime)->load(*client);
  REQUIRE(consumer);
  REQUIRE((*runtime)->start(*consumer));
  REQUIRE((*runtime)->advance(1000));
  auto result = (*runtime)->module(*consumer);
  REQUIRE(result);
  CHECK(result->entry_completed);
  CHECK(result->result == 12);
}
TEST_CASE("IOP native guard distinguishes export metadata from modified "
          "instructions") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_METADATA_HOST_ELF");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  auto package = load_host_package(
      *bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      default_hle_exports());
  REQUIRE(package);
  REQUIRE(package->iop_modules().size() == 1);
  const auto &compiled = package->iop_modules().front();
  auto image = iop::parse_irx(compiled.source);
  REQUIRE(image);
  const auto directory =
      std::filesystem::path(std::getenv("REEMOTION_TEST_IOP_SERVER_IRX"))
          .parent_path();
  auto client = support::file_io::read(directory / "client.irx");
  REQUIRE(client);
  for (bool force : {false, true}) {
    INFO("force_interpreter=", force);
    RpcRegistry registry;
    const IopNativeModule native{compiled.source, compiled.native_entry};
    auto runtime = IopRuntime::create(registry, {&native, 1}, force);
    REQUIRE(runtime);
    auto provider = (*runtime)->load(compiled.source);
    REQUIRE(provider);
    auto placement = (*runtime)->module(*provider);
    REQUIRE(placement);
    std::vector<std::byte> ram(iop::ram_bytes);
    auto installed = iop::install_irx(*image, ram, placement->base);
    REQUIRE(installed);
    REQUIRE(installed->exports.size() == 1);
    const auto &table = installed->exports.front();
    REQUIRE((*runtime)->start(*provider));
    REQUIRE((*runtime)->advance(1000));
    auto result = (*runtime)->module(*provider);
    REQUIRE(result);
    CHECK(result->entry_completed);
    CHECK(result->result == 0);
    // RegisterLibraryEntries changed the magic to the live chain link.
    auto header = (*runtime)->memory(table.address, 12);
    REQUIRE(header);
    CHECK((*header)[3] != std::byte{0x41});
    if (!force)
      CHECK((*runtime)->stats().interpreted_retired == 0);
    const auto call_client = [&](unsigned expected) {
      auto id = (*runtime)->load(*client);
      REQUIRE(id);
      REQUIRE((*runtime)->start(*id));
      REQUIRE((*runtime)->advance(1000));
      auto info = (*runtime)->module(*id);
      REQUIRE(info);
      CHECK(info->entry_completed);
      CHECK(info->result == expected);
    };
    const auto before = (*runtime)->stats().native_retired;
    // A live library version update remains metadata, while remmath(7,5)=12.
    (*header)[8] = std::byte{2};
    call_client(12);
    if (!force)
      CHECK((*runtime)->stats().native_retired > before);
    REQUIRE(table.functions.size() == 5);
    auto instruction = (*runtime)->memory(table.functions[4] + 4, 4);
    REQUIRE(instruction);
    const auto original = (*instruction)[0];
    (*instruction)[0] = std::byte{0x23}; // addu v0,a0,a1 -> subu v0,a0,a1.
    const auto changed_before = (*runtime)->stats().native_retired;
    call_client(2);
    CHECK((*runtime)->stats().native_retired == changed_before);
    (*instruction)[0] = original;
    call_client(12);
    if (!force)
      CHECK((*runtime)->stats().native_retired > changed_before);
    else
      CHECK((*runtime)->stats().native_retired == 0);
    // Dispatch must observe the live export pointer, not a copied old target.
    auto target = (*runtime)->memory(table.address + 20 + 4 * 4, 4);
    REQUIRE(target);
    for (unsigned i = 0; i < 4; ++i)
      (*target)[i] = std::byte(table.functions[1] >> (8 * i));
    call_client(0);
    // Even if metadata lies inside .text, it cannot become a native instruction
    // by changing an export pointer to point into its own record.
    for (unsigned i = 0; i < 4; ++i)
      (*target)[i] = std::byte((table.address + 8) >> (8 * i));
    auto invalid = (*runtime)->load(*client);
    REQUIRE(invalid);
    REQUIRE((*runtime)->start(*invalid));
    auto rejected = (*runtime)->advance(1000);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().message.find("export metadata") !=
          std::string::npos);
  }
}

TEST_CASE("IOP one-instruction native admission checks changed branch slots "
          "before execution and readmits restored words") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_METADATA_HOST_ELF");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  auto package = load_host_package(
      *bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      default_hle_exports());
  REQUIRE(package);
  REQUIRE(package->iop_modules().size() == 1);
  const auto &compiled = package->iop_modules().front();
  auto image = iop::parse_irx(compiled.source);
  REQUIRE(image);
  const auto directory =
      std::filesystem::path(std::getenv("REEMOTION_TEST_IOP_SERVER_IRX"))
          .parent_path();
  auto client = support::file_io::read(directory / "client.irx");
  REQUIRE(client);
  std::array<std::uint64_t, 2> retired{};
  for (bool force : {false, true}) {
    RpcRegistry registry;
    const IopNativeModule native{compiled.source, compiled.native_entry};
    auto runtime = IopRuntime::create(registry, {&native, 1}, force);
    REQUIRE(runtime);
    auto provider = (*runtime)->load(compiled.source);
    REQUIRE(provider);
    const auto placement = (*runtime)->module(*provider);
    REQUIRE(placement);
    std::vector<std::byte> ram(iop::ram_bytes);
    auto installed = iop::install_irx(*image, ram, placement->base);
    REQUIRE(installed);
    REQUIRE(installed->exports.size() == 1);
    const auto &table = installed->exports.front();
    REQUIRE(table.functions.size() == 5);
    REQUIRE((*runtime)->start(*provider));
    REQUIRE((*runtime)->advance(1000));
    auto word = (*runtime)->memory(table.functions[4], 8);
    REQUIRE(word);
    const auto read_word = [&](unsigned offset) {
      std::uint32_t value{};
      for (unsigned i = 0; i < 4; ++i)
        value |= std::to_integer<unsigned>((*word)[offset + i]) << (8 * i);
      return value;
    };
    CHECK(read_word(0) == 0x03e00008); // JR ra; ADDU v0,a0,a1 in its slot.
    CHECK(read_word(4) == 0x00851021);
    const auto original = (*word)[4];
    const auto call = [&](unsigned expected, unsigned native_words) {
      const auto before = (*runtime)->stats();
      auto consumer = (*runtime)->load(*client);
      REQUIRE(consumer);
      REQUIRE((*runtime)->start(*consumer));
      bool completed = false;
      for (unsigned i = 0; i < 1000; ++i) {
        REQUIRE((*runtime)->advance(1));
        auto info = (*runtime)->module(*consumer);
        REQUIRE(info);
        if (info->entry_completed) {
          CHECK(info->result == expected);
          completed = true;
          break;
        }
      }
      REQUIRE(completed);
      CHECK((*runtime)->stats().native_retired - before.native_retired ==
            (force ? 0 : native_words));
      CHECK((*runtime)->stats().interpreted_retired >
            before.interpreted_retired);
    };
    (*word)[4] = std::byte{0x23}; // Only SUBU slot executes via fallback.
    call(2, 1);
    (*word)[4] = original; // Borrowed span stays live across admission calls.
    call(12, 2);
    retired[force] = (*runtime)->stats().retired;
  }
  CHECK(retired[0] == retired[1]);
}

TEST_CASE("IOP native budgets stop at delayed peer wakeups") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_SCHEDULER_HOST_ELF");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  auto package = load_host_package(
      *bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      default_hle_exports());
  REQUIRE(package);
  REQUIRE(package->iop_modules().size() == 1);
  const auto &compiled = package->iop_modules().front();
  const auto *server_path = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(server_path);
  auto provider = support::file_io::read(
      std::filesystem::path(server_path).parent_path() / "library.irx");
  REQUIRE(provider);
  std::array<std::uint64_t, 4> retired{};
  unsigned run{};
  for (bool force : {false, true}) {
    for (const auto quantum : {1U, 10000U}) {
      CAPTURE(force);
      CAPTURE(quantum);
      RpcRegistry registry;
      const IopNativeModule native{compiled.source, compiled.native_entry};
      auto runtime = IopRuntime::create(registry, {&native, 1}, force);
      REQUIRE(runtime);
      auto library = (*runtime)->load(*provider);
      REQUIRE(library);
      REQUIRE((*runtime)->start(*library));
      REQUIRE((*runtime)->advance(1000));
      const auto before = (*runtime)->stats();
      auto module = (*runtime)->load(compiled.source);
      REQUIRE(module);
      constexpr char arguments[] = "deadline-probe";
      REQUIRE((*runtime)->start(*module, std::as_bytes(std::span(arguments))));
      for (unsigned tick = 0; tick < 10000; tick += quantum)
        REQUIRE((*runtime)->advance(quantum));
      auto info = (*runtime)->module(*module);
      REQUIRE(info);
      CHECK(info->entry_completed);
      CHECK(info->result == 0);
      auto trace = (*runtime)->memory(0x6110, 8);
      REQUIRE(trace);
      const auto word = [&](unsigned offset) {
        std::uint32_t value{};
        for (unsigned i = 0; i < 4; ++i)
          value |= std::to_integer<unsigned>((*trace)[offset + i]) << (i * 8);
        return value;
      };
      CHECK(word(0) == 0xddd10001);
      CHECK(word(4) > 0);
      CHECK(((*runtime)->stats().native_retired > 0) == !force);
      const auto instructions = (*runtime)->stats().retired - before.retired;
      CHECK(instructions > 0);
      CHECK((*runtime)->stats().native_retired - before.native_retired ==
            (force ? 0 : instructions));
      CHECK((*runtime)->stats().interpreted_retired -
                before.interpreted_retired ==
            (force ? instructions : 0));
      retired[run++] = (*runtime)->stats().retired;
    }
  }
  for (unsigned index = 0; index < retired.size(); ++index) {
    CAPTURE(index);
    CHECK(retired[index] == retired[0]);
  }
}

TEST_CASE("SDK IRX startup libraries expose actual installed state") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(path);
  const auto directory = std::filesystem::path(path).parent_path();
  auto provider = support::file_io::read(directory / "library.irx");
  auto kernel = support::file_io::read(directory / "kernel.irx");
  REQUIRE(provider);
  REQUIRE(kernel);
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry);
  REQUIRE(runtime);
  auto library = (*runtime)->load(*provider);
  REQUIRE(library);
  REQUIRE((*runtime)->start(*library));
  REQUIRE((*runtime)->advance(1000));
  auto module = (*runtime)->load(*kernel);
  REQUIRE_MESSAGE(module.has_value(), (module ? "" : module.error().message));
  REQUIRE((*runtime)->start(*module));
  REQUIRE((*runtime)->advance(10000));
  auto result = (*runtime)->module(*module);
  REQUIRE(result);
  CHECK(result->entry_completed);
  CHECK(result->result == 0);
  const auto state = [&](unsigned offset) {
    auto bytes = (*runtime)->memory(0x6000 + offset, 4);
    REQUIRE(bytes);
    unsigned value{};
    for (unsigned i = 0; i < 4; ++i)
      value |= std::to_integer<unsigned>((*bytes)[i]) << (8 * i);
    return value;
  };
  CHECK(state(256) == 0x12);
  CHECK(state(260) == 0x12);
  CHECK(state(0) == 0);
  CHECK(state(64) == 1);
  CHECK(state(68) == 0x11223344);
  CHECK(state(80) == 1);
  CHECK(state(84) == 0x11223344);
  CHECK(state(96) != 0);
  CHECK(state(100) == 0); // The accepted SIF DMA is still busy.
  CHECK(state(128) == 1);
  CHECK(state(132) == 0x11223344);
  CHECK(state(144) == 1);
  CHECK(state(148) == 0x11223344);
  CHECK(state(112) == 0xdd2f1a7a);
  CHECK(state(116) == 0x24);
  CHECK(state(120) == 4294);
  CHECK(state(124) == 967294);
  CHECK(state(160) == 2);
  CHECK(state(164) == 0x55667788);
  CHECK(state(176) == 0);
  CHECK(state(192) == 1);
  CHECK(state(208) == 0);
  auto dma = (*runtime)->take_sif_dma();
  REQUIRE(dma.size() == 1);
  CHECK(dma[0].id == state(96));
  REQUIRE(dma[0].writes.size() == 1);
  CHECK(dma[0].writes[0].address == 0x7000);
  const std::array<std::byte, 16> literal{
      std::byte{0x11}, std::byte{0x22}, std::byte{0x33}, std::byte{0x44},
      std::byte{0x55}, std::byte{0x66}, std::byte{0x77}, std::byte{0x88},
      std::byte{0x99}, std::byte{0xaa}, std::byte{0xbb}, std::byte{0xcc},
      std::byte{0xdd}, std::byte{0xee}, std::byte{0xff}, std::byte{0x10}};
  CHECK(dma[0].writes[0].bytes == std::vector(literal.begin(), literal.end()));
  std::vector<std::uint8_t> ee_ram(REEMOTION_STUB_RAM_BYTES, 0x55);
  ReEmotionMemoryViewV1 view{};
  view.ram = ee_ram.data();
  EeDevices devices(view);
  SifPeerPort port(devices);
  CHECK_FALSE(port.receive_ready());
  REQUIRE(devices.write(0x1000c000, 4, 0x184) == 0);
  CHECK(port.receive_ready());
  std::array<std::byte, 32> chain{};
  chain[0] = std::byte{1}; // CNT, one qword, without RPC_END/EE interrupt.
  chain[3] = std::byte{0x10};
  chain[5] = std::byte{0x70};
  std::copy(literal.begin(), literal.end(), chain.begin() + 16);
  REQUIRE(port.receive(chain) == 0);
  CHECK(std::equal(
      literal.begin(), literal.end(), ee_ram.begin() + 0x7000,
      [](auto a, auto b) { return std::to_integer<unsigned>(a) == b; }));
  CHECK(ee_ram[0x6fff] == 0x55);
  CHECK(ee_ram[0x7010] == 0x55);
  CHECK(port.receive_ready()); // Data did not terminate the EE command channel.
  unsigned __int128 stat{};
  REQUIRE(devices.read(0x1000e010, 4, stat) == 0);
  CHECK((stat & (1u << 5)) == 0);
  REQUIRE((*runtime)->complete_sif_dma(dma[0].id));
  CHECK_FALSE((*runtime)->complete_sif_dma(dma[0].id));
  REQUIRE((*runtime)->notify_vblank(0, 12000));
  CHECK((*runtime)->next_deadline() == 12000);
  REQUIRE((*runtime)->advance_time(11999, 999));
  CHECK(state(0) == 0);
  REQUIRE((*runtime)->advance_time(12200, 201));
  CHECK(state(0) == 0x21);
  CHECK(state(4) == 0x12345678);
  const auto retired = (*runtime)->stats().retired;
  REQUIRE((*runtime)->advance_time(12200, 1000));
  CHECK((*runtime)->stats().retired == retired);
  REQUIRE((*runtime)->notify_vblank(0, 12300));
  REQUIRE((*runtime)->notify_vblank(1, 12300));
  REQUIRE((*runtime)->advance_time(12500, 300));
  CHECK(state(0) == 0x2121);
  CHECK(state(16) == 1);
  CHECK_FALSE((*runtime)->advance_time(12499, 1));
  REQUIRE((*runtime)->notify_vblank(0, 12550));
  REQUIRE((*runtime)->advance_time(12551, 51));
  CHECK(state(0) == 0x2121); // Callback frame retained after one instruction.
  REQUIRE((*runtime)->advance_time(12700, 149));
  CHECK(state(0) == 0x212121);
  const auto timer_due = (*runtime)->next_deadline();
  REQUIRE(timer_due > 60000);
  CHECK(state(32) == 0);
  REQUIRE((*runtime)->advance_time(timer_due - 1, timer_due));
  CHECK(state(32) == 0);
  REQUIRE((*runtime)->advance_time(timer_due + 200, 201));
  CHECK(state(32) == 1);
  CHECK(state(36) == 0x858);
  REQUIRE((*runtime)->advance_time(timer_due + 60200, 60000));
  CHECK(state(32) == 2);
  CHECK(state(176) == 0);
  CHECK(state(192) == 1);
  CHECK(state(208) == 0); // The2,000,000-tick alarm is still in the future.
  REQUIRE((*runtime)->notify_vblank(0, timer_due + 60300));
  (*runtime)->reset();
  CHECK_FALSE((*runtime)->has_work());
  REQUIRE((*runtime)->advance_time(14000, 14000));
  CHECK(state(0) == 0);
}

TEST_CASE(
    "EE LOADFILE and custom IRX RPC execute native first with raw fallback") {
  auto read = [](const char *key) {
    auto *path = std::getenv(key);
    REQUIRE(path);
    auto bytes = support::file_io::read(path);
    REQUIRE(bytes);
    return std::move(*bytes);
  };
  const auto expected = read("REEMOTION_TEST_IOP_OUTPUT");
  REQUIRE(std::getenv("REEMOTION_TEST_IOP_DATA"));
  for (auto key : {"REEMOTION_TEST_IOP_NATIVE_HOST_ELF",
                   "REEMOTION_TEST_IOP_FALLBACK_HOST_ELF"}) {
    const auto bytes = read(key);
    for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
      CAPTURE(key);
      CAPTURE(static_cast<unsigned>(engine));
      SerialOptions options;
      options.engine = engine;
      options.iop_services = true;
      options.data_directory = std::getenv("REEMOTION_TEST_IOP_DATA");
      options.clock.pace = false;
      auto result = execute_serial_package(bytes, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(result->exit_code == 0);
      auto actual = result->output;
      std::erase(actual, '\r');
      CHECK(actual ==
            std::string(reinterpret_cast<const char *>(expected.data()),
                        expected.size()));
      CHECK(result->iop.rpc_calls == 2);
      CHECK(result->iop.retired > 0);
      if (engine == SerialEngine::interpreter ||
          std::string_view(key).find("FALLBACK") != std::string_view::npos)
        CHECK(result->iop.native_retired == 0);
      else {
        CHECK(result->iop.native_retired > 0);
        CHECK(result->iop.interpreted_retired == 0);
      }
      if (engine != SerialEngine::interpreter)
        CHECK_FALSE(result->used_interpreter);
      auto path =
          std::filesystem::path(options.data_directory) / "integration.bin";
      auto data = support::file_io::read(path);
      REQUIRE(data);
      CHECK(std::string(reinterpret_cast<const char *>(data->data()),
                        data->size()) == "ReEmotion!");
    }
  }
}

TEST_CASE("Modified installed IOP instructions invalidate the packaged native "
          "candidate") {
  const auto *path = std::getenv("REEMOTION_TEST_IOP_NATIVE_HOST_ELF");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  auto package = load_host_package(
      *bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      default_hle_exports());
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  REQUIRE(package->iop_modules().size() == 1);
  const auto &compiled = package->iop_modules().front();
  const IopNativeModule native{compiled.source, compiled.native_entry};
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry, {&native, 1});
  REQUIRE(runtime);
  auto id = (*runtime)->load(fixture());
  REQUIRE(id);
  REQUIRE((*runtime)->start(*id));
  REQUIRE((*runtime)->advance(1000));
  CHECK((*runtime)->stats().native_retired > 0);
  auto info = (*runtime)->module(*id);
  REQUIRE(info);
  auto image = iop::parse_irx(fixture());
  REQUIRE(image);
  bool changed = false;
  const std::array pattern{std::byte{0x21}, std::byte{0x40}, std::byte{0x04},
                           std::byte{0x01}};
  for (const auto &segment : image->segments) {
    auto found = std::search(segment.bytes.begin(), segment.bytes.end(),
                             pattern.begin(), pattern.end());
    if (found == segment.bytes.end())
      continue;
    auto instruction = (*runtime)->memory(
        info->base + segment.address + (found - segment.bytes.begin()), 4);
    REQUIRE(instruction);
    (*instruction)[0] = std::byte{0x23}; // subu t0,t0,a0, instead of addu
    changed = true;
    break;
  }
  REQUIRE(changed);
  auto binding = registry.bind(0x52454d4f);
  REQUIRE(binding);
  const auto native_before = (*runtime)->stats().native_retired;
  REQUIRE(registry.call(*binding,
                        RpcRequest{7, 0, 4, {std::byte{10}, {}, {}, {}}, 77}));
  REQUIRE((*runtime)->advance(1000));
  auto replies = (*runtime)->take_replies();
  REQUIRE(replies.size() == 1);
  REQUIRE(replies[0].second.result.size() == 4);
  CHECK(replies[0].second.result[0] == std::byte{3});
  CHECK((*runtime)->stats().native_retired == native_before);
  CHECK((*runtime)->stats().interpreted_retired > 0);
}

TEST_CASE("Selected game startup modules execute actual entries" *
          doctest::skip(std::getenv("REEMOTION_TEST_GAME_MODULES") ==
                        nullptr)) {
  const std::filesystem::path directory(
      std::getenv("REEMOTION_TEST_GAME_MODULES"));
  const auto *iso_path = std::getenv("REEMOTION_TEST_REAL_ISO");
  REQUIRE(iso_path);
  auto media = support::IsoImage::open(iso_path);
  REQUIRE(media);
  for (const bool force_interpreter : {false, true}) {
    INFO("force_interpreter=", force_interpreter);
    auto drive = std::make_shared<CdvdDrive>(*media);
    // FileSysIni has already initialized CDVD before loading these modules.
    // This isolated subsystem fixture explicitly supplies that initial state.
    drive->initialized = true;
    RpcRegistry registry;
    auto runtime =
        IopRuntime::create(registry, {}, force_interpreter, {}, drive);
    REQUIRE(runtime);
    const std::array modules{"SIO2MAN.IRX", "PADMAN.IRX",   "MCMAN.IRX",
                             "MCSERV.IRX",  "LIBSD.IRX",    "MODHSYN.IRX",
                             "MODMIDI.IRX", "MODSESQ.IRX",  "EZMIDI.IRX",
                             "SDRDRV.IRX",  "STREAMIO.IRX", "LOAD.IRX"};
    for (const auto name : modules) {
      INFO(std::string(name));
      auto bytes = support::file_io::read(directory / name);
      REQUIRE(bytes);
      auto id = (*runtime)->load(*bytes);
      REQUIRE_MESSAGE(id, (id ? "" : id.error().message));
      auto started = (*runtime)->start(*id);
      REQUIRE_MESSAGE(started, (started ? "" : started.error().message));
      auto placement = (*runtime)->module(*id);
      REQUIRE(placement);
      INFO("module_base=", placement->base);
      bool complete = false;
      for (unsigned step = 0; step < 256; ++step) {
        auto advanced = (*runtime)->advance(4096);
        if (!advanced) {
          FAIL_CHECK(advanced.error().message);
          return;
        }
        auto module = (*runtime)->module(*id);
        REQUIRE(module);
        if (!module->entry_completed)
          continue;
        CHECK((module->result == 0 || module->result == 2));
        complete = true;
        break;
      }
      REQUIRE(complete);
    }
    auto binding = registry.bind(0x00790521);
    if (!binding) {
      FAIL_CHECK("Guest STREAMIO did not register its service");
      return;
    }
    RpcRequest request{0x13, 0, 64, std::vector<std::byte>(64), 1};
    auto accepted = registry.call(*binding, request);
    REQUIRE(accepted);
    CHECK(accepted->pending);
    bool replied = false;
    for (unsigned step = 0; step < 256; ++step) {
      auto advanced = (*runtime)->advance(4096);
      if (!advanced) {
        FAIL_CHECK(advanced.error().message);
        return;
      }
      auto replies = (*runtime)->take_replies();
      if (replies.empty())
        continue;
      REQUIRE(replies.size() == 1);
      CHECK(replies[0].first == 1);
      CHECK(replies[0].second.result.size() == 64);
      if (replies[0].second.result.size() >= 4) {
        const auto &r = replies[0].second.result;
        const auto value = std::to_integer<unsigned>(r[0]) |
                           (std::to_integer<unsigned>(r[1]) << 8) |
                           (std::to_integer<unsigned>(r[2]) << 16) |
                           (std::to_integer<unsigned>(r[3]) << 24);
        // Original streamFunc clears 64 bytes, dispatches 0x13 to
        // streamIopInit, then returns the unchanged result buffer. Literal
        // oracle is zero.
        CHECK(value == 0);
        CHECK(std::all_of(r.begin(), r.end(),
                          [](auto b) { return b == std::byte{}; }));
        std::printf("Guest STREAMIO init actual=%08x expected=00000000 PASS\n",
                    value);
      }
      replied = true;
      break;
    }
    REQUIRE(replied);
  }
}

TEST_CASE("Original MCMAN formats and persists a file on a raw PS2 card" *
          doctest::skip(std::getenv("REEMOTION_TEST_GAME_MODULES") ==
                        nullptr)) {
  const std::filesystem::path modules(
      std::getenv("REEMOTION_TEST_GAME_MODULES"));
  char path[] = "/tmp/reemotion-guest-card-XXXXXX";
  const auto directory = ::mkdtemp(path);
  REQUIRE(directory);
  const auto root = std::filesystem::path(directory);
  struct Cleanup {
    std::filesystem::path root;
    ~Cleanup() { std::filesystem::remove_all(root); }
  } cleanup{root};
  auto run = [&](bool format) {
    RpcRegistry registry;
    auto created = IopRuntime::create(registry, {}, true);
    REQUIRE(created);
    auto &runtime = **created;
    REQUIRE(runtime.attach_memory_cards(root));
    for (auto name : {"SIO2MAN.IRX", "MCMAN.IRX", "MCSERV.IRX"}) {
      auto bytes = support::file_io::read(modules / name);
      REQUIRE(bytes);
      auto id = runtime.load(*bytes);
      REQUIRE(id);
      REQUIRE(runtime.start(*id));
      for (unsigned step = 0; step < 256; ++step) {
        auto advanced = runtime.advance(4096);
        REQUIRE_MESSAGE(advanced, (advanced ? "" : advanced.error().message));
        auto info = runtime.module(*id);
        REQUIRE(info);
        if (info->entry_completed)
          break;
      }
      REQUIRE(runtime.module(*id)->entry_completed);
    }
    auto binding = registry.bind(0x80000400);
    REQUIRE(binding);
    std::uint64_t sequence{};
    std::map<std::uint32_t, std::byte> received;
    auto call = [&](unsigned method, std::vector<std::byte> args,
                    unsigned result_size = 4) {
      received.clear();
      RpcRequest request{method, 0, result_size, std::move(args), ++sequence};
      auto accepted = registry.call(*binding, request);
      REQUIRE(accepted);
      REQUIRE(accepted->pending);
      for (unsigned step = 0; step < 10000; ++step) {
        auto advanced = runtime.advance(16384);
        if (!advanced) {
          FAIL_CHECK(advanced.error().message);
          return std::int32_t(-9999);
        }
        // This test owns the EE-side receive endpoint: capture real data before
        // acknowledging DMA, never write/wake a guest completion by hand.
        for (const auto &dma : runtime.take_sif_dma()) {
          for (const auto &write : dma.writes) {
            REQUIRE(write.bytes.size() <= 4096);
            for (unsigned i = 0; i < write.bytes.size(); ++i)
              received[write.address + i] = write.bytes[i];
          }
          REQUIRE(runtime.complete_sif_dma(dma.id));
        }
        auto replies = runtime.take_replies();
        if (replies.empty())
          continue;
        REQUIRE(replies.size() == 1);
        REQUIRE(replies[0].first == sequence);
        REQUIRE(replies[0].second.result.size() >= 4);
        const auto &data = replies[0].second.result;
        const auto result = std::uint32_t(std::to_integer<unsigned>(data[0])) |
                            (std::to_integer<unsigned>(data[1]) << 8) |
                            (std::to_integer<unsigned>(data[2]) << 16) |
                            (std::to_integer<unsigned>(data[3]) << 24);
        return static_cast<std::int32_t>(result);
      }
      FAIL("Guest card RPC did not complete within the instruction bound");
      return std::int32_t(-9999);
    };
    auto put = [](std::vector<std::byte> &data, unsigned at, unsigned value) {
      for (unsigned i = 0; i < 4; ++i)
        data[at + i] = std::byte(value >> (8 * i));
    };
    CHECK(call(254, std::vector<std::byte>(48), 12) == 0);
    std::vector<std::byte> info(48);
    put(info, 12, 1);
    put(info, 16, 1);
    put(info, 20, 1);
    put(info, 28, 0x100000);
    // Like libmc: detection establishes card geometry/type before formatting.
    const auto detected = call(1, info);
    CHECK((detected == -1 || detected == -2 || detected == 0));
    const auto confirmed = call(1, info);
    CHECK(confirmed ==
          0); // GetInfo returns status; format is in its DMA record.
    if (format) {
      REQUIRE(call(16, std::vector<std::byte>(48)) == 0);
      std::ifstream raw(root / "Mcd001.ps2", std::ios::binary);
      std::string magic(28, '\0');
      raw.read(magic.data(), magic.size());
      CHECK(magic == "Sony PS2 Memory Card Format ");
    }
    std::vector<std::byte> name(1044);
    put(name, 8, format ? 0x203 : 1);
    constexpr char filename[] = "/REEMOTION";
    std::memcpy(name.data() + 20, filename, sizeof filename);
    auto fd = call(2, name);
    REQUIRE(fd >= 0);
    std::vector<std::byte> descriptor(48);
    put(descriptor, 0, fd);
    if (format) {
      put(descriptor, 20,
          11); // Inline prefix used by local libmc for <16bytes.
      std::memcpy(descriptor.data() + 32, "ReEmotion!\n", 11);
      CHECK(call(6, descriptor) == 11);
      descriptor.assign(48, std::byte{});
      put(descriptor, 0, fd);
      CHECK(call(10, descriptor) == 0);
    } else {
      put(descriptor, 12, 11);
      put(descriptor, 24, 0x100000);
      put(descriptor, 28, 0x110000);
      CHECK(call(5, descriptor) == 11);
      // Apply libmc's documented alignment fixup to actual received metadata,
      // without substituting host data for a guest read.
      auto word = [&](unsigned at) {
        unsigned value{};
        for (unsigned i = 0; i < 4; ++i)
          value |= std::to_integer<unsigned>(received[at + i]) << (8 * i);
        return value;
      };
      for (unsigned part = 0; part < 2; ++part) {
        const auto size = word(0x110000 + part * 4),
                   destination = word(0x110008 + part * 4);
        REQUIRE(size <= 64);
        for (unsigned i = 0; i < size; ++i)
          received[destination + i] = received[0x110010 + part * 64 + i];
      }
      std::string actual;
      for (unsigned i = 0; i < 11; ++i)
        actual += char(std::to_integer<unsigned>(received[0x100000 + i]));
      CHECK(actual == "ReEmotion!\n");
      descriptor.assign(48, std::byte{});
      put(descriptor, 0, fd);
    }
    CHECK(call(3, descriptor) == 0);
  };
  run(true);
  run(false); // New Runtime and file descriptors, existing card image
              // unchanged.
}

TEST_CASE(
    "Virtual card authentication uses SIO2 connectors and rejects dongles") {
  char path[] = "/tmp/reemotion-card-auth-XXXXXX";
  const auto directory = ::mkdtemp(path);
  REQUIRE(directory);
  struct Cleanup {
    std::filesystem::path root;
    ~Cleanup() { std::filesystem::remove_all(root); }
  } cleanup{directory};
  RpcRegistry registry;
  auto state = std::make_unique<IopRuntime::Impl>(registry);
  REQUIRE(state->hardware.attach_cards(directory));
  IopRuntime::Impl::Thread thread;
  IopRuntime::Impl::Gate gate{0, 6, "secrman", 0x104};
  std::uint32_t cycles{};
  for (const unsigned port : {0, 1, 2, 3, 4}) {
    thread.cpu.gpr[4] = port;
    REQUIRE(state->invoke(thread, gate, cycles));
    CHECK(thread.cpu.gpr[2] == ((port == 2 || port == 3) ? 1 : 0));
  }
  thread.cpu.gpr[4] = 2;
  thread.cpu.gpr[5] = 1;
  REQUIRE(state->invoke(thread, gate, cycles));
  CHECK(thread.cpu.gpr[2] == 0);
  thread.cpu.gpr[5] = 0;
  gate.ordinal = 20;
  REQUIRE(state->invoke(thread, gate, cycles));
  CHECK(thread.cpu.gpr[2] == 0);
}

TEST_CASE("MCMAN strcat import checks complete output before appending") {
  RpcRegistry registry;
  auto state = std::make_unique<IopRuntime::Impl>(registry);
  IopRuntime::Impl::Thread thread;
  IopRuntime::Impl::Gate gate{0, 20, "sysclib", 0x103};
  std::uint32_t cycles{};
  auto put = [&](unsigned at, const char *text) {
    std::memcpy(state->ram.data() + at, text, std::strlen(text) + 1);
  };
  put(0x100, "mc0:");
  put(0x200, "/SAVE");
  thread.cpu.gpr[4] = 0x100;
  thread.cpu.gpr[5] = 0x200;
  REQUIRE(state->invoke(thread, gate, cycles));
  CHECK(thread.cpu.gpr[2] == 0x100);
  CHECK(std::strcmp(reinterpret_cast<const char *>(state->ram.data() + 0x100),
                    "mc0:/SAVE") == 0);
  const auto end = state->ram.size() - 3;
  put(end, "ab");
  thread.cpu.gpr[4] = end;
  CHECK_FALSE(state->invoke(thread, gate, cycles));
  CHECK(std::strcmp(reinterpret_cast<const char *>(state->ram.data() + end),
                    "ab") == 0);
}

TEST_CASE("IOP ready selection retains current peer across tiny quotas") {
  RpcRegistry registry;
  auto state = std::make_unique<IopRuntime::Impl>(registry);
  auto &p = *state;
  using Wait = IopRuntime::Impl::Wait;
  for (unsigned id = 1; id <= 40; ++id) {
    auto &t = p.threads[id];
    t.id = id;
    t.priority = 40;
  }
  auto &a = p.threads.at(20), &b = p.threads.at(1), &higher = p.threads.at(40);
  REQUIRE(p.make_ready(a));
  REQUIRE(p.make_ready(b));
  CHECK(p.ready_head == &a);
  const auto order = a.ready_order;
  for (unsigned i = 0; i < 1000; ++i) {
    ++p.ticks;
    REQUIRE(p.wake_delayed());
    CHECK(p.ready_head == &a);
  }
  CHECK(a.ready_order == order);
  higher.priority = 30;
  REQUIRE(p.make_ready(higher));
  CHECK(p.ready_head == &higher);
  p.set_wait(higher, Wait::sleep);
  CHECK(p.ready_head == &a);
  a.priority = 50;
  REQUIRE(p.make_ready(a));
  CHECK(p.ready_head == &b);
  p.set_wait(b, Wait::semaphore);
  CHECK(p.ready_head == &a);
  REQUIRE(p.make_ready(b));
  CHECK(p.ready_head == &b);
  p.set_wait(a, Wait::rpc);
  p.set_wait(b, Wait::event);
  CHECK(p.ready_head == nullptr);
  REQUIRE(p.make_ready(higher));
  p.set_wait(higher, Wait::dormant);
  p.threads.erase(40);
  CHECK(p.ready_head == nullptr);
  REQUIRE(p.make_ready(a));
  p.set_wait(a, Wait::dormant);
  CHECK(p.ready_head == nullptr);
  CHECK(a.schedule_next == nullptr);
  CHECK(a.schedule_previous == nullptr);
  CHECK_FALSE(a.scheduled);
}
TEST_CASE(
    "IOP delay and CDVD queues preserve wake order and revoke removed nodes") {
  RpcRegistry registry;
  auto state = std::make_unique<IopRuntime::Impl>(registry);
  auto &p = *state;
  using Wait = IopRuntime::Impl::Wait;
  for (unsigned id = 1; id <= 4; ++id) {
    auto &t = p.threads[id];
    t.id = id;
    t.priority = 40;
  }
  auto &a = p.threads.at(1), &b = p.threads.at(2), &c = p.threads.at(3),
       &d = p.threads.at(4);
  b.wake_tick = 10;
  p.set_wait(b, Wait::delay);
  a.wake_tick = 20;
  p.set_wait(a, Wait::delay);
  c.wake_tick = 10;
  p.set_wait(c, Wait::delay);
  CHECK(p.delay_head == &b);
  p.ticks = 9;
  REQUIRE(p.wake_delayed());
  CHECK(p.ready_head == nullptr);
  p.set_wait(c, Wait::dormant);
  p.threads.erase(3);
  p.ticks = 20;
  REQUIRE(p.wake_delayed());
  CHECK(p.delay_head == nullptr);
  REQUIRE(p.ready_head);
  CHECK(p.ready_head == &a);
  CHECK(a.schedule_next == &b);
  p.set_wait(b, Wait::cdvd);
  p.set_wait(a, Wait::cdvd);
  p.set_wait(d, Wait::cdvd);
  CHECK(p.ready_head == nullptr);
  CHECK(p.cdvd_head == &a);
  REQUIRE(p.make_ready(*p.cdvd_head));
  CHECK(p.cdvd_head == &b);
  REQUIRE(p.make_ready(*p.cdvd_head));
  CHECK(p.cdvd_head == &d);
  p.set_wait(d, Wait::dormant);
  CHECK(p.cdvd_head == nullptr);
  REQUIRE(p.make_ready(a));
  CHECK(p.ready_head == &b);
  CHECK(b.schedule_next == &a);
  CHECK(a.schedule_next == nullptr);
}
