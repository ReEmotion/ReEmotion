#include "compiler_fixture.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/runtime/ee_ipu.hpp"
#include "reemotion/support/profiling_trace.hpp"
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "execution_control_internal.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "serial_state.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <iterator>
#include <semaphore>
#include <thread>
#include <vector>
#ifdef REEMOTION_TEST_NATIVE_SERIAL
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/loader/host_loader.hpp"
#endif

using namespace reemotion;
using namespace reemotion::runtime;
using ClockWait = reemotion::runtime::EeClockWaitResult;
namespace {
ReEmotionEeContextV1 context() {
  ReEmotionEeContextV1 state{};
  state.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  state.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  state.context_id = 7;
  state.lifecycle_generation = 9;
  state.pc = 0x1000;
  state.gpr[3] = 4;
  return state;
}
} // namespace
TEST_CASE(
    "KExit consumes signed B32 a0 and completes without host process exit") {
  for (const auto code : {0U, 42U, 0xffffffffU, 0x80000000U}) {
    auto state = context();
    state.gpr[4] = (ReEmotionB128(0x123456789abcdef0ULL) << 64) |
                   0x8765432100000000ULL | code;
    ReEmotionHleMachine machine{&state, 7, 9};
    ReEmotionServiceReplyV1 reply{};
    const auto before = state;
    CHECK(reemotion_ee_syscall_v2(&machine, &state, 0, &reply) ==
          REEMOTION_HLE_TERMINATED);
    CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
    CHECK(reply.struct_bytes == REEMOTION_SERVICE_REPLY_BYTES);
    CHECK(reply.abi_version == 0x10000);
    CHECK(machine.terminated);
    CHECK(machine.exit_code == std::bit_cast<std::int32_t>(code));
    CHECK(std::memcmp(&state, &before, sizeof(state)) == 0);
    CHECK(reemotion_ee_syscall_v2(&machine, &state, 0, &reply) ==
          REEMOTION_HLE_HOST_FAILURE);
    CHECK(reply.progress ==
          REEMOTION_HLE_NOT_STARTED); // Termination cannot be performed twice.
  }
}
TEST_CASE("Unsupported selectors and invalid HLE origins have no effects") {
  auto state = context();
  ReEmotionHleMachine machine{&state, 7, 9};
  ReEmotionServiceReplyV1 reply{};
  for (auto selector : {0U, 1U, 0xfffffffcU}) {
    state.gpr[3] = selector;
    CHECK(reemotion_ee_syscall_v2(&machine, &state, 0, &reply) ==
          REEMOTION_HLE_UNSUPPORTED);
    CHECK_FALSE(machine.terminated);
    CHECK(reply.progress == REEMOTION_HLE_NOT_STARTED);
  }
  state.gpr[3] = 4;
  CHECK(reemotion_ee_syscall_v2(&machine, &state, 1, &reply) ==
        REEMOTION_HLE_UNSUPPORTED);
  auto other = state;
  CHECK(reemotion_ee_syscall_v2(&machine, &other, 0, &reply) ==
        REEMOTION_HLE_HOST_FAILURE);
  ++state.lifecycle_generation;
  CHECK(reemotion_ee_syscall_v2(&machine, &state, 0, &reply) ==
        REEMOTION_HLE_HOST_FAILURE);
  CHECK_FALSE(machine.terminated);
}
TEST_CASE(
    "Serial MMIO validates access before effects and preserves byte order") {
  reemotion::runtime::detail::SerialMemory device;
  auto clock = reemotion::runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(device.register_clock_tasks(**clock));
  ReEmotionMachineV1 time_source{};
  REQUIRE((*clock)->bind(time_source));
  device.accepted_cost = &time_source.ee_cost_fp8;
  device.next_boundary = &time_source.ee_next_boundary_fp8;
  time_source.ee_cost_fp8 = 24;
  ReEmotionB128 out = 0x1234;
  CHECK(reemotion_mmio_read_v1(&device.view, 0x1000f130, 4, &out) == 0);
  CHECK(out == 0);
  CHECK(device.status_reads == 1);
  CHECK(device.devices.time_fp8() == 24);
  CHECK((*clock)->stats().cost_units == 24);
  REQUIRE((*clock)->update(time_source));
  CHECK((*clock)->stats().cost_units ==
        24); // MMIO already accepted this prefix.
  out = 0x1234;
  CHECK(reemotion_mmio_read_v1(&device.view, 0x1000f130, 1, &out) ==
        REEMOTION_HLE_UNSUPPORTED);
  CHECK(reemotion_mmio_read_v1(&device.view, 0x1000f180, 4, &out) ==
        REEMOTION_HLE_UNSUPPORTED);
  CHECK(out == 0x1234);
  CHECK(device.status_reads == 1);
  for (auto byte : {0x48U, 0U, 0xffU, 0xaU})
    CHECK(reemotion_mmio_write_v1(&device.view, 0x1000f180, 1, byte, 0) == 0);
  CHECK(device.output == std::string("H\0\xff\n", 4));
  CHECK(device.transmitted_bytes == 4);
  CHECK(reemotion_mmio_write_v1(&device.view, 0x1000f180, 4, 99, 0) ==
        REEMOTION_HLE_UNSUPPORTED);
  CHECK(reemotion_mmio_write_v1(&device.view, 0x12000000, 1, 99, 0) ==
        REEMOTION_HLE_UNSUPPORTED);
  CHECK(device.output.size() == 4);
  CHECK(device.transmitted_bytes == 4);
  device.output.resize(reemotion::runtime::detail::max_serial_bytes);
  CHECK(reemotion_mmio_write_v1(&device.view, 0x1000f180, 1, 99, 0) ==
        REEMOTION_HLE_HOST_FAILURE);
  CHECK(device.output.size() == reemotion::runtime::detail::max_serial_bytes);
  CHECK(device.transmitted_bytes == 4);
  CHECK(reemotion_mmio_read_v1(nullptr, 0x1000f130, 4, &out) ==
        REEMOTION_HLE_HOST_FAILURE);
}
TEST_CASE(
    "Startup installs bytes and zero fill then protects backing dependencies") {
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES, 0xaa),
      scratchpad(REEMOTION_STUB_SPR_BYTES, 0xbb);
  TestMemoryView view{ram.data(), scratchpad.data(), nullptr, 0, 0};
  GuestImage module;
  module.mapping = default_static_mapping_plan();
  const std::array payload{std::byte{1}, std::byte{2}, std::byte{3},
                           std::byte{4}};
  module.bytes = payload;
  module.entry_pc = 0x80001000;
  module.required_features = 1;
  module.regions.push_back({0x80001000, 0x1000, 16, 4, 0, 7, 4});
  module.dependencies.push_back({0x80001000, 4, guest_crc32c(payload)});
  std::vector<ReEmotionProtectedRangeV0> protection;
  REQUIRE(reemotion::runtime::detail::install_serial_image(module, view,
                                                           protection));
  CHECK(ram[0xfff] == 0xaa);
  CHECK(ram[0x1000] == 1);
  CHECK(ram[0x1003] == 4);
  for (unsigned i = 4; i < 16; ++i)
    CHECK(ram[0x1000 + i] == 0);
  CHECK(ram[0x1010] == 0xaa);
  CHECK(scratchpad[0] == 0xbb);
  REQUIRE(protection.size() == 1);
  CHECK(protection[0].bank == 1);
  CHECK(protection[0].begin == 0x1000);
  CHECK(protection[0].end == 0x1004);
  // Overlap through a distinct virtual alias must fail before any installation.
  module.regions.push_back({0xa0001000, 0x1000, 16, 0, 4, 7, 4});
  ram[0x1000] = 99;
  CHECK_FALSE(reemotion::runtime::detail::install_serial_image(module, view,
                                                               protection));
  CHECK(ram[0x1000] == 99);
}
#ifdef REEMOTION_TEST_NATIVE_SERIAL
namespace {
std::vector<std::byte>
native_package(std::initializer_list<uint32_t> words,
               aot::LlvmOptimization mode = aot::LlvmOptimization::o3,
               bool profiling = false) {
  ir::SourceImage image;
  for (auto word : words)
    for (unsigned i = 0; i < 4; ++i)
      image.bytes.push_back(std::byte((word >> (8 * i)) & 255));
  const auto size = static_cast<uint32_t>(image.bytes.size());
  image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
  const ir::CodeRange code{0x1000, size};
  auto module = ir::lift_image(std::move(image), 0x1000, {&code, 1});
  REQUIRE(module);
  auto lowering = reemotion::test::compiler_options({mode});
  lowering.profiling = profiling;
  auto object = reemotion::test::compile_object(*module, lowering);
  REQUIRE(object);
  auto package = aot::link_single_object(*object);
  REQUIRE(package);
  return std::move(*package);
}
} // namespace
TEST_CASE(
    "Proven INTC waits fast-forward real timer events and retain results") {
  const auto bytes = native_package(
      {0x3c081000, 0x3509f000, // timer base t0, INTC base t1
       0x240b03e8, 0xad0b0020, // timer compare =1000
       0x240b0180, 0xad0b0010, // enable BUSCLK compare interrupt, INTC masked
       0x8d2a0000, 0x314a0200, 0x1140fffd, 0, // pure polling loop
       0x2404002a, 0x24030004, 0xc});
  auto exports = default_hle_exports();
  exports.intc_wait = nullptr;
  auto missing_wait = load_host_package(
      bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      exports);
  CHECK_FALSE(
      missing_wait); // New optional import is required only by proven waits.
  SerialOptions options;
  options.clock.pace = false;
  auto automatic = execute_serial_package(bytes, options);
  REQUIRE_MESSAGE(automatic, (automatic ? "" : automatic.error().message));
  options.engine = SerialEngine::interpreter;
  auto interpreted = execute_serial_package(bytes, options);
  REQUIRE_MESSAGE(interpreted,
                  (interpreted ? "" : interpreted.error().message));
  CHECK(automatic->exit_code == 42);
  CHECK(interpreted->exit_code == 42);
  CHECK(automatic->context.gpr[10] == 0x200);
  CHECK(interpreted->context.gpr[10] == 0x200);
  CHECK(automatic->context.pc == interpreted->context.pc);
  CHECK(automatic->clock.idle_cost_units > 10000);
  CHECK(interpreted->clock.idle_cost_units == 0);
  CHECK(automatic->clock.cost_units >= 16000);
  CHECK(automatic->clock.cost_units < interpreted->clock.cost_units + 128);
  CHECK_FALSE(automatic->used_interpreter);
}

TEST_CASE(
    "GS VBlank waits advance real raster fields without polling each tick") {
  const auto bytes = native_package({0x3c091200, 0x35291000, // GS CSR base
                                     0xdd2a0000, 0x314a0008, 0x1140fffd, 0,
                                     0x2404002a, 0x24030004, 0xc});
  struct Graphics {
    std::uint64_t fields{}, reads{};
    gs::Port port() {
      return {this,
              [](void *p, std::uint64_t a, std::uint32_t w,
                 std::uint64_t &v) -> unsigned {
                if (a != 0x12001000 || w != 8)
                  return 3;
                auto &g = *static_cast<Graphics *>(p);
                ++g.reads;
                v = g.fields ? 8 : 0;
                return 0;
              },
              [](void *, std::uint64_t, std::uint32_t, std::uint64_t,
                 std::uint64_t) -> unsigned { return 0; },
              [](void *, std::span<const std::byte>) { return true; },
              [](void *p, std::uint64_t fields) {
                static_cast<Graphics *>(p)->fields = fields;
                return true;
              },
              [](void *) { return false; }};
    }
  } automatic_graphics, interpreted_graphics;
  SerialOptions options;
  options.clock.pace = false;
  options.graphics = automatic_graphics.port();
  auto automatic = execute_serial_package(bytes, options);
  REQUIRE_MESSAGE(automatic, (automatic ? "" : automatic.error().message));
  options.engine = SerialEngine::interpreter;
  options.graphics = interpreted_graphics.port();
  auto interpreted = execute_serial_package(bytes, options);
  REQUIRE_MESSAGE(interpreted,
                  (interpreted ? "" : interpreted.error().message));
  CHECK(automatic->exit_code == 42);
  CHECK(interpreted->exit_code == 42);
  CHECK(automatic->context.gpr[10] == 8);
  CHECK(interpreted->context.gpr[10] == 8);
  CHECK(automatic_graphics.fields == 1);
  CHECK(interpreted_graphics.fields == 1);
  CHECK(automatic->context.pc == interpreted->context.pc);
  CHECK(automatic->clock.idle_cost_units > 1000000);
  CHECK(interpreted->clock.idle_cost_units == 0);
  CHECK(automatic_graphics.reads < interpreted_graphics.reads);
  CHECK_FALSE(automatic->used_interpreter);
}

TEST_CASE(
    "Bounded IPU polling preserves the literal timeout callback boundary") {
  // FDEC waits for input. The timeout path performs a real IPU reset. Both
  // engines must execute that path with the same incremented counter value.
  auto bytes = native_package(
      {0x3c081000, 0x35082000, 0x3c094000, 0xad090000, 0x24070000, 0x00e0102d,
       0x28420005, 0x14400004, 0x24e70001, 0xad090010, 0,          0,
       0x3c031000, 0x3c048000, 0x34632010, 0x34844000, 0x8c620000, 0x3c058000,
       0x00441024, 0x1045fff2, 0x00e0102d, 0x2404002a, 0x24030004, 0xc});
  auto exports = default_hle_exports();
  exports.poll_wait = nullptr;
  CHECK_FALSE(load_host_package(
      bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      exports));
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    SerialOptions options;
    options.engine = engine;
    options.clock.pace = false;
    auto result = execute_serial_package(bytes, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->exit_code == 42);
    CHECK(result->context.gpr[7] == 6);
    CHECK(result->context.gpr[2] == 6);
    CHECK((result->clock.idle_cost_units > 0) ==
          (engine == SerialEngine::automatic));
    CHECK(result->used_interpreter == (engine == SerialEngine::interpreter));
  }
}

TEST_CASE("Invariant IPU polling operands preserve a real reset callback") {
  auto bytes = native_package(
      {0x3c081000, 0x35082000, 0x3c094000, 0xad090000, 0x3c111000, 0x36312010,
       0x3c108000, 0x36104000, 0x3c138000, 0x24040000, 0x0080102d, 0x28420005,
       0x14400004, 0x24840001, 0xad090010, 0,          0,          0x8e220000,
       0x00501024, 0x1053fff7, 0x0080102d, 0x24030004, 0xc});
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    SerialOptions options;
    options.engine = engine;
    options.clock.pace = false;
    auto result = execute_serial_package(bytes, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->exit_code == 6);
    CHECK(result->context.gpr[2] == 6);
    CHECK((result->clock.idle_cost_units > 0) ==
          (engine == SerialEngine::automatic));
  }
}

TEST_CASE("B64 IPU command BUSY polling preserves its timeout reset") {
  auto bytes = native_package(
      {0x3c101000, 0x36102000, 0x3c094000, 0xae090000, 0x24070000, 0x00e0102d,
       0x28420005, 0x14400004, 0x24e70001, 0xae090010, 0, 0, 0xde060000,
       0x04c0fff8, 0x00e0102d, 0x2404002a, 0x24030004, 0xc});
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    SerialOptions options;
    options.engine = engine;
    options.clock.pace = false;
    auto result = execute_serial_package(bytes, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->exit_code == 42);
    CHECK(result->context.gpr[7] == 6);
    CHECK(result->context.gpr[2] == 6);
    CHECK((result->clock.idle_cost_units > 0) ==
          (engine == SerialEngine::automatic));
  }
}

TEST_CASE("Serial execution rejects unknown engine selections") {
  const auto bytes = native_package({0x24030004, 0x24040000, 0xc});
  SerialOptions options;
  options.engine = static_cast<SerialEngine>(255);
  const auto result = execute_serial_package(bytes, options);
  REQUIRE_FALSE(result);
  CHECK(result.error().kind == SerialErrorKind::unsupported);
  CHECK(result.error().message == "Invalid execution engine");
}
TEST_CASE(
    "EE execution credit preserves loop work in native and IR execution") {
  struct Host {
    std::uint64_t time = 1000000000;
    std::vector<std::uint64_t> waits;
    static std::uint64_t now(void *p) { return static_cast<Host *>(p)->time; }
    static ClockWait wait(void *p, std::uint64_t deadline) {
      auto &self = *static_cast<Host *>(p);
      self.waits.push_back(deadline);
      self.time = deadline;
      return ClockWait::ready;
    }
    static void cancel(void *) {}
  };
  // Twenty decrement/branch/NOP iterations, then KExit. Expectations count
  // original guest work, independently of optimized native instruction count.
  for (bool instrumented : {false, true}) {
    const auto mode = aot::LlvmOptimization::o3;
    auto package = native_package(
        {0x24020014, 0x2442ffff, 0x1440fffe, 0, 0x24030004, 0x24040000, 0xc},
        mode, instrumented);
    for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
      Host host;
      EeClockHost binding{&host, Host::now, Host::wait, Host::cancel};
      SerialOptions options;
      options.engine = engine;
      options.clock.refresh_numerator = ee_clock_hz / 10;
      options.clock_host = &binding;
      auto result = execute_serial_package(package, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(result->exit_code == 0);
      // 616 units of literal guest work plus KExit's one-tick kernel
      // admission. Kernel work advances the clock without guest retirement.
      CHECK(result->clock.cost_units == 624);
      CHECK(result->clock.virtual_ticks == 78);
      CHECK(result->clock.completed_intervals == 7);
      CHECK(result->clock.waits == 1);
      CHECK(result->clock.execution_refills == 1);
      CHECK(result->clock.execution_granted_cost == 2359296);
      REQUIRE(host.waits.size() == 1);
      CHECK(host.waits.front() == 1001000000);
      CHECK(result->context.gpr[2] == 0);
      CHECK(result->context.pc == 0x101c);
    }
  }
}
TEST_CASE("Runtime clock sleep permits other tasks without blocking the clock "
          "source") {
  struct Backend {
    unsigned blocked{};
    static std::uint64_t now(void *) {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(
                 std::chrono::steady_clock::now().time_since_epoch())
          .count();
    }
    static ClockWait wait(void *p, std::uint64_t) {
      ++static_cast<Backend *>(p)->blocked;
      return ClockWait::failed;
    }
    static void cancel(void *) {}
  } backend;
  const ClockSourceHost host{&backend, Backend::now, Backend::wait,
                             Backend::cancel};
  auto source = ClockSource::create(&host);
  REQUIRE(source);
  auto package = native_package({0x24030004, 0x24040000, 0xc});
  SerialOptions options;
  options.clock.minimum_execution_ticks = ee_clock_hz / 50;
  options.clock_source = source->get();
  support::coroutine::Scheduler scheduler;
  std::optional<Result<SerialResult, SerialError>> output;
  bool interleaved{};
  auto other = [](support::coroutine::Scheduler &scheduler,
                  decltype(output) &output,
                  bool &interleaved) -> support::coroutine::Task {
    CHECK(co_await scheduler.sleep(std::chrono::milliseconds(1)));
    interleaved = !output;
  };
  REQUIRE(scheduler.post(
      execute_serial_package_task(package, options, scheduler, output)));
  REQUIRE(scheduler.post(other(scheduler, output, interleaved)));
  REQUIRE(scheduler.run_until_complete());
  REQUIRE(output);
  REQUIRE_MESSAGE(*output,
                  (output->has_value() ? "" : output->error().message));
  CHECK(output->value().exit_code == 0);
  CHECK(output->value().ee_native_entries > 0);
  CHECK(interleaved);
  CHECK(backend.blocked == 0);
}

TEST_CASE("Runtime quota wait yields after guest execution without replay") {
  auto package = native_package(
      {0x3c020003, 0x2442ffff, 0x1440fffe, 0, 0x24030004, 0x24040000, 0xc});
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    struct Backend {
      std::uint64_t time = 1000000000;
      unsigned waits{};
      bool guest_progress{};
      static std::uint64_t now(void *p) {
        return static_cast<Backend *>(p)->time;
      }
      static ClockWait wait(void *p, std::uint64_t deadline) {
        auto &b = *static_cast<Backend *>(p);
        ++b.waits;
        b.time = deadline;
        return ClockWait::ready;
      }
      static void cancel(void *) {}
      static std::uint32_t connect(void *, SifPeerPort &) { return 0; }
      static std::uint32_t poll(void *p, SifPeerPort &port) {
        static_cast<Backend *>(p)->guest_progress |= port.time_fp8() != 0;
        return 0;
      }
      static void disconnect(void *) {}
    } backend;
    const ClockSourceHost host{&backend, Backend::now, Backend::wait,
                               Backend::cancel};
    const SifPeer peer{&backend, Backend::connect, Backend::poll,
                       Backend::disconnect};
    SerialOptions options;
    options.engine = engine;
    options.clock_host = &host;
    options.sif_peer = &peer;
    support::coroutine::Scheduler scheduler;
    std::optional<Result<SerialResult, SerialError>> output;
    bool interleaved{};
    auto other = [](support::coroutine::Scheduler &scheduler,
                    decltype(output) &output, Backend &backend,
                    bool &interleaved) -> support::coroutine::Task {
      while (!output) {
        if (backend.guest_progress && backend.waits == 1)
          interleaved = true;
        if (!co_await scheduler.sleep(std::chrono::nanoseconds::zero()))
          co_return;
      }
    };
    REQUIRE(scheduler.post(
        execute_serial_package_task(package, options, scheduler, output)));
    REQUIRE(scheduler.post(other(scheduler, output, backend, interleaved)));
    REQUIRE(scheduler.run_until_complete());
    REQUIRE(output);
    REQUIRE_MESSAGE(*output,
                    (output->has_value() ? "" : output->error().message));
    CHECK(output->value().context.gpr[2] == 0);
    CHECK(output->value().exit_code == 0);
    CHECK(backend.waits > 1);
    CHECK(interleaved);
    CHECK((output->value().ee_native_entries > 0) ==
          (engine == SerialEngine::automatic));
  }
}

TEST_CASE("Native KExit returns the guest code without executing subsequent "
          "instructions") {
  auto bytes = native_package({0x24030004, 0x2404002a, 0xc, 0x24020007});
  auto result = execute_serial_package(bytes);
  REQUIRE(result);
  CHECK(result->exit_code == 42);
  CHECK(result->context.pc == 0x100c);
  CHECK(result->context.gpr[2] == 0);
  CHECK(result->output.empty());
  CHECK(result->context.service_sequence == 1);
}

TEST_CASE("Host cancellation unwinds a paced native or interpreter loop") {
  const auto package = native_package({0x1000ffff, 0}); // BEQ r0,r0,self; SLL
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    for (bool initial_refill : {true, false}) {
      CAPTURE(engine);
      CAPTURE(initial_refill);
      struct Host {
        std::uint64_t time = 1000000000;
        unsigned waits{};
        bool initial_refill{};
        std::binary_semaphore entered{0}, cancelled{0};
        static std::uint64_t now(void *p) {
          return static_cast<Host *>(p)->time;
        }
        static ClockWait wait(void *p, std::uint64_t deadline) {
          auto &host = *static_cast<Host *>(p);
          ++host.waits;
          if (!host.initial_refill && host.waits == 1) {
            host.time = deadline;
            return ClockWait::ready;
          }
          host.entered.release();
          host.cancelled.try_acquire_for(std::chrono::seconds(5));
          return ClockWait::cancelled;
        }
        static void cancel(void *p) {
          static_cast<Host *>(p)->cancelled.release();
        }
      } host;
      host.initial_refill = initial_refill;
      EeClockHost binding{&host, Host::now, Host::wait, Host::cancel};
      std::stop_source stop;
      SerialOptions options;
      options.engine = engine;
      options.clock_host = &binding;
      options.clock.refresh_numerator = ee_clock_hz / 10;
      options.stop = stop.get_token();
      bool reached_wait = false;
      std::jthread ui([&] {
        reached_wait = host.entered.try_acquire_for(std::chrono::seconds(5));
        stop.request_stop();
      });
      auto result = execute_serial_package(package, options);
      ui.join();
      CHECK(reached_wait);
      REQUIRE_FALSE(result);
      CHECK(result.error().kind == SerialErrorKind::stopped);
      CHECK(host.waits == (initial_refill ? 1u : 2u));
      // A retained stop token must also reject a second run before guest entry.
      auto again = execute_serial_package(package, options);
      REQUIRE_FALSE(again);
      CHECK(again.error().kind == SerialErrorKind::stopped);
    }
  }
}
TEST_CASE(
    "Native unsupported device access exits without fabricated completion") {
  auto bytes =
      native_package({0x3c041000, 0x3484f140, 0x8c820000, 0x24030004, 0xc});
  auto result = execute_serial_package(bytes);
  REQUIRE_FALSE(result);
  CHECK(result.error().kind == SerialErrorKind::execution);
  CHECK(result.error().message.find("reason 3") != std::string::npos);
}
TEST_CASE(
    "Auto and interpreter permit identical code-byte stores through aliases") {
  const auto bytes =
      native_package({0x3c04a000, 0x24841000, 0xa0800000, 0x24030004, 0xc});
  std::uint64_t cost = 0;
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    SerialOptions options;
    options.engine = engine;
    const auto result = execute_serial_package(bytes, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->exit_code == std::bit_cast<std::int32_t>(0xa0001000U));
    CHECK(result->context.pc == 0x1014);
    CHECK(result->used_interpreter == (engine == SerialEngine::interpreter));
    if (cost)
      CHECK(result->clock.cost_units == cost);
    cost = result->clock.cost_units;
  }
}
TEST_CASE(
    "Auto leaves stale native code before executing a replaced instruction") {
  const auto bytes = native_package({0x24041010, 0x3c022404, 0x3442002a,
                                     0xac820000, 0x24040001, 0x24030004, 0xc});
  const auto automatic = execute_serial_package(bytes);
  REQUIRE_MESSAGE(automatic, (automatic ? "" : automatic.error().message));
  SerialOptions options;
  options.engine = SerialEngine::interpreter;
  const auto interpreted = execute_serial_package(bytes, options);
  REQUIRE_MESSAGE(interpreted,
                  (interpreted ? "" : interpreted.error().message));
  CHECK(automatic->exit_code == 42);
  CHECK(interpreted->exit_code == 42);
  CHECK(automatic->used_interpreter);
  CHECK(automatic->interpreted_retired == 3);
  CHECK(interpreted->interpreted_retired == 7);
  CHECK(automatic->context.pc == interpreted->context.pc);
  CHECK(automatic->context.service_sequence == 1);
  CHECK(automatic->clock.cost_units == interpreted->clock.cost_units);
}
TEST_CASE("An active block retains its original delay slot and exact cost") {
  // SW changes the slot within the active block. Block-level invalidation
  // deliberately lets native finish its old slot; interpretation sees new RAM.
  const auto bytes =
      native_package({0x24041014, 0x3c022404, 0x3442002a, 0xac820000,
                      0x10000003, 0x24040001, 0x24040063, 0, 0x24030004, 0xc});
  auto automatic = execute_serial_package(bytes);
  REQUIRE_MESSAGE(automatic, (automatic ? "" : automatic.error().message));
  SerialOptions options;
  options.engine = SerialEngine::interpreter;
  auto interpreted = execute_serial_package(bytes, options);
  REQUIRE_MESSAGE(interpreted,
                  (interpreted ? "" : interpreted.error().message));
  CHECK(automatic->exit_code == 1);
  CHECK(interpreted->exit_code == 42);
  CHECK_FALSE(automatic->used_interpreter);
  CHECK(automatic->ee_native_entries > 0);
  CHECK(automatic->context.service_sequence == 1);
  CHECK(automatic->context.pc == interpreted->context.pc);
  CHECK(automatic->context.gpr[4] == 1);
  CHECK(interpreted->context.gpr[4] == 42);
  CHECK(automatic->clock.cost_units == interpreted->clock.cost_units);
}
TEST_CASE("Fresh serial package outputs once terminates and can run in "
          "independent instances") {
  const char *path = std::getenv("REEMOTION_TEST_HOST_ELF");
  REQUIRE(path != nullptr);
  std::ifstream file(path, std::ios::binary);
  REQUIRE(file.good());
  const std::vector<char> chars{std::istreambuf_iterator<char>(file),
                                std::istreambuf_iterator<char>()};
  std::vector<std::byte> bytes(chars.size());
  std::memcpy(bytes.data(), chars.data(), chars.size());
  for (unsigned run = 0; run < 2; ++run) {
    auto result = execute_serial_package(bytes);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->exit_code == 0);
    CHECK(result->output == "Hello ReEmotion!\r\n");
    CHECK(result->transmitted_bytes == result->output.size());
    CHECK(result->status_reads == result->output.size());
    CHECK(result->context.gpr[0] == 0);
    CHECK(result->context.gpr[2] == 0);
    CHECK(result->context.service_sequence == 1);
    CHECK(result->context.pending_operation == 0);
    CHECK(result->context.control_flags == 0);
    const char *guest_path = std::getenv("REEMOTION_TEST_ELF");
    REQUIRE(guest_path != nullptr);
    auto guest = aot::read_ps2_elf(guest_path);
    REQUIRE(guest);
    const auto stack = std::find_if(
        guest->sections().begin(), guest->sections().end(),
        [](const auto &section) { return section.name == ".bss"; });
    REQUIRE(stack != guest->sections().end());
    CHECK(static_cast<uint64_t>(result->context.gpr[29]) ==
          stack->address + stack->size);
  }
}

TEST_CASE(
    "Runtime rejects early host wait success without retrying the provider") {
  const auto package = native_package({0x24030004, 0x24040000, 0xc});
  struct Backend {
    unsigned waits{};
    static std::uint64_t now(void *) { return 1000000000; }
    static ClockWait wait(void *p, std::uint64_t) {
      ++static_cast<Backend *>(p)->waits;
      return ClockWait::ready;
    }
    static void cancel(void *) {}
  } backend;
  const ClockSourceHost host{&backend, Backend::now, Backend::wait,
                             Backend::cancel};
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    backend.waits = 0;
    SerialOptions options;
    options.engine = engine;
    options.clock_host = &host;
    auto result = execute_serial_package(package, options);
    REQUIRE_FALSE(result);
    CHECK(backend.waits == 1);
    CHECK(result.error().message.find("before its deadline") !=
          std::string::npos);
  }
}

TEST_CASE("Runtime pause excludes host time and preserves native and "
          "interpreter results") {
  const auto package = native_package(
      {0x3c020003, 0x2442ffff, 0x1440fffe, 0, 0x24030004, 0x2404002a, 0xc});
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    struct Backend {
      std::uint64_t time = 1000000000;
      unsigned waits{};
      ExecutionControl *control{};
      static std::uint64_t now(void *p) {
        return static_cast<Backend *>(p)->time;
      }
      static ClockWait wait(void *p, std::uint64_t deadline) {
        auto &b = *static_cast<Backend *>(p);
        b.time = deadline;
        if (++b.waits == 2 && b.control)
          b.control->set_paused(true);
        return ClockWait::ready;
      }
      static void cancel(void *) {}
    } backend;
    const ClockSourceHost host{&backend, Backend::now, Backend::wait,
                               Backend::cancel};
    SerialOptions options;
    options.engine = engine;
    options.clock_host = &host;
    auto baseline = execute_serial_package(package, options);
    REQUIRE_MESSAGE(baseline, (baseline ? "" : baseline.error().message));
    backend = {};
    ExecutionControl control;
    backend.control = &control;
    control.set_paused(true);
    options.control = &control;
    support::coroutine::Scheduler scheduler;
    std::optional<Result<SerialResult, SerialError>> output;
    unsigned pauses{};
    auto drive = [](support::coroutine::Scheduler &s, ExecutionControl &control,
                    Backend &backend, decltype(output) &output,
                    unsigned &pauses) -> support::coroutine::Task {
      const auto limit =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!output && std::chrono::steady_clock::now() < limit) {
        if (control.paused()) {
          const auto waits = backend.waits;
          // Simulate a long wall pause; no real-time latency requirement.
          backend.time += UINT64_C(3000000000);
          CHECK(co_await s.sleep(std::chrono::nanoseconds::zero()));
          CHECK(control.paused());
          CHECK(backend.waits == waits);
          ++pauses;
          control.set_paused(false);
        }
        if (!co_await s.sleep(std::chrono::microseconds(50)))
          co_return;
      }
      if (!output)
        s.stop();
    };
    REQUIRE(scheduler.post(
        execute_serial_package_task(package, options, scheduler, output)));
    REQUIRE(scheduler.post(drive(scheduler, control, backend, output, pauses)));
    REQUIRE(scheduler.run_until_complete());
    REQUIRE(output);
    REQUIRE_MESSAGE(*output, (*output ? "" : output->error().message));
    CHECK(pauses == 2);
    CHECK(output->value().exit_code == 42);
    CHECK(output->value().context.gpr[2] == 0);
    CHECK(std::memcmp(&output->value().context, &baseline->context,
                      sizeof(baseline->context)) == 0);
    CHECK(output->value().clock.cost_units == baseline->clock.cost_units);
    CHECK(output->value().clock.execution_granted_cost ==
          baseline->clock.execution_granted_cost);
    CHECK(output->value().clock.execution_refills ==
          baseline->clock.execution_refills);
    CHECK((output->value().ee_native_entries > 0) ==
          (engine == SerialEngine::automatic));
    CHECK(runtime::detail::ControlAccess::finished(control));
    control.set_paused(true);
    CHECK(runtime::detail::ControlAccess::finished(control));
    auto reuse = execute_serial_package(package, options);
    CHECK_FALSE(reuse);
  }
}

TEST_CASE(
    "Runtime stop wakes a confirmed pause and unwinds retained execution") {
  const auto package = native_package({0x1000ffff, 0});
  for (auto engine : {SerialEngine::automatic, SerialEngine::interpreter}) {
    ExecutionControl control;
    std::stop_source stop;
    SerialOptions options;
    options.engine = engine;
    options.control = &control;
    options.stop = stop.get_token();
    std::atomic<bool> confirmed{};
    std::thread controller([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      control.set_paused(true);
      const auto limit =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!control.paused() && std::chrono::steady_clock::now() < limit)
        std::this_thread::yield();
      confirmed.store(control.paused());
      stop.request_stop();
    });
    auto output = execute_serial_package(package, options);
    controller.join();
    CHECK(confirmed.load());
    CHECK_FALSE(output);
    CHECK(output.error().kind == SerialErrorKind::stopped);
    CHECK(runtime::detail::ControlAccess::finished(control));
  }
}
#endif

TEST_CASE("Direct HLE exports validate identity without observing CPU banks") {
  ReEmotionEeContextV1 cpu{};
  cpu.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  cpu.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  cpu.context_id = 7;
  cpu.lifecycle_generation = 9;
  cpu.gpr[4] = 123; // Direct KExit must use its explicit argument instead.
  cpu.gpr[2] = (ReEmotionB128(0xfeed) << 64) | 55;
  ReEmotionHleMachine hle{&cpu, 7, 9};
  const auto original = cpu;
  ReEmotionServiceReplyV1 reply;
  CHECK(reemotion_hle_kexit_v1(&hle, 8, 9, 42, &reply) == 4);
  CHECK(reply.progress == 0);
  CHECK_FALSE(hle.terminated);
  CHECK(reemotion_hle_get_thread_id_v1(&hle, 7, 9, &reply) == 3);
  CHECK(reply.abi_version == REEMOTION_HLE_DIRECT_REPLY_VERSION);
  CHECK(reply.progress == 0);
  CHECK(reemotion_hle_kexit_v1(&hle, 7, 9, 0xfffffffd, &reply) == 5);
  CHECK(hle.exit_code == -3);
  CHECK(hle.terminated);
  CHECK(reply.progress == 1);
  CHECK(reply.payload == 0);
  CHECK(std::memcmp(&cpu, &original, sizeof(cpu)) == 0);
  CHECK(reemotion_hle_kexit_v1(&hle, 7, 9, 99, &reply) == 4);
  CHECK(reply.progress == 0);
  CHECK(hle.exit_code == -3);
}

TEST_CASE(
    "IPU CTRL passive observation retains guest cost and rejects pending DMA") {
  EeIpu ipu;
  reemotion::runtime::detail::SerialMemory device;
  REQUIRE(device.devices.bind_ipu(ipu));
  auto clock = EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(device.register_clock_tasks(**clock));
  ReEmotionMachineV1 source{};
  REQUIRE((*clock)->bind(source));
  device.accepted_cost = &source.ee_cost_fp8;
  device.next_boundary = &source.ee_next_boundary_fp8;
  source.ee_cost_fp8 = 8;
  ReEmotionB128 out{};
  REQUIRE(reemotion_mmio_read_v1(&device.view, 0x10002010, 4, &out) == 0);
  CHECK(out == 0);
  CHECK(device.devices.time_fp8() == 8);
  source.ee_cost_fp8 = 16;
  REQUIRE(reemotion_mmio_read_v1(&device.view, 0x10002010, 4, &out) == 0);
  CHECK(out == 0);
  CHECK((*clock)->stats().cost_units == 16);
  CHECK(device.devices.time_fp8() == 8);
  std::vector<std::uint8_t> ram(32 * 1024 * 1024);
  device.view.ram = ram.data();
  std::fill_n(ram.begin() + 0x1000, 256, 16);
  std::fill_n(ram.begin() + 0x1100, 128, 128);
  REQUIRE(reemotion_mmio_write_v1(&device.view, 0x10002000, 4, 0x70000001, 0) ==
          0);
  REQUIRE(reemotion_mmio_write_v1(&device.view, 0x1000b410, 4, 0x1000, 0) == 0);
  REQUIRE(reemotion_mmio_write_v1(&device.view, 0x1000b420, 4, 24, 0) == 0);
  REQUIRE(reemotion_mmio_write_v1(&device.view, 0x1000b400, 4, 0x101, 0) == 0);
  CHECK(device.devices.ipu_service_pending());
  CHECK(ipu.input_space() == 128);
  CHECK(source.ee_next_boundary_fp8 == source.ee_cost_fp8);
  CHECK_FALSE(device.devices.ipu_quiescent());
  source.ee_cost_fp8 = 24;
  REQUIRE(reemotion_mmio_read_v1(&device.view, 0x10002010, 4, &out) == 0);
  CHECK(device.devices.time_fp8() == 24);
  CHECK((*clock)->stats().cost_units == 24);
  CHECK((out & 0x80000000) != 0);
  REQUIRE(reemotion_mmio_write_v1(&device.view, 0x10002010, 4, 0x40000000, 0) ==
          0);
  REQUIRE(reemotion_mmio_read_v1(&device.view, 0x10002010, 4, &out) == 0);
  CHECK(out == 0);
}

TEST_CASE(
    "IPU PIO completion refreshes the EE interrupt hint at the read boundary") {
  EeIpu ipu;
  reemotion::runtime::detail::SerialMemory device;
  REQUIRE(device.devices.bind_ipu(ipu));
  auto clock = EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(device.register_clock_tasks(**clock));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  device.accepted_cost = &machine.ee_cost_fp8;
  device.next_boundary = &machine.ee_next_boundary_fp8;
  device.interrupt_hint = &machine.ee_interrupt_pending;
  REQUIRE(reemotion_mmio_write_v1(&device.view, 0x1000f010, 4, 0x100, 0) == 0);
  REQUIRE(ipu.write(0x10002000, 4, 0x70000001) == 0);
  std::array<std::byte, 128> input{};
  input.fill(std::byte(128));
  for (unsigned i = 0; i < 3; ++i)
    REQUIRE(ipu.input(input) == 128);
  CHECK(machine.ee_interrupt_pending == 0);
  ReEmotionB128 output{};
  for (unsigned i = 0; i < 56; ++i) {
    machine.ee_cost_fp8 += 14;
    REQUIRE(reemotion_mmio_read_v1(&device.view, 0x10007000, 16, &output) == 0);
    if (i < 55)
      CHECK(machine.ee_interrupt_pending == 0);
  }
  CHECK(machine.ee_interrupt_pending == 0x400);
  CHECK((*clock)->stats().cost_units == 56 * 14);
}

TEST_CASE(
    "Local IPU I/O batches IOP work only before its deadline and quantum") {
  EeIpu ipu;
  reemotion::runtime::detail::SerialMemory memory;
  REQUIRE(memory.devices.bind_ipu(ipu));
  struct Peer {
    std::vector<std::uint64_t> observations;
  } peer;
  SifPeer input{};
  input.owner = &peer;
  input.poll = [](void *p, SifPeerPort &port) -> unsigned {
    static_cast<Peer *>(p)->observations.push_back(port.time_fp8());
    return 0;
  };
  input.next_event = [](void *, std::uint64_t now) -> std::uint64_t {
    return now < 100 ? 100 : 0;
  };
  memory.sif_peer = &input;
  auto clock = EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(memory.register_clock_tasks(**clock));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  memory.accepted_cost = &machine.ee_cost_fp8;
  memory.next_boundary = &machine.ee_next_boundary_fp8;
  memory.interrupt_hint = &machine.ee_interrupt_pending;
  memory.local_device_io_enabled = true;
  REQUIRE(memory.devices.write(0x1000f010, 4, 0x100) == 0);
  auto write = [&](unsigned a, unsigned width, std::uint64_t value) {
    REQUIRE(reemotion_mmio_write_v1(&memory.view, a, width, value, 0) == 0);
  };
  auto read = [&](unsigned a, unsigned width = 4) {
    ReEmotionB128 value{};
    REQUIRE(reemotion_mmio_read_v1(&memory.view, a, width, &value) == 0);
    return value;
  };
  machine.ee_cost_fp8 = 8;
  write(0x10002000, 4, 0x40000000); // FDEC waits for real input.
  CHECK(peer.observations == std::vector<std::uint64_t>{8});
  machine.ee_cost_fp8 = 16;
  CHECK((read(0x10002000, 8) >> 63) == 1);
  machine.ee_cost_fp8 = 24;
  write(0x10007010, 16, 0x0807060504030201ull);
  CHECK(read(0x10002000, 8) == 0x01020304);
  CHECK(machine.ee_interrupt_pending == 0x400);
  CHECK(peer.observations == std::vector<std::uint64_t>{8});
  CHECK((*clock)->stats().cost_units == 8);
  machine.ee_cost_fp8 = 32;
  CHECK((read(0x1000f000) & 0x100) !=
        0); // Ordinary IRQ observation catches up.
  CHECK(peer.observations == std::vector<std::uint64_t>{8, 32});
  machine.ee_cost_fp8 = 99;
  CHECK((read(0x10002010) & 0x80000000) == 0);
  CHECK((*clock)->stats().cost_units == 32);
  machine.ee_cost_fp8 = 100;
  read(0x10002010);
  CHECK(peer.observations == std::vector<std::uint64_t>{8, 32, 100});
  machine.ee_cost_fp8 = 100 + 65535;
  read(0x10002010);
  CHECK((*clock)->stats().cost_units == 100);
  ++machine.ee_cost_fp8;
  read(0x10002010);
  CHECK(peer.observations == std::vector<std::uint64_t>{8, 32, 100, 65636});
  CHECK((*clock)->stats().cost_units == machine.ee_cost_fp8);
}

TEST_CASE(
    "Local IPU DMA retains FIFO source ownership and commits real output") {
  EeIpu ipu;
  reemotion::runtime::detail::SerialMemory memory;
  std::vector<std::uint8_t> ram(32 * 1024 * 1024);
  memory.view.ram = ram.data();
  REQUIRE(memory.devices.bind_ipu(ipu));
  auto clock = EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(memory.register_clock_tasks(**clock));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  memory.accepted_cost = &machine.ee_cost_fp8;
  memory.next_boundary = &machine.ee_next_boundary_fp8;
  memory.local_device_io_enabled = true;
  auto write = [&](unsigned a, unsigned value) {
    machine.ee_cost_fp8 += 8;
    REQUIRE(reemotion_mmio_write_v1(&memory.view, a, 4, value, 0) == 0);
  };
  auto read = [&](unsigned a) {
    ReEmotionB128 value{};
    REQUIRE(reemotion_mmio_read_v1(&memory.view, a, 4, &value) == 0);
    return value;
  };
  std::fill_n(ram.begin() + 0x1000, 256, 0x11);
  write(0x1000b410, 0x1000);
  write(0x1000b420, 16);
  write(0x1000b400, 0x101);
  CHECK(read(0x1000b420) == 8);
  CHECK(read(0x1000b410) == 0x1080);
  std::fill_n(ram.begin() + 0x1080, 128, 0x33);
  write(0x10002000, 0); // BCLR releases credit for the actual changed suffix.
  write(0x10002000, 0x40000000);
  CHECK(read(0x10002000) == 0x33333333);
  CHECK(read(0x1000b420) == 0);
  write(0x10002010, 0x40000000);
  std::fill_n(ram.begin() + 0x1000, 256, 16);
  std::fill_n(ram.begin() + 0x1100, 128, 128);
  write(0x10002000, 0x70000001);
  write(0x1000b410, 0x1000);
  write(0x1000b420, 24);
  write(0x1000b400, 0x101);
  CHECK((read(0x10002010) & 0x80000000) !=
        0); // Output backpressure retains BUSY.
  write(0x1000b010, 0x2000);
  write(0x1000b020, 64);
  write(0x1000b000, 0x100);
  CHECK(read(0x1000b020) == 0);
  CHECK((read(0x1000b000) & 0x100) == 0);
  for (unsigned at = 0; at < 1024; ++at)
    CHECK(ram[0x2000 + at] == (at % 4 == 3 ? 128 : 0));
  REQUIRE((*clock)->update(machine));
  CHECK((*clock)->stats().cost_units == machine.ee_cost_fp8);
}

TEST_CASE("Local Timer0 reads materialize exact counts before global catchup") {
  reemotion::runtime::detail::SerialMemory memory;
  std::vector<std::uint64_t> observations;
  SifPeer peer{};
  peer.owner = &observations;
  peer.poll = [](void *p, SifPeerPort &port) -> unsigned {
    static_cast<std::vector<std::uint64_t> *>(p)->push_back(port.time_fp8());
    return 0;
  };
  memory.sif_peer = &peer;
  auto clock = EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(memory.register_clock_tasks(**clock));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  memory.accepted_cost = &machine.ee_cost_fp8;
  memory.next_boundary = &machine.ee_next_boundary_fp8;
  memory.interrupt_hint = &machine.ee_interrupt_pending;
  memory.local_device_io_enabled = true;
  auto write = [&](unsigned a, unsigned value) {
    REQUIRE(reemotion_mmio_write_v1(&memory.view, a, 4, value, 0) == 0);
  };
  auto read = [&](unsigned a) {
    ReEmotionB128 value{};
    REQUIRE(reemotion_mmio_read_v1(&memory.view, a, 4, &value) == 0);
    return value;
  };
  write(0x1000f010, 0x200);
  write(0x10000020, 4);
  write(0x10000010, 0x180);
  observations.clear();
  machine.ee_cost_fp8 = 16;
  CHECK(read(0x10000000) == 1);
  CHECK(observations == std::vector<std::uint64_t>{16});
  machine.ee_cost_fp8 = 63;
  CHECK(read(0x10000000) == 3);
  CHECK((*clock)->stats().cost_units == 16);
  CHECK(memory.devices.time_fp8() == 63);
  CHECK(machine.ee_interrupt_pending == 0);
  CHECK(observations == std::vector<std::uint64_t>{16});
  REQUIRE(memory.synchronize_time());
  CHECK((*clock)->stats().cost_units == 63);
  CHECK(observations == std::vector<std::uint64_t>{16, 63});
  machine.ee_cost_fp8 = 64;
  CHECK(read(0x10000000) == 4);
  CHECK(machine.ee_interrupt_pending == 0x400);
  CHECK((*clock)->stats().cost_units == 64);
  CHECK(observations == std::vector<std::uint64_t>{16, 63, 64});
}

TEST_CASE("Local toSPR DMA performs the whole checked copy without IOP walks") {
  EeIpu ipu;
  reemotion::runtime::detail::SerialMemory memory;
  std::vector<std::uint8_t> ram(32 * 1024 * 1024), spr(16384);
  memory.view.ram = ram.data();
  memory.view.scratchpad = spr.data();
  REQUIRE(memory.devices.bind_ipu(ipu));
  std::vector<std::uint64_t> observations;
  SifPeer peer{};
  peer.owner = &observations;
  peer.poll = [](void *p, SifPeerPort &port) -> unsigned {
    static_cast<std::vector<std::uint64_t> *>(p)->push_back(port.time_fp8());
    return 0;
  };
  memory.sif_peer = &peer;
  auto clock = EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE(memory.register_clock_tasks(**clock));
  ReEmotionMachineV1 machine{};
  REQUIRE((*clock)->bind(machine));
  memory.accepted_cost = &machine.ee_cost_fp8;
  memory.next_boundary = &machine.ee_next_boundary_fp8;
  memory.local_device_io_enabled = true;
  const std::uint32_t tag[4]{0x70000004, 0, 0, 0};
  std::memcpy(ram.data() + 0x1000, tag, sizeof(tag));
  for (unsigned i = 0; i < 64; ++i)
    ram[0x1010 + i] = i + 1;
  auto write = [&](unsigned a, unsigned value) {
    machine.ee_cost_fp8 += 8;
    REQUIRE(reemotion_mmio_write_v1(&memory.view, a, 4, value, 0) == 0);
  };
  auto read = [&](unsigned a) {
    ReEmotionB128 value{};
    REQUIRE(reemotion_mmio_read_v1(&memory.view, a, 4, &value) == 0);
    return value;
  };
  write(0x1000d420, 0);
  write(0x1000d430, 0x1000);
  write(0x1000d480, 0x3ff0);
  write(0x1000d400, 0x105);
  CHECK((read(0x1000d400) & 0x100) == 0);
  CHECK(read(0x1000d420) == 0);
  CHECK(observations == std::vector<std::uint64_t>{8});
  for (unsigned i = 0; i < 64; ++i)
    CHECK(spr[(0x3ff0 + i) & 16383] == i + 1);
  CHECK(spr[48] == 0);
  CHECK((*clock)->stats().cost_units == 8);
  REQUIRE((*clock)->update(machine));
  CHECK(observations == std::vector<std::uint64_t>{8, 32});
  CHECK((*clock)->stats().cost_units == 32);
}
