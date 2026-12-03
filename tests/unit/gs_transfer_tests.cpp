#include "gs_test_support.hpp"

TEST_CASE("Vulkan GS CT32 copy preserves exact words and untouched pixels") {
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
    v.color = 0xfedcba98;
  REQUIRE((*renderer)->draw(d));
  d.frame |= 128;
  for (auto &v : d.vertices)
    v.color = 0x12345678;
  REQUIRE((*renderer)->draw(d));
  const auto before = (*renderer)->statistics();
  const auto blit = (1ULL << 16) | (0x1000ULL << 32) | (1ULL << 48);
  const auto position = 2ULL | (3ULL << 16) | (4ULL << 32) | (5ULL << 48);
  REQUIRE((*renderer)->move(blit, position, 12 | (11ULL << 32)));
  CHECK_GS_STATISTICS((*renderer)->statistics().image_copies ==
                      before.image_copies);
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned y = 0; y < 512; ++y)
    for (unsigned x = 0; x < 64; ++x) {
      CHECK(word(*raw, *gs::pixel_address(0, 0, 64, x, y)) == 0xfedcba98);
      CHECK(word(*raw, *gs::pixel_address(0, 0x100000, 64, x, y)) ==
            (x >= 4 && x < 16 && y >= 5 && y < 16 ? 0xfedcba98 : 0x12345678));
    }
  const auto copied = (*renderer)->statistics();
  // Same physical source/destination retains ordered canonical copying.
  REQUIRE((*renderer)->move((1ULL << 16) | (1ULL << 48), position,
                            12 | (11ULL << 32)));
  CHECK_GS_STATISTICS((*renderer)->statistics().image_copies ==
                      copied.image_copies);
  REQUIRE((*renderer)->finish());
}

TEST_CASE("Vulkan GS local copy orders repeated pages across the X wrap") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  std::vector<std::byte> input(256 * 64);
  for (unsigned i = 0; i < input.size(); ++i)
    input[i] = i % 256 < 128 ? std::byte{1} : std::byte{2};
  REQUIRE((*renderer)->upload((std::uint64_t(0x200000 / 256) << 32) |
                                  (1ULL << 48) | (0x13ULL << 56),
                              0, 256 | (64ULL << 32), input));
  const auto blit = (0x200000 / 256) | (1ULL << 16) | (0x13ULL << 24) |
                    (std::uint64_t(0x300000 / 256) << 32) | (2ULL << 48) |
                    (0x13ULL << 56);
  REQUIRE((*renderer)->move(blit, 1920ULL << 32, 256 | (1024ULL << 32)));
  auto raw = (*renderer)->read_local_memory(0x300000, 31 * 8192);
  REQUIRE(raw);
  for (unsigned i = 0; i < raw->size(); ++i)
    CHECK((*raw)[i] == (i < 16 * 8192 ? std::byte{2} : std::byte{1}));
}

TEST_CASE(
    "GS FIFO padding stays bounded and small reads share one GPU prefetch") {
  for (unsigned format : {1u, 0x14u}) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE(renderer);
    gs::Core core(**renderer);
    std::array<gs_cases::Qword, gs_cases::capacity> storage;
    gs_cases::Packet p{storage.data()};
    p.image(0, gs_cases::texture_base, 64, 32, 0xaaaaaaaa);
    p.image(format, gs_cases::texture_base, 3, 1, format == 1 ? 0x804020 : 2);
    p.ad(0x50, gs_cases::texture_base / 256 | (1ULL << 16) |
                   (std::uint64_t(format) << 24));
    p.ad(0x51, 0);
    p.ad(0x52, 3 | (1ULL << 32));
    p.ad(0x53, 1);
    REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
    REQUIRE(core.write(0x12001040, 1));
    CHECK(core.readable_bytes() == 16);
    const auto before = (*renderer)->statistics();
    std::array<std::byte, 16> bytes{};
    for (unsigned at = 0; at < 16; at += 4)
      REQUIRE(core.read_fifo(std::span(bytes).subspan(at, 4)));
    constexpr unsigned char rgb[]{0x20, 0x40, 0x80, 0x20, 0x40, 0x80,
                                  0x20, 0x40, 0x80, 0,    0,    0,
                                  0,    0,    0,    0};
    constexpr unsigned char packed[]{0x22, 2, 0, 0, 0, 0, 0, 0,
                                     0,    0, 0, 0, 0, 0, 0, 0};
    for (unsigned i = 0; i < 16; ++i)
      CHECK(bytes[i] == std::byte(format == 1 ? rgb[i] : packed[i]));
    const auto after = (*renderer)->statistics();
    CHECK_GS_STATISTICS(after.fence_waits - before.fence_waits == 1);
    CHECK_GS_STATISTICS(after.readback_bytes - before.readback_bytes == 16);
    CHECK(core.readable_bytes() == 0);
    std::array<std::byte, 4> extra{std::byte{0xaa}, std::byte{0xaa},
                                   std::byte{0xaa}, std::byte{0xaa}};
    CHECK_FALSE(core.read_fifo(extra));
    for (auto b : extra)
      CHECK(b == std::byte{0xaa});
  }
}

TEST_CASE(
    "Vulkan GS guest FIFO packs every storage format across byte ranges") {
  struct Format {
    unsigned psm, width, height, value;
    std::array<unsigned char, 4> bytes;
    unsigned period;
  };
  const Format formats[]{{0, 96, 1, 0xc0804020, {0x20, 0x40, 0x80, 0xc0}, 4},
                         {1, 128, 1, 0x804020, {0x20, 0x40, 0x80, 0}, 3},
                         {2, 192, 1, 0xc104, {4, 0xc1, 0, 0}, 2},
                         {10, 192, 1, 0xc104, {4, 0xc1, 0, 0}, 2},
                         {0x30, 96, 1, 0xc0804020, {0x20, 0x40, 0x80, 0xc0}, 4},
                         {0x31, 128, 1, 0x804020, {0x20, 0x40, 0x80, 0}, 3},
                         {0x32, 192, 1, 0xc104, {4, 0xc1, 0, 0}, 2},
                         {0x3a, 192, 1, 0xc104, {4, 0xc1, 0, 0}, 2},
                         {0x13, 128, 3, 2, {2, 0, 0, 0}, 1},
                         {0x1b, 128, 3, 2, {2, 0, 0, 0}, 1},
                         {0x14, 128, 6, 2, {0x22, 0, 0, 0}, 1},
                         {0x24, 128, 6, 2, {0x22, 0, 0, 0}, 1},
                         {0x2c, 128, 6, 2, {0x22, 0, 0, 0}, 1}};
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  for (auto f : formats) {
    CAPTURE(f.psm);
    gs_cases::Packet p{storage.data()};
    p.image(f.psm, gs_cases::texture_base, f.width, f.height, f.value);
    const auto pitch = (f.width + 63) / 64;
    p.ad(0x50, gs_cases::texture_base / 256 | (std::uint64_t(pitch) << 16) |
                   (std::uint64_t(f.psm) << 24));
    p.ad(0x51, 0);
    p.ad(0x52, f.width | (std::uint64_t(f.height) << 32));
    p.ad(0x53, 1);
    REQUIRE(core.write(0x12001040, 0));
    REQUIRE_MESSAGE(core.gif(std::as_bytes(std::span(storage).first(p.size))),
                    core.error());
    REQUIRE(core.write(0x12001040, 1));
    CHECK(core.readable_bytes() == 384);
    std::array<std::byte, 384> data{};
    unsigned at = 0;
    for (unsigned n : {4, 8, 16, 32, 64, 128, 132}) {
      REQUIRE_MESSAGE(core.read_fifo(std::span(data).subspan(at, n)),
                      core.error());
      at += n;
      CHECK(core.readable_bytes() == 384 - at);
    }
    for (unsigned n = 0; n < 384; ++n)
      CHECK(data[n] == std::byte(f.bytes[n % f.period]));
  }
}

TEST_CASE(
    "GS uploads larger than VRAM retain bounded chunks and ordered wrap") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::vector<std::byte> setup;
  quadword(setup, 4ULL | (1ULL << 60), 14);
  quadword(setup,
           (std::uint64_t(gs_cases::texture_base / 256) << 32) | (32ULL << 48),
           0x50);
  quadword(setup, 0, 0x51);
  quadword(setup, 2048 | (513ULL << 32), 0x52);
  quadword(setup, 0, 0x53);
  REQUIRE(core.gif(setup));
  const auto before = (*renderer)->statistics();
  constexpr unsigned total = (4U << 20) + 8192;
  for (unsigned at = 0; at < total;) {
    const auto n = std::min(65536u, total - at);
    std::vector<std::byte> packet;
    quadword(packet, n / 16 | (2ULL << 58), 0);
    packet.resize(16 + n, at < (4U << 20) ? std::byte{0x44} : std::byte{0x88});
    REQUIRE_MESSAGE(core.gif(packet), core.error());
    at += n;
  }
  REQUIRE(core.finish());
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.uploaded_bytes - before.uploaded_bytes == total);
  CHECK_GS_STATISTICS(after.submissions - before.submissions == 1);
  CHECK_GS_STATISTICS(after.fence_waits - before.fence_waits == 1);
  CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
  CHECK_GS_STATISTICS(after.descriptor_updates - before.descriptor_updates ==
                      1);
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned x = 0; x < 2048; x += 17) {
    CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base, 2048, x,
                                        0)) == 0x88888888);
    CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base, 2048, x,
                                        1)) == 0x44444444);
  }
}

TEST_CASE(
    "Vulkan GS local copy preserves lanes and pinned same-page overlap order") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  // Eight independent literal source words; no source snapshot is supplied.
  p.ad(0x50,
       (std::uint64_t(gs_cases::texture_base / 256) << 32) | (1ULL << 48));
  p.ad(0x51, 0);
  p.ad(0x52, 8 | (1ULL << 32));
  p.ad(0x53, 0);
  p.qword(2ULL | (2ULL << 58), 0);
  p.qword(0x2222222211111111ULL, 0x4444444433333333ULL);
  p.qword(0x6666666655555555ULL, 0x8888888877777777ULL);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  const auto base = std::uint64_t(gs_cases::texture_base / 256);
  REQUIRE((*renderer)->move(base | (1ULL << 16) | (base << 32) | (1ULL << 48),
                            1ULL << 32, 7 | (1ULL << 32)));
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  constexpr unsigned expected[]{0x11111111, 0x11111111, 0x22222222, 0x33333333,
                                0x44444444, 0x55555555, 0x66666666, 0x77777777};
  for (unsigned x = 0; x < 8; ++x)
    CHECK(word(*raw, *gs::pixel_address(0, gs_cases::texture_base, 64, x, 0)) ==
          expected[x]);
  // Cross-format high-byte copy must preserve all other raw lanes.
  p.size = 0;
  p.image(0, 0x300000, 8, 1, 0xaabbccdd);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  REQUIRE((*renderer)->move(base | (1ULL << 16) | (0x13ULL << 24) |
                                (std::uint64_t(0x300000 / 256) << 32) |
                                (1ULL << 48) | (0x1bULL << 56),
                            0, 1 | (1ULL << 32)));
  raw = (*renderer)->read_local_memory(0x300000, 4);
  REQUIRE(raw);
  CHECK(word(*raw, 0) == 0x11bbccdd);
}

TEST_CASE(
    "Vulkan GS guest readback materializes dirty color and depth images") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet p{storage.data()};
  gs_cases::build(p, 1);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(p.size))));
  std::array<std::byte, 16> bytes{};
  const auto before = (*renderer)->statistics();
  REQUIRE((*renderer)->download(1ULL << 16, 0, 4 | (1ULL << 32), 0, bytes));
  for (unsigned i = 0; i < 4; ++i)
    CHECK(word(bytes, i * 4) == 0x40446688);
  REQUIRE((*renderer)->download(gs_cases::depth_base / 256 | (1ULL << 16) |
                                    (0x30ULL << 24),
                                0, 4 | (1ULL << 32), 0, bytes));
  for (unsigned i = 0; i < 4; ++i)
    CHECK(word(bytes, i * 4) == 20);
  const auto after = (*renderer)->statistics();
  CHECK_GS_STATISTICS(after.readback_bytes - before.readback_bytes == 32);
  CHECK_GS_STATISTICS(after.fence_waits - before.fence_waits == 2);
}

TEST_CASE(
    "Vulkan GS wide pitches and wrapped framebuffer pages preserve raw bytes") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE(renderer);
  gs::Draw d;
  d.count = 6;
  d.scissor_w = d.scissor_h = 64;
  d.vertices = {gs::Vertex{0, 0, 0, 0, 0x80402010},
                gs::Vertex{64, 0, 0, 0, 0x80402010},
                gs::Vertex{64, 64, 0, 0, 0x80402010},
                gs::Vertex{0, 0, 0, 0, 0x80402010},
                gs::Vertex{64, 64, 0, 0, 0x80402010},
                gs::Vertex{0, 64, 0, 0, 0x80402010}};
  // Physical pitch is 4032 while the raster viewport is bounded at 2048.
  d.frame = (63ULL << 16) | 511;
  REQUIRE_MESSAGE((*renderer)->draw(d), (*renderer)->error());
  auto raw = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(raw);
  for (unsigned y = 0; y < 64; ++y)
    for (unsigned x = 0; x < 64; ++x)
      CHECK(word(*raw, *gs::pixel_address(0, 511 * 8192, 4032, x, y)) ==
            0x80402010);
}

TEST_CASE("Vulkan GS depth aliases, uploads and bounded cache eviction retain "
          "bytes") {
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  gs_cases::Packet initial{storage.data()};
  gs_cases::build(initial, 1);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(initial.size))));
  gs_cases::Packet alias{storage.data()};
  alias.image(0, gs_cases::depth_base, 64, 64, 0x30);
  alias.ad(0x4e, gs_cases::depth_base / 8192);
  alias.ad(0x47, 0x70000);
  alias.ad(1, 0x800000ff);
  alias.xyz(0, 0, 0x31);
  alias.xyz(64, 64, 0x31);
  alias.ad(0x61, 0);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(alias.size))));
  auto memory = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(memory);
  CHECK(word(*memory,
             *gs::pixel_address(0x30, gs_cases::depth_base, 64, 8, 8)) == 0x31);
  gs_cases::Packet color{storage.data()};
  color.ad(0x4c, gs_cases::depth_base / 8192 | (1ULL << 16));
  color.ad(0x47, 0);
  color.ad(1, 0x40abcdef);
  color.xyz(0, 0, 0);
  color.xyz(64, 64, 0);
  color.ad(0x4c, 1ULL << 16);
  color.ad(0x47, 0x70000);
  color.ad(1, 0x80808080);
  color.xyz(0, 0, 0x40abcdee);
  color.xyz(64, 64, 0x40abcdee);
  color.ad(0x61, 0);
  REQUIRE(core.gif(std::as_bytes(std::span(storage).first(color.size))));
  memory = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(memory);
  CHECK(word(*memory, *gs::pixel_address(0, 0, 64, 8, 8)) == 0x800000ff);
  CHECK(word(*memory, *gs::pixel_address(0x30, gs_cases::depth_base, 64, 8,
                                         8)) == 0x40abcdef);
  gs::Draw d;
  d.frame = (1ULL << 16) | (0xffffffffULL << 32);
  d.test = 0x30000;
  d.scissor_w = d.scissor_h = 64;
  d.count = 6;
  d.vertices = {gs::Vertex{0, 0}, gs::Vertex{64, 0},  gs::Vertex{64, 64},
                gs::Vertex{0, 0}, gs::Vertex{64, 64}, gs::Vertex{0, 64}};
  for (unsigned n = 0; n < 10; ++n) {
    d.zbuf = (gs_cases::depth_base + n * 0x20000) / 8192;
    for (auto &v : d.vertices)
      v.z = 0x80000001 + n;
    REQUIRE((*renderer)->draw(d));
  }
  memory = (*renderer)->read_local_memory(0, 4U << 20);
  REQUIRE(memory);
  for (unsigned n = 0; n < 10; ++n)
    CHECK(word(*memory,
               *gs::pixel_address(0x30, gs_cases::depth_base + n * 0x20000, 64,
                                  63, 63)) == 0x80000001 + n);
}
