#include "gs_test_support.hpp"

TEST_CASE("GIF REGLIST odd padding and split packets preserve sprite state") {
  RecordingGs backend;
  gs::Core core(backend);
  std::vector<std::byte> setup;
  quadword(setup, 4ULL | (1ULL << 60), 14);
  quadword(setup, 1ULL << 16, 0x4c);
  quadword(setup, (15ULL << 16) | (15ULL << 48), 0x40);
  quadword(setup, 1, 0x46);
  quadword(setup, 6, 0);
  REQUIRE(core.gif(setup));
  std::vector<std::byte> packet;
  quadword(packet, 1ULL | (1ULL << 58) | (3ULL << 60), 0x551);
  quadword(packet, 0x80443322, 0);
  quadword(packet, 256ULL | (256ULL << 16), ~0ULL);
  // The final upper 64 bits are padding, not another register or GIF tag.
  for (std::size_t at = 0; at < packet.size(); at += 16)
    REQUIRE(core.gif(std::span(packet).subspan(at, 16)));
  REQUIRE(backend.draws.size() == 1);
  const auto &draw = backend.draws.front();
  CHECK(draw.count == 6);
  CHECK(draw.vertices[0].color == 0x80443322);
  CHECK(draw.vertices[2].x == 16);
  CHECK(draw.vertices[2].y == 16);
  CHECK(draw.scissor_w == 16);
  CHECK(draw.scissor_h == 16);
}

TEST_CASE("GIF CT24 IMAGE trims padding and FINISH commits before event") {
  RecordingGs backend;
  gs::Core core(backend);
  std::vector<std::byte> packet;
  quadword(packet, 4ULL | (1ULL << 60), 14);
  quadword(packet, (1ULL << 48) | (1ULL << 56), 0x50);
  quadword(packet, 0, 0x51);
  quadword(packet, 3ULL | (1ULL << 32), 0x52);
  quadword(packet, 0, 0x53);
  quadword(packet, 1ULL | (2ULL << 58), 0);
  REQUIRE(core.gif(packet));
  CHECK(backend.uploaded.empty());
  packet.clear();
  quadword(packet, 0x0706050403020100ULL, ~0xffULL | 8);
  REQUIRE(core.gif(packet));
  REQUIRE(backend.uploaded.size() == 9);
  for (unsigned i = 0; i < 9; ++i)
    CHECK(backend.uploaded[i] == std::byte(i));
  CHECK(core.take_events() == 0);
  packet.clear();
  quadword(packet, 1ULL | (1ULL << 60), 14);
  quadword(packet, 0, 0x61);
  REQUIRE(core.gif(packet));
  CHECK(backend.finishes == 1);
  CHECK(core.take_events() == 2);
  CHECK(core.take_events() == 0);
  packet.clear();
  quadword(packet, 1ULL | (1ULL << 60), 14);
  quadword(packet, 1, 0x53);
  REQUIRE(core.gif(packet));
  CHECK(core.readable_bytes() == 0);
  REQUIRE(core.write(0x12001040, 1));
  CHECK(core.readable_bytes() ==
        16); // Three SPSM32 pixels occupy one FIFO quadword.
  std::array<std::byte, 16> result{};
  CHECK_FALSE(
      core.read_fifo(result)); // This recording backend has no FIFO capability.
  CHECK(backend.uploaded.size() == 9);
  CHECK(backend.finishes == 1);
}

TEST_CASE(
    "GS reset and flush commit complete CT24 pixels before discarding tails") {
  for (unsigned flush = 0; flush < 2; ++flush) {
    RecordingGs backend;
    gs::Core core(backend);
    std::vector<std::byte> input;
    quadword(input, 4ULL | (1ULL << 60), 14);
    quadword(input, (1ULL << 48) | (1ULL << 56), 0x50);
    quadword(input, 0, 0x51);
    quadword(input, 8ULL | (1ULL << 32), 0x52);
    quadword(input, 0, 0x53);
    quadword(input, 2ULL | (2ULL << 58), 0);
    quadword(input, 0x0706050403020100ULL, 0x0f0e0d0c0b0a0908ULL);
    REQUIRE(core.gif(input)); // Five complete pixels, one byte of pixel six.
    CHECK(backend.uploaded.empty());
    if (flush) {
      REQUIRE(core.write(0x12001000, 0x100));
      CHECK(backend.finishes == 1);
    }
    REQUIRE(core.write(0x12001000, 0x200));
    CHECK(backend.resets == 1);
    REQUIRE(backend.ranges.size() == 1);
    CHECK(backend.ranges[0][0] == 0);
    CHECK(backend.ranges[0][1] == 5);
    REQUIRE(backend.uploaded.size() == 15);
    for (unsigned i = 0; i < 15; ++i)
      CHECK(backend.uploaded[i] == std::byte(i));
    CHECK(core.readable_bytes() == 0);
    CHECK(core.take_events() == 0);
    input.clear();
    quadword(input, 4ULL | (1ULL << 60), 14);
    quadword(input, (1ULL << 48) | (1ULL << 56), 0x50);
    quadword(input, 0, 0x51);
    quadword(input, 3ULL | (1ULL << 32), 0x52);
    quadword(input, 0, 0x53);
    quadword(input, 1ULL | (2ULL << 58), 0);
    quadword(input, 0xd7d6d5d4d3d2d1d0ULL, 0xd8);
    REQUIRE(
        core.gif(input)); // A fresh tag/transfer, with no retained old byte.
    REQUIRE(backend.uploaded.size() == 9);
    for (unsigned i = 0; i < 9; ++i)
      CHECK(backend.uploaded[i] == std::byte(0xd0 + i));
  }
}

TEST_CASE("GS points and line strips preserve provoking attributes and ADC "
          "progress") {
  RecordingGs backend;
  gs::Core core(backend);
  const auto ad = [&](unsigned reg, std::uint64_t value) {
    std::vector<std::byte> packet;
    quadword(packet, 1ULL | (1ULL << 60), 14);
    quadword(packet, value, reg);
    return core.gif(packet);
  };
  REQUIRE(ad(0x40, (63ULL << 16) | (63ULL << 48)));
  REQUIRE(ad(0, 0x80)); // AA1 has no coverage-alpha effect on points.
  REQUIRE(ad(1, 0x80443322));
  REQUIRE(ad(5, 20 | (36ULL << 16) | (0xfedcba98ULL << 32)));
  REQUIRE(backend.draws.size() == 1);
  CHECK(backend.draws.back().count == 1);
  CHECK(backend.draws.back().vertices[0].x == 1.25f);
  CHECK(backend.draws.back().vertices[0].z == 0xfedcba98);
  CHECK_FALSE(backend.draws.back().aa1);
  REQUIRE(ad(0, 2 | 128));
  REQUIRE(ad(5, 16 | (16ULL << 16)));
  REQUIRE(ad(1, 0x80112233));
  REQUIRE(ad(5, 32 | (32ULL << 16)));
  REQUIRE(backend.draws.size() == 2);
  CHECK(backend.draws.back().aa1);
  CHECK(backend.draws.back().count == 2);
  CHECK(backend.draws.back().vertices[0].color == 0x80112233);
  REQUIRE(ad(0xd, 48 | (48ULL << 16))); // Suppress, but advance strip.
  REQUIRE(ad(5, 64 | (64ULL << 16)));
  REQUIRE(backend.draws.size() == 3);
  CHECK(backend.draws.back().vertices[0].x == 3);
  CHECK(backend.draws.back().vertices[1].x == 4);
  REQUIRE(ad(0, 1 | 8)); // Independent Gouraud line list.
  REQUIRE(ad(1, 0x800000ff));
  REQUIRE(ad(5, 80));
  CHECK(backend.draws.size() == 3);
  REQUIRE(ad(1, 0x80ff0000));
  REQUIRE(ad(5, 96));
  REQUIRE(backend.draws.size() == 4);
  CHECK(backend.draws.back().vertices[0].color == 0x800000ff);
  CHECK(backend.draws.back().vertices[1].color == 0x80ff0000);
  REQUIRE(ad(5, 112));
  CHECK(backend.draws.size() == 4);
}

TEST_CASE("GS page/block/column byte addresses") {
  CHECK(*gs::pixel_address(0, 0, 64, 0, 0) == 0);
  CHECK(*gs::pixel_address(0, 0, 64, 1, 0) == 4);
  CHECK(*gs::pixel_address(0, 0, 64, 2, 0) == 16);
  CHECK(*gs::pixel_address(0, 0, 64, 0, 1) == 8);
  CHECK(*gs::pixel_address(0, 0, 64, 8, 0) == 256);
  CHECK(*gs::pixel_address(0, 0, 64, 0, 32) == 8192);
  CHECK(*gs::pixel_address(1, 0, 64, 0, 32) == 8192);
  CHECK(*gs::pixel_address(2, 0, 64, 2, 0) == 16);
  CHECK(*gs::pixel_address(0x30, 0, 64, 0, 0) == 6144);
  CHECK(*gs::pixel_address(0x31, 0, 64, 1, 0) == 6148);
  CHECK(*gs::pixel_address(0x32, 0, 64, 32, 0) == 4096);
  CHECK(*gs::pixel_address(0x3a, 0, 64, 32, 0) == 2048);
  CHECK(*gs::pixel_address(0x32, 0, 64, 0, 64) == 14336);
  CHECK(*gs::pixel_address(0x30, 0x800, 64, 0, 0) == 0x1000);
  CHECK(*gs::pixel_address(0x30, 0x3fff00, 64, 0, 0) == 0x3fe700);
  CHECK(*gs::pixel_address(0x3a, 0x3fff00, 64, 32, 0) == 0x1700);
  CHECK_FALSE(gs::pixel_address(18, 0, 64, 0, 0));
  CHECK_FALSE(gs::pixel_address(0, 0, 0, 0, 0));
}

TEST_CASE("GS MTBA writes only three width-derived levels on TEX0") {
  RecordingGs backend;
  gs::Core core(backend);
  const auto ad = [&](unsigned reg, std::uint64_t value) {
    std::vector<std::byte> packet;
    quadword(packet, 1ULL | (1ULL << 60), 14);
    quadword(packet, value, reg);
    return core.gif(packet);
  };
  REQUIRE(ad(0x40, (7ULL << 16) | (7ULL << 48)));
  REQUIRE(ad(0, 0));
  REQUIRE(ad(0x14, 1u << 9));
  REQUIRE(ad(0x36, 0x0123456789abcdefULL));
  const auto capture = [&](std::uint64_t tex0) {
    REQUIRE(ad(6, tex0));
    REQUIRE(ad(5, 0));
    REQUIRE_FALSE(backend.draws.empty());
  };
  capture(0x2000 | (7ULL << 14) | (6ULL << 26) | (3ULL << 30));
  CHECK(backend.draws.back().miptbp[0] == 0x0060540605006040ULL);
  CHECK(backend.draws.back().miptbp[1] == 0x0123456789abcdefULL);
  capture(0x3ffe | (2ULL << 20) | (5ULL << 26));
  CHECK(backend.draws.back().miptbp[0] == 0x0040090400804006ULL);
  capture(0x3000 | (0x14ULL << 20) | (5ULL << 26));
  CHECK(backend.draws.back().miptbp[0] == 0x0070040700307002ULL);
  capture(0x1000 | (0x1bULL << 20) | (9ULL << 26));
  CHECK(backend.draws.back().miptbp[0] == 0x0065000a40012000ULL);
  capture(0 | (0x14ULL << 20) | (10ULL << 26));
  CHECK(backend.draws.back().miptbp[0] == 0x008a8010a0020800ULL);
  // Depth, too-wide high-index and too-narrow textures do not trigger MTBA.
  for (auto tex0 : {(0x30ULL << 20) | (6ULL << 26),
                    (0x1bULL << 20) | (10ULL << 26), 4ULL << 26}) {
    capture(tex0);
    CHECK(backend.draws.back().miptbp[0] == 0x008a8010a0020800ULL);
  }
  REQUIRE(ad(0x34, 0x0123456789abcdefULL));
  REQUIRE(ad(0x16, 1ULL << 20)); // TEX2 must not regenerate MTBA.
  REQUIRE(ad(5, 0));
  CHECK(backend.draws.back().miptbp[0] == 0x0123456789abcdefULL);
  REQUIRE(ad(0x14, 0));
  capture(0x2000 | (6ULL << 26));
  REQUIRE(ad(0x14, 1u << 9));
  REQUIRE(ad(5, 0)); // Enabling MTBA alone has no retroactive effect.
  CHECK(backend.draws.back().miptbp[0] == 0x0123456789abcdefULL);
  REQUIRE(ad(0x41, (7ULL << 16) | (7ULL << 48)));
  REQUIRE(ad(0x15, 1u << 9));
  REQUIRE(ad(7, 0x2000 | (6ULL << 26)));
  REQUIRE(ad(0, 1u << 9));
  REQUIRE(ad(5, 0));
  CHECK(backend.draws.back().miptbp[0] == 0x0060540605006040ULL);
  REQUIRE(ad(0, 0));
  REQUIRE(ad(5, 0));
  CHECK(backend.draws.back().miptbp[0] == 0x0123456789abcdefULL);
}

TEST_CASE("GS indexed bit addresses preserve nibbles and high lanes") {
  struct Literal {
    unsigned psm, x, y, byte, shift, bits;
  };
  const Literal cases[]{{0x13, 0, 2, 33, 0, 8},     {0x13, 0, 4, 96, 0, 8},
                        {0x13, 0, 16, 512, 0, 8},   {0x13, 128, 0, 8192, 0, 8},
                        {0x14, 0, 2, 32, 4, 4},     {0x14, 8, 0, 1, 0, 4},
                        {0x14, 16, 0, 2, 0, 4},     {0x14, 0, 16, 256, 0, 4},
                        {0x14, 0, 128, 8192, 0, 4}, {0x1b, 0, 0, 3, 0, 8},
                        {0x24, 0, 0, 3, 0, 4},      {0x2c, 0, 0, 3, 4, 4}};
  for (auto c : cases) {
    auto location = gs::pixel_location(
        c.psm, 0, c.psm == 0x13 || c.psm == 0x14 ? 128 : 64, c.x, c.y);
    REQUIRE(location);
    CHECK(location->byte_offset == c.byte);
    CHECK(location->bit_shift == c.shift);
    CHECK(location->bit_width == c.bits);
  }
  CHECK(*gs::pixel_address(10, 0, 64, 32, 0) == 4096);
  CHECK_FALSE(gs::pixel_address(0x14, 0, 128, 0, 0));
  CHECK(gs::pixel_location(0x13, 0, 64, 0, 64)->byte_offset == 0);
  CHECK(gs::pixel_location(0x13, 0, 128, 0, 64)->byte_offset == 8192);
  CHECK(gs::pixel_location(0x14, 0, 64, 0, 128)->byte_offset == 0);
  CHECK(*gs::pixel_address(0, 0x3fff00, 64, 8, 0) == 0);
  CHECK(*gs::pixel_address(0, 0, 64, 0, 16384) == 0);
}

TEST_CASE(
    "GS CLD is ordered at TEX0 and TEX2 writes and shared across contexts") {
  RecordingGs backend;
  gs::Core core(backend);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  const std::uint64_t layout =
      (2ULL << 14) | (19ULL << 20) | (7ULL << 26) | (6ULL << 30);
  const auto tex = [&](unsigned cbp, unsigned cld) {
    return layout | (std::uint64_t(cbp) << 37) | (std::uint64_t(cld) << 61);
  };
  p.ad(0x1c, 0x1045);
  p.ad(6, tex(3, 2));
  p.ad(7, tex(3, 4));
  p.ad(7, tex(4, 4));
  p.ad(6, tex(4, 4));
  p.ad(0x16, (20ULL << 20) | (5ULL << 37) | (3ULL << 61));
  p.ad(0x17, (19ULL << 20) | (5ULL << 37) | (5ULL << 61));
  p.ad(6, tex(3, 1));
  p.ad(7, tex(4, 4));
  p.ad(6, (99ULL << 37) | (2ULL << 61)); // Non-indexed TEX0 cannot alter CBP0.
  p.ad(7, tex(4, 4));
  p.ad(7, tex(11, 0));
  p.ad(0x3f, 0);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  REQUIRE(backend.cluts.size() == 4);
  CHECK(backend.cluts[0].texclut == 0x1045);
  CHECK(backend.cluts[0].tex0 == tex(3, 2));
  CHECK(backend.cluts[1].tex0 == tex(4, 4));
  CHECK((backend.cluts[2].tex0 & ((1ULL << 20) - 1)) ==
        (layout & ((1ULL << 20) - 1)));
  CHECK(((backend.cluts[2].tex0 >> 26) & 255) == ((layout >> 26) & 255));
  CHECK(backend.flushes == 1);
  REQUIRE(core.write(0x12001000, 0x200));
  p.size = 0;
  p.ad(6, tex(4, 4));
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  CHECK(backend.cluts.size() == 5);
  p.size = 0;
  p.ad(6, tex(4, 6));
  CHECK_FALSE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  CHECK(backend.cluts.size() == 5);
}

TEST_CASE("GS PABE is global while FBA belongs to the selected context") {
  RecordingGs backend;
  gs::Core core(backend);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  p.ad(0x40, (63ULL << 16) | (63ULL << 48));
  p.ad(0x41, (63ULL << 16) | (63ULL << 48));
  p.ad(0x49, 1);
  p.ad(0x4a, 0);
  p.ad(0x4b, 1);
  p.ad(0x1a, 1);
  p.ad(0, 6);
  p.sprite(0);
  p.ad(0, 6 | 512);
  p.sprite(0);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  REQUIRE(backend.draws.size() == 2);
  CHECK(backend.draws[0].pabe);
  CHECK(backend.draws[1].pabe);
  CHECK_FALSE(backend.draws[0].fba);
  CHECK(backend.draws[1].fba);
}

TEST_CASE("GS reserved scan mask rejects input before a draw") {
  RecordingGs backend;
  gs::Core core(backend);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  p.ad(0x22, 1);
  p.ad(0, 6);
  p.sprite(20);
  CHECK_FALSE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  CHECK(backend.draws.empty());
}

TEST_CASE("GS unsupported STQ is rejected before drawing") {
  const auto inf = std::numeric_limits<float>::infinity();
  const auto nan = std::numeric_limits<float>::quiet_NaN();
  const std::array<std::array<float, 3>, 10> inputs{
      {{0, 0, 0},
       {0, 0, -1},
       {0, 0, std::numeric_limits<float>::denorm_min()},
       {0, 0, inf},
       {0, 0, nan},
       {inf, 0, 1},
       {0, nan, 1},
       {2048, 0, 1},
       {0, -2048, 1},
       {1, 1, std::numeric_limits<float>::min()}}};
  for (auto [s, t, q] : inputs) {
    RecordingGs backend;
    gs::Core core(backend);
    std::vector<std::byte> packet;
    const std::pair<unsigned, std::uint64_t> values[]{
        {0x40, (63ULL << 16) | (63ULL << 48)},
        {0x4e, 1ULL << 32},
        {0x47, 0},
        {0, 22},
        {1, 0x80808080ULL | std::uint64_t(std::bit_cast<std::uint32_t>(q))
                                << 32},
        {2, std::bit_cast<std::uint32_t>(s) |
                std::uint64_t(std::bit_cast<std::uint32_t>(t)) << 32},
        {5, 0},
        {5, 1024 | (1024ULL << 16)}};
    quadword(packet, std::size(values) | (1ULL << 60), 14);
    for (auto [address, value] : values)
      quadword(packet, value, address);
    CHECK_FALSE(core.gif(packet));
    CHECK(backend.draws.empty());
  }
}

TEST_CASE("GS STQ and UV retain independent drawing contexts") {
  RecordingGs backend;
  gs::Core core(backend);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet packet{storage.data()};
  packet.ad(0x40, (31ULL << 16) | (31ULL << 48));
  packet.ad(0x41, (63ULL << 16) | (63ULL << 48));
  packet.ad(0x4c, 1ULL << 16);
  packet.ad(0x4d, (1ULL << 16) | 8);
  packet.ad(0x4e, 128 | (1ULL << 32));
  packet.ad(0x4f, 256);
  packet.ad(0x47, 0x10000);
  packet.ad(0x48, 0x50000);
  const std::uint64_t tex0 = (1ULL << 14) | (3ULL << 26) | (3ULL << 30);
  const std::uint64_t tex1 = (1ULL << 14) | (4ULL << 26) | (3ULL << 30);
  packet.ad(6, tex0);
  packet.ad(7, tex1);
  packet.ad(8, 0);
  packet.ad(9, 5);
  packet.ad(0, 6 | 16 | 512);
  packet.st(0x3f000000, 0x3e800000, 0x40000000);
  packet.xyz(0, 0, 0x80000000);
  packet.xyz(64, 64, 0x80000001);
  packet.ad(0, 6 | 16 | 256);
  packet.ad(3, 32 | (16ULL << 16));
  packet.xyz(0, 0, 0);
  packet.xyz(32, 32, 1);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(packet.size))));
  REQUIRE(backend.draws.size() == 2);
  const auto &stq = backend.draws[0], &uv = backend.draws[1];
  CHECK(stq.stq);
  CHECK(stq.frame == ((1ULL << 16) | 8));
  CHECK(stq.zbuf == 256);
  CHECK(stq.test == 0x50000);
  CHECK(stq.tex0 == tex1);
  CHECK(stq.clamp == 5);
  CHECK(stq.scissor_w == 64);
  for (const auto &v : stq.vertices) {
    CHECK(v.z == 0x80000001);
    CHECK(v.s == 0.5f);
    CHECK(v.t == 0.25f);
    CHECK(v.q == 2);
  }
  CHECK_FALSE(uv.stq);
  CHECK(uv.frame == (1ULL << 16));
  CHECK(uv.zbuf == (128 | (1ULL << 32)));
  CHECK(uv.test == 0x10000);
  CHECK(uv.tex0 == tex0);
  CHECK(uv.clamp == 0);
  CHECK(uv.scissor_w == 32);
  CHECK(uv.vertices[0].u == 2);
  CHECK(uv.vertices[0].v == 1);
}

TEST_CASE("GS streaming CT24 preserves pixel phases at the 64KiB boundary") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::vector<std::byte> initial(512 * 64 * 4);
  constexpr std::byte canary[]{std::byte{0x33}, std::byte{0x22},
                               std::byte{0x11}, std::byte{0xaa}};
  for (unsigned i = 0; i < initial.size(); ++i)
    initial[i] = canary[i % 4];
  const auto blit =
      (std::uint64_t(gs_cases::texture_base / 256) << 32) | (8ULL << 48);
  REQUIRE((*renderer)->upload(blit, 0, 512 | (64ULL << 32), initial));
  std::vector<std::byte> packet;
  quadword(packet, 4ULL | (1ULL << 60), 14);
  quadword(packet, blit | (1ULL << 56), 0x50);
  quadword(packet, 0, 0x51);
  quadword(packet, 512 | (43ULL << 32), 0x52);
  quadword(packet, 0, 0x53);
  quadword(packet, (66048 / 16) | (2ULL << 58), 0);
  constexpr std::byte rgb[]{std::byte{0x20}, std::byte{0x40}, std::byte{0x80}};
  for (unsigned i = 0; i < 66048; ++i)
    packet.push_back(rgb[i % 3]);
  REQUIRE_MESSAGE(core.gif(packet), core.error());
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned y = 0; y < 64; ++y)
    for (unsigned x = 0; x < 512; ++x)
      CHECK(word(*raw,
                 *gs::pixel_address(0, gs_cases::texture_base, 512, x, y)) ==
            (y < 43 ? 0xaa804020 : 0xaa112233));
}

TEST_CASE("GS mixed HWREG and IMAGE discard only the padded T4 nibble") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  p.image(0, gs_cases::texture_base, 64, 32, 0xaaaaaaaa);
  p.ad(0x50, (std::uint64_t(gs_cases::texture_base / 256) << 32) |
                 (1ULL << 48) | (0x14ULL << 56));
  p.ad(0x51, 0);
  p.ad(0x52, 33 | (1ULL << 32));
  p.ad(0x53, 0);
  p.ad(0x54, 0x2222222222222222ULL);
  p.ad(0x3f, 0);
  p.qword(1ULL | (2ULL << 58), 0);
  p.qword(0x3333333333333333ULL, 0xffffffffffffee33ULL);
  REQUIRE_MESSAGE(core.gif(std::as_bytes(std::span(storage).first(p.size))),
                  core.error());
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned x = 0; x < 40; ++x) {
    auto a = gs::pixel_location(0x14, gs_cases::texture_base, 64, x, 0);
    REQUIRE(a);
    CHECK(((std::to_integer<unsigned>((*raw)[a->byte_offset]) >> a->bit_shift) &
           15) == (x < 16   ? 2
                   : x < 33 ? 3
                            : 10));
  }
}

TEST_CASE(
    "GS HWREG and IMAGE share partial CT24 pixels and abort preserves prefix") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  p.image(0, gs_cases::texture_base, 8, 1, 0xaa112233);
  p.ad(0x50, (std::uint64_t(gs_cases::texture_base / 256) << 32) |
                 (1ULL << 48) | (1ULL << 56));
  p.ad(0x51, 0);
  p.ad(0x52, 8 | (1ULL << 32));
  p.ad(0x53, 0);
  p.ad(0x54, 0x4020804020804020ULL); // 20 40 80 20 40 80 20 40
  p.ad(0x3f, 0); // Publish two complete pixels, retain 20 40.
  p.qword(1ULL | (2ULL << 58), 0);
  p.qword(0x2080402080402080ULL, 0x8040208040208040ULL);
  p.ad(0x61, 0);
  REQUIRE_MESSAGE(core.gif(std::as_bytes(std::span(storage).first(p.size))),
                  core.error());
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned x = 0; x < 8; ++x)
    CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base, 64, x, 0)) ==
          0xaa804020);
  // Two more pixels commit before a direction change; the two-byte tail does
  // not.
  p.size = 0;
  p.ad(0x53, 0);
  p.ad(0x54, 0x6655446655446655ULL);
  p.ad(0x53, 3);
  REQUIRE_MESSAGE(core.gif(std::as_bytes(std::span(storage).first(p.size))),
                  core.error());
  raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base, 64, 0, 0)) ==
        0xaa446655);
  CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base, 64, 1, 0)) ==
        0xaa446655);
  CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base, 64, 2, 0)) ==
        0xaa804020);
}

TEST_CASE("GIF parser contexts resume PATH3 IMAGE after a PATH1 packet") {
  RecordingGs backend;
  gs::Core core(backend);
  std::vector<std::byte> setup;
  quadword(setup, 4ULL | (1ULL << 60), 14);
  quadword(setup, (1ULL << 48), 0x50);
  quadword(setup, 0, 0x51);
  quadword(setup, 8ULL | (1ULL << 32), 0x52);
  quadword(setup, 0, 0x53);
  quadword(setup, 2ULL | (2ULL << 58) | 0x8000, 0);
  REQUIRE(core.gif(3, setup));
  std::vector<std::byte> first;
  quadword(first, 0x0706050403020100, 0x0f0e0d0c0b0a0908);
  REQUIRE(core.gif(3, first));
  std::vector<std::byte> other;
  quadword(other, 1ULL | (1ULL << 60) | 0x8000, 14);
  quadword(other, 0x12345678,
           0x62); // LABEL; does not replace the transfer rectangle.
  REQUIRE(core.gif(1, other));
  std::vector<std::byte> second;
  quadword(second, 0x1716151413121110, 0x1f1e1d1c1b1a1918);
  REQUIRE(core.gif(3, second));
  REQUIRE(core.finish());
  REQUIRE(backend.ranges.size() == 2);
  CHECK(backend.ranges[0][0] == 0);
  CHECK(backend.ranges[1][0] == 4);
  REQUIRE(backend.uploaded.size() == 16);
  for (unsigned i = 0; i < 16; ++i)
    CHECK(backend.uploaded[i] == std::byte(16 + i));
  core.reset_gif();
  std::vector<std::byte> end;
  quadword(end, 1ULL | (1ULL << 60) | 0x8000, 14);
  quadword(end, 0, 0x61);
  REQUIRE(core.gif(3, end));
  CHECK(core.take_events() == 2);
}
