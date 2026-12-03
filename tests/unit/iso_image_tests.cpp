#include "iop_state.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/runtime/host_filesystem.hpp"
#include "reemotion/runtime/iop_sif.hpp"
#include "reemotion/support/file_io.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <map>
#include <optional>
#include <unistd.h>

using namespace reemotion;
using namespace reemotion::runtime;
namespace {
void put(std::span<std::byte> bytes, std::size_t at, std::uint32_t value,
         unsigned width = 4, bool big = false) {
  REQUIRE(at + width <= bytes.size());
  for (unsigned i = 0; i < width; ++i)
    bytes[at + i] = std::byte(value >> (8 * (big ? width - 1 - i : i)));
}
std::uint32_t get(std::span<const std::uint8_t> bytes, unsigned at) {
  std::uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i)
    value |= std::uint32_t(bytes[at + i]) << (8 * i);
  return value;
}
struct Disc {
  std::filesystem::path directory, path;
  std::vector<std::byte> bytes = std::vector<std::byte>(40 * 2048);
  Disc() {
    char pattern[] = "/tmp/reemotion-iso-XXXXXX";
    const auto *name = mkdtemp(pattern);
    REQUIRE(name);
    directory = name;
    path = directory / "disc.iso";
    auto both = [&](unsigned at, unsigned value, unsigned width = 4) {
      put(bytes, at, value, width);
      put(bytes, at + width, value, width, true);
    };
    auto text = [&](unsigned at, std::string_view s) {
      std::memcpy(bytes.data() + at, s.data(), s.size());
    };
    auto record = [&](unsigned at, std::string_view name, unsigned lsn,
                      unsigned size, bool dir = false) {
      const auto length = (33 + name.size() + 1) & ~1U;
      put(bytes, at, length, 1);
      both(at + 2, lsn);
      both(at + 10, size);
      put(bytes, at + 25, dir ? 2 : 0, 1);
      both(at + 28, 1, 2);
      put(bytes, at + 32, name.size(), 1);
      text(at + 33, name);
      return length;
    };
    const unsigned pvd = 16 * 2048;
    bytes[pvd] = std::byte{1};
    text(pvd + 1, "CD001\1");
    both(pvd + 80, 40);
    both(pvd + 128, 2048, 2);
    both(pvd + 132, 22);
    put(bytes, pvd + 140, 18);
    record(pvd + 156, std::string_view("\0", 1), 20, 4096, true);
    unsigned p = 18 * 2048;
    put(bytes, p, 1, 1);
    put(bytes, p + 2, 20);
    put(bytes, p + 6, 1, 2);
    p += 10;
    put(bytes, p, 3, 1);
    put(bytes, p + 2, 23);
    put(bytes, p + 6, 1, 2);
    text(p + 8, "SUB");
    p = 20 * 2048;
    p += record(p, std::string_view("\0", 1), 20, 4096, true);
    p += record(p, std::string_view("\1", 1), 20, 4096, true);
    p += record(p, "FILE.BIN;1", 24, 3000);
    p += record(p, "FILE.BIN;2", 28, 2);
    p += record(p, "SUB", 23, 2048, true);
    record(21 * 2048, "LATE.BIN;1", 26, 5);
    p = 23 * 2048;
    p += record(p, std::string_view("\0", 1), 23, 2048, true);
    p += record(p, std::string_view("\1", 1), 20, 4096, true);
    record(p, "INNER.;1", 27, 3);
    for (unsigned i = 0; i < 3000; ++i)
      bytes[24 * 2048 + i] = std::byte(i % 251);
    text(26 * 2048, "later");
    text(27 * 2048, "sub");
    text(28 * 2048, "v2");
    save();
  }
  void save() {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    f.close();
    REQUIRE(f);
  }
  ~Disc() {
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
  }
};
struct Peer {
  std::vector<std::uint8_t> ram =
      std::vector<std::uint8_t>(REEMOTION_STUB_RAM_BYTES, 0x55);
  ReEmotionMemoryViewV1 view{};
  std::unique_ptr<EeDevices> devices;
  std::unique_ptr<SifPeerPort> port;
  std::unique_ptr<IopSifPeer> peer;
  SifPeer input;
  Sif1Receiver output;
  std::map<unsigned, unsigned> buffers;
  explicit Peer(const std::filesystem::path &path, bool force = false,
                std::span<const IopNativeModule> native = {},
                PadInputSource pad = {},
                const std::filesystem::path &root = {}) {
    view.ram = ram.data();
    devices = std::make_unique<EeDevices>(view);
    port = std::make_unique<SifPeerPort>(*devices);
    auto created = IopSifPeer::create(root, native, force, path, pad);
    REQUIRE_MESSAGE(created, (created ? "" : created.error().message));
    peer = std::move(*created);
    input = peer->input();
    output = peer->output();
    REQUIRE(input.connect(input.owner, *port) == 0);
    std::array<std::byte, 20> packet{};
    put(packet, 8, 0x80000002);
    put(packet, 16, 0x2000);
    send(packet);
    put(packet, 12, 1);
    send(std::span(packet).first(16));
    flush();
  }
  ~Peer() { input.disconnect(input.owner); }
  void send(std::span<std::byte> packet) {
    put(packet, 0, packet.size());
    const SifTransfer transfer{0x1000, static_cast<unsigned>(packet.size()),
                               0x44, packet};
    REQUIRE(output.accept_dma(output.owner, {&transfer, 1}) == 0);
    REQUIRE_MESSAGE(input.poll(input.owner, *port) == 0, peer->error());
  }
  void flush() {
    REQUIRE(devices->write(0x1000c000, 4, 0x184) == 0);
    REQUIRE_MESSAGE(input.poll(input.owner, *port) == 0, peer->error());
  }
  void elapse(std::uint64_t ticks) {
    while (ticks) {
      const auto step = std::min<std::uint64_t>(ticks, 8192);
      REQUIRE(devices->advance(devices->time_fp8() + step * 64));
      REQUIRE_MESSAGE(input.poll(input.owner, *port) == 0, peer->error());
      ticks -= step;
    }
  }
  void read_iop(unsigned address, unsigned bytes,
                unsigned destination = 0x7000) {
    std::array<std::byte, 64> packet{};
    put(packet, 8, 0x8000000c);
    put(packet, 20, 1);
    put(packet, 28, 1);
    put(packet, 32, address);
    put(packet, 36, destination);
    put(packet, 40, bytes);
    send(packet);
    flush();
  }
  unsigned bind(unsigned id) {
    std::array<std::byte, 64> packet{};
    put(packet, 8, 0x80000009);
    put(packet, 20, 1);
    put(packet, 28, 1);
    put(packet, 32, id);
    send(packet);
    flush();
    REQUIRE(get(ram, 0x2024) != 0);
    buffers[get(ram, 0x2024)] = get(ram, 0x2028);
    return get(ram, 0x2024);
  }
  void call(unsigned record, unsigned method, std::span<const std::byte> args,
            unsigned receive_size = 4, unsigned receive_address = 0x3000) {
    const SifTransfer upload{buffers.at(record),
                             static_cast<unsigned>(args.size()), 0, args};
    REQUIRE(output.accept_dma(output.owner, {&upload, 1}) == 0);
    REQUIRE(input.poll(input.owner, *port) == 0);
    std::array<std::byte, 64> packet{};
    put(packet, 8, 0x8000000a);
    put(packet, 20, 1);
    put(packet, 28, 1);
    put(packet, 32, method);
    put(packet, 36, args.size());
    put(packet, 40, receive_address);
    put(packet, 44, receive_size);
    put(packet, 48, method);
    put(packet, 52, record);
    send(packet);
  }
};
} // namespace

TEST_CASE("SIF owner automatically delivers both VBlank phases to actual SDK "
          "callbacks") {
  const auto *server = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(server);
  Disc fixture;
  for (bool force : {false, true}) {
    INFO("force_interpreter=", force);
    Peer peer(fixture.path, force, {}, {},
              std::filesystem::path(server).parent_path());
    const auto loadfile = peer.bind(0x80000006);
    for (const auto name : {"host:library.irx", "host:kernel.irx"}) {
      std::array<std::byte, 512> arguments{};
      std::memcpy(arguments.data() + 8, name, std::strlen(name) + 1);
      std::fill_n(peer.ram.begin() + 0x3000, 8, 0x55);
      peer.call(loadfile, 0, arguments, 8);
      bool complete{};
      for (unsigned step = 0; step < 256; ++step) {
        REQUIRE(peer.devices->advance(peer.devices->time_fp8() + 8192 * 64));
        peer.flush();
        if (!peer.peer->error().empty()) {
          FAIL_CHECK(peer.peer->error());
          return;
        }
        if (get(peer.ram, 0x3000) != 0x55555555) {
          complete = true;
          break;
        }
      }
      REQUIRE(complete);
      REQUIRE(static_cast<std::int32_t>(get(peer.ram, 0x3000)) > 0);
      CHECK(get(peer.ram, 0x3004) == 0);
    }
    const auto drain = [&] {
      for (unsigned step = 0; step < 80; ++step)
        peer.flush();
    };
    const auto service = [&] {
      // Callback instructions consume guest ticks after the notification edge.
      peer.flush(); // Register the event before advancing beyond its edge.
      REQUIRE(peer.devices->advance(peer.devices->time_fp8() + 8192 * 64));
      drain();
    };
    const auto read = [&](unsigned address) {
      peer.read_iop(address, 8);
      return get(peer.ram, 0x7000);
    };
    CHECK(read(0x6010) == 0);
    // Literal fp8 costs at60 Hz: start=39321600, end=43253760.
    REQUIRE(peer.devices->advance(39321599));
    drain();
    CHECK(read(0x6000) == 0);
    CHECK(read(0x6010) == 0);
    REQUIRE(peer.devices->advance(39321600));
    service();
    CHECK(read(0x6000) ==
          0x21); // priority32 handler2, then priority64 handler1.
    CHECK(read(0x6010) == 0);
    REQUIRE(peer.devices->advance(43253759));
    drain();
    CHECK(read(0x6010) == 0);
    REQUIRE(peer.devices->advance(43253760));
    service();
    CHECK(read(0x6010) == 1);
    CHECK(get(peer.ram, 0x7004) == 0x12345678);
    REQUIRE(peer.devices->advance(peer.devices->time_fp8()));
    drain();
    CHECK(read(0x6010) == 1); // Repeated time cannot replay a callback.
    REQUIRE(peer.devices->advance(78643200));
    service();
    CHECK(read(0x6000) == 0x2121);
    CHECK(read(0x6010) == 1);
    REQUIRE(peer.devices->advance(82575360));
    service();
    CHECK(read(0x6010) == 0x11);
  }
}

TEST_CASE(
    "IOP idle cache observes shared EE CDVD commands at their real deadlines") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  auto drive = std::make_shared<CdvdDrive>(*image);
  RpcRegistry registry;
  auto runtime = IopRuntime::create(registry, {}, false, {}, drive);
  REQUIRE(runtime);
  drive->initialized = true;
  REQUIRE((*runtime)->advance_time(100, 100));
  CHECK_FALSE((*runtime)->has_work());
  REQUIRE((*runtime)->advance_time(200, 100));
  // Shared drive mutation occurs outside IopRuntime, as EE CDVD RPC does.
  REQUIRE(drive->begin_read(0, 1, 0x10000, 200));
  CHECK((*runtime)->has_work());
  const auto deadline = drive->deadline();
  CHECK((*runtime)->next_deadline() == deadline);
  REQUIRE((*runtime)->advance_time(deadline - 1, deadline - 201));
  CHECK(drive->busy());
  REQUIRE((*runtime)->advance_time(deadline, 1));
  CHECK_FALSE(drive->busy());
  auto bytes = (*runtime)->memory(0x10000, 2048);
  REQUIRE(bytes);
  CHECK(std::equal(bytes->begin(), bytes->end(), fixture.bytes.begin()));
  REQUIRE((*runtime)->advance_time(deadline + 1, 1));
  REQUIRE(drive->begin_seek(0, deadline + 1));
  CHECK((*runtime)->has_work());
  const auto seek_due = drive->deadline();
  REQUIRE((*runtime)->advance_time(seek_due - 1, seek_due - deadline - 2));
  CHECK(drive->busy());
  REQUIRE((*runtime)->advance_time(seek_due, 1));
  CHECK_FALSE(drive->busy());
  (*runtime)->reset();
  REQUIRE((*runtime)->advance_time(1, 1));
  CHECK_FALSE((*runtime)->has_work());
}

TEST_CASE("LOADFILE default HLE version is four ASCII bytes") {
  Disc fixture;
  Peer peer(fixture.path);
  const auto loadfile = peer.bind(0x80000006);
  peer.call(loadfile, 255, {});
  CHECK(get(peer.ram, 0x3000) == 0x55555555); // Completion is queued.
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 0x2e2e2e2e); // "....", not integer 0x100.
}

TEST_CASE("FileIO 2540 performs actual files before separate RPC and command "
          "completions") {
  Disc fixture;
  std::vector<std::byte> image(97);
  for (const auto &[at, name] :
       std::array<std::pair<unsigned, const char *>, 4>{
           {{0, "RESET"}, {16, "ROMDIR"}, {32, "EXTINFO"}, {48, "FILEIO"}}})
    std::memcpy(image.data() + at, name, std::strlen(name));
  put(image, 28, 80);
  put(image, 60, 17);
  std::memcpy(image.data() + 80, "PsIIfileio  2540", 17);
  put(fixture.bytes, 21 * 2048 + 10, image.size());
  put(fixture.bytes, 21 * 2048 + 14, image.size(), 4, true);
  std::copy(image.begin(), image.end(), fixture.bytes.begin() + 26 * 2048);
  fixture.save();
  Peer peer(fixture.path);
  const auto reset = [&] {
    std::array<std::byte, 104> packet{};
    constexpr char path[] = "rom0:UDNL cdrom0:\\LATE.BIN;1";
    put(packet, 8, 0x80000003);
    put(packet, 16, sizeof(path) - 1);
    std::memcpy(packet.data() + 24, path, sizeof(path) - 1);
    peer.send(packet);
    REQUIRE(peer.devices->sif_registers().write_ee(4, 0x70000) == 0);
    REQUIRE(peer.input.poll(peer.input.owner, *peer.port) == 0);
    REQUIRE(peer.peer->boot_info().completed);
    std::array<std::byte, 20> init{};
    put(init, 8, 0x80000002);
    put(init, 16, 0x2000);
    peer.send(init);
    put(init, 12, 1);
    peer.send(std::span(init).first(16));
    peer.flush();
  };
  reset();
  auto binding = peer.bind(0x80000001);
  std::array<std::byte, 8> init{};
  put(init, 0, 0x4000);
  put(init, 4, 0x4440);
  peer.call(binding, 255, init, 8);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 0x30343532); // "2540"
  CHECK(get(peer.ram, 0x3004) == 0x2e2e2e2e);
  const auto args = [&](unsigned size) {
    std::vector<std::byte> bytes(size);
    put(bytes, 0, 77);
    put(bytes, 4, 0x6000);
    put(bytes, 8, 4);
    return bytes;
  };
  const auto complete = [&](unsigned method, const auto &request) {
    std::fill_n(peer.ram.begin() + 0x4000, 32, 0x55);
    peer.call(binding, method, request);
    CHECK(get(peer.ram, 0x4000) == 0x55555555);
    peer.flush();
    CHECK(get(peer.ram, 0x3000) == 1); // RPC accepts actual completed work.
    CHECK(get(peer.ram, 0x2008) == 0x80000008);
    CHECK(get(peer.ram, 0x4000) == 77);
    CHECK(get(peer.ram, 0x4004) == method);
    CHECK(get(peer.ram, 0x4008) == 0x6000);
    CHECK(get(peer.ram, 0x400c) == (method == 22 ? 8 : 4));
    CHECK(get(peer.ram, 0x6000) == 0x55555555); // Real EE handler must copy it.
    peer.flush();
    CHECK(get(peer.ram, 0x2008) == 0x80000011);
    return get(peer.ram, 0x4010);
  };
  auto open = args(276);
  put(open, 12, 1);
  constexpr char path[] = "cdrom0:\\FILE.BIN;1";
  std::memcpy(open.data() + 20, path, sizeof(path));
  const auto fd = complete(0, open);
  REQUIRE(fd > 0);
  REQUIRE(fd < INT32_MAX);
  auto read = args(24);
  put(read, 12, fd);
  put(read, 16, 0x7003);
  put(read, 20, 37);
  CHECK(complete(2, read) == 37);
  for (unsigned i = 0; i < 37; ++i)
    CHECK(peer.ram[0x7003 + i] == i);
  CHECK(peer.ram[0x7002] == 0x55);
  CHECK(peer.ram[0x7028] == 0x55);
  auto seek = args(32);
  put(seek, 8, 8);
  put(seek, 12, fd);
  put(seek, 16, 0xfffffffe);
  put(seek, 20, 0xffffffff);
  put(seek, 24, 2);
  CHECK(complete(22, seek) == 2998);
  CHECK(get(peer.ram, 0x4014) == 0);
  CHECK(complete(2, read) == 2);
  CHECK(peer.ram[0x7003] == 237);
  CHECK(peer.ram[0x7004] == 238);
  auto write = args(92);
  put(write, 12, fd);
  put(write, 16, 0x7003);
  put(write, 20, 4);
  put(write, 24, 4);
  put(write, 28, 0x44332211);
  CHECK(complete(3, write) == std::uint32_t(-30)); // The ISO is read-only.
  auto stat = args(272);
  put(stat, 12, 0x8000);
  std::memcpy(stat.data() + 16, path, sizeof(path));
  CHECK(complete(12, stat) == 0);
  CHECK(get(peer.ram, 0x4014) == 0x8000);
  CHECK(get(peer.ram, 0x4020) == 3000);
  CHECK(get(peer.ram, 0x8000) == 0x55555555); // Guest copies metadata too.
  auto close = args(16);
  put(close, 12, fd);
  CHECK(complete(1, close) == 0);
  CHECK(complete(2, read) == std::uint32_t(-9));
  constexpr char missing[] = "cdrom0:\\MISSING.;1";
  std::memcpy(open.data() + 20, missing, sizeof(missing));
  CHECK(complete(0, open) == std::uint32_t(-2));
  // Reset revokes the pending completion notification and registered buffers.
  peer.call(binding, 1, close);
  reset();
  binding = peer.bind(0x80000001);
  CHECK(get(peer.ram, 0x2008) == 0x80000008);
  peer.flush();
  CHECK(get(peer.ram, 0x2008) == 0x80000008);
}

TEST_CASE(
    "CDVD sector readiness and stream DMA publish only at virtual deadlines") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  CdvdDrive drive(*image);
  std::array<std::byte, 4 * 2048> ring;
  ring.fill(std::byte{0x55});
  REQUIRE(drive.stream_init(ring, 2));
  CHECK_FALSE(drive.stream_start(24, 0));
  drive.initialized = true;
  REQUIRE(drive.stream_start(24, 0));
  CHECK(drive.stream_stat() == 0);
  CHECK(drive.deadline() == 1119574);
  REQUIRE(drive.complete(1119573));
  CHECK(ring[0] == std::byte{0x55});
  REQUIRE(drive.complete(1119574));
  CHECK(drive.ready_sectors() == 1);
  CHECK(drive.stream_stat() == 0);
  CHECK(drive.deadline() == 1125718);
  REQUIRE(drive.complete(1125717));
  CHECK(ring[0] == std::byte{0x55});
  REQUIRE(drive.complete(1125718));
  CHECK(drive.stream_stat() == 0); // First sector is not a complete bank.
  CHECK(ring[0] == std::byte{});
  REQUIRE(drive.complete(1139371));
  CHECK(drive.stream_stat() == 0);
  REQUIRE(drive.complete(1139372));
  CHECK(drive.stream_stat() == 2);
  auto one = drive.stream_read(6, 1139372);
  REQUIRE(one);
  REQUIRE(one->size() == 4096);
  CHECK(
      std::equal(one->begin(), one->end(), fixture.bytes.begin() + 24 * 2048));
  CHECK(drive.stream_stat() == 0);
  auto empty = drive.stream_read(1, 1139372);
  REQUIRE(empty);
  CHECK(empty->empty());
  CHECK(ring[4096] == std::byte{0x55});
  CHECK_FALSE(drive.complete(1125717)); // No hidden time rewind.
}
TEST_CASE("CDVD full stream ring retains sixteen ready sectors and resumes DMA "
          "once") {
  Disc fixture;
  fixture.bytes.resize(80 * 2048);
  put(fixture.bytes, 16 * 2048 + 80, 80);
  put(fixture.bytes, 16 * 2048 + 84, 80, 4, true);
  fixture.save();
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  CdvdDrive drive(*image);
  drive.initialized = true;
  std::array<std::byte, 4 * 2048> ring;
  ring.fill(std::byte{0x55});
  REQUIRE(drive.stream_init(ring, 2));
  REQUIRE(drive.stream_start(24, 0));
  REQUIRE(drive.complete(2000000));
  CHECK(drive.stream_stat() == 4);
  CHECK(drive.ready_sectors() == 16);
  CHECK(drive.deadline() == 0); // Hardware backpressure, no synthetic retry.
  const auto full = ring;
  REQUIRE(drive.complete(3000000));
  CHECK(ring == full);
  auto first = drive.stream_read(6, 3000000);
  REQUIRE(first);
  REQUIRE(first->size() == 8192);
  CHECK(std::equal(first->begin(), first->end(),
                   fixture.bytes.begin() + 24 * 2048));
  CHECK(drive.stream_stat() == 0);
  CHECK(drive.ready_sectors() == 16);
  CHECK(drive.deadline() == 3024576);
  ring.fill(std::byte{0x66});
  REQUIRE(drive.complete(3024575));
  CHECK(ring[0] == std::byte{0x66});
  REQUIRE(drive.complete(3024576));
  CHECK(drive.stream_stat() == 4);
  CHECK(ring[0] == std::byte{'v'});
  CHECK(ring[1] == std::byte{'2'});
  auto next = drive.stream_read(5, 3024576);
  REQUIRE(next);
  REQUIRE(next->size() == 8192);
  CHECK(std::equal(next->begin(), next->end(),
                   fixture.bytes.begin() + 28 * 2048));
  const auto before = ring;
  CHECK_FALSE(drive.stream_seek(80, 3024576));
  CHECK(ring == before);
  CHECK_FALSE(drive.stream_read(513, 3024576));
  CHECK(ring == before);
  drive.stream_stop();
  REQUIRE(drive.complete(5000000));
  CHECK(ring == before);
  CHECK_FALSE(drive.stream_read(1, 5000000));
  REQUIRE(drive.stream_start(39, 5000000));
  drive.reset();
  REQUIRE(drive.complete(7000000));
  CHECK(ring == before);
  CHECK_FALSE(drive.stream_overlaps(ring));
  CHECK(drive.image == *image);
}
TEST_CASE(
    "CDVD stream pause retains DMA prefix and lets bounded read-ahead finish") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  CdvdDrive drive(*image);
  drive.initialized = true;
  std::array<std::byte, 8192> ring;
  ring.fill(std::byte{0x55});
  REQUIRE(drive.stream_init(ring, 2));
  REQUIRE(drive.stream_start(24, 0));
  REQUIRE(drive.complete(1119574));
  REQUIRE(drive.stream_pause(1119674));
  REQUIRE(drive.stream_pause(1119674));
  REQUIRE(drive.complete(2000000));
  CHECK(drive.stream_stat() == 0);
  CHECK(drive.ready_sectors() == 16);
  CHECK(drive.deadline() == 0);
  CHECK(ring[0] == std::byte{0x55});
  REQUIRE(drive.stream_resume(2000000));
  CHECK(drive.deadline() == 2006044);
  REQUIRE(drive.complete(2006043));
  CHECK(ring[0] == std::byte{0x55});
  REQUIRE(drive.complete(2006044));
  CHECK(drive.stream_stat() ==
        0); // DMA prefix exists; bank remains incomplete.
  REQUIRE(drive.complete(2024476));
  CHECK(drive.stream_stat() == 4);
  CHECK(ring[0] == std::byte{});
}
TEST_CASE(
    "CDVD stream EOF retains the last accepted sector and reports error") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  CdvdDrive drive(*image);
  drive.initialized = true;
  std::array<std::byte, 8192> ring{};
  REQUIRE(drive.stream_init(ring, 2));
  REQUIRE(drive.stream_start(39, 0));
  REQUIRE(drive.complete(2000000));
  CHECK(drive.stream_stat() == 1);
  CHECK(drive.deadline() == 0);
  auto end = drive.stream_read(4, 2000000);
  REQUIRE(end);
  CHECK(end->size() == 2048);
  CHECK(drive.error == 0x30);
  CHECK(drive.stream_stat() == 0);
}
TEST_CASE("CDVD profiling counts virtual readiness and DMA without duplicate "
          "reset publication") {
#if REEMOTION_ENABLE_PROFILING
  const auto before = profiling::runtime_statistics();
  {
    Disc fixture;
    fixture.bytes.resize(80 * 2048);
    put(fixture.bytes, 16 * 2048 + 80, 80);
    put(fixture.bytes, 16 * 2048 + 84, 80, 4, true);
    fixture.save();
    auto image = support::IsoImage::open(fixture.path);
    REQUIRE(image);
    CdvdDrive drive(*image);
    drive.initialized = true;
    std::array<std::byte, 4 * 2048> ring{};
    REQUIRE(drive.stream_init(ring, 2));
    REQUIRE(drive.stream_start(24, 0));
    REQUIRE(drive.complete(2000000));
    auto bytes = drive.stream_read(2, 2000000);
    REQUIRE(bytes);
    REQUIRE(drive.complete(3000000));
    drive.reset();
  }
  const auto after = profiling::runtime_statistics();
  const auto delta = [&](profiling::RuntimeMetric metric) {
    const auto i = static_cast<unsigned>(metric);
    return after[i] - before[i];
  };
  CHECK(delta(profiling::RuntimeMetric::cdvd_ready_sectors) == 22);
  CHECK(delta(profiling::RuntimeMetric::cdvd_dma_sectors) == 6);
  CHECK(delta(profiling::RuntimeMetric::cdvd_stream_read_calls) == 1);
  CHECK(after[static_cast<unsigned>(
            profiling::RuntimeMetric::cdvd_cache_high_water)] == 16);
#endif
}

TEST_CASE("CDVD owned commands preserve busy deadlines bytes and reset "
          "cancellation") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  CdvdDrive drive(*image);
  CHECK_FALSE(drive.begin_read(24, 1, 0x10000, 100));
  drive.initialized = true;
  REQUIRE(drive.begin_read(24, 1, 0x10000, 100));
  CHECK(drive.busy());
  CHECK(drive.deadline() == 1125818);
  CHECK_FALSE(drive.begin_read(25, 1, 0x20000, 101));
  CHECK_FALSE(drive.begin_seek(25, 101));
  auto early = drive.complete(1125817);
  REQUIRE(early);
  CHECK_FALSE(*early);
  auto done = drive.complete(1125818);
  REQUIRE(done);
  REQUIRE(*done);
  CHECK((**done).destination == 0x10000);
  CHECK((**done).reason == 1);
  REQUIRE((**done).bytes.size() == 2048);
  CHECK(std::equal((**done).bytes.begin(), (**done).bytes.end(),
                   fixture.bytes.begin() + 24 * 2048));
  CHECK_FALSE(drive.busy());
  done = drive.complete(1125818);
  REQUIRE(done);
  CHECK_FALSE(*done);
  REQUIRE(drive.begin_seek(25, 1500000));
  CHECK(drive.deadline() == 2605920);
  done = drive.complete(2605920);
  REQUIRE(done);
  REQUIRE(*done);
  CHECK((**done).reason == 4);
  CHECK_FALSE(drive.begin_read(40, 1, 0x10000, 3000000));
  CHECK(drive.error == 0x30);
  REQUIRE(drive.begin_read(24, 1, 0x10000, 3000000));
  drive.reset();
  CHECK_FALSE(drive.busy());
  done = drive.complete(UINT64_MAX);
  REQUIRE(done);
  CHECK_FALSE(*done);
}

TEST_CASE("CDVD service cycle profile matches original IOP instruction paths "
          "and PCSX2 SIF timing") {
  CHECK(CdvdDrive::stream_start_ticks == 281);
  CHECK(CdvdDrive::stream_rpc_ticks(0) == 191);
  CHECK(CdvdDrive::stream_rpc_ticks(1) == 713);
  CHECK(CdvdDrive::stream_rpc_ticks(8) == 2248);
  CHECK(CdvdDrive::stream_rpc_ticks(16) == 4345);
  CHECK(CdvdDrive::stream_rpc_ticks(8, 16, 14) == 2358);
  CHECK(CdvdDrive::stream_rpc_ticks(1, 0) == UINT64_MAX);
  CHECK(CdvdDrive::stream_rpc_ticks(1, 16, 16) == UINT64_MAX);
}

TEST_CASE("CDVD stream RPC separates startup, nonblocking reads and SIF "
          "publication cycles") {
  Disc fixture;
  Peer peer(fixture.path);
  const auto init = peer.bind(0x80000592), stream = peer.bind(0x80000595);
  std::array<std::byte, 20> args{};
  put(args, 0, 1);
  peer.call(init, 0, std::span(args).first(4), 16);
  peer.flush();
  put(args, 0, 2);
  put(args, 4, 1);
  put(args, 8, 0x180000);
  put(args, 12, 5);
  peer.call(stream, 9, args);
  peer.flush();
  REQUIRE(get(peer.ram, 0x3000) == 1);
  peer.ram[0x3000] = 0x77;
  put(args, 0, 24);
  put(args, 12, 1);
  peer.call(stream, 9, args);
  peer.elapse(1139371);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 0x77);
  peer.elapse(1);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 1);
  put(args, 4, 3);
  put(args, 8, 0x4000);
  put(args, 12, 2);
  peer.call(stream, 9, args);
  peer.elapse(759);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 1);
  CHECK(peer.ram[0x4000] == 0x55);
  REQUIRE(peer.devices->write(0x1000f590, 4, 0x10000) == 0);
  peer.elapse(1);
  peer.flush();
  CHECK(peer.ram[0x4000] == 0x55);
  REQUIRE(peer.devices->write(0x1000f590, 4, 0) == 0);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 2);
  CHECK(get(peer.ram, 0x4000) == 0x03020100);
  CHECK(peer.ram[0x5000] == 0x55);
  peer.call(stream, 9, args);
  peer.elapse(191);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) ==
        0); // Active, temporarily empty; no drive error.
  peer.elapse(1000000);
  peer.call(stream, 9, args);
  peer.elapse(760);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 2);
  CHECK(get(peer.ram, 0x4000) == 0x6574616c);
  put(args, 12, 3);
  peer.call(stream, 9, args);
  peer.flush();
  put(args, 12, 2);
  peer.call(stream, 9, args);
  peer.elapse(191);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 0x00120000);
}

TEST_CASE("CDVD paused startup waits for real resume events without completing "
          "or polling") {
  Disc fixture;
  Peer peer(fixture.path);
  const auto init = peer.bind(0x80000592), stream = peer.bind(0x80000595);
  std::array<std::byte, 20> args{};
  put(args, 0, 1);
  peer.call(init, 0, std::span(args).first(4), 16);
  peer.flush();
  put(args, 0, 2);
  put(args, 4, 1);
  put(args, 8, 0x180000);
  put(args, 12, 5);
  peer.call(stream, 9, args);
  peer.flush();
  peer.ram[0x3000] = 0x77;
  put(args, 0, 24);
  put(args, 12, 1);
  peer.call(stream, 9, args);
  put(args, 12, 7);
  peer.call(stream, 9, args, 4, 0x3020);
  peer.flush();
  peer.elapse(2000000);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 0x77);
  CHECK(get(peer.ram, 0x3020) == 1);
  CHECK(peer.input.next_event(peer.input.owner, peer.devices->time_fp8()) == 0);
  put(args, 12, 8);
  peer.call(stream, 9, args, 4, 0x3020);
  peer.flush();
  peer.elapse(12287);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 0x77);
  peer.elapse(1);
  peer.flush();
  CHECK(get(peer.ram, 0x3000) == 1);
}

TEST_CASE("CDVD deferred stream RPC reset cannot publish old sectors") {
  Disc fixture;
  Peer peer(fixture.path);
  const auto init = peer.bind(0x80000592), stream = peer.bind(0x80000595);
  std::array<std::byte, 20> args{};
  put(args, 0, 1);
  peer.call(init, 0, std::span(args).first(4), 16);
  peer.flush();
  put(args, 0, 2);
  put(args, 4, 1);
  put(args, 8, 0x180000);
  put(args, 12, 5);
  peer.call(stream, 9, args);
  peer.flush();
  put(args, 0, 24);
  put(args, 12, 1);
  peer.call(stream, 9, args);
  peer.flush();
  peer.elapse(1200000);
  peer.flush();
  put(args, 8, 0x4000);
  put(args, 12, 2);
  peer.call(stream, 9, args);
  // A separate initialization request resets the generation before completion.
  put(args, 0, 1);
  peer.call(init, 0, std::span(args).first(4), 16, 0x3020);
  peer.flush();
  peer.flush(); // Deliver init and the independently queued canceled read.
  CHECK(get(peer.ram, 0x3000) == 0x00130000);
  CHECK(peer.ram[0x4000] == 0x55);
  peer.elapse(CdvdDrive::stream_rpc_ticks(3));
  peer.flush();
  CHECK(peer.ram[0x4000] == 0x55);
}

TEST_CASE("CDVD sector and DMA events preserve complete bytes across cache and "
          "guest ring wraps") {
  Disc fixture;
  fixture.bytes.resize(120 * 2048);
  put(fixture.bytes, 16 * 2048 + 80, 120);
  put(fixture.bytes, 16 * 2048 + 84, 120, 4, true);
  for (unsigned sector = 24; sector < 120; ++sector)
    for (unsigned byte = 0; byte < 2048; ++byte)
      fixture.bytes[sector * 2048 + byte] =
          std::byte((sector * 17 + byte) % 251);
  fixture.save();
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  CdvdDrive drive(*image);
  drive.initialized = true;
  std::array<std::byte, 6 * 2048> ring{};
  REQUIRE(drive.stream_init(ring, 2));
  REQUIRE(drive.stream_start(24, 0));
  std::uint64_t now{};
  unsigned received{};
  while (received < 96) {
    const auto due = drive.deadline();
    REQUIRE(due > now);
    now = due;
    REQUIRE(drive.complete(now));
    auto bytes = drive.stream_read(1 + (received % 5), now);
    REQUIRE(bytes);
    REQUIRE(bytes->size() <= (96 - received) * 2048);
    CHECK(std::equal(bytes->begin(), bytes->end(),
                     fixture.bytes.begin() + (24 + received) * 2048));
    received += bytes->size() / 2048;
  }
  CHECK(drive.error == 0x30);
  CHECK(drive.deadline() == 0);
  CHECK(drive.stream_stat() == 0);
}

TEST_CASE(
    "IOP blocking stream read suspends and preserves partial bytes on stop") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  RpcRegistry registry;
  auto state = std::make_unique<IopRuntime::Impl>(registry);
  auto &p = *state;
  p.drive = std::make_shared<CdvdDrive>(*image);
  p.drive->initialized = true;
  auto ring = std::span(p.ram).subspan(0x180000, 8192);
  REQUIRE(p.drive->stream_init(ring, 2));
  REQUIRE(p.drive->stream_start(24, 0));
  std::fill(p.ram.begin() + 0x10000, p.ram.begin() + 0x12004, std::byte{0x55});
  auto &t = p.threads[1];
  t.id = 1;
  t.cpu.gpr[4] = 3;
  t.cpu.gpr[5] = 0x10000;
  t.cpu.gpr[6] = 1;
  t.cpu.gpr[7] = 0x12000;
  t.cpu.gpr[31] = 0x2000;
  std::uint32_t cycles{};
  REQUIRE(p.invoke(t, {0, 57, "cdvdman", 0x0101}, cycles));
  CHECK(cycles == 1); // No measured CDVD service charge is invented here.
  CHECK(t.wait == IopRuntime::Impl::Wait::cdvd_stream);
  CHECK(p.cdvd_stream_head == &t);
  CHECK(t.cpu.pc == 0x2000);
  CHECK(t.cpu.gpr[2] == 0);
  CHECK(p.ram[0x10000] == std::byte{0x55});
  p.ticks = 1125718;
  REQUIRE(p.drive->complete(p.ticks));
  REQUIRE(p.resume_cdvd_stream());
  CHECK(t.wait == IopRuntime::Impl::Wait::cdvd_stream);
  REQUIRE(t.stream_read);
  CHECK(t.stream_read->done == 0);
  p.ticks = 1139372;
  REQUIRE(p.drive->complete(p.ticks));
  REQUIRE(p.resume_cdvd_stream());
  REQUIRE(t.stream_read);
  CHECK(t.stream_read->done == 2);
  CHECK(p.ram[0x10000] == std::byte{});
  CHECK(p.ram[0x11000] == std::byte{0x55});
  p.drive->stream_stop();
  REQUIRE(p.resume_cdvd_stream());
  CHECK(t.wait == IopRuntime::Impl::Wait::ready);
  CHECK(t.cpu.gpr[2] == 2);
  CHECK(iop_get(p.ram, 0x12000) == 0x13);
  CHECK(p.cdvd_stream_head == nullptr);
  CHECK_FALSE(t.stream_read);
  CHECK(p.ram[0x11000] == std::byte{0x55});
}
TEST_CASE("CDVD accepted media failure is terminal until reset without "
          "publishing bytes") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  CdvdDrive drive(*image);
  drive.initialized = true;
  std::array<std::byte, 8192> ring;
  ring.fill(std::byte{0x55});
  REQUIRE(drive.stream_init(ring, 2));
  REQUIRE(drive.stream_start(24, 0));
  std::filesystem::resize_file(fixture.path, 24 * 2048);
  CHECK_FALSE(drive.complete(1119574));
  CHECK(drive.error == 0x30);
  CHECK(drive.stream_stat() == 0);
  CHECK(ring[0] == std::byte{0x55});
  fixture.save();
  CHECK_FALSE(drive.complete(2000000));
  CHECK(ring[0] == std::byte{0x55});
  drive.reset();
  drive.initialized = true;
  REQUIRE(drive.stream_init(ring, 2));
  REQUIRE(drive.stream_start(24, 0));
  REQUIRE(drive.complete(2000000));
  CHECK(drive.stream_stat() == 4);
}
TEST_CASE(
    "CDVD disconnect reset revokes pending RPC data and future completion") {
  Disc fixture;
  Peer p(fixture.path);
  const auto init = p.bind(0x80000592), read = p.bind(0x80000595);
  std::array<std::byte, 16> args{};
  put(args, 0, 1);
  p.call(init, 0, std::span(args).first(4), 16);
  p.flush();
  put(args, 0, 24);
  put(args, 4, 1);
  put(args, 8, 0x5000);
  p.call(read, 1, args);
  p.flush();
  CHECK(p.ram[0x5000] == 0x55);
  p.input.disconnect(p.input.owner);
  REQUIRE(p.input.connect(p.input.owner, *p.port) == 0);
  p.elapse(1200000);
  p.flush();
  CHECK(p.ram[0x5000] == 0x55);
  const auto stable = p.ram;
  p.elapse(100000);
  p.flush();
  CHECK(p.ram == stable);
}

TEST_CASE(
    "ISO reader preserves versions, sector padding and bounded file offsets") {
  Disc fixture;
  auto opened = support::IsoImage::open(fixture.path);
  REQUIRE_MESSAGE(opened, (opened ? "" : opened.error().message));
  auto &disc = **opened;
  CHECK(disc.sectors() == 40);
  auto file = disc.find("cdrom0:\\file.bin;1");
  REQUIRE(file);
  CHECK(file->lsn == 24);
  CHECK(file->size == 3000);
  REQUIRE(disc.find("/FILE.BIN"));
  auto version = disc.find("/FILE.BIN;2");
  REQUIRE(version);
  CHECK(version->size == 2);
  CHECK_FALSE(disc.find("/FILE.BIN;3"));
  CHECK_FALSE(disc.find("/FILE"));
  auto late = disc.find("/LATE.BIN;1");
  REQUIRE(late);
  CHECK(late->lsn == 26);
  auto sub = disc.find("cdrom:/sub/inner.;1");
  REQUIRE(sub);
  CHECK(sub->lsn == 27);
  auto list = disc.list("/");
  REQUIRE(list);
  CHECK(list->size() == 4);
  auto nested = disc.list("/SUB");
  REQUIRE(nested);
  CHECK(nested->size() == 1);
  CHECK_FALSE(disc.find("cdrom0:/../FILE.BIN;1"));
  CHECK_FALSE(disc.find(std::string("/FILE\0.BIN", 10)));
  auto bytes = disc.read_file(*file, 2041, 1000);
  REQUIRE(bytes);
  REQUIRE(bytes->size() == 959);
  for (unsigned i = 0; i < bytes->size(); ++i)
    CHECK((*bytes)[i] == std::byte((2041 + i) % 251));
  REQUIRE(disc.read_file(*file, UINT64_MAX, 32));
  CHECK_FALSE(disc.read_sectors(UINT32_MAX, 2));
  CHECK_FALSE(disc.read_sectors(39, 2));
  CHECK_FALSE(disc.read_sectors(0, UINT32_MAX));
  auto sector = disc.read_sectors(24, 1);
  REQUIRE(sector);
  CHECK(sector->size() == 2048);
  CHECK(std::equal(sector->begin(), sector->end(),
                   fixture.bytes.begin() + 24 * 2048));
}

TEST_CASE(
    "ISO filesystem handles are read only and reset without unmounting media") {
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  HostFileSystem files(fixture.directory / "missing-host", *image);
  CHECK_FALSE(std::filesystem::exists(fixture.directory / "missing-host"));
  const auto fd = files.open("cdrom0:\\FILE.BIN;1", 1);
  REQUIRE(fd >= 3);
  CHECK(files.open("cdrom0:/FILE.BIN;1", 2) == -30);
  CHECK(files.mkdir("cdrom0:/NEW") == -30);
  CHECK(files.remove("cdrom0:/FILE.BIN;1") == -30);
  CHECK(files.write(fd, {}) == -30);
  CHECK(files.seek(fd, -1, 0) == -22);
  CHECK(files.seek(fd, -3, 2) == 2997);
  auto tail = files.read(fd, 100);
  REQUIRE(tail.result == 3);
  CHECK(tail.bytes[0] == std::byte(2997 % 251));
  CHECK(files.read(fd, 1).result == 0);
  CHECK(files.seek(fd, INT64_MIN, 1) == -22);
  REQUIRE(files.seek(fd, INT64_MAX, 0) == INT64_MAX);
  CHECK(files.seek(fd, 1, 1) == -22);
  auto stat = files.stat("cdrom0:/FILE.BIN;1");
  CHECK(stat.result == 0);
  files.reset();
  CHECK(files.read(fd, 1).result == -9);
  CHECK(files.open("cdrom0:/SUB/INNER.;1", 1) >= 3);
}

TEST_CASE(
    "ISO metadata rejects truncated, excessive and invalid directory records") {
  Disc fixture;
  SUBCASE("primary descriptor follows a boot descriptor") {
    std::copy_n(fixture.bytes.begin() + 16 * 2048, 2048,
                fixture.bytes.begin() + 17 * 2048);
    fixture.bytes[16 * 2048] = std::byte{};
    fixture.save();
    auto image = support::IsoImage::open(fixture.path);
    REQUIRE(image);
    REQUIRE((*image)->find("/LATE.BIN;1"));
  }
  SUBCASE("invalid descriptor") {
    fixture.bytes[16 * 2048 + 1] = std::byte{};
    fixture.save();
    CHECK_FALSE(support::IsoImage::open(fixture.path));
  }
  SUBCASE("short physical image") {
    fixture.bytes.resize(16 * 2048);
    fixture.save();
    CHECK_FALSE(support::IsoImage::open(fixture.path));
  }
  SUBCASE("volume exceeds physical image") {
    put(fixture.bytes, 16 * 2048 + 80, 41);
    fixture.save();
    CHECK_FALSE(support::IsoImage::open(fixture.path));
  }
  SUBCASE("directory name exceeds record") {
    fixture.bytes[20 * 2048 + 68 + 32] = std::byte{255};
    fixture.save();
    auto image = support::IsoImage::open(fixture.path);
    REQUIRE(image);
    CHECK_FALSE((*image)->find("FILE.BIN;1"));
  }
  SUBCASE("extent exceeds physical image") {
    put(fixture.bytes, 20 * 2048 + 68 + 2, 41);
    put(fixture.bytes, 20 * 2048 + 68 + 6, 41, 4, true);
    fixture.save();
    auto image = support::IsoImage::open(fixture.path);
    REQUIRE(image);
    CHECK_FALSE((*image)->find("FILE.BIN;1"));
  }
}

TEST_CASE("CDVD RPC reads queue actual ISO bytes before SIF completion without "
          "replay") {
  Disc fixture;
  Peer p(fixture.path);
  const auto init = p.bind(0x80000592), read = p.bind(0x80000595);
  const auto search = p.bind(0x80000597), ready = p.bind(0x8000059c);
  std::array<std::byte, 4> zero{};
  p.call(read, 0x0e, {}); // NDiskReady: zero arguments, uninitialized drive.
  CHECK(get(p.ram, 0x3000) == 0x55555555);
  p.flush();
  CHECK(get(p.ram, 0x3000) == 6);
  p.call(init, 0, zero, 16);
  p.flush();
  CHECK(get(p.ram, 0x300c) == 0xff);
  p.call(read, 0x0e, {});
  CHECK(get(p.ram, 0x3000) == 0); // New readiness is still queued.
  p.flush();
  CHECK(get(p.ram, 0x3000) == 2);
  p.call(ready, 0, zero);
  p.flush();
  CHECK(get(p.ram, 0x3000) == 2);
  std::vector<std::byte> args(0x128);
  const char path[] = "\\FILE.BIN;1";
  std::memcpy(args.data() + 0x24, path, sizeof(path));
  put(args, 0x124, 0x4001);
  p.call(search, 0, args);
  CHECK(p.ram[0x4001] == 0x55);
  p.flush();
  CHECK(get(p.ram, 0x3000) == 1);
  CHECK(get(p.ram, 0x4001) == 24);
  CHECK(get(p.ram, 0x4005) == 3000);
  CHECK(p.ram[0x4000] == 0x55);
  CHECK(p.ram[0x4025] == 0x55);
  args.assign(16, std::byte{});
  put(args, 0, 24);
  put(args, 4, 1);
  put(args, 8, 0xa0005003);
  p.call(read, 1, args);
  CHECK(p.ram[0x5003] == 0x55);
  p.flush();
  CHECK(p.ram[0x5003] == 0x55);
  p.elapse(1125717);
  p.flush();
  CHECK(p.ram[0x5003] == 0x55);
  p.elapse(1);
  p.flush();
  for (unsigned i = 0; i < 2048; ++i)
    CHECK(p.ram[0x5003 + i] == i % 251);
  CHECK(p.ram[0x5002] == 0x55);
  CHECK(p.ram[0x5803] == 0x55);
  const auto completed = p.ram;
  REQUIRE(p.input.poll(p.input.owner, *p.port) == 0);
  CHECK(p.ram == completed);
  put(args, 0, 40);
  p.call(read, 1, args);
  p.flush();
  CHECK(get(p.ram, 0x3000) == UINT32_MAX);
  CHECK(std::equal(p.ram.begin() + 0x5003, p.ram.begin() + 0x5803,
                   completed.begin() + 0x5003));
}

TEST_CASE("CDVD SDK reads larger than one image chunk publish callback edges "
          "and byte progress without a scalar receive buffer") {
  Disc fixture;
  fixture.bytes.resize(600 * 2048);
  put(fixture.bytes, 16 * 2048 + 80, 600);
  put(fixture.bytes, 16 * 2048 + 84, 600, 4, true);
  constexpr unsigned bytes = 513 * 2048, destination = 0x10003;
  for (unsigned i = 0; i < bytes; ++i)
    fixture.bytes[24 * 2048 + i] = std::byte((i / 2048 + i) % 251);
  fixture.save();
  Peer peer(fixture.path);
  const auto init = peer.bind(0x80000592), read = peer.bind(0x80000595);
  std::array<std::byte, 4> zero{};
  peer.call(init, 0, zero, 16);
  peer.flush();
  std::array<std::byte, 24> args{};
  put(args, 0, 24);
  put(args, 4, 513);
  put(args, 8, 0xa0010003);
  put(args, 16, 0x5000);
  put(args, 20, 0x5100);
  peer.call(read, 1, args, 0);
  CHECK(peer.ram[destination + 61] == 0x55);
  CHECK(get(peer.ram, 0x5000) == 0x55555555);
  CHECK(get(peer.ram, 0x5100) == 0x55555555);
  peer.elapse(CdvdDrive::seek_ticks +
              513 * (CdvdDrive::sector_ticks + CdvdDrive::dma_sector_ticks));
  peer.flush();
  CHECK(get(peer.ram, 0x5000) == 61);
  CHECK(get(peer.ram, 0x5004) == 3);
  CHECK(get(peer.ram, 0x5008) == 0x10003);
  CHECK(get(peer.ram, 0x500c) == 0x110800);
  CHECK(get(peer.ram, 0x5100) == 0x100800); // Bytes, not sectors.
  const auto expected = std::span(fixture.bytes).subspan(24 * 2048, bytes);
  CHECK(std::equal(
      peer.ram.begin() + destination + 61,
      peer.ram.begin() + destination + bytes - 3, expected.begin() + 61,
      [](auto a, auto b) { return a == std::to_integer<unsigned>(b); }));
  CHECK(std::all_of(peer.ram.begin() + destination,
                    peer.ram.begin() + destination + 61,
                    [](auto b) { return b == 0x55; }));
  CHECK(peer.ram[destination + bytes - 1] == 0x55);
  // The real SDK callback copies these two edge records after RPC_END. The
  // commercial integration runs that actual guest callback; here verify its
  // independent wire layout reconstructs every byte and preserves canaries.
  std::copy_n(peer.ram.begin() + 0x5010, 61, peer.ram.begin() + destination);
  std::copy_n(peer.ram.begin() + 0x5050, 3,
              peer.ram.begin() + destination + bytes - 3);
  CHECK(std::equal(
      peer.ram.begin() + destination, peer.ram.begin() + destination + bytes,
      expected.begin(),
      [](auto a, auto b) { return a == std::to_integer<unsigned>(b); }));
  CHECK(peer.ram[destination - 1] == 0x55);
  CHECK(peer.ram[destination + bytes] == 0x55);
  // Decline a request whose encoded SIF chain would exceed the existing
  // receive-batch bound, before reading data or publishing any guest bytes.
  put(args, 4, 8192);
  const SifTransfer upload{peer.buffers.at(read), unsigned(args.size()), 0,
                           args};
  REQUIRE(peer.output.accept_dma(peer.output.owner, {&upload, 1}) == 0);
  REQUIRE(peer.input.poll(peer.input.owner, *peer.port) == 0);
  std::array<std::byte, 64> packet{};
  put(packet, 0, 64);
  put(packet, 8, 0x8000000a);
  put(packet, 20, 1);
  put(packet, 28, 1);
  put(packet, 32, 1);
  put(packet, 36, 24);
  put(packet, 48, 1);
  put(packet, 52, read);
  const auto before = peer.ram;
  const SifTransfer request{0x1000, 64, 0x44, packet};
  REQUIRE(peer.output.accept_dma(peer.output.owner, {&request, 1}) == 0);
  CHECK(peer.input.poll(peer.input.owner, *peer.port) != 0);
  CHECK(peer.peer->error() == "CDVD read exceeds encoded SIF0 batch capacity");
  CHECK(peer.ram == before);
}

TEST_CASE("Selected real ISO exposes literal BOOT2 configuration and "
          "executable bytes" *
          doctest::skip(std::getenv("REEMOTION_TEST_REAL_ISO") == nullptr)) {
  const auto *path = std::getenv("REEMOTION_TEST_REAL_ISO");
  REQUIRE(path);
  auto image = support::IsoImage::open(path);
  REQUIRE_MESSAGE(image, (image ? "" : image.error().message));
  auto config = (*image)->find("cdrom0:\\SYSTEM.CNF;1");
  REQUIRE(config);
  auto bytes = (*image)->read_file(*config, 0, 65536);
  REQUIRE(bytes);
  const std::string expected =
      "BOOT2 = cdrom0:\\SCPS_550.41;1\r\nVER = 1.03\r\nVMODE = NTSC\r\n";
  CHECK(std::string(reinterpret_cast<const char *>(bytes->data()),
                    bytes->size()) == expected);
  auto boot = (*image)->find("cdrom0:\\SCPS_550.41;1");
  REQUIRE(boot);
  CHECK(boot->lsn == 697);
  CHECK(boot->size == 13414516);
  HostFileSystem files({}, *image);
  const auto fd = files.open("cdrom0:\\SCPS_550.41;1", 1);
  REQUIRE(fd >= 3);
  const auto *output = std::getenv("REEMOTION_TEST_ISO_BOOT_OUTPUT");
  REQUIRE(output);
  std::ofstream stream(output, std::ios::binary | std::ios::trunc);
  std::uint32_t total = 0;
  while (true) {
    auto part = files.read(fd, 65536);
    REQUIRE(part.result >= 0);
    if (!part.result)
      break;
    total += part.result;
    stream.write(reinterpret_cast<const char *>(part.bytes.data()),
                 part.bytes.size());
  }
  stream.close();
  REQUIRE(stream);
  CHECK(total == 13414516);
  std::printf("ISO BOOT2 actual_lsn=%u expected_lsn=697 actual_bytes=%u "
              "expected_bytes=13414516\n",
              boot->lsn, total);
}

TEST_CASE(
    "Real IRX cdvdman imports read actual ISO data in auto and interpreter") {
  const auto *server = std::getenv("REEMOTION_TEST_IOP_SERVER_IRX");
  REQUIRE(server);
  auto bytes = support::file_io::read(
      std::filesystem::path(server).parent_path() / "cdvd.irx");
  REQUIRE(bytes);
  Disc fixture;
  auto image = support::IsoImage::open(fixture.path);
  REQUIRE(image);
  for (bool force : {false, true}) {
    RpcRegistry registry;
    auto runtime = IopRuntime::create(registry, {}, force, {},
                                      std::make_shared<CdvdDrive>(*image));
    REQUIRE(runtime);
    auto id = (*runtime)->load(*bytes);
    if (!id) {
      FAIL_CHECK(id.error().message);
      return;
    }
    REQUIRE((*runtime)->start(*id));
    REQUIRE((*runtime)->advance(6000000));
    auto result = (*runtime)->module(*id);
    REQUIRE(result);
    CHECK(result->entry_completed);
    CHECK(result->result == 0);
    CHECK((*runtime)->stats().interpreted_retired > 0);
    CHECK((*runtime)->stats().native_retired == 0); // No catalogue supplied.
  }
}

TEST_CASE("Selected game IOPRP and modules initialize through mounted ISO SIF" *
          doctest::skip(std::getenv("REEMOTION_TEST_GAME_MODULES") ==
                        nullptr)) {
  const auto *iso = std::getenv("REEMOTION_TEST_REAL_ISO");
  REQUIRE(iso);
  std::optional<HostPackage> package;
  std::vector<IopNativeModule> native;
  if (const auto *path = std::getenv("REEMOTION_TEST_GAME_IOP_AOT")) {
    auto bytes = support::file_io::read(path);
    REQUIRE(bytes);
    auto loaded = load_host_package(
        *bytes,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
         reemotion_ee_clock_v2},
        default_hle_exports(),
        {reemotion_vu0_start_v1, reemotion_vu0_control_read_v1,
         reemotion_vu0_control_write_v1, reemotion_vu0_vector_read_v1,
         reemotion_vu0_vector_write_v1, reemotion_vu0_macro_v1});
    REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
    package.emplace(std::move(*loaded));
    REQUIRE(package->iop_modules().size() == 12);
    for (const auto &module : package->iop_modules()) {
      REQUIRE(module.native_entry);
      native.push_back({module.source, module.native_entry});
    }
  }
  for (const bool force : {false, true}) {
    INFO("force_interpreter=", force);
    PadInput pad_input{true, 0x4000};
    Peer peer(iso, force, native, {&pad_input, [](const void *p) noexcept {
                                     return *static_cast<const PadInput *>(p);
                                   }});
    std::array<std::byte, 104> reset{};
    put(reset, 8, 0x80000003);
    constexpr char reboot[] = "rom0:UDNL cdrom0:\\MODULES\\IOPRP254.IMG;1";
    put(reset, 16, sizeof(reboot) - 1);
    std::memcpy(reset.data() + 24, reboot, sizeof(reboot) - 1);
    peer.send(reset);
    REQUIRE(peer.devices->sif_registers().write_ee(4, 0x70000) == 0);
    REQUIRE(peer.input.poll(peer.input.owner, *peer.port) == 0);
    REQUIRE(peer.peer->boot_info().completed);
    CHECK(peer.peer->boot_info().image_version == 2540);
    CHECK(peer.peer->boot_info().components.size() == 15);
    std::array<std::byte, 20> setup{};
    put(setup, 8, 0x80000002);
    put(setup, 16, 0x2000);
    peer.send(setup);
    put(setup, 12, 1);
    peer.send(std::span(setup).first(16));
    peer.flush();
    const auto init = peer.bind(0x80000592);
    std::array<std::byte, 4> init_args{};
    put(init_args, 0, 1);
    peer.call(init, 0, init_args, 16);
    peer.flush();
    const auto loadfile = peer.bind(0x80000006);
    peer.call(loadfile, 255, {});
    peer.flush();
    CHECK(get(peer.ram, 0x3000) == 0x30343532); // Original LOADFILE: "2540".
    const std::array names{"SIO2MAN.IRX", "PADMAN.IRX",   "MCMAN.IRX",
                           "MCSERV.IRX",  "LIBSD.IRX",    "MODHSYN.IRX",
                           "MODMIDI.IRX", "MODSESQ.IRX",  "EZMIDI.IRX",
                           "SDRDRV.IRX",  "STREAMIO.IRX", "LOAD.IRX"};
    const auto finish = [&] {
      for (unsigned n = 0; n < 256; ++n) {
        REQUIRE(peer.devices->advance(peer.devices->time_fp8() + 8192 * 64));
        auto status = peer.input.poll(peer.input.owner, *peer.port);
        if (status) {
          FAIL_CHECK(peer.peer->error());
          return false;
        }
        peer.flush();
        if (get(peer.ram, 0x3000) != 0x55555555)
          return true;
      }
      return false;
    };
    unsigned midi_module{};
    for (const auto name : names) {
      INFO(std::string(name));
      std::array<std::byte, 512> args{};
      const std::string path = std::string("cdrom0:\\MODULES\\") + name + ";1";
      std::memcpy(args.data() + 8, path.c_str(), path.size() + 1);
      std::fill_n(peer.ram.begin() + 0x3000, 8, 0x55);
      peer.call(loadfile, 0, args, 8);
      if (!finish()) {
        FAIL_CHECK("Module entry did not complete through LOADFILE");
        return;
      }
      CHECK(static_cast<std::int32_t>(get(peer.ram, 0x3000)) > 0);
      if (std::string_view(name) == "EZMIDI.IRX")
        midi_module = get(peer.ram, 0x3000);
      CHECK((get(peer.ram, 0x3004) == 0 || get(peer.ram, 0x3004) == 2));
    }
    // Obtain actual placement through SIF OTHERDATA and the SDK ModuleInfo
    // list.
    peer.read_iop(0x8010, 4);
    unsigned record = get(peer.ram, 0x7000), midi_base{};
    for (unsigned n = 0; record && n < 32; ++n) {
      peer.read_iop(record, 48);
      if (get(peer.ram, 0x700c) == midi_module) {
        midi_base = get(peer.ram, 0x7018);
        break;
      }
      record = get(peer.ram, 0x7000);
    }
    REQUIRE(midi_base != 0);
    // Exact legacy SDK startup packets from the selected game's clients.
    const auto pad = peer.bind(0x80000100);
    peer.bind(0x80000101);
    std::array<std::byte, 128> pad_args{};
    put(pad_args, 0, 0x12);
    std::fill_n(peer.ram.begin() + 0x3000, 128, 0x55);
    peer.call(pad, 1, pad_args, 128);
    if (!finish()) {
      FAIL_CHECK("Guest PAD version query did not complete");
      return;
    }
    CHECK((get(peer.ram, 0x300c) >> 8) == 4);
    put(pad_args, 0, 0x10);
    std::fill_n(peer.ram.begin() + 0x3000, 128, 0x55);
    peer.call(pad, 1, pad_args, 128);
    if (!finish()) {
      FAIL_CHECK("Guest PAD init did not complete");
      return;
    }
    CHECK(get(peer.ram, 0x300c) == 1);
    const auto card = peer.bind(0x80000400);
    std::array<std::byte, 48> card_args{};
    std::fill_n(peer.ram.begin() + 0x3000, 12, 0x55);
    peer.call(card, 0xfe, card_args, 12);
    if (!finish()) {
      FAIL_CHECK("Guest MC init query did not complete");
      return;
    }
    CHECK(get(peer.ram, 0x3000) == 0);
    CHECK(get(peer.ram, 0x3004) >= 0x20a);
    CHECK(get(peer.ram, 0x3008) >= 0x20e);
    const auto midi = peer.bind(0x00012346);
    std::array<std::byte, 128> midi_args{};
    put(midi_args, 0, 0x4000);
    std::fill_n(peer.ram.begin() + 0x3000, 64, 0x55);
    peer.call(midi, 0x8010, midi_args, 64);
    if (!finish()) {
      FAIL_CHECK("Guest MIDI init did not complete");
      return;
    }
    const auto context = get(peer.ram, 0x3000);
    // Original MidiInit at0xee0 returns its second context at offset0x199c4;
    // setModuleContext writes literal size0x100 followed by zero.
    CHECK(context == midi_base + 0x199c4);
    peer.read_iop(context, 8);
    CHECK(get(peer.ram, 0x7000) == 0x100);
    CHECK(get(peer.ram, 0x7004) == 0);
    std::printf("Guest MIDI context size actual=%08x expected=00000100\n",
                get(peer.ram, 0x7000));
    const auto sound = peer.bind(0x80000701);
    std::array<std::byte, 64> sound_args{};
    put(sound_args, 0, 0x5000);
    std::fill_n(peer.ram.begin() + 0x3000, 16, 0x55);
    peer.call(sound, 0x8000, sound_args, 16);
    if (!finish()) {
      FAIL_CHECK("Guest sound init did not complete");
      return;
    }
    CHECK(std::all_of(peer.ram.begin() + 0x3000, peer.ram.begin() + 0x3010,
                      [](auto b) { return b == 0; }));
    std::printf("Guest sound init actual=%08x expected=00000000\n",
                get(peer.ram, 0x3000));
    const auto stream = peer.bind(0x00790521);
    std::array<std::byte, 64> arguments{};
    std::fill_n(peer.ram.begin() + 0x3000, 64, 0x55);
    peer.call(stream, 0x13, arguments, 64);
    if (!finish()) {
      FAIL_CHECK("Guest streaming init RPC did not complete");
      return;
    }
    CHECK(get(peer.ram, 0x3000) == 0);
    CHECK(std::all_of(peer.ram.begin() + 0x3000, peer.ram.begin() + 0x3040,
                      [](auto b) { return b == 0; }));
    // Use the real legacy EE PAD client packet. The original guest provider
    // must negotiate SIO2 and publish these bytes through its own SIF DMA.
    pad_args.fill(std::byte{});
    put(pad_args, 0, 1);
    put(pad_args, 16, 0x100000);
    std::fill_n(peer.ram.begin() + 0x100000, 256, 0);
    std::fill_n(peer.ram.begin() + 0x3000, 128, 0x55);
    peer.call(pad, 1, pad_args, 128);
    if (!finish()) {
      FAIL_CHECK("Guest PAD open did not complete");
      return;
    }
    CHECK(get(peer.ram, 0x300c) == 1);
    const auto edges = [&](unsigned count) {
      for (unsigned edge = 0; edge < count; ++edge) {
        // Drive each scheduled start/end separately; jumping straight from one
        // start to the next would omit the device's blanking work interval.
        REQUIRE(peer.devices->advance(peer.devices->next_event()));
        peer.flush();
        // Give guest callbacks a real instruction budget after the event edge.
        REQUIRE(peer.devices->advance(peer.devices->time_fp8() + 8192 * 64));
        if (peer.input.poll(peer.input.owner, *peer.port)) {
          FAIL_CHECK(peer.peer->error());
          return false;
        }
        // Each peer poll advances at most8192 IOP ticks. Supply enough ordinary
        // owner rounds to cover a full 614400-tick test field without backlog.
        for (unsigned drain = 0; drain < 80; ++drain) {
          peer.flush();
          if (!peer.peer->error().empty()) {
            FAIL_CHECK(peer.peer->error());
            return false;
          }
        }
      }
      return true;
    };
    if (!edges(192))
      return;
    const auto expect_pad = [&](const char *name, unsigned expected) {
      // Original PADMAN's two128-byte SDK records: choose the latest frame.
      const auto a = get(peer.ram, 0x100058), b = get(peer.ram, 0x1000d8);
      const auto at = a >= b ? 0x100000u : 0x100080u;
      CHECK(get(peer.ram, at + 0x58) > 0);
      CHECK(peer.ram[at] == 0);
      CHECK(peer.ram[at + 1] == 0x41);
      CHECK(peer.ram[at + 0x70] ==
            6); // PAD_STATE_STABLE, not init/EXEC command.
      CHECK(peer.ram[at + 0x71] == 0); // PAD_RSTAT_COMPLETE.
      const unsigned actual =
          peer.ram[at + 2] | (unsigned(peer.ram[at + 3]) << 8);
      std::printf("Guest PAD %s actual=%04x expected=%04x %s\n", name, actual,
                  expected, actual == expected ? "PASS" : "FAIL");
      CHECK(actual == expected);
    };
    expect_pad("Cross pressed", 0xbfff);
    pad_input.pressed = 0;
    if (!edges(16))
      return;
    expect_pad("released", 0xffff);
    pad_input.pressed = 8;
    if (!edges(16))
      return;
    expect_pad("Start pressed", 0xfff7);
    pad_input.pressed = 0x4000;
    if (!edges(16))
      return;
    expect_pad("Cross pressed again", 0xbfff);
    const auto stats = peer.peer->stats();
    if (!native.empty() && !force) {
      CHECK(stats.native_retired > 0);
      CHECK(stats.interpreted_retired == 0);
    }
    if (force || native.empty()) {
      CHECK(stats.native_retired == 0);
      CHECK(stats.interpreted_retired > 0);
    }
    std::printf("Guest modules engine=%s native_retired=%llu "
                "interpreted_retired=%llu\n",
                force ? "interpreter" : "auto",
                static_cast<unsigned long long>(stats.native_retired),
                static_cast<unsigned long long>(stats.interpreted_retired));
  }
}
