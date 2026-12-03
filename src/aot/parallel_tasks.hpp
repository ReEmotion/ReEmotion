#pragma once

#include <algorithm>
#include <cstdint>
#include <llvm/IR/DiagnosticInfo.h>
#include <llvm/IR/DiagnosticPrinter.h>
#include <llvm/Support/ThreadPool.h>
#include <memory>
#include <semaphore>
#include <string>

namespace reemotion::aot::detail {
inline std::uint32_t compilation_threads(std::uint32_t requested,
                                         std::uint32_t units) {
  auto strategy = requested ? llvm::hardware_concurrency(requested)
                            : llvm::heavyweight_hardware_concurrency();
  strategy.Limit = true;
  return std::max(std::uint32_t{1},
                  std::min(units, static_cast<std::uint32_t>(
                                      strategy.compute_thread_count())));
}
inline llvm::ThreadPoolStrategy worker_strategy(std::uint32_t threads) {
  auto strategy = llvm::hardware_concurrency(threads);
  strategy.Limit = true;
  return strategy;
}

// Prepare runs on the producer, after admission. Only its owned result crosses
// to the worker. In particular, CloneModule never touches a shared LLVMContext
// from multiple threads, and queued raw bitcode cannot grow without a bound.
class BoundedTasks {
  std::counting_semaphore<> permits;
  llvm::DefaultThreadPool pool;

public:
  explicit BoundedTasks(std::uint32_t threads)
      : permits(threads), pool(worker_strategy(threads)) {}
  ~BoundedTasks() { pool.wait(); }
  template <class Prepare> void submit(Prepare prepare) {
    permits.acquire();
    using Work = decltype(prepare());
    auto work = std::make_shared<Work>(prepare());
    pool.async([this, work] {
      (*work)();
      permits.release();
    });
  }
  void wait() { pool.wait(); }
};

// LLVM's Config diagnostic callback has no task ID. Bind it to the active task
// for precisely the duration of a worker invocation; nested compilations
// restore the previous sink. No process-global result collection is mutated by
// workers.
inline thread_local std::string *active_task_diagnostic = nullptr;
class TaskDiagnosticScope {
  std::string *previous;

public:
  explicit TaskDiagnosticScope(std::string &sink)
      : previous(active_task_diagnostic) {
    active_task_diagnostic = &sink;
  }
  TaskDiagnosticScope(const TaskDiagnosticScope &) = delete;
  TaskDiagnosticScope &operator=(const TaskDiagnosticScope &) = delete;
  ~TaskDiagnosticScope() { active_task_diagnostic = previous; }
};
inline void task_diagnostic(const llvm::DiagnosticInfo &d) {
  if (d.getSeverity() != llvm::DS_Error || !active_task_diagnostic)
    return;
  if (!active_task_diagnostic->empty())
    *active_task_diagnostic += '\n';
  llvm::raw_string_ostream out(*active_task_diagnostic);
  llvm::DiagnosticPrinterRawOStream printer(out);
  d.print(printer);
}
} // namespace reemotion::aot::detail
