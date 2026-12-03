#include "mapping_test_view.hpp"
#include "passes/bitstream_pattern.hpp"
#include "stub/ee_code_pages.h"
#include "stub/ee_context_stub.h"
#include <doctest/doctest.h>

#include <array>
#include <cstring>
#include <sys/mman.h>
#include <vector>

namespace {
struct ClockObservation {
  unsigned calls{};
  uint32_t status{};
  uint64_t extra = 80;
  bool advance = true;
} clock_call;
struct InterruptObservation {
  unsigned calls{};
  uint32_t status{};
  ReEmotionEeContextV1 context{};
  void (*mutate)(ReEmotionMachineV1 *){};
} interrupt_call;
} // namespace

TEST_CASE("Block page proofs preserve manual checks for writes and changed "
          "bindings") {
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  std::array<uint8_t, REEMOTION_STUB_SPR_BYTES> scratch{};
  TestMemoryView view{ram.data(), scratch.data()};
  std::vector<int32_t> ram_pages(REEMOTION_STUB_RAM_BYTES / 4096, 1);
  std::array<int32_t, REEMOTION_STUB_SPR_BYTES / 4096> spr_pages{1, 1, 1, 1};
  ReEmotionEeCodePagesV1 proof{};
  proof.page_shift = 12;
  proof.pages[0] = ram_pages.data();
  proof.pages[1] = spr_pages.data();
  proof.page_count[0] = ram_pages.size();
  proof.page_count[1] = spr_pages.size();
  proof.memory = &view;
  proof.mapping = view.mapping;
  proof.mapping_identity = view.mapping->identity;
  proof.backing[0] = ram.data();
  proof.backing[1] = scratch.data();
  ReEmotionEeCodeStateV1 code{5,       1,       REEMOTION_EE_CODE_PAGES_V1,
                              nullptr, nullptr, &proof.dirty};
  ReEmotionMachineV1 machine{};
  machine.memory = &view;
  machine.code = &code;
  const std::array<uint32_t, 2> expected{0x24040001, 0x0000000d};
  for (unsigned variant = 0; variant < 10; ++variant) {
    CAPTURE(variant);
    proof.dirty = 0;
    code.manual = 1;
    code.reserved = REEMOTION_EE_CODE_PAGES_V1;
    view.mapping = &view.binding.state;
    view.mapping->identity = proof.mapping_identity;
    auto replacement = *view.mapping;
    std::fill(ram_pages.begin(), ram_pages.end(), 1);
    const uint32_t pc = variant == 2 ? 0x1ffc : 0x1000;
    std::memcpy(ram.data() + pc, expected.data(), sizeof(expected));
    if (variant) {
      ram[pc + 4] ^= 1;
      // Mark the actual physical page writable, except when testing that a
      // changed binding or missing capability refuses the old page proof.
      if (variant < 4 || variant == 8)
        ram_pages[(pc + 4) / 4096] = variant == 3 ? 0 : 2;
      if (variant == 4)
        code.reserved = 0; // Older Runtime/package interoperability.
      if (variant == 5)
        code.reserved ^= 1;
      if (variant == 6) {
        view.mapping = &replacement;
      }
      if (variant == 7)
        ++view.mapping->identity;
      if (variant == 8)
        proof.dirty = 1;
      if (variant == 9)
        proof.backing[1] = nullptr;
    }
    ReEmotionEeContextV1 cpu{}, shared{};
    cpu.gpr[7] = 0x12345678;
    auto status =
        reemotion_stub_code_point_v1(&machine, &cpu, &shared, expected.data(),
                                     expected.size(), pc, 0, 0, 0, 0, 1, pc);
    CHECK(status == (variant ? 1 : 0));
    CHECK(cpu.gpr[7] == 0x12345678);
    // Once writable, later writes without a new fault still require compares.
    if (variant == 1) {
      const auto epoch = code.epoch;
      ram[pc + 4] ^= 1;
      CHECK(reemotion_stub_code_point_v1(&machine, &cpu, &shared,
                                         expected.data(), expected.size(), pc,
                                         0, 0, 0, 0, 1, pc) == 0);
      ram[pc] ^= 1;
      CHECK(reemotion_stub_code_point_v1(&machine, &cpu, &shared,
                                         expected.data(), expected.size(), pc,
                                         0, 0, 0, 0, 1, pc) == 1);
      CHECK(code.epoch == epoch);
    }
  }
}
extern "C" uint32_t reemotion_ee_clock_v2(ReEmotionMachineV1 *machine) {
  ++clock_call.calls;
  if (!clock_call.status && clock_call.advance)
    machine->ee_next_boundary_fp8 = machine->ee_cost_fp8 + clock_call.extra;
  return clock_call.status;
}
extern "C" uint32_t reemotion_ee_interrupt_v1(ReEmotionMachineV1 *machine,
                                              ReEmotionEeContextV1 *cpu) {
  ++interrupt_call.calls;
  interrupt_call.context = *cpu;
  if (interrupt_call.mutate)
    interrupt_call.mutate(machine);
  return interrupt_call.status;
}

TEST_CASE("Interrupt returns reject changed captured memory bindings") {
  std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  std::array<std::uint8_t, REEMOTION_STUB_SPR_BYTES> scratch{};
  for (unsigned kind = 0; kind != 5; ++kind) {
    CAPTURE(kind);
    clock_call = {};
    interrupt_call = {};
    interrupt_call.mutate = +[](ReEmotionMachineV1 *machine) {
      auto kind = *static_cast<unsigned *>(machine->clock_service);
      if (kind == 0)
        machine->memory->reserved = 1;
      if (kind == 1)
        machine->memory->protected_count = 1;
      if (kind == 2) {
        static const ReEmotionProtectedRangeV0 range{};
        machine->memory->protected_ranges = &range;
      }
      if (kind == 3)
        machine->memory->ram = nullptr;
      if (kind == 4)
        machine->memory->scratchpad = nullptr;
    };
    TestMemoryView view{ram.data()};
    view.scratchpad = scratch.data();
    ReEmotionMachineV1 machine{&view, nullptr, 0, 1, &kind};
    ReEmotionEeContextV1 local{}, shared{};
    local.gpr[16] = (ReEmotionB128(0x1234) << 64) | 0x5678;
    CHECK(reemotion_stub_quota_events_v1(&machine, &local, &shared, 1, 1,
                                         0x1020, 0, 0, 0) == 4);
    CHECK(interrupt_call.calls == 1);
    CHECK(machine.ee_cost_fp8 == 1);
    CHECK(shared.pc == 0x1020);
    CHECK(shared.gpr[16] == local.gpr[16]);
  }
  interrupt_call = {};
}

TEST_CASE("Machine quota uses fp8 units and calls Runtime only at exhaustion") {
  clock_call = {};
  TestMemoryView view{};
  std::array<unsigned char, 16> opaque{};
  ReEmotionEeContextV1 context{};
  context.gpr[2] = (ReEmotionB128(123) << 64) | 456;
  const auto saved_context = context;
  ReEmotionMachineV1 machine{
      &view,
      reinterpret_cast<ReEmotionHleMachine *>(opaque.data()),
      0,
      80,
      opaque.data(),
      0,
      nullptr,
      0};
  CHECK(sizeof(machine) == REEMOTION_MACHINE_BYTES);
  CHECK(alignof(ReEmotionMachineV1) == 16);
  CHECK(reemotion_stub_consume_v1(&machine, 79) == 0);
  CHECK(machine.ee_cost_fp8 == 79);
  CHECK(clock_call.calls == 0);
  CHECK(reemotion_stub_consume_v1(&machine, 0) == 0);
  CHECK(clock_call.calls == 0);
  CHECK(reemotion_stub_consume_v1(&machine, 1) == 0);
  CHECK(clock_call.calls == 1);
  CHECK(machine.ee_cost_fp8 == 80);
  CHECK(machine.ee_next_boundary_fp8 == 160);
  CHECK(reemotion_stub_consume_v1(&machine, 100) == 0);
  CHECK(clock_call.calls == 2);
  CHECK(machine.ee_cost_fp8 == 180);
  CHECK(machine.ee_next_boundary_fp8 == 260);
  CHECK(reemotion_stub_consume_v1(&machine, 79) == 0);
  CHECK(clock_call.calls == 2);
  CHECK(machine.memory == &view);
  CHECK(machine.hle == reinterpret_cast<ReEmotionHleMachine *>(opaque.data()));
  CHECK(machine.clock_service == opaque.data());
  CHECK(view.ram == nullptr);
  CHECK(opaque == std::array<unsigned char, 16>{});
  CHECK(std::memcmp(&context, &saved_context, sizeof(context)) == 0);
}

TEST_CASE(
    "Quota event handoff publishes only a successful exhausted continuation") {
  clock_call = {};
  interrupt_call = {};
  TestMemoryView view{};
  ReEmotionMachineV1 machine{&view, nullptr, 0, 80, nullptr, 0, nullptr, 0};
  ReEmotionEeContextV1 local{}, shared{};
  local.gpr[16] = (ReEmotionB128(0x1234) << 64) | 0x5678;
  CHECK(reemotion_stub_quota_events_v1(&machine, &local, &shared, 79, 1, 0x1010,
                                       0, 0, 0) == 0);
  CHECK(interrupt_call.calls == 0);
  CHECK(shared.gpr[16] == 0);
  CHECK(reemotion_stub_quota_events_v1(&machine, &local, &shared, 1, 1, 0x1020,
                                       0, 0, 0) == 0);
  CHECK(interrupt_call.calls == 1);
  CHECK(interrupt_call.context.pc == 0x1020);
  CHECK(interrupt_call.context.gpr[16] == local.gpr[16]);
  CHECK(reemotion_stub_quota_events_v1(&machine, &local, &shared, 80, 0, 0, 0,
                                       0, 0) == 0);
  CHECK(interrupt_call.calls == 1); // A failed instruction's committed prefix.
  CHECK(reemotion_stub_quota_events_v1(&machine, &local, &shared, 80, 1, 0x1024,
                                       3, 0x1020, 0x2000) == 0);
  CHECK(interrupt_call.calls == 1); // Captured, unfinished delay slot.
  clock_call.status = 4;
  CHECK(reemotion_stub_quota_events_v1(&machine, &local, &shared, 80, 1, 0x1030,
                                       0, 0, 0) == 4);
  CHECK(interrupt_call.calls == 1);
  CHECK(shared.pc == 0x1030);
  CHECK(machine.ee_cost_fp8 == 320);
  clock_call.status = 0;
  interrupt_call.status = 99;
  CHECK(reemotion_stub_quota_events_v1(&machine, &local, &shared, 1, 1, 0x1040,
                                       0, 0, 0) == 4);
  CHECK(interrupt_call.calls == 2);
  CHECK(shared.pc == 0x1040);
  CHECK(machine.ee_cost_fp8 == 321);
}

TEST_CASE("Pending interrupts survive CPU masking and use normal committed "
          "quota boundaries without another clock call") {
  for (const auto line : {0x400u, 0x800u}) {
    clock_call = {};
    interrupt_call = {};
    TestMemoryView view{};
    ReEmotionCop0StateV1 cop0{};
    cop0.layout_id = REEMOTION_COP0_LAYOUT;
    cop0.status = REEMOTION_COP0_HLE_INITIAL_STATUS;
    ReEmotionMachineV1 machine{&view,   nullptr, 0,     10000,
                               nullptr, 0,       &cop0, line};
    ReEmotionEeContextV1 local{}, shared{};
    local.gpr[4] = 0x12345678;
    auto point = [&](unsigned flags = 0, unsigned position = 1) {
      return reemotion_stub_quota_events_v1(&machine, &local, &shared, 8,
                                            position, 0x1010, flags, 0x100c,
                                            0x2000);
    };
    CHECK(point() == 0); // EIE is initially clear.
    CHECK(interrupt_call.calls == 0);
    cop0.status |= REEMOTION_COP0_EIE;
    cop0.status &= ~line;
    CHECK(point() == 0);
    CHECK(interrupt_call.calls == 0);
    cop0.status |= line;
    for (auto inhibit : {1u, 2u, 4u}) {
      const auto status = cop0.status;
      cop0.status = inhibit == 1 ? status & ~1u : status | inhibit;
      CHECK(point() == 0);
      CHECK(interrupt_call.calls == 0);
      cop0.status = status;
    }
    CHECK(point(3) == 0);    // Never enter during a captured delay tuple.
    CHECK(point(0, 0) == 0); // A failure prefix has no successful successor.
    CHECK(interrupt_call.calls == 0);
    CHECK(point() == 0);
    CHECK(interrupt_call.calls == 1);
    CHECK(shared.pc == 0x1010);
    CHECK(shared.gpr[4] == 0x12345678);
    CHECK(machine.ee_interrupt_pending == line);
    machine.ee_interrupt_pending =
        0; // Provider acknowledgment clears the hint.
    CHECK(point() == 0);
    CHECK(interrupt_call.calls == 1);
    CHECK(clock_call.calls == 0);
    CHECK(machine.ee_cost_fp8 == 72);
  }
}

TEST_CASE(
    "C entry helper validates before execution and preserves incoming PC") {
  TestMemoryView view{};
  ReEmotionMachineV1 machine{&view, nullptr, 0, 80, nullptr, 0, nullptr, 0};
  ReEmotionEeContextV1 shared{}, local{};
  shared.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  shared.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  shared.state_features = 1;
  shared.pc = 0x1000;
  shared.gpr[0] = 123;
  shared.gpr[2] = (ReEmotionB128(456) << 64) | 789;
  CHECK(reemotion_stub_entry_v1(nullptr, &shared, &local, 0x1000, 0) == 4);
  CHECK(local.layout_id == 0);
  machine.reserved = 1;
  CHECK(reemotion_stub_entry_v1(&machine, &shared, &local, 0x1000, 0) == 4);
  machine.reserved = 0;
  machine.ee_interrupt_pending = 1;
  CHECK(reemotion_stub_entry_v1(&machine, &shared, &local, 0x1000, 0) == 4);
  machine.ee_interrupt_pending = REEMOTION_EE_INTERRUPT_LINES;
  CHECK(reemotion_stub_entry_v1(&machine, &shared, &local, 0x1000, 0) == 0);
  machine.ee_interrupt_pending = 0;
  CHECK(local.gpr[0] == 0);
  CHECK(shared.gpr[0] == 123);
  CHECK(local.gpr[2] == shared.gpr[2]);
  shared.branch_pc = 0x1234;
  shared.after_delay_pc = 0x4567;
  shared.captured_target = UINT64_MAX;
  CHECK(reemotion_stub_entry_v1(&machine, &shared, &local, 0x2000, 0) == 1);
  CHECK(shared.pc == 0x1000);
  CHECK(shared.gpr[0] == 0);
  CHECK(shared.branch_pc == 0);
  CHECK(shared.after_delay_pc == 0);
  CHECK(shared.captured_target == 0);
  shared.pending_operation = 1;
  CHECK(reemotion_stub_entry_v1(&machine, &shared, &local, 0x1000, 1) == 3);
  shared.pending_operation = 0;
  shared.control_flags = 3;
  CHECK(reemotion_stub_entry_v1(&machine, &shared, &local, 0x1000, 0) == 3);
  shared.control_flags = 0;
  shared.struct_bytes = 0;
  CHECK(reemotion_stub_entry_v1(&machine, &shared, &local, 0x1000, 0) == 4);
}

TEST_CASE("C boundary helpers retain captured targets and normalize statuses") {
  ReEmotionEeContextV1 state{};
  const uint64_t target = UINT64_C(0x1234567880001000);
  reemotion_stub_position_v1(&state, 0x1004, 7, 0x1000, target);
  CHECK(state.pc == 0x1004);
  CHECK(state.control_flags == 7);
  CHECK(state.branch_pc == 0x1000);
  CHECK(state.after_delay_pc == 0x80001000);
  CHECK(state.captured_target == target);
  reemotion_stub_position_v1(&state, 0x80001000, 6, 0, target);
  CHECK(state.branch_pc == 0);
  CHECK(state.after_delay_pc == 0);
  CHECK(state.captured_target == target);
  reemotion_stub_position_v1(&state, 0x1008, 0, 0, 0);
  CHECK(state.captured_target == 0);
  CHECK(reemotion_stub_access_v1(&state, 0x100, 0x200) == 3);
  state.state_features = 0x100;
  CHECK(reemotion_stub_access_v1(&state, 0x100, 0x200) == 2);
  state.state_features |= 0x200;
  CHECK(reemotion_stub_access_v1(&state, 0x100, 0x200) == 0);
  for (uint32_t status = 0; status <= 4; ++status)
    CHECK(reemotion_stub_memory_status_v1(status) == status);
  CHECK(reemotion_stub_memory_status_v1(99) == 4);
  CHECK(reemotion_stub_vu_status_v1(3, 0) == 3);
  CHECK(reemotion_stub_vu_status_v1(3, 1) == 4);
  CHECK(reemotion_stub_vu_status_v1(99, 0) == 4);
  ReEmotionServiceReplyV1 reply{};
  reply.progress = REEMOTION_HLE_NOT_STARTED;
  CHECK(reemotion_stub_syscall_cost_v1(&reply, 80) == 0);
  reply.progress = REEMOTION_HLE_PENDING;
  CHECK(reemotion_stub_syscall_cost_v1(&reply, 80) == 0);
  reply.progress = REEMOTION_HLE_COMPLETED;
  CHECK(reemotion_stub_syscall_cost_v1(&reply, 80) == 80);
}

TEST_CASE("Quota overflow fails before mutation and accepted cost is never "
          "replayed") {
  clock_call = {};
  ReEmotionMachineV1 machine{};
  machine.ee_next_boundary_fp8 = 80;
  machine.ee_cost_fp8 = UINT64_MAX - 2;
  CHECK(reemotion_stub_consume_v1(&machine, 3) == 4);
  CHECK(machine.ee_cost_fp8 == UINT64_MAX - 2);
  CHECK(clock_call.calls == 0);
  for (auto status : {1U, 2U, 3U, 4U, 99U}) {
    machine.ee_cost_fp8 = 79;
    clock_call.status = status;
    CHECK(reemotion_stub_consume_v1(&machine, 2) == 4);
    CHECK(machine.ee_cost_fp8 == 81);
    CHECK(machine.ee_next_boundary_fp8 == 80);
  }
  CHECK(clock_call.calls == 5);
  clock_call.status = 0;
  clock_call.advance = false;
  machine.ee_cost_fp8 = 79;
  CHECK(reemotion_stub_consume_v1(&machine, 1) == 4);
  CHECK(machine.ee_cost_fp8 == 80);
  CHECK(machine.ee_next_boundary_fp8 == 80);
}

namespace {
struct MmioObservation {
  unsigned reads{}, writes{};
  uint64_t address{};
  uint32_t width{}, status{};
  ReEmotionB128 bits{};
} mmio;
struct MemoryFixture {
  std::vector<uint8_t> ram = std::vector<uint8_t>(REEMOTION_STUB_RAM_BYTES);
  std::array<uint8_t, REEMOTION_STUB_SPR_BYTES> scratch{};
  TestMemoryView view{ram.data(), scratch.data(), nullptr, 0, 0};
  ReEmotionEeContextV1 context{}, shared{};
  MemoryFixture() { mmio = {}; }
};
} // namespace

extern "C" uint32_t reemotion_mmio_read_v1(ReEmotionMemoryViewV1 *,
                                           uint64_t address, uint32_t width,
                                           ReEmotionB128 *out) {
  ++mmio.reads;
  mmio.address = address;
  mmio.width = width;
  if (!mmio.status) {
    *out = mmio.bits;
  }
  return mmio.status;
}
extern "C" uint32_t reemotion_mmio_write_v1(ReEmotionMemoryViewV1 *,
                                            uint64_t address, uint32_t width,
                                            uint64_t bits_lo,
                                            uint64_t bits_hi) {
  ++mmio.writes;
  mmio.address = address;
  mmio.width = width;
  if (!mmio.status) {
    mmio.bits = (ReEmotionB128(bits_hi) << 64) | bits_lo;
  }
  return mmio.status;
}

TEST_CASE("C stub directly accesses canonical RAM backing through all fixed "
          "aliases") {
  MemoryFixture f;
  f.context.pc = 0x1000;
  const auto before = f.context;
  constexpr uint32_t aliases[]{0, 0x20000000, 0x30000000, 0x80000000,
                               0xa0000000};
  for (const auto base : aliases) {
    REQUIRE(reemotion_stub_write_v0(&f.view, uint64_t(base) + 0x100, 1, 0x1ff,
                                    0) == 0);
    CHECK(f.ram[0x100] == 255);
    ReEmotionB128 bits = ~ReEmotionB128(0);
    REQUIRE(reemotion_stub_read_v0(&f.view, uint64_t(base) + 0x100, 1, &bits) ==
            0);
    CHECK(bits == 255);
    f.ram[0x100] = 0x78;
    f.ram[0x101] = 0x56;
    f.ram[0x102] = 0x34;
    f.ram[0x103] = 0x92;
    REQUIRE(reemotion_stub_read_v0(&f.view, uint64_t(base) + 0x100, 4, &bits) ==
            0);
    CHECK(bits == 0x92345678);
  }
  ReEmotionB128 bits = 0;
  REQUIRE(reemotion_stub_read_v0(&f.view, 0xffffffff80000100ULL, 4, &bits) ==
          0);
  CHECK(bits == 0x92345678);
  CHECK(std::memcmp(&f.context, &before, sizeof(before)) == 0);
  CHECK(mmio.reads == 0);
  CHECK(mmio.writes == 0);
}

TEST_CASE("C stub treats scratchpad as independent ordinary backing") {
  MemoryFixture f;
  ReEmotionB128 bits = 0;
  REQUIRE(reemotion_stub_write_v0(&f.view, 0x70003fff, 1, 0x80, 0) == 0);
  REQUIRE(reemotion_stub_read_v0(&f.view, 0x70003fff, 1, &bits) == 0);
  CHECK(bits == 0x80);
  CHECK(f.ram[0x3fff] == 0);
  CHECK(reemotion_stub_read_v0(&f.view, 0x70004000, 1, &bits) == 2);
  CHECK(reemotion_stub_read_v0(&f.view, 0x70003ffd, 4, &bits) == 2);
  f.scratch[0x3ffc] = 1;
  REQUIRE(reemotion_stub_read_v0(&f.view, 0x70003ffc, 4, &bits) == 0);
  CHECK(bits == 0x80000001);
  CHECK(mmio.reads == 0);
  CHECK(mmio.writes == 0);
}

TEST_CASE(
    "C stub rejects malformed addresses and access shapes without effects") {
  MemoryFixture f;
  const auto before = f.context;
  ReEmotionB128 bits = 99;
  for (const auto address :
       {0x02000000ULL, 0x22000000ULL, 0x32000000ULL, 0x82000000ULL,
        0xa2000000ULL, 0x10010000ULL, 0x12002000ULL, 0x11001000ULL,
        0x1fc00000ULL, 0x100000100ULL, 0x1234567880000100ULL}) {
    CHECK(reemotion_stub_read_v0(&f.view, address, 1, &bits) == 2);
    CHECK(reemotion_stub_write_v0(&f.view, address, 1, 88, 0) == 2);
    CHECK(bits == 99);
  }
  CHECK(reemotion_stub_read_v0(&f.view, 0x101, 4, &bits) == 2);
  CHECK(reemotion_stub_read_v0(&f.view, 0x1000f131, 4, &bits) == 2);
  CHECK(reemotion_stub_read_v0(&f.view, 0, 3, &bits) == 3);
  CHECK(reemotion_stub_write_v0(&f.view, 0, 3, 88, 0) == 3);
  REQUIRE(reemotion_stub_write_v0(&f.view, 0x01ffffff, 1, 77, 0) == 0);
  REQUIRE(reemotion_stub_read_v0(&f.view, 0x01fffffc, 4, &bits) == 0);
  CHECK(bits == 0x4d000000);
  f.view.ram = nullptr;
  CHECK(reemotion_stub_read_v0(&f.view, 0, 1, &bits) == 4);
  CHECK(reemotion_stub_write_v0(&f.view, 0, 1, 88, 0) == 4);
  CHECK(reemotion_stub_read_v0(nullptr, 0, 1, &bits) == 4);
  f.view.reserved = 1;
  CHECK(reemotion_stub_read_v0(&f.view, 0x1000f130, 4, &bits) == 4);
  CHECK(std::memcmp(&f.context, &before, sizeof(before)) == 0);
  CHECK(mmio.reads == 0);
  CHECK(mmio.writes == 0);
}

TEST_CASE("C stub calls MMIO providers exactly once with normalized physical "
          "addresses") {
  MemoryFixture f;
  for (const auto alias :
       {0x1000f130ULL, 0x9000f130ULL, 0xb000f130ULL, 0xffffffffb000f130ULL}) {
    const auto previous = mmio.reads;
    mmio.bits = 0x12345678;
    ReEmotionB128 bits = 0;
    REQUIRE(reemotion_stub_read_v0(&f.view, alias, 4, &bits) == 0);
    CHECK(bits == 0x12345678);
    CHECK(mmio.reads == previous + 1);
    CHECK(mmio.address == 0x1000f130);
    CHECK(mmio.width == 4);
    CHECK(f.context.gpr[5] == 0);
    CHECK(f.shared.gpr[5] == 0);
  }
  REQUIRE(reemotion_stub_write_v0(&f.view, 0xb000f180, 1, 0x141,
                                  uint64_t(1) << 63) == 0);
  CHECK(mmio.writes == 1);
  CHECK(mmio.address == 0x1000f180);
  CHECK(mmio.bits == 65);
  CHECK(f.context.gpr[5] == 0);
  CHECK(f.shared.gpr[5] == 0);
  ReEmotionB128 bits = 0;
  REQUIRE(reemotion_stub_read_v0(&f.view, 0x12001000, 4, &bits) == 0);
  CHECK(mmio.address == 0x12001000);
  for (const auto status : {1U, 2U, 3U, 4U, 99U}) {
    mmio.status = status;
    const auto before = f.context;
    bits = 91;
    const auto previous = mmio.reads;
    CHECK(reemotion_stub_read_v0(&f.view, 0x1000f130, 4, &bits) == status);
    CHECK(mmio.reads == previous + 1);
    CHECK(bits == 91);
    CHECK(reemotion_stub_write_v0(&f.view, 0x1000f180, 1, 65, 0) == status);
    CHECK(std::memcmp(&f.context, &before, sizeof(before)) == 0);
  }
}

TEST_CASE(
    "C stub code stores use shared backing through all declared aliases") {
  auto *ram = static_cast<uint8_t *>(mmap(nullptr, REEMOTION_STUB_RAM_BYTES,
                                          PROT_READ | PROT_WRITE,
                                          MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  REQUIRE(ram != MAP_FAILED);
  std::array<uint8_t, REEMOTION_STUB_SPR_BYTES> scratch{};
  const ReEmotionProtectedRangeV0 ranges[]{{REEMOTION_STUB_RAM, 0x100, 0x104},
                                           {REEMOTION_STUB_SPR, 0x100, 0x104}};
  TestMemoryView view{ram, scratch.data(), ranges, 2, 0};
  ram[0x100] = 7;
  for (const auto address :
       {0x100ULL, 0x20000100ULL, 0x30000100ULL, 0x80000100ULL, 0xa0000100ULL,
        0xffffffff80000100ULL, 0x70000100ULL}) {
    for (const auto bits : {7U, 9U}) {
      CHECK(reemotion_stub_write_v0(&view, address, 1, bits, 0) == 0);
      CHECK((address == 0x70000100ULL ? scratch[0x100] : ram[0x100]) == bits);
    }
  }
  CHECK(reemotion_stub_write_v0(&view, 0xff, 1, 11, 0) == 0);
  CHECK(reemotion_stub_write_v0(&view, 0x104, 1, 12, 0) == 0);
  CHECK(ram[0xff] == 11);
  CHECK(ram[0x104] == 12);
  view.protected_ranges = nullptr;
  CHECK(reemotion_stub_write_v0(&view, 0x105, 1, 13, 0) == 4);
  CHECK(ram[0x105] == 0);
  CHECK(munmap(ram, REEMOTION_STUB_RAM_BYTES) == 0);
}

TEST_CASE("C context clone and sync preserve the complete record and isolate "
          "local edits") {
  ReEmotionEeContextV1 shared{};
  auto *bytes = reinterpret_cast<unsigned char *>(&shared);
  for (unsigned i = 0; i < sizeof(shared); ++i)
    bytes[i] = static_cast<unsigned char>(i * 37);
  const auto original = shared;
  ReEmotionEeContextV1 local{};
  clone_context(&local, &shared);
  CHECK(std::memcmp(&local, &shared, sizeof(shared)) == 0);
  local.gpr[6] = (ReEmotionB128(123) << 64) | 456;
  local.pc = 0x1004;
  CHECK(std::memcmp(&shared, &original, sizeof(shared)) == 0);
  sync_context(&shared, &local);
  CHECK(std::memcmp(&shared, &local, sizeof(shared)) == 0);
  shared.gpr[6] = (ReEmotionB128(789) << 64) | 123;
  sync_context(&local, &shared);
  CHECK(local.gpr[6] == shared.gpr[6]);
}

TEST_CASE("RAM and MMIO helpers leave both CPU contexts unchanged") {
  MemoryFixture f;
  f.shared.pc = 0x7777;
  f.shared.gpr[6] = 7;
  clone_context(&f.context, &f.shared);
  f.context.pc = 0x1004;
  f.context.gpr[6] = 19;
  const auto before = f.shared;
  const auto local_before = f.context;
  ReEmotionB128 bits{};
  REQUIRE(reemotion_stub_read_v0(&f.view, 0x100, 1, &bits) == 0);
  REQUIRE(reemotion_stub_write_v0(&f.view, 0x100, 1, 11, 0) == 0);
  CHECK(std::memcmp(&f.shared, &before, sizeof(before)) == 0);
  REQUIRE(reemotion_stub_read_v0(&f.view, 0x1000f130, 4, &bits) == 0);
  CHECK(std::memcmp(&f.shared, &before, sizeof(before)) == 0);
  CHECK(std::memcmp(&f.context, &local_before, sizeof(local_before)) == 0);
}

TEST_CASE(
    "C stub VU banks are shared direct byte storage at every width and alias") {
  MemoryFixture f;
  std::array<uint8_t, 4096> micro{}, data{};
  f.view.vu0_micro = micro.data();
  f.view.vu0_data = data.data();
  const ReEmotionB128 raw =
      (ReEmotionB128(0xfedcba9876543210ULL) << 64) | 0x8877665544332211ULL;
  for (auto bank : {0x11000000U, 0x11004000U})
    for (auto width : {1U, 2U, 4U, 8U, 16U}) {
      const auto offset = 4096 - width;
      const auto mask = width == 16 ? ~ReEmotionB128(0)
                                    : (ReEmotionB128(1) << (width * 8)) - 1;
      for (auto alias : {0U, 0x80000000U, 0xa0000000U}) {
        REQUIRE(reemotion_stub_write_v0(&f.view, bank + alias + offset, width,
                                        uint64_t(raw),
                                        uint64_t(raw >> 64)) == 0);
        ReEmotionB128 bits = 0;
        REQUIRE(reemotion_stub_read_v0(&f.view, bank + offset, width, &bits) ==
                0);
        CHECK(bits == (raw & mask));
        CHECK(reemotion_stub_read_v0(&f.view, bank + alias + offset + 1, width,
                                     &bits) == 2);
      }
    }
  CHECK(mmio.reads == 0);
  CHECK(mmio.writes == 0);
  // Unlike EE instruction storage, uploaded MicroMem can be overwritten.
  REQUIRE(reemotion_stub_write_v0(&f.view, 0x11000000, 4, 0xffffffff, 0) == 0);
  REQUIRE(reemotion_stub_write_v0(&f.view, 0x11000000, 4, 0x2ff, 0) == 0);
  CHECK(micro[0] == 255);
  CHECK(micro[1] == 2);
}

TEST_CASE("Bitstream helper declines unsafe ranges and publishes exact "
          "cancellation prefix") {
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  for (unsigned variant = 0; variant != 18; ++variant) {
    CAPTURE(variant);
    std::fill_n(ram.data() + 0x4000, 40, 0);
    const uint32_t initial_count = 64, pointer = 0x8000, end = 0x8008;
    const uint64_t window = 0x11223344556677;
    std::memcpy(ram.data() + 0x4000, &window, 8);
    std::memcpy(ram.data() + 0x400c, &pointer, 4);
    std::memcpy(ram.data() + 0x4010, &initial_count, 4);
    std::memcpy(ram.data() + 0x4020, &pointer, 4);
    std::memcpy(ram.data() + 0x4024, &end, 4);
    TestMemoryView view{ram.data()};
    volatile int32_t dirty = 0;
    ReEmotionEeCodeStateV1 code{1, 0, 0, nullptr, nullptr, &dirty};
    ReEmotionMachineV1 m{&view, nullptr, 0, UINT64_MAX};
    m.code = &code;
    ReEmotionEeContextV1 cpu{}, shared{};
    cpu.state_features = 1;
    cpu.gpr[4] = 0x4000;
    cpu.gpr[5] = 8;
    cpu.gpr[31] = 0x2000;
    std::array<uint64_t, 30> descriptor{1, 1, 1,      1,      1, 1,
                                        1, 1, 0x1000, 0x1000, 1};
    std::memcpy(descriptor.data() + 11,
                reemotion::aot::detail::bitstream_refill_words.data(), 152);
    auto quota = &reemotion_stub_quota_events_v1;
    if (variant == 0)
      cpu.state_features = 0;
    if (variant == 1)
      cpu.gpr[4] = 0x4001;
    if (variant == 2)
      cpu.gpr[4] = REEMOTION_STUB_RAM_BYTES - 32;
    if (variant == 3)
      cpu.gpr[4] = UINT64_C(0x100004000);
    if (variant == 4)
      code.manual = 1;
    if (variant == 5)
      dirty = 1;
    if (variant == 6)
      code.dirty = nullptr;
    if (variant == 7)
      descriptor[8] = 0x4000;
    if (variant == 8) {
      auto bad = uint32_t(REEMOTION_STUB_RAM_BYTES + 1);
      std::memcpy(ram.data() + 0x4024, &bad, 4);
      auto outside = uint32_t(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(ram.data() + 0x400c, &outside, 4);
    }
    if (variant == 9) {
      auto bad = uint32_t(0x4000);
      std::memcpy(ram.data() + 0x4020, &bad, 4);
    }
    if (variant == 10)
      view.protected_count = 1;
    clock_call = {};
    interrupt_call = {};
    if (variant >= 11)
      m.ee_next_boundary_fp8 = 1;
    if (variant == 12)
      clock_call.status = 4;
    if (variant == 13)
      interrupt_call.status = 4;
    if (variant >= 14) {
      code.manual = 1;
      m.ee_next_boundary_fp8 = UINT64_MAX;
      std::memcpy(ram.data() + 0x1000,
                  reemotion::aot::detail::bitstream_refill_words.data(), 152);
      if (variant < 16)
        ram[0x1094] ^= 1; // Tail differs; prefix still matches.
      if (variant == 15)
        m.code = nullptr;
    }
    ReEmotionCop0StateV1 cop0{};
    if (variant == 17) {
      cop0.layout_id = REEMOTION_COP0_LAYOUT;
      cop0.status = REEMOTION_COP0_EIE | 1 | 0x400;
      m.cop0 = &cop0;
      m.ee_interrupt_pending = 0x400;
      interrupt_call.status = 4;
    }
    const auto before = cpu;
    std::array<uint8_t, 40> bytes;
    std::memcpy(bytes.data(), ram.data() + 0x4000, 40);
    auto status = reemotion_stub_bitstream_refill_v1(
        &cpu, &m, &shared, descriptor.data(), 0, quota);
    if (variant < 11 || variant == 14 || variant == 15) {
      CHECK(status == 0);
      CHECK(std::memcmp(&cpu, &before, sizeof(cpu)) == 0);
      CHECK(std::memcmp(bytes.data(), ram.data() + 0x4000, 40) == 0);
      CHECK(m.ee_cost_fp8 == 0);
      CHECK(clock_call.calls == 0);
    } else if (variant == 17) {
      CHECK(status == ((4 << 8) | 3));
      CHECK(m.ee_cost_fp8 == 1);
      CHECK(clock_call.calls == 0);
      CHECK(interrupt_call.calls == 1);
      CHECK(shared.pc == 0x1024);
      CHECK(uint64_t(shared.gpr[6]) == 0x4000);
    } else if (variant == 16) {
      CHECK(status == 1);
      CHECK(m.ee_cost_fp8 == 6);
      CHECK(uint64_t(cpu.gpr[5]) == 0x8001);
      CHECK(uint64_t(cpu.gpr[2]) == 8);
      CHECK(clock_call.calls == 0);
      CHECK(interrupt_call.calls == 0);
    } else {
      CHECK(status == (variant == 11 ? ((36 + 1) << 8) | 2 : (4 << 8) | 3));
      CHECK(m.ee_cost_fp8 == 1);
      uint64_t actual_window;
      uint32_t actual_count;
      std::memcpy(&actual_window, ram.data() + 0x4000, 8);
      std::memcpy(&actual_count, ram.data() + 0x4010, 4);
      CHECK(actual_window == window << 8);
      CHECK(actual_count == 56);
      CHECK(uint64_t(cpu.gpr[6]) == 0x4000);
      CHECK(uint64_t(cpu.gpr[4]) == 1);
      CHECK(clock_call.calls == 1);
      CHECK(interrupt_call.calls == (variant == 12 ? 0 : 1));
      if (variant != 11)
        CHECK(shared.pc == 0x1024);
    }
  }
  clock_call = {};
  interrupt_call = {};
}
