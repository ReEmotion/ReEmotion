#pragma once
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
namespace reemotion::iop {
enum class Opcode : std::uint32_t {
  sll = 0x02000001,
  srl,
  sra,
  jr,
  jalr,
  addu,
  subu,
  bit_and,
  bit_or,
  bit_xor,
  slt,
  sltu,
  addiu,
  andi,
  ori,
  lui,
  beq,
  bne,
  jump,
  jal,
  lw,
  sw,
  // Retained instruction/data word outside the initial mnemonic catalogue.
  // Product execution uses the shared R3000A core, never an EE opcode.
  raw = 0x0200ffff
};
struct Instruction {
  std::uint32_t pc{}, word{};
  Opcode opcode{};
  std::uint32_t rs{}, rt{}, rd{}, immediate{}, target{};
};
struct Region {
  std::uint32_t address{}, initialized{}, memory{}, flags{}, offset{};
};
// IOP offsets are relative to an installation base. The offline representation
// owns its bytes; product packages preserve the original relocatable IRX.
struct Module {
  std::uint32_t id = 1, entry{};
  std::vector<std::byte> image;
  std::vector<Region> regions;
  std::vector<Instruction> instructions;
  std::vector<std::byte> source;
};
struct Error {
  std::uint64_t offset{};
  std::string message;
};
Result<Instruction, Error> decode(std::uint32_t word, std::uint32_t pc);
Result<Module, Error> read_irx(std::span<const std::byte>);
Result<void, Error> verify(const Module &);
Result<std::vector<std::byte>, Error> serialize(const Module &);
Result<Module, Error> parse(std::span<const std::byte>);
std::string format(const Module &);
// Package image codec intentionally excludes decoded instruction records.
Result<std::vector<std::byte>, Error> encode_image(const Module &);
Result<Module, Error> parse_image(std::span<const std::byte>);
} // namespace reemotion::iop
