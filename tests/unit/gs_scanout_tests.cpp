#include "gs_test_support.hpp"

TEST_CASE("Vulkan GS progressive CT32 target scanout preserves crop and "
          "magnification") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 6;
  d.frame = 1ULL << 16;
  d.scissor_w = 64;
  d.scissor_h = 512;
  d.vertices = {gs::Vertex{0, 0}, gs::Vertex{64, 0},   gs::Vertex{64, 512},
                gs::Vertex{0, 0}, gs::Vertex{64, 512}, gs::Vertex{0, 512}};
  for (auto &v : d.vertices)
    v.color = 0x80402010;
  REQUIRE((*renderer)->draw(d));
  d.scissor_x = 4;
  d.scissor_y = 7;
  d.scissor_w = d.scissor_h = 8;
  for (auto &v : d.vertices)
    v.color = 0x80123456;
  REQUIRE((*renderer)->draw(d));
  d.scissor_x = 6;
  d.scissor_y = 9;
  d.scissor_w = 3;
  d.scissor_h = 2;
  for (auto &v : d.vertices)
    v.color = 0x80abcdef;
  REQUIRE((*renderer)->draw(d));
  gs::Scanout scan;
  scan.pmode = 1 | 32 | (255ULL << 8);
  scan.dispfb[0] = (1ULL << 9) | (4ULL << 32) | (7ULL << 43);
  scan.display[0] = (1ULL << 23) | (2ULL << 27) | (15ULL << 32) | (23ULL << 44);
  const auto before = (*renderer)->statistics();
  REQUIRE((*renderer)->present(scan));
  CHECK_GS_STATISTICS((*renderer)->statistics().scanout_reuses ==
                      before.scanout_reuses + 1);
  CHECK_GS_STATISTICS((*renderer)->statistics().alias_pixels ==
                      before.alias_pixels);
  auto pixels = (*renderer)->readback();
  REQUIRE(pixels);
  REQUIRE(pixels->size() == 64);
  for (unsigned y = 0; y < 8; ++y)
    for (unsigned x = 0; x < 8; ++x)
      CHECK((*pixels)[y * 8 + x] ==
            (x >= 2 && x < 5 && y >= 2 && y < 4 ? 0xffabcdef : 0xff123456));
  scan.smode2 = 1;
  const auto interlaced = (*renderer)->statistics();
  REQUIRE((*renderer)->present(scan));
  CHECK_GS_STATISTICS((*renderer)->statistics().scanout_reuses ==
                      interlaced.scanout_reuses);
  REQUIRE((*renderer)->readback());
}

TEST_CASE("Vulkan GS dual display backgrounds blend controls and wrapped "
          "source crops") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  auto upload = [&](unsigned base, unsigned x, unsigned y,
                    std::span<const std::uint32_t> pixels, unsigned width,
                    unsigned height) {
    REQUIRE((*renderer)->upload(
        (std::uint64_t(base / 256) << 32) | (1ULL << 48),
        (std::uint64_t(x) << 32) | (std::uint64_t(y) << 48),
        width | (std::uint64_t(height) << 32), std::as_bytes(pixels)));
  };
  std::array<std::uint32_t, 16> a, b;
  a.fill(0x400000ff);
  b.fill(0x80ff0000);
  upload(0x100000, 0, 0, a, 4, 4);
  upload(0x200000, 0, 0, b, 4, 4);
  gs::Scanout scan;
  scan.bgcolor = 0x00ff00;
  scan.dispfb[0] = 0x100000 / 8192 | (1ULL << 9);
  scan.dispfb[1] = 0x200000 / 8192 | (1ULL << 9);
  scan.display[0] = scan.display[1] = (3ULL << 32) | (3ULL << 44);
  const std::array<std::array<std::uint32_t, 2>, 8> controls{
      {{0, 0xff00ff00},
       {2, 0xffff0000},
       {1, 0xff007f80},
       {1 | 32 | (255 << 8), 0xff0000ff},
       {3, 0xff7f0080},
       {3 | 32 | (64 << 8), 0xffbf0040},
       {3 | 32 | 128 | (64 << 8), 0xff00bf40},
       {3 | 64, 0xff7f0080}}};
  for (const auto &control : controls) {
    scan.pmode = control[0];
    REQUIRE_MESSAGE((*renderer)->present(scan), (*renderer)->error());
    auto pixels = (*renderer)->readback();
    REQUIRE(pixels);
    CHECK(std::all_of(pixels->begin(), pixels->end(),
                      [&](auto p) { return p == control[1]; }));
  }
  // RC2 magnifies four explicitly uploaded pixels, starting at DBX62 and a
  // wrapped FBP511. RC1 supplies the finer output grid with zero blend weight.
  constexpr std::array<std::uint32_t, 4> stripe{0x800000ff, 0x8000ff00,
                                                0x80ff0000, 0x8000ffff};
  for (unsigned n = 0; n < b.size(); ++n)
    b[n] = stripe[n % 4];
  upload(0x3fe000, 62, 3, b, 4, 4);
  scan.pmode = 3 | 32;
  scan.dispfb[1] = 511 | (1ULL << 9) | (62ULL << 32) | (3ULL << 43);
  scan.display[1] =
      2 | (1ULL << 12) | (1ULL << 23) | (7ULL << 32) | (3ULL << 44);
  REQUIRE((*renderer)->present(scan));
  CHECK((*renderer)->width() == 10);
  CHECK((*renderer)->height() == 5);
  auto pixels = (*renderer)->readback();
  REQUIRE(pixels);
  for (unsigned y = 0; y < 5; ++y)
    for (unsigned x = 0; x < 10; ++x)
      CHECK(
          (*pixels)[y * 10 + x] ==
          (x >= 2 && y >= 1 ? (stripe[(x - 2) / 2] | 0xff000000) : 0xff00ff00));
}

TEST_CASE(
    "Vulkan GS field and frame reads retain only completed opposite fields") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  std::array<std::uint32_t, 8> source{0x800000ff, 0x800000ff, 0x8000ff00,
                                      0x8000ff00, 0x80ff0000, 0x80ff0000,
                                      0x8000ffff, 0x8000ffff};
  REQUIRE((*renderer)->upload(1ULL << 48, 0, 2 | (4ULL << 32),
                              std::as_bytes(std::span(source))));
  gs::Scanout scan;
  scan.pmode = 1 | 32 | (255 << 8);
  scan.smode2 = 1;
  scan.bgcolor = 0x101010;
  scan.dispfb[0] = 1ULL << 9;
  scan.display[0] = (1ULL << 32) | (3ULL << 44);
  auto check = [&](std::array<std::uint32_t, 4> rows) {
    REQUIRE((*renderer)->present(scan));
    auto pixels = (*renderer)->readback();
    REQUIRE(pixels);
    REQUIRE(pixels->size() == 8);
    for (unsigned y = 0; y < 4; ++y)
      for (unsigned x = 0; x < 2; ++x)
        CHECK((*pixels)[y * 2 + x] == rows[y]);
  };
  check({0xff0000ff, 0xff101010, 0xffff0000, 0xff101010});
  scan.field = 1;
  check({0xff0000ff, 0xff00ff00, 0xffff0000, 0xff00ffff});
  std::array<std::uint32_t, 2> changed{0x80ff00ff, 0x80ff00ff};
  REQUIRE((*renderer)->upload(1ULL << 48, 2ULL << 48, 2 | (1ULL << 32),
                              std::as_bytes(std::span(changed))));
  check({0xff0000ff, 0xff00ff00, 0xffff0000, 0xff00ffff});
  scan.field = 0;
  check({0xff0000ff, 0xff00ff00, 0xffff00ff, 0xff00ffff});
  scan.smode2 = 3;
  check({0xff0000ff, 0xff101010, 0xff00ff00, 0xff101010});
  scan.field = 1;
  check({0xff0000ff, 0xff0000ff, 0xff00ff00, 0xff00ff00});
  REQUIRE((*renderer)->reset());
  CHECK_FALSE((*renderer)->readback());
  scan.smode2 = 1;
  check({0xff101010, 0xff00ff00, 0xff101010, 0xff00ffff});
}

TEST_CASE("Vulkan GS feedback retains alpha converts channels and snapshots "
          "overlap") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  const std::array<std::uint32_t, 2> source{0x60c08040, 0x60c08040},
      second{0x40201030, 0x40201030};
  REQUIRE((*renderer)->upload((0x2000ULL << 32) | (1ULL << 48), 0,
                              2 | (1ULL << 32),
                              std::as_bytes(std::span(source))));
  REQUIRE((*renderer)->upload((0x2100ULL << 32) | (1ULL << 48), 0,
                              2 | (1ULL << 32),
                              std::as_bytes(std::span(second))));
  gs::Scanout scan;
  scan.pmode = 3 | 32 | (255 << 8);
  scan.dispfb[0] = 0x200000 / 8192 | (1ULL << 9);
  scan.dispfb[1] = 0x210000 / 8192 | (1ULL << 9);
  scan.display[0] = scan.display[1] = 1ULL << 32;
  scan.extwrite = 1;
  scan.extdata = 1ULL << 32;
  constexpr std::array<std::uint32_t, 16> converted{
      0x60c08040, 0x60747474, 0x60a85f74, 0x60606060, 0x74c08040, 0x74747474,
      0x74a85f74, 0x74606060, 0x3ac08040, 0x3a747474, 0x3aa85f74, 0x3a606060,
      0x00c08040, 0x00747474, 0x00a85f74, 0x00606060};
  for (unsigned a = 0; a < 4; ++a)
    for (unsigned c = 0; c < 4; ++c) {
      scan.extbuf = 0x3000 | (1ULL << 14) | (1ULL << 22) |
                    (std::uint64_t(a) << 23) | (std::uint64_t(c) << 25);
      REQUIRE_MESSAGE((*renderer)->present(scan), (*renderer)->error());
      auto bytes = (*renderer)->read_local_memory(0x300000, 8);
      REQUIRE(bytes);
      CHECK(word(*bytes, 0) == converted[a * 4 + c]);
      CHECK(word(*bytes, 4) == converted[a * 4 + c]);
    }
  scan.extbuf = 0x3000 | (1ULL << 14) | (1ULL << 20) | (1ULL << 22);
  REQUIRE((*renderer)->present(scan));
  auto bytes = (*renderer)->read_local_memory(0x300000, 8);
  REQUIRE(bytes);
  CHECK(word(*bytes, 0) == 0x40201030);
  // Preserve original RC2 alpha even when OUT1 is blended against BGCOLOR.
  scan.extbuf &= ~(1ULL << 20);
  scan.pmode |= 64 | 128;
  REQUIRE((*renderer)->present(scan));
  bytes = (*renderer)->read_local_memory(0x300000, 8);
  REQUIRE(bytes);
  CHECK(word(*bytes, 0) == 0x40c08040);
  constexpr std::array<std::uint32_t, 4> original{0x800000ff, 0x8000ff00,
                                                  0x80ff0000, 0x8000ffff};
  REQUIRE((*renderer)->upload((0x2000ULL << 32) | (1ULL << 48), 0,
                              4 | (1ULL << 32),
                              std::as_bytes(std::span(original))));
  scan.pmode = 1 | 32 | (255 << 8);
  scan.display[0] = 3ULL << 32;
  scan.extdata = 3ULL << 32;
  scan.extbuf = 0x2000 | (1ULL << 14) | (1ULL << 22) | (1ULL << 32);
  REQUIRE((*renderer)->present(scan));
  bytes = (*renderer)->read_local_memory(0x200000, 64);
  REQUIRE(bytes);
  for (unsigned x = 0; x < 5; ++x)
    CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, x, 0)) ==
          original[x ? x - 1 : 0]);
  const auto before = (*renderer)->statistics();
  REQUIRE((*renderer)->present(scan));
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.submissions - before.submissions == 1);
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits);
  CHECK_GS_STATISTICS(after.async_submissions == before.async_submissions + 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
}

TEST_CASE("Vulkan GS bob removes previous-field cursor and scene remnants") {
  auto renderer =
      gs::VulkanRenderer::create(nullptr, gs::IndexCacheStorage::automatic,
                                 gs::ScanoutReconstruction::bob);
  REQUIRE(renderer);
  const std::array<std::uint32_t, 8> source{0x800000ff, 0x800000ff, 0x8000ff00,
                                            0x8000ff00, 0x80ff0000, 0x80ff0000,
                                            0x8000ffff, 0x8000ffff};
  auto upload = [&](std::span<const std::uint32_t> pixels, unsigned height) {
    REQUIRE((*renderer)->upload(1ULL << 48, 0,
                                2 | (std::uint64_t(height) << 32),
                                std::as_bytes(pixels)));
  };
  upload(source, 4);
  gs::Scanout scan;
  scan.pmode = 1 | 32 | (255 << 8);
  scan.smode2 = 1;
  scan.bgcolor = 0x101010;
  scan.dispfb[0] = 1ULL << 9;
  scan.display[0] = (1ULL << 32) | (3ULL << 44);
  auto check = [&](std::span<const std::uint32_t> rows) {
    REQUIRE_MESSAGE((*renderer)->present(scan), (*renderer)->error());
    auto pixels = (*renderer)->readback();
    REQUIRE(pixels);
    REQUIRE(pixels->size() == rows.size() * 2);
    for (unsigned y = 0; y < rows.size(); ++y)
      for (unsigned x = 0; x < 2; ++x)
        CHECK((*pixels)[y * 2 + x] == rows[y]);
  };
  // Red and blue belong to this field. There must be no blank/old odd rows.
  check(std::array{0xff0000ffu, 0xff800080u, 0xffff0000u, 0xffff0000u});
  scan.field = 1;
  check(std::array{0xff00ff00u, 0xff00ff00u, 0xff00ff80u, 0xff00ffffu});
  // A scene cut with unchanged geometry must discard every old opposite row.
  const std::array<std::uint32_t, 8> white{0x80ffffff, 0x80ffffff, 0x80ffffff,
                                           0x80ffffff, 0x80ffffff, 0x80ffffff,
                                           0x80ffffff, 0x80ffffff};
  upload(white, 4);
  scan.field = 0;
  check(std::array{0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu});
  upload(source, 4);
  // Frame mode reads consecutive rows in either field, reconstructed at the
  // current field's positions. Odd image extents clamp to an available row.
  scan.smode2 = 3;
  check(std::array{0xff0000ffu, 0xff008080u, 0xff00ff00u, 0xff00ff00u});
  scan.field = 1;
  check(std::array{0xff0000ffu, 0xff0000ffu, 0xff008080u, 0xff00ff00u});
  scan.display[0] = (1ULL << 32) | (4ULL << 44);
  check(std::array{0xff0000ffu, 0xff0000ffu, 0xff008080u, 0xff00ff00u,
                   0xff00ff00u});
  // Progressive presentation must preserve all original rows verbatim.
  scan.smode2 = 0;
  scan.display[0] = (1ULL << 32) | (3ULL << 44);
  check(std::array{0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xff00ffffu});
  REQUIRE((*renderer)->reset());
  CHECK_FALSE((*renderer)->readback());
  scan.smode2 = 1;
  upload(source, 4);
  check(std::array{0xff00ff00u, 0xff00ff00u, 0xff00ff80u, 0xff00ffffu});
}

TEST_CASE("Vulkan GS bob reconstructs merged rows without changing feedback") {
  auto weave = gs::VulkanRenderer::create();
  auto bob =
      gs::VulkanRenderer::create(nullptr, gs::IndexCacheStorage::automatic,
                                 gs::ScanoutReconstruction::bob);
  REQUIRE(weave);
  REQUIRE(bob);
  const std::array<std::uint32_t, 4> source{0x800000ff, 0x8000ff00, 0x80ff0000,
                                            0x8000ffff};
  for (auto *renderer : {weave->get(), bob->get()})
    REQUIRE(renderer->upload(1ULL << 48, 0, 1 | (4ULL << 32),
                             std::as_bytes(std::span(source))));
  gs::Scanout scan;
  scan.pmode = 3 | 32 | (255 << 8);
  scan.smode2 = 1;
  scan.bgcolor = 0;
  scan.dispfb[0] = 1ULL << 9;
  scan.dispfb[1] = 32 | (1ULL << 9);
  // A line-offset circuit has no image at output row zero. Interpolating
  // merged rows must retain that boundary instead of reading outside it.
  scan.display[0] = (1ULL << 12) | (3ULL << 44);
  scan.display[1] = 4ULL << 44;
  scan.extwrite = 1;
  scan.extbuf = 0x100 | (1ULL << 14) | (1ULL << 22);
  scan.extdata = 1ULL << 12 | (3ULL << 44);
  for (unsigned field : {0u, 1u, 0u}) {
    scan.field = field;
    REQUIRE((*weave)->present(scan));
    REQUIRE((*bob)->present(scan));
    auto original = (*weave)->read_local_memory(0x10000, 4096);
    auto reconstructed = (*bob)->read_local_memory(0x10000, 4096);
    REQUIRE(original);
    REQUIRE(reconstructed);
    CHECK(*original == *reconstructed);
    if (!field) {
      auto pixels = (*bob)->readback();
      REQUIRE(pixels);
      const std::vector<std::uint32_t> expected{
          0xff000000, 0xff000080, 0xff0000ff, 0xff800080, 0xffff0000};
      CHECK(*pixels == expected);
    }
  }
}

TEST_CASE("Vulkan GS display formats expand alpha and packed PS GPU24 "
          "independently") {
  for (unsigned psm : {0u, 1u, 2u, 10u, 0x12u}) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    gs::Scanout scan;
    scan.pmode = 1 | 32 | (255 << 8);
    scan.dispfb[0] = 0x280000 / 8192 | (1ULL << 9) |
                     (std::uint64_t(psm) << 15) | (32ULL << 43);
    scan.display[0] = 1ULL << 32;
    scan.extbuf = 0x3000 | (1ULL << 14) | (1ULL << 22);
    scan.extdata = 1ULL << 32;
    scan.extwrite = 1;
    std::vector<std::byte> input;
    std::array<std::uint32_t, 2> expected{};
    unsigned transfer_psm = psm, width = 0;
    auto append = [&](unsigned value, unsigned bytes) {
      for (unsigned n = 0; n < bytes; ++n)
        input.push_back(std::byte(value >> (n * 8)));
    };
    if (psm == 0) {
      expected = {0x40112233, 0x80445566};
      width = 2;
      for (auto value : expected)
        append(value, 4);
    } else if (psm == 1) {
      expected = {0x80332211, 0x80332211};
      width = 8;
      for (unsigned n = 0; n < 8; ++n)
        append(0x332211, 3);
    } else if (psm == 0x12) {
      expected = {0x80aa5511, 0x80664422};
      width = 4;
      transfer_psm = 2;
      for (unsigned value : {0x5511u, 0x22aau, 0x6644u, 0u})
        append(value, 2);
    } else {
      expected = {0x800000f8, 0x0000f800};
      width = 4;
      for (unsigned value : {0x801fu, 0x03e0u, 0u, 0u})
        append(value, 2);
    }
    REQUIRE((*renderer)->upload((0x2800ULL << 32) | (1ULL << 48) |
                                    (std::uint64_t(transfer_psm) << 56),
                                32ULL << 48, width | (1ULL << 32), input));
    REQUIRE_MESSAGE((*renderer)->present(scan), (*renderer)->error());
    auto display = (*renderer)->readback();
    auto feedback = (*renderer)->read_local_memory(0x300000, 8);
    REQUIRE(display);
    REQUIRE(feedback);
    REQUIRE(display->size() == 2);
    for (unsigned x = 0; x < 2; ++x) {
      CHECK((*display)[x] == (expected[x] | 0xff000000));
      CHECK(word(*feedback, x * 4) == expected[x]);
    }
  }
  for (bool bad_source : {false, true}) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    gs::Scanout scan;
    scan.pmode = 2;
    scan.dispfb[1] = (1ULL << 9) | (std::uint64_t(bad_source ? 0x12 : 0) << 15);
    scan.display[1] = 1ULL << 32;
    scan.extwrite = !bad_source;
    scan.extbuf = 2ULL << 20;
    const auto before = (*renderer)->statistics();
    CHECK_FALSE((*renderer)->present(scan));
    const auto after = (*renderer)->statistics();
    CHECK_GS_STATISTICS(after.submissions == before.submissions);
    CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits);
    CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  }
}

TEST_CASE("Vulkan GS feedback sampling destination wrap and field stride use "
          "literal words") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  std::array<std::uint32_t, 32> source;
  for (unsigned y = 0; y < 4; ++y)
    for (unsigned x = 0; x < 8; ++x)
      source[y * 8 + x] = 0x80550000 | ((y + 1) * 0x22 << 8) | (x + 1) * 0x11;
  REQUIRE((*renderer)->upload((0x2000ULL << 32) | (1ULL << 48), 0,
                              8 | (4ULL << 32),
                              std::as_bytes(std::span(source))));
  gs::Scanout scan;
  scan.pmode = 1 | 32 | (255 << 8);
  scan.dispfb[0] = 0x200000 / 8192 | (1ULL << 9);
  scan.display[0] = (7ULL << 32) | (3ULL << 44);
  scan.extwrite = 1;
  scan.extbuf =
      0x3fff | (1ULL << 14) | (1ULL << 22) | (63ULL << 32) | (31ULL << 43);
  scan.extdata = 1 | (1ULL << 12) | (1ULL << 23) | (1ULL << 27) | (2ULL << 32) |
                 (1ULL << 44);
  REQUIRE((*renderer)->present(scan));
  auto bytes = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(bytes);
  constexpr std::array<std::uint32_t, 6> expected{
      0x80554422, 0x80554444, 0x80554466, 0x80558822, 0x80558844, 0x80558866};
  for (unsigned y = 0; y < 2; ++y)
    for (unsigned x = 0; x < 3; ++x)
      CHECK(word(*bytes, *gs::pixel_address(0, 0x3fff00, 64, 63 + x, 31 + y)) ==
            expected[y * 3 + x]);
  CHECK(word(*bytes, *gs::pixel_address(0, 0x3fff00, 64, 62, 31)) == 0);
  scan.extbuf = 0x3000 | (1ULL << 14);
  scan.extdata = (1ULL << 32) | (1ULL << 44);
  scan.smode2 = 1;
  REQUIRE((*renderer)->present(scan));
  bytes = (*renderer)->read_local_memory(0x300000, 8192);
  REQUIRE(bytes);
  for (unsigned y = 0; y < 4; ++y)
    for (unsigned x = 0; x < 2; ++x)
      CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, x, y)) ==
            (y & 1 ? 0u : source[y * 8 + x]));
  scan.field = 1;
  REQUIRE((*renderer)->present(scan));
  bytes = (*renderer)->read_local_memory(0x300000, 8192);
  REQUIRE(bytes);
  for (unsigned y = 0; y < 4; ++y)
    for (unsigned x = 0; x < 2; ++x)
      CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, x, y)) ==
            source[y * 8 + x]);
  scan.extbuf |= 1ULL << 22;
  REQUIRE((*renderer)->present(scan));
  bytes = (*renderer)->read_local_memory(0x300000, 8192);
  REQUIRE(bytes);
  CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, 0, 0)) == 0x80554411);
  CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, 0, 1)) == 0x80558811);
  scan.smode2 = 3;
  REQUIRE((*renderer)->present(scan));
  bytes = (*renderer)->read_local_memory(0x300000, 8192);
  REQUIRE(bytes);
  CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, 0, 0)) == 0x80552211);
  CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, 0, 1)) == 0x80554411);
  // The display grid has four VCK per host pixel. Feedback still samples
  // every VCK, including the two subpixels before RC2's half-pixel offset.
  std::array<std::uint32_t, 2> blue{0x80ff0000, 0x80ff0000};
  REQUIRE((*renderer)->upload((0x2100ULL << 32) | (1ULL << 48), 0,
                              2 | (1ULL << 32),
                              std::as_bytes(std::span(blue))));
  scan.smode2 = 0;
  scan.pmode = 3 | 32;
  scan.dispfb[1] = 0x210000 / 8192 | (1ULL << 9);
  scan.display[0] = (3ULL << 23) | (7ULL << 32);
  scan.display[1] = 2 | (3ULL << 23) | (7ULL << 32);
  scan.extdata = 7ULL << 32;
  REQUIRE((*renderer)->present(scan));
  auto displayed = (*renderer)->readback();
  REQUIRE(displayed);
  REQUIRE(displayed->size() == 3);
  CHECK((*displayed)[0] == 0xffff0000);
  CHECK((*displayed)[1] == 0xffff0000);
  CHECK((*displayed)[2] == 0xff000000);
  bytes = (*renderer)->read_local_memory(0x300000, 256);
  REQUIRE(bytes);
  for (unsigned x = 0; x < 8; ++x)
    CHECK(word(*bytes, *gs::pixel_address(0, 0, 64, x, 0)) ==
          (x < 2 ? 0x80000000u : 0x80ff0000u));
}

TEST_CASE("Vulkan GS maximum scanout crosses the Vulkan 1.1 dispatch limit") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  const std::vector<std::uint32_t> pixels(1024 * 1024, 0x800000ff);
  // Initialize every physical VRAM word. The larger display intentionally
  // repeats those pages; its final workgroup must consume initialized data.
  REQUIRE((*renderer)->upload(16ULL << 48, 0, 1024 | (1024ULL << 32),
                              std::as_bytes(std::span(pixels))));
  REQUIRE((*renderer)->finish());
  gs::Scanout scan;
  scan.pmode = 1;
  scan.dispfb[0] = 32ULL << 9;
  scan.display[0] = (2047ULL << 32) | (2047ULL << 44);
  const auto before = (*renderer)->statistics();
  REQUIRE_MESSAGE((*renderer)->present(scan), (*renderer)->error());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.submissions == before.submissions + 1);
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits);
  CHECK_GS_STATISTICS(after.async_submissions == before.async_submissions + 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  auto image = (*renderer)->readback();
  REQUIRE(image);
  REQUIRE(image->size() == 2048 * 2048);
  // 65535 * 64 leaves exactly 64 pixels for the second dispatch.
  CHECK((*image)[65535 * 64 - 1] == 0xff0000ff);
  CHECK((*image)[65535 * 64] == 0xff0000ff);
  CHECK(image->back() == 0xff0000ff);
  CHECK(std::all_of(image->begin(), image->end(),
                    [](auto value) { return value == 0xff0000ff; }));
}
