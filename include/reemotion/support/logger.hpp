#pragma once

#include "reemotion/support/result.hpp"
#include <filesystem>
#include <memory>
#include <spdlog/fmt/fmt.h>
#include <string_view>

namespace reemotion::support {

enum class LogLevel { trace, debug, info, warn, error, critical, off };

struct LoggerOptions {
  std::filesystem::path directory = "logs";
  std::string tool_name = "reemotion";
  LogLevel level = LogLevel::info;
  std::size_t queue_capacity = 8192;
  std::size_t max_file_bytes = 10 * 1024 * 1024;
  std::size_t files_per_session = 3; // Current file plus rotated files.
  std::size_t retained_sessions =
      10; // Ended sessions; live sessions are excluded.
};

// Application-owned process session; worker submissions may be concurrent.
// Keep the manager alive until producers finish. Its destructor joins the
// writer, whereas enqueueing an asynchronous flush alone cannot guarantee
// completion.
// Creation also prepares fatal-signal diagnostics in session_path()/crash.txt.
// Keep the manager alive until Runtime signal guards and worker threads drain.
class LoggerManager {
public:
  [[nodiscard]] static Result<std::unique_ptr<LoggerManager>>
  create(const LoggerOptions &options = {});
  ~LoggerManager();
  LoggerManager(const LoggerManager &) = delete;
  LoggerManager &operator=(const LoggerManager &) = delete;
  void set_level(LogLevel level);
  [[nodiscard]] const std::filesystem::path &session_path() const noexcept;
  [[nodiscard]] const std::filesystem::path &file_path() const noexcept;
  // Stops producers, joins the writer, reports final overruns and closes files.
  void shutdown() noexcept;

private:
  struct Impl;
  explicit LoggerManager(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

[[nodiscard]] Result<LogLevel> parse_log_level(std::string_view value);
[[nodiscard]] bool log_enabled(LogLevel level);
void write_log(LogLevel level, std::string_view component,
               std::string_view message);

// Formatting is performed only when an active manager enables this level.
template <class... Args>
void log(LogLevel level, std::string_view component,
         fmt::format_string<Args...> format, Args &&...args) {
  if (log_enabled(level))
    write_log(level, component,
              fmt::format(format, std::forward<Args>(args)...));
}

} // namespace reemotion::support
