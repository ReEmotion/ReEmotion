#include "reemotion/support/file_io.hpp"
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <sys/file.h>
#include <unistd.h>
#include <utility>
namespace reemotion::support::file_io {
DirectoryLock::DirectoryLock(DirectoryLock &&other) noexcept
    : fd_(std::exchange(other.fd_, -1)) {}
DirectoryLock::~DirectoryLock() {
  if (fd_ >= 0)
    ::close(fd_);
}
Result<DirectoryLock>
DirectoryLock::acquire(const std::filesystem::path &path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0)
    return failure(Error{std::error_code(errno, std::generic_category()),
                         "Cannot open EE capture directory"});
  int status;
  do {
    status = ::flock(fd, LOCK_EX);
  } while (status < 0 && errno == EINTR);
  if (status < 0) {
    const auto error = errno;
    ::close(fd);
    return failure(Error{std::error_code(error, std::generic_category()),
                         "Cannot lock EE capture directory"});
  }
  return DirectoryLock(fd);
}
bool aliases(const std::filesystem::path &a, const std::filesystem::path &b) {
  // Existing hard links require identity comparison; canonical paths also
  // catch a not-yet-created output reached through equivalent directory names.
  std::error_code e;
  if (std::filesystem::equivalent(a, b, e) && !e)
    return true;
  e.clear();
  auto left = std::filesystem::weakly_canonical(a, e);
  if (e)
    return false;
  auto right = std::filesystem::weakly_canonical(b, e);
  return !e && left == right;
}
Result<std::vector<std::byte>> read(const std::filesystem::path &path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f)
    return failure(Error{{}, "Cannot open input file"});
  const auto size = f.tellg();
  if (size < 0 || size > 256 * 1024 * 1024)
    return failure(Error{{}, "Invalid input size or 256 MiB limit exceeded"});
  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  f.seekg(0);
  if (!f.read(reinterpret_cast<char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size())))
    return failure(Error{{}, "Cannot read input file"});
  return bytes;
}
Result<void> publish(const std::filesystem::path &path,
                     std::span<const std::byte> bytes) {
  // A sibling temporary stays on the destination filesystem. Publish only by
  // rename after a complete write/close, so failure never exposes partial
  // output.
  auto pattern = path.string() + ".tmp-XXXXXX";
  std::vector<char> name(pattern.begin(), pattern.end());
  name.push_back(0);
  int fd = mkstemp(name.data());
  if (fd < 0)
    return failure(Error{std::error_code(errno, std::generic_category()),
                         "Cannot create output temporary file"});
  std::size_t done = 0;
  while (done < bytes.size()) {
    auto n = ::write(fd, bytes.data() + done, bytes.size() - done);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0) {
      auto e = errno;
      ::close(fd);
      ::unlink(name.data());
      return failure(Error{std::error_code(e, std::generic_category()),
                           "Cannot write output"});
    }
    done += static_cast<std::size_t>(n);
  }
  if (::close(fd) != 0) {
    auto e = errno;
    ::unlink(name.data());
    return failure(Error{std::error_code(e, std::generic_category()),
                         "Cannot close output"});
  }
  std::error_code e;
  std::filesystem::rename(name.data(), path, e);
  // Rename is a publication boundary, not a durability guarantee. On error,
  // remove only our temporary and leave the prior destination untouched.
  if (e) {
    ::unlink(name.data());
    return failure(Error{e, "Cannot publish output"});
  }
  return {};
}
} // namespace reemotion::support::file_io
