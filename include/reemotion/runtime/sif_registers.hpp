#pragma once
#include <array>
#include <cstdint>

namespace reemotion::runtime {
// Four physical communication registers, owned by one execution instance.
// Both CPU sides must use the same object and serialized execution owner.
// Software SYSREGs, control/interrupt delivery and DMA are separate services.
class SifRegisters {
  std::array<std::uint32_t, 4> values_{};
  std::uint64_t ee_writes_{};
  std::uint32_t write(std::uint32_t, std::uint32_t, bool);

public:
  // IDs1..4 are MSCOM, SMCOM, MSFLAG and SMFLAG. Success is0;
  // unsupported IDs return3 without modifying state or the output argument.
  std::uint32_t read(std::uint32_t id, std::uint32_t &out) const;
  // Sender sets its flag bits; receiver clears the other side's flag bits.
  // EE owns MSCOM writes; IOP owns SMCOM writes. Reverse address writes
  // are outside this profile; admitted writes assign rather than set bits.
  std::uint32_t write_ee(std::uint32_t id, std::uint32_t value);
  std::uint32_t write_iop(std::uint32_t id, std::uint32_t value);
  // Owner-local notification for event-driven IOP dispatch. Saturation never
  // permits reuse; even an accepted same-value write is an observation edge.
  std::uint64_t ee_writes() const noexcept { return ee_writes_; }
};
} // namespace reemotion::runtime
