#include "reemotion/support/memory_hash.hpp"
#define GXHASH_STRICT_BOUNDS 1
#include "gxhash.hpp"

namespace reemotion::support {
MemoryHash128 gxhash_memory(std::span<const std::byte> bytes) noexcept {
  const auto hash = gxhash::gxhash128(bytes.data(), bytes.size(), 0);
  return {hash.low64, hash.high64};
}
} // namespace reemotion::support
