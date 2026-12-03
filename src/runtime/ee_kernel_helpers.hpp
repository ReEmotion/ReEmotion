#pragma once
#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/imports.hpp"
#include <array>
#include <optional>
#include <string>

namespace reemotion::interpreter {
struct Environment;
}

namespace reemotion::runtime::detail {
// Captured only by a generic syscall handoff, never from a specialized call's
// potentially stale shared GPRs. Only scalar values cross this boundary.
struct KernelCallRegisters {
  std::uint64_t sp{}, gp{};
};
// HLE-owned synchronous hooks, not native entry points. Executable
// uploads stay in guest backing and are decoded afresh during each invocation.
class EeKernelHelpers {
  ReEmotionMemoryViewV1 &view_;
  const GuestImage &image_;
  MemoryExports devices_;
  ReEmotionMachineV1 *timing_owner_{};
  std::uint64_t *kernel_cost_{};
  interpreter::Environment kernel_environment();
  // HLE-owned guest RAM, also read by SDK kernel-table discovery/patching.
  static constexpr std::uint32_t syscall_table = 0x10000, syscall_count = 256;
  bool table_ready_{};
  std::uint8_t *kernel_table(std::uint32_t offset, std::uint32_t bytes,
                             bool write) const;
  std::uint32_t handler(std::uint32_t) const;
  std::vector<GuestRegion> original_code_;
  std::vector<GuestRegion> uploads_;
  std::uint32_t timer3_handler_{};
  struct Deci2Console {
    std::uint32_t id{}, buffer{};
  };
  std::array<Deci2Console, 32> deci2_{};
  std::uint32_t next_deci2_ = 1;
  std::string error_;
  std::uint8_t *memory(std::uint32_t, std::uint32_t, unsigned,
                       std::uint32_t *offset = nullptr) const;
  bool executable(std::uint32_t) const;
  bool original(std::uint32_t) const;
  std::uint32_t install(std::uint32_t, std::uint32_t,
                        ReEmotionServiceReplyV1 &);

public:
  EeKernelHelpers(ReEmotionMemoryViewV1 &view, const GuestImage &image,
                  MemoryExports devices,
                  ReEmotionMachineV1 *timing_owner = nullptr,
                  std::uint64_t *kernel_cost = nullptr);
  bool has(std::uint32_t selector) const noexcept;
  std::uint32_t timer3_handler() const noexcept { return timer3_handler_; }
  bool admits_code(std::uint32_t address) const { return executable(address); }
  bool timer3_ready() const;
  std::uint32_t deci2(std::uint32_t function, std::uint32_t parameters,
                      ReEmotionServiceReplyV1 &);
  // Callback borrows a private frame/status, and must return to its actual
  // guest RA. Kernel code runs in isolation; application code uses the owner.
  using UserExecute = std::uint32_t (*)(void *, ReEmotionEeContextV1 &,
                                        std::uint32_t &, std::uint32_t);
  std::uint32_t dispatch_timer3(ReEmotionEeContextV1 &, std::uint32_t,
                                UserExecute, void *);
  // nullopt means the caller should use its built-in HLE service. A failed
  // accepted hook is terminal; it must never be retried as a built-in service.
  std::optional<std::uint32_t> invoke(std::uint32_t selector,
                                      std::span<const std::uint32_t, 5>,
                                      ReEmotionServiceReplyV1 &,
                                      std::optional<KernelCallRegisters> = {});
  const std::string &error() const noexcept { return error_; }
};
} // namespace reemotion::runtime::detail
