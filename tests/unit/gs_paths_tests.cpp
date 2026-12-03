#include "gs_test_support.hpp"
#include "reemotion/runtime/ee_devices.hpp"
#include "vif1_transport.hpp"

TEST_CASE(
    "GS VIF1 DIRECT and VU1 XGKICK reach hardware Vulkan with literal pixels") {
  for (auto path : {1u, 2u}) {
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
    gs::Core core(**renderer);
    gs::Transport graphics;
    ReEmotionMemoryViewV1 view{};
    runtime::EeDevices devices(view);
    devices.bind_graphics(graphics.port());
    auto worker = runtime::detail::Vif1Transport::create();
    REQUIRE(worker);
    auto p = (*worker)->port();
    REQUIRE(devices.bind_vif1(p));
    (*worker)->bind_gif(devices.gif_input());
    std::vector<std::byte> packet;
    quadword(packet, 11ULL | (1ULL << 60) | 0x8000, 14);
    quadword(packet, 1ULL << 16, 0x4c); // FRAME CT32,64 pixels,base0.
    quadword(packet, 256ULL | (1ULL << 32), 0x4e); // Separate masked depth.
    quadword(packet, (63ULL << 16) | (63ULL << 48), 0x40);
    quadword(packet, 0, 0x18);
    quadword(packet, 0, 0x47);
    quadword(packet, 1, 0x1a);
    quadword(packet, 6, 0);
    quadword(packet, 0x80443322, 1);
    quadword(packet, 0, 5);
    quadword(packet, 64ULL | (64ULL << 16), 5);
    quadword(packet, 0, 0x61);
    std::vector<std::byte> input;
    if (path == 1) {
      for (std::uint32_t at = 0; at < packet.size(); at += 16) {
        std::uint64_t lo{}, hi{};
        for (unsigned i = 0; i < 8; ++i) {
          lo |= std::uint64_t(std::to_integer<unsigned>(packet[at + i]))
                << (8 * i);
          hi |= std::uint64_t(std::to_integer<unsigned>(packet[at + 8 + i]))
                << (8 * i);
        }
        REQUIRE(p.memory_write(p.owner, 0x1100c000 + at, 16, lo, hi) == 0);
      }
      REQUIRE(p.memory_write(p.owner, 0x11008000, 8, 0x000002ff800006fcULL,
                             0) == 0);
      REQUIRE(p.memory_write(p.owner, 0x11008008, 8, 0x400002ff8000033cULL,
                             0) == 0);
      REQUIRE(p.memory_write(p.owner, 0x11008010, 8, 0x000002ff8000033cULL,
                             0) == 0);
      input = {std::byte(0), std::byte(0), std::byte(0), std::byte(0x14)};
    } else {
      input = {std::byte(12), std::byte(0), std::byte(0), std::byte(0x50)};
      input.insert(input.end(), packet.begin(), packet.end());
    }
    std::uint64_t sequence{};
    REQUIRE(p.input(p.owner, input, false, 0, sequence) == 0);
    REQUIRE(p.synchronize(p.owner) == 0);
    REQUIRE(graphics.pump(core));
    REQUIRE(core.finish());
    const auto address = gs::pixel_address(0, 0, 64, 1, 1);
    REQUIRE(address);
    auto bytes = (*renderer)->read_local_memory(*address, 4);
    REQUIRE(bytes);
    std::uint32_t actual{};
    for (unsigned i = 0; i < 4; ++i)
      actual |= std::uint32_t(std::to_integer<unsigned>((*bytes)[i]))
                << (8 * i);
    std::cout << "GIF path=" << path << " pixel actual=" << std::hex << actual
              << " expected=80443322\n"
              << std::dec;
    CHECK(actual == 0x80443322);
    const auto final = (*worker)->finish();
    CHECK(final.starts == (path == 1 ? 1 : 0));
    CHECK(final.retired == (path == 1 ? 3 : 0));
  }
}
