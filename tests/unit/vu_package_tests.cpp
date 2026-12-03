#include "../homebrew/homebrew-vu0/control/cases.hpp"
#include "../homebrew/homebrew-vu0/flags/cases.hpp"
#include "../homebrew/homebrew-vu0/memory/cases.hpp"
#include "../homebrew/homebrew-vu0/q/cases.hpp"
#include "../homebrew/homebrew-vu0/random/cases.hpp"
#include "../homebrew/homebrew-vu0/upper/cases.hpp"
#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/vu_lowering.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/support/file_io.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <filesystem>
#include <tuple>
#include <xmmintrin.h>
namespace {
using namespace reemotion;
using Memory = std::array<std::byte, 4096>;
ir::Module read_guest(const char *name) {
  const auto *path = std::getenv(name);
  REQUIRE(path);
  auto elf = aot::read_ps2_elf(path);
  REQUIRE(elf);
  auto ir = ir::lift_elf(*elf);
  REQUIRE(ir);
  return *ir;
}
Memory control_micro() {
  const auto *path = std::getenv("REEMOTION_TEST_VU0_CONTROL_BYTES");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  REQUIRE(bytes->size() <= 4096);
  Memory result{};
  std::copy(bytes->begin(), bytes->end(), result.begin());
  return result;
}
void select_program(std::vector<ps2::VuBlock> &blocks,
                    std::span<const std::byte> micro) {
  std::erase_if(blocks, [&](const auto &block) {
    return block.micro_pc > micro.size() ||
           block.bytes.size() > micro.size() - block.micro_pc ||
           !std::equal(block.bytes.begin(), block.bytes.end(),
                       micro.begin() + block.micro_pc);
  });
  REQUIRE_FALSE(blocks.empty());
}
std::uint32_t read32(const Memory &m, unsigned at) {
  std::uint32_t n = 0;
  for (unsigned i = 0; i < 4; ++i)
    n |= std::to_integer<unsigned>(m[at + i]) << (8 * i);
  return n;
}
std::uint64_t get(std::span<const std::byte> b, std::uint64_t at,
                  unsigned width) {
  std::uint64_t n = 0;
  for (unsigned i = 0; i < width; ++i)
    n |= std::uint64_t(std::to_integer<unsigned>(b[at + i])) << (8 * i);
  return n;
}
void put(std::vector<std::byte> &b, std::uint64_t at, std::uint64_t n,
         unsigned width) {
  for (unsigned i = 0; i < width; ++i)
    b[at + i] = std::byte(n >> (8 * i));
}
std::uint64_t manifest(std::span<const std::byte> b) {
  return get(b, get(b, 64 + 3 * 56 + 8, 8) + 40, 8);
}
std::uint64_t section(std::span<const std::byte> object, const char *name) {
  auto table = get(object, 40, 8), count = get(object, 60, 2),
       names = table + get(object, 62, 2) * 64;
  auto strings = get(object, names + 24, 8);
  for (unsigned i = 1; i < count; ++i) {
    auto at = table + i * 64;
    const char *text = reinterpret_cast<const char *>(object.data() + strings +
                                                      get(object, at, 4));
    if (std::strcmp(text, name) == 0)
      return get(object, at + 24, 8);
  }
  return 0;
}
std::uint32_t dummy(const void *, void *, ReEmotionVuStateV7 *, std::uint64_t,
                    ReEmotionVuReplyV1 *) {
  return 5;
}
} // namespace
TEST_CASE(
    "Packed VU arithmetic preserves matrix results masks and scalar flags") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{};
  std::vector<std::byte> bytes(4096);
  // Column-vector matrix transform: ACC=c0*x+c1*y+c2*z; VF6=ACC+c3*w.
  // Literal encodings are independent of the decoder/lowering under test.
  const unsigned matrix[] = {0x01e509bc, 0x01e510bd, 0x01e518be, 0x01e5218b};
  for (unsigned i = 0; i < 4; ++i) {
    put(bytes, i * 8, 0x8000033c, 4);
    put(bytes, i * 8 + 4, matrix[i], 4);
  }
  put(bytes, 32, 0x8000033c, 4);
  put(bytes, 36, 0x400002ff, 4);
  put(bytes, 40, 0x8000033c, 4);
  put(bytes, 44, 0x2ff, 4);
  // A second entry exercises sparse writes and source/destination overlap.
  const unsigned arithmetic[] = {
      0x014208e8, // ADD.xz VF3,VF1,VF2
      0x00a208ec, // SUB.yw VF3,VF1,VF2
      0x01e2086a, // MUL.xyzw VF1,VF1,VF2
      0x000208e9  // MADD with an empty mask
  };
  for (unsigned i = 0; i < 4; ++i) {
    put(bytes, 64 + i * 8, 0x8000033c, 4);
    put(bytes, 68 + i * 8, arithmetic[i], 4);
  }
  put(bytes, 96, 0x8000033c, 4);
  put(bytes, 100, 0x400002ff, 4);
  put(bytes, 104, 0x8000033c, 4);
  put(bytes, 108, 0x2ff, 4);
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  std::vector<ps2::VuBlock> blocks;
  for (unsigned pc : {0u, 64u}) {
    auto block = ps2::build_vu_block(micro, pc);
    REQUIRE(block);
    blocks.push_back(*block);
  }
  auto object = reemotion::test::compile_object(
      serial, {aot::LlvmOptimization::o3}, {}, blocks);
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  auto package = aot::link_single_object(*object);
  REQUIRE(package);
  auto loaded = runtime::load_host_package(
      *package,
      {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
      reemotion::runtime::default_hle_exports());
  REQUIRE(loaded);
  auto compare = [&](ReEmotionVuStateV7 initial) {
    auto state = initial, reference = initial;
    Memory data{}, reference_data{};
    const auto mxcsr = _mm_getcsr();
    auto expected = interpreter::vu::execute(micro, reference_data, reference);
    auto actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(expected);
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->execution.retired == expected->retired);
    CHECK(actual->native_blocks == 1);
    CHECK(actual->interpreted_blocks == 0);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(_mm_getcsr() == mxcsr);
    return state;
  };
  ReEmotionVuStateV7 initial{};
  const unsigned columns[4][4] = {
      {0x3f800000, 0, 0, 0},
      {0, 0x40000000, 0, 0},
      {0, 0, 0x40400000, 0},
      {0x41200000, 0x41a00000, 0x41f00000, 0x3f800000}};
  const unsigned vector[] = {0x40000000, 0x40400000, 0x40800000, 0x3f800000};
  for (unsigned c = 0; c < 4; ++c)
    std::copy_n(columns[c], 4, initial.vf[c + 1]);
  std::copy_n(vector, 4, initial.vf[5]);
  const auto transformed = compare(initial);
  const unsigned result[] = {0x41400000, 0x41d00000, 0x42280000, 0x3f800000};
  for (unsigned c = 0; c < 4; ++c)
    CHECK(transformed.vf[6][c] == result[c]);
  // Exercise sign/zero/subnormal/saturation and separate product rounding
  // against the unchanged scalar interpreter, including masked lanes.
  const unsigned raw[] = {0,          0x80000000, 0x00000001, 0x807fffff,
                          0x00800000, 0x80800000, 0x3f800001, 0xbf800001,
                          0x7f7fffff, 0xff7fffff, 0x7f800000, 0xffffffff};
  for (unsigned pc : {0u, 64u})
    for (unsigned n = 0; n < std::size(raw); ++n) {
      initial = {};
      initial.micro_pc = pc;
      for (unsigned r = 1; r <= 6; ++r)
        for (unsigned c = 0; c < 4; ++c)
          initial.vf[r][c] = raw[(n + r + c * 3) % std::size(raw)];
      for (unsigned c = 0; c < 4; ++c)
        initial.acc[c] = raw[(n + c) % std::size(raw)];
      compare(initial);
    }
  // Old SSE2 host-profile packages are rejected before native/IR execution.
  put(*package, manifest(*package) + 16, 1, 4);
  auto rejected = runtime::load_host_package(*package, {});
  REQUIRE_FALSE(rejected);
  CHECK(rejected.error().message.find("host2-AVX2") != std::string::npos);
}

TEST_CASE("Random fixture agrees with packaged O3 blocks") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  auto guest = read_guest("REEMOTION_TEST_VU0_ELF");
  auto blocks = aot::discover_vu0_blocks(guest);
  REQUIRE(blocks);
  REQUIRE_FALSE(blocks->empty());
  const auto *path = std::getenv("REEMOTION_TEST_VU0_RANDOM_BYTES");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  REQUIRE(bytes->size() <= 4096);
  select_program(*blocks, *bytes);
  Memory micro{}, initial{};
  std::copy(bytes->begin(), bytes->end(), micro.begin());
  for (unsigned c = 0; c < 4; ++c)
    for (unsigned b = 0; b < 4; ++b)
      initial[c * 4 + b] = std::byte(vu_random_fixture::inputs[c] >> (8 * b));
  auto reference_data = initial;
  ReEmotionVuStateV7 reference{};
  auto expected = interpreter::vu::execute(micro, reference_data, reference);
  REQUIRE(expected);
  REQUIRE(expected->reason == interpreter::vu::ExitReason::completed);
  for (unsigned i = 0; i < vu_random_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c)
      CHECK(read32(reference_data, (16 + i) * 16 + c * 4) ==
            vu_random_fixture::cases[i].expected[c]);
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {mode}, {}, *blocks);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto data = initial;
    ReEmotionVuStateV7 state{};
    auto actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->execution.retired == expected->retired);
    CHECK(actual->native_blocks > 0);
    CHECK(actual->interpreted_blocks == 0);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    auto candidate = loaded->find_vu_block(micro, 0);
    REQUIRE(candidate);
    for (bool reserved : {false, true}) {
      state = {};
      if (reserved)
        state.random_reserved[0] = 1;
      else
        state.scalar_r = 0x800000;
      const auto before = state;
      const auto before_data = data;
      ReEmotionVuReplyV1 reply{};
      CHECK(candidate->entry(micro.data(), data.data(), &state, 0, &reply) ==
            REEMOTION_VU_UNSUPPORTED);
      CHECK(reply.retired == 0);
      CHECK(reply.stop_pc == 0);
      CHECK(reply.reserved == 0);
      CHECK(std::memcmp(&state, &before, sizeof state) == 0);
      CHECK(data == before_data);
    }
  }
}

TEST_CASE("R survives native interpreter native transitions and branch slots") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  std::vector<std::byte> bytes(4096);
  for (auto [pc, lo, hi] :
       {std::tuple{0u, 0x80000c3eu, 0x2ffu},  // RINIT VF1.x
        std::tuple{8u, 0x40000002u, 0x2ffu},  // B32
        std::tuple{16u, 0x81e3043cu, 0x2ffu}, // slot RNEXT VF3
        std::tuple{32u, 0x8000143fu, 0x2ffu}, // RXOR VF2.x
        std::tuple{40u, 0x81e4043du, 0x2ffu}, // RGET VF4
        std::tuple{48u, 0x8000033cu, 0x400002ffu},
        std::tuple{56u, 0x8000033cu, 0x2ffu}}) {
    put(bytes, pc, lo, 4);
    put(bytes, pc + 4, hi, 4);
  }
  Memory micro{};
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  const unsigned leaders[] = {32, 48};
  std::vector<ps2::VuBlock> blocks;
  for (unsigned pc : {0u, 32u, 48u}) {
    auto b = ps2::build_vu_block(micro, pc, leaders);
    REQUIRE(b);
    blocks.push_back(std::move(*b));
  }
  auto object = reemotion::test::compile_object(
      serial, {aot::LlvmOptimization::o3}, {}, blocks);
  REQUIRE(object);
  auto package = aot::link_single_object(*object);
  REQUIRE(package);
  auto loaded = runtime::load_host_package(
      *package,
      {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
      reemotion::runtime::default_hle_exports());
  REQUIRE(loaded);
  micro[32] = std::byte{0x3e}; // replace RXOR with RINIT; middle native misses
  for (unsigned budget : {0u, 1u, 2u, 3u}) {
    Memory data{}, reference_data{};
    ReEmotionVuStateV7 state{}, reference{};
    state.vf[1][0] = reference.vf[1][0] = 7;
    state.vf[2][0] = reference.vf[2][0] = 16;
    auto expected = interpreter::vu::execute(micro, reference_data, reference);
    REQUIRE(expected);
    auto actual =
        runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {budget});
    REQUIRE(actual);
    if (budget) {
      CHECK(actual->execution.reason ==
            interpreter::vu::ExitReason::pair_limit);
      actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
      REQUIRE(actual);
    }
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->native_blocks > 0);
    CHECK(actual->interpreted_blocks > 0);
    CHECK(state.scalar_r == 16);
    CHECK(state.vf[3][0] == 0x3f80000e);
    CHECK(state.vf[4][0] == 0x3f800010);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
  }
}

TEST_CASE("Flags fixture agrees with packaged blocks with O3") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  auto guest = read_guest("REEMOTION_TEST_VU0_ELF");
  auto blocks = aot::discover_vu0_blocks(guest);
  REQUIRE(blocks);
  REQUIRE_FALSE(blocks->empty());
  const auto *path = std::getenv("REEMOTION_TEST_VU0_FLAGS_BYTES");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  REQUIRE(bytes->size() <= 4096);
  select_program(*blocks, *bytes);
  Memory micro{}, initial{};
  std::copy(bytes->begin(), bytes->end(), micro.begin());
  for (unsigned c = 0; c < 4; ++c)
    for (unsigned b = 0; b < 4; ++b)
      initial[c * 4 + b] = std::byte(vu_flags_fixture::inputs[c] >> (8 * b));
  Memory reference_data = initial;
  ReEmotionVuStateV7 reference{};
  auto expected = interpreter::vu::execute(micro, reference_data, reference);
  REQUIRE(expected);
  REQUIRE_MESSAGE(expected->reason == interpreter::vu::ExitReason::completed,
                  expected->message);
  for (unsigned i = 0; i < vu_flags_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c)
      CHECK(read32(reference_data, (16 + i) * 16 + c * 4) ==
            vu_flags_fixture::cases[i].expected);
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {mode}, {}, *blocks);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto data = initial;
    ReEmotionVuStateV7 state{};
    auto actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->execution.retired == expected->retired);
    CHECK(actual->native_blocks > 0);
    CHECK(actual->interpreted_blocks == 0);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
  }
}

TEST_CASE("Pending flags survive native and interpreter block handoffs") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  std::vector<std::byte> bytes(4096);
  for (auto [pc, lo, hi] :
       {std::tuple{0u, 0x8000033cu, 0x010208e8u}, // ADD.x zero
        std::tuple{8u, 0x40000002u, 0x2ffu},      // B32
        std::tuple{16u, 0x2c0207ffu, 0x2ffu},     // slot reads old status
        std::tuple{32u, 0x2c0307ffu, 0x2ffu},     // last pre-publication read
        std::tuple{40u, 0x2c0407ffu, 0x2ffu},     // sees new status
        std::tuple{48u, 0x8000033cu, 0x400002ffu},
        std::tuple{56u, 0x8000033cu, 0x2ffu}}) {
    put(bytes, pc, lo, 4);
    put(bytes, pc + 4, hi, 4);
  }
  Memory micro{};
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  const unsigned leaders[] = {32, 48};
  std::vector<ps2::VuBlock> blocks;
  for (unsigned pc : {0u, 32u, 48u}) {
    auto block = ps2::build_vu_block(micro, pc, leaders);
    REQUIRE(block);
    blocks.push_back(std::move(*block));
  }
  auto object = reemotion::test::compile_object(
      serial, {aot::LlvmOptimization::o3}, {}, blocks);
  REQUIRE(object);
  auto package = aot::link_single_object(*object);
  REQUIRE(package);
  auto loaded = runtime::load_host_package(
      *package,
      {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
      reemotion::runtime::default_hle_exports());
  REQUIRE(loaded);
  auto changed = micro;
  changed[32] =
      std::byte{0}; // FSAND imm0 instead of0x7ff: only middle block misses
  for (unsigned budget : {0u, 1u, 2u, 3u}) {
    ReEmotionVuStateV7 state{}, reference{};
    state.status = reference.status = 0x20;
    Memory data{}, reference_data{};
    auto expected =
        interpreter::vu::execute(changed, reference_data, reference);
    REQUIRE(expected);
    auto actual = runtime::execute_vu0(changed, data, state,
                                       loaded->vu_blocks(), {budget});
    REQUIRE(actual);
    if (budget) {
      CHECK(actual->execution.reason ==
            interpreter::vu::ExitReason::pair_limit);
      CHECK(state.flag_count == 1);
      CHECK(state.mac == 0);
      actual = runtime::execute_vu0(changed, data, state, loaded->vu_blocks());
      REQUIRE(actual);
    }
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->native_blocks > 0);
    CHECK(actual->interpreted_blocks > 0);
    CHECK(state.vi[2] == 0x20);
    CHECK(state.vi[3] == 0);
    CHECK(state.vi[4] == 0x61);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(data == reference_data);
  }
}

TEST_CASE("Fresh Q fixture agrees with packaged O3 blocks") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  const auto *path = std::getenv("REEMOTION_TEST_VU0_Q_BYTES");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  REQUIRE(bytes->size() <= 4096);
  Memory micro{}, input{};
  std::copy(bytes->begin(), bytes->end(), micro.begin());
  std::vector<std::byte> values(4096);
  for (unsigned q = 0; q < 3; ++q)
    for (unsigned c = 0; c < 4; ++c)
      put(values, q * 16 + c * 4, vu_q_fixture::inputs[q][c], 4);
  std::copy(values.begin(), values.end(), input.begin());
  auto graph = ps2::discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  REQUIRE(graph->boundaries.empty());
  REQUIRE(graph->blocks.size() == 1);
  auto reference_data = input;
  ReEmotionVuStateV7 reference{};
  auto expected = interpreter::vu::execute(micro, reference_data, reference);
  REQUIRE(expected);
  CHECK(expected->reason == interpreter::vu::ExitReason::completed);
  for (unsigned i = 0; i < vu_q_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c)
      CHECK(read32(reference_data, (16 + i) * 16 + c * 4) ==
            vu_q_fixture::cases[i].expected[c]);
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object =
        reemotion::test::compile_object(serial, {mode}, {}, graph->blocks);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto data = input;
    ReEmotionVuStateV7 state{};
    auto r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(r);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(r->execution.retired == expected->retired);
    CHECK(r->native_blocks == 1);
    CHECK(r->interpreted_blocks == 0);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
  }
}

TEST_CASE("Native FDIV publishes literal special results flags and latency") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{};
  std::vector<std::byte> bytes(4096);
  std::vector<ps2::VuBlock> blocks;
  for (auto [pc, lower] :
       {std::pair{0u, 0x80020bbcu}, std::pair{24u, 0x800203bdu},
        std::pair{48u, 0x80020bbeu}}) {
    put(bytes, pc, lower, 4);
    put(bytes, pc + 4, 0x2ff, 4);
    put(bytes, pc + 8, 0x800003bf, 4); // E | WAITQ
    put(bytes, pc + 12, 0x400002ff, 4);
    put(bytes, pc + 16, 0x8000033c, 4);
    put(bytes, pc + 20, 0x2ff, 4);
  }
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  for (unsigned pc : {0u, 24u, 48u}) {
    auto block = ps2::build_vu_block(micro, pc);
    REQUIRE(block);
    blocks.push_back(*block);
  }
  auto object = reemotion::test::compile_object(
      serial, {aot::LlvmOptimization::o3}, {}, blocks);
  REQUIRE(object);
  auto package = aot::link_single_object(*object);
  REQUIRE(package);
  auto loaded = runtime::load_host_package(
      *package,
      {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
      reemotion::runtime::default_hle_exports());
  REQUIRE(loaded);
  struct Literal {
    unsigned pc, a, b, result, flags;
  };
  const Literal cases[] = {{0, 0x3f800000, 0, 0x7f7fffff, 0x20},
                           {0, 0xbf800000, 0, 0xff7fffff, 0x20},
                           {0, 0, 0x80000000, 0xff7fffff, 0x10},
                           {0, 0x00000001, 0x80000001, 0xff7fffff, 0x10},
                           {0, 0x7f800001, 0x3f800000, 0x7f7fffff, 0},
                           {0, 0x7f7fffff, 0x3f000000, 0x7f7fffff, 0},
                           {0, 0x00800000, 0x40000000, 0, 0},
                           {24, 0, 0xc0800000, 0x40000000, 0x10},
                           {24, 0, 0x80000000, 0, 0},
                           {24, 0, 0x80000001, 0, 0},
                           {48, 0x41000000, 0x41800000, 0x40000000, 0},
                           {48, 0x41000000, 0xc1800000, 0x40000000, 0x10},
                           {48, 0x3f800000, 0x80000000, 0xff7fffff, 0x20},
                           {48, 0, 0x80000000, 0x80000000, 0x30}};
  for (const auto &c : cases) {
    INFO(c.pc, c.a, c.b);
    Memory data{}, reference_data{};
    ReEmotionVuStateV7 state{};
    state.micro_pc = c.pc;
    state.scalar_q = 0x12345678;
    state.vf[1][0] = c.a;
    state.vf[2][0] = c.b;
    state.status = 0x455;
    state.mac = 0x1234;
    auto reference = state;
    auto expected =
        interpreter::vu::execute(micro, reference_data, reference, {1});
    REQUIRE(expected);
    auto r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {1});
    REQUIRE(r);
    CHECK(r->native_blocks == 1);
    CHECK(r->interpreted_blocks == 0);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::pair_limit);
    CHECK(state.scalar_q == 0x12345678);
    CHECK(state.q_pending == c.result);
    CHECK(state.q_flags == c.flags);
    CHECK(state.q_ready == (c.pc == 48 ? 12 : 6));
    CHECK(state.status == 0x455);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    expected = interpreter::vu::execute(micro, reference_data, reference);
    REQUIRE(expected);
    r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(r);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(state.scalar_q == c.result);
    CHECK(state.status == ((0x455 & ~0x30u) | c.flags | (c.flags << 6)));
    CHECK(state.mac == 0x1234);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
  }
}

TEST_CASE("Pending Q and D/I survive native IR blocks and captured slots") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{};
  std::vector<std::byte> bytes(4096);
  for (auto [pc, lower, upper] :
       {std::tuple{0u, 0x80020bbcu, 0x2ffu},       // DIV6/2 ->3
        std::tuple{8u, 0x40000002u, 0x2ffu},       // B32
        std::tuple{16u, 0x8000033cu, 0x010008dcu}, // MULq VF3x sees old2
        std::tuple{32u, 0x800003bfu, 0x01000920u}, // WAITQ | ADDq VF4x sees3
        std::tuple{40u, 0x808203bdu, 0x2ffu},      // SQRT4 ->2
        std::tuple{48u, 0x40000001u, 0x2ffu},      // B64
        std::tuple{56u, 0x8000033cu, 0x0100095cu}, // MULq VF5x sees old3
        std::tuple{64u, 0x80820bbeu, 0x400002ffu}, // E | RSQRT6/sqrt4 ->3
        std::tuple{72u, 0x8000033cu, 0x2ffu}}) {
    put(bytes, pc, lower, 4);
    put(bytes, pc + 4, upper, 4);
  }
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  const unsigned leaders[] = {0, 8, 32, 48, 64};
  std::vector<ps2::VuBlock> blocks;
  for (auto pc : leaders) {
    auto block = ps2::build_vu_block(micro, pc, leaders);
    REQUIRE(block);
    blocks.push_back(*block);
  }
  ReEmotionVuStateV7 initial{};
  initial.vf[1][0] = 0x40c00000;
  initial.vf[2][0] = 0x40000000;
  initial.vf[2][1] = 0x40800000;
  initial.scalar_q = 0x40000000;
  initial.q_pending = 0x40000000;
  initial.q_ready = 2;
  initial.q_flags = 0x20;
  auto reference = initial;
  Memory reference_data{};
  auto expected = interpreter::vu::execute(micro, reference_data, reference);
  REQUIRE(expected);
  CHECK(expected->reason == interpreter::vu::ExitReason::completed);
  CHECK(expected->retired == 9);
  CHECK(reference.vf[3][0] == 0x41400000); // 12, old2 in the first slot
  CHECK(reference.vf[4][0] == 0x41100000); // 9 after WAITQ
  CHECK(reference.vf[5][0] == 0x41900000); // 18, old3 in the second slot
  CHECK(reference.scalar_q == 0x40400000);
  CHECK(reference.q_ready == 0);
  CHECK((reference.status & 0xc30) == 0x800); // earlier sticky D survives new Q
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {mode}, {}, blocks);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto state = initial;
    Memory data{};
    auto r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(r);
    CHECK(r->native_blocks == 5);
    CHECK(r->interpreted_blocks == 0);
    CHECK(r->execution.retired == 9);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    state = initial;
    r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {2});
    REQUIRE(r);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::pair_limit);
    CHECK(state.branch_pending == 1);
    CHECK(state.q_ready == 5);
    CHECK(state.scalar_q == 0x40000000);
    r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(r);
    CHECK(r->interpreted_blocks == 1); // captured slot, never re-issue DIV
    CHECK(r->native_blocks == 3);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    auto subset = std::vector<runtime::VuNativeBlock>(
        loaded->vu_blocks().begin(), loaded->vu_blocks().end());
    subset.erase(subset.begin() +
                 2); // WAITQ block falls back, later native hits
    state = initial;
    r = runtime::execute_vu0(micro, data, state, subset);
    REQUIRE(r);
    CHECK(r->native_blocks == 4);
    CHECK(r->interpreted_blocks == 1);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    std::uint64_t retired = 0;
    state = initial;
    while (state.end_pending != 2 && retired < 10) {
      auto before = state;
      auto part =
          runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {1});
      REQUIRE(part);
      REQUIRE(part->execution.retired == 1);
      auto step = interpreter::vu::execute(micro, reference_data, before, {1});
      REQUIRE(step);
      CHECK(std::memcmp(&state, &before, sizeof state) == 0);
      retired += part->execution.retired;
    }
    CHECK(retired == 9);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    // Unsupported end-slot work must not publish an otherwise-ready Q or
    // perform upper arithmetic. Resume only after actual bytes are corrected.
    state = initial;
    state.micro_pc = 64;
    ReEmotionVuReplyV1 reply{};
    auto entry = runtime::find_vu_block(loaded->vu_blocks(), micro, 64);
    REQUIRE(entry);
    CHECK(entry->entry(micro.data(), data.data(), &state, 1, &reply) == 4);
    CHECK(state.end_pending == 1);
    CHECK(state.q_ready == 12);
    auto before = state;
    auto bad = micro;
    for (unsigned i = 0; i < 4; ++i)
      bad[72 + i] = std::byte(0x03e00b01u >> (i * 8)); // SQ is prohibited.
    r = runtime::execute_vu0(bad, data, state, loaded->vu_blocks());
    REQUIRE(r);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::unsupported);
    CHECK(r->execution.retired == 0);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
    r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(r);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(state.scalar_q == 0x40400000);
  }
}

TEST_CASE("Fresh upper homebrew agrees with packaged O3 blocks") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  const auto *path = std::getenv("REEMOTION_TEST_VU0_UPPER_BYTES");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  REQUIRE(bytes->size() == 1344);
  Memory micro{}, input{};
  std::copy(bytes->begin(), bytes->end(), micro.begin());
  std::vector<std::byte> values(4096);
  for (unsigned q = 0; q < 6; ++q)
    for (unsigned c = 0; c < 4; ++c)
      put(values, q * 16 + c * 4, vu_upper_fixture::inputs[q][c], 4);
  std::copy(values.begin(), values.end(), input.begin());
  auto graph = ps2::discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  REQUIRE(graph->boundaries.empty());
  REQUIRE(graph->blocks.size() == 1);
  auto reference_data = input;
  ReEmotionVuStateV7 reference{};
  auto expected = interpreter::vu::execute(micro, reference_data, reference);
  REQUIRE(expected);
  CHECK(expected->reason == interpreter::vu::ExitReason::completed);
  for (unsigned i = 0; i < vu_upper_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c)
      CHECK(read32(reference_data, (16 + i) * 16 + c * 4) ==
            vu_upper_fixture::cases[i].expected[c]);
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {optimization}, {},
                                                  graph->blocks);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto data = input;
    ReEmotionVuStateV7 state{};
    auto r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(r);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(r->execution.retired == 168);
    CHECK(r->native_blocks == 1);
    CHECK(r->interpreted_blocks == 0);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
  }
}

TEST_CASE(
    "Upper conversion and old lower store sources survive captured slots") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{}, input{};
  std::vector<std::byte> bytes(4096);
  for (auto [pc, lower, upper] :
       {std::tuple{0u, 0x8000033cu, 0x01e209fdu},  // ABS VF2,VF1
        std::tuple{8u, 0x40000001u, 0x2ffu},       // B ->24
        std::tuple{16u, 0x03e01800u, 0x01e3097cu}, // FTOI0 VF3,VF1 | SQ VF3
        std::tuple{24u, 0x8000033cu, 0x01e4193cu}, // ITOF0 VF4,VF3
        std::tuple{32u, 0x8000033cu, 0x400002ffu},
        std::tuple{40u, 0x8000033cu, 0x2ffu}}) {
    put(bytes, pc, lower, 4);
    put(bytes, pc + 4, upper, 4);
  }
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  const std::array<std::uint32_t, 3> leaders{0, 8, 24};
  std::vector<ps2::VuBlock> blocks;
  for (auto pc : leaders) {
    auto b = ps2::build_vu_block(micro, pc, leaders);
    REQUIRE(b);
    blocks.push_back(*b);
  }
  ReEmotionVuStateV7 initial{};
  std::copy_n(vu_upper_fixture::inputs[3], 4, initial.vf[1]);
  std::copy_n(vu_upper_fixture::inputs[4], 4, initial.vf[3]);
  initial.mac = 0xabcd;
  initial.status = 0x1234;
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto object =
        reemotion::test::compile_object(serial, {optimization}, {}, blocks);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto state = initial, reference = initial;
    auto data = input, reference_data = input;
    for (unsigned i = 0; i < 2; ++i) {
      auto r =
          runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {1});
      auto e = interpreter::vu::execute(micro, reference_data, reference, {1});
      REQUIRE(r);
      REQUIRE(e);
      CHECK(r->native_blocks == 1);
      CHECK(r->execution.retired == 1);
      CHECK(data == reference_data);
      CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    }
    CHECK(state.branch_pending == 1);
    auto r = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    auto e = interpreter::vu::execute(micro, reference_data, reference);
    REQUIRE(r);
    REQUIRE(e);
    CHECK(r->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(r->execution.retired == 4);
    CHECK(r->interpreted_blocks == 1);
    CHECK(r->native_blocks == 1);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    for (unsigned c = 0; c < 4; ++c) {
      CHECK(read32(data, c * 4) == initial.vf[3][c]);
      CHECK(state.vf[3][c] == vu_upper_fixture::cases[13].expected[c]);
      const std::uint32_t expected[] = {0x3f800000, 0xbf800000, 0, 0};
      CHECK(state.vf[4][c] == expected[c]);
    }
    CHECK(state.mac == initial.mac);
    CHECK(state.status == initial.status);
  }
}

TEST_CASE("Native conversion clamps special inputs before integer conversion") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{};
  std::vector<std::byte> bytes(4096);
  const unsigned upper[] = {0x01e3097c, 0x01e4097d,
                            0x01e5097e, 0x01e6097f, // FTOI0/4/12/15 VF3..6,VF1
                            0x01e7113c, 0x01e8113d,
                            0x01e9113e, 0x01ea113f, // ITOF0/4/12/15 VF7..10,VF2
                            0x01eb09fd};            // ABS VF11,VF1
  for (unsigned i = 0; i < std::size(upper); ++i) {
    put(bytes, i * 8, 0x8000033c, 4);
    put(bytes, i * 8 + 4, upper[i], 4);
  }
  put(bytes, 72, 0x8000033c, 4);
  put(bytes, 76, 0x400002ff, 4);
  put(bytes, 80, 0x8000033c, 4);
  put(bytes, 84, 0x2ff, 4);
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  auto block = ps2::build_vu_block(micro, 0);
  REQUIRE(block);
  const std::uint32_t ftoi[4][4] = {
      {0x7fffffff, 0x80000000, 0x7fffff80, 0x80000080},
      {0x7fffffff, 0x80000000, 0x7fffffff, 0x80000000},
      {0x7fffffff, 0x80000000, 0x7fffffff, 0x80000000},
      {0x7fffffff, 0x80000000, 0x7fffffff, 0x80000000}};
  const std::uint32_t itof[4][4] = {
      {0x4f000000, 0xcf000000, 0x4b800000, 0xbf800000},
      {0x4d000000, 0xcd000000, 0x49800000, 0xbd800000},
      {0x49000000, 0xc9000000, 0x45800000, 0xb9800000},
      {0x47800000, 0xc7800000, 0x44000000, 0xb8000000}};
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {optimization}, {},
                                                  std::span(&*block, 1));
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    ReEmotionVuStateV7 state{};
    const unsigned floats[] = {0x7f800000, 0xffffffff, 0x4effffff, 0xceffffff};
    const unsigned integers[] = {0x7fffffff, 0x80000000, 0x01000001,
                                 0xffffffff};
    std::copy_n(floats, 4, state.vf[1]);
    std::copy_n(integers, 4, state.vf[2]);
    state.mac = 0x5678;
    state.status = 0x1234;
    auto reference = state;
    Memory data{}, expected_data{};
    auto expected = interpreter::vu::execute(micro, expected_data, reference);
    auto actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(expected);
    REQUIRE(actual);
    CHECK(actual->native_blocks == 1);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->execution.retired == 11);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(data == expected_data);
    for (unsigned shift = 0; shift < 4; ++shift)
      for (unsigned c = 0; c < 4; ++c) {
        CHECK(state.vf[3 + shift][c] == ftoi[shift][c]);
        CHECK(state.vf[7 + shift][c] == itof[shift][c]);
      }
    CHECK(state.vf[11][0] == 0x7f800000);
    CHECK(state.vf[11][1] == 0x7fffffff);
    CHECK(state.mac == 0x5678);
    CHECK(state.status == 0x1234);
  }
}

TEST_CASE(
    "Fresh memory homebrew agrees between packaged blocks and interpreter") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  const auto *path = std::getenv("REEMOTION_TEST_VU0_MEMORY_BYTES");
  REQUIRE(path);
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  REQUIRE(bytes->size() == 2016);
  Memory micro{};
  std::copy(bytes->begin(), bytes->end(), micro.begin());
  auto graph = ps2::discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  REQUIRE(graph->boundaries.empty());
  REQUIRE(graph->blocks.size() == 1);
  Memory input{};
  std::vector<std::byte> values(input.size());
  for (unsigned q = 0; q < 3; ++q)
    for (unsigned c = 0; c < 4; ++c)
      put(values, q * 16 + c * 4, vu_memory_fixture::inputs[q][c], 4);
  std::copy(values.begin(), values.end(), input.begin());
  auto reference_data = input;
  ReEmotionVuStateV7 reference{};
  auto interpreted = interpreter::vu::execute(micro, reference_data, reference);
  REQUIRE(interpreted);
  CHECK(interpreted->reason == interpreter::vu::ExitReason::completed);
  CHECK(interpreted->retired == 252);
  for (unsigned i = 0; i < vu_memory_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c)
      CHECK(read32(reference_data, (16 + i) * 16 + c * 4) ==
            vu_memory_fixture::cases[i].expected[c]);
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {optimization}, {},
                                                  graph->blocks);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto data = input;
    ReEmotionVuStateV7 state{};
    auto actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->execution.retired == 252);
    CHECK(actual->native_blocks == 1);
    CHECK(actual->interpreted_blocks == 0);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(data == reference_data);
  }
}

TEST_CASE("Packaged memory rejection preserves both halves before effects") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  // Independently encoded ILW.xy, LQI and ISWR share an upper ADD. A native
  // rejection must not be concealed by the selector's interpreter fallback.
  const std::array<std::uint32_t, 3> raw{0x09830800, 0x81e30b7c, 0x81e30bff};
  std::vector<std::byte> bytes(4096);
  std::vector<ps2::VuBlock> blocks;
  Memory micro{};
  for (unsigned i = 0; i < raw.size(); ++i) {
    auto pc = i * 24;
    put(bytes, pc, raw[i], 4);
    put(bytes, pc + 4, 0x01e208e8, 4);
    put(bytes, pc + 8, 0x8000033c, 4);
    put(bytes, pc + 12, 0x400002ff, 4);
    put(bytes, pc + 16, 0x8000033c, 4);
    put(bytes, pc + 20, 0x2ff, 4);
  }
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  for (unsigned i = 0; i < raw.size(); ++i) {
    auto block = ps2::build_vu_block(micro, i * 24);
    REQUIRE(block);
    blocks.push_back(*block);
  }
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto object =
        reemotion::test::compile_object(serial, {optimization}, {}, blocks);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    for (unsigned i = 0; i < raw.size(); ++i) {
      Memory data{};
      data.fill(std::byte{0xa5});
      auto before_data = data;
      ReEmotionVuStateV7 state{};
      state.micro_pc = i * 24;
      state.vi[1] = i ? 0x400 : 0;
      state.vf_ready[1][0] = 3;
      auto before = state;
      auto candidate = loaded->find_vu_block(micro, state.micro_pc);
      REQUIRE(candidate);
      ReEmotionVuReplyV1 reply{};
      CHECK(candidate->entry(micro.data(), data.data(), &state, 0, &reply) ==
            2);
      CHECK(reply.retired == 0);
      CHECK(reply.stop_pc == before.micro_pc);
      CHECK(reply.reserved == 0);
      CHECK(std::memcmp(&state, &before, sizeof state) == 0);
      CHECK(data == before_data);
    }
  }
}

TEST_CASE("Integer-load availability survives native IR and branch-slot "
          "transitions") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  std::vector<std::byte> bytes(4096);
  for (auto [pc, lower, upper] :
       {std::tuple{0u, 0x09010000u, 0x2ffu},  // ILW.x VI1,0(VI0)
        std::tuple{8u, 0x52000802u, 0x2ffu},  // IBNE VI1,VI0 ->32
        std::tuple{16u, 0x80c30bfdu, 0x2ffu}, // MFIR.yz VF3,VI1 (slot)
        std::tuple{32u, 0x8000033cu, 0x400002ffu},
        std::tuple{40u, 0x8000033cu, 0x2ffu}}) {
    put(bytes, pc, lower, 4);
    put(bytes, pc + 4, upper, 4);
  }
  Memory micro{};
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  const std::array<std::uint32_t, 3> leaders{0, 8, 32};
  std::vector<ps2::VuBlock> blocks;
  for (auto entry : leaders) {
    auto block = ps2::build_vu_block(micro, entry, leaders);
    REQUIRE(block);
    blocks.push_back(*block);
  }
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto object =
        reemotion::test::compile_object(serial, {optimization}, {}, blocks);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    Memory data{}, reference_data{};
    data[0] = reference_data[0] = std::byte{7};
    ReEmotionVuStateV7 state{}, reference{};
    for (unsigned n = 0; n < 2; ++n) {
      auto r =
          runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {1});
      auto expected =
          interpreter::vu::execute(micro, reference_data, reference, {1});
      REQUIRE(r);
      REQUIRE(expected);
      CHECK(r->execution.retired == 1);
      CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
      CHECK(data == reference_data);
      if (!n) {
        CHECK(state.vi_ready[1] == 3);
        CHECK(state.vi[1] == 7);
      } else {
        CHECK(state.branch_pending == 1);
        CHECK(state.branch_target == 32);
        CHECK(state.vi_ready[1] == 0);
      }
    }
    auto rest = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    auto expected = interpreter::vu::execute(micro, reference_data, reference);
    REQUIRE(rest);
    REQUIRE(expected);
    CHECK(rest->execution.retired == 3);
    CHECK(rest->interpreted_blocks == 1);
    CHECK(rest->native_blocks == 1);
    CHECK(state.vf[3][1] == 7);
    CHECK(state.vf[3][2] == 7);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(data == reference_data);
  }
}

TEST_CASE("Packaged paired VU arithmetic and branch agree with O3") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{};
  // Independent encodings: ADD VF3,VF1,VF2 | B16, then IADD in its slot.
  std::vector<std::byte> bytes(micro.size());
  for (auto [at, lower, upper] : {std::tuple{0u, 0x40000001u, 0x01e208e8u},
                                  std::tuple{8u, 0x800108b0u, 0x2ffu},
                                  std::tuple{16u, 0x8000033cu, 0x400002ffu},
                                  std::tuple{24u, 0x8000033cu, 0x2ffu}}) {
    put(bytes, at, lower, 4);
    put(bytes, at + 4, upper, 4);
  }
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  auto graph = ps2::discover_vu_blocks(micro, 0);
  REQUIRE(graph);
  REQUIRE(graph->boundaries.empty());
  REQUIRE(graph->blocks.size() == 2);
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {optimization}, {},
                                                  graph->blocks);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    Memory native_data{}, reference_data{};
    ReEmotionVuStateV7 native{}, reference{};
    native.vf[1][0] = 0x3f800000;
    native.vf[2][0] = 0x40a00000;
    native.vi[1] = 7;
    reference = native;
    auto interpreted =
        interpreter::vu::execute(micro, reference_data, reference);
    REQUIRE(interpreted);
    REQUIRE(interpreted->reason == interpreter::vu::ExitReason::completed);
    auto actual =
        runtime::execute_vu0(micro, native_data, native, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->native_blocks == 2);
    CHECK(actual->interpreted_blocks == 0);
    CHECK(actual->execution.retired == 4);
    CHECK(native.vf[3][0] == 0x40c00000);
    CHECK(native.vi[2] == 14);
    CHECK(std::memcmp(&native, &reference, sizeof native) == 0);
    CHECK(native_data == reference_data);
    // A diagnostic stop preserves both the arithmetic and captured branch.
    native = {};
    native.vf[1][0] = 0x3f800000;
    native.vf[2][0] = 0x40a00000;
    native.vi[1] = 7;
    actual = runtime::execute_vu0(micro, native_data, native,
                                  loaded->vu_blocks(), {1});
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::pair_limit);
    CHECK(native.branch_pending == 1);
    actual =
        runtime::execute_vu0(micro, native_data, native, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->interpreted_blocks == 1);
    CHECK(actual->native_blocks == 1);
    CHECK(std::memcmp(&native, &reference, sizeof native) == 0);
  }
}
TEST_CASE("VI history crosses native blocks and pending-slot interpretation") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{};
  std::vector<std::byte> bytes(micro.size());
  for (auto [pc, lower, upper] :
       {std::tuple{0u, 0x10010000u, 0x2ffu}, // IADDIU vi1,vi0,0
        std::tuple{8u, 0x5a000803u,
                   0x2ffu}, // old1 selects40, latest0 selects24
        std::tuple{16u, 0x10010007u, 0x2ffu},
        std::tuple{24u, 0x8000033cu, 0x400002ffu},
        std::tuple{32u, 0x8000033cu, 0x2ffu},
        std::tuple{40u, 0x8000033cu, 0x400002ffu},
        std::tuple{48u, 0x8000033cu, 0x2ffu}}) {
    put(bytes, pc, lower, 4);
    put(bytes, pc + 4, upper, 4);
  }
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  const unsigned leaders[] = {8, 24, 40};
  std::vector<ps2::VuBlock> blocks;
  for (unsigned entry : {0u, 8u, 24u, 40u}) {
    auto block = ps2::build_vu_block(micro, entry, leaders);
    REQUIRE(block);
    blocks.push_back(std::move(*block));
  }
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {mode}, {}, blocks);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    ReEmotionVuStateV7 native{}, reference{};
    native.vi[1] = reference.vi[1] = 1;
    Memory native_data{}, reference_data{};
    for (unsigned step = 0; step < 2; ++step) {
      auto actual = runtime::execute_vu0(micro, native_data, native,
                                         loaded->vu_blocks(), {1});
      auto expected =
          interpreter::vu::execute(micro, reference_data, reference, {1});
      REQUIRE(actual);
      REQUIRE(expected);
      CHECK(actual->execution.reason ==
            interpreter::vu::ExitReason::pair_limit);
      CHECK(actual->native_blocks == 1);
      CHECK(actual->interpreted_blocks == 0);
      CHECK(std::memcmp(&native, &reference, sizeof native) == 0);
      CHECK(native_data == reference_data);
    }
    CHECK(native.vi[1] == 0);
    CHECK(native.branch_target == 40);
    CHECK(native.branch_pending == 1);
    auto finish =
        runtime::execute_vu0(micro, native_data, native, loaded->vu_blocks());
    auto expected = interpreter::vu::execute(micro, reference_data, reference);
    REQUIRE(finish);
    REQUIRE(expected);
    CHECK(finish->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(finish->execution.retired == 3);
    CHECK(finish->native_blocks == 1);
    CHECK(finish->interpreted_blocks == 1);
    CHECK(native.vi[1] == 7);
    CHECK(native.micro_pc == 56);
    CHECK(native.vi_history_count == 0);
    CHECK(std::memcmp(&native, &reference, sizeof native) == 0);
    CHECK(native_data == reference_data);
  }
}

TEST_CASE(
    "Packaged scalar-I and FMAC operations share native and IR boundaries") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  Memory micro{};
  std::vector<std::byte> bytes(micro.size());
  for (auto [pc, lower, upper] :
       {std::tuple{0u, 0x40000000u, 0x800002ffu},  // LOI2
        std::tuple{8u, 0x40800000u, 0x810008e2u},  // ADDi.x sees2, then LOI4
        std::tuple{16u, 0x40000001u, 0x01020abcu}, // ADDA.x | B32
        std::tuple{24u, 0x41000000u, 0x810008e7u}, // MSUBi.x sees4, then LOI8
        std::tuple{32u, 0x8000033cu, 0x410008e2u}, // E | ADDi.x sees8
        std::tuple{40u, 0x7f800000u, 0x81000922u}}) { // E slot: ADDi.x VF4, LOI
    put(bytes, pc, lower, 4);
    put(bytes, pc + 4, upper, 4);
  }
  std::copy(bytes.begin(), bytes.end(), micro.begin());
  const unsigned leaders[] = {8, 16, 32};
  std::vector<ps2::VuBlock> blocks;
  for (unsigned entry : {0u, 8u, 16u, 32u}) {
    auto block = ps2::build_vu_block(micro, entry, leaders);
    REQUIRE(block);
    blocks.push_back(std::move(*block));
  }
  ReEmotionVuStateV7 initial{};
  initial.vf[1][0] = 0x3f800000;
  initial.vf[2][0] = 0x40a00000;
  auto reference = initial;
  Memory reference_data{};
  auto expected = interpreter::vu::execute(micro, reference_data, reference);
  REQUIRE(expected);
  CHECK(expected->reason == interpreter::vu::ExitReason::completed);
  CHECK(expected->retired == 6);
  CHECK(reference.vf[3][0] == 0x41100000); // 9
  CHECK(reference.acc[0] == 0x40c00000);   // 6
  CHECK(reference.vf[4][0] == 0x41100000); // E slot reads old I8, yields9.
  CHECK(reference.scalar_i == 0x7f800000); // Then retires raw I bits.
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(serial, {mode}, {}, blocks);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    REQUIRE(loaded);
    auto state = initial;
    Memory data{};
    auto actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->native_blocks == 4);
    CHECK(actual->interpreted_blocks == 0);
    CHECK(actual->execution.retired == 6);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(data == reference_data);
    state = initial;
    actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {5});
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::pair_limit);
    CHECK(state.end_pending == 1);
    CHECK(state.scalar_i == 0x41000000);
    CHECK(state.vf[4][0] == 0);
    actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::completed);
    CHECK(actual->execution.retired == 1);
    CHECK(actual->interpreted_blocks == 1);
    CHECK(actual->native_blocks == 0);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    state = initial;
    actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {3});
    REQUIRE(actual);
    CHECK(actual->execution.reason == interpreter::vu::ExitReason::pair_limit);
    CHECK(state.scalar_i == 0x40800000);
    CHECK(state.vf[3][0] == 0x40400000); // same-pair old I result3
    CHECK(state.branch_pending == 1);
    CHECK(state.branch_target == 32);
    actual = runtime::execute_vu0(micro, data, state, loaded->vu_blocks());
    REQUIRE(actual);
    CHECK(actual->interpreted_blocks ==
          1); // pending slot loads I8 exactly once
    CHECK(actual->native_blocks == 1);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(data == reference_data);
    // LOI bits participate in source identity. Changed raw bytes must execute
    // afresh, even with the old package candidate still present.
    auto changed = micro;
    for (unsigned i = 0; i < 4; ++i)
      changed[i] = std::byte(0x40c00000u >> (8 * i)); // LOI6
    state = initial;
    actual =
        runtime::execute_vu0(changed, data, state, loaded->vu_blocks(), {2});
    REQUIRE(actual);
    CHECK(actual->interpreted_blocks == 1);
    CHECK(state.vf[3][0] == 0x40e00000); // 7, never the old3
    CHECK(state.scalar_i == 0x40800000);
  }
}

TEST_CASE("Packaged VU control blocks execute and mix with current-byte "
          "interpretation") {
  auto serial = read_guest("REEMOTION_TEST_ELF");
  auto control = read_guest("REEMOTION_TEST_VU0_ELF");
  auto blocks = aot::discover_vu0_blocks(control);
  REQUIRE(blocks);
  REQUIRE(blocks->size() > 20);
  auto micro = control_micro();
  select_program(*blocks, micro);
  Memory reference_data{};
  ReEmotionVuStateV7 reference{};
  auto interpreted =
      interpreter::vu::execute(micro, reference_data, reference, {10000});
  REQUIRE(interpreted);
  REQUIRE_MESSAGE(interpreted->reason == interpreter::vu::ExitReason::completed,
                  interpreted->message);
  for (unsigned i = 0; i < vu_control_fixture::case_count; ++i)
    for (unsigned c = 0; c < 4; ++c) {
      CHECK(read32(reference_data, (16 + i * 2) * 16 + c * 4) ==
            vu_control_fixture::cases[i].marker);
      CHECK(read32(reference_data, (17 + i * 2) * 16 + c * 4) ==
            vu_control_fixture::cases[i].slot);
    }
  {
    const auto optimization = aot::LlvmOptimization::o3;
    auto text =
        aot::lower_module_with_vu_to_llvm(serial, *blocks, {optimization});
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    auto object =
        reemotion::test::compile_object(serial, {optimization}, {}, *blocks);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
    auto loaded = runtime::load_host_package(
        *package,
        {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
        reemotion::runtime::default_hle_exports());
    // These explicit providers are test mocks; this suite executes only VU
    // blocks.
    REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
    REQUIRE(loaded->vu_blocks().size() == blocks->size());
    Memory data{};
    ReEmotionVuStateV7 state{};
    auto result =
        runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {10000});
    REQUIRE(result);
    REQUIRE_MESSAGE(result->execution.reason ==
                        interpreter::vu::ExitReason::completed,
                    result->execution.message);
    CHECK(data == reference_data);
    CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
    CHECK(result->execution.retired == interpreted->retired);
    CHECK(result->native_blocks > 10);
    CHECK(result->interpreted_blocks == 0);
    if (optimization == aot::LlvmOptimization::o3) {
      const auto *path = std::getenv("REEMOTION_TEST_VU0_PACKAGE_OUTPUT");
      REQUIRE(path);
      REQUIRE(support::file_io::publish(path, *package));
      auto obj = std::filesystem::path(path).parent_path() / "control.O3.o";
      REQUIRE(support::file_io::publish(obj, *object));
      // Legal counters unrelated to this block must survive entry checks
      // and decay exactly as in interpretation, rather than forcing a miss.
      data = {};
      state = {};
      state.vf_ready[31][3] = 3;
      state.acc_ready[3] = 2;
      state.vi_ready[15] = 1;
      state.vi_branch_ready[15] = 1;
      state.vi_history_count = state.vi_history_cursor = 1;
      auto ready_reference = state;
      Memory ready_data{};
      auto ready_run = interpreter::vu::execute_block(
          micro, ready_data, ready_reference, {blocks->front().pairs.size()});
      REQUIRE(ready_run);
      CHECK(ready_run->reason == interpreter::vu::ExitReason::next);
      auto ready_native =
          runtime::execute_vu0(micro, data, state, loaded->vu_blocks(),
                               {blocks->front().pairs.size()});
      REQUIRE(ready_native);
      CHECK(ready_native->execution.reason ==
            interpreter::vu::ExitReason::pair_limit);
      CHECK(ready_native->native_blocks == 1);
      CHECK(ready_native->interpreted_blocks == 0);
      CHECK(ready_native->execution.retired == ready_run->retired);
      CHECK(data == ready_data);
      CHECK(std::memcmp(&state, &ready_reference, sizeof state) == 0);
      // Excluding the second entry forces native -> interpreter -> native.
      std::vector<runtime::VuNativeBlock> subset(loaded->vu_blocks().begin(),
                                                 loaded->vu_blocks().end());
      subset.erase(subset.begin() + 1);
      data = {};
      state = {};
      result = runtime::execute_vu0(micro, data, state, subset, {10000});
      REQUIRE(result);
      CHECK(result->execution.reason == interpreter::vu::ExitReason::completed);
      CHECK(result->interpreted_blocks > 0);
      CHECK(result->native_blocks > 0);
      CHECK(data == reference_data);
      CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
      // Native pair limit captures the branch; a new invocation retires its
      // slot through the interpreter before returning to native blocks.
      data = {};
      state = {};
      unsigned branch_pairs = blocks->front().pairs.size() - 1;
      result = runtime::execute_vu0(micro, data, state, loaded->vu_blocks(),
                                    {branch_pairs});
      REQUIRE(result);
      CHECK(result->execution.reason ==
            interpreter::vu::ExitReason::pair_limit);
      CHECK(state.branch_pending == 1);
      auto resumed = runtime::execute_vu0(micro, data, state,
                                          loaded->vu_blocks(), {10000});
      REQUIRE(resumed);
      CHECK(resumed->execution.reason ==
            interpreter::vu::ExitReason::completed);
      CHECK(resumed->interpreted_blocks >= 1);
      CHECK(data == reference_data);
      CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
      CHECK(result->execution.retired + resumed->execution.retired ==
            interpreted->retired);
      // Change the first B delay slot from increment 1 to increment 2.
      // The old native block must miss, while later unchanged blocks hit.
      // Repeated one-pair budgets exercise every branch/slot boundary,
      // including the backwards loop and overlapping JALR source/link.
      data = {};
      state = {};
      std::uint64_t total = 0;
      unsigned resumes = 0;
      while (state.end_pending != 2 && resumes++ < 1000) {
        auto part =
            runtime::execute_vu0(micro, data, state, loaded->vu_blocks(), {1});
        REQUIRE(part);
        CHECK((
            part->execution.reason == interpreter::vu::ExitReason::pair_limit ||
            part->execution.reason == interpreter::vu::ExitReason::completed));
        CHECK(part->execution.retired == 1);
        total += part->execution.retired;
      }
      CHECK(state.end_pending == 2);
      CHECK(total == interpreted->retired);
      CHECK(data == reference_data);
      CHECK(std::memcmp(&state, &reference, sizeof state) == 0);
      auto changed = micro;
      changed[48] = std::byte{2};
      CHECK(loaded->find_vu_block(changed, 0) == nullptr);
      CHECK(loaded->find_vu_block(micro, 0) != nullptr);
      Memory changed_reference{};
      ReEmotionVuStateV7 changed_state{};
      auto changed_run = interpreter::vu::execute(changed, changed_reference,
                                                  changed_state, {10000});
      REQUIRE(changed_run);
      CHECK(changed_run->reason == interpreter::vu::ExitReason::completed);
      CHECK(read32(changed_reference, 17 * 16) == 2);
      data = {};
      state = {};
      result = runtime::execute_vu0(changed, data, state, loaded->vu_blocks(),
                                    {10000});
      REQUIRE(result);
      CHECK(result->execution.reason == interpreter::vu::ExitReason::completed);
      CHECK(result->interpreted_blocks > 0);
      CHECK(result->native_blocks > 0);
      CHECK(data == changed_reference);
      CHECK(std::memcmp(&state, &changed_state, sizeof state) == 0);
      CHECK(result->execution.retired == changed_run->retired);
      // Two actual packaged contents can share one entry address.
      const unsigned end =
          blocks->front().micro_pc + blocks->front().bytes.size();
      auto variant = ps2::build_vu_block(changed, 0, std::span(&end, 1));
      REQUIRE(variant);
      std::array versions{blocks->front(), *variant};
      auto versions_object =
          reemotion::test::compile_object(serial, {optimization}, {}, versions);
      REQUIRE(versions_object);
      auto versions_package = aot::link_single_object(*versions_object);
      REQUIRE(versions_package);
      auto versions_loaded = runtime::load_host_package(
          *versions_package,
          {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
          reemotion::runtime::default_hle_exports());
      REQUIRE(versions_loaded);
      REQUIRE(versions_loaded->vu_blocks().size() == 2);
      auto original_entry = versions_loaded->find_vu_block(micro, 0),
           modified_entry = versions_loaded->find_vu_block(changed, 0);
      REQUIRE(original_entry);
      REQUIRE(modified_entry);
      CHECK(original_entry != modified_entry);
      data = {};
      state = {};
      auto selected = runtime::execute_vu0(changed, data, state,
                                           versions_loaded->vu_blocks(),
                                           {versions[0].pairs.size()});
      REQUIRE(selected);
      CHECK(selected->execution.reason ==
            interpreter::vu::ExitReason::pair_limit);
      CHECK(selected->native_blocks == 1);
      CHECK(state.vi[3] == 2);
      // Move ownership without invalidating the package's borrowed catalogue.
      auto moved = std::move(*versions_loaded);
      CHECK(moved.find_vu_block(changed, 0) == modified_entry);
      // Unrelated MicroMem bytes and all DataMem bytes are outside hashes.
      changed = micro;
      changed[4095] = std::byte{42};
      CHECK(loaded->find_vu_block(changed, 0) != nullptr);
      auto descriptor = section(*object, ".reemotion.vu.blocks");
      REQUIRE(descriptor != 0);
      for (auto [offset, value, width] :
           std::initializer_list<std::tuple<unsigned, std::uint64_t, unsigned>>{
               {0, 31, 4},
               {4, 4, 4},
               {8, 7, 4},
               {12, 0, 4},
               {16, 1, 4},
               {20, 8, 4},
               {24, 2, 4},
               {32, 'Z', 1}}) {
        auto bad = *object;
        put(bad, descriptor + offset, value, width);
        CHECK_FALSE(aot::link_single_object(bad));
      }
      auto m = manifest(*package), directory = get(*package, m + 160, 8);
      for (auto [offset, value, width] :
           std::initializer_list<std::tuple<unsigned, std::uint64_t, unsigned>>{
               {8, 2, 4},
               {12, 160, 4},
               {172, 32, 4},
               {192, 1, 4},
               {192, 6, 4},
               {196, 4, 4},
               {200, 2, 4},
               {204, 1, 4}}) {
        auto bad = *package;
        put(bad, m + offset, value, width);
        CHECK_FALSE(runtime::load_host_package(
            bad,
            {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
            reemotion::runtime::default_hle_exports()));
      }
      for (auto [offset, value, width] :
           std::initializer_list<std::tuple<unsigned, std::uint64_t, unsigned>>{
               {0, 4, 4},
               {4, 4096, 4},
               {8, 0, 4},
               {12, 2, 4},
               {16, 0, 8},
               {24, get(*package, m + 176, 8), 8},
               {32, 0, 8}}) {
        auto bad = *package;
        put(bad, directory + offset, value, width);
        CHECK_FALSE(runtime::load_host_package(
            bad,
            {&reemotion_mmio_read_v1, &reemotion_mmio_write_v1, test_clock_v2},
            reemotion::runtime::default_hle_exports()));
      }
      auto old = *package;
      auto note = get(old, 64 + 3 * 56 + 8, 8);
      put(old, note + 32, 0x10002, 4);
      put(old, note + 48, 160, 8);
      auto rejected = runtime::load_host_package(old, {}, {});
      REQUIRE_FALSE(rejected);
      CHECK(rejected.error().message.find("2.1") != std::string::npos);
      CHECK(rejected.error().message.find("3.29") != std::string::npos);
    }
    const auto *path = std::getenv("REEMOTION_TEST_VU0_PACKAGE_OUTPUT");
    REQUIRE(path);
    auto ll = std::filesystem::path(path).parent_path() / "control.O3.ll";
    auto bytes = std::as_bytes(std::span(text->data(), text->size()));
    REQUIRE(support::file_io::publish(ll, bytes));
  }
}
TEST_CASE(
    "VU candidate hash matches still require complete bytes and placement") {
  Memory micro{};
  std::vector<std::byte> right(8), wrong(8);
  wrong[0] = std::byte{1};
  auto crc = ps2::vu_crc32c(std::span(micro).first(8));
  // Simulate two candidates in a colliding hash bucket, independently of the
  // package parser's CRC integrity checks. The wrong full bytes cannot match.
  runtime::VuNativeBlock candidates[] = {{0, crc, 1, wrong, dummy, 1},
                                         {0, crc, 1, right, dummy, 1}};
  CHECK(runtime::find_vu_block(candidates, micro, 0) == &candidates[1]);
  CHECK(runtime::find_vu_block(candidates, micro, 8) == nullptr);
  CHECK(runtime::find_vu_block(candidates, micro, 0, 2) == nullptr);
}
#include "machine_test_entry.hpp"
