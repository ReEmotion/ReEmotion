#pragma once
#include "reemotion/interpreter/ee_interpreter.hpp"
namespace reemotion::interpreter::detail {
std::uint32_t read(const Environment &, std::uint64_t address, unsigned width,
                   B128 &out, std::uint16_t byte_mask);
std::uint32_t write(const Environment &, std::uint64_t address, unsigned width,
                    B128 bits, std::uint16_t byte_mask);
Result<bool, Error> source_matches(const Environment &,
                                   const ir::GuestInstruction &);
} // namespace reemotion::interpreter::detail
