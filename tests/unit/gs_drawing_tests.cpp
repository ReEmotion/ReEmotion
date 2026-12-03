#include "gs_test_support.hpp"
#include "reemotion/support/binary_profiling.hpp"
#include <filesystem>

TEST_CASE(
    "Vulkan GS resource slots preserve queued uploads and drain on finish") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Scanout scan;
  scan.pmode = 1 | (1u << 5) | (255u << 8);
  scan.dispfb[0] = 1ULL << 9;
  scan.display[0] = (63ULL << 32) | (31ULL << 44);
  std::array<std::uint32_t, 64 * 32> input{};
  REQUIRE((*renderer)->present(scan));
  REQUIRE((*renderer)->finish());
  const auto before = (*renderer)->statistics();
  for (unsigned field = 0; field < 17; ++field) {
    for (unsigned i = 0; i < input.size(); ++i)
      input[i] = 0x80000000 | ((field + 1) << 16) | i;
    REQUIRE((*renderer)->upload(1ULL << 48, 0, 64 | (32ULL << 32),
                                std::as_bytes(std::span(input))));
    REQUIRE((*renderer)->present(scan));
    if (!field && profiling::enabled()) {
      const auto first = (*renderer)->statistics();
      CHECK(first.async_submissions == before.async_submissions + 1);
      CHECK(first.fence_waits == before.fence_waits);
    }
    // The caller owns no outstanding host source after upload returns.
    input.fill(0xdeadbeef);
  }
  REQUIRE((*renderer)->finish());
  const auto finished = (*renderer)->statistics();
  REQUIRE((*renderer)->finish()); // No new recording: still a completion fence.
  CHECK((*renderer)->statistics().submissions == finished.submissions);
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned y = 0; y < 32; ++y)
    for (unsigned x = 0; x < 64; ++x)
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) ==
            (0x80110000u | (y * 64 + x)));
  auto pixels = (*renderer)->readback();
  REQUIRE(pixels);
  for (unsigned i = 0; i < pixels->size(); ++i)
    CHECK((*pixels)[i] == (0xff110000u | i));
  REQUIRE((*renderer)->reset());
}

TEST_CASE("Vulkan GS integer draw and scanout") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
  gs::Draw d;
  d.count = 6;
  d.scissor_w = 64;
  d.scissor_h = 448;
  d.frame = 1ULL << 16;
  d.alpha = 0x44;
  d.vertices = {gs::Vertex{0, 0, 0, 0, 0x807f3511},
                gs::Vertex{64, 0, 0, 0, 0x807f3511},
                gs::Vertex{64, 448, 0, 0, 0x807f3511},
                gs::Vertex{0, 0, 0, 0, 0x807f3511},
                gs::Vertex{64, 448, 0, 0, 0x807f3511},
                gs::Vertex{0, 448, 0, 0, 0x807f3511}};
  REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
  gs::Scanout scan;
  scan.pmode =
      1 | (1u << 5) | (255u << 8); // Opaque RC1; isolate raster checks.
  scan.dispfb[0] = 1ULL << 9;
  scan.display[0] = (63ULL << 32) | (447ULL << 44);
  REQUIRE_MESSAGE((*renderer)->present(scan), (*renderer)->error());
  auto pixels = (*renderer)->readback();
  REQUIRE(pixels);
  REQUIRE(pixels->size() == 64 * 448);
  for (auto p : *pixels)
    CHECK(p == 0xff7f3511);
  // Source alpha 0x40 is half intensity in GS's /128 equation.
  for (auto &v : d.vertices)
    v.color = 0x40ff0000;
  d.blend = true;
  d.alpha = 0x44;
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->present(scan));
  pixels = (*renderer)->readback();
  REQUIRE(pixels);
  CHECK((*pixels)[100] == 0xffbf1a08);
}

TEST_CASE("Vulkan GS overlapping primitives preserve order, masks and alpha "
          "failure") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
  if (!renderer)
    return;
  gs::Draw d;
  d.count = 6;
  d.scissor_w = d.scissor_h = 64;
  d.frame = 1ULL << 16;
  d.blend = true;
  d.alpha = 0x44;
  // Both primitives cover the same pixels in ONE draw: red first, blue second.
  // Reversing destination read/modify/write order changes the expected color.
  d.vertices = {
      gs::Vertex{0, 0, 0, 0, 0x400000ff},  gs::Vertex{64, 0, 0, 0, 0x400000ff},
      gs::Vertex{0, 64, 0, 0, 0x400000ff}, gs::Vertex{0, 0, 0, 0, 0x40ff0000},
      gs::Vertex{64, 0, 0, 0, 0x40ff0000}, gs::Vertex{0, 64, 0, 0, 0x40ff0000}};
  REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
  gs::Scanout scan;
  scan.pmode =
      1 | (1u << 5) | (255u << 8); // Opaque RC1; isolate raster checks.
  scan.dispfb[0] = 1ULL << 9;
  scan.display[0] = (63ULL << 32) | (63ULL << 44);
  REQUIRE((*renderer)->present(scan));
  auto pixels = (*renderer)->readback();
  REQUIRE(pixels);
  CHECK((*pixels)[4 * 64 + 4] == 0xff7f003f);
  CHECK((*pixels)[63 * 64 + 63] == 0xff000000);

  d.count = 3;
  d.blend = false;
  for (auto &v : d.vertices)
    v.color = 0x80abcdef;
  // Preserve red and blue, overwrite only green (and the stored alpha).
  d.frame |= 0x00ff00ffULL << 32;
  REQUIRE((*renderer)->draw(d));
  // ATST=NEVER, AFAIL=KEEP must not enter a critical section or write pixels.
  d.test = 1;
  for (auto &v : d.vertices)
    v.color = 0x80ffffff;
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->present(scan));
  pixels = (*renderer)->readback();
  REQUIRE(pixels);
  CHECK((*pixels)[4 * 64 + 4] == 0xff7fcd3f);
  // An alpha-test discard must not prevent later fragments from progressing.
  d.test = 1 | (3ULL << 12); // RGB_ONLY preserves destination alpha.
  d.frame = 1ULL << 16;
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->present(scan));
  pixels = (*renderer)->readback();
  REQUIRE(pixels);
  CHECK((*pixels)[4 * 64 + 4] == 0xffffffff);
}

TEST_CASE(
    "Vulkan GS point rounding and line diamond coverage use literal pixels") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 8;
  d.alpha = 0x44;
  const std::array<std::byte, 256> zero{};
  struct Line {
    float ax, ay, bx, by;
    std::array<unsigned, 8> pixels;
  };
  const Line lines[]{{1, 1, 5, 3, {1, 1, 2, 2, 3, 2, 4, 3}},
                     {5, 3, 1, 1, {5, 3, 4, 3, 3, 2, 2, 2}},
                     {1, 1, 3, 5, {1, 1, 2, 2, 2, 3, 3, 4}},
                     {3, 5, 1, 1, {3, 5, 3, 4, 2, 3, 2, 2}},
                     {1, 5, 5, 3, {1, 5, 2, 5, 3, 4, 4, 4}},
                     {5, 3, 1, 5, {5, 3, 4, 4, 3, 4, 2, 5}},
                     {5, 1, 3, 5, {5, 1, 5, 2, 4, 3, 4, 4}},
                     {3, 5, 5, 1, {3, 5, 4, 4, 4, 3, 5, 2}}};
  for (unsigned shift : {0u, 64u})
    for (const auto &line : lines) {
      d.scissor_x = shift;
      REQUIRE((*renderer)->reset());
      REQUIRE((*renderer)->upload(1ULL << 48, std::uint64_t(shift) << 32,
                                  8 | (8ULL << 32), zero));
      d.primitive = 1;
      d.count = 2;
      d.vertices[0] = {line.ax + shift, line.ay, 0, 0, 0x80402010, 0xfedcba98};
      d.vertices[1] = {line.bx + shift, line.by, 0, 0, 0x80402010, 0xfedcba98};
      REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
      auto raw = (*renderer)->read_local_memory(0, 16384);
      REQUIRE(raw);
      for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) {
          bool covered = false;
          for (unsigned p = 0; p < 4; ++p)
            covered |= line.pixels[p * 2] == x && line.pixels[p * 2 + 1] == y;
          INFO("shift " << shift << " line " << line.ax << "," << line.ay
                        << " to " << line.bx << "," << line.by << " pixel " << x
                        << "," << y);
          CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x + shift, y)) ==
                (covered ? 0x80402010u : 0u));
        }
    }
  REQUIRE((*renderer)->reset());
  REQUIRE((*renderer)->upload(1ULL << 48, 0, 8 | (8ULL << 32), zero));
  d.scissor_x = 0;
  d.primitive = 0;
  d.count = 1;
  d.vertices[0] = {1.5f, 2.4375f, 0, 0, 0x40402010};
  REQUIRE((*renderer)->draw(d));
  auto raw = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 2, 2)) == 0x40402010);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 1, 2)) == 0);
  d.primitive = 1;
  d.count = 2;
  d.vertices[0] = d.vertices[1] = {4, 4, 0, 0, 0xffffffff};
  REQUIRE((*renderer)->draw(d));
  raw = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, 0, 64, 4, 4)) == 0);
}

TEST_CASE("Vulkan GS AA line coverage replaces alpha and suppresses Z writes") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.primitive = 1;
  d.count = 2;
  d.frame = 1ULL << 16;
  d.zbuf = gs_cases::depth_base / 8192;
  d.test = 0x30000;
  d.scissor_w = d.scissor_h = 8;
  d.alpha = 0x44;
  d.aa1 = true;
  d.vertices[0] = {1, 1.25f, 0, 0, 0x80000080, 0xfedcba98};
  d.vertices[1] = {5, 1.25f, 0, 0, 0x80000080, 0xfedcba98};
  const std::array<std::byte, 256> zero{};
  for (unsigned shift : {0u, 64u})
    for (unsigned mode = 0; mode < 3; ++mode) {
      d.scissor_x = shift;
      d.vertices[0].x = float(shift + 1);
      d.vertices[1].x = float(shift + 5);
      REQUIRE((*renderer)->reset());
      REQUIRE((*renderer)->upload(1ULL << 48, std::uint64_t(shift) << 32,
                                  8 | (8ULL << 32), zero));
      d.blend = mode != 0;
      d.vertices[0].color = d.vertices[1].color =
          mode == 2 ? 0x40000080 : 0x80000080;
      REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
      auto raw = (*renderer)->read_local_memory(0, 4U << 20);
      REQUIRE(raw);
      for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) {
          const auto expected =
              x >= 1 && x < 5
                  ? (y == 1   ? (mode == 2 ? 0x40000040u : 0x60000060u)
                     : y == 2 ? (mode == 2 ? 0x40000040u : 0x1f00001fu)
                              : 0u)
                  : 0u;
          INFO("shift " << shift << " mode " << mode << " pixel " << x << ","
                        << y);
          CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x + shift, y)) ==
                expected);
          CHECK(word(*raw, *gs::pixel_address(0x30, gs_cases::depth_base, 64,
                                              x + shift, y)) == 0);
        }
    }
}

TEST_CASE("Vulkan GS line prestep extrapolates Z and rejects nonpositive Q") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.primitive = 1;
  d.count = 2;
  d.frame = 1ULL << 16;
  d.zbuf = gs_cases::depth_base / 8192;
  d.test = 0x30000;
  d.scissor_w = d.scissor_h = 8;
  d.vertices[0] = {1.25f, 1, 0, 0, 0x80402010, 8};
  d.vertices[1] = {5.25f, 1, 0, 0, 0x80402010, 16};
  REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  constexpr unsigned expected[]{7, 9, 11, 13};
  for (unsigned x = 1; x <= 4; ++x)
    CHECK(word(*raw, *gs::pixel_address(0x30, gs_cases::depth_base, 64, x,
                                        1)) == expected[x - 1]);
  d.textured = d.stq = true;
  d.vertices[0].q = .1f;
  d.vertices[1].q = 2;
  CHECK_FALSE((*renderer)->draw(d));
  CHECK((*renderer)->error().find("line STQ prestep") != std::string::npos);
  d.vertices[0].q = d.vertices[1].q = std::numeric_limits<float>::max();
  d.vertices[0].s = std::numeric_limits<float>::max();
  d.vertices[1].s = -std::numeric_limits<float>::max();
  CHECK_FALSE((*renderer)->draw(d));
  CHECK((*renderer)->error().find("line STQ prestep") != std::string::npos);
}

TEST_CASE("Vulkan GS AA triangle sides and fractional coverage retain literal "
          "boundaries") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  constexpr unsigned permutations[6][3]{{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                        {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
  constexpr const char *grids[]{"........"
                                ".IIIIIE."
                                ".IIIIE.."
                                ".IIIE..."
                                ".IIE...."
                                ".IE....."
                                ".E......"
                                "........",
                                "........"
                                "..TTTTT."
                                ".TIIIID."
                                ".TIIID.."
                                ".TIID..."
                                ".TID...."
                                ".TD....."
                                "........"};
  const std::array<std::byte, 256> clear{};
  std::array<std::byte, 256> initial_z{};
  for (unsigned at = 0; at < initial_z.size(); at += 4)
    initial_z[at] = std::byte{10};
  gs::Draw d;
  d.primitive = 3;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.zbuf = gs_cases::depth_base / 8192;
  d.test = 0x30000;
  d.alpha = 0x44;
  d.aa1 = true;
  d.scissor_w = d.scissor_h = 8;
  for (unsigned shift : {0u, 64u})
    for (unsigned shape = 0; shape < 2; ++shape)
      for (const auto &order : permutations) {
        d.scissor_x = shift;
        REQUIRE((*renderer)->reset());
        REQUIRE((*renderer)->upload(1ULL << 48, std::uint64_t(shift) << 32,
                                    8 | (8ULL << 32), clear));
        REQUIRE((*renderer)->upload(
            (std::uint64_t(gs_cases::depth_base / 256) << 32) | (1ULL << 48) |
                (0x30ULL << 56),
            std::uint64_t(shift) << 32, 8 | (8ULL << 32), initial_z));
        const float offset = shape ? .25f : 0;
        const gs::Vertex vertices[]{
            {1 + offset, 1 + offset, 0, 0, 0x80000080, 20},
            {6 + offset, 1 + offset, 0, 0, 0x80000080, 20},
            {1 + offset, 6 + offset, 0, 0, 0x80000080, 20}};
        for (unsigned n = 0; n < 3; ++n)
          d.vertices[n] = vertices[order[n]];
        for (unsigned n = 0; n < 3; ++n)
          d.vertices[n].x += shift;
        REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
        auto raw = (*renderer)->read_local_memory(0, 4U << 20);
        REQUIRE(raw);
        for (unsigned y = 0; y < 8; ++y)
          for (unsigned x = 0; x < 8; ++x) {
            const char label = grids[shape][y * 8 + x];
            const auto expected = label == 'I'   ? 0x80000080u
                                  : label == 'E' ? 0x7f00007fu
                                  : label == 'T' ? 0x5f00005fu
                                  : label == 'D' ? 0x3f00003fu
                                                 : 0;
            INFO("shift " << shift << " shape " << shape << " order "
                          << order[0] << order[1] << order[2] << " pixel " << x
                          << "," << y);
            CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x + shift, y)) ==
                  expected);
            CHECK(word(*raw, *gs::pixel_address(0x30, gs_cases::depth_base, 64,
                                                x + shift, y)) ==
                  (label == 'I' ? 20 : 10));
          }
      }
}

TEST_CASE("Vulkan GS depth and STQ cases compare literal color and Z") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
  gs::Core core(**renderer);
  CHECK_FALSE((*renderer)->read_local_memory(4U << 20, 1));
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  for (unsigned index = 0; index < gs_cases::count; ++index) {
    gs_cases::Packet packet{storage.data()};
    const bool scan = gs_cases::cases[index].kind == gs_cases::Kind::Scan;
    gs_cases::ScanScript script;
    if (scan)
      gs_cases::build_scan(
          packet, index - gs_cases::first_kind(gs_cases::Kind::Scan), script);
    else
      gs_cases::build(packet, index);
    REQUIRE(packet.valid);
    auto bytes = std::as_bytes(std::span(storage).first(packet.size));
    // FIFO accepts one quadword at a time, including STQ/RGBAQ split points.
    std::size_t at = 0;
    unsigned field = 0;
    for (unsigned n = 0; n < script.count; ++n) {
      const auto &step = script.steps[n];
      REQUIRE(core.write(0x120000d0, 0));
      for (unsigned slot : {0u, 1u, 2u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 14u})
        REQUIRE(core.write(0x12000000 + slot * 16, step.priv[slot]));
      for (; at < step.end_bytes; at += 16)
        REQUIRE_MESSAGE(core.gif(bytes.subspan(at, 16)), core.error());
      REQUIRE(core.write(0x120000d0, step.priv[13]));
      for (unsigned f = 0; f < step.fields; ++f) {
        field ^= 1;
        REQUIRE_MESSAGE(core.present(field), core.error());
      }
    }
    for (; at < bytes.size(); at += 16)
      REQUIRE_MESSAGE(core.gif(bytes.subspan(at, 16)), core.error());
    REQUIRE(check_case(**renderer, index));
    if (scan) {
      REQUIRE(check_scan_image(
          **renderer, index - gs_cases::first_kind(gs_cases::Kind::Scan)));
      std::array<std::byte, 384> fifo;
      REQUIRE(core.write(0x12001040, 1));
      REQUIRE(core.read_fifo(fifo));
      for (unsigned w = 0; w < 96; ++w)
        CHECK(word(fifo, w * 4) == gs_cases::transfer_expected_word(index, w));
      REQUIRE(core.write(0x12001040, 0));
      REQUIRE(core.write(0x120000d0, 0));
    }
  }
}

TEST_CASE("Vulkan GS queued fog and dither states remain immutable without "
          "per-draw descriptors") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.frame = (1ULL << 16) | (2ULL << 24);
  d.zbuf = gs_cases::depth_base / 8192;
  d.test = 0x30000;
  d.fog_enabled = d.dither = true;
  d.scissor_w = 2;
  d.scissor_h = 64;
  d.count = 6;
  const unsigned xs[]{0, 64, 64, 0, 64, 0}, ys[]{0, 0, 64, 0, 64, 64};
  for (unsigned n = 0; n < 6; ++n) {
    d.vertices[n].x = xs[n];
    d.vertices[n].y = ys[n];
    d.vertices[n].color = 0x80808080;
    d.vertices[n].z = 20;
  }
  d.scissor_w = 64;
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  d.scissor_w = 2;
  const auto before = (*renderer)->statistics();
  for (unsigned stripe = 0; stripe < 32; ++stripe) {
    d.scissor_x = stripe * 2;
    d.fog_color = stripe & 1 ? 0x7f00 : 0x7f;
    d.dimx = stripe & 1 ? 0x1111111111111111ULL : 0;
    d.fba = stripe & 1;
    REQUIRE((*renderer)->draw(d));
  }
  CHECK_GS_STATISTICS((*renderer)->statistics().fence_waits ==
                      before.fence_waits);
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.fence_waits == before.fence_waits + 1);
  CHECK_GS_STATISTICS(after.descriptor_updates ==
                      before.descriptor_updates + 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  auto ram = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(ram);
  for (unsigned y = 0; y < 64; ++y)
    for (unsigned x = 0; x < 64; ++x) {
      CHECK(word(*ram, *gs::pixel_address(2, 0, 64, x, y), 2) ==
            ((x / 2) & 1 ? 0x8200 : 0x800f));
      CHECK(word(*ram, *gs::pixel_address(0x30, gs_cases::depth_base, 64, x,
                                          y)) == 20);
    }
}

TEST_CASE(
    "Vulkan GS finite STQ spans normal Q exponents on both raster paths") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  constexpr std::array<std::uint32_t, 4> source{0x800000ff, 0x8000ff00,
                                                0x80ff0000, 0x80ffffff};
  REQUIRE((*renderer)->upload(
      (std::uint64_t(gs_cases::texture_base / 256) << 32) | (1ULL << 48), 0,
      4 | (1ULL << 32), std::as_bytes(std::span(source))));
  gs::Draw d;
  d.primitive = 0;
  d.count = 1;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 1;
  d.textured = d.stq = true;
  d.tex0 = gs_cases::texture_base / 256 | (1ULL << 14) | (2ULL << 26) |
           (1ULL << 34) | (1ULL << 35);
  constexpr std::uint32_t qs[]{0x7f7fffff, 0x00800000, 0x3f800000, 0x3f800000,
                               0x3f800000, 0x7f7fffff, 0x00800000};
  constexpr std::uint32_t ss[]{0x7effffff, 0x00400000, 0x3f000000, 0x80000001,
                               0x00000001, 0x80000001, 0x80000001};
  constexpr std::uint32_t expected[]{0x80ff0000, 0x80ff0000, 0x80ff0000,
                                     0x80ffffff, 0x800000ff, 0x80ffffff,
                                     0x80ffffff};
  for (unsigned shift : {0u, 64u})
    for (unsigned n = 0; n < 7; ++n) {
      d.scissor_x = shift;
      d.vertices[0] = {float(shift), 0, 0, 0, 0x80808080};
      d.vertices[0].s = std::bit_cast<float>(ss[n]);
      d.vertices[0].q = std::bit_cast<float>(qs[n]);
      REQUIRE((*renderer)->draw(d));
      auto raw = (*renderer)->read_local_memory(0, 16384);
      REQUIRE(raw);
      INFO("Q bits " << qs[n] << " shift " << shift);
      // Exact S=Q/2 and signed tiny S probe reciprocal/denormal behavior.
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift, 0)) == expected[n]);
    }
  // The common exponent must also restore the original Q in dynamic LOD.
  unsigned index = 0;
  while (index < gs_cases::count &&
         std::string_view(gs_cases::cases[index].name) != "mip_fixed_3")
    ++index;
  REQUIRE(index < gs_cases::count);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet packet{storage.data()};
  gs_cases::build(packet, index);
  REQUIRE(packet.valid);
  const auto input = std::as_bytes(std::span(storage).first(packet.size));
  RecordingGs capture;
  gs::Core recorder(capture), core(**renderer);
  REQUIRE(recorder.gif(input));
  REQUIRE(core.gif(input));
  REQUIRE_FALSE(capture.draws.empty());
  d = capture.draws.front();
  d.primitive = 0;
  d.count = 1;
  d.stq = true;
  constexpr unsigned biases[]{192, 0xfa0};
  constexpr std::uint32_t mip_expected[]{0x800000ff, 0x80808080};
  for (unsigned shift : {0u, 64u})
    for (unsigned n = 0; n < 2; ++n) {
      d.scissor_x = shift;
      d.tex1 = (6ULL << 2) | (2ULL << 6) | (std::uint64_t(biases[n]) << 32);
      d.vertices[0] = {float(shift), 0, 0, 0, 0x80808080, 20};
      d.vertices[0].q = std::bit_cast<float>(qs[n]);
      REQUIRE((*renderer)->draw(d));
      auto raw = (*renderer)->read_local_memory(0, 16384);
      REQUIRE(raw);
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift, 0)) ==
            mip_expected[n]);
    }
}

TEST_CASE("Vulkan GS varying STQ retains extreme Q endpoints and interior") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  constexpr std::array<std::uint32_t, 4> source{0x800000ff, 0x8000ff00,
                                                0x80ff0000, 0x80ffffff};
  REQUIRE((*renderer)->upload(
      (std::uint64_t(gs_cases::texture_base / 256) << 32) | (1ULL << 48), 0,
      4 | (1ULL << 32), std::as_bytes(std::span(source))));
  gs::Draw d;
  d.primitive = 3;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 3;
  d.textured = d.stq = true;
  d.tex0 = gs_cases::texture_base / 256 | (1ULL << 14) | (2ULL << 26) |
           (1ULL << 34) | (1ULL << 35);
  constexpr unsigned orders[6][3]{{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                  {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
  for (unsigned shift : {0u, 64u}) {
    d.scissor_x = shift;
    const std::array<gs::Vertex, 3> vertices{
        gs::Vertex{float(shift), 0, 0, 0, 0x80808080, 0,
                   std::bit_cast<float>(0x00400000u), 0,
                   std::bit_cast<float>(0x00800000u)},
        gs::Vertex{float(shift + 2), 0, 0, 0, 0x80808080, 0,
                   std::bit_cast<float>(0x7e7fffffu), 0,
                   std::bit_cast<float>(0x7f7fffffu)},
        gs::Vertex{float(shift), 2, 0, 0, 0x80808080, 0,
                   std::bit_cast<float>(0x7e7fffffu), 0,
                   std::bit_cast<float>(0x7f7fffffu)}};
    for (const auto &order : orders) {
      for (unsigned i = 0; i < 3; ++i)
        d.vertices[i] = vertices[order[i]];
      REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
      auto raw = (*renderer)->read_local_memory(0, 16384);
      REQUIRE(raw);
      INFO("shift " << shift << " order " << order[0] << order[1] << order[2]);
      // At the small-Q vertex S/Q=1/2; either interior sample is dominated by
      // the large-Q endpoint with S/Q=1/4. No observed emulator value is used.
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift, 0)) == 0x80ff0000);
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift + 1, 0)) ==
            0x8000ff00);
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift, 1)) == 0x8000ff00);
    }
    d.primitive = 1;
    d.count = 2;
    d.vertices[0] = vertices[0];
    d.vertices[1] = vertices[1];
    REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
    auto raw = (*renderer)->read_local_memory(0, 16384);
    REQUIRE(raw);
    CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift, 0)) == 0x80ff0000);
    CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift + 1, 0)) == 0x8000ff00);
    d.primitive = 3;
    d.count = 3;
  }
  // Dynamic LOD must use the original Q, including its exponent at the small
  // vertex, while selecting level zero at either large-Q interior sample.
  unsigned index = 0;
  while (index < gs_cases::count &&
         std::string_view(gs_cases::cases[index].name) != "mip_fixed_3")
    ++index;
  REQUIRE(index < gs_cases::count);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet packet{storage.data()};
  gs_cases::build(packet, index);
  REQUIRE(packet.valid);
  const auto input = std::as_bytes(std::span(storage).first(packet.size));
  RecordingGs capture;
  gs::Core recorder(capture), core(**renderer);
  REQUIRE(recorder.gif(input));
  REQUIRE(core.gif(input));
  REQUIRE_FALSE(capture.draws.empty());
  d = capture.draws.front();
  d.primitive = 3;
  d.count = 3;
  d.stq = true;
  d.tex1 = (6ULL << 2) | (2ULL << 6);
  d.scissor_w = d.scissor_h = 3;
  for (unsigned shift : {0u, 64u}) {
    d.scissor_x = shift;
    d.vertices[0] = {float(shift),
                     0,
                     0,
                     0,
                     0x80808080,
                     20,
                     0,
                     0,
                     std::bit_cast<float>(0x00800000u)};
    d.vertices[1] = {float(shift + 2),
                     0,
                     0,
                     0,
                     0x80808080,
                     20,
                     0,
                     0,
                     std::bit_cast<float>(0x7f7fffffu)};
    d.vertices[2] = d.vertices[1];
    d.vertices[2].x = float(shift);
    d.vertices[2].y = 2;
    for (unsigned primitive : {3u, 1u}) {
      d.primitive = primitive;
      d.count = primitive == 3 ? 3 : 2;
      REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
      auto raw = (*renderer)->read_local_memory(0, 16384);
      REQUIRE(raw);
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift, 0)) == 0x80808080);
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, shift + 1, 0)) ==
            0x800000ff);
    }
  }
}

TEST_CASE("Vulkan GS rejects invalid attributes even for clipped primitives") {
  for (bool fog : {false, true}) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    gs::Draw d;
    d.primitive = 0;
    d.count = 1;
    d.frame = 1ULL << 16;
    // Empty scissor must not bypass admission of nonfinite fog or invalid Q.
    d.stq = d.textured = !fog;
    d.fog_enabled = fog;
    d.vertices[0].q = 0;
    d.vertices[0].fog = std::numeric_limits<float>::quiet_NaN();
    const auto before = (*renderer)->statistics();
    CHECK_FALSE((*renderer)->draw(d));
    CHECK((*renderer)->error() == (fog ? "Invalid GS fog coefficient"
                                       : "Unsupported GS STQ coordinates"));
    const auto after = (*renderer)->statistics();
    CHECK_GS_STATISTICS(after.submissions == before.submissions);
    CHECK_GS_STATISTICS(after.descriptor_updates == before.descriptor_updates);
    CHECK_GS_STATISTICS(after.uploaded_bytes == before.uploaded_bytes);
  }
}

TEST_CASE("Vulkan GS line depth prestep saturates before unsigned conversion") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.primitive = 1;
  d.count = 2;
  d.frame = 1ULL << 16;
  d.test = 0x30000;
  d.scissor_w = d.scissor_h = 1;
  for (unsigned psm : {0x30u, 0x31u, 0x32u, 0x3au}) {
    d.zbuf = gs_cases::depth_base / 8192 | (std::uint64_t(psm & 15) << 24);
    for (unsigned shift : {0u, 64u})
      for (bool large : {false, true})
        for (bool positive : {false, true}) {
          const std::array<std::byte, 4> initial{std::byte{0x55}, std::byte{0},
                                                 std::byte{0}, std::byte{0}};
          const unsigned bytes = psm == 0x30 ? 4 : psm == 0x31 ? 3 : 2;
          REQUIRE((*renderer)->upload(
              (std::uint64_t(gs_cases::depth_base / 256) << 32) | (1ULL << 48) |
                  (std::uint64_t(psm) << 56),
              std::uint64_t(shift) << 32, 1 | (1ULL << 32),
              std::span(initial).first(bytes)));
          d.scissor_x = shift;
          const std::uint32_t a = large ? 0x80000001 : 0x7ffffffe,
                              b = large ? 0xffffffff : 0xfffffffe;
          d.vertices[0] = {float(shift) + (large ? .4375f : .25f),
                           0,
                           0,
                           0,
                           0x80808080,
                           positive ? b : a};
          d.vertices[1] = {float(shift) + .5f, 0, 0, 0, 0x80808080,
                           positive ? a : b};
          REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
          auto raw = (*renderer)->read_local_memory(0, 4U << 20);
          REQUIRE(raw);
          // Diamond exit includes pixel zero, with prestep -1 or -7. These
          // literal endpoints overshoot below zero or above B32; storage clamps
          // afterward.
          const std::uint32_t expected = !positive     ? 0
                                         : psm == 0x30 ? 0xffffffff
                                         : psm == 0x31 ? 0xffffff
                                                       : 0xffff;
          CHECK(
              word(*raw,
                   *gs::pixel_address(psm, gs_cases::depth_base, 64, shift, 0),
                   bytes) == expected);
        }
  }
}

TEST_CASE("GS profiling uses bounded binary records without changing pixels") {
  if (!profiling::enabled())
    return;
  char name[] = "/tmp/reemotion-gs-phases-XXXXXX";
  REQUIRE(::mkdtemp(name));
  struct CaptureFiles {
    std::filesystem::path path;
    ~CaptureFiles() {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
  } files{name};
  const auto path = files.path / "phases.reprof";
  profiling::set_capture_enabled(true);
  auto session = profiling::BinarySession::create({.path = path});
  REQUIRE(session);
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 64;
  d.vertices[0] = {0, 0, 0, 0, 0x807f3511};
  d.vertices[1] = {64, 0, 0, 0, 0x807f3511};
  d.vertices[2] = {0, 64, 0, 0, 0x807f3511};
  const auto before = (*renderer)->statistics();
  for (unsigned i = 0; i < 80; ++i) {
    REQUIRE((*renderer)->draw(d));
    REQUIRE((*renderer)->texture_flush());
  }
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK(after.primitives - before.primitives == 80);
  CHECK(after.graphics_draws - before.graphics_draws == 80);
  CHECK(after.pass_ends - before.pass_ends == 1);
  CHECK(after.pipeline_binds >= before.pipeline_binds);
  CHECK((after.gpu_ranges > before.gpu_ranges ||
         after.gpu_missing > before.gpu_missing));
  CHECK(after.gpu_ranges - before.gpu_ranges <= 64);
  auto ram = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(ram);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) == 0x807f3511);
  // A recorded, unsubmitted old-generation GPU interval must never leak into
  // the next capture, even if the capture is reopened before its fence.
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->texture_flush());
  const auto stale = (*renderer)->statistics().gpu_ranges;
  profiling::set_capture_enabled(false);
  profiling::poll_capture();
  profiling::set_capture_enabled(true);
  REQUIRE((*renderer)->finish());
  CHECK((*renderer)->statistics().gpu_ranges == stale);
  profiling::set_capture_enabled(false);
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  profiling::poll_capture();
  profiling::set_capture_enabled(true);
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  REQUIRE((*session)->finish());
  profiling::set_capture_enabled(true);
}

TEST_CASE(
    "GS state cache emits changed state and restores it after command reset") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 64;
  d.vertices[0] = {0, 0, 0, 0, 0x807f3511};
  d.vertices[1] = {64, 0, 0, 0, 0x807f3511};
  d.vertices[2] = {0, 64, 0, 0, 0x807f3511};
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  const auto before = (*renderer)->statistics();
  for (unsigned i = 0; i < 1024; ++i)
    REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.graphics_draws - before.graphics_draws <= 4);
  CHECK_GS_STATISTICS(after.pipeline_binds - before.pipeline_binds == 1);
  CHECK_GS_STATISTICS(after.descriptor_binds - before.descriptor_binds == 1);
  CHECK_GS_STATISTICS(after.vertex_binds - before.vertex_binds == 1);
  CHECK_GS_STATISTICS(after.scissor_sets - before.scissor_sets == 1);
  CHECK_GS_STATISTICS(after.push_bytes - before.push_bytes == 128);
  REQUIRE((*renderer)->texture_flush());
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  const auto reset = (*renderer)->statistics();
  CHECK_GS_STATISTICS(reset.pipeline_binds - after.pipeline_binds == 1);
  CHECK_GS_STATISTICS(reset.vertex_binds - after.vertex_binds == 1);
  auto ram = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(ram);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) == 0x807f3511);
}

TEST_CASE(
    "GS bounded batches preserve overlap order and split incompatible state") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 64;
  d.vertices[0] = {0, 0, 0, 0, 0x80ff0000};
  d.vertices[1] = {64, 0, 0, 0, 0x80ff0000};
  d.vertices[2] = {0, 64, 0, 0, 0x80ff0000};
  REQUIRE((*renderer)->draw(d));
  REQUIRE((*renderer)->finish());
  d.blend = true;
  d.alpha = 0x44;
  auto set_color = [&](unsigned color) {
    for (auto &v : d.vertices)
      v.color = color;
  };
  for (auto color :
       {0x400000ffu, 0x4000ff00u, 0x40ffffffu, 0x400000ffu, 0x4000ff00u}) {
    set_color(color);
    REQUIRE((*renderer)->draw(d));
  }
  REQUIRE((*renderer)->finish());
  auto ram = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(ram);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) == 0x4027af67);
  d.blend = false;
  const auto before = (*renderer)->statistics();
  for (unsigned i = 0; i < 128; ++i) {
    d.scissor_x = i & 1;
    d.scissor_w = 64 - (i & 1);
    set_color((i & 1) ? 0x80ff0000 : 0x800000ff);
    REQUIRE((*renderer)->draw(d));
  }
  REQUIRE((*renderer)->finish());
  CHECK_GS_STATISTICS(
      (*renderer)->statistics().graphics_draws - before.graphics_draws == 128);
  ram = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(ram);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 0, 1)) == 0x800000ff);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) == 0x80ff0000);
}

TEST_CASE("GS batch capacity, source ownership and invalid suffix keep "
          "accepted prefix") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 64;
  d.vertices[0] = {0, 0, 0, 0, 0x807f3511};
  d.vertices[1] = {64, 0, 0, 0, 0x807f3511};
  d.vertices[2] = {0, 64, 0, 0, 0x807f3511};
  const auto before = (*renderer)->statistics();
  for (unsigned i = 0; i < 2050; ++i)
    REQUIRE((*renderer)->draw(d));
  // The renderer must own the copied pending vertices.
  auto valid = d;
  for (auto &v : d.vertices)
    v.color = 0;
  REQUIRE((*renderer)->finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.graphics_draws - before.graphics_draws <= 4);
  CHECK_GS_STATISTICS(after.max_batch <= 1024);
  auto ram = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(ram);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) == 0x807f3511);
  REQUIRE((*renderer)->draw(valid));
  REQUIRE((*renderer)->draw(valid));
  REQUIRE((*renderer)->draw(valid));
  const auto prefix = (*renderer)->statistics();
  valid.vertices[0].x = std::numeric_limits<float>::quiet_NaN();
  CHECK_FALSE((*renderer)->draw(valid));
  const auto failed = (*renderer)->statistics();
  CHECK_GS_STATISTICS(failed.graphics_draws == prefix.graphics_draws + 1);
  CHECK_GS_STATISTICS(failed.primitives == prefix.primitives);
}

TEST_CASE("GS pending batches precede upload, copy, palette, display and reset "
          "observations") {
  for (unsigned boundary = 0; boundary < 7; ++boundary) {
    INFO(boundary);
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    gs::Draw d;
    d.count = 3;
    d.frame = 1ULL << 16;
    d.scissor_w = d.scissor_h = 64;
    d.vertices[0] = {0, 0, 0, 0, 0x807f3511};
    d.vertices[1] = {64, 0, 0, 0, 0x807f3511};
    d.vertices[2] = {0, 64, 0, 0, 0x807f3511};
    for (unsigned i = 0; i < 3; ++i)
      REQUIRE((*renderer)->draw(d));
    const auto before = (*renderer)->statistics();
    CHECK_GS_STATISTICS(before.graphics_draws == 2);
    if (boundary == 0) {
      const std::array<std::byte, 4> pixel{std::byte{0xff}, std::byte{0},
                                           std::byte{0}, std::byte{0x80}};
      REQUIRE((*renderer)->upload(1ULL << 48, (1ULL << 32) | (1ULL << 48),
                                  1 | (1ULL << 32), pixel));
    } else if (boundary == 1) {
      const auto blit =
          (1ULL << 16) | (std::uint64_t(0x20000 / 256) << 32) | (1ULL << 48);
      REQUIRE((*renderer)->move(blit,
                                1 | (1ULL << 16) | (2ULL << 32) | (2ULL << 48),
                                1 | (1ULL << 32)));
    } else if (boundary == 2) {
      REQUIRE((*renderer)->load_clut({0x13ULL << 20, 0}));
    } else if (boundary == 3) {
      REQUIRE((*renderer)->texture_flush());
    } else if (boundary == 4) {
      gs::Scanout scan;
      scan.pmode = 1 | (1u << 5) | (255u << 8);
      scan.dispfb[0] = 1ULL << 9;
      scan.display[0] = (63ULL << 32) | (63ULL << 44);
      REQUIRE((*renderer)->present(scan));
      auto pixels = (*renderer)->readback();
      REQUIRE(pixels);
      CHECK((*pixels)[(*renderer)->width() + 1] == 0xff7f3511);
    } else if (boundary == 5) {
      REQUIRE((*renderer)->reset());
    }
    auto ram = (*renderer)->read_local_memory(0, 0x24000);
    REQUIRE(ram);
    CHECK_GS_STATISTICS((*renderer)->statistics().graphics_draws ==
                        (boundary == 4 ? 4 : 3)); // Includes direct scanout.
    CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) ==
          (boundary == 0 ? 0x800000ff : 0x807f3511));
    CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 2, 1)) == 0x807f3511);
    if (boundary == 1)
      CHECK(word(*ram, *gs::pixel_address(0, 0x20000, 64, 2, 2)) == 0x807f3511);
  }
}

TEST_CASE("GS batches retain literal B32 depth, alpha-fail and masks") {
  for (unsigned afail = 0; afail < 4; ++afail) {
    INFO(afail);
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    gs::Draw d;
    d.count = 3;
    d.frame = 1ULL << 16;
    d.zbuf = gs_cases::depth_base / 8192;
    d.scissor_w = d.scissor_h = 64;
    d.test = (1u << 16) | (1u << 17);
    d.vertices[0] = {0, 0, 0, 0, 0x807f3511, 0xfffffffe};
    d.vertices[1] = {64, 0, 0, 0, 0x807f3511, 0xfffffffe};
    d.vertices[2] = {0, 64, 0, 0, 0x807f3511, 0xfffffffe};
    REQUIRE((*renderer)->draw(d));
    REQUIRE((*renderer)->finish());
    // NEVER alpha; AFAIL affects color and Z independently. Full high unsigned
    // depths must not pass through a float or lose equality across the batch.
    d.test = (1u << 16) | (2u << 17) | 1u | (afail << 12);
    d.frame |= 0xff000000ULL << 32; // FBMASK preserves old destination alpha.
    for (auto &v : d.vertices) {
      v.color = 0x40446688;
      v.z = 0xffffffff;
    }
    for (unsigned i = 0; i < 4; ++i)
      REQUIRE((*renderer)->draw(d));
    auto ram = (*renderer)->read_local_memory(0, 4U << 20);
    REQUIRE(ram);
    const bool color = afail == 1 || afail == 3;
    const bool depth = afail == 2;
    CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) ==
          (color ? 0x80446688 : 0x807f3511));
    CHECK(
        word(*ram, *gs::pixel_address(0x30, gs_cases::depth_base, 64, 1, 1)) ==
        (depth ? 0xffffffff : 0xfffffffe));
  }
}

TEST_CASE("GS admission hint collisions still compare complete batch state") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 3;
  d.frame = 1ULL << 16;
  d.scissor_w = d.scissor_h = 64;
  d.vertices[0] = {0, 0, 0, 0, 0x807f3511};
  d.vertices[1] = {64, 0, 0, 0, 0x807f3511};
  d.vertices[2] = {0, 64, 0, 0, 0x807f3511};
  for (unsigned i = 0; i < 3; ++i)
    REQUIRE((*renderer)->draw(d));
  // FBMASK bit0 and SCISSOR.Y bit0 cancel in the admission hint only.
  // Actual state differs: row0 is excluded, destination red bit0 is retained.
  d.frame ^= 1ULL << 32;
  d.scissor_y = 1;
  for (auto &v : d.vertices)
    v.color = 0x80aabbcc;
  for (unsigned i = 0; i < 3; ++i)
    REQUIRE((*renderer)->draw(d));
  auto ram = (*renderer)->read_local_memory(0, 8192);
  REQUIRE(ram);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 0)) == 0x807f3511);
  CHECK(word(*ram, *gs::pixel_address(0, 0, 64, 1, 1)) == 0x80aabbcd);
}
