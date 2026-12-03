#include "reemotion/support/iso_image.hpp"
#include "ISO9660.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace reemotion::support {
namespace {
Error error(std::errc code, std::string message) {
  return {std::make_error_code(code), std::move(message)};
}
Result<std::string> canonical(std::string_view path) {
  if (path.empty() || path.size() > 4096 || path.find('\0') != path.npos)
    return failure(error(std::errc::invalid_argument, "Invalid ISO path"));
  std::string name(path);
  for (auto &c : name) {
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
    if (c == '\\')
      c = '/';
  }
  if (name.starts_with("CDROM0:"))
    name.erase(0, 7);
  else if (name.starts_with("CDROM:"))
    name.erase(0, 6);
  if (name.empty() || name.front() != '/')
    name.insert(name.begin(), '/');
  if (name == "/")
    return name;
  for (std::size_t p = 1; p < name.size();) {
    const auto end = name.find('/', p);
    const auto part =
        std::string_view(name).substr(p, end == name.npos ? end : end - p);
    if (part.empty() || part == "." || part == ".." ||
        std::any_of(part.begin(), part.end(), [](unsigned char c) {
          return c < 32 || c > 126 || c == ':';
        }))
      return failure(
          error(std::errc::invalid_argument, "Invalid ISO component"));
    if (end == name.npos)
      break;
    p = end + 1;
    if (p == name.size())
      return failure(error(std::errc::invalid_argument, "Empty ISO component"));
  }
  return name;
}
class Blocks final : public ISO9660::CBlockProvider {
public:
  int fd = -1;
  std::uint32_t count{}, budget{};
  ~Blocks() override {
    if (fd >= 0)
      ::close(fd);
  }
  void read(std::uint64_t offset, std::span<std::byte> bytes) const {
    const auto end = std::uint64_t(count) * BLOCKSIZE;
    if (offset > end || bytes.size() > end - offset)
      throw std::runtime_error("ISO read exceeds media");
    std::size_t done = 0;
    while (done < bytes.size()) {
      const auto n =
          ::pread(fd, bytes.data() + done, bytes.size() - done, offset + done);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        throw std::runtime_error("Short or failed ISO read");
      done += n;
    }
  }
  void ReadBlock(uint32 lsn, void *out) override {
    if (!budget)
      throw std::runtime_error("ISO metadata read budget exceeded");
    --budget;
    read(std::uint64_t(lsn) * BLOCKSIZE,
         {static_cast<std::byte *>(out), BLOCKSIZE});
  }
  void ReadMediaBlock(uint32 lsn, void *out) override { ReadBlock(lsn, out); }
  uint32 GetBlockCount() override { return count; }
  uint32 GetMediaBlockSize() const override { return BLOCKSIZE; }
};
} // namespace
struct IsoImage::Impl {
  std::shared_ptr<Blocks> blocks;
  std::unique_ptr<CISO9660> filesystem;
  IsoEntry root;
};
IsoImage::IsoImage(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
IsoImage::~IsoImage() = default;
Result<std::shared_ptr<const IsoImage>>
IsoImage::open(const std::filesystem::path &path) {
  if (path.empty() || path.native().find('\0') != std::string::npos)
    return failure(error(std::errc::invalid_argument, "Invalid ISO filename"));
  try {
    auto impl = std::make_unique<Impl>();
    impl->blocks = std::make_shared<Blocks>();
    auto &blocks = *impl->blocks;
    blocks.fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (blocks.fd < 0)
      return failure(Error{std::error_code(errno, std::generic_category()),
                           "Cannot open ISO"});
    struct stat st{};
    if (::fstat(blocks.fd, &st) || !S_ISREG(st.st_mode) ||
        st.st_size < 17 * 2048 || st.st_size % 2048 ||
        std::uint64_t(st.st_size) / 2048 > UINT32_MAX)
      return failure(error(std::errc::invalid_argument,
                           "Requires a regular 2048-byte-sector ISO"));
    blocks.count = st.st_size / 2048;
    blocks.budget = 16384;
    impl->filesystem = std::make_unique<CISO9660>(impl->blocks);
    blocks.count = impl->filesystem->GetVolumeBlockCount();
    impl->root = {impl->filesystem->GetRootPosition(),
                  impl->filesystem->GetRootSize(), true, "/"};
    return std::shared_ptr<const IsoImage>(new IsoImage(std::move(impl)));
  } catch (const std::exception &e) {
    return failure(error(std::errc::io_error, e.what()));
  }
}
Result<IsoEntry> IsoImage::find(std::string_view path) const {
  auto name = canonical(path);
  if (!name)
    return failure(name.error());
  try {
    if (*name == "/")
      return impl_->root;
    impl_->blocks->budget = 16384;
    ISO9660::CDirectoryRecord record;
    bool found = impl_->filesystem->GetFileRecord(&record, name->c_str());
    if (!found && name->find(';') == name->npos) {
      *name += ";1";
      found = impl_->filesystem->GetFileRecord(&record, name->c_str());
    }
    if (!found)
      return failure(
          error(std::errc::no_such_file_or_directory, "ISO entry not found"));
    IsoEntry entry{record.GetPosition(), record.GetDataLength(),
                   record.IsDirectory(), record.GetName()};
    if (std::uint64_t(entry.lsn) * 2048 + entry.size >
        std::uint64_t(sectors()) * 2048)
      return failure(
          error(std::errc::io_error, "ISO entry extent exceeds volume"));
    return entry;
  } catch (const std::exception &e) {
    return failure(error(std::errc::io_error, e.what()));
  }
}
Result<std::vector<std::byte>>
IsoImage::read_sectors(std::uint32_t lsn, std::uint32_t count) const {
  if (count > 512 || lsn > sectors() || count > sectors() - lsn)
    return failure(error(std::errc::invalid_argument,
                         "ISO sector read exceeds extent or budget"));
  try {
    std::vector<std::byte> bytes(count * 2048);
    impl_->blocks->read(std::uint64_t(lsn) * 2048, bytes);
    return bytes;
  } catch (const std::exception &e) {
    return failure(error(std::errc::io_error, e.what()));
  }
}
Result<std::vector<IsoEntry>> IsoImage::list(std::string_view directory) const {
  auto name = canonical(directory);
  if (!name)
    return failure(name.error());
  try {
    impl_->blocks->budget = 16384;
    std::vector<IsoEntry> result;
    for (const auto &record :
         impl_->filesystem->GetDirectoryRecords(name->c_str())) {
      const auto *text = record.GetName();
      if (!*text || (text[0] == 1 && !text[1]))
        continue;
      IsoEntry entry{record.GetPosition(), record.GetDataLength(),
                     record.IsDirectory(), text};
      if (std::uint64_t(entry.lsn) * 2048 + entry.size >
          std::uint64_t(sectors()) * 2048)
        return failure(
            error(std::errc::io_error, "ISO directory extent exceeds volume"));
      if (entry.name.find_first_of("/\\:") != std::string::npos)
        return failure(error(std::errc::invalid_argument,
                             "ISO identifier contains a separator"));
      result.push_back(std::move(entry));
    }
    return result;
  } catch (const std::exception &e) {
    return failure(error(std::errc::io_error, e.what()));
  }
}
Result<std::vector<std::byte>> IsoImage::read_file(const IsoEntry &entry,
                                                   std::uint64_t offset,
                                                   std::uint32_t count) const {
  if (entry.directory || count > (1U << 20))
    return failure(error(std::errc::invalid_argument, "Invalid ISO file read"));
  try {
    count = offset >= entry.size
                ? 0
                : std::min<std::uint64_t>(count, entry.size - offset);
    std::vector<std::byte> bytes(count);
    if (count)
      impl_->blocks->read(std::uint64_t(entry.lsn) * 2048 + offset, bytes);
    return bytes;
  } catch (const std::exception &e) {
    return failure(error(std::errc::io_error, e.what()));
  }
}
std::uint32_t IsoImage::sectors() const noexcept {
  return impl_->blocks->count;
}
} // namespace reemotion::support
