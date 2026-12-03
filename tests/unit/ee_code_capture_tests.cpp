#include "ee_code_recorder.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/support/ee_code_capture.hpp"
#include "reemotion/support/file_io.hpp"
#include <cstring>
#include <doctest/doctest.h>
#include <sys/mman.h>

namespace {
using namespace reemotion;
struct CaptureFixture {
  std::filesystem::path directory;
  void *ram = ::mmap(nullptr, REEMOTION_STUB_RAM_BYTES, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  void *spr = ::mmap(nullptr, REEMOTION_STUB_SPR_BYTES, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  CaptureFixture() {
    char pattern[] = "ee-code-capture-XXXXXX";
    if (auto *p = ::mkdtemp(pattern))
      directory = p;
    REQUIRE(!directory.empty());
    REQUIRE(ram != MAP_FAILED);
    REQUIRE(spr != MAP_FAILED);
  }
  ~CaptureFixture() {
    if (ram != MAP_FAILED)
      ::munmap(ram, REEMOTION_STUB_RAM_BYTES);
    if (spr != MAP_FAILED)
      ::munmap(spr, REEMOTION_STUB_SPR_BYTES);
    std::error_code ec;
    if (!directory.empty())
      std::filesystem::remove_all(directory, ec);
  }
  void program(std::uint32_t value, std::uint32_t at = 0x80000) {
    const std::array words{0x24020000U | value, 0x03e00008U, 0U};
    for (unsigned i = 0; i < words.size(); ++i)
      for (unsigned j = 0; j < 4; ++j)
        static_cast<std::byte *>(ram)[at + i * 4 + j] =
            std::byte((words[i] >> (j * 8)) & 255);
  }
  support::EeCodeCapture read(const runtime::EeCodeCaptureStats &stats) {
    support::EeCodeCapture capture;
    capture.truncated = stats.truncated;
    for (const auto &path : stats.paths) {
      CHECK(path.parent_path() == stats.directory);
      auto bytes = support::file_io::read(path);
      REQUIRE(bytes);
      auto file = support::parse_ee_code_file(*bytes);
      REQUIRE(file);
      CHECK(path.filename() == support::memory_hash_name(file->hash) + ".ee");
      for (const auto &origin : file->origins) {
        auto one = support::ee_code_capture(*file, origin);
        capture.mapping_identity = one.mapping_identity;
        capture.records.push_back(std::move(one.records[0]));
      }
    }
    return capture;
  }
};
} // namespace

TEST_CASE(
    "EE capture retains reached versions, restoration and bounded source") {
  CaptureFixture f;
  TestMemoryView memory(static_cast<std::uint8_t *>(f.ram),
                        static_cast<std::uint8_t *>(f.spr));
  runtime::GuestImage image;
  image.mapping = runtime::default_static_mapping_plan();
  auto recorder = runtime::EeCodeRecorder::create(image, {f.directory / "ee"});
  REQUIRE(recorder);
  recorder->bind(memory);
  ReEmotionEeContextV1 c{};
  c.pc = 0x80000;
  f.program(21);
  const auto first = recorder->fetched(c, 0x24020015);
  REQUIRE(first);
  auto stats = recorder->publish();
  REQUIRE(stats);
  CHECK(f.read(*stats).records.empty()); // Attempted entry has not retired.
  recorder->retired(first);
  c.pc += 4;
  CHECK(recorder->fetched(c, 0x03e00008) == 0);
  c.pc += 4;
  c.control_flags = 1;
  CHECK(recorder->fetched(c, 0) == 0);
  c.pc = 0x80000;
  c.control_flags = 0;
  f.program(42);
  recorder->retired(recorder->fetched(c, 0x2402002a));
  f.program(21);
  recorder->retired(recorder->fetched(c, 0x24020015));
  stats = recorder->publish();
  REQUIRE(stats);
  auto capture = f.read(*stats);
  REQUIRE(capture.records.size() == 2);
  CHECK(capture.records[0].bytes.size() == 12);
  CHECK(capture.records[0].retired_entries == 2);
  CHECK(capture.records[1].retired_entries == 1);
  CHECK(capture.records[0].bank == 1);
  CHECK(capture.records[0].offset == 0x80000);
  CHECK(capture.records[0].hash != capture.records[1].hash);
  CHECK(stats->bytes == 24);
  CHECK_FALSE(stats->truncated);
  auto encoded = support::encode_ee_code_capture(capture);
  REQUIRE(encoded);
  for (auto offset : {8U, 12U, 36U, 72U + 24U, 72U + 48U}) {
    auto bad = *encoded;
    bad[offset] ^= std::byte{0x80};
    CHECK_FALSE(support::parse_ee_code_capture(bad));
  }
  auto bad = *encoded;
  bad.pop_back();
  CHECK_FALSE(support::parse_ee_code_capture(bad));
  // A resumed delay slot never becomes an independent normal-entry root.
  c.pc = 0x90000;
  c.control_flags = 1;
  CHECK(recorder->fetched(c, 0) == 0);
}

TEST_CASE("EE capture reports truncation and does not infer code from writes") {
  CaptureFixture f;
  TestMemoryView memory(static_cast<std::uint8_t *>(f.ram),
                        static_cast<std::uint8_t *>(f.spr));
  runtime::GuestImage image;
  image.mapping = runtime::default_static_mapping_plan();
  runtime::EeCodeCaptureOptions options{f.directory / "ee"};
  options.max_records = 1;
  auto recorder = runtime::EeCodeRecorder::create(image, options);
  REQUIRE(recorder);
  recorder->bind(memory);
  // Loading and unrelated data writes alone produce no executable evidence.
  f.program(21);
  static_cast<std::uint8_t *>(f.ram)[0x100000] = 7;
  auto stats = recorder->publish();
  REQUIRE(stats);
  CHECK(f.read(*stats).records.empty());
  ReEmotionEeContextV1 c{};
  c.pc = 0x80000;
  recorder->retired(recorder->fetched(c, 0x24020015));
  f.program(42);
  CHECK(recorder->fetched(c, 0x2402002a) == 0);
  stats = recorder->publish();
  REQUIRE(stats);
  CHECK(stats->truncated);
  CHECK(stats->records == 1);
  CHECK(f.read(*stats).truncated);
  auto second = runtime::EeCodeRecorder::create(image, options);
  REQUIRE(second);
  auto other = second->publish();
  REQUIRE(other);
  CHECK(other->paths.empty());
  REQUIRE(stats->paths.size() == 1);
  CHECK(std::filesystem::is_regular_file(stats->paths[0]));
  second->bind(memory);
  f.program(21, 0x90000);
  c.pc = 0x90000;
  second->retired(second->fetched(c, 0x24020015));
  other = second->publish();
  REQUIRE(other);
  CHECK(other->paths == stats->paths);
  auto merged = support::file_io::read(other->paths[0]);
  REQUIRE(merged);
  auto file = support::parse_ee_code_file(*merged);
  REQUIRE(file);
  REQUIRE(file->origins.size() == 2);
  CHECK(file->origins[0].pc == 0x80000);
  CHECK(file->origins[1].pc == 0x90000);
  auto again = second->publish();
  REQUIRE(again);
  CHECK(f.read(*again).records.size() == 2);
  auto corrupted = *merged;
  corrupted[48] ^= std::byte{1};
  CHECK_FALSE(support::parse_ee_code_file(corrupted));
  file->origins.push_back(file->origins[0]);
  CHECK_FALSE(support::encode_ee_code_file(*file));
}
