#include "reemotion/support/memory_hash.hpp"
#include <cstdlib>
#if defined(REEMOTION_HAS_GXHASH) && defined(__aarch64__) && defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

namespace reemotion::support {
#if defined(REEMOTION_HAS_GXHASH)
MemoryHash128 gxhash_memory(std::span<const std::byte>) noexcept;
#endif
std::string memory_hash_name(const MemoryHash128 &h) {
  constexpr char digits[] = "0123456789abcdef";
  std::string out(32, '0');
  for (unsigned i = 0; i < 16; ++i) {
    out[i] = digits[(h.high64 >> (60 - i * 4)) & 15];
    out[16 + i] = digits[(h.low64 >> (60 - i * 4)) & 15];
  }
  return out;
}
MemoryHashBackend memory_hash_backend() noexcept {
  static const auto backend = [] {
#if defined(REEMOTION_HAS_GXHASH) && defined(__x86_64__)
    if (__builtin_cpu_supports("aes"))
      return MemoryHashBackend::gxhash128;
#elif defined(REEMOTION_HAS_GXHASH) && defined(__aarch64__) &&                 \
    defined(__linux__)
    if (::getauxval(AT_HWCAP) & HWCAP_AES)
      return MemoryHashBackend::gxhash128;
#endif
    return MemoryHashBackend::unavailable;
  }();
  return backend;
}
MemoryHash128 memory_hash(std::span<const std::byte> bytes) noexcept {
#if defined(REEMOTION_HAS_GXHASH)
  return gxhash_memory(bytes);
#else
  (void)bytes;
  std::abort();
#endif
}
} // namespace reemotion::support
