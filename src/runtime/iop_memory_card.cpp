#include "iop_memory_card.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace reemotion::runtime {
namespace {
bool transfer(int fd, std::span<std::byte> bytes, std::uint32_t at,
              bool write) {
  while (!bytes.empty()) {
    const auto n = write ? ::pwrite(fd, bytes.data(), bytes.size(), at)
                         : ::pread(fd, bytes.data(), bytes.size(), at);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;
    at += n;
    bytes = bytes.subspan(n);
  }
  return true;
}
} // namespace
struct IopMemoryCard::Image {
  int fd;
  explicit Image(int fd) : fd(fd) {}
  ~Image() { ::close(fd); }
};
Result<IopMemoryCard> IopMemoryCard::open(const std::filesystem::path &path) {
  // Open the existing directory without following the final symlink, then keep
  // every file operation descriptor-relative. Never truncate an existing card.
  int directory = ::open(path.parent_path().c_str(),
                         O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (directory < 0)
    return failure(Error{std::error_code(errno, std::generic_category()),
                         "Cannot open memory-card directory"});
  const auto leaf = path.filename().string();
  int fd = ::openat(directory, leaf.c_str(),
                    O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  const bool created = fd >= 0;
  if (fd < 0 && errno == EEXIST)
    fd = ::openat(directory, leaf.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
  auto fail = [&](const char *message) -> Result<IopMemoryCard> {
    const auto error = errno ? errno : EIO;
    if (fd >= 0)
      ::close(fd);
    if (created)
      ::unlinkat(directory, leaf.c_str(), 0);
    ::close(directory);
    return failure(
        Error{std::error_code(error, std::generic_category()), message});
  };
  if (fd < 0)
    return fail("Cannot open memory-card image");
  if (::flock(fd, LOCK_EX | LOCK_NB))
    return fail("Memory-card image is already in use");
  struct stat st{};
  if (::fstat(fd, &st) || !S_ISREG(st.st_mode))
    return fail("Memory-card image is not a regular file");
  if (created) {
    std::array<std::byte, page_bytes * 16> erased;
    erased.fill(std::byte{0xff});
    for (std::uint32_t at = 0; at < image_bytes; at += erased.size())
      if (!transfer(fd, erased, at, true))
        return fail("Cannot initialize memory-card image");
    if (::fdatasync(fd))
      return fail("Cannot persist new memory-card image");
  } else if (st.st_size != image_bytes) {
    errno = EINVAL;
    return fail("Memory-card image must be an 8MiB raw PS2 card with spare "
                "bytes (8650752 bytes)");
  }
  ::close(directory);
  IopMemoryCard result;
  result.image_ = std::make_shared<Image>(fd);
  return result;
}
std::uint32_t IopMemoryCard::exchange(std::span<const std::byte> in,
                                      std::span<std::byte> out, bool validate) {
  if (!image_ || in.size() < 2 || in[0] != std::byte{0x81})
    return 3;
  const auto byte = [&](unsigned i) {
    return std::to_integer<unsigned>(in[i]);
  };
  const auto cmd = byte(1);
  // This raw PS2 profile does not implement a PS1 sector interface. Return
  // nonresponse for legacy discovery rather than advertising an absent mode.
  if (cmd == 0x52 || cmd == 0x53 || cmd == 0x57 || cmd == 0x58) {
    std::fill(out.begin(), out.end(), std::byte{0xff});
    return 0;
  }
  // No guest effects until the command shape, checksum and bounds are valid.
  unsigned length{};
  switch (cmd) {
  case 0x11:
  case 0x12:
  case 0x81:
  case 0x82:
    length = 4;
    break;
  case 0x21:
  case 0x22:
  case 0x23:
    length = 9;
    break;
  case 0x26:
    length = 13;
    break;
  case 0x27:
  case 0x28:
  case 0xbf:
  case 0xf3:
  case 0xf7:
    length = 5;
    break;
  case 0x42:
  case 0x43:
    if (in.size() < 3)
      return 3;
    length = byte(2) + 6;
    if (!byte(2) || cursor_ > image_bytes || byte(2) > image_bytes - cursor_)
      return 3;
    break;
  default:
    return 3; // PS1 and cryptographic MagicGate are not emulated.
  }
  const unsigned input_needed = (cmd >= 0x21 && cmd <= 0x23) ? 7
                                : cmd == 0x27                ? 3
                                : cmd == 0x42                ? byte(2) + 4
                                : cmd == 0x43                ? 3
                                                             : 2;
  if (in.size() < input_needed || out.size() < length)
    return 3;
  std::uint32_t sector{};
  if (cmd >= 0x21 && cmd <= 0x23) {
    unsigned checksum{};
    for (unsigned i = 0; i < 4; ++i) {
      sector |= byte(2 + i) << (i * 8);
      checksum ^= byte(2 + i);
    }
    if (sector >= pages || checksum != byte(6))
      return 3;
  }
  unsigned checksum{};
  if (cmd == 0x42) {
    for (unsigned i = 0; i < byte(2); ++i)
      checksum ^= byte(3 + i);
    if (checksum != byte(3 + byte(2)))
      return 3;
  }
  if (cmd == 0x82 && (cursor_ >= image_bytes || (cursor_ / page_bytes) % 16))
    return 3;
  std::fill(out.begin(), out.end(), std::byte{});
  out[length - 2] = std::byte{0x2b};
  out[length - 1] = std::byte(terminator_);
  if (cmd >= 0x21 && cmd <= 0x23)
    cursor_ = sector * page_bytes;
  if (cmd == 0x26) {
    const std::array<unsigned, 8> spec{0, 2, 16, 0, 0, 64, 0, 0};
    out[2] = std::byte{0x2b};
    unsigned sum{};
    for (unsigned i = 0; i < spec.size(); ++i) {
      out[3 + i] = std::byte(spec[i]);
      sum ^= spec[i];
    }
    out[11] = std::byte(sum);
  } else if (cmd == 0x27) {
    terminator_ = byte(2);
    out[4] = std::byte(terminator_);
  } else if (cmd == 0x28) {
    out[2] = std::byte{0x2b};
    out[3] = out[4] = std::byte(terminator_);
  } else if (cmd == 0xf3) {
    terminator_ = 0x55;
    out[4] = std::byte(terminator_);
  } else if (cmd == 0x42 || cmd == 0x43) {
    const unsigned count = byte(2);
    out[2] = std::byte{};
    out[3] = std::byte{0x2b};
    std::array<std::byte, 255> data{};
    if (cmd == 0x42) {
      // NAND programming only clears bits; erase is a separate real command.
      if (!transfer(image_->fd, std::span(data).first(count), cursor_, false))
        return 4;
      for (unsigned i = 0; i < count; ++i)
        data[i] &= in[3 + i];
    }
    if ((!validate || cmd == 0x43) &&
        !transfer(image_->fd, std::span(data).first(count), cursor_,
                  cmd == 0x42))
      return 4;
    if (cmd == 0x43) {
      checksum = 0;
      for (unsigned i = 0; i < count; ++i) {
        out[4 + i] = data[i];
        checksum ^= std::to_integer<unsigned>(data[i]);
      }
    }
    out[4 + count] = std::byte(checksum);
    out[5 + count] = std::byte(terminator_);
    cursor_ += count;
  } else if (cmd == 0x82 && !validate) {
    std::array<std::byte, page_bytes * 16> erased;
    erased.fill(std::byte{0xff});
    if (!transfer(image_->fd, erased, cursor_, true))
      return 4;
  } else if (cmd == 0x81 && !validate) {
    if (::fdatasync(image_->fd))
      return 4;
  }
  return 0;
}
} // namespace reemotion::runtime
