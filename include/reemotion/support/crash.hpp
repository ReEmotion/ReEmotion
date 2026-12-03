#pragma once

#include "reemotion/support/result.hpp"
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <memory>

namespace reemotion::support {

// Normal-thread initialization only. Installs a guarded alternate signal stack
// for this thread until thread exit, or borrows an already enabled stack.
// Call before starting work on each application-owned thread.
[[nodiscard]] Result<void> initialize_crash_thread();

// One process owner. Install before Runtime/code-page guards, destroy after all
// producers and guards have joined/unbound. Existing dispositions are restored.
// Does not change core limits, dumpability, core_pattern or debugger policy.
class CrashDiagnostics {
public:
  [[nodiscard]] static Result<std::unique_ptr<CrashDiagnostics>>
  create(const std::filesystem::path &report);
  ~CrashDiagnostics();
  CrashDiagnostics(const CrashDiagnostics &) = delete;
  CrashDiagnostics &operator=(const CrashDiagnostics &) = delete;

private:
  struct Impl;
  explicit CrashDiagnostics(std::unique_ptr<Impl>);
  std::unique_ptr<Impl> impl_;
};

// Optional borrowed, owner-thread diagnostic memory (at most 4 KiB per region,
// eight live regions per thread). Construct/update/destroy on the same thread;
// coroutine scopes may finish in a different order from their registration.
// Reading uses a kernel copy: invalid pointers never get dereferenced here.
// This is last-published state, not a claim that live native registers have
// already been spilled. Labels are copied at construction, outside the handler.
class CrashMemory {
public:
  CrashMemory(const char *label, const void *address,
              std::size_t bytes) noexcept;
  ~CrashMemory();
  CrashMemory(const CrashMemory &) = delete;
  CrashMemory &operator=(const CrashMemory &) = delete;
  void set_address(const void *address) noexcept;

private:
  friend struct CrashMemoryAccess;
  char label_[32]{};
  std::atomic<const void *> address_;
  const std::size_t bytes_;
  unsigned slot_ = 8;
};

} // namespace reemotion::support
