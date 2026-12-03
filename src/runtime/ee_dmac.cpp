#include "ee_dmac.hpp"

namespace reemotion::runtime::detail {
Result<std::int32_t, std::uint32_t>
EeDmacHandlers::set_enabled(ReEmotionMemoryViewV1 &view, MemoryExports devices,
                            std::uint32_t cause, bool enabled) {
  if (cause >= 16 || !(0xe3ffu & (1u << cause)))
    return std::int32_t(-1);
  // Bus errors are not maskable through D_STAT; bit31 is reserved. This
  // profile cannot complete a request to toggle that nonexistent mask.
  if (cause == 15 || !devices.read || !devices.write)
    return failure(std::uint32_t(REEMOTION_HLE_UNSUPPORTED));
  ReEmotionB128 current = 0;
  auto status = devices.read(&view, 0x1000e010, 4, &current);
  if (status)
    return failure(status <= 4 ? status : 4u);
  const auto bit = 1u << (16 + cause);
  if (bool(current & bit) == enabled)
    return std::int32_t(0);
  // Only the high-half toggle bit is written. Copying the observed D_STAT
  // word back would acknowledge already-completed transfers in the low half.
  status = devices.write(&view, 0x1000e010, 4, bit, 0);
  if (status)
    return failure(status <= 4 ? status : 4u);
  return std::int32_t(1);
}
} // namespace reemotion::runtime::detail
