#include "reemotion/runtime/cdvd.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <ctime>
#include <limits>
#include <utility>

namespace reemotion::runtime {
bool read_cdvd_clock(std::span<std::byte, 8> output) {
  const auto now = std::time(nullptr);
  if (now < 0 || now > std::numeric_limits<std::time_t>::max() - 9 * 3600)
    return false;
  const auto rtc = now + 9 * 3600; // CDVD hardware clock profile uses JST.
  std::tm time{};
  if (!::gmtime_r(&rtc, &time) || time.tm_year < 100 || time.tm_year > 199)
    return false;
  const auto bcd = [](unsigned value) {
    return std::byte((value / 10) * 16 + value % 10);
  };
  const std::array data{std::byte{},          bcd(time.tm_sec),
                        bcd(time.tm_min),     bcd(time.tm_hour),
                        std::byte{},          bcd(time.tm_mday),
                        bcd(time.tm_mon + 1), bcd(time.tm_year % 100)};
  std::copy(data.begin(), data.end(), output.begin());
  return true;
}
CdvdDrive::~CdvdDrive() { profiling::publish(profile_.take()); }
namespace {
Error cdvd_failure(const char *message) { return {{}, message}; }
} // namespace
void CdvdDrive::reset() {
  profiling::publish(profile_.take());
  pending_.reset();
  stream_buffer_ = {};
  now_ = sector_due_ = dma_due_ = dma_remaining_ = 0;
  position_ = cache_lsn_ = cache_head_ = loaded_ = ready_ = dma_count_ = 0;
  stream_head_ = stream_available_ = stream_bank_sectors_ = 0;
  stream_active_ = stream_paused_ = spinning_ = failed_ = initialized = false;
  ++generation_;
  error = image ? 0 : 0x12;
}
std::uint64_t CdvdDrive::deadline() const {
  auto next = pending_ ? pending_->due_tick : 0;
  for (auto at : {sector_due_, dma_due_})
    if (at && (!next || at < next))
      next = at;
  return next;
}
bool CdvdDrive::reserve(std::uint32_t lsn, std::uint32_t sectors,
                        std::uint64_t now) {
  if (busy() || stream_active_ || failed_ || !initialized || !image ||
      !sectors || sectors > image->sectors() ||
      lsn > image->sectors() - sectors || now < now_)
    return false;
  const auto delay = (spinning_ && position_ == lsn ? 0 : seek_ticks) +
                     std::uint64_t(sectors) * (sector_ticks + dma_sector_ticks);
  if (now > UINT64_MAX - delay)
    return false;
  now_ = now;
  pending_ = Command{now + delay, 0, 0, {}};
  position_ = lsn + sectors;
  spinning_ = true;
  error = 0;
  return true;
}
bool CdvdDrive::begin_read(std::uint32_t lsn, std::uint32_t sectors,
                           std::uint32_t destination, std::uint64_t now) {
  if (busy() || stream_active_ || failed_ || !initialized || !image ||
      !sectors || sectors > 512 || now < now_)
    return false;
  if (sectors > image->sectors() || lsn > image->sectors() - sectors) {
    error = 0x30;
    return false;
  }
  auto bytes = image->read_sectors(lsn, sectors);
  if (!bytes) {
    error = 0x30;
    return false;
  }
  if (!reserve(lsn, sectors, now))
    return false;
  pending_->destination = destination;
  pending_->reason = 1;
  pending_->bytes = std::move(*bytes);
  return true;
}
bool CdvdDrive::begin_rpc_read(std::uint32_t lsn, std::uint32_t sectors,
                               std::uint64_t now) {
  return reserve(lsn, sectors, now);
}
bool CdvdDrive::begin_seek(std::uint32_t lsn, std::uint64_t now) {
  if (busy() || stream_active_ || failed_ || !initialized || !image ||
      lsn >= image->sectors() || now < now_ || now > UINT64_MAX - seek_ticks)
    return false;
  now_ = now;
  pending_ = Command{now + seek_ticks, 0, 4, {}};
  position_ = lsn;
  spinning_ = true;
  return true;
}
Result<std::optional<CdvdDrive::Command>>
CdvdDrive::complete(std::uint64_t now) {
  if (auto advanced = advance_stream(now); !advanced)
    return failure(advanced.error());
  if (!pending_ || now < pending_->due_tick)
    return std::optional<Command>{};
  return std::exchange(pending_, {});
}
bool CdvdDrive::stream_init(std::span<std::byte> buffer, std::uint32_t banks) {
  const auto sectors = buffer.size() / 2048;
  if (busy() || buffer.empty() || buffer.size() > 1024 * 1024 ||
      buffer.size() % 2048 || !banks || banks > sectors || sectors % banks)
    return false;
  stream_stop();
  stream_buffer_ = buffer;
  stream_bank_sectors_ = sectors / banks;
  return true;
}
bool CdvdDrive::stream_start(std::uint32_t lsn, std::uint64_t now) {
  if (busy() || failed_ || !initialized || !image || stream_buffer_.empty() ||
      lsn >= image->sectors() || now < now_ ||
      now > UINT64_MAX - seek_ticks - sector_ticks)
    return false;
  if (auto settled = advance_stream(now); !settled)
    return false;
  // A ready-cache hit retains real bytes, never future prefetched sectors.
  const bool hit = lsn >= cache_lsn_ && lsn - cache_lsn_ < ready_;
  if (hit) {
    const auto skip = lsn - cache_lsn_;
    cache_head_ = (cache_head_ + skip) % cache_sectors;
    loaded_ -= skip;
    ready_ -= skip;
    cache_lsn_ = lsn;
  } else {
    cache_lsn_ = lsn;
    cache_head_ = loaded_ = ready_ = 0;
    sector_due_ =
        now + (spinning_ && position_ == lsn ? 0 : seek_ticks) + sector_ticks;
  }
  ++generation_;
  dma_due_ = dma_count_ = 0;
  stream_head_ = stream_available_ = 0;
  stream_active_ = spinning_ = true;
  stream_paused_ = false;
  dma_remaining_ = 0;
  error = 0;
  return arm_stream(now);
}
bool CdvdDrive::stream_seek(std::uint32_t lsn, std::uint64_t now) {
  return stream_active_ && stream_start(lsn, now);
}
void CdvdDrive::stream_stop() {
  if (stream_active_)
    ++generation_;
  stream_active_ = stream_paused_ = false;
  dma_remaining_ = 0;
  sector_due_ = dma_due_ = 0;
  dma_count_ = stream_head_ = stream_available_ = 0;
  cache_head_ = loaded_ = ready_ = 0;
}
bool CdvdDrive::stream_pause(std::uint64_t now) {
  if (!stream_active_ || now < now_)
    return false;
  if (auto settled = advance_stream(now); !settled)
    return false;
  if (!stream_paused_) {
    dma_remaining_ = dma_due_ ? dma_due_ - now : 0;
    dma_due_ = 0;
    stream_paused_ = true;
  }
  return true;
}
bool CdvdDrive::stream_resume(std::uint64_t now) {
  if (!stream_active_ || now < now_ || now > UINT64_MAX - dma_remaining_)
    return false;
  if (auto settled = advance_stream(now); !settled)
    return false;
  stream_paused_ = false;
  if (dma_remaining_) {
    dma_due_ = now + dma_remaining_;
    dma_remaining_ = 0;
  }
  return arm_stream(now);
}
std::uint32_t CdvdDrive::stream_stat() const {
  if (!stream_active_ || !stream_bank_sectors_)
    return 0;
  // CDVDSTM publishes a bank after its complete CDVD DMA, not individual
  // optical sectors. Retain a final partial end-of-disc prefix.
  if (stream_at_end())
    return stream_available_;
  const auto offset = stream_head_ % stream_bank_sectors_;
  const auto complete = (offset + stream_available_) / stream_bank_sectors_;
  return complete ? complete * stream_bank_sectors_ - offset : 0;
}
bool CdvdDrive::stream_overlaps(std::span<const std::byte> bytes) const {
  if (bytes.empty() || stream_buffer_.empty())
    return false;
  const auto a = reinterpret_cast<std::uintptr_t>(bytes.data());
  const auto b = reinterpret_cast<std::uintptr_t>(stream_buffer_.data());
  return a <= b ? b - a < bytes.size() : a - b < stream_buffer_.size();
}
bool CdvdDrive::arm_stream(std::uint64_t at) {
  const auto capacity = stream_buffer_.size() / 2048;
  if (!stream_active_)
    return true;
  if (!stream_paused_ && !dma_due_ && ready_ && stream_available_ < capacity) {
    const auto tail = (stream_head_ + stream_available_) % capacity;
    dma_count_ =
        std::min({ready_, unsigned(capacity - stream_available_),
                  unsigned(capacity - tail), cache_sectors - cache_head_});
    const auto delay = std::uint64_t(dma_count_) * dma_sector_ticks;
    if (at > UINT64_MAX - delay)
      return false;
    dma_due_ = at + delay;
  }
  if (!sector_due_ && ready_ < cache_sectors &&
      cache_lsn_ + ready_ < image->sectors()) {
    if (at > UINT64_MAX - sector_ticks)
      return false;
    sector_due_ = at + sector_ticks;
  }
  return true;
}
Result<void> CdvdDrive::advance_stream(std::uint64_t now) {
  profiling::SegmentScope segment(profiling::PointKind::cdvd, now);
  if (now < now_)
    return failure(cdvd_failure("CDVD time moved backwards"));
  now_ = now;
  if (failed_)
    return failure(cdvd_failure("CDVD accepted I/O previously failed"));
  while (stream_active_) {
    auto at = sector_due_;
    if (dma_due_ && (!at || dma_due_ < at))
      at = dma_due_;
    if (!at || at > now)
      break;
    if (sector_due_ == at) {
      // Read at most16 immutable ISO sectors ahead. loaded_ is host staging;
      // only ready_ counts as virtual hardware data.
      if (loaded_ == ready_) {
        const auto tail = (cache_head_ + loaded_) % cache_sectors;
        const auto count =
            std::min({cache_sectors - loaded_, cache_sectors - tail,
                      image->sectors() - cache_lsn_ - loaded_});
        auto bytes = image->read_sectors(cache_lsn_ + loaded_, count);
        if (!bytes) {
          failed_ = true;
          error = 0x30;
          return failure(bytes.error());
        }
        std::copy(bytes->begin(), bytes->end(), cache_.begin() + tail * 2048);
        loaded_ += count;
      }
      ++ready_;
      position_ = cache_lsn_ + ready_;
      profile_.add(profiling::RuntimeMetric::cdvd_ready_sectors);
      profile_.maximum(profiling::RuntimeMetric::cdvd_cache_high_water, ready_);
      sector_due_ = 0;
    }
    if (dma_due_ == at) {
      const auto capacity = stream_buffer_.size() / 2048;
      const auto tail = (stream_head_ + stream_available_) % capacity;
      std::copy_n(cache_.begin() + cache_head_ * 2048, dma_count_ * 2048,
                  stream_buffer_.begin() + tail * 2048);
      stream_available_ += dma_count_;
      cache_head_ = (cache_head_ + dma_count_) % cache_sectors;
      cache_lsn_ += dma_count_;
      loaded_ -= dma_count_;
      ready_ -= dma_count_;
      profile_.add(profiling::RuntimeMetric::cdvd_dma_sectors, dma_count_);
      dma_due_ = dma_count_ = 0;
    }
    if (!arm_stream(at)) {
      failed_ = true;
      return failure(cdvd_failure("CDVD deadline overflow"));
    }
    if (!sector_due_ && ready_ == cache_sectors)
      profile_.add(profiling::RuntimeMetric::cdvd_stream_full_stalls);
  }
  return {};
}
Result<std::vector<std::byte>> CdvdDrive::stream_read(std::uint32_t sectors,
                                                      std::uint64_t now) {
  profile_.add(profiling::RuntimeMetric::cdvd_stream_read_calls);
  if (sectors > 512)
    return failure(cdvd_failure("CDVD stream read exceeds1MiB"));
  if (busy() || !stream_active_ || !initialized || !image)
    return failure(cdvd_failure("CDVD stream is not active"));
  if (auto settled = advance_stream(now); !settled)
    return failure(settled.error());
  sectors = std::min(sectors, stream_stat());
  std::vector<std::byte> result(sectors * 2048);
  const auto capacity = unsigned(stream_buffer_.size() / 2048);
  const auto first = std::min(sectors, capacity - stream_head_);
  std::copy_n(stream_buffer_.begin() + stream_head_ * 2048, first * 2048,
              result.begin());
  std::copy_n(stream_buffer_.begin(), (sectors - first) * 2048,
              result.begin() + first * 2048);
  stream_head_ = (stream_head_ + sectors) % capacity;
  stream_available_ -= sectors;
  if (!sectors)
    profile_.add(profiling::RuntimeMetric::cdvd_stream_empty_reads);
  if (!arm_stream(now))
    return failure(cdvd_failure("CDVD deadline overflow"));
  if (!stream_available_ && !ready_ && !dma_due_ && !sector_due_ &&
      cache_lsn_ == image->sectors())
    error = 0x30;
  return result;
}
} // namespace reemotion::runtime
