#include "reemotion/runtime/host_filesystem.hpp"
#include <cerrno>
#include <climits>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>

namespace reemotion::runtime {
namespace {
bool disc_path(std::string_view path) {
  if (path.find(':') == path.npos)
    return false;
  std::string device(path.substr(0, path.find(':')));
  for (auto &c : device)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return device == "cdrom" || device == "cdrom0";
}
// PS2SDK's errno values match these common POSIX errors. Unknown host errors
// collapse to guest EIO instead of exporting a platform-specific number.
std::int32_t error(int value = errno) {
  switch (value) {
  case EPERM:
    return -1;
  case ENOENT:
    return -2;
  case EIO:
    return -5;
  case EBADF:
    return -9;
  case EACCES:
    return -13;
  case EEXIST:
    return -17;
  case ENODEV:
    return -19;
  case ENOTDIR:
    return -20;
  case EISDIR:
    return -21;
  case EINVAL:
    return -22;
  case EMFILE:
    return -24;
  case ENOSPC:
    return -28;
  case ENAMETOOLONG:
    return -36;
  case ENOTEMPTY:
    return -39;
  case ELOOP:
    return -13;
  case EROFS:
    return -30;
  default:
    return -5;
  }
}
void put(std::span<std::byte> out, unsigned offset, std::uint32_t word) {
  for (unsigned n = 0; n < 4; ++n)
    out[offset + n] = std::byte(word >> (8 * n));
}
std::vector<std::byte> encode_stat(const struct stat &s, bool extended) {
  std::vector<std::byte> bytes(extended ? 64 : 40);
  const auto type = S_ISDIR(s.st_mode) ? (extended ? 0x1000 : 0x20)
                                       : (extended ? 0x2000 : 0x10);
  put(bytes, 0, type | (extended ? s.st_mode & 0777 : 7));
  put(bytes, 8, static_cast<std::uint64_t>(s.st_size));
  put(bytes, 36, static_cast<std::uint64_t>(s.st_size) >> 32);
  return bytes;
}
} // namespace
struct HostFileSystem::Impl {
  struct Handle {
    int fd;
    DIR *directory{};
    std::optional<support::IsoEntry> iso;
    std::uint64_t position{};
  };
  std::shared_ptr<const support::IsoImage> disc;
  int root = -1, root_error = ENOENT;
  std::map<int, Handle> handles;
  struct Parent {
    int fd = -1;
    std::string leaf;
    ~Parent() {
      if (fd >= 0)
        ::close(fd);
    }
    Parent(int fd, std::string leaf) : fd(fd), leaf(std::move(leaf)) {}
    Parent(Parent &&p) noexcept
        : fd(std::exchange(p.fd, -1)), leaf(std::move(p.leaf)) {}
    Parent(const Parent &) = delete;
  };
  Result<Parent> parent(std::string_view path) {
    if (path.starts_with("host:"))
      path.remove_prefix(5);
    else if (path.starts_with("host0:"))
      path.remove_prefix(6);
    else
      return failure(Error{std::error_code(ENODEV, std::generic_category()),
                           "Unknown file device"});
    while (path.starts_with('/'))
      path.remove_prefix(1);
    if (path.find('\0') != std::string_view::npos || path.size() > 4096)
      return failure(Error{std::error_code(EINVAL, std::generic_category()),
                           "Invalid host path"});
    if (root < 0)
      return failure(Error{std::error_code(root_error, std::generic_category()),
                           "Host root is unavailable"});
    int current = ::fcntl(root, F_DUPFD_CLOEXEC, 0);
    if (current < 0)
      return failure(Error{std::error_code(errno, std::generic_category()),
                           "Cannot borrow host root"});
    Parent result(current, ".");
    std::vector<std::string> components;
    while (!path.empty()) {
      const auto slash = path.find('/');
      const auto part = path.substr(0, slash);
      if (part == ".." || part.find(':') != std::string_view::npos ||
          part.find('\\') != std::string_view::npos)
        return failure(Error{std::error_code(EACCES, std::generic_category()),
                             "Host path escapes configured root"});
      if (!part.empty() && part != ".")
        components.emplace_back(part);
      if (slash == std::string_view::npos)
        break;
      path.remove_prefix(slash + 1);
    }
    for (unsigned n = 0; n + 1 < components.size(); ++n) {
      const auto next =
          ::openat(result.fd, components[n].c_str(),
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (next < 0)
        return failure(Error{std::error_code(errno, std::generic_category()),
                             "Cannot open host path component"});
      ::close(result.fd);
      result.fd = next;
    }
    if (!components.empty())
      result.leaf = components.back();
    return result;
  }
  int handle(int fd, DIR *directory = nullptr) {
    for (int n = 3; n < 1024; ++n)
      if (!handles.contains(n)) {
        handles.emplace(n, Handle{fd, directory, {}, 0});
        return n;
      }
    if (directory)
      ::closedir(directory);
    else
      ::close(fd);
    return -24;
  }
};
HostFileSystem::HostFileSystem(const std::filesystem::path &root,
                               std::shared_ptr<const support::IsoImage> disc)
    : impl_(std::make_unique<Impl>()) {
  impl_->disc = std::move(disc);
  impl_->root =
      ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (impl_->root < 0)
    impl_->root_error = errno;
}
HostFileSystem::~HostFileSystem() {
  reset();
  if (impl_->root >= 0)
    ::close(impl_->root);
}
void HostFileSystem::reset() {
  for (auto &[id, h] : impl_->handles)
    if (h.directory)
      ::closedir(h.directory);
    else if (h.fd >= 0)
      ::close(h.fd);
  impl_->handles.clear();
}
std::int32_t HostFileSystem::open(std::string_view path, std::uint32_t flags,
                                  std::uint32_t mode) {
  if ((flags & ~0x0f03u) || !(flags & 3))
    return -22;
  if (disc_path(path)) {
    if (!impl_->disc)
      return -19;
    if (flags != 1)
      return -30;
    auto entry = impl_->disc->find(path);
    if (!entry)
      return error(entry.error().code.value());
    if (entry->directory)
      return -21;
    for (int id = 3; id < 1024; ++id)
      if (!impl_->handles.contains(id)) {
        impl_->handles.emplace(id,
                               Impl::Handle{-1, nullptr, std::move(*entry), 0});
        return id;
      }
    return -24;
  }
  int host = (flags & 3) == 1 ? O_RDONLY : (flags & 3) == 2 ? O_WRONLY : O_RDWR;
  if (flags & 0x100)
    host |= O_APPEND;
  if (flags & 0x200)
    host |= O_CREAT;
  if (flags & 0x400)
    host |= O_TRUNC;
  if (flags & 0x800)
    host |= O_EXCL;
  auto parent = impl_->parent(path);
  if (!parent)
    return error(parent.error().code.value());
  int fd = ::openat(parent->fd, parent->leaf.c_str(),
                    host | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, mode & 0777);
  if (fd < 0)
    return error();
  struct stat s{};
  if (::fstat(fd, &s) || !S_ISREG(s.st_mode)) {
    ::close(fd);
    return -21;
  }
  return impl_->handle(fd);
}
std::int32_t HostFileSystem::close(std::int32_t id) {
  auto it = impl_->handles.find(id);
  if (it == impl_->handles.end())
    return -9;
  auto h = it->second;
  impl_->handles.erase(it);
  if (h.iso)
    return 0;
  return (h.directory ? ::closedir(h.directory) : ::close(h.fd)) ? error() : 0;
}
HostFileRead HostFileSystem::read(std::int32_t id, std::uint32_t size) {
  auto it = impl_->handles.find(id);
  if (it == impl_->handles.end() || it->second.directory)
    return {-9, {}};
  if (size > 1024 * 1024)
    return {-22, {}};
  if (auto &h = it->second; h.iso) {
    auto bytes = impl_->disc->read_file(*h.iso, h.position, size);
    if (!bytes)
      return {error(bytes.error().code.value()), {}};
    h.position += bytes->size();
    return {static_cast<std::int32_t>(bytes->size()), std::move(*bytes)};
  }
  std::vector<std::byte> bytes(size);
  ssize_t result;
  do
    result = ::read(it->second.fd, bytes.data(), size);
  while (result < 0 && errno == EINTR);
  if (result < 0)
    return {error(), {}};
  bytes.resize(result);
  return {static_cast<std::int32_t>(result), std::move(bytes)};
}
std::int32_t HostFileSystem::write(std::int32_t id,
                                   std::span<const std::byte> bytes) {
  auto it = impl_->handles.find(id);
  if (it == impl_->handles.end() || it->second.directory)
    return -9;
  if (it->second.iso)
    return -30;
  if (bytes.size() > 1024 * 1024)
    return -22;
  ssize_t result;
  do
    result = ::write(it->second.fd, bytes.data(), bytes.size());
  while (result < 0 && errno == EINTR);
  return result < 0 ? error() : static_cast<std::int32_t>(result);
}
std::int64_t HostFileSystem::seek(std::int32_t id, std::int64_t offset,
                                  std::uint32_t mode) {
  auto it = impl_->handles.find(id);
  if (it == impl_->handles.end() || it->second.directory)
    return -9;
  if (mode > 2)
    return -22;
  if (auto &h = it->second; h.iso) {
    const auto base = mode == 0 ? 0 : mode == 1 ? h.position : h.iso->size;
    if (base > INT64_MAX ||
        (offset > 0 && base > std::uint64_t(INT64_MAX - offset)) ||
        (offset < 0 && std::uint64_t(-(offset + 1)) + 1 > base))
      return -22;
    h.position = static_cast<std::int64_t>(base) + offset;
    return h.position;
  }
  auto result = ::lseek(it->second.fd, offset,
                        mode == 0   ? SEEK_SET
                        : mode == 1 ? SEEK_CUR
                                    : SEEK_END);
  return result < 0 ? error() : result;
}
std::int32_t HostFileSystem::mkdir(std::string_view path, std::uint32_t mode) {
  if (disc_path(path))
    return impl_->disc ? -30 : -19;
  auto parent = impl_->parent(path);
  if (!parent)
    return error(parent.error().code.value());
  return ::mkdirat(parent->fd, parent->leaf.c_str(), mode & 0777) ? error() : 0;
}
std::int32_t HostFileSystem::remove(std::string_view path, bool directory) {
  if (disc_path(path))
    return impl_->disc ? -30 : -19;
  auto parent = impl_->parent(path);
  if (!parent)
    return error(parent.error().code.value());
  return ::unlinkat(parent->fd, parent->leaf.c_str(),
                    directory ? AT_REMOVEDIR : 0)
             ? error()
             : 0;
}
HostFileRead HostFileSystem::stat(std::string_view path, bool extended) {
  if (disc_path(path)) {
    if (!impl_->disc)
      return {-19, {}};
    auto entry = impl_->disc->find(path);
    if (!entry)
      return {error(entry.error().code.value()), {}};
    struct stat s{};
    s.st_mode = (entry->directory ? S_IFDIR : S_IFREG) | 0444;
    s.st_size = entry->size;
    return {0, encode_stat(s, extended)};
  }
  auto parent = impl_->parent(path);
  if (!parent)
    return {error(parent.error().code.value()), {}};
  struct stat s{};
  if (::fstatat(parent->fd, parent->leaf.c_str(), &s, AT_SYMLINK_NOFOLLOW))
    return {error(), {}};
  if (S_ISLNK(s.st_mode))
    return {-13, {}};
  return {0, encode_stat(s, extended)};
}
std::int32_t HostFileSystem::dopen(std::string_view path) {
  if (disc_path(path))
    return impl_->disc ? -95 : -19;
  auto parent = impl_->parent(path);
  if (!parent)
    return error(parent.error().code.value());
  auto fd = ::openat(parent->fd, parent->leaf.c_str(),
                     O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return error();
  auto *directory = ::fdopendir(fd);
  if (!directory) {
    const auto e = error();
    ::close(fd);
    return e;
  }
  return impl_->handle(fd, directory);
}
HostFileRead HostFileSystem::dread(std::int32_t id, bool extended) {
  auto it = impl_->handles.find(id);
  if (it == impl_->handles.end() || !it->second.directory)
    return {-9, {}};
  for (;;) {
    errno = 0;
    auto *entry = ::readdir(it->second.directory);
    if (!entry)
      return {errno ? error() : 0, {}};
    if (!std::strcmp(entry->d_name, ".") || !std::strcmp(entry->d_name, ".."))
      continue;
    struct stat s{};
    if (::fstatat(it->second.fd, entry->d_name, &s, AT_SYMLINK_NOFOLLOW))
      return {error(), {}};
    if (S_ISLNK(s.st_mode))
      continue;
    auto bytes = encode_stat(s, extended);
    auto start = bytes.size();
    bytes.resize(start + 256 + 4);
    std::memcpy(bytes.data() + start, entry->d_name,
                std::min<std::size_t>(255, std::strlen(entry->d_name)));
    return {1, std::move(bytes)};
  }
}
} // namespace reemotion::runtime
