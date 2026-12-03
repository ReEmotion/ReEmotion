#pragma once
#include "../homebrew/homebrew-gs/cases.hpp"
#include "../homebrew/homebrew-gs/groups.hpp"
#include "reemotion/gs/gs.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/file_io.hpp"
#include "reemotion/support/profiling.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <doctest/doctest.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <thread>

// Only measurement assertions need an instrumented library. Functional
// rendering assertions run in both configurations.
#define CHECK_GS_STATISTICS(...)                                               \
  do {                                                                         \
    if (profiling::enabled())                                                  \
      CHECK(__VA_ARGS__);                                                      \
  } while (false)

using namespace reemotion;
namespace {
struct RecordingGs final : gs::Backend {
  std::vector<gs::Draw> draws;
  std::vector<gs::ClutLoad> cluts;
  std::vector<std::array<std::uint64_t, 3>> moves;
  std::vector<std::byte> uploaded;
  std::uint64_t blit{}, position{}, extent{};
  unsigned finishes{}, flushes{}, resets{};
  std::vector<std::array<std::uint32_t, 2>> ranges;
  std::string message;
  bool draw(const gs::Draw &draw) override {
    draws.push_back(draw);
    return true;
  }
  bool load_clut(const gs::ClutLoad &load) override {
    cluts.push_back(load);
    return true;
  }
  bool move(std::uint64_t b, std::uint64_t p, std::uint64_t e) override {
    moves.push_back({b, p, e});
    return true;
  }
  bool texture_flush() override {
    ++flushes;
    return true;
  }
  bool upload(std::uint64_t b, std::uint64_t p, std::uint64_t e,
              std::span<const std::byte> bytes) override {
    blit = b;
    position = p;
    extent = e;
    uploaded.assign(bytes.begin(), bytes.end());
    return true;
  }
  bool upload_range(std::uint64_t b, std::uint64_t p, std::uint64_t e,
                    std::uint32_t first, std::uint32_t count,
                    std::span<const std::byte> bytes) override {
    ranges.push_back({first, count});
    return upload(b, p, e, bytes);
  }
  bool finish() override {
    ++finishes;
    return true;
  }
  bool present(const gs::Scanout &) override { return true; }
  bool reset() override {
    ++resets;
    return true;
  }
  const std::string &error() const override { return message; }
};
inline void quadword(std::vector<std::byte> &packet, std::uint64_t lo,
                     std::uint64_t hi) {
  for (unsigned i = 0; i < 8; ++i)
    packet.push_back(std::byte(lo >> (i * 8)));
  for (unsigned i = 0; i < 8; ++i)
    packet.push_back(std::byte(hi >> (i * 8)));
}
} // namespace
namespace {
inline std::uint32_t word(std::span<const std::byte> data, unsigned address,
                          unsigned bytes = 4) {
  std::uint32_t value = 0;
  for (unsigned n = 0; n < bytes; ++n)
    value |= std::to_integer<std::uint32_t>(data[address + n]) << (n * 8);
  return value;
}
inline bool check_scan_image(gs::VulkanRenderer &renderer, unsigned local,
                             const std::filesystem::path &directory = {}) {
  const auto &c =
      gs_cases::cases[gs_cases::first_kind(gs_cases::Kind::Scan) + local];
  auto pixels = renderer.readback();
  REQUIRE(pixels);
  if (!pixels)
    return false;
  const auto width = gs_cases::scan_image_width(local),
             height = gs_cases::scan_image_height(local);
  CHECK(renderer.width() == width);
  CHECK(renderer.height() == height);
  if (renderer.width() != width || renderer.height() != height)
    return false;
  unsigned errors = 0;
  for (unsigned y = 0; y < height; ++y)
    for (unsigned x = 0; x < width; ++x) {
      const auto actual = (*pixels)[y * width + x],
                 expected = gs_cases::scan_image_pixel(local, x, y);
      if (actual != expected)
        ++errors;
      if ((x == 8 && y == 8) || (actual != expected && errors < 9))
        std::cout << "GS " << c.name << " display x=" << x << " y=" << y
                  << " actual=" << std::hex << actual
                  << " expected=" << expected << std::dec << '\n';
    }
  if (!directory.empty()) {
    std::ofstream image(directory / (std::string(c.name) + ".display.rgba"),
                        std::ios::binary);
    image.write(reinterpret_cast<const char *>(pixels->data()),
                pixels->size() * 4);
    CHECK(image.good());
    std::ofstream metadata(directory / (std::string(c.name) + ".display.json"));
    metadata << "{\"width\":" << width << ",\"height\":" << height
             << ",\"mismatches\":" << errors << "}\n";
    CHECK(metadata.good());
  }
  std::cout << "GS " << c.name << " display " << (errors ? "FAIL" : "PASS")
            << '\n';
  CHECK(errors == 0);
  return errors == 0;
}
inline bool check_case(gs::VulkanRenderer &renderer, unsigned index,
                       const std::filesystem::path &directory = {}) {
  const auto &c = gs_cases::cases[index];
  auto ram = renderer.read_local_memory(0, 4U << 20);
  if (!ram)
    return false;
  if (!directory.empty()) {
    std::ofstream output(directory / (std::string(c.name) + ".ram.bin"),
                         std::ios::binary);
    output.write(reinterpret_cast<const char *>(ram->data()), ram->size());
    CHECK(output.good());
  }
  unsigned color_errors = 0, depth_errors = 0;
  for (unsigned y = 0; y < 64; ++y)
    for (unsigned x = 0; x < 64; ++x) {
      const auto color_psm = gs_cases::color_psm(index);
      const auto color =
          word(*ram, *gs::pixel_address(color_psm, 0, 64, x, y),
               (color_psm & 15) == 2 || (color_psm & 15) == 10 ? 2 : 4);
      const auto z =
          word(*ram, *gs::pixel_address(c.psm, gs_cases::depth_base, 64, x, y),
               c.psm == 0x32 || c.psm == 0x3a ? 2 : 4);
      color_errors += color != gs_cases::expected_color(index, x, y);
      depth_errors += z != gs_cases::expected_z(index, x, y);
      if ((y == 8 && (x == 8 || x == 24 || x == 40 || x == 56)) ||
          (c.kind == gs_cases::Kind::Primitive && y >= 1 && y <= 2 &&
           (x == 1 || x == 2 || x == 4 || x == 6)) ||
          ((color != gs_cases::expected_color(index, x, y) ||
            z != gs_cases::expected_z(index, x, y)) &&
           color_errors + depth_errors < 9))
        std::cout << "GS " << c.name << " x=" << std::dec << x << " y=" << y
                  << " color actual=" << std::hex << color
                  << " expected=" << gs_cases::expected_color(index, x, y)
                  << " Z actual=" << z
                  << " expected=" << gs_cases::expected_z(index, x, y)
                  << std::dec << '\n';
    }
  CAPTURE(c.name);
  std::cout << "GS " << c.name << " color " << (color_errors ? "FAIL" : "PASS")
            << " depth " << (depth_errors ? "FAIL" : "PASS") << '\n';
  CHECK(color_errors == 0);
  CHECK(depth_errors == 0);
  if (c.kind == gs_cases::Kind::Raster) {
    const unsigned local = index - gs_cases::first_kind(gs_cases::Kind::Raster);
    const auto spec = gs_cases::raster_specs[local];
    if (spec.scenario == gs_cases::RasterScenario::Repeat) {
      unsigned errors = 0;
      const unsigned page_height =
          spec.frame == 2 || spec.frame == 10 ? 64 : 32;
      for (unsigned y = page_height; y < page_height * 3; ++y)
        for (unsigned x = 0; x < 64; ++x) {
          const auto actual =
              word(*ram, *gs::pixel_address(spec.frame, 0, 64, x, y),
                   spec.frame == 2 || spec.frame == 10 ? 2 : 4);
          const auto expected = gs_cases::raster_color(local, x, y);
          errors += actual != expected;
          if (x == 8 && y == page_height * 2)
            std::cout << "GS " << c.name << " page2 actual=" << std::hex
                      << actual << " expected=" << expected << std::dec << '\n';
        }
      CHECK(errors == 0);
      if (errors)
        return false;
    }
  }
  if (c.kind == gs_cases::Kind::Scan) {
    const auto local = index - gs_cases::first_kind(gs_cases::Kind::Scan);
    const auto k = gs_cases::scan_specs[local].scenario;
    if (k == gs_cases::ScanScenario::WrapDest ||
        k == gs_cases::ScanScenario::Overlap ||
        k == gs_cases::ScanScenario::ZeroPitch) {
      unsigned extra_errors = 0;
      for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < 64; ++x) {
          const auto address = *gs::pixel_address(
              0, gs_cases::scan_download_base(local), 64, x,
              k == gs_cases::ScanScenario::ZeroPitch ? y % 32 : y);
          const auto expected = k == gs_cases::ScanScenario::WrapDest
                                    ? 0x8000ffffu
                                : k == gs_cases::ScanScenario::ZeroPitch
                                    ? 0x80ff0000u
                                    : gs_cases::colors[(x ? x - 1 : 0) & 7];
          extra_errors += word(*ram, address) != expected;
        }
      CHECK(extra_errors == 0);
      if (extra_errors)
        return false;
    }
  }
  return color_errors == 0 && depth_errors == 0;
}
struct CaseBackend final : gs::Backend {
  gs::VulkanRenderer &renderer;
  std::filesystem::path directory;
  unsigned finishes{}, checked{};
  std::vector<unsigned> indices;
  bool correct = true;
  CaseBackend(gs::VulkanRenderer &r, std::filesystem::path path, int group = -1)
      : renderer(r), directory(std::move(path)) {
    for (unsigned index = 0; index < gs_cases::count; ++index)
      if (group < 0 || gs_cases::group_selected(unsigned(group), index))
        indices.push_back(index);
  }
  bool draw(const gs::Draw &d) override { return renderer.draw(d); }
  bool load_clut(const gs::ClutLoad &load) override {
    return renderer.load_clut(load);
  }
  bool texture_flush() override { return renderer.texture_flush(); }
  bool upload(std::uint64_t b, std::uint64_t p, std::uint64_t e,
              std::span<const std::byte> bytes) override {
    return renderer.upload(b, p, e, bytes);
  }
  bool upload_range(std::uint64_t b, std::uint64_t p, std::uint64_t e,
                    std::uint32_t first, std::uint32_t count,
                    std::span<const std::byte> bytes) override {
    return renderer.upload_range(b, p, e, first, count, bytes);
  }
  bool move(std::uint64_t b, std::uint64_t p, std::uint64_t e) override {
    return renderer.move(b, p, e);
  }
  bool download(std::uint64_t b, std::uint64_t p, std::uint64_t e,
                std::uint32_t at, std::span<std::byte> bytes) override {
    if (!renderer.download(b, p, e, at, bytes))
      return false;
    if (checked && gs_cases::transfer_read(indices[checked - 1])) {
      const auto name =
          std::string(gs_cases::cases[indices[checked - 1]].name) + ".fifo.bin";
      std::ofstream output(directory / name,
                           std::ios::binary |
                               (at ? std::ios::app : std::ios::trunc));
      output.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
      return output.good();
    }
    return true;
  }
  bool finish() override {
    if (!renderer.finish())
      return false;
    if (finishes >= 3 && checked < indices.size()) {
      const auto index = indices[checked];
      correct = check_case(renderer, index, directory) && correct;
      if (gs_cases::cases[index].kind == gs_cases::Kind::Scan)
        correct =
            check_scan_image(renderer,
                             index - gs_cases::first_kind(gs_cases::Kind::Scan),
                             directory) &&
            correct;
      ++checked;
    }
    ++finishes;
    return true;
  }
  bool present(const gs::Scanout &s) override { return renderer.present(s); }
  bool reset() override { return renderer.reset(); }
  const std::string &error() const override { return renderer.error(); }
};
} // namespace
