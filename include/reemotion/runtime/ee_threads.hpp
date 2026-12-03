#pragma once
#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/hle_abi.h"
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/support/result.hpp"
#include <memory>
#include <optional>
#include <string>

namespace reemotion::runtime {
enum class EeRuntimeWaitKind { time, guest_idle, pause };
struct EeRuntimeWait {
  EeRuntimeWaitKind kind;
  std::uint64_t deadline_ns{};
};
struct EeThreadStats {
  std::uint64_t starts{}, switches{}, waits{}, wakes{}, interrupts{},
      handlers{};
  // Accepted kernel CPU cost, independent of guest instructions and idle wait.
  std::uint64_t kernel_cost_fp8{};
};
// The callback borrows the package and devices until every retained frame has
// returned. Only this execution owner may mutate queues or enter guest code.
class EeThreads {
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit EeThreads(std::unique_ptr<Impl>);

public:
  using Execute = std::uint32_t (*)(void *, ReEmotionEeContextV1 &);
  ~EeThreads();
  static Result<std::unique_ptr<EeThreads>>
  create(ReEmotionMachineV1 &, ReEmotionEeContextV1 &, const GuestImage &,
         Execute, void *, std::span<const std::string> arguments = {});
  Result<void> run();
  // Owner-side finite drive. Empty means all retained frames have returned;
  // otherwise suspend the Runtime task before resuming this same executor.
  Result<std::optional<EeRuntimeWait>> resume();
  bool cooperative_running() const noexcept;
  void wait_runtime(EeRuntimeWait);
  // Called synchronously by the explicit HLE import; blocking retains this
  // call, never its reply pointer in a persistent wait record.
  std::uint32_t syscall(ReEmotionEeContextV1 &, std::uint32_t,
                        ReEmotionServiceReplyV1 &);
  // Scalar service core; CPU records remain stable, but their GPRs need not be
  // published while a native invocation is suspended on its retained stack.
  std::uint32_t service(std::uint64_t identity, std::uint64_t generation,
                        std::uint32_t selector,
                        std::span<const std::uint32_t, 5> arguments,
                        ReEmotionServiceReplyV1 &);
  EeThreadStats stats() const;
  // Both generic and scalar providers consult the same live kernel hook table.
  bool has_syscall_override(std::uint32_t selector) const noexcept;
  // Requires the active shared CPU published at a committed boundary. No
  // nested delivery; callbacks retain this host frame and preserve that CPU.
  // Handler2 r6 is the sign-extended published guest PC, never a host pointer.
  std::uint32_t dispatch_interrupts(ReEmotionEeContextV1 &);
  bool in_interrupt() const noexcept;
  // Valid while executing an interrupt callback. Uploaded SDK trampolines
  // retain their real guest RA instead of the ordinary synthetic return gate.
  std::uint32_t callback_return_pc() const noexcept;
  static constexpr std::uint32_t interrupt_return_pc = 0x01fffffc;
};
} // namespace reemotion::runtime
