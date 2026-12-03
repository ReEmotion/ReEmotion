#include "gs_test_support.hpp"

TEST_CASE(
    "Vulkan GS profiling snapshots respect the compiled collection option") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  const auto before = (*renderer)->statistics();
  const std::array<std::uint32_t, 1> pixels{0x800000ff};
  REQUIRE((*renderer)->upload(1ULL << 48, 0, 1 | (1ULL << 32),
                              std::as_bytes(std::span(pixels))));
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  const auto values = [](const gs::RendererStatistics &s) {
    return std::array{s.uploaded_bytes,     s.texture_decodes, s.clut_loads,
                      s.descriptor_updates, s.submissions,     s.fence_waits,
                      s.readback_bytes};
  };
  // Repeated snapshots must not cause a submission, wait or GPU readback.
  CHECK(values((*renderer)->statistics()) == values(after));
  if (profiling::enabled()) {
    CHECK(after.uploaded_bytes == before.uploaded_bytes + 4);
    CHECK(after.submissions == before.submissions + 1);
    CHECK(after.fence_waits == before.fence_waits + 1);
    CHECK(after.readback_bytes == before.readback_bytes);
  } else {
    CHECK(values(before) == std::array<std::uint64_t, 7>{});
    CHECK(values(after) == std::array<std::uint64_t, 7>{});
  }
  auto raw = (*renderer)->read_local_memory(0, 4);
  REQUIRE(raw);
  CHECK(word(*raw, 0) == 0x800000ff);
}

TEST_CASE("Vulkan GS canonical thin triangles retain exact determinant and "
          "unsigned depth") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.primitive = 3;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.zbuf = gs_cases::depth_base / 8192;
  d.test = 0x30000;
  d.scissor_x = d.scissor_y = 64;
  d.scissor_w = d.scissor_h = 1;
  const gs::Vertex vertices[]{
      {64, 64}, {4064, 4063.9375f}, {-3936.0625f, -3936}};
  constexpr unsigned orders[6][3]{{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                  {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
  for (unsigned n = 0; n < 6; ++n) {
    for (unsigned v = 0; v < 3; ++v) {
      d.vertices[v] = vertices[orders[n][v]];
      d.vertices[v].color = 0x80402010 + n;
      d.vertices[v].z = 0xfedcba98 + n;
    }
    REQUIRE((*renderer)->draw(d));
    auto raw = (*renderer)->read_local_memory(0, 4U << 20);
    REQUIRE(raw);
    // In 1/16 units, 64000*(-64000)-63999*(-64001) = -1.
    // Both incident top-left edges include (64,64), for every winding.
    // Float products alone cancel to zero; the literal raw words must change.
    CHECK(word(*raw, 0x6000) == 0x80402010 + n);
    CHECK(word(*raw, 0x6004) == 0);
    CHECK(word(*raw, 0x107800) == 0xfedcba98 + n);
  }
}

TEST_CASE("Vulkan GS canonical raster retains literal STQ mip fog and dither "
          "attributes") {
  constexpr std::string_view names[]{
      "stq_triangle_q",      "stq_triangle_strip_q", "stq_triangle_fan_q",
      "stq_sprite_q",        "triangle_z_plane",     "triangle_strip_z",
      "triangle_fan_z",      "mip_varying_triangle", "mip_varying_strip",
      "mip_varying_fan",     "mip_sprite_q",         "fog_triangle",
      "dither_triangle_grid"};
  for (const auto name : names) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    unsigned index = 0;
    while (index < gs_cases::count && name != gs_cases::cases[index].name)
      ++index;
    REQUIRE(index < gs_cases::count);
    std::array<gs_cases::Qword, gs_cases::capacity> storage;
    gs_cases::Packet p{storage.data()};
    gs_cases::build(p, index);
    REQUIRE(p.valid);
    const auto bytes = std::as_bytes(std::span(storage).first(p.size));
    RecordingGs capture;
    gs::Core recorder(capture), core(**renderer);
    REQUIRE(recorder.gif(bytes));
    REQUIRE(core.gif(bytes));
    REQUIRE(capture.draws.size() >= 2);
    // Replay the actual parsed primitive records across FBW. The original
    // independent literal oracle is invariant under this screen translation.
    for (unsigned n = 0; n + 1 < capture.draws.size(); ++n) {
      auto draw = capture.draws[n];
      draw.scissor_x += 64;
      for (unsigned v = 0; v < draw.count; ++v)
        draw.vertices[v].x += 64;
      REQUIRE_MESSAGE((*renderer)->draw(draw), (*renderer)->error());
    }
    auto raw = (*renderer)->read_local_memory(0, 4U << 20);
    REQUIRE(raw);
    const auto color_psm = gs_cases::color_psm(index),
               zpsm = gs_cases::cases[index].psm;
    for (unsigned y = 0; y < 64; ++y)
      for (unsigned x = 0; x < 64; ++x) {
        INFO("case " << name << " pixel " << x << "," << y);
        CHECK(word(*raw, *gs::pixel_address(color_psm, 0, 64, x + 64, y),
                   color_psm == 2 || color_psm == 10 ? 2 : 4) ==
              gs_cases::expected_color(index, x, y));
        CHECK(
            word(*raw,
                 *gs::pixel_address(zpsm, gs_cases::depth_base, 64, x + 64, y),
                 zpsm == 0x32 || zpsm == 0x3a ? 2 : 4) ==
            gs_cases::expected_z(index, x, y));
      }
  }
}

TEST_CASE(
    "Vulkan GS reset commits pending canonical raster and cached image work") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  gs_cases::build_raster(
      p, 1); // Repeated-page alpha blend, followed by cached marker.
  REQUIRE(p.valid);
  REQUIRE(core.gif(std::as_bytes(
      std::span(storage).first(p.size - 2)))); // Leave FINISH unsent.
  REQUIRE(core.write(0x12001000, 0x200));
  CHECK(core.take_events() == 0);
  CHECK_FALSE((*renderer)->readback());
  auto raw = (*renderer)->read_local_memory(0, 24576);
  REQUIRE(raw);
  for (unsigned y = 0; y < 96; ++y)
    for (unsigned x = 0; x < 64; ++x)
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) ==
            (y >= 32 && y < 64 ? 0x40bf003fu : 0x407f007fu));
  gs::Draw point;
  point.primitive = 0;
  point.count = 1;
  point.frame = 1ULL << 16;
  point.scissor_w = point.scissor_h = 96;
  point.vertices[0] = {3, 70, 0, 0, 0x8000ff00};
  REQUIRE((*renderer)->draw(point));
  raw = (*renderer)->read_local_memory(0, 24576);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 3, 70)) == 0x8000ff00);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 4, 70)) == 0x407f007f);
}

TEST_CASE("Vulkan GS canonical raster orders repeated physical pages") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  std::vector<std::byte> initial(64 * 96 * 4);
  for (unsigned at = 0; at < initial.size(); at += 4) {
    initial[at] = std::byte{255};
    initial[at + 3] = std::byte{128};
  }
  gs::Draw d;
  d.primitive = 6;
  d.count = 6;
  d.frame = 1ULL << 16;
  d.scissor_w = 128;
  d.scissor_h = 64;
  d.alpha = 0x44;
  for (unsigned blend = 0; blend < 2; ++blend) {
    REQUIRE((*renderer)->reset());
    REQUIRE((*renderer)->upload(1ULL << 48, 0, 64 | (96ULL << 32), initial));
    d.blend = blend;
    d.vertices = {gs::Vertex{0, 0, 0, 0, 0x40ff0000},
                  gs::Vertex{128, 0, 0, 0, 0x40ff0000},
                  gs::Vertex{128, 64, 0, 0, 0x40ff0000},
                  gs::Vertex{0, 0, 0, 0, 0x40ff0000},
                  gs::Vertex{128, 64, 0, 0, 0x40ff0000},
                  gs::Vertex{0, 64, 0, 0, 0x40ff0000}};
    REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
    auto raw = (*renderer)->read_local_memory(0, 32768);
    REQUIRE(raw);
    // The logical 128x64 rectangle covers pages 0,1 then 1,2 with FBW=64.
    // Page 1 receives two blends; pages 0 and 2 receive exactly one.
    for (unsigned y = 0; y < 128; ++y)
      for (unsigned x = 0; x < 64; ++x) {
        const auto expected = y >= 96             ? 0u
                              : !blend            ? 0x40ff0000u
                              : y >= 32 && y < 64 ? 0x40bf003fu
                                                  : 0x407f007fu;
        INFO("blend " << blend << " physical pixel " << x << "," << y);
        CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) == expected);
      }
  }
}

TEST_CASE("Vulkan GS dirty rectangle holes preserve later canonical uploads") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.primitive = 0;
  d.count = 1;
  d.frame = 1ULL << 16;
  d.scissor_w = 64;
  d.scissor_h = 96;
  d.vertices[0] = {0, 0, 0, 0, 0x800000ff};
  REQUIRE((*renderer)->draw(d));
  d.vertices[0] = {0, 64, 0, 0, 0x80ff0000};
  REQUIRE((*renderer)->draw(d));
  constexpr std::array<std::uint32_t, 2> middle{0x8000ff00, 0x8000ffff};
  REQUIRE((*renderer)->upload(1ULL << 48, 32ULL << 48, 2 | (1ULL << 32),
                              std::as_bytes(std::span(middle))));
  d.vertices[0] = {4, 64, 0, 0, 0x80ff00ff};
  REQUIRE((*renderer)->draw(d));
  auto raw = (*renderer)->read_local_memory(0, 24576);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 0, 0)) == 0x800000ff);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 0, 32)) == 0x8000ff00);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 1, 32)) == 0x8000ffff);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 0, 64)) == 0x80ff0000);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 4, 64)) == 0x80ff00ff);
}

TEST_CASE(
    "Vulkan GS canonical raster and cached draws preserve queued aliases") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.frame = 1ULL << 16;
  d.primitive = 6;
  d.count = 6;
  d.scissor_w = 128;
  d.scissor_h = 96;
  d.alpha = 0x44;
  d.vertices = {gs::Vertex{0, 0, 0, 0, 0x800000ff},
                gs::Vertex{64, 0, 0, 0, 0x800000ff},
                gs::Vertex{64, 96, 0, 0, 0x800000ff},
                gs::Vertex{0, 0, 0, 0, 0x800000ff},
                gs::Vertex{64, 96, 0, 0, 0x800000ff},
                gs::Vertex{0, 96, 0, 0, 0x800000ff}};
  const auto before = (*renderer)->statistics();
  REQUIRE((*renderer)->draw(d)); // Dirty ordinary image; not uploaded VRAM.
  d.blend = true;
  for (auto &v : d.vertices) {
    v.x *= 2;
    v.y *= 2.f / 3;
    v.color = 0x40ff0000;
  }
  REQUIRE((*renderer)->draw(d)); // Resolve, then alias page 1 twice.
  d.primitive = 0;
  d.count = 1;
  d.blend = false;
  d.vertices[0] = {3, 70, 0, 0, 0x8000ff00};
  REQUIRE((*renderer)->draw(d)); // Reload the invalidated ordinary view.
  d.zbuf = gs_cases::depth_base / 8192;
  d.test = 0x30000;
  d.vertices[0] = {65.5f, 2.4375f, 0, 0, 0x40402010, 0xfedcba98};
  REQUIRE((*renderer)->draw(d)); // Canonical point, rounded to (66,2).
  d.test = 0;
  d.frame |= 0xff000000ULL << 32;
  d.vertices[0] = {2, 34, 0, 0, 0x80112233};
  REQUIRE((*renderer)->draw(d)); // Same physical color word through the cache.
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.submissions == before.submissions + 1);
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits + 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned y = 0; y < 96; ++y)
    for (unsigned x = 0; x < 64; ++x) {
      const auto expected = x == 3 && y == 70   ? 0x8000ff00u
                            : x == 2 && y == 34 ? 0x40112233u
                            : y >= 32 && y < 64 ? 0x40bf003fu
                                                : 0x407f007fu;
      INFO("physical pixel " << x << "," << y);
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) == expected);
    }
  CHECK(word(*raw, *gs::pixel_address(0x30, gs_cases::depth_base, 64, 66, 2)) ==
        0xfedcba98);
  CHECK(word(*raw, *gs::pixel_address(0x30, gs_cases::depth_base, 64, 65, 2)) ==
        0);
}

TEST_CASE("Vulkan GS canonical raster orders overlapping color and depth") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  std::vector<std::byte> initial(64 * 64 * 4);
  for (unsigned at = 0; at < initial.size(); at += 4)
    initial[at] = std::byte{10};
  struct Case {
    std::uint64_t test;
    std::uint32_t mask;
    bool zmask;
    std::uint32_t top, bottom;
  };
  constexpr Case cases[]{
      {0x30000, 0, false, 20, 0x40446688},
      {0x70000, 0, false, 0x40446688, 20},
      {0x30001, 0, false, 10, 10},                 // Alpha KEEP.
      {0x31001, 0, false, 0x40446688, 0x40446688}, // FB_ONLY.
      {0x32001, 0, false, 20, 20},                 // ZB_ONLY.
      {0x33001, 0, false, 0x00446688, 0x00446688}, // RGB_ONLY.
      {0x30000, 0, true, 0x40446688, 0x40446688},
      {0x30000, 0xffffffff, false, 20, 20},
      {0x30000, 0xff000000, false, 20, 0x00446688}};
  gs::Draw d;
  d.primitive = 6;
  d.count = 6;
  d.scissor_w = 64;
  d.scissor_h = 32;
  d.vertices = {gs::Vertex{0, 0, 0, 0, 0x40446688, 20},
                gs::Vertex{64, 0, 0, 0, 0x40446688, 20},
                gs::Vertex{64, 32, 0, 0, 0x40446688, 20},
                gs::Vertex{0, 0, 0, 0, 0x40446688, 20},
                gs::Vertex{64, 32, 0, 0, 0x40446688, 20},
                gs::Vertex{0, 32, 0, 0, 0x40446688, 20}};
  for (const auto c : cases) {
    REQUIRE((*renderer)->reset());
    REQUIRE((*renderer)->upload(1ULL << 48, 0, 64 | (64ULL << 32), initial));
    d.frame = (1ULL << 16) | (std::uint64_t(c.mask) << 32);
    d.zbuf = std::uint64_t(c.zmask) << 32;
    d.test = c.test;
    REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
    auto raw = (*renderer)->read_local_memory(0, 16384);
    REQUIRE(raw);
    // Z32(x,y) names CT32(x xor 32,y xor 16) within the same page.
    // The second half sees the first half's committed color, not a snapshot.
    for (unsigned y = 0; y < 64; ++y)
      for (unsigned x = 0; x < 64; ++x) {
        const auto expected = y < 16 ? c.top : y < 32 ? c.bottom : 10u;
        INFO("test " << c.test << " mask " << c.mask << " pixel " << x << ","
                     << y);
        CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) == expected);
      }
  }
}
