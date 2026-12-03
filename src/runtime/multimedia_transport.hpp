#pragma once
#include "reemotion/runtime/audio.hpp"
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace reemotion::runtime::detail {
// Independent sound reference fixtures only; not created by product Runtime.
// One producer/worker pair. Only stop() is cross-thread.
class MultimediaTransport {
public:
  static Result<std::unique_ptr<MultimediaTransport>>
      create(std::shared_ptr<AudioBuffer> = {});
  ~MultimediaTransport();
  MultimediaTransport(const MultimediaTransport &) = delete;
  MultimediaTransport &operator=(const MultimediaTransport &) = delete;
  std::uint32_t read(std::uint32_t, std::uint32_t, std::uint32_t &);
  std::uint32_t write(std::uint32_t, std::uint32_t, std::uint32_t);
  std::uint32_t dma(std::uint32_t core, bool to_sound, std::span<std::byte>,
                    std::uint32_t &consumed);
  std::uint32_t reset();
  std::uint32_t render(std::uint32_t frames, std::uint32_t &irq);
  std::uint32_t irq_mask() const;
  void finish(); // Owner joins once before publishing evidence.
  void stop() noexcept;

private:
  struct Impl;
  explicit MultimediaTransport(std::unique_ptr<Impl>);
  std::unique_ptr<Impl> impl_;
  friend struct MultimediaTransportTestAccess;
};
} // namespace reemotion::runtime::detail
