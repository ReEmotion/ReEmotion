#pragma once
#include "reemotion/runtime/ee_code_cache.hpp"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/imports.hpp"
#include "reemotion/runtime/iop_abi.h"
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/vu_executor.hpp"
#include <memory>

namespace reemotion::runtime {
// Source and callable entry borrow the sealed package mapping. The owner must
// keep the package alive until every IOP execution frame has returned.
struct HostIopModule {
  std::uint32_t id, entry;
  std::span<const std::byte> initialization, native_code;
  std::span<const std::byte> source;
  ReEmotionIopNativeV1 native_entry{};
};
enum class LoadErrorKind { malformed, bounds, unsupported, binding, host };
struct LoadError {
  LoadErrorKind kind;
  std::uint64_t offset;
  std::string message;
};
[[nodiscard]] const char *load_error_name(LoadErrorKind) noexcept;
using NativeEntryV1 = std::uint32_t (*)(ReEmotionMachineV1 *,
                                        ReEmotionEeContextV1 *);
// Owns an executable mapping. Input bytes and the source PS2 ELF are not
// retained. Destruction unmaps code: all calls, retained frames and execution
// references must have ended first. A Terminated native return lets the owner
// begin teardown.
class HostPackage {
public:
  struct Storage;
  explicit HostPackage(std::unique_ptr<Storage>);
  ~HostPackage();
  HostPackage(HostPackage &&) noexcept;
  HostPackage &operator=(HostPackage &&) noexcept;
  HostPackage(const HostPackage &) = delete;
  HostPackage &operator=(const HostPackage &) = delete;
  // Configuration/tables are owned; initialization bytes borrow this mapping.
  [[nodiscard]] const GuestImage &guest_image() const noexcept;
  [[nodiscard]] NativeEntryV1 entry() const noexcept;
  [[nodiscard]] bool has_profiling() const noexcept;
  [[nodiscard]] std::uint32_t entry_signature() const noexcept;
  [[nodiscard]] std::span<const VuNativeBlock> vu_blocks() const noexcept;
  [[nodiscard]] std::span<const HostIopModule> iop_modules() const noexcept;
  [[nodiscard]] std::span<const EeCodeBlock> ee_blocks() const noexcept;
  [[nodiscard]] const VuNativeBlock *
  find_vu_block(std::span<const std::byte> micro, std::uint32_t pc,
                std::uint32_t profile = 1) const;

private:
  std::unique_ptr<Storage> storage_;
};
// Container3.29 native signature17 (Machine layout5, EE context layout1).
// Bind explicitly, fix package-local
// pointers, then seal segments and slots before publishing an executable entry.
// Never uses dlopen. Rejected versions/contracts stop loading before any native
// entry or interpreter fallback. Optional exports are required only when
// actually imported.
[[nodiscard]] Result<HostPackage, LoadError>
load_host_package(std::span<const std::byte>, const MemoryExports &,
                  const HleExports & = {}, const Vu0Exports & = {});
} // namespace reemotion::runtime
