#include "reemotion/ir/ps2_ir.hpp"
#include <cstdlib>
#include <doctest/doctest.h>

namespace {
using namespace reemotion;
ir::SourceImage large_image() {
  ir::SourceImage image;
  constexpr unsigned count = 20000;
  image.bytes.resize(count * 4);
  image.regions.push_back({0x100000, count * 4, 0, count * 4, 7, 4, 0x100000});
  for (unsigned i = 0; i < count; ++i) {
    const std::uint32_t word = i == 4095 ? 0x10000002 : 0x24420001;
    for (unsigned j = 0; j < 4; ++j)
      image.bytes[i * 4 + j] = std::byte(word >> (j * 8));
  }
  return image;
}
} // namespace

TEST_CASE("Original game identity hashes the complete ELF and survives IR") {
  const auto *path = std::getenv("REEMOTION_TEST_ELF");
  REQUIRE(path);
  auto elf = aot::read_ps2_elf(path);
  REQUIRE(elf);
  auto original = ir::lift_elf(*elf);
  REQUIRE(original);
  REQUIRE(original->image.elf_hash);
  CHECK(*original->image.elf_hash == support::memory_hash(elf->file_bytes()));
  std::vector<std::byte> changed(elf->file_bytes().begin(),
                                 elf->file_bytes().end());
  changed.push_back(std::byte{0xa5}); // Outside all loaded segments.
  auto other = aot::parse_ps2_elf(std::move(changed));
  REQUIRE(other);
  auto lifted = ir::lift_elf(*other);
  REQUIRE(lifted);
  CHECK(lifted->image.bytes == original->image.bytes);
  CHECK(lifted->image.elf_hash != original->image.elf_hash);
  auto encoded = ir::serialize_module(*original);
  REQUIRE(encoded);
  CHECK((*encoded)[10] == std::byte{1});
  auto restored = ir::parse_module(*encoded);
  REQUIRE(restored);
  CHECK(restored->image.elf_hash == original->image.elf_hash);
  auto guest = ir::describe_guest_image(*restored);
  REQUIRE(guest);
  auto installed = runtime::encode_guest_image(*guest);
  REQUIRE(installed);
  auto parsed = runtime::parse_guest_image(*installed);
  REQUIRE(parsed);
  CHECK(parsed->elf_hash == original->image.elf_hash);
}

TEST_CASE(
    "IR lifting preserves large candidate ranges and delay dependencies") {
  const ir::CodeRange ranges[]{{0x100000 + 40000, 40000}, {0x100000, 40000}};
  auto module = ir::lift_image(large_image(), 0x100000, ranges);
  REQUIRE(module);
  REQUIRE(module->instructions.size() == 20000);
  CHECK(module->instructions[0].guest_pc == 0x100000 + 40000);
  CHECK(module->instructions[10000].guest_pc == 0x100000);
  CHECK(module->instructions[14095].opcode == ps2::EeOpcode::BEQ);
  auto bytes = ir::serialize_module(*module);
  REQUIRE(bytes);
  auto parsed = ir::parse_module(*bytes);
  REQUIRE(parsed);
  CHECK(ir::verify_module(*parsed));
  auto text = ir::format_module(*module, {}, {.include_data = false});
  auto restored = ir::format_module(*parsed, {}, {.include_data = false});
  REQUIRE(text);
  REQUIRE(restored);
  CHECK(*text == *restored);
  module->instructions[4096].cost_key = 999;
  module->instructions[15000].cost_key = 999;
  auto error = ir::verify_module(*module);
  REQUIRE_FALSE(error);
  CHECK(error.error().kind == ir::IrErrorKind::malformed);
  CHECK(error.error().message.find("cost key") != std::string::npos);
}

TEST_CASE("Decoding selects the first input-order error") {
  auto image = large_image();
  for (auto index : {4096U, 15000U})
    for (unsigned j = 0; j < 4; ++j)
      image.bytes[index * 4 + j] = std::byte(0x4c000000U >> (j * 8));
  const ir::CodeRange range{0x100000, 80000};
  auto result =
      ir::lift_image(std::move(image), 0x100000, std::span(&range, 1));
  REQUIRE_FALSE(result);
  CHECK(result.error().kind == ir::IrErrorKind::unsupported);
  CHECK(result.error().offset == 4096 * 4);
}

TEST_CASE("CRC32C accelerated implementation agrees with independent bitwise "
          "calculation") {
  std::vector<std::byte> bytes(4100);
  for (unsigned i = 0; i < bytes.size(); ++i)
    bytes[i] = std::byte((i * 73 + 19) & 255);
  for (unsigned start = 0; start < 4; ++start)
    for (unsigned length : {0U, 1U, 7U, 16U, 65U, 4096U}) {
      auto data = std::span(bytes).subspan(start, length);
      std::uint32_t crc = 0xffffffff;
      for (auto byte : data) {
        crc ^= std::to_integer<unsigned>(byte);
        for (unsigned bit = 0; bit < 8; ++bit)
          crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78 : 0);
      }
      CHECK(ir::source_digest(data) == (crc ^ 0xffffffff));
    }
}
