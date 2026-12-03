#include "reemotion/support/binary_profiling.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <lz4.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace reemotion::profiling {
namespace {
std::mutex output_mutex;
BinarySession::Impl *output{};
// One atomic carries both the switch and its generation, so a rapid off/on
// cannot join two recording intervals or two dictionary streams accidentally.
std::atomic<std::uint64_t> capture_request{1};
Error error(int code, const char *text) {
  return {std::error_code(code, std::generic_category()), text};
}
void put(std::byte *p, std::uint64_t v, unsigned n) {
  for (unsigned i = 0; i < n; ++i)
    p[i] = std::byte(v >> (8 * i));
}
bool write_at(int fd, const std::byte *p, std::size_t n, std::uint64_t offset) {
  while (n) {
    auto done = ::pwrite(fd, p, n, offset);
    if (done < 0 && errno == EINTR)
      continue;
    if (done <= 0)
      return false;
    p += done;
    n -= done;
    offset += done;
  }
  return true;
}
} // namespace
struct BinarySession::Impl {
  int fd{-1}, failure{};
  BinaryOptions options;
  std::uint64_t written{}, dropped{}, offset{64};
  unsigned used{};
  bool full{};
  std::array<char, 64 * 1024> raw{}, encoded{};
  std::array<char, LZ4_COMPRESSBOUND(64 * 1024)> compressed{};
  LZ4_stream_t compression_state{};
  std::array<char, 64 * 1024> dictionary{};
  bool first{true};
  std::uint64_t generation{}, captures{};
  std::array<BinaryRecord, 32> configuration{};
  unsigned configurations{};
  bool remember(const BinaryRecord &r) {
    if (r.type != RecordType::configuration)
      return false;
    for (unsigned i = 0; i < configurations; ++i)
      if (configuration[i].kind == r.kind &&
          configuration[i].stream == r.stream) {
        configuration[i] = r;
        return true;
      }
    if (configurations < configuration.size())
      configuration[configurations++] = r;
    return true;
  }
  void append(const BinaryRecord &r) {
    auto *b = reinterpret_cast<std::byte *>(raw.data()) + used * 64;
    put(b, static_cast<unsigned>(r.type), 4);
    put(b + 4, r.kind, 2);
    put(b + 6, r.width, 2);
    put(b + 8, r.site, 4);
    put(b + 12, r.flags, 4);
    put(b + 16, r.stream, 8);
    put(b + 24, r.sequence, 8);
    put(b + 32, r.identity, 8);
    put(b + 40, r.value0, 8);
    put(b + 48, r.value1, 8);
    put(b + 56, r.value2, 8);
    if (++used == 1024)
      flush();
  }
  void close_capture() {
    if (fd < 0)
      return;
    flush();
    if (!header(true) && !failure)
      failure = errno ? errno : EIO;
    if (::fdatasync(fd) && !failure)
      failure = errno ? errno : EIO;
    if (::close(fd) && !failure)
      failure = errno ? errno : EIO;
    fd = -1;
  }
  bool open_capture(std::uint64_t requested) {
    const auto path = captures == 0 ? options.path
                                    : options.path.parent_path() /
                                          (options.path.stem().string() + "-" +
                                           std::to_string(captures + 1) +
                                           options.path.extension().string());
    fd = ::open(path.c_str(),
                O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
      failure = errno;
      return false;
    }
    ++captures;
    generation = requested;
    written = dropped = used = 0;
    offset = 64;
    full = false;
    first = true;
    if (!header(false)) {
      failure = errno ? errno : EIO;
      return false;
    }
    for (unsigned i = 0; i < configurations; ++i)
      append(configuration[i]);
    return true;
  }
  void encode() {
    // Lossless field deltas followed by byte planes; timestamps remain raw
    // observations, never sums or merged events. Predictors reset per block.
    constexpr unsigned offsets[]{0, 4, 6, 8, 12, 16, 24, 32, 40, 48, 56};
    constexpr unsigned widths[]{4, 2, 2, 4, 4, 8, 8, 8, 8, 8, 8};
    std::array<std::uint64_t, 11> previous{};
    for (unsigned row = 0; row < used; ++row) {
      auto *r = raw.data() + row * 64;
      auto get = [&](unsigned at, unsigned width) {
        std::uint64_t v{};
        for (unsigned b = 0; b < width; ++b)
          v |= std::uint64_t(static_cast<unsigned char>(r[at + b])) << (8 * b);
        return v;
      };
      const auto wall = get(40, 8);
      for (unsigned field = 0; field < 11; ++field) {
        const auto at = offsets[field], width = widths[field];
        auto value = get(at, width);
        if (field == 9)
          value -= wall;
        const auto delta = value - previous[field];
        previous[field] = value;
        for (unsigned b = 0; b < width; ++b)
          encoded[(at + b) * used + row] = char(delta >> (8 * b));
      }
    }
  }
  void flush() {
    if (!used)
      return;
    const auto bytes = used * 64;
    encode();
    if (first &&
        !LZ4_initStream(&compression_state, sizeof(compression_state))) {
      failure = EIO;
      dropped += used;
      used = 0;
      return;
    }
    const int size = LZ4_compress_fast_continue(
        &compression_state, encoded.data(), compressed.data(), bytes,
        compressed.size(), 1);
    if (size <= 0) {
      failure = EIO;
      dropped += used;
      used = 0;
      return;
    }
    const bool packed = unsigned(size) < bytes;
    const unsigned stored = packed ? unsigned(size) : bytes;
    if (stored + 16 > options.max_bytes - offset) {
      full = true;
      dropped += used;
    } else {
      std::array<std::byte, 16> block{};
      put(block.data(), stored, 4);
      put(block.data() + 4, bytes, 4);
      put(block.data() + 8, used, 4);
      // The first decoded block seeds the dictionary, retained in the file.
      put(block.data() + 12, packed ? (first ? 1 : 2) : 0, 4);
      if (!write_at(fd, block.data(), block.size(), offset) ||
          !write_at(fd,
                    reinterpret_cast<const std::byte *>(
                        packed ? compressed.data() : encoded.data()),
                    stored, offset + 16)) {
        failure = errno ? errno : EIO;
        dropped += used;
      } else {
        offset += 16 + stored;
        written += used;
      }
    }
    // Input storage can now be reused without invalidating LZ4's 64KiB history.
    LZ4_saveDict(&compression_state, dictionary.data(), dictionary.size());
    first = false;
    used = 0;
  }
  bool finished{};
  ~Impl() {
    if (fd >= 0)
      ::close(fd);
  }
  bool header(bool complete) {
    std::array<std::byte, 64> bytes{};
    constexpr char magic[] = "REPROF04";
    for (unsigned i = 0; i < 8; ++i)
      bytes[i] = std::byte(magic[i]);
    put(bytes.data() + 8, 4, 4);
    put(bytes.data() + 12, 64, 4);
    put(bytes.data() + 16, 64, 4);
    put(bytes.data() + 20,
        (complete ? 1 : 0) | (failure ? 2 : 0) | (dropped ? 4 : 0), 4);
    put(bytes.data() + 24, options.max_bytes, 8);
    put(bytes.data() + 32, written, 8);
    put(bytes.data() + 40, dropped, 8);
    put(bytes.data() + 48, options.start_virtual_ns, 8);
    put(bytes.data() + 56, options.end_virtual_ns, 8);
    return write_at(fd, bytes.data(), bytes.size(), 0);
  }
};
BinarySession::BinarySession(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
Result<std::unique_ptr<BinarySession>>
BinarySession::create(const BinaryOptions &o) {
  if (o.path.empty() || o.max_bytes < 128 || o.max_bytes > (1ULL << 31) ||
      o.start_virtual_ns >= o.end_virtual_ns)
    return failure(error(EINVAL, "Invalid binary profiling output options"));
  std::lock_guard lock(output_mutex);
  if (output)
    return failure(
        error(EBUSY, "A binary profiling session is already active"));
  auto p = std::make_unique<Impl>();
  p->options = o;
  struct stat existing{};
  if (::lstat(o.path.c_str(), &existing) == 0)
    return failure(error(EEXIST, "Profiling output already exists"));
  if (errno != ENOENT)
    return failure(error(errno, "Cannot inspect profiling output path"));
  output = p.get();
  return std::unique_ptr<BinarySession>(new BinarySession(std::move(p)));
}
BinarySession::~BinarySession() { (void)finish(); }
Result<void> BinarySession::finish() {
  std::lock_guard lock(output_mutex);
  auto &p = *impl_;
  if (!p.finished) {
    if (output == &p)
      output = nullptr;
    p.finished = true;
    p.close_capture();
  }
  if (p.failure)
    return failure(error(p.failure, "Binary profiling output is incomplete"));
  return {};
}
bool binary_active() {
  std::lock_guard lock(output_mutex);
  return output != nullptr;
}
bool binary_window(std::uint64_t ns) {
  std::lock_guard lock(output_mutex);
  return output && ns >= output->options.start_virtual_ns &&
         ns < output->options.end_virtual_ns;
}
CaptureWindow binary_window_bounds() {
  std::lock_guard lock(output_mutex);
  return output ? CaptureWindow{output->options.start_virtual_ns,
                                output->options.end_virtual_ns,
                                output->options.point_kinds}
                : CaptureWindow{};
}
void set_capture_enabled(bool enabled) noexcept {
  auto state = capture_request.load(std::memory_order_relaxed);
  while (bool(state & 1) != enabled &&
         !capture_request.compare_exchange_weak(
             state, ((state + 2) & ~std::uint64_t(1)) | unsigned(enabled),
             std::memory_order_release, std::memory_order_relaxed)) {
  }
}
bool capture_enabled() noexcept {
  return capture_request.load(std::memory_order_acquire) & 1;
}
std::uint64_t capture_generation() noexcept {
  return capture_request.load(std::memory_order_acquire);
}
void poll_capture() { publish_binary({}); }
void publish_binary(std::span<const BinaryRecord> rows,
                    std::uint64_t expected) {
  std::lock_guard lock(output_mutex);
  if (!output)
    return;
  auto &p = *output;
  const auto request = capture_request.load(std::memory_order_acquire);
  if (p.fd >= 0 && (request != p.generation || !(request & 1)))
    p.close_capture();
  if (expected && expected != request)
    return;
  if (!(request & 1) || p.failure) {
    for (const auto &r : rows)
      p.remember(r);
    return;
  }
  for (const auto &r : rows) {
    const bool metadata = p.remember(r);
    if (p.fd < 0) {
      // Merely configuring a session does not create an empty trace.
      if (metadata)
        continue;
      if (!p.open_capture(request))
        return;
    }
    if (p.full || p.failure) {
      ++p.dropped;
      continue;
    }
    p.append(r);
  }
}
} // namespace reemotion::profiling
