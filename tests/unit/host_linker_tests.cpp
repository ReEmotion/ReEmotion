#include "mapping_test_view.hpp"
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "machine_test_entry.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/runtime/guest_image.hpp"
#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <doctest/doctest.h>
namespace {
using namespace reemotion;
using Bytes = std::vector<std::byte>;
void put(Bytes &b, std::size_t p, std::uint64_t n, unsigned width) {
  for (unsigned i = 0; i < width; ++i)
    b[p + i] = std::byte((n >> (8 * i)) & 255);
}
std::uint64_t get(const Bytes &b, std::size_t p, unsigned width) {
  std::uint64_t n = 0;
  for (unsigned i = 0; i < width; ++i)
    n |= std::uint64_t(std::to_integer<unsigned char>(b[p + i])) << (8 * i);
  return n;
}
struct Object {
  Bytes b;
  std::size_t table{}, rela{}, sym{}, strings{}, text{}, blob{}, abi{};
};
Object object(std::uint64_t text_alignment = 16, bool ee_catalogue = false) {
  const Bytes payload(4);
  runtime::GuestImage image;
  image.mapping = runtime::default_static_mapping_plan();
  image.entry_pc = 0x1000;
  image.required_features = 1;
  image.bytes = payload;
  image.regions.push_back({0x1000, 0x1000, 4, 4, 0, 7, 4});
  image.dependencies.push_back({0x1000, 4, runtime::guest_crc32c(payload)});
  auto wire = runtime::encode_guest_image(image);
  REQUIRE(wire);
  struct S {
    std::string name;
    unsigned type;
    std::uint64_t flags, align, stride;
    unsigned link, info;
    Bytes data;
  };
  Bytes marker(32);
  put(marker, 0, 0x00004a424f4d4552ULL, 8);
  put(marker, 8, 17, 4);
  put(marker, 12, 3, 4);
  put(marker, 16, 1, 4);
  put(marker, 20, 1, 4);
  put(marker, 24, REEMOTION_MACHINE_LAYOUT, 4);
  std::vector<S> sec{{"", 0, 0, 0, 0, 0, 0, {}},
                     {".text", 1, 6, text_alignment, 0, 0, 0, Bytes(64)},
                     {".reemotion.guest", 1, 2, 8, 0, 0, 0, *wire},
                     {".reemotion.abi", 1, 2, 8, 0, 0, 0, marker},
                     {".rodata", 1, 2, 8, 0, 0, 0, Bytes(8)},
                     {".strtab", 3, 0, 1, 0, 0, 0, Bytes(1)},
                     {".symtab", 2, 0, 8, 24, 5, 2, Bytes(7 * 24)},
                     {".rela.text", 4, 0, 8, 24, 6, 1, Bytes(6 * 24)},
                     {".shstrtab", 3, 0, 1, 0, 0, 0, Bytes(1)}};
  if (ee_catalogue) {
    const std::string name = "reemotion_lowered_m1";
    Bytes descriptor(32 + name.size() + 1 + payload.size());
    put(descriptor, 0, descriptor.size(), 4);
    put(descriptor, 4, 1, 4);
    put(descriptor, 8, 0x1000, 4);
    put(descriptor, 16, payload.size(), 4);
    put(descriptor, 20, 1, 4);
    put(descriptor, 24, runtime::guest_crc32c(payload), 4);
    put(descriptor, 28, name.size() + 1, 4);
    std::memcpy(descriptor.data() + 32, name.c_str(), name.size() + 1);
    sec.push_back(
        {".reemotion.ee.blocks", 1, 2, 1, 0, 0, 0, std::move(descriptor)});
  }
  const std::array<std::string, 7> names{"",
                                         "fixture",
                                         "reemotion_lowered_m1",
                                         "memcpy",
                                         "reemotion_mmio_read_v1",
                                         "reemotion_mmio_write_v1",
                                         "data"};
  for (unsigned i = 0; i < names.size(); ++i) {
    auto p = i * 24;
    auto off = sec[5].data.size();
    for (char c : names[i])
      sec[5].data.push_back(std::byte(c));
    sec[5].data.push_back(std::byte{});
    if (!i)
      continue;
    put(sec[6].data, p, off, 4);
    put(sec[6].data, p + 4, i == 1 ? 4 : (i == 6 ? 17 : 18), 1);
    put(sec[6].data, p + 6,
        i == 1 ? 0xfff1 : (i == 2 || i == 3 ? 1 : (i == 6 ? 4 : 0)), 2);
    put(sec[6].data, p + 8, i == 3 ? 48 : 0, 8);
    put(sec[6].data, p + 16, i == 2 ? 48 : (i == 3 || i == 6 ? 8 : 0), 8);
  }
  const std::array<unsigned, 6> offsets{1, 6, 11, 18, 26, 34},
      types{4, 4, 4, 9, 41, 2}, syms{4, 5, 3, 4, 6, 6};
  for (unsigned i = 0; i < 6; ++i) {
    auto p = i * 24;
    put(sec[7].data, p, offsets[i], 8);
    put(sec[7].data, p + 8, (std::uint64_t(syms[i]) << 32) | types[i], 8);
    put(sec[7].data, p + 16, std::uint64_t(-4), 8);
  }
  sec[1].data[0] = sec[1].data[5] = sec[1].data[10] = std::byte{0xe8};
  std::vector<unsigned> n;
  for (auto &s : sec) {
    n.push_back(sec[8].data.size());
    for (char c : s.name)
      sec[8].data.push_back(std::byte(c));
    sec[8].data.push_back(std::byte{});
  }
  Object o;
  o.b.resize(64);
  std::vector<std::size_t> off;
  for (auto &s : sec) {
    auto a = std::max<std::uint64_t>(s.align, 1);
    o.b.resize((o.b.size() + a - 1) & ~(a - 1));
    off.push_back(o.b.size());
    o.b.insert(o.b.end(), s.data.begin(), s.data.end());
  }
  o.b.resize((o.b.size() + 7) & ~std::size_t(7));
  o.table = o.b.size();
  o.b.resize(o.table + 64 * sec.size());
  put(o.b, 0, 0x464c457f, 4);
  put(o.b, 4, 2, 1);
  put(o.b, 5, 1, 1);
  put(o.b, 6, 1, 1);
  put(o.b, 16, 1, 2);
  put(o.b, 18, 62, 2);
  put(o.b, 20, 1, 4);
  put(o.b, 40, o.table, 8);
  put(o.b, 52, 64, 2);
  put(o.b, 58, 64, 2);
  put(o.b, 60, sec.size(), 2);
  put(o.b, 62, 8, 2);
  for (unsigned i = 1; i < sec.size(); ++i) {
    auto p = o.table + i * 64;
    auto &s = sec[i];
    put(o.b, p, n[i], 4);
    put(o.b, p + 4, s.type, 4);
    put(o.b, p + 8, s.flags, 8);
    put(o.b, p + 24, off[i], 8);
    put(o.b, p + 32, s.data.size(), 8);
    put(o.b, p + 40, s.link, 4);
    put(o.b, p + 44, s.info, 4);
    put(o.b, p + 48, s.align, 8);
    put(o.b, p + 56, s.stride, 8);
  }
  o.text = off[1];
  o.blob = off[2];
  o.abi = off[3];
  o.strings = off[5];
  o.sym = off[6];
  o.rela = off[7];
  return o;
}
std::uint64_t manifest(const Bytes &b) {
  auto ph = get(b, 32, 8);
  for (unsigned i = 0; i < get(b, 56, 2); ++i) {
    auto p = ph + i * 56;
    if (get(b, p, 4) == 4)
      return get(b, get(b, p + 8, 8) + 24 + 16, 8);
  }
  FAIL("Missing package note");
  return 0;
}
void rejected(const Object &o, aot::LinkErrorKind kind) {
  auto r = aot::link_single_object(o.b);
  REQUIRE_FALSE(r);
  CHECK(r.error().kind == kind);
  CHECK_FALSE(r.error().message.empty());
}
} // namespace
TEST_CASE("Single-object linker resolves local calls and deduplicates Runtime "
          "GOT imports") {
  auto o = object();
  auto r = aot::link_single_object(o.b);
  REQUIRE_MESSAGE(r, (r ? "" : r.error().message));
  auto &b = *r;
  CHECK(get(b, 16, 2) == 3);
  CHECK(get(b, 18, 2) == 62);
  auto m = manifest(b), entry = get(b, m + 40, 8);
  CHECK(get(b, m + 8, 2) == 3);
  CHECK(get(b, m + 12, 4) == aot::package_manifest_bytes);
  CHECK(get(b, m + 20, 4) == 17);
  CHECK(get(b, 24, 8) == entry);
  CHECK(get(b, m + 80, 4) == 2);
  CHECK(get(b, m + 96, 8) == 24);
  CHECK(get(b, m + 136, 4) == 1);
  auto imports = get(b, m + 72, 8), slot = get(b, imports + 24, 8),
       thunk = get(b, imports + 32, 8);
  CHECK(get(b, imports + 4, 4) == 5);
  CHECK(get(b, imports + 64 + 4, 4) == 6);
  CHECK(get(b, slot, 8) == 0);
  CHECK(get(b, thunk, 2) == 0x25ff);
  CHECK(std::int32_t(get(b, thunk + 2, 4)) ==
        std::int64_t(slot) - std::int64_t(thunk + 6));
  CHECK(std::int32_t(get(b, entry + 1, 4)) ==
        std::int64_t(thunk) - std::int64_t(entry + 5));
  CHECK(std::int32_t(get(b, entry + 11, 4)) ==
        33); // helper at text+48, call ends at text+15
  CHECK(std::int32_t(get(b, entry + 18, 4)) ==
        std::int64_t(slot) - std::int64_t(entry + 22));
  auto fixes = get(b, m + 128, 8), internal_slot = get(b, fixes, 8),
       data = get(b, fixes + 8, 8);
  CHECK(get(b, internal_slot, 8) == 0);
  CHECK(std::int32_t(get(b, entry + 26, 4)) ==
        std::int64_t(internal_slot) - std::int64_t(entry + 30));
  CHECK(std::int32_t(get(b, entry + 34, 4)) ==
        std::int64_t(data) - std::int64_t(entry + 38));
  const auto guest_va = get(b, m + 56, 8), guest_size = get(b, m + 64, 8);
  auto parsed =
      runtime::parse_guest_image(std::span(b).subspan(guest_va, guest_size));
  REQUIRE(parsed);
  CHECK(parsed->entry_pc == 0x1000);
  for (unsigned i = 0; i < 3; ++i) {
    auto ph = 64 + i * 56;
    CHECK(get(b, ph + 4, 4) == (i == 0 ? 4 : (i == 1 ? 5 : 6)));
    CHECK(get(b, ph + 8, 8) % 4096 == 0);
  }
}
TEST_CASE(
    "Load headers preserve section alignment greater than the host page") {
  auto o = object(8192);
  auto r = aot::link_single_object(o.b);
  REQUIRE_MESSAGE(r, (r ? "" : r.error().message));
  const auto &b = *r;
  const auto entry = get(b, 24, 8);
  const unsigned code_header = 64 + 56;
  CHECK(entry % 8192 == 0);
  CHECK(get(b, code_header + 48, 8) == 8192);
  CHECK(get(b, code_header + 8, 8) % 8192 ==
        get(b, code_header + 16, 8) % 8192);
  // A loader reserves a span with bias aligned to the largest PT_LOAD p_align.
  const std::uint64_t load_bias = 0x200000;
  CHECK((load_bias + entry) % 8192 == 0);
}
TEST_CASE("GOTPCRELX variants remain indirect without relaxation") {
  for (auto type : {9u, 41u, 42u}) {
    auto o = object();
    put(o.b, o.rela + 3 * 24 + 8, (4ULL << 32) | type, 8);
    REQUIRE(aot::link_single_object(o.b));
  }
}
TEST_CASE(
    "Linker rejects malformed headers sections and guest initialization") {
  SUBCASE("Truncation at every header byte") {
    auto o = object();
    for (unsigned n = 0; n < 64; ++n)
      CHECK_FALSE(aot::link_single_object(std::span(o.b).first(n)));
  }
  SUBCASE("Other architecture") {
    auto o = object();
    put(o.b, 18, 183, 2);
    rejected(o, aot::LinkErrorKind::unsupported);
  }
  SUBCASE("Extended section numbering") {
    auto o = object();
    put(o.b, 60, 0, 2);
    rejected(o, aot::LinkErrorKind::bounds);
  }
  SUBCASE("Section extent overflow") {
    auto o = object();
    put(o.b, o.table + 64 + 24, UINT64_MAX, 8);
    rejected(o, aot::LinkErrorKind::bounds);
  }
  SUBCASE("Overlapping payloads") {
    auto o = object();
    put(o.b, o.table + 4 * 64 + 24, o.text, 8);
    rejected(o, aot::LinkErrorKind::bounds);
  }
  SUBCASE("Bad alignment") {
    auto o = object();
    put(o.b, o.table + 64 + 48, 3, 8);
    rejected(o, aot::LinkErrorKind::malformed);
  }
  SUBCASE("TLS") {
    auto o = object();
    put(o.b, o.table + 64 + 8, 0x406, 8);
    rejected(o, aot::LinkErrorKind::unsupported);
  }
  SUBCASE("Writable executable section") {
    auto o = object();
    put(o.b, o.table + 64 + 8, 7, 8);
    rejected(o, aot::LinkErrorKind::unsupported);
  }
  SUBCASE("Wrong ABI") {
    for (unsigned signature : {3U, 4U, 7U}) {
      auto o = object();
      put(o.b, o.abi + 8, signature, 4);
      rejected(o, aot::LinkErrorKind::unsupported);
    }
  }
  SUBCASE("Old Machine layout cannot acquire the current container version") {
    auto o = object();
    put(o.b, o.abi + 24, 3, 4);
    auto result = aot::link_single_object(o.b);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == aot::LinkErrorKind::unsupported);
    CHECK(result.error().message.find("Machine layout5") != std::string::npos);
  }
  SUBCASE("Damaged guest image") {
    auto o = object();
    o.b[o.blob + 184] ^= std::byte{1};
    rejected(o, aot::LinkErrorKind::malformed);
  }
}
TEST_CASE("Linker rejects unsupported and corrupt symbol references") {
  SUBCASE("Unknown import") {
    auto o = object();
    auto name = get(o.b, o.sym + 4 * 24, 4);
    o.b[o.strings + name] = std::byte{'x'};
    rejected(o, aot::LinkErrorKind::symbol);
  }
  SUBCASE("Missing module entry") {
    auto o = object();
    auto name = get(o.b, o.sym + 2 * 24, 4);
    o.b[o.strings + name] = std::byte{'x'};
    rejected(o, aot::LinkErrorKind::symbol);
  }
  SUBCASE("Bad symbol name") {
    auto o = object();
    put(o.b, o.sym + 2 * 24, UINT32_MAX, 4);
    rejected(o, aot::LinkErrorKind::bounds);
  }
  SUBCASE("Unterminated string") {
    auto o = object();
    auto size = get(o.b, o.table + 5 * 64 + 32, 8);
    put(o.b, o.sym + 4 * 24, size - 1, 4);
    o.b[o.strings + size - 1] = std::byte{'x'};
    rejected(o, aot::LinkErrorKind::malformed);
  }
  SUBCASE("Oversized function") {
    auto o = object();
    put(o.b, o.sym + 2 * 24 + 16, UINT64_MAX, 8);
    rejected(o, aot::LinkErrorKind::bounds);
  }
  SUBCASE("Missing local symbol partition") {
    auto o = object();
    put(o.b, o.table + 6 * 64 + 44, 0, 4);
    rejected(o, aot::LinkErrorKind::malformed);
  }
  SUBCASE("Weak import") {
    auto o = object();
    put(o.b, o.sym + 4 * 24 + 4, 34, 1);
    rejected(o, aot::LinkErrorKind::unsupported);
  }
}
TEST_CASE(
    "Linker validates relocation encodings targets and displacement overflow") {
  SUBCASE("Absolute relocation") {
    auto o = object();
    put(o.b, o.rela + 8, (4ULL << 32) | 1, 8);
    rejected(o, aot::LinkErrorKind::unsupported);
  }
  SUBCASE("Invalid symbol index") {
    auto o = object();
    put(o.b, o.rela + 8, (99ULL << 32) | 4, 8);
    rejected(o, aot::LinkErrorKind::bounds);
  }
  SUBCASE("Out of bounds write") {
    auto o = object();
    put(o.b, o.rela, 62, 8);
    rejected(o, aot::LinkErrorKind::bounds);
  }
  SUBCASE("Overlapping writes") {
    auto o = object();
    put(o.b, o.rela + 24, 3, 8);
    rejected(o, aot::LinkErrorKind::relocation);
  }
  SUBCASE("Large positive addend") {
    auto o = object();
    put(o.b, o.rela + 16, INT64_MAX, 8);
    rejected(o, aot::LinkErrorKind::relocation);
  }
  SUBCASE("Large negative addend") {
    auto o = object();
    put(o.b, o.rela + 16, std::uint64_t(INT64_MIN), 8);
    rejected(o, aot::LinkErrorKind::relocation);
  }
  SUBCASE("Missing explicit addend encoding") {
    auto o = object();
    put(o.b, o.table + 7 * 64 + 56, 16, 8);
    rejected(o, aot::LinkErrorKind::malformed);
  }
}

TEST_CASE("Loader binds custom exports and executes package entry without a "
          "source ELF") {
  auto o = object();
  // Actual x86-64 leaf function: mov eax, 1; ret. The guest description remains
  // independently validated; this fixture tests loader mechanics, not lowering.
  constexpr std::array<unsigned char, 6> native{0xb8, 1, 0, 0, 0, 0xc3};
  for (unsigned i = 0; i < native.size(); ++i)
    o.b[o.text + i] = std::byte(native[i]);
  // Relocations at +1/+6 would corrupt that leaf. Retain the six validated
  // relocation records but move their patches into the unused body tail.
  for (unsigned i = 0; i < 6; ++i)
    put(o.b, o.rela + i * 24, 36 + i * 4, 8);
  const auto linked = reemotion::aot::link_single_object(o.b);
  REQUIRE(linked);
  if (!linked)
    return;
  const auto read = +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t,
                        unsigned __int128 *) -> std::uint32_t { return 3; };
  const auto write =
      +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t, std::uint64_t,
          std::uint64_t) -> std::uint32_t { return 3; };
  auto loaded = reemotion::runtime::load_host_package(*linked, {read, write});
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  if (!loaded)
    return;
  CHECK(loaded->guest_image().entry_pc == 0x1000);
  TestMemoryView view{};
  ReEmotionEeContextV1 context{};
  CHECK(invoke_entry(loaded->entry(), &view, &context) == 1);
  auto moved = std::move(*loaded);
  CHECK(invoke_entry(moved.entry(), &view, &context) == 1);
  auto detached_input = *linked;
  auto detached =
      reemotion::runtime::load_host_package(detached_input, {read, write});
  REQUIRE(detached);
  // Guest spans survive destruction of input storage, but not the package.
  std::fill(detached_input.begin(), detached_input.end(), std::byte{0xff});
  detached_input.clear();
  detached_input.shrink_to_fit();
  CHECK(detached->guest_image().bytes[0] == std::byte{0});
  CHECK(invoke_entry(detached->entry(), &view, &context) == 1);
  auto old = *linked;
  const auto note = get(old, 64 + 3 * 56 + 8, 8);
  put(old, note + 34, 17, 2);
  auto rejected = reemotion::runtime::load_host_package(old, {read, write});
  REQUIRE_FALSE(rejected);
  CHECK(rejected.error().message.find("3.17") != std::string::npos);
  CHECK(rejected.error().message.find("3.29") != std::string::npos);
  auto missing =
      reemotion::runtime::load_host_package(*linked, {nullptr, write});
  REQUIRE_FALSE(missing);
  if (!missing)
    CHECK(missing.error().kind == reemotion::runtime::LoadErrorKind::binding);
  for (auto [relative, value, width] :
       std::array<std::array<unsigned, 3>, 8>{{{8, 4, 2},
                                               {20, 99, 4},
                                               {24, 2, 4},
                                               {28, 1, 4},
                                               {80, 3, 4},
                                               {84, 63, 4},
                                               {124, 2, 4},
                                               {140, 8, 4}}}) {
    auto bad = *linked;
    put(bad, manifest(bad) + relative, value, width);
    CHECK_FALSE(reemotion::runtime::load_host_package(bad, {read, write}));
  }
  auto bad = *linked;
  auto m = manifest(bad);
  auto imports = get(bad, m + 72, 8);
  put(bad, imports + 4, 999, 4);
  CHECK_FALSE(reemotion::runtime::load_host_package(bad, {read, write}));
  bad = *linked;
  put(bad, imports + 24, get(bad, m + 40, 8), 8);
  CHECK_FALSE(reemotion::runtime::load_host_package(bad, {read, write}));
  bad = *linked;
  auto fix = get(bad, m + 128, 8);
  put(bad, fix + 8, 0xffffffffffffffffULL, 8);
  CHECK_FALSE(reemotion::runtime::load_host_package(bad, {read, write}));
  bad = *linked;
  put(bad, 64 + 56 + 4, 7, 4);
  CHECK_FALSE(reemotion::runtime::load_host_package(bad, {read, write}));
  for (std::size_t size : {std::size_t(0), std::size_t(63), std::size_t(343)})
    CHECK_FALSE(reemotion::runtime::load_host_package(
        std::span(*linked).first(size), {read, write}));
}

TEST_CASE("EE catalogue owns expected bytes and rejects damaged contracts") {
  auto input = object(16, true);
  auto linked = aot::link_single_object(input.b);
  REQUIRE_MESSAGE(linked, (linked ? "" : linked.error().message));
  const auto read = +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t,
                        unsigned __int128 *) -> std::uint32_t { return 3; };
  const auto write =
      +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t, std::uint64_t,
          std::uint64_t) -> std::uint32_t { return 3; };
  auto loaded = runtime::load_host_package(*linked, {read, write});
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  REQUIRE(loaded->ee_blocks().size() == 1);
  CHECK(loaded->ee_blocks()[0].pc == 0x1000);
  CHECK(loaded->ee_blocks()[0].image == 1);
  CHECK(loaded->ee_blocks()[0].source.size() == 4);
  const auto expected = loaded->ee_blocks()[0].source.data();
  auto moved = std::move(*loaded);
  CHECK(moved.ee_blocks()[0].source.data() == expected);
  const auto m = manifest(*linked), directory = get(*linked, m + 224, 8);
  CHECK(get(*linked, m + 232, 4) == 1);
  // All package virtual offsets equal file offsets in this writer profile.
  // Rejection happens before mapping/native publication or fallback execution.
  for (auto [offset, value, width] :
       std::array<std::array<std::uint64_t, 3>, 10>{
           {{directory, 0, 4},
            {directory + 4, 0x1001, 4},
            {directory + 8, 1, 4},
            {directory + 12, 2, 4},
            {directory + 16, 0, 4},
            {directory + 20, 3, 4},
            {directory + 24, get(*linked, directory + 32, 8), 8},
            {directory + 32, get(*linked, directory + 24, 8), 8},
            {directory + 40, UINT64_MAX, 8},
            {directory + 4, 0x10000000, 4}}}) {
    auto bad = *linked;
    put(bad, offset, value, width);
    CHECK_FALSE(runtime::load_host_package(bad, {read, write}));
  }
  auto bad = *linked;
  put(bad, m + 236, 40, 4);
  CHECK_FALSE(runtime::load_host_package(bad, {read, write}));
  bad = *linked;
  put(bad, m + 8, 0x001b0003, 4);
  auto old = runtime::load_host_package(bad, {read, write});
  REQUIRE_FALSE(old);
  CHECK(old.error().message.find("3.29") != std::string::npos);
  // Drop caller storage while the moved owner still retains sealed bytes.
  linked->clear();
  CHECK(moved.ee_blocks()[0].source.data() == expected);
  CHECK(moved.ee_blocks()[0].source[0] == std::byte{0});
}

TEST_CASE(
    "Multiple objects resolve definitions and deduplicate runtime imports") {
  auto owner = object();
  auto helper = object(32);
  // The owner calls memcpy supplied by the second object. The same local
  // filename and Runtime imports in both inputs are deliberately retained.
  put(owner.b, owner.sym + 3 * 24 + 6, 0, 2);
  put(owner.b, owner.sym + 3 * 24 + 8, 0, 8);
  put(owner.b, owner.sym + 3 * 24 + 16, 0, 8);
  for (unsigned section : {2U, 3U})
    put(helper.b, helper.table + section * 64 + 8, 0, 8);
  for (unsigned symbol : {2U, 6U}) {
    put(helper.b, helper.sym + symbol * 24 + 6, 0, 2);
    put(helper.b, helper.sym + symbol * 24 + 8, 0, 8);
    put(helper.b, helper.sym + symbol * 24 + 16, 0, 8);
    put(helper.b, helper.sym + symbol * 24 + 4, 16, 1);
  }
  std::array<std::span<const std::byte>, 2> inputs{owner.b, helper.b};
  auto linked = aot::link_objects(inputs);
  REQUIRE_MESSAGE(linked, (linked ? "" : linked.error().message));
  auto note = manifest(*linked);
  CHECK(get(*linked, note + 80, 4) ==
        2); // One read/write binding for both objects.
  auto again = aot::link_objects(inputs);
  REQUIRE(again);
  CHECK(*again == *linked);
  SUBCASE("duplicate definitions fail") {
    put(owner.b, owner.sym + 3 * 24 + 6, 1, 2);
    auto duplicate = aot::link_objects(inputs);
    REQUIRE_FALSE(duplicate);
    CHECK(duplicate.error().kind == aot::LinkErrorKind::symbol);
  }
  SUBCASE("duplicate metadata owners fail") {
    put(helper.b, helper.table + 2 * 64 + 8, 2, 8);
    CHECK_FALSE(aot::link_objects(inputs));
  }
  SUBCASE("unsupported relocation is not hidden by normalization") {
    put(helper.b, helper.rela + 8, (uint64_t(4) << 32) | 1, 8);
    CHECK_FALSE(aot::link_objects(inputs));
  }
  SUBCASE("damaged string table is not repaired by normalization") {
    helper.b[helper.strings] = std::byte{'x'};
    CHECK_FALSE(aot::link_objects(inputs));
  }
}
