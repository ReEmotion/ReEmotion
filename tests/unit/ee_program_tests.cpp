#include "reemotion/aot/ee_program.hpp"
#include "reemotion/support/file_io.hpp"
#include <algorithm>
#include <cstdlib>
#include <doctest/doctest.h>
#include <fstream>
#include <unistd.h>

namespace {
using namespace reemotion;
void put(std::vector<std::byte> &b, std::size_t p, std::uint64_t v,
         unsigned n = 4, bool big = false) {
  REQUIRE(p + n <= b.size());
  for (unsigned i = 0; i < n; ++i)
    b[p + i] = std::byte((v >> (8 * (big ? n - 1 - i : i))) & 255);
}
std::uint32_t get(std::span<const std::byte> b, std::size_t p, unsigned n = 4) {
  std::uint32_t v = 0;
  for (unsigned i = 0; i < n; ++i)
    v |= std::to_integer<std::uint32_t>(b[p + i]) << (8 * i);
  return v;
}
ir::SourceImage image(std::initializer_list<std::uint32_t> words) {
  ir::SourceImage i;
  i.bytes.resize(words.size() * 4);
  std::size_t p = 0;
  for (auto word : words) {
    put(i.bytes, p, word);
    p += 4;
  }
  i.regions.push_back({0x1000, static_cast<std::uint32_t>(i.bytes.size()), 0,
                       static_cast<std::uint32_t>(i.bytes.size()), 7, 4,
                       0x1000});
  return i;
}
aot::EeImage discover(ir::SourceImage input, std::uint32_t id = 1) {
  std::vector<aot::EeDiscoveryBoundary> boundaries;
  auto result = aot::discover_ee_image(
      std::move(input), std::array{0x1000U}, {id, 1, 1, id},
      "image-" + std::to_string(id), boundaries, 1000);
  REQUIRE(result);
  return std::move(*result);
}
struct Files {
  std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("reemotion-ee-images-" + std::to_string(getpid()));
  Files() {
    std::error_code ec;
    std::filesystem::create_directory(root, ec);
    REQUIRE_FALSE(ec);
  }
  ~Files() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }
  std::filesystem::path write(std::string name,
                              std::span<const std::byte> bytes) {
    auto path = root / name;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    file.close();
    REQUIRE(file);
    return path;
  }
};
std::vector<std::byte> serial_elf() {
  const char *path = std::getenv("REEMOTION_TEST_ELF");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  return std::move(*bytes);
}
// Independent ISO directory encoding, including both endian copies. The
// fixture carries real PS2DEV startup bytes and an intentionally data-only
// MWo3 image whose payload also happens to decode as valid EE instructions.
std::vector<std::byte> iso(std::span<const std::byte> elf) {
  const std::uint32_t boot = 22, overlay = boot + (elf.size() + 2047) / 2048,
                      sectors = overlay + 2;
  std::vector<std::byte> b(sectors * 2048);
  auto both = [&](std::size_t p, std::uint32_t value, unsigned width) {
    put(b, p, value, width);
    put(b, p + width, value, width, true);
  };
  auto copy = [&](std::size_t p, std::string_view s) {
    for (unsigned char c : s)
      b[p++] = std::byte(c);
  };
  auto record = [&](std::size_t p, std::string_view name, std::uint32_t block,
                    std::uint32_t bytes, bool directory) {
    const auto length = (33 + name.size() + 1) & ~1U;
    put(b, p, length, 1);
    both(p + 2, block, 4);
    both(p + 10, bytes, 4);
    put(b, p + 25, directory ? 2 : 0, 1);
    both(p + 28, 1, 2);
    put(b, p + 32, name.size(), 1);
    copy(p + 33, name);
    return length;
  };
  const auto p = 16 * 2048;
  put(b, p, 1, 1);
  copy(p + 1, "CD001");
  put(b, p + 6, 1, 1);
  both(p + 80, sectors, 4);
  both(p + 128, 2048, 2);
  both(p + 132, 10, 4);
  put(b, p + 140, 18);
  put(b, 18 * 2048, 1, 1);
  put(b, 18 * 2048 + 2, 20);
  put(b, 18 * 2048 + 6, 1, 2);
  record(p + 156, std::string_view("\0", 1), 20, 2048, true);
  put(b, 17 * 2048, 255, 1);
  copy(17 * 2048 + 1, "CD001");
  put(b, 17 * 2048 + 6, 1, 1);
  std::size_t r = 20 * 2048;
  r += record(r, std::string_view("\0", 1), 20, 2048, true);
  r += record(r, std::string_view("\1", 1), 20, 2048, true);
  const std::string config = "BOOT2 = cdrom0:\\BOOT.ELF;1\r\nVMODE = NTSC\r\n";
  r += record(r, "SYSTEM.CNF;1", 21, config.size(), false);
  r += record(r, "BOOT.ELF;1", boot, elf.size(), false);
  record(r, "O0.;1", overlay, 272, false);
  copy(21 * 2048, config);
  std::copy(elf.begin(), elf.end(), b.begin() + boot * 2048);
  const auto m = overlay * 2048;
  put(b, m, 0x336f574d);
  put(b, m + 8, 0x583300);
  put(b, m + 12, 0xc0);
  put(b, m + 16, 16);
  put(b, m + 20, 16);
  put(b, m + 24, 0x583410);
  put(b, m + 28, 0x583410);
  put(b, m + 256, 0x24030004);
  put(b, m + 260, 0x0000000c);
  return b;
}
} // namespace

TEST_CASE("EE discovery follows proven targets without scanning skipped data") {
  std::vector<aot::EeDiscoveryBoundary> boundaries;
  auto result = aot::discover_ee_image(
      image({0x10000003, 0, 0xffffffff, 0xffffffff, 0x24030004, 0xc}),
      std::array{0x1000U}, {}, "branch", boundaries, 1000);
  REQUIRE(result);
  REQUIRE(result->module.instructions.size() == 4);
  CHECK(result->module.instructions[2].guest_pc == 0x1010);
  CHECK(boundaries.empty());
  // JR captures r8 before its slot overwrites r8 with a different target.
  auto indirect = aot::discover_ee_image(
      image({0x3c080000, 0x35081020, 0x01000008, 0x24081040, 0xffffffff,
             0xffffffff, 0xffffffff, 0xffffffff, 0x24030004, 0xc}),
      std::array{0x1000U}, {}, "indirect", boundaries, 1000);
  REQUIRE(indirect);
  CHECK(indirect->module.instructions.size() == 6);
  CHECK(indirect->module.instructions.back().guest_pc == 0x1024);
  CHECK(boundaries.empty());
}
TEST_CASE("EE discovery bounds unknown targets and analysis work") {
  std::vector<aot::EeDiscoveryBoundary> boundaries;
  auto result = aot::discover_ee_image(image({0x01000008, 0, 0x24030004, 0xc}),
                                       std::array{0x1000U}, {}, "unknown",
                                       boundaries, 100);
  REQUIRE(result);
  CHECK(result->module.instructions.size() == 2);
  REQUIRE(boundaries.size() == 1);
  CHECK(boundaries[0].message.find("unknown") != std::string::npos);
  boundaries.clear();
  result = aot::discover_ee_image(image({0x1000ffff, 0}), std::array{0x1000U},
                                  {}, "loop", boundaries, 1);
  REQUIRE(result);
  CHECK(result->module.instructions.size() == 2);
  CHECK(boundaries
            .empty()); // A stable loop reaches a fixed point without unrolling.
}
TEST_CASE("EE discovery does not join code ranges across source regions") {
  auto input = image({0x24080001, 0x24030004, 0xc});
  input.regions[0].byte_count = input.regions[0].memory_size = 4;
  input.regions.push_back({0x1004, 8, 4, 8, 7, 4, 0x1004});
  auto result = discover(std::move(input));
  CHECK(result.module.instructions.size() == 3);
  CHECK(result.module.source_spans.size() >= 2);
}
TEST_CASE(
    "EE program wire owns overlapping image versions and data-only assets") {
  aot::EeProgram program;
  program.images.push_back(discover(image({0x24030004, 0xc})));
  program.images.push_back(discover(image({0x2404002a, 0x24030004, 0xc}), 2));
  std::vector<aot::EeDiscoveryBoundary> boundaries;
  auto data = aot::discover_ee_image(image({0x24030004, 0xc}), {}, {3, 1, 1, 3},
                                     "asset", boundaries, 100);
  REQUIRE(data);
  CHECK_FALSE(data->module.has_entry);
  CHECK(data->module.instructions.empty());
  program.images.push_back(std::move(*data));
  program.boundaries.push_back({3, 0x1000, "No entry evidence"});
  auto bytes = aot::serialize_ee_program(program);
  REQUIRE(bytes);
  auto read = aot::parse_ee_program(*bytes);
  REQUIRE(read);
  REQUIRE(read->images.size() == 3);
  CHECK(read->images[1].module.image.bytes ==
        program.images[1].module.image.bytes);
  CHECK(read->images[2].module.instructions.empty());
  auto text = aot::format_ee_program(*read, false);
  REQUIRE(text);
  CHECK(text->find("role=overlay") != std::string::npos);
  CHECK(text->find("No entry evidence") != std::string::npos);
  auto copy = *bytes;
  copy.pop_back();
  CHECK_FALSE(aot::parse_ee_program(copy));
  copy = *bytes;
  put(copy, 8, 2);
  CHECK_FALSE(aot::parse_ee_program(copy));
  copy = *bytes;
  put(copy, 32 + 4, 1);
  CHECK_FALSE(aot::parse_ee_program(copy));
  program.images[1].module.id = 1;
  CHECK_FALSE(aot::serialize_ee_program(program));
}
TEST_CASE(
    "EE ISO adapter resolves BOOT2 and preserves data without inventing code") {
  Files files;
  auto source = iso(serial_elf());
  auto path = files.write("disc image.iso", source);
  aot::EeProgramOptions options;
  options.iso = true;
  auto program = aot::read_ee_program(path, options);
  REQUIRE_MESSAGE(program, (program ? "" : program.error().message));
  REQUIRE(program->images.size() == 2);
  CHECK(program->images[0].module.has_entry);
  CHECK(program->images[0].module.instructions.size() >= 13);
  CHECK_FALSE(program->images[1].module.has_entry);
  CHECK(program->images[1].module.instructions.empty());
  CHECK(program->images[1].module.image.regions[0].memory_size == 288);
  REQUIRE(program->boundaries.size() >= 1);
  auto wire = aot::serialize_ee_program(*program);
  REQUIRE(wire);
  REQUIRE(aot::parse_ee_program(*wire));
  source[16 * 2048 + 84] ^= std::byte{1};
  CHECK_FALSE(aot::read_ee_program(files.write("bad.iso", source), options));
  source.resize(17 * 2048);
  CHECK_FALSE(
      aot::read_ee_program(files.write("truncated.iso", source), options));
}
TEST_CASE(
    "EE discovery admits exported assembly labels only in executable bytes") {
  for (unsigned variant = 0; variant < 8; ++variant) {
    std::vector<std::byte> bytes(0x220);
    put(bytes, 0, 0x464c457f);
    put(bytes, 4, 0x00010101);
    put(bytes, 16, 2, 2);
    put(bytes, 18, 8, 2);
    put(bytes, 20, 1);
    put(bytes, 24, 0x1000);
    put(bytes, 28, 52);
    put(bytes, 32, 0x180);
    put(bytes, 36, 0x00920000);
    put(bytes, 40, 52, 2);
    put(bytes, 42, 32, 2);
    put(bytes, 44, 1, 2);
    put(bytes, 46, 40, 2);
    put(bytes, 48, 4, 2);
    put(bytes, 50, 2, 2);
    const std::array<std::uint32_t, 8> load{1,  0x100, 0x1000, 0x1000,
                                            20, 20,    5,      0x100};
    for (unsigned i = 0; i < load.size(); ++i)
      put(bytes, 52 + i * 4, load[i]);
    const std::array<std::uint32_t, 5> code{0x03e00008, 0, 0x2402002a,
                                            0x03e00008, 0};
    for (unsigned i = 0; i < code.size(); ++i)
      put(bytes, 0x100 + i * 4, code[i]);
    const char names[] = "\0.text\0.strtab\0.symtab\0legacy\0";
    for (unsigned i = 0; i < sizeof(names); ++i)
      bytes[0x120 + i] = std::byte(names[i]);
    put(bytes, 0x150, 23); // symbol name, after the null symbol
    put(bytes, 0x154, variant == 6 ? 0x1009 : variant == 7 ? 0x2000 : 0x1008);
    put(bytes, 0x15c,
        variant == 1   ? 0x20
        : variant == 2 ? 0
        : variant == 3 ? 0x11
                       : 0x10,
        1);
    put(bytes, 0x15e, variant == 4 ? 0 : 1, 2);
    const std::array<std::array<std::uint32_t, 10>, 3> sections{
        {{1, 1, variant == 5 ? 2u : 6u, 0x1000, 0x100, 20, 0, 0, 4, 0},
         {7, 3, 0, 0, 0x120, sizeof(names), 0, 0, 1, 0},
         {15, 2, 0, 0, 0x140, 32, 2, 1, 4, 16}}};
    for (unsigned i = 0; i < sections.size(); ++i)
      for (unsigned j = 0; j < sections[i].size(); ++j)
        put(bytes, 0x180 + (i + 1) * 40 + j * 4, sections[i][j]);
    Files files;
    auto program = aot::read_ee_program(files.write("legacy.elf", bytes));
    REQUIRE_MESSAGE(program, (program ? "" : program.error().message));
    const auto &instructions = program->images[0].module.instructions;
    CHECK(std::any_of(instructions.begin(), instructions.end(),
                      [](const auto &i) { return i.guest_pc == 0x1008; }) ==
          (variant < 2));
  }
}
TEST_CASE(
    "EE explicit raw overlay requires load and executable-root evidence") {
  Files files;
  auto startup = files.write("startup.elf", serial_elf());
  const auto raw = image({0x2404002a, 0x03e00008, 0});
  auto path = files.write("overlay bytes.bin", raw.bytes);
  aot::EeProgramOptions options;
  options.overlays.push_back({path, 0x500000, {0x500000}});
  auto program = aot::read_ee_program(startup, options);
  REQUIRE_MESSAGE(program, (program ? "" : program.error().message));
  REQUIRE(program->images.size() == 2);
  CHECK(program->images[1].module.entry_pc == 0x500000);
  CHECK(program->images[1].module.instructions.size() == 3);
  options.overlays[0].entries.clear();
  program = aot::read_ee_program(startup, options);
  REQUIRE(program);
  CHECK(program->images[1].module.instructions.empty());
  options.overlays[0].load_address.reset();
  CHECK_FALSE(aot::read_ee_program(startup, options));
}
TEST_CASE("EE overlay reservations normalize without weakening the strict ELF "
          "reader") {
  Files files;
  auto bytes = serial_elf();
  const auto offset = get(bytes, 28), count = get(bytes, 44, 2);
  std::vector<std::byte> table(bytes.begin() + offset,
                               bytes.begin() + offset + count * 32);
  const auto next = (bytes.size() + 7) & ~7ULL;
  bytes.resize(next + (count + 2) * 32);
  std::copy(table.begin(), table.end(), bytes.begin() + next);
  put(bytes, 28, next);
  put(bytes, 44, count + 2, 2);
  for (std::uint32_t i = 0; i < 2; ++i) {
    const auto p = next + (count + i) * 32;
    put(bytes, p, 1);
    put(bytes, p + 8, 0x500000);
    put(bytes, p + 12, 0x500000);
    put(bytes, p + 20, 256 + i * 256);
    put(bytes, p + 24, 6);
    put(bytes, p + 28, 16);
  }
  CHECK_FALSE(aot::parse_ps2_elf(bytes));
  auto program = aot::read_ee_program(files.write("reservations.elf", bytes));
  REQUIRE_MESSAGE(program, (program ? "" : program.error().message));
  CHECK(program->images[0].module.image.regions.back().memory_size == 512);
  // An invalid redundant header cannot be hidden by normalization.
  put(bytes, next + (count + 1) * 32 + 4, 1);
  CHECK_FALSE(aot::read_ee_program(files.write("bad-reservation.elf", bytes)));
}
