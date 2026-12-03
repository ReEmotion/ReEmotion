#include "reemotion/runtime/gif_paths.hpp"
#include <doctest/doctest.h>
#include <vector>
using namespace reemotion::runtime;
namespace {
std::vector<std::byte> qw(std::uint64_t lo, std::uint64_t hi = 0) {
  std::vector<std::byte> value(16);
  for (unsigned i = 0; i < 8; ++i) {
    value[i] = std::byte(lo >> (8 * i));
    value[i + 8] = std::byte(hi >> (8 * i));
  }
  return value;
}
struct Capture {
  GifPaths paths;
  std::vector<std::uint32_t> order;
  std::vector<std::byte> bytes;
  bool accept = true;
  Capture() {
    paths.bind(this, [](void *p, std::uint32_t path,
                        std::span<const std::byte> bytes) {
      auto &s = *static_cast<Capture *>(p);
      s.order.push_back(path);
      if (!s.accept)
        return false;
      s.bytes.insert(s.bytes.end(), bytes.begin(), bytes.end());
      return true;
    });
  }
};
} // namespace
TEST_CASE("GIF paths mask the next packet and preserve an active packet") {
  Capture s;
  auto header = qw(1ULL | (1ULL << 60) | 0x8000, 14);
  auto payload = qw(0x1234, 0x62);
  auto next = qw(0x8000);
  REQUIRE(s.paths.consume(3, header).complete);
  REQUIRE(s.paths.transfer(GifOperation::mask3, 1, {}).complete);
  payload.insert(payload.end(), next.begin(), next.end());
  auto prefix = s.paths.consume(3, payload);
  CHECK(prefix.status == 0);
  CHECK(prefix.consumed == 16);
  CHECK_FALSE(prefix.complete);
  std::uint32_t stat{};
  REQUIRE(s.paths.read(0x10003020, stat) == 0);
  CHECK((stat & 0xc42) == 0x42); // M3P + queued, no active path.
  CHECK(s.paths.transfer(GifOperation::wait_all, 0, {}).complete == false);
  REQUIRE(s.paths.transfer(GifOperation::mask3, 0, {}).complete);
  REQUIRE(s.paths.consume(3, next).complete);
  CHECK(s.paths.transfer(GifOperation::wait_all, 0, {}).complete);
  CHECK(s.bytes.size() == 48);
}
TEST_CASE("GIF paths arbitrate FIFO packets in path1 path2 path3 priority") {
  Capture s;
  auto header = qw(1ULL | (1ULL << 60) | 0x8000, 14);
  auto end = qw(0x8000);
  REQUIRE(s.paths.consume(3, header).complete);
  CHECK_FALSE(s.paths.consume(1, end).complete);
  CHECK_FALSE(s.paths.consume(2, end).complete);
  REQUIRE(s.paths.consume(3, qw(0, 0x62)).complete);
  CHECK_FALSE(s.paths.consume(2, end).complete);
  REQUIRE(s.paths.consume(1, end).complete);
  REQUIRE(s.paths.consume(2, end).complete);
  CHECK(s.order == std::vector<std::uint32_t>{3, 3, 1, 2});
  CHECK_FALSE(s.paths.pending());
}
TEST_CASE("GIF paths DIRECTHL cannot interrupt PATH3 IMAGE while DIRECT can") {
  for (auto path : {1u, 2u}) {
    Capture s;
    REQUIRE(s.paths.write(0x10003010, 4) == 0);
    REQUIRE(s.paths.consume(3, qw(2ULL | (2ULL << 58) | 0x8000)).complete);
    auto end = qw(0x8000);
    CHECK_FALSE(s.paths.consume(2, end, true).complete);
    REQUIRE(s.paths.consume(path, end).complete);
    std::uint32_t stat{};
    REQUIRE(s.paths.read(0x10003020, stat) == 0);
    CHECK((stat & 0xc20) == 0xc00); // Resumed PATH3; no IP3 after EOP.
    REQUIRE(s.paths.consume(3, qw(1)).complete);
    REQUIRE(s.paths.consume(3, qw(2)).complete);
    if (path == 1)
      REQUIRE(s.paths.consume(2, end, true).complete);
    CHECK_FALSE(s.paths.pending());
  }
}
TEST_CASE(
    "GIF path waits distinguish path12 from all paths and pause direction") {
  Capture s;
  REQUIRE(s.paths.consume(3, qw(1ULL | (1ULL << 60) | 0x8000, 14)).complete);
  CHECK(s.paths.transfer(GifOperation::wait12, 0, {}).complete);
  CHECK_FALSE(s.paths.transfer(GifOperation::wait_all, 0, {}).complete);
  REQUIRE(s.paths.write(0x10003000, 8) == 0);
  CHECK_FALSE(s.paths.consume(3, qw(0, 0x62)).complete);
  REQUIRE(s.paths.write(0x10003000, 0) == 0);
  s.paths.reverse(true);
  CHECK_FALSE(s.paths.consume(3, qw(0, 0x62)).complete);
  s.paths.reverse(false);
  REQUIRE(s.paths.consume(3, qw(0, 0x62)).complete);
  CHECK(s.paths.transfer(GifOperation::wait_all, 0, {}).complete);
  CHECK(s.paths.write(0x10003010, 2) == 3);
  REQUIRE(s.paths.write(0x10003000, 1) == 0);
  CHECK_FALSE(s.paths.pending());
  s.paths.reverse(true);
  REQUIRE(s.paths.write(0x10003000, 1) == 0);
  std::uint32_t stat{};
  REQUIRE(s.paths.read(0x10003020, stat) == 0);
  CHECK((stat & 0x1000) != 0);
  CHECK_FALSE(s.paths.consume(3, qw(0x8000)).complete);
}
TEST_CASE("GIF paths reject malformed input before effects and never replay "
          "failures") {
  Capture s;
  CHECK(s.paths.consume(0, qw(0)).status == 3);
  CHECK(s.paths.consume(3, std::vector<std::byte>(15)).status == 3);
  CHECK(s.order.empty());
  s.accept = false;
  CHECK(s.paths.consume(3, qw(0x8000)).status == 4);
  s.accept = true;
  CHECK(s.paths.consume(3, qw(0x8000)).status == 4);
  CHECK(s.order.size() == 1);
}

TEST_CASE("GIF stream reset preserves independent masking and pause controls") {
  Capture s;
  REQUIRE(s.paths.write(0x10003010, 5) == 0);
  REQUIRE(s.paths.write(0x10003000, 8) == 0);
  REQUIRE(s.paths.transfer(GifOperation::mask3, 1, {}).complete);
  s.paths.reset_streams();
  std::uint32_t stat{};
  REQUIRE(s.paths.read(0x10003020, stat) == 0);
  CHECK(stat == 15);
  CHECK_FALSE(s.paths.consume(3, qw(0x8000)).complete);
  REQUIRE(s.paths.write(0x10003000, 1) == 0);
  REQUIRE(s.paths.read(0x10003020, stat) == 0);
  CHECK(stat == 0);
}
