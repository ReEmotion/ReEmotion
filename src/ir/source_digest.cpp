#include "reemotion/ir/ps2_ir.hpp"
#include <crc32c/crc32c.h>

namespace reemotion::ir {
SourceDigest source_digest(std::span<const std::byte> bytes) noexcept {
  return crc32c::Crc32c(reinterpret_cast<const std::uint8_t *>(bytes.data()),
                        bytes.size());
}
} // namespace reemotion::ir
