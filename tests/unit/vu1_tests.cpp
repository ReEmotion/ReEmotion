#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/interpreter/vu_interpreter.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/ps2/vu_block.hpp"
#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/fixed_address.h"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/runtime/vu1.hpp"
#include "reemotion/support/file_io.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <tuple>

using namespace reemotion;
namespace {
using Memory = std::array<std::byte, REEMOTION_VU1_MEMORY_BYTES>;
void word(std::span<std::byte> bytes, std::uint32_t at, std::uint32_t value) {
  for (std::uint32_t i = 0; i < 4; ++i)
    bytes[at + i] = std::byte(value >> (8 * i));
}
std::uint32_t word(std::span<const std::byte> bytes, std::uint32_t at) {
  std::uint32_t bits{};
  for (std::uint32_t i = 0; i < 4; ++i)
    bits |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8 * i);
  return bits;
}
void pair(std::span<std::byte> memory, std::uint32_t at,
          std::uint32_t lower = 0x8000033c, std::uint32_t upper = 0x2ff) {
  word(memory, at, lower);
  word(memory, at + 4, upper);
}
} // namespace
TEST_CASE(
    "VU1 VIF control encodings have explicit destination and fixed fields") {
  for (auto [raw, op, dst, name] :
       {std::tuple{0x800106bcu, REEMOTION_VU_XTOP, 1u, "nop | xtop vi1"},
        std::tuple{0x800f06bdu, REEMOTION_VU_XITOP, 15u, "nop | xitop vi15"}}) {
    auto decoded = ps2::decode_vu_pair(raw, 0x2ff, 0x2000);
    REQUIRE(decoded);
    CHECK(decoded->lower.opcode == op);
    CHECK(decoded->lower.destination == dst);
    CHECK(decoded->lower.source == 0);
    CHECK(decoded->lower.target == 0);
    CHECK(decoded->lower.mask == 0);
    CHECK(ps2::format_vu_pair(*decoded) == name);
  }
  for (auto raw : {0x802106bcu, 0x80010ebcu, 0x801006bdu}) {
    auto decoded = ps2::decode_vu_pair(raw, 0x2ff, 0);
    REQUIRE_FALSE(decoded);
    CHECK(decoded.error().kind == ps2::VuDecodeErrorKind::reserved_encoding);
  }
}
TEST_CASE("VU1 high instruction and data addresses do not alias VU0 capacity") {
  Memory micro{}, data{};
  pair(micro, 0x2000, 0x01e10300); // LQ VF1,768(VI0)
  pair(micro, 0x2008, 0x03e00b01); // SQ VF1,769(VI0), waits for LQ
  pair(micro, 0x2010, 0x8000033c, 0x400002ff);
  pair(micro, 0x2018);
  for (std::uint32_t c = 0; c < 4; ++c) {
    word(data, 0x3000 + c * 4, 0x12345670 + c);
    word(data, 0x1000 + c * 4, 0xdeadbeef);
  }
  ReEmotionVuStateV7 state{};
  state.micro_pc = 0x2000;
  auto result =
      interpreter::vu::execute(micro, data, state, {0, {}, ps2::VuUnit::vu1});
  REQUIRE(result);
  CHECK(result->reason == interpreter::vu::ExitReason::completed);
  CHECK(result->retired == 4);
  CHECK(state.micro_pc == 0x2020);
  for (std::uint32_t c = 0; c < 4; ++c) {
    CHECK(word(data, 0x3010 + c * 4) == 0x12345670 + c);
    CHECK(word(data, 0x1010 + c * 4) == 0);
    CHECK(word(data, 0x1000 + c * 4) == 0xdeadbeef);
  }
  auto block = ps2::build_vu_block(micro, 0x2000, {}, {}, ps2::VuUnit::vu1);
  REQUIRE(block);
  CHECK(block->unit == ps2::VuUnit::vu1);
  CHECK(block->bytes.size() == 32);
  CHECK(block->crc32c == ps2::vu_crc32c(std::span(micro).subspan(0x2000, 32)));
  CHECK_FALSE(ps2::build_vu_block(micro, 0x2000));
  CHECK_FALSE(interpreter::vu::execute(micro, data, state));
}
TEST_CASE("VU1 E delay pairs reject external synchronization before effects") {
  Memory micro{}, data{};
  pair(micro, 0x2000, 0x8000033c, 0x400002ff);
  for (auto lower : {0x800106bcu, 0x800206bdu, 0x01e10300u, 0x03e00b01u}) {
    CAPTURE(lower);
    pair(micro, 0x2008, lower, 0x010208e8);
    ReEmotionVuStateV7 state{};
    state.micro_pc = 0x2000;
    ReEmotionVuVifInputs vif{0x300, 0x155};
    auto accepted = interpreter::vu::execute(micro, data, state,
                                             {1, {}, ps2::VuUnit::vu1, &vif});
    REQUIRE(accepted);
    state.vf[1][0] = 0x3f800000;
    state.vf_ready[1][0] = 3;
    const auto before = state;
    const auto before_data = data;
    auto rejected = interpreter::vu::execute(micro, data, state,
                                             {0, {}, ps2::VuUnit::vu1, &vif});
    REQUIRE(rejected);
    CHECK(rejected->reason == interpreter::vu::ExitReason::unsupported);
    CHECK(rejected->retired == 0);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
    CHECK(data == before_data);
    const std::uint32_t entry = 0x2000;
    CHECK_FALSE(ps2::build_vu_block(micro, entry, {}, {}, ps2::VuUnit::vu1));
  }
}

TEST_CASE("VU1 wraps its qword bank without VU0 register-window rejection") {
  Memory micro{}, data{};
  pair(micro, 0, 0x01e20800); // LQ VF2,0(VI1)
  ReEmotionVuStateV7 state{};
  state.vi[1] = 0x400;
  word(data, 0, 0x12345678);
  auto result =
      interpreter::vu::execute(micro, data, state, {1, {}, ps2::VuUnit::vu1});
  REQUIRE(result);
  CHECK(result->reason == interpreter::vu::ExitReason::pair_limit);
  CHECK(state.vf[2][0] == 0x12345678);
  CHECK(state.vi[1] == 0x400);
}
TEST_CASE(
    "VU1 captured indirect targets survive pair budget stops above 4 KiB") {
  Memory micro{}, data{};
  pair(micro, 0, 0x48000800); // JR VI1
  pair(micro, 8, 0x10010800); // IADDIU VI1,VI1,0 in slot
  pair(micro, 0x3000, 0x8000033c, 0x400002ff);
  pair(micro, 0x3008);
  ReEmotionVuStateV7 state{};
  state.vi[1] = 0x600;
  auto result =
      interpreter::vu::execute(micro, data, state, {1, {}, ps2::VuUnit::vu1});
  REQUIRE(result);
  CHECK(result->reason == interpreter::vu::ExitReason::pair_limit);
  CHECK(state.branch_pending == 1);
  CHECK(state.branch_target == 0x3000);
  state.vi[1] =
      1; // Resume the captured target, never recompute from this value.
  result =
      interpreter::vu::execute(micro, data, state, {0, {}, ps2::VuUnit::vu1});
  REQUIRE(result);
  CHECK(result->reason == interpreter::vu::ExitReason::completed);
  CHECK(result->retired == 3);
  CHECK(state.micro_pc == 0x3010);
}
TEST_CASE(
    "VU1 XTOP observes explicit inputs and unsupported pairs have no effects") {
  Memory micro{}, data{};
  pair(micro, 0, 0x800106bc);
  pair(micro, 8, 0x800206bd);
  pair(micro, 16, 0x8000033c, 0x400002ff);
  pair(micro, 24);
  ReEmotionVuStateV7 state{};
  state.vi[1] = 77;
  const auto before = state;
  auto result =
      interpreter::vu::execute(micro, data, state, {0, {}, ps2::VuUnit::vu1});
  REQUIRE(result);
  CHECK(result->reason == interpreter::vu::ExitReason::unsupported);
  CHECK(result->retired == 0);
  CHECK(std::memcmp(&before, &state, sizeof state) == 0);
  ReEmotionVuVifInputs inputs{0x3ab, 0x5cd};
  result = interpreter::vu::execute(micro, data, state,
                                    {0, {}, ps2::VuUnit::vu1, &inputs});
  REQUIRE(result);
  CHECK(result->reason == interpreter::vu::ExitReason::completed);
  CHECK(state.vi[1] == 0x3ab);
  CHECK(state.vi[2] == 0x1cd);
}
TEST_CASE(
    "VU1 EE windows validate extent aliases width and current uploaded bytes") {
  runtime::Vu1 vu;
  for (auto base : {0x11008000u, 0x1100c000u})
    for (auto width : {1u, 2u, 4u, 8u, 16u}) {
      REQUIRE(vu.write(base + 0x4000 - width, width, 0x12345678, 0x9abcdef0) ==
              0);
      unsigned __int128 out{};
      REQUIRE(vu.read(base + 0x4000 - width, width, out) == 0);
      CHECK((std::uint32_t(out) & (width == 1   ? 255
                                   : width == 2 ? 65535
                                                : UINT32_MAX)) ==
            (0x12345678u & (width == 1   ? 255
                            : width == 2 ? 65535
                                         : UINT32_MAX)));
      CHECK(vu.read(base + 0x4000 - 1, 2, out) == 3);
      for (auto alias : {0u, 0x80000000u, 0xa0000000u}) {
        std::uint32_t offset{};
        CHECK(reemotion_fixed_address_v0(base + alias, width, &offset) == 3);
        CHECK(offset == base);
      }
    }
  REQUIRE(vu.write(0x11008000, 8, UINT64_C(0x400002ff8000033c), 0) == 0);
  REQUIRE(vu.write(0x11008008, 8, UINT64_C(0x000002ff8000033c), 0) == 0);
  CHECK(vu.start(0, false, {}) == 0);
  CHECK(vu.starts() == 1);
  CHECK(vu.retired() == 2);
  REQUIRE(vu.write(0x11008000, 4, 0xffffffff, 0) == 0);
  const auto before = vu.state();
  CHECK(vu.start(0, false, {}) == 3);
  CHECK(std::memcmp(&before, &vu.state(), sizeof before) == 0);
  CHECK(vu.starts() == 1);
}

TEST_CASE("VU1 partial execution failures retain stores and forbid replay") {
  runtime::Vu1 vu;
  REQUIRE(vu.write(0x1100c000, 16, UINT64_MAX, UINT64_MAX) == 0);
  // SQ VF00 commits (0,0,0,1) before the next pair fails or exhausts a
  // diagnostic budget. Neither outcome may turn into a replayable VIF start.
  REQUIRE(vu.write(0x11008000, 8, UINT64_C(0x000002ff03e00000), 0) == 0);
  REQUIRE(vu.write(0x11008008, 8, UINT64_C(0x000002ffffffffff), 0) == 0);
  std::uint64_t limit = 0;
  SUBCASE("unsupported after a committed store") {}
  SUBCASE("pair budget after a committed store") { limit = 1; }
  CHECK(vu.start(0, false, {}, limit) == REEMOTION_RUNTIME_HOST_FAILURE);
  CHECK_FALSE(vu.busy());
  CHECK(vu.retired() == 1);
  CHECK(vu.starts() == 0);
  CHECK(vu.state().micro_pc == 8);
  unsigned __int128 bits{};
  REQUIRE(vu.read(0x1100c000, 16, bits) == 0);
  CHECK(bits == (static_cast<unsigned __int128>(0x3f800000) << 96));
  // Replacing the rejected bytes cannot recover a terminal invocation or
  // cause its accepted prefix to run again.
  REQUIRE(vu.write(0x11008008, 8, UINT64_C(0x400002ff8000033c), 0) == 0);
  REQUIRE(vu.write(0x11008010, 8, UINT64_C(0x000002ff8000033c), 0) == 0);
  CHECK(vu.start(8, false, {}) == REEMOTION_RUNTIME_HOST_FAILURE);
  CHECK(vu.retired() == 1);
  CHECK(vu.state().micro_pc == 8);
}

TEST_CASE("VU1 execution ignores native catalogues and reads uploaded bytes") {
  Memory micro{}, data{};
  pair(micro, 0, 0x10010007, 0x400002ff); // E | IADDIU VI1,VI0,7.
  pair(micro, 8);
  runtime::VuNativeBlock candidate;
  candidate.unit = ps2::VuUnit::vu1;
  candidate.source = std::span(micro).first(16);
  candidate.crc32c = ps2::vu_crc32c(candidate.source);
  candidate.vu1_entry = [](const void *, void *, ReEmotionVuStateV7 *,
                           std::uint64_t, ReEmotionVuReplyV1 *,
                           const ReEmotionVuVifInputs *) -> std::uint32_t {
    FAIL_CHECK("VU1 must not invoke a native candidate");
    return REEMOTION_VU_FAILURE;
  };
  const std::span<const runtime::VuNativeBlock> candidates{&candidate, 1};
  REQUIRE(runtime::find_vu_block(candidates, micro, 0, 1, ps2::VuUnit::vu1));
  ReEmotionVuStateV7 state{};
  auto result = runtime::execute_vu1(micro, data, state, candidates);
  REQUIRE(result);
  CHECK(result->execution.reason == interpreter::vu::ExitReason::completed);
  CHECK(result->execution.retired == 2);
  CHECK(result->native_blocks == 0);
  CHECK(result->interpreted_blocks == 1);
  CHECK(state.vi[1] == 7);
  // The next upload may arrive from any guest source and replace this PC.
  // Execution uses the new bytes without an offline snapshot or catalogue.
  pair(micro, 0, 0x10010009, 0x400002ff);
  state = {};
  result = runtime::execute_vu1(micro, data, state, candidates);
  REQUIRE(result);
  CHECK(result->execution.reason == interpreter::vu::ExitReason::completed);
  CHECK(result->native_blocks == 0);
  CHECK(state.vi[1] == 9);
}

TEST_CASE(
    "VU1 worker slices preserve E and branch delay state without restarting") {
  for (bool branch : {false, true}) {
    runtime::Vu1 vu;
    auto micro = std::as_writable_bytes(vu.micro());
    for (unsigned i = 0; i < 257; ++i)
      pair(micro, i * 8);
    if (branch) {
      pair(micro, 255 * 8, 0x40000100); // B to0x1000; slot remains pending.
      pair(micro, 256 * 8, 0x10010005);
      pair(micro, 0x1000, 0x8000033c, 0x400002ff);
      pair(micro, 0x1008);
    } else {
      pair(micro, 255 * 8, 0x10010007, 0x400002ff);
      pair(micro, 256 * 8, 0x10020801); // E slot: VI2=VI1+1.
    }
    REQUIRE(vu.begin(0, false, {}) == 0);
    REQUIRE(vu.step() == 0);
    CHECK(vu.busy());
    CHECK(vu.retired() == 256);
    CHECK(vu.starts() == 0);
    CHECK(vu.state().micro_pc == 0x800);
    CHECK((branch ? vu.state().branch_pending : vu.state().end_pending) == 1);
    REQUIRE(vu.step() == 0);
    CHECK_FALSE(vu.busy());
    CHECK(vu.starts() == 1);
    CHECK(vu.retired() == (branch ? 259 : 257));
    CHECK(vu.state().vi[1] == (branch ? 5 : 7));
    if (!branch)
      CHECK(vu.state().vi[2] == 8);
  }
}

TEST_CASE("VU1 diagnostic limit spans worker slices and retains its prefix") {
  runtime::Vu1 vu;
  auto micro = std::as_writable_bytes(vu.micro());
  for (unsigned i = 0; i < 260; ++i)
    pair(micro, i * 8);
  pair(micro, 258 * 8, 0x8000033c, 0x400002ff);
  REQUIRE(vu.begin(0, false, {}, 257) == 0);
  REQUIRE(vu.step() == 0);
  CHECK(vu.busy());
  CHECK(vu.step() == REEMOTION_RUNTIME_HOST_FAILURE);
  CHECK_FALSE(vu.busy());
  CHECK(vu.retired() == 257);
  CHECK(vu.starts() == 0);
  CHECK(vu.state().micro_pc == 257 * 8);
  CHECK(vu.begin(0, false, {}) == REEMOTION_RUNTIME_HOST_FAILURE);
}

TEST_CASE(
    "VU1 runtime upload and MSCNT execute with native or interpreted EE") {
  const auto *ee_path = std::getenv("REEMOTION_TEST_EE_ELF");
  const auto *micro_path = std::getenv("REEMOTION_TEST_VU1_BYTES");
  const auto *expected_path = std::getenv("REEMOTION_TEST_EE_OUTPUT");
  REQUIRE(ee_path);
  REQUIRE(micro_path);
  REQUIRE(expected_path);
  auto elf = aot::read_ps2_elf(ee_path);
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  auto raw = support::file_io::read(micro_path);
  REQUIRE(raw);
  REQUIRE(raw->size() == 24 * 8);
  auto objects =
      reemotion::test::compile_objects(*module, {aot::LlvmOptimization::o3});
  REQUIRE_MESSAGE(objects, (objects ? "" : objects.error().message));
  std::vector<std::span<const std::byte>> inputs;
  for (const auto &object : *objects)
    inputs.push_back(object);
  auto package = aot::link_objects(inputs);
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  auto loaded = runtime::load_host_package(
      *package,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2},
      runtime::default_hle_exports());
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  CHECK(loaded->vu_blocks().empty());
  auto output = support::file_io::read(expected_path);
  REQUIRE(output);
  std::string expected;
  for (auto byte : *output) {
    const auto character = static_cast<char>(byte);
    if (character == '\n')
      expected += '\r';
    expected += character;
  }
  for (auto engine :
       {runtime::SerialEngine::automatic, runtime::SerialEngine::interpreter}) {
    runtime::SerialOptions options;
    options.engine = engine;
    auto result = runtime::execute_serial_package(*package, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->output == expected);
    CHECK(result->exit_code == 0);
    CHECK(result->vu1_starts == 2);
    CHECK(result->vu1_retired == 24);
    CHECK(result->vu1_native_blocks == 0);
    CHECK(result->vu1_interpreted_blocks == 2);
    CHECK((result->ee_native_entries > 0) ==
          (engine == runtime::SerialEngine::automatic));
    CHECK(result->used_interpreter ==
          (engine == runtime::SerialEngine::interpreter)); // EE execution.
  }
  const auto *published = std::getenv("REEMOTION_TEST_EE_VU_PACKAGE");
  REQUIRE(published);
  REQUIRE(support::file_io::publish(published, *package));
}

TEST_CASE("VU1 XGKICK validates domain and commits its upper half once after "
          "acceptance") {
  Memory micro{}, data{};
  pair(micro, 0, 0x80000efc, 0x010208e8); // XGKICK VI1 + ADD.x VF3,VF1,VF2.
  pair(micro, 8, 0x8000033c, 0x400002ff);
  pair(micro, 16);
  ReEmotionVuStateV7 state{};
  state.vi[1] = 0x7ff;
  state.vf[1][0] = 0x3f800000;
  state.vf[2][0] = 0x40000000;
  state.vi_ready[1] = 3;
  struct Capture {
    unsigned calls{};
    bool ready{};
  } capture;
  interpreter::vu::RunOptions options{0,
                                      {},
                                      ps2::VuUnit::vu1,
                                      nullptr,
                                      &capture,
                                      [](void *p, std::uint32_t address) {
                                        auto &s = *static_cast<Capture *>(p);
                                        ++s.calls;
                                        CHECK(address == 1023);
                                        return s.ready ? 0u : 5u;
                                      }};
  const auto before = state;
  auto wait = interpreter::vu::execute(micro, data, state, options);
  REQUIRE(wait);
  CHECK(wait->reason == interpreter::vu::ExitReason::waiting);
  CHECK(wait->retired == 0);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  capture.ready = true;
  auto done = interpreter::vu::execute(micro, data, state, options);
  REQUIRE(done);
  CHECK(done->reason == interpreter::vu::ExitReason::completed);
  CHECK(done->retired == 3);
  CHECK(state.vf[3][0] == 0x40400000);
  CHECK(capture.calls == 2);
  state = before;
  options.unit = ps2::VuUnit::vu0;
  auto wrong =
      interpreter::vu::execute(std::span(micro).first(4096),
                               std::span(data).first(4096), state, options);
  REQUIRE(wrong);
  CHECK(wrong->reason == interpreter::vu::ExitReason::unsupported);
  CHECK(capture.calls == 2);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  state = before;
  state.end_pending = 1;
  options.unit = ps2::VuUnit::vu1;
  wrong = interpreter::vu::execute(micro, data, state, options);
  REQUIRE(wrong);
  CHECK(wrong->reason == interpreter::vu::ExitReason::unsupported);
  CHECK(capture.calls == 2);
  for (auto bad : {0x802006fcu, 0x800106fcu, 0x800086fcu})
    CHECK_FALSE(ps2::decode_vu_pair(bad, 0x2ff, 0));
}
