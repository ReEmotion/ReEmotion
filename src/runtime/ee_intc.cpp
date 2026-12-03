#include "ee_intc.hpp"

namespace reemotion::runtime::detail {
Result<std::int32_t, std::uint32_t>
EeIntcHandlers::set_enabled(ReEmotionMemoryViewV1 &view, MemoryExports devices,
                            std::uint32_t cause, bool enabled) {
  if (cause >= 15)
    return std::int32_t(-1);
  if (!devices.read || !devices.write)
    return failure(std::uint32_t(REEMOTION_HLE_UNSUPPORTED));
  ReEmotionB128 current = 0;
  auto status = devices.read(&view, 0x1000f010, 4, &current);
  if (status)
    return failure(status <= 4 ? status : 4u);
  const auto bit = 1u << cause;
  if (bool(current & bit) == enabled)
    return std::int32_t(0);
  // INTC_MASK toggles written bits. The serialized owner avoids a second
  // read/modify/write race and leaves pending/acknowledgment state untouched.
  status = devices.write(&view, 0x1000f010, 4, bit, 0);
  if (status)
    return failure(status <= 4 ? status : 4u);
  return std::int32_t(1);
}
} // namespace reemotion::runtime::detail
