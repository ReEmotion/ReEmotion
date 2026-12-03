#include "reemotion/runtime/sif_registers.hpp"

namespace reemotion::runtime {
std::uint32_t SifRegisters::read(std::uint32_t id, std::uint32_t &out) const {
  if (!id || id > values_.size())
    return 3;
  out = values_[id - 1];
  return 0;
}
std::uint32_t SifRegisters::write(std::uint32_t id, std::uint32_t value,
                                  bool ee) {
  if (!id || id > values_.size())
    return 3;
  if ((ee && id == 2) || (!ee && id == 1))
    return 3;
  auto &current = values_[id - 1];
  if (id <= 2)
    current = value;
  else if ((id == 3) == ee)
    current |= value;
  else
    current &= ~value;
  return 0;
}
std::uint32_t SifRegisters::write_ee(std::uint32_t id, std::uint32_t value) {
  const auto status = write(id, value, true);
  if (!status && ee_writes_ != UINT64_MAX)
    ++ee_writes_;
  return status;
}
std::uint32_t SifRegisters::write_iop(std::uint32_t id, std::uint32_t value) {
  return write(id, value, false);
}
} // namespace reemotion::runtime
