#pragma once
#include "reemotion/support/iso_image.hpp"
#include "reemotion/support/profiling.hpp"
#include <array>
#include <optional>

namespace reemotion::runtime {
bool read_cdvd_clock(std::span<std::byte, 8>);
// One EE/IOP owner. ISO bytes may be prefetched, but only virtual device events
// make sectors ready and commit stream DMA into the borrowed guest ring.
struct CdvdDrive {
  explicit CdvdDrive(std::shared_ptr<const support::IsoImage> media = {})
      : image(std::move(media)) {
    reset();
  }
  ~CdvdDrive();
  const std::shared_ptr<const support::IsoImage> image;
  bool initialized{};
  std::uint32_t error{};
  // cdvd-dvd4x-v1: functional CLV4x, 675 sectors/s at1x; estimated IOP DMA
  // twelve ticks/word. Seek is a30ms functional approximation, not hardware
  // accuracy.
  static constexpr std::uint64_t sector_ticks = (36864000 + 2700 - 1) / 2700;
  static constexpr std::uint64_t dma_sector_ticks = 512 * 12;
  static constexpr std::uint64_t seek_ticks = 36864000 * 30 / 1000;
  static constexpr unsigned cache_sectors = 16;
  // CDVDFSV2.5 instruction-count profile, one tick per instruction/import gate.
  // Kernel implementation bodies are HLE, not hardware-cycle evidence.
  static constexpr std::uint64_t stream_start_ticks = 281;
  static constexpr std::uint64_t stream_rpc_ticks(unsigned sectors,
                                                  unsigned bank_sectors = 16,
                                                  unsigned bank_offset = 0) {
    if (!sectors)
      return 191;
    if (!bank_sectors || bank_offset >= bank_sectors)
      return UINT64_MAX;
    std::uint64_t ticks = 213;
    while (sectors) {
      const auto chunk = sectors < bank_sectors - bank_offset
                             ? sectors
                             : bank_sectors - bank_offset;
      const auto words = chunk * 512u;
      const auto dma = words > 1000 ? words / 2 : words;
      // Original SifDmaStat loop: first observation overlaps13 ticks of
      // other work; subsequent observations are five ticks apart.
      ticks += ((dma > 13 ? dma - 13 : 0) + 4) / 5 * 5;
      sectors -= chunk;
      bank_offset += chunk;
      if (bank_offset == bank_sectors) {
        ticks += 47;
        bank_offset = 0;
        if (sectors)
          ticks += 73;
      }
    }
    return ticks;
  }
  struct Command {
    std::uint64_t due_tick{};
    std::uint32_t destination{}, reason{};
    std::vector<std::byte> bytes;
  };
  bool busy() const { return pending_.has_value(); }
  bool streaming() const { return stream_active_; }
  std::uint64_t deadline() const;
  std::uint64_t generation() const { return generation_; }
  bool begin_read(std::uint32_t lsn, std::uint32_t sectors,
                  std::uint32_t destination, std::uint64_t now);
  // The RPC owner retains its checked output until this reservation completes.
  bool begin_rpc_read(std::uint32_t lsn, std::uint32_t sectors,
                      std::uint64_t now);
  bool begin_seek(std::uint32_t lsn, std::uint64_t now);
  Result<std::optional<Command>> complete(std::uint64_t now);
  bool stream_init(std::span<std::byte> buffer, std::uint32_t banks);
  bool stream_start(std::uint32_t lsn, std::uint64_t now);
  bool stream_seek(std::uint32_t lsn, std::uint64_t now);
  void stream_stop();
  bool stream_pause(std::uint64_t now);
  bool stream_resume(std::uint64_t now);
  std::uint32_t stream_stat() const;
  bool stream_at_end() const {
    return image && cache_lsn_ == image->sectors() && !ready_ && !dma_due_ &&
           !sector_due_;
  }
  unsigned stream_bank_sectors() const { return stream_bank_sectors_; }
  unsigned stream_capacity_sectors() const {
    return stream_buffer_.size() / 2048;
  }
  unsigned stream_bank_offset() const {
    return stream_bank_sectors_ ? stream_head_ % stream_bank_sectors_ : 0;
  }
  unsigned ready_sectors() const { return ready_; }
  bool stream_overlaps(std::span<const std::byte> bytes) const;
  Result<std::vector<std::byte>> stream_read(std::uint32_t sectors,
                                             std::uint64_t now);
  void reset();

private:
  std::optional<Command> pending_;
  std::uint64_t now_{}, generation_{}, sector_due_{}, dma_due_{},
      dma_remaining_{};
  std::uint32_t position_{}, cache_lsn_{}, cache_head_{}, loaded_{}, ready_{},
      dma_count_{};
  bool spinning_{}, failed_{};
  std::array<std::byte, cache_sectors * 2048> cache_{};
  std::span<std::byte> stream_buffer_;
  std::uint32_t stream_head_{}, stream_available_{}, stream_bank_sectors_{};
  bool stream_active_{}, stream_paused_{};
  profiling::RuntimeCounters profile_;
  Result<void> advance_stream(std::uint64_t);
  bool arm_stream(std::uint64_t);
  bool reserve(std::uint32_t, std::uint32_t, std::uint64_t);
};
} // namespace reemotion::runtime
