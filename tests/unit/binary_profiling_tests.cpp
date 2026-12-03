#include "profiling_trace_test.hpp"
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/file_io.hpp"
#include "reemotion/support/profiling.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <array>
#include <doctest/doctest.h>
#include <filesystem>
#include <lz4.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
struct BinaryFixture {
  std::filesystem::path path;
  BinaryFixture() {
    std::array<char, 64> name{};
    const std::string pattern = "/tmp/reemotion-profile-XXXXXX";
    std::copy(pattern.begin(), pattern.end(), name.begin());
    REQUIRE(::mkdtemp(name.data()));
    path = name.data();
  }
  ~BinaryFixture() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};
std::uint64_t le(std::span<const std::byte> b, unsigned at, unsigned n = 8) {
  std::uint64_t v = 0;
  for (unsigned i = 0; i < n; ++i)
    v |= std::uint64_t(std::to_integer<unsigned>(b[at + i])) << (8 * i);
  return v;
}
std::vector<std::byte> decode(const std::vector<std::byte> &bytes) {
  REQUIRE(bytes.size() >= 64);
  std::vector<std::byte> result(bytes.begin(), bytes.begin() + 64), history;
  for (std::size_t at = 64; at < bytes.size();) {
    REQUIRE(at + 16 <= bytes.size());
    const auto stored = le(bytes, at, 4), raw = le(bytes, at + 4, 4),
               count = le(bytes, at + 8, 4), codec = le(bytes, at + 12, 4);
    REQUIRE(raw == count * 64);
    REQUIRE(raw <= 65536);
    REQUIRE(at + 16 + stored <= bytes.size());
    std::vector<std::byte> encoded(raw);
    if (codec == 1 || codec == 2) {
      REQUIRE(LZ4_decompress_safe_usingDict(
                  reinterpret_cast<const char *>(bytes.data() + at + 16),
                  reinterpret_cast<char *>(encoded.data()), stored, raw,
                  reinterpret_cast<const char *>(history.data()),
                  codec == 2 ? history.size() : 0) == int(raw));
    } else {
      REQUIRE(codec == 0);
      REQUIRE(stored == raw);
      std::copy_n(bytes.data() + at + 16, raw, encoded.data());
    }
    history.insert(history.end(), encoded.begin(), encoded.end());
    if (history.size() > 65536)
      history.erase(history.begin(), history.end() - 65536);
    const auto offset = result.size();
    result.resize(offset + raw);
    std::array<std::uint64_t, 11> previous{};
    constexpr unsigned offsets[]{0, 4, 6, 8, 12, 16, 24, 32, 40, 48, 56};
    constexpr unsigned widths[]{4, 2, 2, 4, 4, 8, 8, 8, 8, 8, 8};
    for (unsigned row = 0; row < count; ++row) {
      std::array<std::uint64_t, 11> values{};
      for (unsigned field = 0; field < 11; ++field) {
        std::uint64_t delta{};
        for (unsigned byte = 0; byte < widths[field]; ++byte)
          delta |= std::uint64_t(std::to_integer<unsigned>(
                       encoded[(offsets[field] + byte) * count + row]))
                   << (byte * 8);
        previous[field] += delta;
        if (widths[field] < 8)
          previous[field] &= (std::uint64_t(1) << (widths[field] * 8)) - 1;
        values[field] = previous[field];
      }
      values[9] += values[8];
      for (unsigned field = 0; field < 11; ++field)
        for (unsigned byte = 0; byte < widths[field]; ++byte)
          result[offset + row * 64 + offsets[field] + byte] =
              std::byte(values[field] >> (byte * 8));
    }
    at += 16 + stored;
  }
  CHECK(result.size() == 64 + le(bytes, 32) * 64);
  return result;
}
auto read_trace(const std::filesystem::path &path) {
  auto result = reemotion::support::file_io::read(path);
  if (result)
    *result = decode(*result);
  return result;
}
} // namespace
TEST_CASE("Binary profiling has an explicit little-endian header and bounded "
          "output") {
  using namespace reemotion::profiling;
  BinaryFixture f;
  auto session =
      BinarySession::create({.path = f.path / "trace.bin", .max_bytes = 1024});
  REQUIRE(session);
  CHECK_FALSE(BinarySession::create({.path = f.path / "other.bin"}));
  const BinaryRecord rows[]{
      {.type = RecordType::access,
       .kind = 9,
       .width = 4,
       .site = 0x107c68,
       .stream = 1,
       .sequence = 1,
       .identity = 0xffffffffa0000010ULL,
       .value0 = 1,
       .value1 = 0xffffffffa0000010ULL},
      {.type = RecordType::metric, .site = 2, .value0 = 987654321},
      {.type = RecordType::metric, .site = 3, .value0 = 999}};
  publish_binary(rows);
  REQUIRE((*session)->finish());
  CHECK((*session)->finish());
  CHECK_FALSE(binary_active());
  const auto bytes = read_trace(f.path / "trace.bin");
  REQUIRE(bytes);
  CHECK(bytes->size() == 64 + 3 * 64);
  CHECK(std::string(reinterpret_cast<const char *>(bytes->data()), 8) ==
        "REPROF04");
  CHECK(le(*bytes, 8, 4) == 4);
  CHECK(le(*bytes, 16, 4) == 64);
  CHECK(le(*bytes, 20, 4) == 1);
  CHECK(le(*bytes, 32) == 3);
  CHECK(le(*bytes, 40) == 0);
  CHECK(le(*bytes, 64 + 4, 2) == 9);
  CHECK(le(*bytes, 64 + 6, 2) == 4);
  CHECK(le(*bytes, 64 + 8, 4) == 0x107c68);
  CHECK(le(*bytes, 64 + 32) == 0xffffffffa0000010ULL);
  session->reset();
  CHECK_FALSE(BinarySession::create({.path = f.path / "trace.bin"}));
  CHECK_FALSE(
      BinarySession::create({.path = f.path / "bad.bin", .max_bytes = 127}));
}
TEST_CASE("Binary profiling publishes concurrent owner batches without torn "
          "records") {
  using namespace reemotion::profiling;
  BinaryFixture f;
  auto s = BinarySession::create({.path = f.path / "trace.bin"});
  REQUIRE(s);
  auto producer = [](unsigned id) {
    std::array<BinaryRecord, 100> rows{};
    for (unsigned i = 0; i < rows.size(); ++i)
      rows[i] = {.type = RecordType::metric,
                 .stream = id,
                 .sequence = i,
                 .identity = i ^ 0xdeadbeefU,
                 .value0 = i * 7};
    publish_binary(rows);
  };
  std::thread a(producer, 1), b(producer, 2);
  a.join();
  b.join();
  REQUIRE((*s)->finish());
  auto data = read_trace(f.path / "trace.bin");
  REQUIRE(data);
  CHECK(data->size() == 64 + 200 * 64);
  CHECK(le(*data, 32) == 200);
  std::array<unsigned, 3> count{};
  for (unsigned at = 64; at < data->size(); at += 64) {
    auto stream = le(*data, at + 16), seq = le(*data, at + 24);
    REQUIRE(stream >= 1);
    REQUIRE(stream <= 2);
    REQUIRE(seq < 100);
    CHECK(seq == count[stream]++);
    CHECK(le(*data, at + 32) == (seq ^ 0xdeadbeefU));
    CHECK(le(*data, at + 40) == seq * 7);
  }
  CHECK(count[1] == 100);
  CHECK(count[2] == 100);
}
TEST_CASE("Binary AOT access traces retain PC width and full address with "
          "virtual anchors") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  BinaryFixture f;
  auto output = BinarySession::create({.path = f.path / "trace.bin",
                                       .start_virtual_ns = 100,
                                       .end_virtual_ns = 200});
  REQUIRE(output);
  TraceSession session(true, true);
  REQUIRE(session.active());
  reemotion_profile_begin_v1(9 | (4 << 16), 0x1234,
                             0x107c68); // Before the requested window.
  trace_clock(80, 1, 100);
  CHECK(reemotion_profile_begin_v1(9 | (4 << 16), 0xffffffffa0000010ULL,
                                   0x107c68) == 0);
  CHECK(reemotion_profile_begin_v1(10 | (16 << 16), 0x70000000, 0x104590) == 0);
  trace_clock(160, 2, 200);
  reemotion_profile_begin_v1(9 | (4 << 16), 0x5678,
                             0x107c68); // After the window.
  session.finish();
  REQUIRE((*output)->finish());
  auto data = read_trace(f.path / "trace.bin");
  REQUIRE(data);
  unsigned reads = 0, writes = 0, anchors = 0;
  for (unsigned at = 64; at < data->size(); at += 64) {
    if (le(*data, at, 4) == 1) {
      CHECK(le(*data, at + 40) == 1);
      if (le(*data, at + 4, 2) == 9) {
        ++reads;
        CHECK(le(*data, at + 32) == 0xffffffffa0000010ULL);
        CHECK(le(*data, at + 8, 4) == 0x107c68);
        CHECK(le(*data, at + 6, 2) == 4);
      } else {
        ++writes;
        CHECK(le(*data, at + 6, 2) == 16);
      }
    } else if (le(*data, at, 4) == 2)
      ++anchors;
  }
  CHECK(reads == 1);
  CHECK(writes == 1);
  CHECK(anchors == 2);
  CHECK(session.snapshot().invalid_tokens == 0);
}

TEST_CASE(
    "Binary access coverage coalesces repeats and bounds address examples") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  BinaryFixture f;
  auto output = BinarySession::create({.path = f.path / "trace.bin"});
  REQUIRE(output);
  TraceSession session(true, true);
  for (auto a : {0x1000, 0x1000, 0x2000, 0x2000, 0x1000, 0x3000, 0x4000, 0x5000,
                 0x5000, 0x6000})
    reemotion_profile_begin_v1(9 | (4 << 16), a, 0x107c68);
  session.finish();
  REQUIRE((*output)->finish());
  auto data = read_trace(f.path / "trace.bin");
  REQUIRE(data);
  unsigned sites = 0, examples = 0;
  std::uint64_t known = 0, other = 0;
  for (unsigned at = 64; at < data->size(); at += 64) {
    if (le(*data, at, 4) == 1) {
      ++sites;
      CHECK(le(*data, at + 32) == 0x1000);
      CHECK(le(*data, at + 40) == 10);
      CHECK(le(*data, at + 48) == 0x6000);
      CHECK(le(*data, at + 56) == 3);
    } else if (le(*data, at, 4) == 8) {
      if (le(*data, at + 12, 4) & 1)
        other += le(*data, at + 40);
      else {
        ++examples;
        known += le(*data, at + 40);
      }
    }
  }
  CHECK(sites == 1);
  CHECK(examples == 4);
  CHECK(known == 7);
  CHECK(other == 3);
  CHECK(data->size() < 1024);
}

TEST_CASE(
    "Binary access coverage reports omitted sites without growing storage") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  BinaryFixture f;
  auto output = BinarySession::create({.path = f.path / "trace.bin"});
  REQUIRE(output);
  TraceSession session(true, true);
  for (unsigned i = 0; i < 32769; ++i)
    reemotion_profile_begin_v1(9 | (4 << 16), 0x1000 + i * 4, 0x100000 + i * 4);
  session.finish();
  REQUIRE((*output)->finish());
  auto data = read_trace(f.path / "trace.bin");
  REQUIRE(data);
  std::uint64_t sites = 0, dropped = 0;
  for (unsigned at = 64; at < data->size(); at += 64) {
    if (le(*data, at, 4) == 1) {
      ++sites;
      CHECK(le(*data, at + 40) == 1);
    }
    if (le(*data, at, 4) == 6 && le(*data, at + 4, 2) == 7)
      dropped = le(*data, at + 40);
  }
  CHECK(sites <= 32768);
  CHECK(sites > 32000);
  CHECK(dropped >= 1);
  CHECK(sites + dropped == 32769);
  CHECK(le(*data, 40) == 0);
}

TEST_CASE("Binary compressed blocks stop at the physical file limit") {
  using namespace reemotion::profiling;
  BinaryFixture f;
  auto output =
      BinarySession::create({.path = f.path / "small.bin", .max_bytes = 128});
  REQUIRE(output);
  std::array<BinaryRecord, 2048> rows{};
  for (unsigned i = 0; i < rows.size(); ++i)
    rows[i] = {.type = RecordType::metric,
               .identity = i * 0x9e3779b97f4a7c15ULL};
  publish_binary(rows);
  REQUIRE((*output)->finish());
  const auto data = reemotion::support::file_io::read(f.path / "small.bin");
  REQUIRE(data);
  CHECK(data->size() <= 128);
  CHECK(le(*data, 20, 4) == 5);
  CHECK(le(*data, 32) == 0);
  CHECK(le(*data, 40) == rows.size());
}
TEST_CASE("Binary segment points retain paired timestamps and context across "
          "the window end") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  BinaryFixture f;
  auto output = BinarySession::create({.path = f.path / "trace.bin",
                                       .start_virtual_ns = 100,
                                       .end_virtual_ns = 200});
  REQUIRE(output);
  TraceSession session(true, true);
  CHECK(reemotion_profile_begin_v1(1, 17, 3) == 0);
  trace_clock(80, 1, 100);
  const auto first = reemotion_profile_begin_v1(1, 17, 3);
  REQUIRE(first);
  const auto child = reemotion_profile_begin_v1(3, 0xffffffff10002010ULL, 0);
  REQUIRE(child);
  point(PointKind::ipu, 0x20000000, 12);
  reemotion_profile_end_v1(child);
  trace_clock(160, 2, 200);
  reemotion_profile_end_v1(first); // Keep the endpoint; never fabricate a clip.
  CHECK(reemotion_profile_begin_v1(1, 17, 3) == 0);
  session.finish();
  REQUIRE((*output)->finish());
  auto data = read_trace(f.path / "trace.bin");
  REQUIRE(data);
  unsigned points = 0;
  std::uint64_t wall = 0, cpu = 0;
  for (unsigned at = 64; at < data->size(); at += 64) {
    if (le(*data, at, 4) != 9)
      continue;
    CHECK(le(*data, at + 40) >= wall);
    CHECK(le(*data, at + 48) >= cpu);
    wall = le(*data, at + 40);
    cpu = le(*data, at + 48);
    if (points == 0 || points == 4) {
      CHECK(le(*data, at + 24) == first);
      CHECK(le(*data, at + 32) == 17);
      CHECK(le(*data, at + 8, 4) == 3);
      CHECK(le(*data, at + 56) == (points == 0 ? 100 : 200));
    } else if (points == 1 || points == 3) {
      CHECK(le(*data, at + 24) == child);
      CHECK(le(*data, at + 32) == 0xffffffff10002010ULL);
    } else {
      CHECK(le(*data, at + 12, 4) == 2);
      CHECK(le(*data, at + 32) == 0x20000000);
      CHECK(le(*data, at + 8, 4) == 12);
    }
    ++points;
  }
  CHECK(points == 5);
  CHECK(session.snapshot().unfinished == 0);
  // Export one real C++ writer capture through the existing test executable.
  if (const auto *path = std::getenv("REEMOTION_TEST_PROFILE_EXPORT")) {
    const auto original =
        reemotion::support::file_io::read(f.path / "trace.bin");
    REQUIRE(original);
    REQUIRE(reemotion::support::file_io::publish(path, *original));
  }
}

TEST_CASE(
    "Binary LZ4 stream retains its dictionary across reused input blocks") {
  using namespace reemotion::profiling;
  BinaryFixture f;
  auto output = BinarySession::create({.path = f.path / "stream.bin"});
  REQUIRE(output);
  std::array<BinaryRecord, 1023> pattern{};
  std::uint64_t random = 123456789;
  auto next = [&] {
    random ^= random << 13;
    random ^= random >> 7;
    random ^= random << 17;
    return random;
  };
  for (auto &r : pattern)
    r = {.type = RecordType::metric,
         .kind = std::uint16_t(next()),
         .width = std::uint16_t(next()),
         .site = std::uint32_t(next()),
         .flags = std::uint32_t(next()),
         .stream = next(),
         .sequence = next(),
         .identity = next(),
         .value0 = next(),
         .value1 = next(),
         .value2 = next()};
  for (unsigned i = 0; i < 4; ++i)
    publish_binary(pattern);
  REQUIRE((*output)->finish());
  const auto stored = reemotion::support::file_io::read(f.path / "stream.bin");
  REQUIRE(stored);
  const auto first_size = le(*stored, 64, 4);
  const auto next_at = 64 + 16 + first_size;
  REQUIRE(next_at + 16 <= stored->size());
  CHECK(le(*stored, next_at + 12, 4) ==
        2); // Linked, not independent compression.

  const auto data = decode(*stored);
  REQUIRE(data.size() == 64 + pattern.size() * 4 * 64);
  for (unsigned i = 0; i < pattern.size() * 4; ++i) {
    const auto at = 64 + i * 64;
    const auto &r = pattern[i % pattern.size()];
    CHECK(le(data, at + 32) == r.identity);
    CHECK(le(data, at + 40) == r.value0);
    CHECK(le(data, at + 48) == r.value1);
    CHECK(le(data, at + 56) == r.value2);
  }
  if (const auto *path = std::getenv("REEMOTION_TEST_PROFILE_EXPORT"))
    REQUIRE(reemotion::support::file_io::publish(std::string(path) + ".stream",
                                                 *stored));
}

TEST_CASE("Binary capture lazily opens, finalizes on disable and restarts a "
          "self-contained stream") {
  using namespace reemotion::profiling;
  BinaryFixture f;
  set_capture_enabled(false);
  auto output = BinarySession::create({.path = f.path / "capture.reprof"});
  REQUIRE(output);
  CHECK_FALSE(std::filesystem::exists(f.path / "capture.reprof"));
  const BinaryRecord metadata{.type = RecordType::configuration, .site = 17};
  const BinaryRecord event{.type = RecordType::metric, .value0 = 1234};
  publish_binary({&metadata, 1});
  publish_binary({&event, 1});
  CHECK_FALSE(std::filesystem::exists(f.path / "capture.reprof"));
  set_capture_enabled(true);
  const auto first_generation = capture_generation();
  publish_binary({&event, 1});
  CHECK(std::filesystem::exists(f.path / "capture.reprof"));
  set_capture_enabled(false);
  poll_capture();
  const auto first =
      reemotion::support::file_io::read(f.path / "capture.reprof");
  REQUIRE(first);
  CHECK(le(*first, 20, 4) == 1);
  CHECK(le(*first, 32) == 2); // Metadata plus one appended event.
  auto decoded = decode(*first);
  CHECK(le(decoded, 64, 4) == unsigned(RecordType::configuration));
  CHECK(le(decoded, 128 + 40) == 1234);
  const auto first_bytes = *first;
  set_capture_enabled(true);
  CHECK(capture_generation() != first_generation);
  CHECK_FALSE(std::filesystem::exists(f.path / "capture-2.reprof"));
  publish_binary({&event, 1});
  set_capture_enabled(false);
  publish_binary({&event, 1}); // Applies close but does not append the event.
  const auto second =
      reemotion::support::file_io::read(f.path / "capture-2.reprof");
  REQUIRE(second);
  CHECK(le(*second, 20, 4) == 1);
  CHECK(decode(*second) == decoded); // Dictionary decoding starts from empty.
  CHECK(*reemotion::support::file_io::read(f.path / "capture.reprof") ==
        first_bytes);
  REQUIRE((*output)->finish());
  CHECK_FALSE(std::filesystem::exists(f.path / "capture-3.reprof"));
  set_capture_enabled(true);
}
TEST_CASE("Trace spans never pair across a disabled capture interval") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  BinaryFixture f;
  auto output = BinarySession::create({.path = f.path / "trace.bin"});
  REQUIRE(output);
  TraceSession session(true);
  std::uint64_t cost = 100;
  {
    TraceClockContext clock(cost, 1000000000);
    auto token = reemotion_profile_begin_v1(1, 7, 3);
    REQUIRE(token);
    set_capture_enabled(false);
    point(PointKind::ipu, 99); // No clock read or new record; closes the file.
    CHECK(std::filesystem::exists(f.path / "trace.bin"));
    set_capture_enabled(true);
    reemotion_profile_end_v1(
        token); // Old start is not emitted in the new file.
    CHECK_FALSE(std::filesystem::exists(f.path / "trace-2.bin"));
    cost = 200;
    point(PointKind::ipu, 12, 0x1263c0);
    set_capture_enabled(false);
    point(PointKind::ipu, 13);
  }
  session.finish();
  REQUIRE((*output)->finish());
  auto data = read_trace(f.path / "trace-2.bin");
  REQUIRE(data);
  unsigned points{};
  for (unsigned at = 64; at < data->size(); at += 64)
    if (le(*data, at, 4) == unsigned(RecordType::point)) {
      ++points;
      CHECK(le(*data, at + 6, 2) == 1); // Bound owner cost, not a stale anchor.
      CHECK(le(*data, at + 12, 4) == 2);
      CHECK(le(*data, at + 56) == 200);
    }
  CHECK(points == 1);
  CHECK(session.snapshot().invalid_tokens == 0);
  CHECK(session.snapshot().unfinished == 0);
  set_capture_enabled(true);
}

TEST_CASE("Binary atomic capture requests race with append without sharing "
          "file ownership") {
  using namespace reemotion::profiling;
  BinaryFixture f;
  auto output = BinarySession::create({.path = f.path / "race.bin"});
  REQUIRE(output);
  const BinaryRecord event{.type = RecordType::metric, .value0 = 7};
  publish_binary({&event, 1});
  std::thread producer([&] {
    for (unsigned i = 0; i < 512; ++i)
      publish_binary({&event, 1});
  });
  for (unsigned i = 0; i < 16; ++i) {
    set_capture_enabled(false);
    std::this_thread::yield();
    set_capture_enabled(true);
  }
  producer.join();
  set_capture_enabled(false);
  poll_capture();
  REQUIRE((*output)->finish());
  unsigned captures{};
  for (const auto &entry : std::filesystem::directory_iterator(f.path)) {
    ++captures;
    auto stored = reemotion::support::file_io::read(entry.path());
    REQUIRE(stored);
    CHECK(le(*stored, 20, 4) == 1);
    CHECK_FALSE(decode(*stored).empty());
  }
  CHECK(captures >= 1);
  CHECK(captures <= 17);
  set_capture_enabled(true);
}

TEST_CASE(
    "Trace token serials cross the former 26-bit limit and uint32 boundary") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  TraceSession session(true);
  for (auto boundary : {(std::uint64_t(1) << 26), (std::uint64_t(1) << 32)}) {
    detail::TraceTestAccess::set_sequence(session, boundary - 2);
    const auto a = reemotion_profile_begin_v1(1, 7, 3);
    const auto b = reemotion_profile_begin_v1(1, 7, 4);
    REQUIRE(a);
    REQUIRE(b);
    CHECK(a != b);
    reemotion_profile_end_v1(b);
    reemotion_profile_end_v1(a);
  }
  session.finish();
  CHECK(session.snapshot().completed_spans == 4);
  CHECK(session.snapshot().dropped_spans == 0);
  CHECK(session.snapshot().invalid_tokens == 0);
}
TEST_CASE("Trace category selection records every selected region and no "
          "auxiliary points") {
  using namespace reemotion::profiling;
  if (!enabled())
    return;
  BinaryFixture f;
  for (const unsigned selected :
       {1u, unsigned(PointKind::iop_native_execute),
        unsigned(PointKind::iop_import), unsigned(PointKind::package_helper),
        unsigned(PointKind::package_helper_result),
        unsigned(PointKind::iop_sync), unsigned(PointKind::iop_rpc_method)}) {
    auto output = BinarySession::create(
        {.path = f.path / (std::to_string(selected) + ".bin"),
         .point_kinds = std::uint64_t(1) << selected});
    REQUIRE(output);
    TraceSession session(true);
    constexpr auto identity = UINT64_C(0x0403020108070605);
    constexpr auto site = UINT32_C(0xfedcba98);
    for (unsigned i = 0; i < 100; ++i) {
      if (selected == unsigned(PointKind::iop_rpc_method))
        point(PointKind::iop_rpc_method, identity, site);
      else
        reemotion_profile_end_v1(
            reemotion_profile_begin_v1(selected, identity, site));
      CHECK(reemotion_profile_begin_v1(selected == 1 ? 2 : 1, 7, 3) == 0);
      point(PointKind::iop, 4, 5);
    }
    session.finish();
    CHECK(session.snapshot().invalid_tokens == 0);
    REQUIRE((*output)->finish());
    auto data = read_trace(f.path / (std::to_string(selected) + ".bin"));
    REQUIRE(data);
    unsigned points = 0;
    for (unsigned at = 64; at < data->size(); at += 64)
      if (le(*data, at, 4) == 9) {
        CHECK(le(*data, at + 4, 2) == selected);
        CHECK(le(*data, at + 8, 4) == site);
        CHECK(le(*data, at + 32) == identity);
        if (selected == unsigned(PointKind::package_helper_result) ||
            selected == unsigned(PointKind::iop_rpc_method))
          CHECK(le(*data, at + 12, 4) == 2);
        ++points;
      }
    CHECK(points == (selected == unsigned(PointKind::package_helper_result) ||
                             selected == unsigned(PointKind::iop_rpc_method)
                         ? 100
                         : 200));
  }
}

TEST_CASE("Binary GS records keep CPU phases separate from GPU intervals") {
  using namespace reemotion;
  if (!profiling::enabled())
    return;
  const char *export_path = std::getenv("REEMOTION_TEST_PROFILE_EXPORT");
  BinaryFixture fixture;
  const auto path = fixture.path / "gs-records.reprof";
  profiling::set_capture_enabled(true);
  auto binary = profiling::BinarySession::create({.path = path});
  REQUIRE(binary);
  using profiling::BinaryRecord;
  using profiling::RecordType;
  const std::array<BinaryRecord, 8> records{{{.type = RecordType::point,
                                              .kind = 37,
                                              .site = 2,
                                              .stream = 1,
                                              .sequence = 1,
                                              .value0 = 100,
                                              .value1 = 10},
                                             {.type = RecordType::point,
                                              .kind = 37,
                                              .site = 3,
                                              .stream = 1,
                                              .sequence = 2,
                                              .value0 = 120,
                                              .value1 = 15},
                                             {.type = RecordType::point,
                                              .kind = 37,
                                              .site = 3,
                                              .flags = 1,
                                              .stream = 1,
                                              .sequence = 2,
                                              .value0 = 140,
                                              .value1 = 20},
                                             {.type = RecordType::point,
                                              .kind = 37,
                                              .site = 2,
                                              .flags = 1,
                                              .stream = 1,
                                              .sequence = 1,
                                              .value0 = 200,
                                              .value1 = 30},
                                             {.type = RecordType::gs,
                                              .kind = 37,
                                              .site = 8,
                                              .flags = 4,
                                              .stream = 7,
                                              .value0 = 0},
                                             {.type = RecordType::gs,
                                              .kind = 37,
                                              .site = 8,
                                              .stream = 7,
                                              .sequence = 1,
                                              .value0 = 1},
                                             {.type = RecordType::gs,
                                              .kind = 37,
                                              .width = 1,
                                              .site = 8,
                                              .stream = 7,
                                              .sequence = 1,
                                              .value0 = 50,
                                              .value1 = 70,
                                              .value2 = 20},
                                             {.type = RecordType::gs,
                                              .kind = 37,
                                              .width = 2,
                                              .site = 9,
                                              .stream = 7,
                                              .sequence = 1}}};
  profiling::publish_binary(records);
  REQUIRE((*binary)->finish());
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  CHECK(bytes->size() < 64 + records.size() * 64);
  if (export_path)
    REQUIRE(
        support::file_io::publish(std::string(export_path) + ".gs", *bytes));
}
