#include "gs_test_support.hpp"

TEST_CASE("Vulkan GS CT32 target sampling observes writes and rejects active "
          "aliases") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 6;
  d.frame = 1ULL << 16;
  d.scissor_w = 64;
  d.scissor_h = 512;
  d.vertices = {gs::Vertex{0, 0, 0, 0, 0x80402010},
                gs::Vertex{64, 0, 64, 0, 0x80402010},
                gs::Vertex{64, 512, 64, 512, 0x80402010},
                gs::Vertex{0, 0, 0, 0, 0x80402010},
                gs::Vertex{64, 512, 64, 512, 0x80402010},
                gs::Vertex{0, 512, 0, 512, 0x80402010}};
  REQUIRE((*renderer)->draw(d));
  const auto original = d;
  auto pattern = d;
  pattern.scissor_x = 10;
  pattern.scissor_y = 11;
  pattern.scissor_w = 4;
  pattern.scissor_h = 3;
  for (auto &v : pattern.vertices)
    v.color = 0x80112233;
  REQUIRE((*renderer)->draw(pattern));
  d.frame |= 128;
  d.textured = true;
  d.tex0 = (1ULL << 14) | (6ULL << 26) | (9ULL << 30) | (1ULL << 34) |
           (1ULL << 35); // DECAL RGBA.
  const auto before = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d));
  CHECK_GS_STATISTICS((*renderer)->statistics().target_reuses ==
                      before.target_reuses + 1);
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes ==
                      before.texture_decodes);
  const auto static_source = (*renderer)->statistics();
  for (unsigned i = 0; i < 100; ++i)
    REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->flush_draws());
  CHECK_GS_STATISTICS((*renderer)->statistics().graphics_draws <=
                      static_source.graphics_draws + 4);
  auto first = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(first);
  for (unsigned y = 0; y < 512; ++y)
    for (unsigned x = 0; x < 64; ++x)
      CHECK(word(*first, *gs::pixel_address(0, 0x100000, 64, x, y)) ==
            (x >= 10 && x < 14 && y >= 11 && y < 14 ? 0x80112233 : 0x80402010));
  auto updated = original;
  for (auto &v : updated.vertices)
    v.color = 0x80fedcba;
  REQUIRE((*renderer)->draw(updated));
  REQUIRE((*renderer)->texture_flush());
  REQUIRE((*renderer)->draw(d));
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned y = 0; y < 512; ++y)
    for (unsigned x = 0; x < 64; ++x)
      CHECK(word(*raw, *gs::pixel_address(0, 0x100000, 64, x, y)) ==
            0x80fedcba);
  const std::array<std::uint32_t, 1> upload{0x80123456};
  REQUIRE((*renderer)->upload(1ULL << 48, 0, 1 | (1ULL << 32),
                              std::as_bytes(std::span(upload))));
  const auto invalid = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d));
  CHECK_GS_STATISTICS((*renderer)->statistics().target_reuses ==
                      invalid.target_reuses);
  raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, 0x100000, 64, 0, 0)) == 0x80123456);
  CHECK(word(*raw, *gs::pixel_address(0, 0x100000, 64, 1, 0)) == 0x80fedcba);
  // The current target cannot become its own mutable sampled source.
  d.tex0 |= 0x100000 / 256;
  const auto active = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d));
  CHECK_GS_STATISTICS((*renderer)->statistics().target_reuses ==
                      active.target_reuses);
  REQUIRE((*renderer)->finish());
}

TEST_CASE("Vulkan GS CT16 textured draw") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  const std::array<std::byte, 8> texture{
      std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
      std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff}};
  REQUIRE((*renderer)->upload((4096ULL << 32) | (1ULL << 48) | (2ULL << 56), 0,
                              2ULL | (2ULL << 32), texture));
  gs::Draw d;
  d.count = 6;
  d.scissor_w = 64;
  d.scissor_h = 448;
  d.frame = (1ULL << 16) | (1ULL << 24);
  d.alpha = 0x44;
  d.blend = true;
  d.textured = true;
  d.tex0 = 4096ULL | (1ULL << 14) | (2ULL << 20) | (1ULL << 26) | (1ULL << 30) |
           (1ULL << 34);
  d.vertices = {gs::Vertex{0, 0, 0, 0, 0xffffffff},
                gs::Vertex{64, 0, 2, 0, 0xffffffff},
                gs::Vertex{64, 448, 2, 2, 0xffffffff},
                gs::Vertex{0, 0, 0, 0, 0xffffffff},
                gs::Vertex{64, 448, 2, 2, 0xffffffff},
                gs::Vertex{0, 448, 0, 2, 0xffffffff}};
  REQUIRE((*renderer)->draw(d));
  gs::Scanout scan;
  scan.pmode =
      1 | (1u << 5) | (255u << 8); // Opaque RC1; isolate raster checks.
  scan.dispfb[0] = (1ULL << 9) | (1ULL << 15);
  scan.display[0] = (63ULL << 32) | (447ULL << 44);
  REQUIRE((*renderer)->present(scan));
  auto pixels = (*renderer)->readback();
  REQUIRE(pixels);
  CHECK((*pixels)[0] == 0xffffffff);
  CHECK((*pixels)[1000] == 0xffffffff);
}

TEST_CASE("Vulkan GS maximum legal texture decode preserves its final texel") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
  const std::array<std::byte, 8> texels{
      std::byte{0x10}, std::byte{0x20}, std::byte{0x40}, std::byte{0x80},
      std::byte{0x20}, std::byte{0x40}, std::byte{0x80}, std::byte{0xc0}};
  REQUIRE((*renderer)->upload((0x200000ULL / 256 << 32) | (1ULL << 48),
                              (1022ULL << 32) | (1023ULL << 48),
                              2 | (1ULL << 32), texels));
  gs::Draw draw;
  draw.count = 6;
  draw.frame = 1ULL << 16;
  draw.zbuf = gs_cases::depth_base / 8192 | (1ULL << 32);
  draw.scissor_w = draw.scissor_h = 1;
  draw.textured = draw.stq = true;
  draw.tex0 = 0x200000ULL / 256 | (1ULL << 14) | (10ULL << 26) | (10ULL << 30) |
              (1ULL << 34) | (1ULL << 35);
  draw.clamp = 1 | (1ULL << 2);
  const float coordinate = 1023.f / 1024.f;
  draw.vertices = {gs::Vertex{0, 0}, gs::Vertex{1, 0}, gs::Vertex{1, 1},
                   gs::Vertex{0, 0}, gs::Vertex{1, 1}, gs::Vertex{0, 1}};
  for (auto &v : draw.vertices) {
    v.color = 0x80808080;
    v.s = v.t = coordinate;
  }
  const bool drawn = (*renderer)->draw(draw);
  REQUIRE_MESSAGE(drawn, (*renderer)->error());
  if (!drawn)
    return;
  auto pixels = (*renderer)->read_local_memory(0, 8);
  REQUIRE(pixels);
  CHECK(word(*pixels, 0) == 0xc0804020);
  CHECK(word(*pixels, 4) == 0);
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes == 1);
}

TEST_CASE("Vulkan GS region coordinates retain declared texture dimensions") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  std::array<std::uint32_t, 8 * 8> pixels;
  for (unsigned y = 0; y < 8; ++y)
    for (unsigned x = 0; x < 8; ++x)
      pixels[y * 8 + x] = 0x80000000 | (y << 8) | x;
  REQUIRE((*renderer)->upload(
      (std::uint64_t(gs_cases::texture_base / 256) << 32) | (1ULL << 48), 0,
      8 | (8ULL << 32), std::as_bytes(std::span(pixels))));
  gs::Draw d;
  d.primitive = 0;
  d.count = 1;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 8;
  d.textured = true;
  d.tex0 = gs_cases::texture_base / 256 | (1ULL << 14) | (2ULL << 26) |
           (2ULL << 30) | (1ULL << 34) | (1ULL << 35);
  d.vertices[0] = {0, 0, 0, 0, 0x80808080};
  struct Case {
    unsigned u, v;
    std::uint64_t clamp;
    std::uint32_t expected;
    bool stq;
  };
  constexpr Case cases[]{{0, 0,
                          2 | (2ULL << 2) | (4ULL << 4) | (6ULL << 14) |
                              (4ULL << 24) | (6ULL << 34),
                          0x80000404, false},
                         {7, 7,
                          2 | (2ULL << 2) | (4ULL << 4) | (6ULL << 14) |
                              (4ULL << 24) | (6ULL << 34),
                          0x80000606, false},
                         {5, 5,
                          3 | (3ULL << 2) | (2ULL << 4) | (4ULL << 14) |
                              (2ULL << 24) | (4ULL << 34),
                          0x80000404, false},
                         {7, 7,
                          3 | (3ULL << 2) | (2ULL << 4) | (4ULL << 14) |
                              (2ULL << 24) | (4ULL << 34),
                          0x80000606, false},
                         {5, 5,
                          2 | (2ULL << 2) | (4ULL << 4) | (6ULL << 14) |
                              (4ULL << 24) | (6ULL << 34),
                          0x80000505, true},
                         {7, 7, 0, 0x80000303, false},
                         {7, 7, 5, 0x80000303, false}};
  for (const auto c : cases) {
    d.clamp = c.clamp;
    d.stq = c.stq;
    d.vertices[0].u = c.u;
    d.vertices[0].v = c.v;
    d.vertices[0].s = c.u / 4.f;
    d.vertices[0].t = c.v / 4.f;
    REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
    auto raw = (*renderer)->read_local_memory(0, 4);
    REQUIRE(raw);
    INFO("coordinates " << c.u << "," << c.v << " clamp " << c.clamp << " STQ "
                        << c.stq);
    CHECK(word(*raw, 0) == c.expected);
  }
}

TEST_CASE(
    "Vulkan GS indexed region tails decode compact and wide allocations") {
  for (auto mode :
       {gs::IndexCacheStorage::automatic, gs::IndexCacheStorage::r32_uint}) {
    auto renderer = gs::VulkanRenderer::create(nullptr, mode);
    REQUIRE(renderer);
    gs::Core core(**renderer);
    std::array<gs_cases::Qword, gs_cases::capacity> storage;
    for (unsigned psm : {0x13u, 0x14u, 0x1bu, 0x24u, 0x2cu}) {
      gs_cases::Packet p{storage.data()};
      gs_cases::mip_palette(p);
      p.image(psm, gs_cases::texture_base, 8, 8, 3);
      REQUIRE(p.valid);
      REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
      gs::Draw d;
      d.primitive = 0;
      d.count = 1;
      d.frame = 1ULL << 16;
      d.scissor_w = d.scissor_h = 1;
      d.textured = true;
      const unsigned pitch = psm == 0x13 || psm == 0x14 ? 128 : 64;
      d.tex0 = gs_cases::texture_base / 256 |
               (std::uint64_t(pitch / 64) << 14) | (std::uint64_t(psm) << 20) |
               (2ULL << 26) | (2ULL << 30) | (1ULL << 34) | (1ULL << 35) |
               (std::uint64_t(gs_cases::palette_a / 256) << 37);
      d.clamp = 2 | (2ULL << 2) | (6ULL << 4) | (6ULL << 14) | (6ULL << 24) |
                (6ULL << 34);
      REQUIRE((*renderer)->load_clut({d.tex0, 0}));
      for (unsigned shift : {0u, 64u}) {
        d.scissor_x = shift;
        d.vertices[0] = {float(shift), 0, 0, 0, 0x80808080};
        REQUIRE((*renderer)->draw(d));
        auto raw = (*renderer)->read_local_memory(0, 16384);
        REQUIRE(raw);
        INFO("storage " << unsigned(mode) << " psm " << psm << " shift "
                        << shift);
        // The final texel in a 7x7 decode is the sole byte in its last packed
        // word. It must name CLUT entry 3, on both raster paths/cache formats.
        CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift, 0)) == 0x8000ffff);
      }
    }
  }
}

TEST_CASE(
    "Vulkan GS invalid UV and line prestep reject before texture admission") {
  for (unsigned shift : {0u, 64u})
    for (unsigned mode = 0; mode < 4; ++mode) {
      auto renderer = gs::VulkanRenderer::create();
      REQUIRE(renderer);
      gs::Draw d;
      d.primitive = mode == 3 ? 1 : 0;
      d.count = mode == 3 ? 2 : 1;
      d.frame = 1ULL << 16;
      d.scissor_x = shift;
      d.scissor_w = d.scissor_h = 8;
      d.textured = true;
      d.tex0 = gs_cases::texture_base / 256 | (1ULL << 14) | (2ULL << 26);
      d.vertices[0] = {float(shift), 0};
      if (mode == 3) {
        d.vertices[0] = {shift + 1.4375f, 1, 0, 0};
        d.vertices[1] = {shift + 1.5f, 1, 1023, 0};
      } else
        d.vertices[0].u = mode == 0   ? std::numeric_limits<float>::quiet_NaN()
                          : mode == 1 ? std::numeric_limits<float>::infinity()
                                      : 2048.f;
      const auto before = (*renderer)->statistics();
      CHECK_FALSE((*renderer)->draw(d));
      CHECK((*renderer)->error() == (mode == 3
                                         ? "Unsupported GS line UV prestep"
                                         : "Unsupported GS UV coordinates"));
      const auto after = (*renderer)->statistics();
      CHECK_GS_STATISTICS(after.texture_decodes == before.texture_decodes);
      CHECK_GS_STATISTICS(after.descriptor_updates ==
                          before.descriptor_updates);
      CHECK_GS_STATISTICS(after.submissions == before.submissions);
    }
}

TEST_CASE("Vulkan GS inverted texture regions fail before draw admission") {
  for (unsigned axis = 0; axis < 2; ++axis) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    gs::Draw d;
    d.primitive = 0;
    d.count = 1;
    d.frame = 1ULL << 16;
    d.scissor_w = d.scissor_h = 1;
    d.textured = true;
    d.tex0 = gs_cases::texture_base / 256 | (1ULL << 14);
    d.clamp = axis ? (2ULL << 2) | (7ULL << 24) | (3ULL << 34)
                   : 2 | (7ULL << 4) | (3ULL << 14);
    const auto before = (*renderer)->statistics();
    CHECK_FALSE((*renderer)->draw(d));
    CHECK((*renderer)->error() == "Inverted GS texture region clamp");
    const auto after = (*renderer)->statistics();
    CHECK_GS_STATISTICS(after.submissions == before.submissions);
    CHECK_GS_STATISTICS(after.texture_decodes == before.texture_decodes);
    CHECK_GS_STATISTICS(after.descriptor_updates == before.descriptor_updates);
    CHECK_GS_STATISTICS(after.uploaded_bytes == before.uploaded_bytes);
  }
}

TEST_CASE(
    "Vulkan GS fixed LOD materializes selected levels with stable views") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  gs::Draw d;
  d.primitive = 0;
  d.count = 1;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 8;
  d.textured = true;
  d.clamp = 5;
  d.tex0 = gs_cases::texture_base / 256 | (1ULL << 14) | (6ULL << 26) |
           (6ULL << 30) | (1ULL << 34) | (1ULL << 35);
  for (unsigned level = 0; level < 7; ++level) {
    const unsigned base = gs_cases::texture_base + level * 65536;
    p.image(0, base, std::max(2u, 64u >> level), 64u >> level,
            gs_cases::colors[level]);
    if (level)
      d.miptbp[(level - 1) / 3] |= std::uint64_t(base / 256 | (1u << 14))
                                   << (((level - 1) % 3) * 20);
  }
  REQUIRE(p.valid);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  REQUIRE((*renderer)->finish());
  const auto before = (*renderer)->statistics();
  constexpr unsigned ks[]{48, 8, 16, 80}, modes[]{2, 3, 2, 2},
      decodes[]{1, 2, 0, 1};
  constexpr std::uint32_t expected[]{0x8000ffff, 0x80007f7f, 0x8000ff00,
                                     0x80ffff00};
  for (unsigned n = 0; n < 4; ++n) {
    d.tex1 = 1 | (6ULL << 2) | (std::uint64_t(modes[n]) << 6) |
             (std::uint64_t(ks[n]) << 32);
    d.vertices[0] = {float(n), 0, 0, 0, 0x80808080};
    const auto previous = (*renderer)->statistics();
    REQUIRE((*renderer)->draw(d));
    CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes ==
                        previous.texture_decodes + decodes[n]);
  }
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.texture_decodes == before.texture_decodes + 4);
  CHECK_GS_STATISTICS(after.descriptor_updates <=
                      before.descriptor_updates + 2);
  CHECK_GS_STATISTICS(after.submissions == before.submissions + 1);
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits + 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  auto raw = (*renderer)->read_local_memory(0, 256);
  REQUIRE(raw);
  for (unsigned n = 0; n < 4; ++n)
    CHECK(word(*raw, *gs::pixel_address(0, 0, 64, n, 0)) == expected[n]);
  // Upload an unselected level, then select it: allocation is not valid data.
  p.size = 0;
  p.image(0, gs_cases::texture_base + 2 * 65536, 16, 16, 0x80402010);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  d.tex1 = 1 | (6ULL << 2) | (2ULL << 6) | (32ULL << 32);
  d.vertices[0].x = 4;
  const auto select = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d));
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes ==
                      select.texture_decodes + 1);
  // Dynamic Q admits all remaining levels and still selects literal level 3.
  d.tex1 = (6ULL << 2) | (2ULL << 6);
  d.stq = true;
  d.vertices[0].x = 5;
  d.vertices[0].q = .125f;
  REQUIRE((*renderer)->draw(d));
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes ==
                      select.texture_decodes + 3);
  raw = (*renderer)->read_local_memory(0, 256);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 4, 0)) == 0x80402010);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 5, 0)) == 0x8000ffff);
  // An 8x8 render alias may dirty mip 3's page, not mip 4's later page.
  // The cached color image is deliberately taller than the actual draw.
  gs::Draw alias;
  alias.primitive = 6;
  alias.count = 6;
  alias.frame = (gs_cases::texture_base + 3 * 65536) / 8192 | (1ULL << 16);
  alias.scissor_w = alias.scissor_h = 8;
  alias.vertices = {
      gs::Vertex{0, 0, 0, 0, 0x80402010}, gs::Vertex{8, 0, 0, 0, 0x80402010},
      gs::Vertex{8, 8, 0, 0, 0x80402010}, gs::Vertex{0, 0, 0, 0, 0x80402010},
      gs::Vertex{8, 8, 0, 0, 0x80402010}, gs::Vertex{0, 8, 0, 0, 0x80402010}};
  REQUIRE((*renderer)->draw(alias));
  d.stq = false;
  d.tex1 = 1 | (6ULL << 2) | (2ULL << 6) | (64ULL << 32);
  d.vertices[0].x = 6;
  const auto unaffected = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d));
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes ==
                      unaffected.texture_decodes);
  raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 6, 0)) == 0x80ff00ff);
  for (unsigned y = 0; y < 8; ++y)
    for (unsigned x = 0; x < 8; ++x)
      CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base + 3 * 65536,
                                          64, x, y)) == 0x80402010);
  for (unsigned y = 0; y < 4; ++y)
    for (unsigned x = 0; x < 4; ++x)
      CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base + 4 * 65536,
                                          64, x, y)) == 0x80ff00ff);
}

TEST_CASE("Vulkan GS seven mip levels retain queued fixed and Q-derived LOD") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  p.image(0, 0, 64, 64, 0);
  gs::Draw d;
  d.primitive = 6;
  d.count = 6;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 8;
  d.textured = true;
  d.tex0 = gs_cases::texture_base / 256 | (1ULL << 14) | (6ULL << 26) |
           (6ULL << 30) | (1ULL << 34) | (1ULL << 35);
  d.clamp = 5;
  for (unsigned level = 0; level < 7; ++level) {
    const unsigned base = gs_cases::texture_base + level * 65536;
    p.image(0, base, 64u >> level, 64u >> level, gs_cases::colors[level]);
    if (level)
      d.miptbp[(level - 1) / 3] |=
          std::uint64_t(base / 256 | (level & 1u ? 0 : 1u << 14))
          << (((level - 1) % 3) * 20);
  }
  REQUIRE(p.valid);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  REQUIRE((*renderer)->finish());
  constexpr std::uint32_t qbits[]{0x3f800000, 0x3f000000, 0x3e800000,
                                  0x3e000000, 0x3d800000, 0x3d000000,
                                  0x3c800000};
  for (unsigned dynamic = 0; dynamic < 2; ++dynamic) {
    const auto before = (*renderer)->statistics();
    for (unsigned level = 0; level < 7; ++level) {
      d.tex1 = (6u << 2) | (2u << 6) |
               (dynamic ? 0 : 1ULL | (std::uint64_t(level * 16) << 32));
      d.stq = dynamic;
      const gs::Vertex a{float(level), 0, 0, 0, 0x80808080},
          b{float(level + 1), 0, 0, 0, 0x80808080},
          c{float(level + 1), 8, 0, 0, 0x80808080},
          e{float(level), 8, 0, 0, 0x80808080};
      d.vertices = {a, b, c, a, c, e};
      for (auto &v : d.vertices)
        v.q = std::bit_cast<float>(qbits[level]);
      REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
    }
    REQUIRE((*renderer)->finish());
    const auto after = (*renderer)->statistics();
    CHECK_GS_STATISTICS(after.texture_decodes - before.texture_decodes ==
                        (dynamic ? 0 : 7));
    CHECK_GS_STATISTICS(after.descriptor_updates - before.descriptor_updates <=
                        2);
    CHECK_GS_STATISTICS(after.submissions == before.submissions + 1);
    CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits + 1);
    CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
    auto raw = (*renderer)->read_local_memory(0, 8192);
    REQUIRE(raw);
    for (unsigned y = 0; y < 8; ++y)
      for (unsigned x = 0; x < 8; ++x) {
        INFO("dynamic " << dynamic << " pixel " << x << "," << y);
        CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) ==
              (x < 7 ? gs_cases::colors[x] : 0));
      }
  }
  // Nearest-level half ties, negative signed K, MXL=0 and both trilinear modes.
  const std::array<std::uint64_t, 8> controls{
      1 | (6ULL << 2) | (2ULL << 6) | (7ULL << 32),
      1 | (6ULL << 2) | (2ULL << 6) | (8ULL << 32),
      1 | (6ULL << 2) | (3ULL << 6) | (8ULL << 32),
      1 | (6ULL << 2) | (5ULL << 6) | (8ULL << 32),
      1 | (6ULL << 2) | (2ULL << 6) | (0xfffULL << 32),
      1 | (5ULL << 6) | (96ULL << 32),
      1 | (6ULL << 2) | (3ULL << 6) | (96ULL << 32),
      1 | (7ULL << 2) | (2ULL << 6) | (96ULL << 32)};
  constexpr std::uint32_t expected[]{0x800000ff, 0x8000ff00, 0x80007f7f,
                                     0x80007f7f, 0x800000ff, 0x800000ff,
                                     0x80808080, 0x80808080};
  d.stq = false;
  d.primitive = 0;
  d.count = 1;
  d.vertices[0] = {0, 0, 0, 0, 0x80808080};
  for (unsigned n = 0; n < controls.size(); ++n) {
    d.tex1 = controls[n];
    REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
    auto raw = (*renderer)->read_local_memory(0, 4);
    REQUIRE(raw);
    CHECK(word(*raw, 0) == expected[n]);
  }
  p.size = 0;
  p.image(0, gs_cases::texture_base + 4 * 65536, 4, 4, 0x80402010);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  d.tex1 = 1 | (6ULL << 2) | (2ULL << 6) | (64ULL << 32);
  const auto before_reload = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes ==
                      before_reload.texture_decodes + 1);
  auto changed = (*renderer)->read_local_memory(0, 4);
  REQUIRE(changed);
  CHECK(word(*changed, 0) == 0x80402010);
  // Zero TBW also reads repeated physical page rows in a larger texture.
  p.size = 0;
  p.image(0, gs_cases::texture_base, 64, 64, 0x8000ff00);
  p.image(0, gs_cases::texture_base, 64, 32, 0x800000ff);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  d.tex0 &= ~(63ULL << 14);
  d.tex1 = 1;
  d.vertices[0].v = 40;
  REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
  auto raw = (*renderer)->read_local_memory(0, 4);
  REQUIRE(raw);
  CHECK(word(*raw, 0) == 0x800000ff);
  const auto before_rejection = (*renderer)->statistics();
  for (unsigned mode : {6u, 7u}) {
    d.tex1 = 1 | (6u << 2) | (mode << 6);
    CHECK_FALSE((*renderer)->draw(d));
    CHECK((*renderer)->error().find("Reserved GS texture minification") !=
          std::string::npos);
  }
  CHECK_GS_STATISTICS((*renderer)->statistics().submissions ==
                      before_rejection.submissions);
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes ==
                      before_rejection.texture_decodes);
}

TEST_CASE(
    "Vulkan GS all indexed formats sample CLUT with compact and wide caches") {
  for (auto storage_mode :
       {gs::IndexCacheStorage::automatic, gs::IndexCacheStorage::r32_uint}) {
    auto renderer = gs::VulkanRenderer::create(nullptr, storage_mode);
    REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
    gs::Core core(**renderer);
    std::array<gs_cases::Qword, gs_cases::capacity> storage;
    for (unsigned psm : {0x13u, 0x14u, 0x1bu, 0x24u, 0x2cu}) {
      gs_cases::Packet p{storage.data()};
      p.image(0, 0, 64, 64, 0x80112233);
      p.image(0x30, gs_cases::depth_base, 64, 64, 10);
      p.image(0, gs_cases::texture_base, 8, 8, 0xa5a1b2c3);
      p.image(psm, gs_cases::texture_base, 8, 8, 3);
      p.image(0, 0x300000, 16, 16, 0x80402010);
      p.ad(0x4c, 1ULL << 16);
      p.ad(0x4e, gs_cases::depth_base / 8192);
      p.ad(0x40, (63ULL << 16) | (63ULL << 48));
      p.ad(0x47, 0x30000);
      p.ad(6, gs_cases::texture_base / 256 |
                  ((psm == 0x13 || psm == 0x14 ? 2ULL : 1ULL) << 14) |
                  (std::uint64_t(psm) << 20) | (3ULL << 26) | (3ULL << 30) |
                  (1ULL << 34) | (1ULL << 35) |
                  (std::uint64_t(0x300000 / 256) << 37) | (1ULL << 61));
      p.ad(0x14, 1);
      p.ad(0, 6 | 16 | 256);
      p.ad(1, 0x3f80000080808080ULL);
      p.ad(3, 0);
      p.sprite(0x80000001);
      p.ad(0x61, 0);
      REQUIRE(p.valid);
      REQUIRE_MESSAGE(core.gif(std::as_bytes(std::span(storage).first(p.size))),
                      core.error());
      auto ram = (*renderer)->read_local_memory(0, 4U << 20);
      REQUIRE(ram);
      CAPTURE(psm);
      CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 8, 8)) == 0x80402010);
      CHECK(word(*ram, *gs::pixel_address(0x30, gs_cases::depth_base, 64, 8,
                                          8)) == 0x80000001);
      if (psm == 0x1b)
        CHECK(word(*ram, gs_cases::texture_base) == 0x03a1b2c3);
      if (psm == 0x24)
        CHECK(word(*ram, gs_cases::texture_base) == 0xa3a1b2c3);
      if (psm == 0x2c)
        CHECK(word(*ram, gs_cases::texture_base) == 0x35a1b2c3);
    }
  }
}

TEST_CASE("Vulkan GS rejects invalid CLUT modes and unloaded palette entries") {
  gs_cases::ClutSpec spec{0x14, 0, 0, 0, gs_cases::ClutScenario::Simple};
  const auto tex0 = gs_cases::clut_tex(spec, gs_cases::palette_a, 0, 1);
  for (const auto invalid :
       {tex0 | (1ULL << 51), tex0 | (1ULL << 55),
        (tex0 | (2ULL << 51) | (1ULL << 55) | (1ULL << 56))}) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    CHECK_FALSE((*renderer)->load_clut({invalid, 1}));
    CHECK_GS_STATISTICS((*renderer)->statistics().clut_loads == 0);
  }
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet packet{storage.data()};
  gs_cases::build_clut(packet, 0);
  RecordingGs capture;
  gs::Core core(capture);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(packet.size))));
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  CHECK_FALSE((*renderer)->draw(capture.draws.front()));
  CHECK_GS_STATISTICS((*renderer)->statistics().texture_decodes == 0);
}

TEST_CASE("Vulkan GS partial T4 uploads preserve adjacent nibbles and checked "
          "byte readback") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet packet{storage.data()};
  packet.image(0, gs_cases::texture_base, 64, 32, 0xaaaaaaaa);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(packet.size))));
  const std::array data{std::byte{0x21}, std::byte{0xf3}};
  REQUIRE(
      (*renderer)->upload((std::uint64_t(gs_cases::texture_base / 256) << 32) |
                              (2ULL << 48) | (0x14ULL << 56),
                          0, 3 | (1ULL << 32), data));
  auto ram = (*renderer)->read_local_memory(gs_cases::texture_base, 21);
  REQUIRE(ram);
  CHECK((*ram)[0] == std::byte{0xa1});
  CHECK((*ram)[4] == std::byte{0xa2});
  CHECK((*ram)[16] == std::byte{0xa3});
  CHECK((*ram)[20] == std::byte{0xaa});
  auto unaligned =
      (*renderer)->read_local_memory(gs_cases::texture_base + 1, 19);
  REQUIRE(unaligned);
  CHECK(std::equal(unaligned->begin(), unaligned->end(), ram->begin() + 1));
  CHECK((*renderer)->read_local_memory(4U << 20, 0)->empty());
  CHECK_FALSE((*renderer)->read_local_memory((4U << 20) - 1, 2));
}

TEST_CASE("Vulkan GS disjoint pages and CT24 lanes retain high-index cache") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  unsigned index = 0;
  while (index < gs_cases::count &&
         std::string_view(gs_cases::cases[index].name) != "clut_high8_canary")
    ++index;
  REQUIRE(index < gs_cases::count);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet packet{storage.data()};
  gs_cases::build(packet, index);
  const auto bytes = std::as_bytes(std::span(storage).first(packet.size));
  RecordingGs capture;
  gs::Core recorder(capture), core(**renderer);
  REQUIRE(recorder.gif(bytes));
  REQUIRE(core.gif(bytes));
  const auto before = (*renderer)->statistics();
  const std::array rgb{std::byte{0x12}, std::byte{0x34}, std::byte{0x56}};
  REQUIRE(
      (*renderer)->upload((std::uint64_t(gs_cases::texture_base / 256) << 32) |
                              (1ULL << 48) | (1ULL << 56),
                          0, 1 | (1ULL << 32), rgb));
  const std::array other{std::byte{1}, std::byte{2}, std::byte{3},
                         std::byte{4}};
  REQUIRE(
      (*renderer)->upload((std::uint64_t(0x360000 / 256) << 32) | (1ULL << 48),
                          0, 1 | (1ULL << 32), other));
  REQUIRE((*renderer)->draw(capture.draws.front()));
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.texture_decodes == before.texture_decodes);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits + 1);
  auto raw = (*renderer)->read_local_memory(gs_cases::texture_base, 4);
  REQUIRE(raw);
  CHECK(word(*raw, 0) == 0x0d563412);
}

TEST_CASE(
    "Vulkan GS DATE observes FBA from earlier fragments in the same draw") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.frame = 1ULL << 16;
  d.zbuf = gs_cases::depth_base / 8192;
  d.test = 0x34000;
  d.fba = true;
  d.scissor_w = d.scissor_h = 64;
  d.count = 6;
  for (unsigned n = 0; n < 6; ++n) {
    d.vertices[n].x = n % 3 == 1 ? 128 : 0;
    d.vertices[n].y = n % 3 == 2 ? 128 : 0;
    d.vertices[n].color = n < 3 ? 0x10446688 : 0x20010203;
    d.vertices[n].z = n < 3 ? 20 : 30;
  }
  const auto before = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits + 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  auto ram = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(ram);
  for (unsigned y = 0; y < 64; ++y)
    for (unsigned x = 0; x < 64; ++x) {
      CHECK(word(*ram, *gs::pixel_address(0, 0, 64, x, y)) == 0x90446688);
      CHECK(word(*ram, *gs::pixel_address(0x30, gs_cases::depth_base, 64, x,
                                          y)) == 20);
    }
}

TEST_CASE("Vulkan GS unaligned Z texture bases apply the absolute bank XOR") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  constexpr const char *names[]{"texture_z32", "texture_z24", "texture_z16",
                                "texture_z16s"};
  for (unsigned n = 0; n < 4; ++n) {
    unsigned index = 0;
    while (index < gs_cases::count &&
           std::string_view(gs_cases::cases[index].name) != names[n])
      ++index;
    REQUIRE(index < gs_cases::count);
    gs_cases::Packet p{storage.data()};
    gs_cases::build(p, index);
    RecordingGs capture;
    gs::Core parser(capture);
    REQUIRE(parser.gif(std::as_bytes(std::span(storage).first(p.size))));
    auto d = capture.draws.front();
    d.tex0 = (d.tex0 & ~0x3fffULL) | 0x3fff;
    p.size = 0;
    // Literal physical cell: (0x3fff00 + normal offset0) XOR0x1800.
    // A color-format upload keeps the input independent of Z addressing.
    p.image(n >= 2 ? 2 : 0, 0x3fe700, 1, 1, n >= 2 ? 0xc104 : 0xc0804020);
    REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
    REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
    auto raw = (*renderer)->read_local_memory(0, 16384);
    REQUIRE(raw);
    for (unsigned y = 0; y < 64; ++y)
      for (unsigned x = 0; x < 64; ++x)
        CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) ==
              (n == 1 ? 0x40804020 : 0xc0804020));
  }
}

TEST_CASE("Vulkan GS depth texture aliases stay on the GPU") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  gs_cases::build(p, 1);
  RecordingGs capture;
  gs::Core recorder(capture);
  REQUIRE(recorder.gif(std::as_bytes(std::span(storage).first(p.size))));
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  auto draw = capture.draws.front();
  for (auto &v : draw.vertices)
    v.z = 0xc0804020;
  REQUIRE((*renderer)->draw(draw));
  const auto before = (*renderer)->statistics();
  draw.textured = true;
  draw.zbuf |= 1ULL << 32;
  draw.tex0 = gs_cases::depth_base / 256 | (1ULL << 14) | (0x30ULL << 20) |
              (3ULL << 26) | (3ULL << 30) | (1ULL << 34) | (1ULL << 35);
  for (auto &v : draw.vertices)
    v.color = 0x80808080;
  REQUIRE((*renderer)->draw(draw));
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.texture_decodes == before.texture_decodes + 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits + 1);
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned y = 0; y < 64; ++y)
    for (unsigned x = 0; x < 64; ++x) {
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) == 0xc0804020);
      CHECK(word(*raw, *gs::pixel_address(0x30, gs_cases::depth_base, 64, x,
                                          y)) == 0xc0804020);
    }
}
