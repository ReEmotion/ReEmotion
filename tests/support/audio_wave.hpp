#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>

namespace reemotion::test {
// Diagnostic-only streaming writer. No file I/O occurs in an SDL callback.
class AudioWave {
public:
  explicit AudioWave(const std::filesystem::path &path)
      : file_(path, std::ios::binary | std::ios::out | std::ios::trunc) {
    header();
  }
  bool append(std::span<const std::int16_t> samples) {
    if (finished_ || samples.size() % 2 ||
        samples.size() > (UINT32_MAX - 36u - bytes_) / 2u)
      return false;
    std::array<char, 1024> data{};
    for (std::size_t at = 0; at < samples.size();) {
      const auto n = std::min<std::size_t>(512, samples.size() - at);
      for (std::size_t i = 0; i < n; ++i) {
        const auto value = static_cast<std::uint16_t>(samples[at + i]);
        data[2 * i] = value;
        data[2 * i + 1] = value >> 8;
      }
      file_.write(data.data(), n * 2);
      bytes_ += n * 2;
      at += n;
    }
    return file_.good();
  }
  bool finish() {
    if (!finished_) {
      file_.seekp(0);
      header();
      file_.flush();
      finished_ = true;
    }
    return file_.good();
  }
  std::uint32_t frames() const { return bytes_ / 4; }

private:
  void integer(std::uint32_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i)
      file_.put(static_cast<char>(value >> (8 * i)));
  }
  void header() {
    file_.write("RIFF", 4);
    integer(bytes_ + 36, 4);
    file_.write("WAVEfmt ", 8);
    integer(16, 4);
    integer(1, 2);
    integer(2, 2);
    integer(48000, 4);
    integer(192000, 4);
    integer(4, 2);
    integer(16, 2);
    file_.write("data", 4);
    integer(bytes_, 4);
  }
  std::ofstream file_;
  std::uint32_t bytes_{};
  bool finished_{};
};
} // namespace reemotion::test
