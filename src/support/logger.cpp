#include "reemotion/support/logger.hpp"
#include "reemotion/support/crash.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <spdlog/async_logger.h>
#include <spdlog/details/thread_pool.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/base_sink.h>
#include <sys/file.h>
#include <unistd.h>
#include <vector>

namespace reemotion::support {
namespace {
Error io_error(std::string message, int code = errno) {
  return {std::error_code(code, std::generic_category()), std::move(message)};
}

struct FileDescriptor {
  int value = -1;
  FileDescriptor() = default;
  explicit FileDescriptor(int fd) : value(fd) {}
  FileDescriptor(FileDescriptor &&other) noexcept
      : value(std::exchange(other.value, -1)) {}
  FileDescriptor &operator=(FileDescriptor &&other) noexcept {
    if (value != -1)
      ::close(value);
    value = std::exchange(other.value, -1);
    return *this;
  }
  ~FileDescriptor() {
    if (value != -1)
      ::close(value);
  }
  FileDescriptor(const FileDescriptor &) = delete;
  FileDescriptor &operator=(const FileDescriptor &) = delete;
};

// spdlog's standard file helpers abort on I/O errors with NO_EXCEPTIONS.
// This sink instead owns checked POSIX descriptors and disables itself on
// error.
class CheckedFileSink final : public spdlog::sinks::base_sink<std::mutex> {
public:
  CheckedFileSink(FileDescriptor file, std::filesystem::path path,
                  std::size_t max_bytes, std::size_t count)
      : file_(std::move(file)), path_(std::move(path)), max_bytes_(max_bytes),
        count_(count) {
    formatter_ = std::make_unique<spdlog::pattern_formatter>(
        "[%Y-%m-%dT%H:%M:%S.%eZ] [%l] [%n] [thread %t] %v",
        spdlog::pattern_time_type::utc);
  }
  void close() {
    std::lock_guard lock(mutex_);
    file_ = FileDescriptor{};
  }

protected:
  void sink_it_(const spdlog::details::log_msg &message) override {
    // base_sink serializes this path with flush/close. After disabling the
    // descriptor, queued messages can still drain without retrying failed I/O.
    if (file_.value == -1)
      return;
    spdlog::memory_buf_t buffer;
    formatter_->format(message, buffer);
    if (size_ && (size_ >= max_bytes_ || buffer.size() > max_bytes_ - size_)) {
      if (!rotate())
        return;
    }
    std::size_t written = 0;
    // POSIX writes may be short or interrupted; count only bytes accepted by
    // the file, so a partially written record never advances rotation size.
    while (written < buffer.size()) {
      const auto n = ::write(file_.value, buffer.data() + written,
                             buffer.size() - written);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0) {
        disable("write", n == 0 ? EIO : errno);
        return;
      }
      written += static_cast<std::size_t>(n);
    }
    size_ += written;
  }
  void flush_() override {
    // Writes are unbuffered; make the final session contents durable too.
    if (file_.value != -1) {
      int status;
      do {
        status = ::fsync(file_.value);
      } while (status && errno == EINTR);
      if (status)
        disable("flush", errno);
    }
  }

private:
  std::filesystem::path rotated(std::size_t index) const {
    return index ? std::filesystem::path(path_.string() + "." +
                                         std::to_string(index))
                 : path_;
  }
  bool rotate() {
    // Move older files first to avoid overwriting the next source. The count
    // includes the active file; count == 1 therefore keeps no rotated copies.
    file_ = FileDescriptor{};
    std::error_code error;
    std::filesystem::remove(rotated(count_ - 1), error);
    if (error) {
      disable("rotate/remove", error.value());
      return false;
    }
    for (std::size_t i = count_ - 1; i > 0; --i) {
      const auto source = rotated(i - 1);
      const bool exists = std::filesystem::exists(source, error);
      if (error) {
        disable("rotate/stat", error.value());
        return false;
      }
      if (exists) {
        std::filesystem::rename(source, rotated(i), error);
        if (error) {
          disable("rotate/rename", error.value());
          return false;
        }
      }
    }
    file_ = FileDescriptor(
        ::open(path_.c_str(),
               O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file_.value == -1) {
      disable("rotate/open", errno);
      return false;
    }
    size_ = 0;
    return true;
  }
  void disable(const char *operation, int code) {
    if (!reported_) {
      reported_ = true;
      std::fprintf(
          stderr, "logging: %s failed for %s: %s; file logging disabled\n",
          operation, path_.c_str(),
          std::error_code(code, std::generic_category()).message().c_str());
    }
    file_ = FileDescriptor{};
  }
  FileDescriptor file_;
  std::filesystem::path path_;
  std::size_t size_ = 0, max_bytes_, count_;
  bool reported_ = false;
};

struct Session {
  // submission guards both producer admission and pool destruction. Taking a
  // shared Session reference alone does not permit enqueueing after shutdown.
  std::mutex submission;
  bool stopped = false;
  LogLevel level;
  FileDescriptor session_lock;
  std::shared_ptr<CheckedFileSink> sink;
  std::shared_ptr<spdlog::details::thread_pool> pool;
  std::map<std::string, std::shared_ptr<spdlog::async_logger>, std::less<>>
      loggers;
};
std::mutex active_mutex;
std::shared_ptr<Session> active_session;

std::shared_ptr<Session> active() {
  // Release the registry lock before taking submission. A concurrent shutdown
  // may leave this reference alive, but its stopped flag rejects new records.
  std::lock_guard lock(active_mutex);
  return active_session;
}

bool valid_tool(std::string_view name) {
  return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_';
  });
}

std::string session_name() {
  const auto now = std::chrono::system_clock::now();
  const auto seconds = std::chrono::floor<std::chrono::seconds>(now);
  const auto fraction =
      std::chrono::duration_cast<std::chrono::nanoseconds>(now - seconds)
          .count();
  const auto value = std::chrono::system_clock::to_time_t(seconds);
  std::tm utc{};
  ::gmtime_r(&value, &utc);
  char time[32];
  std::strftime(time, sizeof(time), "%Y%m%dT%H%M%S", &utc);
  return fmt::format("reemotion-{}.{:09}Z-{}", time, fraction, ::getpid());
}

bool managed_name(std::string_view name) {
  constexpr std::string_view prefix = "reemotion-";
  if (!name.starts_with(prefix))
    return false;
  name.remove_prefix(prefix.size());
  // YYYYMMDDTHHMMSS.nnnnnnnnnZ-pid; reject arbitrary directories.
  if (name.size() < 28 || name[8] != 'T' || name[15] != '.' ||
      name[25] != 'Z' || name[26] != '-')
    return false;
  for (std::size_t i = 0; i < name.size(); ++i)
    if (i != 8 && i != 15 && i != 25 && i != 26 &&
        (name[i] < '0' || name[i] > '9'))
      return false;
  return true;
}

Result<void> clean_sessions(const std::filesystem::path &root,
                            std::size_t keep) {
  struct Candidate {
    std::filesystem::path path;
    FileDescriptor lock;
  };
  std::vector<Candidate> ended;
  std::error_code error;
  std::filesystem::directory_iterator it(root, error), end;
  if (error)
    return failure(Error{error, "Cannot inspect the log directory"});
  for (; it != end; it.increment(error)) {
    if (error)
      break;
    if (!managed_name(it->path().filename().string()))
      continue;
    auto status = it->symlink_status(error);
    if (error)
      break;
    if (!std::filesystem::is_directory(status))
      continue;
    FileDescriptor fd(::open((it->path() / "session.lock").c_str(),
                             O_RDWR | O_CLOEXEC | O_NOFOLLOW));
    if (fd.value == -1)
      continue; // Not one of our complete session creations.
    // PID checks cannot distinguish reused PIDs. The descriptor lock is the
    // session's live ownership marker and is automatically released after a
    // crash.
    if (::flock(fd.value, LOCK_EX | LOCK_NB)) {
      if (errno == EWOULDBLOCK || errno == EAGAIN)
        continue;
      return failure(io_error("Cannot lock a previous log session"));
    }
    ended.push_back({it->path(), std::move(fd)});
  }
  if (error)
    return failure(Error{error, "Cannot enumerate previous log sessions"});
  std::sort(ended.begin(), ended.end(),
            [](const auto &a, const auto &b) { return a.path > b.path; });
  // Fixed-width UTC names sort by recorded start time. Keep all candidate
  // locks until deletion finishes; active sessions never consume this quota.
  for (std::size_t i = keep; i < ended.size(); ++i) {
    std::filesystem::remove_all(ended[i].path, error);
    if (error)
      return failure(Error{error, "Cannot remove an expired log session"});
  }
  return {};
}
} // namespace

struct LoggerManager::Impl {
  std::shared_ptr<Session> session;
  std::filesystem::path directory, file;
  std::unique_ptr<CrashDiagnostics> crash;
};

LoggerManager::LoggerManager(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
LoggerManager::~LoggerManager() { shutdown(); }

Result<std::unique_ptr<LoggerManager>>
LoggerManager::create(const LoggerOptions &options) {
  // Serialize process initialization; the filesystem lock serializes other
  // processes.
  std::lock_guard active_lock(active_mutex);
  if (active_session)
    return failure(io_error("A LoggerManager is already active", EBUSY));
  if (!valid_tool(options.tool_name) || options.directory.empty() ||
      !options.queue_capacity || !options.max_file_bytes ||
      !options.files_per_session ||
      static_cast<unsigned>(options.level) >
          static_cast<unsigned>(LogLevel::off))
    return failure(io_error("Invalid LoggerOptions", EINVAL));
  std::error_code error;
  const auto root = std::filesystem::absolute(options.directory, error);
  if (error)
    return failure(Error{error, "Cannot resolve the log directory"});
  std::filesystem::create_directories(root, error);
  if (error)
    return failure(Error{error, "Cannot create the log directory"});
  FileDescriptor cleanup_lock(::open((root / ".reemotion-cleanup.lock").c_str(),
                                     O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW,
                                     0600));
  if (cleanup_lock.value == -1)
    return failure(io_error("Cannot open the log cleanup lock"));
  if (::flock(cleanup_lock.value, LOCK_EX))
    return failure(io_error("Cannot acquire the log cleanup lock"));
  // Run retention while holding the root lock, before publishing this new
  // session. Rotation later touches only its files and never scans other runs.
  auto cleaned = clean_sessions(root, options.retained_sessions);
  if (!cleaned)
    return failure(std::move(cleaned).take_error());
  auto impl = std::make_unique<Impl>();
  // The root lock spans cleanup and creation, preventing another process from
  // observing our new directory before its live-session lock is acquired.
  bool created = false;
  for (unsigned retry = 0; retry < 10 && !created; ++retry) {
    impl->directory = root / session_name();
    created = std::filesystem::create_directory(impl->directory, error);
    if (error)
      return failure(Error{error, "Cannot create the log session directory"});
  }
  if (!created)
    return failure(io_error("Cannot allocate a unique log session", EEXIST));
  auto session = std::make_shared<Session>();
  session->level = options.level;
  session->session_lock = FileDescriptor(
      ::open((impl->directory / "session.lock").c_str(),
             O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (session->session_lock.value == -1 ||
      ::flock(session->session_lock.value, LOCK_EX | LOCK_NB))
    return failure(io_error("Cannot lock the new log session"));
  impl->file = impl->directory / (options.tool_name + ".log");
  FileDescriptor file(
      ::open(impl->file.c_str(),
             O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (file.value == -1)
    return failure(io_error("Cannot create the log file"));
  session->sink = std::make_shared<CheckedFileSink>(std::move(file), impl->file,
                                                    options.max_file_bytes,
                                                    options.files_per_session);
  auto crash = CrashDiagnostics::create(impl->directory / "crash.txt");
  if (!crash)
    return failure(std::move(crash).take_error());
  impl->crash = std::move(*crash);
  session->pool =
      std::make_shared<spdlog::details::thread_pool>(options.queue_capacity, 1);
  impl->session = session;
  // Publish only after the checked sink and private writer are ready. Earlier
  // failures leave library logging silent and release descriptors through RAII.
  active_session = std::move(session);
  return std::unique_ptr<LoggerManager>(new LoggerManager(std::move(impl)));
}

void LoggerManager::set_level(LogLevel level) {
  auto session = impl_->session;
  if (!session ||
      static_cast<unsigned>(level) > static_cast<unsigned>(LogLevel::off))
    return;
  std::lock_guard lock(session->submission);
  session->level = level;
}
const std::filesystem::path &LoggerManager::session_path() const noexcept {
  return impl_->directory;
}
const std::filesystem::path &LoggerManager::file_path() const noexcept {
  return impl_->file;
}

void LoggerManager::shutdown() noexcept {
  auto session = impl_->session;
  if (!session)
    return;
  {
    std::lock_guard lock(active_mutex);
    if (active_session == session)
      active_session.reset();
  }
  {
    std::lock_guard lock(session->submission);
    if (session->stopped)
      return;
    session->stopped = true;
    // No producer can enqueue after this point. async flush alone is not a
    // barrier.
    const auto overruns = session->pool->overrun_counter();
    session->loggers.clear();
    session->pool.reset(); // Destructor enqueues termination after queued work
                           // and joins.
    const auto summary_level = overruns ? LogLevel::warn : LogLevel::info;
    // With the writer joined, emit the summary synchronously: it cannot itself
    // evict a record from the full queue or race with a remaining producer.
    if (session->level <= summary_level) {
      const auto summary =
          fmt::format("Logging stopped; dropped_messages={}", overruns);
      session->sink->log(spdlog::details::log_msg(
          "logging", static_cast<spdlog::level::level_enum>(summary_level),
          summary));
    }
    session->sink->flush();
    session->sink->close();
    impl_->crash.reset();
    // Release the session lock after closing its files, so startup retention
    // cannot remove a directory whose writer is still using it.
    session->session_lock = FileDescriptor{};
  }
  impl_->session.reset();
}

Result<LogLevel> parse_log_level(std::string_view value) {
  constexpr std::string_view names[]{"trace", "debug",    "info", "warn",
                                     "error", "critical", "off"};
  for (unsigned i = 0; i < std::size(names); ++i)
    if (value == names[i])
      return static_cast<LogLevel>(i);
  return failure(io_error("Unknown log level: " + std::string(value), EINVAL));
}
bool log_enabled(LogLevel level) {
  // This is an argument-construction hint, not producer admission. write_log
  // rechecks the level/stopped state in case configuration changes meanwhile.
  auto session = active();
  if (!session)
    return false;
  std::lock_guard lock(session->submission);
  return !session->stopped && level >= session->level && level < LogLevel::off;
}
void write_log(LogLevel level, std::string_view component,
               std::string_view message) {
  auto session = active();
  if (!session)
    return;
  std::lock_guard lock(session->submission);
  if (session->stopped || level < session->level || level >= LogLevel::off)
    return;
  auto it = session->loggers.find(component);
  if (it == session->loggers.end()) {
    // Component names select logger labels, not separate sinks or queues. The
    // manager filters levels before enqueueing; each spdlog logger accepts all.
    auto logger = std::make_shared<spdlog::async_logger>(
        std::string(component), session->sink, session->pool,
        spdlog::async_overflow_policy::overrun_oldest);
    logger->set_level(spdlog::level::trace);
    it = session->loggers.emplace(std::string(component), std::move(logger))
             .first;
  }
  it->second->log(static_cast<spdlog::level::level_enum>(level),
                  spdlog::string_view_t(message.data(), message.size()));
}
} // namespace reemotion::support
