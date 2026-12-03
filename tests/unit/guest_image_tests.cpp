#include "reemotion/runtime/guest_image.hpp"
#include <doctest/doctest.h>
using namespace reemotion;
namespace {
std::vector<std::byte> encoded_image() {
  const std::vector<std::byte> payload{
      std::byte{0},   std::byte{0},   std::byte{0}, std::byte{0},
      std::byte{'H'}, std::byte{'i'}, std::byte{0}};
  runtime::GuestImage image;
  image.mapping = runtime::default_static_mapping_plan();
  image.entry_pc = 0x1000;
  image.required_features = 1;
  image.bytes = payload;
  image.regions.push_back({0x1000, 0x1000, 16, 7, 0, 7, 4});
  image.dependencies.push_back(
      {0x1000, 4, runtime::guest_crc32c(std::span(payload).first(4))});
  auto bytes = runtime::encode_guest_image(image);
  REQUIRE(bytes);
  return std::move(*bytes);
}
void set(std::vector<std::byte> &b, unsigned at, std::uint64_t value,
         unsigned size) {
  for (unsigned i = 0; i < size; ++i)
    b[at + i] = std::byte(value >> (i * 8));
}
} // namespace
TEST_CASE("Guest initialization owns no decoded records and retains payload "
          "and zero fill") {
  auto bytes = encoded_image();
  auto image = runtime::parse_guest_image(bytes);
  REQUIRE(image);
  CHECK(image->entry_pc == 0x1000);
  REQUIRE(image->regions.size() == 1);
  CHECK(image->regions[0].memory_size - image->regions[0].byte_count == 9);
  CHECK(image->bytes[4] == std::byte{'H'});
  CHECK(image->dependencies[0].byte_count == 4);
  CHECK(image->bytes.data() >= bytes.data());
  auto roundtrip = runtime::encode_guest_image(*image);
  REQUIRE(roundtrip);
  CHECK(*roundtrip == bytes);
  CHECK(image->mapping.stages.size() == 1);
  CHECK(image->mapping.stages.front().ranges.size() == 24);
  CHECK(image->mapping.steps.empty());
}
TEST_CASE("Guest initialization rejects malformed tables regions dependencies "
          "and profiles") {
  const auto valid = encoded_image();
  for (unsigned n = 0; n < valid.size(); ++n)
    CHECK_FALSE(runtime::parse_guest_image(std::span(valid).first(n)));
  struct Change {
    unsigned at, size;
    std::uint64_t value;
  };
  for (auto change :
       {Change{8, 4, 1}, {12, 4, 64},         {20, 4, 0x1001},
        {20, 4, 0x1008}, {24, 4, 99},         {28, 4, 2},
        {32, 8, 33},     {40, 8, UINT64_MAX}, {48, 4, UINT32_MAX},
        {52, 4, 32},     {56, 8, 96},         {64, 4, UINT32_MAX},
        {68, 4, 24},     {72, 8, UINT64_MAX}, {80, 8, UINT64_MAX},
        {88, 8, 1},      {96, 4, 0xfffffffc}, {100, 4, 0xfffffffc},
        {104, 4, 2},     {112, 8, 1},         {120, 4, 6},
        {124, 4, 3},     {128, 8, 1},         {136, 4, 0x2000001},
        {140, 4, 3},     {144, 4, 1},         {148, 4, 1}}) {
    CAPTURE(change.at);
    auto bad = valid;
    set(bad, change.at, change.value, change.size);
    CHECK_FALSE(runtime::parse_guest_image(bad));
  }
  auto bad = valid;
  bad[172] ^= std::byte{1};
  CHECK_FALSE(runtime::parse_guest_image(bad));
}
TEST_CASE("Packaged mapping descriptions are required and checked before entry "
          "publication") {
  auto valid = encoded_image();
  auto image = runtime::parse_guest_image(valid);
  REQUIRE(image);
  const auto tables = runtime::guest_header_bytes +
                      runtime::guest_region_bytes +
                      runtime::guest_dependency_bytes + image->bytes.size();
  for (auto change : {std::pair<unsigned, uint64_t>{104, 0},
                      {108, 0},
                      {108, 258},
                      {112, 1},
                      {static_cast<unsigned>(tables), 0},
                      {static_cast<unsigned>(tables + 8 + 12), 99},
                      {static_cast<unsigned>(tables + 8 + 16), 6},
                      {static_cast<unsigned>(tables + 8 + 20), 1}}) {
    auto bad = valid;
    set(bad, change.first, change.second, 4);
    CHECK_FALSE(runtime::parse_guest_image(bad));
  }
  auto bad = valid;
  // Removing the mapping payload cannot cause the reader to synthesize
  // defaults.
  bad.resize(tables);
  CHECK_FALSE(runtime::parse_guest_image(bad));
}
TEST_CASE(
    "Native thread entry records are stage-qualified checked package facts") {
  auto initial = encoded_image();
  auto image = runtime::parse_guest_image(initial);
  REQUIRE(image);
  image->thread_entries.push_back({0x1000, 0});
  auto bytes = runtime::encode_guest_image(*image);
  REQUIRE(bytes);
  auto decoded = runtime::parse_guest_image(*bytes);
  REQUIRE(decoded);
  CHECK(decoded->thread_entries == image->thread_entries);
  for (auto entry : {runtime::GuestThreadEntry{0x1001, 0},
                     runtime::GuestThreadEntry{0x1004, 0},
                     runtime::GuestThreadEntry{0x1000, 1}}) {
    auto bad = *image;
    bad.thread_entries = {entry};
    CHECK_FALSE(runtime::encode_guest_image(bad));
  }
  image->thread_entries.push_back({0x1000, 0});
  CHECK_FALSE(runtime::encode_guest_image(*image));
}
