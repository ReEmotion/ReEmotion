#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "reemotion/aot/ps2_elf.hpp"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <utility>

using namespace reemotion::aot;

namespace {
void u16(std::vector<std::byte> &bytes, std::size_t at, std::uint16_t value) {
  for (unsigned i = 0; i < 2; ++i)
    bytes[at + i] = std::byte((value >> (8 * i)) & 255);
}
void u32(std::vector<std::byte> &bytes, std::size_t at, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    bytes[at + i] = std::byte((value >> (8 * i)) & 255);
}
void program(std::vector<std::byte> &bytes, std::size_t at,
             std::uint32_t address, std::uint32_t size, std::uint32_t memory) {
  const std::uint32_t fields[]{1,    0x100,  address, address,
                               size, memory, 7,       0x100};
  for (unsigned i = 0; i < 8; ++i)
    u32(bytes, at + i * 4, fields[i]);
}
void section(std::vector<std::byte> &bytes, std::size_t at, std::uint32_t name,
             std::uint32_t type, std::uint32_t flags, std::uint32_t address,
             std::uint32_t offset, std::uint32_t size) {
  const std::uint32_t fields[]{name, type, flags, address, offset,
                               size, 0,    0,     4,       0};
  for (unsigned i = 0; i < 10; ++i)
    u32(bytes, at + i * 4, fields[i]);
}
std::vector<std::byte> fixture() {
  std::vector<std::byte> bytes(0x300);
  bytes[0] = std::byte{0x7f};
  bytes[1] = std::byte{'E'};
  bytes[2] = std::byte{'L'};
  bytes[3] = std::byte{'F'};
  bytes[4] = bytes[5] = bytes[6] = std::byte{1};
  bytes[8] = std::byte{1}; // Both observed PS2 ABI versions are accepted.
  u16(bytes, 16, 2);
  u16(bytes, 18, 8);
  u32(bytes, 20, 1);
  u32(bytes, 24, 0x100000);
  u32(bytes, 28, 52);
  u32(bytes, 32, 0x200);
  u32(bytes, 36, 0x20920021);
  u16(bytes, 40, 52);
  u16(bytes, 42, 32);
  u16(bytes, 44, 1);
  u16(bytes, 46, 40);
  u16(bytes, 48, 4);
  u16(bytes, 50, 3);
  program(bytes, 52, 0x100000, 0x20, 0x4020);
  for (unsigned i = 0; i < 0x20; ++i)
    bytes[0x100 + i] = std::byte(i);
  constexpr char names[] = "\0.text\0.bss\0.shstrtab\0";
  for (std::size_t i = 0; i < sizeof(names); ++i)
    bytes[0x180 + i] = std::byte(names[i]);
  section(bytes, 0x228, 1, 1, 6, 0x100000, 0x100, 0x10);
  section(bytes, 0x250, 7, 8, 3, 0x100020, 0xfffffff0, 0x4000);
  section(bytes, 0x278, 12, 3, 0, 0, 0x180, sizeof(names));
  return bytes;
}
void error_is(std::vector<std::byte> bytes, ElfErrorKind kind) {
  auto result = parse_ps2_elf(std::move(bytes));
  REQUIRE(!result.has_value());
  const auto &error = result.error();
  CHECK(error.kind == kind);
  CHECK_FALSE(error.message.empty());
}
} // namespace

TEST_CASE("Own file bytes, expose payloads and distinguish code from a shared "
          "RWE segment") {
  auto result = parse_ps2_elf(fixture());
  REQUIRE(result.has_value());
  auto image = std::move(result.value());
  CHECK(image.header().entry == 0x100000);
  CHECK(image.header().abi_version == 1);
  CHECK(image.header().flags == 0x20920021);
  REQUIRE(image.programs().size() == 1);
  CHECK(image.programs()[0].zero_fill_bytes() == 0x4000);
  CHECK(image.program_data(0).value().data() ==
        image.file_bytes().data() + 0x100);
  CHECK(image.program_data(0).value().size() == 0x20);
  REQUIRE(image.sections().size() == 4);
  CHECK(image.sections()[1].name == ".text");
  CHECK(image.sections()[2].name == ".bss");
  CHECK(image.section_data(0).value().empty());
  CHECK(image.section_data(2)
            .value()
            .empty()); // NOBITS offset is not a file reference.
  REQUIRE(image.code_candidates().size() == 1);
  CHECK(image.code_candidates()[0].size == 0x10);
  CHECK(image.code_candidates()[0].section_index == 1);
  CHECK(image.code_classification_available());
  auto copied = image;
  CHECK(copied.program_data(0).value().data() ==
        copied.file_bytes().data() + 0x100);
  CHECK(copied.program_data(0).value().data() !=
        image.program_data(0).value().data());
  auto invalid_program = image.program_data(image.programs().size());
  REQUIRE_FALSE(invalid_program.has_value());
  CHECK(invalid_program.error().kind == ElfErrorKind::bounds);
  auto invalid_section = image.section_data(image.sections().size());
  REQUIRE_FALSE(invalid_section.has_value());
  CHECK(invalid_section.error().kind == ElfErrorKind::bounds);
}

TEST_CASE("All truncations before the last required section record fail") {
  const auto original = fixture();
  for (std::size_t size = 0; size < 0x2a0; ++size) {
    CAPTURE(size);
    error_is({original.begin(), original.begin() + size}, ElfErrorKind::bounds);
  }
}

TEST_CASE("Disjoint loads may be unsorted and the end of the address space is "
          "valid") {
  auto bytes = fixture();
  SUBCASE("unsorted loads") {
    u16(bytes, 44, 2);
    program(bytes, 52, 0x200000, 0x20, 0x4020);
    program(bytes, 84, 0x100000, 0x20, 0x4020);
    auto result = parse_ps2_elf(std::move(bytes));
    REQUIRE(result.has_value());
    const auto &image = result.value();
    REQUIRE(image.code_candidates().size() == 1);
    CHECK(image.code_candidates()[0].program_index == 1);
  }
  SUBCASE("last aligned instruction") {
    u32(bytes, 24, 0xfffffffc);
    program(bytes, 52, 0xfffffffc, 4, 4);
    u32(bytes, 80, 4);
    u32(bytes, 32, 0);
    u16(bytes, 46, 0);
    u16(bytes, 48, 0);
    u16(bytes, 50, 0);
    auto result = parse_ps2_elf(std::move(bytes));
    REQUIRE(result.has_value());
    CHECK(result.value().header().entry == 0xfffffffc);
  }
}

TEST_CASE("Identification and unsupported input profiles") {
  auto bytes = fixture();
  SUBCASE("magic") {
    bytes[1] = std::byte{'X'};
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("ELF64") {
    bytes[4] = std::byte{2};
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("big endian") {
    bytes[5] = std::byte{2};
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("ident version") {
    bytes[6] = std::byte{2};
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("header version") {
    u32(bytes, 20, 2);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("ET_DYN") {
    u16(bytes, 16, 3);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("non-MIPS") {
    u16(bytes, 18, 62);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("non-R5900 MIPS") {
    u32(bytes, 36, 0x20000000);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("dynamic linking") {
    u32(bytes, 52, 2);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("interpreter") {
    u32(bytes, 52, 3);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("TLS") {
    u32(bytes, 52, 7);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
}

TEST_CASE("Header tables and unsupported extended counts") {
  auto bytes = fixture();
  SUBCASE("header size") {
    u16(bytes, 40, 64);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("program stride") {
    u16(bytes, 42, 56);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("no programs") {
    u16(bytes, 44, 0);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("program table inside header") {
    u32(bytes, 28, 16);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("program table offset overflow") {
    u32(bytes, 28, 0xfffffff0);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("program table count bounds") {
    u16(bytes, 44, 65000);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("section table offset overflow") {
    u32(bytes, 32, 0xfffffff0);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("section table count bounds") {
    u16(bytes, 48, 1000);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("program extended count") {
    u16(bytes, 44, 0xffff);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("section extended count") {
    u16(bytes, 48, 0);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("section reserved count") {
    u16(bytes, 48, 0xff00);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("extended string index") {
    u16(bytes, 50, 0xffff);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("section stride") {
    u16(bytes, 46, 32);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
}

TEST_CASE("Load ranges, alignments and entry validation") {
  auto bytes = fixture();
  SUBCASE("payload outside file") {
    u32(bytes, 56, 0xfffffff0);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("filesz larger than memsz") {
    u32(bytes, 72, 0x10);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("address overflow") {
    u32(bytes, 60, 0xfffff000);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("non power-of-two alignment") {
    u32(bytes, 80, 3);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("alignment congruence") {
    u32(bytes, 80, 0x200);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("overlapping loads") {
    u16(bytes, 44, 2);
    program(bytes, 84, 0x100000, 0x10, 0x20);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("unaligned entry") {
    u32(bytes, 24, 0x100001);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("entry in zero-fill") {
    u32(bytes, 24, 0x100020);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("entry outside image") {
    u32(bytes, 24, 0x200000);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("non-executable load") {
    u32(bytes, 76, 6);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("no load") {
    u32(bytes, 52, 0x70000003);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
}

TEST_CASE("Section ranges, names and executable section containment") {
  auto bytes = fixture();
  SUBCASE("section payload bounds") {
    u32(bytes, 0x228 + 16, 0xfffffff0);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("section address overflow") {
    u32(bytes, 0x250 + 12, 0xfffff000);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("invalid name index") {
    u16(bytes, 50, 4);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("invalid string table type") {
    u32(bytes, 0x278 + 4, 1);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("out-of-bounds name") {
    u32(bytes, 0x228, 99);
    error_is(std::move(bytes), ElfErrorKind::bounds);
  }
  SUBCASE("unterminated name table") {
    bytes[0x180 + 22] = std::byte{'x'};
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("string table must begin with NUL") {
    bytes[0x180] = std::byte{'x'};
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("section zero") {
    u32(bytes, 0x200 + 4, 1);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("section alignment") {
    u32(bytes, 0x228 + 32, 3);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("unaligned allocated section") {
    u32(bytes, 0x228 + 12, 0x100001);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("code address outside load") {
    u32(bytes, 0x228 + 12, 0x200000);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("code file/address mismatch") {
    u32(bytes, 0x228 + 16, 0x104);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("code extends into zero-fill") {
    u32(bytes, 0x228 + 20, 0x30);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
  SUBCASE("NOBITS cannot be code") {
    u32(bytes, 0x250 + 8, 6);
    error_is(std::move(bytes), ElfErrorKind::unsupported);
  }
  SUBCASE("names without string table") {
    u16(bytes, 50, 0);
    error_is(std::move(bytes), ElfErrorKind::invalid_format);
  }
}

TEST_CASE("Absent sections and unnamed sections do not invent code") {
  auto bytes = fixture();
  SUBCASE("no section table") {
    u32(bytes, 32, 0);
    u16(bytes, 46, 0);
    u16(bytes, 48, 0);
    u16(bytes, 50, 0);
    auto result = parse_ps2_elf(std::move(bytes));
    REQUIRE(result.has_value());
    const auto &image = result.value();
    CHECK(image.sections().empty());
    CHECK(image.code_candidates().empty());
    CHECK_FALSE(image.code_classification_available());
  }
  SUBCASE("unnamed sections") {
    u16(bytes, 50, 0);
    for (std::size_t i = 1; i < 4; ++i)
      u32(bytes, 0x200 + i * 40, 0);
    auto result = parse_ps2_elf(std::move(bytes));
    REQUIRE(result.has_value());
    CHECK(result.value().sections()[1].name.empty());
    CHECK(result.value().code_classification_available());
  }
  SUBCASE("no executable sections") {
    u32(bytes, 0x228 + 8, 2);
    auto result = parse_ps2_elf(std::move(bytes));
    REQUIRE(result.has_value());
    CHECK_FALSE(result.value().code_classification_available());
  }
}

TEST_CASE("Real PS2DEV serial image via REEMOTION_TEST_ELF") {
  const auto *path = std::getenv("REEMOTION_TEST_ELF");
  REQUIRE_MESSAGE((path != nullptr && *path != '\0'),
                  "Set REEMOTION_TEST_ELF to the built serial homebrew ELF");
  auto result = read_ps2_elf(path);
  const auto diagnostic =
      !result.has_value() ? result.error().message : "Valid serial ELF";
  INFO(diagnostic);
  REQUIRE(result.has_value());
  const auto &image = result.value();
  CHECK(image.header().machine == 8);
  CHECK(image.header().entry % 4 == 0);
  REQUIRE(image.code_classification_available());
  std::size_t text_index = image.sections().size(),
              bss_index = image.sections().size();
  bool message_found = false;
  const std::string_view expected = "Hello ReEmotion!\r\n";
  for (std::size_t i = 0; i < image.sections().size(); ++i) {
    const auto &s = image.sections()[i];
    if (s.name == ".text")
      text_index = i;
    if (s.name == ".bss")
      bss_index = i;
    auto payload = image.section_data(i);
    REQUIRE(payload.has_value());
    const auto data = payload.value();
    if (!data.empty()) {
      const std::string_view contents(
          reinterpret_cast<const char *>(data.data()), data.size());
      if (contents.find(expected) != std::string_view::npos)
        message_found = true;
    }
  }
  REQUIRE(text_index < image.sections().size());
  REQUIRE(bss_index < image.sections().size());
  const auto &text = image.sections()[text_index];
  const auto &bss = image.sections()[bss_index];
  CHECK(image.header().entry >= text.address);
  CHECK(std::uint64_t{image.header().entry} <
        std::uint64_t{text.address} + text.size);
  CHECK(bss.type == 8);
  CHECK(bss.size == 16384);
  CHECK(bss.address % 16 == 0);
  CHECK(image.section_data(bss_index).value().empty());
  CHECK(message_found);
  bool stack_covered = false;
  for (const auto &p : image.programs()) {
    if (p.type != 1)
      continue;
    CHECK(p.memory_size >= p.file_size);
    CHECK(p.zero_fill_bytes() == p.memory_size - p.file_size);
    if (bss.address >= std::uint64_t{p.virtual_address} + p.file_size &&
        std::uint64_t{bss.address} + bss.size <=
            std::uint64_t{p.virtual_address} + p.memory_size)
      stack_covered = true;
  }
  CHECK(stack_covered);
  for (const auto &c : image.code_candidates()) {
    CHECK(c.section_index != bss_index);
    CHECK((std::uint64_t{c.guest_address} + c.size <= bss.address ||
           std::uint64_t{bss.address} + bss.size <= c.guest_address));
  }
}
