#include "../aot/stub/kernel_dispatch.h"
#include "ee_dmac.hpp"
#include "ee_intc.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/aot/ps2_elf.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include "reemotion/runtime/ee_arguments.hpp"
#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/ee_threads.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/file_io.hpp"
#include "serial_state.hpp"
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <iterator>
#if defined(__x86_64__)
#include <xmmintrin.h>
#endif
using namespace reemotion;
using ClockWait = reemotion::runtime::EeClockWaitResult;
namespace {
struct Kernel {
  std::vector<std::uint8_t> ram = std::vector<std::uint8_t>(32U << 20);
  TestMemoryView view{ram.data()};
  ReEmotionEeContextV1 root{};
  ReEmotionCop0StateV1 cop0{};
  ReEmotionHleMachine hle{};
  ReEmotionMachineV1 machine{};
  runtime::GuestImage image;
  std::unique_ptr<runtime::EeThreads> threads;
  unsigned scenario{}, blocked_return{}, child_after{}, unwind{}, wake_result{};
  int child{}, sema{};
  Kernel() {
    root.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    root.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    root.context_id = 1;
    root.lifecycle_generation = root.control_generation = 1;
    root.pc = 0x1000;
    cop0.status = 0x10001;
    hle = {&root, 1, 1};
    machine.memory = &view;
    machine.hle = &hle;
    machine.cop0 = &cop0;
    image.mapping = runtime::default_static_mapping_plan();
    image.dependencies.push_back({0x1000, 0x100, 0});
    image.thread_entries.push_back({0x1040, 0});
    const std::uint32_t descriptor[]{0,  0x1040, 0x8000, 0x1000, 0x1234,
                                     40, 0,      0,      0};
    std::memcpy(ram.data() + 0x3000, descriptor, sizeof(descriptor));
    const std::uint32_t parameters[]{0, 1, 0, 0, 0, 0};
    std::memcpy(ram.data() + 0x3100, parameters, sizeof(parameters));
  }
  unsigned call(ReEmotionEeContextV1 &c, unsigned service,
                std::initializer_list<std::uint32_t> args = {}) {
    c.gpr[3] = service;
    unsigned n = 4;
    for (auto a : args)
      c.gpr[n++] = a;
    ReEmotionServiceReplyV1 reply;
    return reemotion_ee_syscall_v2(&hle, &c, 0, &reply);
  }
  static unsigned body(void *opaque, ReEmotionEeContextV1 &c) {
    auto &k = *static_cast<Kernel *>(opaque);
    struct Unwind {
      unsigned &n;
      ~Unwind() { ++n; }
    } unwind{k.unwind};
    if (c.pc == 0x1040) {
      CHECK(c.gpr[4] == 0xaabbccdd);
      CHECK(c.gpr[28] == 0x1234);
      CHECK(c.gpr[31] == 0x1080);
      volatile unsigned local = 0x12345678;
      c.gpr[16] = (ReEmotionB128(0x1122334455667788) << 64) | 0x99887766;
      c.hi0 = 0x10203040;
      c.lo1 = 0x50607080;
      c.sa = 9;
      c.fpr[20] = 0x3fc00000;
      c.fcsr = 0x1000000;
#if defined(__x86_64__)
      const auto controls = _mm_getcsr();
      _mm_setcsr((controls & ~0x6000U) | 0x6000U);
#endif
      if (k.scenario == 3) {
        CHECK(k.call(c, 0x44, {static_cast<unsigned>(k.sema)}) == 0);
        k.wake_result = static_cast<std::int32_t>(c.gpr[2]) == -1;
      } else {
        const auto status = k.call(c, 0x32);
        ++k.blocked_return;
        if (k.scenario == 1 || k.scenario == 2) {
          CHECK(status == REEMOTION_HLE_HOST_FAILURE);
#if defined(__x86_64__)
          _mm_setcsr(controls);
#endif
          return status;
        }
        CHECK(status == 0);
      }
      CHECK(local == 0x12345678);
      CHECK(c.gpr[16] ==
            ((ReEmotionB128(0x1122334455667788) << 64) | 0x99887766));
      CHECK(c.hi0 == 0x10203040);
      CHECK(c.lo1 == 0x50607080);
      CHECK(c.sa == 9);
      CHECK(c.fpr[20] == 0x3fc00000);
      CHECK(c.fcsr == 0x1000000);
#if defined(__x86_64__)
      CHECK((_mm_getcsr() & 0x6000) == 0x6000);
      _mm_setcsr(controls);
#endif
      ++k.child_after;
      return k.call(c, 0x23);
    }
    REQUIRE(k.call(c, 0x3c, {0x4321, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
    REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
    k.sema = c.gpr[2];
    REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
    k.child = c.gpr[2];
    REQUIRE(k.call(c, 0x22, {static_cast<unsigned>(k.child), 0xaabbccdd}) == 0);
#if defined(__x86_64__)
    CHECK((_mm_getcsr() & 0x6000) != 0x6000);
#endif
    if (k.scenario == 1)
      return k.call(c, 4, {0});
    if (k.scenario == 2)
      return k.call(c, 0x32);
    if (k.scenario == 3) {
      CHECK(k.call(c, 0x41, {static_cast<unsigned>(k.sema)}) == 0);
      CHECK(k.wake_result == 1);
    } else {
      CHECK(k.call(c, 0x33, {static_cast<unsigned>(k.child)}) == 0);
      CHECK(k.child_after == 1);
      CHECK(k.call(c, 0x21, {static_cast<unsigned>(k.child)}) == 0);
      CHECK(k.call(c, 0x33, {static_cast<unsigned>(k.child)}) == 0);
      CHECK(static_cast<std::int32_t>(c.gpr[2]) == -1);
      CHECK(k.call(c, 0x42, {static_cast<unsigned>(k.sema)}) == 0);
      CHECK(k.call(c, 0x42, {static_cast<unsigned>(k.sema)}) == 0);
      CHECK(static_cast<std::int32_t>(c.gpr[2]) == -1);
      CHECK(k.call(c, 0x45, {static_cast<unsigned>(k.sema)}) == 0);
      CHECK(k.call(c, 0x45, {static_cast<unsigned>(k.sema)}) == 0);
      CHECK(static_cast<std::int32_t>(c.gpr[2]) == -1);
    }
    if (k.scenario == 5) {
      CHECK(k.call(c, 0x29, {1, 0}) == 0);
      CHECK(static_cast<int32_t>(c.gpr[2]) == 64);
    }
    return k.call(c, 4, {0});
  }
  Result<void> run(runtime::EeThreads::Execute entry = body,
                   std::span<const std::string> arguments = {}) {
    auto created = runtime::EeThreads::create(machine, root, image, entry, this,
                                              arguments);
    REQUIRE(created);
    threads = std::move(*created);
    hle.threads = threads.get();
    return threads->run();
  }
};
std::vector<std::byte> file(const char *variable) {
  const char *path = std::getenv(variable);
  REQUIRE(path);
  std::ifstream stream(path, std::ios::binary);
  REQUIRE(stream.good());
  std::vector<char> raw{std::istreambuf_iterator<char>(stream), {}};
  std::vector<std::byte> bytes(raw.size());
  std::memcpy(bytes.data(), raw.data(), raw.size());
  return bytes;
}
} // namespace
TEST_CASE(
    "EE HLE builtin services charge kernel ticks without guest retirement") {
  Kernel k;
  auto clock = runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  unsigned device_advances{};
  REQUIRE((*clock)->register_task(
      {"kernel-ticks", &device_advances,
       [](void *p, std::uint64_t) {
         ++*static_cast<unsigned *>(p);
         return true;
       },
       [](void *, std::uint64_t now) { return (now / 64 + 1) * 64; }}));
  k.hle.devices.clock = reemotion_ee_clock_v2;
  REQUIRE((*clock)->bind(k.machine));
  auto result = k.run([](void *opaque, ReEmotionEeContextV1 &c) {
    auto &k = *static_cast<Kernel *>(opaque);
    auto charged = [&](unsigned selector, std::initializer_list<unsigned> args,
                       std::uint64_t expected) {
      const auto before = k.machine.ee_cost_fp8, retired = c.published_cost;
      REQUIRE(k.call(c, selector, args) == 0);
      CHECK(k.machine.ee_cost_fp8 - before == expected);
      CHECK(c.published_cost == retired);
    };
    CHECK(ps2::ee_cost_fp8(ps2::EeOpcode::ADDIU, 1) +
              ps2::ee_cost_fp8(ps2::EeOpcode::SYSCALL, 4) ==
          18);
    charged(0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}, 8);
    // Original Count-window excess minus LI/SYSCALL18 fp8; literal inputs.
    charged(0x2f, {}, 518);
    CHECK(c.gpr[2] == 1);
    const auto before_direct = k.machine.ee_cost_fp8;
    ReEmotionServiceReplyV1 direct{};
    REQUIRE(reemotion_hle_get_thread_id_v1(
                &k.hle, c.context_id, c.lifecycle_generation, &direct) == 0);
    CHECK(k.machine.ee_cost_fp8 - before_direct == 518);
    CHECK(direct.payload == 1);
    CHECK(direct.result_lo == 1);
    charged(0x7f, {}, 510);
    CHECK(c.gpr[2] == 32U * 1024 * 1024);
    charged(0x3e, {}, 574);
    charged(0x4b, {0x3300}, 894);
    charged(0x30, {1, 0x3400}, 1094);
    charged(0x40, {0x3100}, 838);
    const auto sema = unsigned(c.gpr[2]);
    charged(0x42, {sema}, 3750);
    charged(0x44, {sema}, 3038);
    charged(0x45, {sema}, 574);
    CHECK(std::int32_t(c.gpr[2]) == -1);
    charged(0x42, {sema}, 3750);
    charged(0x45, {sema}, 590);
    charged(0x41, {sema}, 3990);
    charged(0x45, {sema},
            8); // Invalid ID is not the measured valid-empty path.
    const auto before = k.machine.ee_cost_fp8;
    CHECK(k.call(c, 0xf0) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(k.machine.ee_cost_fp8 == before);
    return k.call(c, 4, {0});
  });
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  CHECK(k.threads->stats().kernel_cost_fp8 == k.machine.ee_cost_fp8);
  CHECK(device_advances > 0);
  REQUIRE((*clock)->synchronize(k.machine.ee_cost_fp8));
  CHECK((*clock)->stats().cost_units == k.machine.ee_cost_fp8);
  CHECK(k.hle.terminated);
}
TEST_CASE("EE installed kernel hook pays its own instructions once") {
  Kernel k;
  const std::uint32_t hook[]{0x2402004d, 0x03e00008, 0};
  std::memcpy(k.ram.data() + 0x1060, hook, sizeof(hook));
  auto clock = runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  k.hle.devices.clock = reemotion_ee_clock_v2;
  REQUIRE((*clock)->bind(k.machine));
  auto result = k.run([](void *opaque, ReEmotionEeContextV1 &c) {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x74, {0x2f, 0x1060}) == 0);
    const auto before = k.machine.ee_cost_fp8, retired = c.published_cost;
    REQUIRE(k.call(c, 0x2f) == 0);
    CHECK(c.gpr[2] == 77);
    CHECK(k.machine.ee_cost_fp8 - before == 35); // Admission8 + three words27.
    CHECK(c.published_cost == retired);
    const auto next = k.machine.ee_cost_fp8;
    ReEmotionServiceReplyV1 direct{};
    REQUIRE(reemotion_hle_get_thread_id_v1(
                &k.hle, c.context_id, c.lifecycle_generation, &direct) == 0);
    CHECK(k.machine.ee_cost_fp8 - next == 35);
    CHECK(direct.result_lo == 77);
    return k.call(c, 4, {0});
  });
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  CHECK(k.threads->stats().kernel_cost_fp8 == k.machine.ee_cost_fp8);
  CHECK(k.threads->stats().kernel_cost_fp8 == 94);
}
TEST_CASE("EE kernel hook failure retains only committed instruction ticks") {
  Kernel k;
  const std::uint32_t hook[]{0xac850000, 0xffffffff};
  std::memcpy(k.ram.data() + 0x1060, hook, sizeof(hook));
  auto clock = runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  k.hle.devices.clock = reemotion_ee_clock_v2;
  REQUIRE((*clock)->bind(k.machine));
  auto result = k.run([](void *opaque, ReEmotionEeContextV1 &c) {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x74, {0x2f, 0x1060}) == 0);
    const auto before = k.machine.ee_cost_fp8;
    CHECK(k.call(c, 0x2f, {0x40000, 0x12345678}) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(k.machine.ee_cost_fp8 - before == 22); // Admission8 + committed SW14.
    unsigned written{};
    std::memcpy(&written, k.ram.data() + 0x40000, 4);
    CHECK(written == 0x12345678);
    return unsigned(REEMOTION_HLE_HOST_FAILURE);
  });
  REQUIRE_FALSE(result);
  CHECK(result.error().message.find("Kernel syscall helper did not return") !=
        std::string::npos);
  CHECK(k.threads->stats().kernel_cost_fp8 == 38);
  CHECK(k.machine.ee_cost_fp8 == 38);
}
TEST_CASE("EE HLE tick overflow stops before the service and cannot retry") {
  Kernel k;
  auto clock = runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  k.hle.devices.clock = reemotion_ee_clock_v2;
  REQUIRE((*clock)->bind(k.machine));
  auto result = k.run([](void *opaque, ReEmotionEeContextV1 &c) {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    k.machine.ee_cost_fp8 = UINT64_MAX - 4;
    k.machine.ee_next_boundary_fp8 = UINT64_MAX;
    CHECK(k.call(c, 0x2f) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(k.machine.ee_cost_fp8 == UINT64_MAX - 4);
    CHECK(k.call(c, 0x2f) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(k.machine.ee_cost_fp8 == UINT64_MAX - 4);
    return unsigned(REEMOTION_HLE_HOST_FAILURE);
  });
  REQUIRE_FALSE(result);
  CHECK(result.error().message.find("tick budget") != std::string::npos);
  CHECK(k.threads->stats().kernel_cost_fp8 == 8);
}
TEST_CASE("EE DECI2 console owns handles and validates complete guest output") {
  Kernel kernel;
  static std::string output;
  output.clear();
  kernel.hle.devices.write = [](ReEmotionMemoryViewV1 *, std::uint64_t address,
                                std::uint32_t width, std::uint64_t low,
                                std::uint64_t high) -> std::uint32_t {
    CHECK(address == 0x1000f180);
    CHECK(width == 1);
    CHECK(high == 0);
    output.push_back(char(low));
    return 0;
  };
  auto ran = kernel.run([](void *opaque, ReEmotionEeContextV1 &cpu) {
    auto &k = *static_cast<Kernel *>(opaque);
    const auto put = [&](unsigned address, unsigned word) {
      for (unsigned i = 0; i < 4; ++i)
        k.ram[address + i] = word >> (8 * i);
    };
    const auto get = [&](unsigned address) {
      unsigned word{};
      for (unsigned i = 0; i < 4; ++i)
        word |= unsigned(k.ram[address + i]) << (8 * i);
      return word;
    };
    const auto call = [&](unsigned method) {
      REQUIRE(k.call(cpu, 0x7c, {method, 0x3400}) == 0);
      return std::int32_t(cpu.gpr[2]);
    };
    put(0x3400, 0x1234);
    CHECK(call(1) == -10); // No route for unimplemented protocols.
    put(0x3400, 0x210);
    put(0x3404, 0x3500);
    put(0x3408, 0x1040);
    const auto id = call(1);
    REQUIRE(id > 0);
    put(0x3400, id);
    put(0x3504, 12);
    put(0x350c, 1);
    CHECK(call(3) == 1);
    CHECK(get(0x3504) == UINT32_MAX); // Null payload is a rejected send.
    CHECK(output.empty());
    put(0x3510, 0x3600);
    put(0x3600, 8);
    CHECK(call(3) == -6);
    CHECK(output.empty());
    put(0x3600, 16);
    put(0x3604, 0x48450210); // TTYP, source E, destination H.
    put(0x3608, 0);
    put(0x360c, 0x0a595454); // "TTY\n"
    CHECK(call(3) == 1);
    CHECK(output == "TTY\n");
    CHECK(get(0x3504) == 0);
    CHECK(call(4) == 1);
    CHECK(get(0x350c) == 0);
    CHECK(call(2) == 1);
    CHECK(call(4) == -2);
    // Reuse a slot without making an old handle valid again.
    put(0x3400, 0x210);
    CHECK(call(1) > id);
    put(0x3400, id);
    CHECK(call(3) == -2);
    put(0x3400, REEMOTION_STUB_RAM_BYTES - 4);
    put(REEMOTION_STUB_RAM_BYTES - 4, 0x000a6b6f); // "ok\n" at mapping end.
    CHECK(call(16) == 1);
    CHECK(output == "TTY\nok\n");
    put(REEMOTION_STUB_RAM_BYTES - 4, 0x61616161);
    CHECK(k.call(cpu, 0x7c, {16, 0x3400}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(output == "TTY\nok\n");
    CHECK(k.call(cpu, 0x7c, {16, 0x3401}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.call(cpu, 0x7c, {16, 0}) == REEMOTION_HLE_GUEST_FAULT);
    put(0x3400, 0);
    CHECK(k.call(cpu, 0x7c, {16, 0x3400}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.call(cpu, 0x7c, {5, 0x3400}) == REEMOTION_HLE_UNSUPPORTED);
    std::fill_n(k.ram.begin() + 0x40000, 65536, 'x');
    put(0x3400, 0x40000);
    CHECK(k.call(cpu, 0x7c, {16, 0x3400}) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(output == "TTY\nok\n");
    put(0x3400, 0x210);
    for (unsigned i = 0; i < 31; ++i)
      CHECK(call(1) > 0);
    CHECK(call(1) == -4);
    return k.call(cpu, 4);
  });
  REQUIRE_MESSAGE(ran, (ran ? "" : ran.error().message));
}
TEST_CASE("EE launch arguments own strings and encode guest32 pointers") {
  std::vector<std::string> strings{"ReEmotion", "two words", "", "--log-level"};
  auto arguments = runtime::EeLaunchArguments::create(strings);
  REQUIRE(arguments);
  strings[0] = "changed";
  CHECK(arguments->encoded_size() == 101);
  std::array<std::byte, 324> bytes;
  bytes.fill(std::byte{0xa5});
  REQUIRE(arguments->write(bytes, 0xa0003200));
  auto word = [&](unsigned offset) {
    std::uint32_t result = 0;
    for (unsigned n = 0; n < 4; ++n)
      result |= std::uint32_t(bytes[offset + n]) << (8 * n);
    return result;
  };
  CHECK(word(0) == 4);
  CHECK(word(4) == 0xa0003244);
  CHECK(word(8) == 0xa000324e);
  CHECK(word(12) == 0xa0003258);
  CHECK(word(16) == 0xa0003259);
  for (unsigned n = 20; n < 68; n += 4)
    CHECK(word(n) == 0);
  constexpr char payload[] = "ReEmotion\0two words\0\0--log-level";
  CHECK(std::memcmp(bytes.data() + 68, payload, sizeof(payload)) == 0);
  CHECK(bytes[101] == std::byte{0xa5});
  const auto original = bytes;
  CHECK_FALSE(arguments->write(std::span(bytes).first(100), 0x3200));
  CHECK_FALSE(arguments->write(bytes, 0x3201));
  CHECK_FALSE(arguments->write(bytes, 0xffffffc0));
  CHECK(bytes == original);
}
TEST_CASE("EE launch argument limits include terminators and null argv slot") {
  std::vector<std::string> strings(15);
  REQUIRE(runtime::EeLaunchArguments::create(strings));
  strings.emplace_back();
  CHECK_FALSE(runtime::EeLaunchArguments::create(strings));
  strings = {std::string(255, 'x')};
  auto maximum = runtime::EeLaunchArguments::create(strings);
  REQUIRE(maximum);
  CHECK(maximum->encoded_size() == 324);
  std::array<std::byte, 324> bytes{};
  REQUIRE(maximum->write(bytes, 0xfffffebc));
  CHECK(bytes.back() == std::byte{});
  strings[0].push_back('x');
  CHECK_FALSE(runtime::EeLaunchArguments::create(strings));
  strings = {std::string(254, 'x'), ""};
  REQUIRE(runtime::EeLaunchArguments::create(strings));
  strings[0].push_back('x');
  CHECK_FALSE(runtime::EeLaunchArguments::create(strings));
  strings = {std::string("a\0b", 3)};
  CHECK_FALSE(runtime::EeLaunchArguments::create(strings));
  auto empty = runtime::EeLaunchArguments::create({});
  REQUIRE(empty);
  CHECK(empty->encoded_size() == 8);
  bytes.fill(std::byte{0xa5});
  REQUIRE(empty->write(std::span(bytes).first(8), 0x3200));
  for (unsigned n = 0; n < 8; ++n)
    CHECK(bytes[n] == std::byte{});
  CHECK(bytes[8] == std::byte{0xa5});
}
TEST_CASE("SetupThread atomically installs owned arguments in generic and "
          "scalar paths") {
  for (unsigned scalar : {0U, 1U}) {
    Kernel k;
    k.scenario = scalar;
    auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
      auto &k = *static_cast<Kernel *>(opaque);
      auto setup = [&](unsigned address) {
        if (!k.scenario)
          return k.call(c, 0x3c, {0x4321, 0x4000, 0x2000, address, 0x1080});
        std::array<std::uint32_t, 5> args{0x4321, 0x4000, 0x2000, address,
                                          0x1080};
        ReEmotionServiceReplyV1 reply{};
        const auto status = k.threads->service(
            c.context_id, c.lifecycle_generation, 0x3c, args, reply);
        if (!status)
          CHECK(reply.result_lo == 0x5d60);
        return status;
      };
      std::fill(k.ram.begin() + 0x3200, k.ram.begin() + 0x3400, 0xa5);
      CHECK(setup(0x3201) == 3);
      CHECK(setup((32U << 20) - 68) == 3);
      const ReEmotionProtectedRangeV0 protection{1, 0x3244, 0x3248};
      k.view.protected_ranges = &protection;
      k.view.protected_count = 1;
      CHECK(setup(0x3200) == 3);
      for (unsigned n = 0x3200; n < 0x3400; ++n)
        CHECK(k.ram[n] == 0xa5);
      k.view.protected_ranges = nullptr;
      k.view.protected_count = 0;
      const auto before = c.gpr[2];
      REQUIRE(setup(0x20003200) == 0);
      if (k.scenario)
        CHECK(c.gpr[2] == before);
      const std::uint8_t header[]{1, 0, 0, 0, 0x44, 0x32, 0, 0x20};
      CHECK(std::memcmp(k.ram.data() + 0x3200, header, 8) == 0);
      CHECK(std::memcmp(k.ram.data() + 0x3244, "owned\0", 6) == 0);
      CHECK(k.ram[0x324a] == 0xa5);
      k.ram[0x3244] = 'O';
      CHECK(setup(0x3200) == 3);
      CHECK(k.ram[0x3244] == 'O');
      return k.call(c, 4, {0});
    };
    const std::vector<std::string> strings{"owned"};
    REQUIRE(k.run(body, strings));
  }
  Kernel invalid;
  const std::vector<std::string> too_many(16);
  CHECK_FALSE(runtime::EeThreads::create(invalid.machine, invalid.root,
                                         invalid.image, Kernel::body, &invalid,
                                         too_many));
  CHECK(invalid.hle.threads == nullptr);
}
TEST_CASE("EE fibers preserve nested frames CPU banks and host FP controls") {
  Kernel k;
  auto result = k.run();
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  CHECK(k.unwind == 2);
  CHECK(k.child_after == 1);
  CHECK(k.blocked_return == 1);
  CHECK(k.threads->stats().starts == 1);
  CHECK(k.threads->stats().switches == 4);
}
TEST_CASE("EE shutdown drains blocked frames before releasing stacks") {
  for (unsigned scenario : {1U, 2U}) {
    Kernel k;
    k.scenario = scenario;
    auto result = k.run();
    CHECK(static_cast<bool>(result) == (scenario == 1));
    if (!result)
      CHECK(result.error().message.find("deadlock") != std::string::npos);
    CHECK(k.unwind == 2);
    CHECK(k.child_after == 0);
    CHECK(k.blocked_return == 1);
  }
}
TEST_CASE("EE semaphore deletion wakes a waiter exactly once with an error") {
  Kernel k;
  k.scenario = 3;
  REQUIRE(k.run());
  CHECK(k.wake_result == 1);
  CHECK(k.child_after == 1);
  CHECK(k.unwind == 2);
}
TEST_CASE("EE ExitDeleteThread reaps only after native frames have unwound") {
  Kernel k;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    struct Unwind {
      Kernel &kernel;
      ReEmotionEeContextV1 &cpu;
      ~Unwind() {
        CHECK(kernel.hle.origin == &cpu);
        CHECK(cpu.layout_id == REEMOTION_EE_CONTEXT_LAYOUT);
        ++kernel.unwind;
      }
    } unwind{k, c};
    if (c.pc == 0x1040) {
      CHECK(c.lifecycle_generation > k.wake_result);
      k.wake_result = c.lifecycle_generation;
      c.gpr[2] = (ReEmotionB128(0x1122334455667788) << 64) | 0xaabbccdd;
      c.gpr[3] = 0x24;
      const auto before = c;
      ReEmotionServiceReplyV1 reply{};
      const auto action = reemotion_ee_syscall_v2(&k.hle, &c, 0, &reply);
      CHECK(action == REEMOTION_HLE_TERMINATED);
      CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
      CHECK(reply.payload == 0);
      CHECK_FALSE(k.hle.terminated);
      CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
      ++k.child_after;
      return action;
    }
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
    for (unsigned i = 0; i < 8; ++i) {
      REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
      const auto id = unsigned(c.gpr[2]);
      CHECK(id == 2);
      REQUIRE(k.call(c, 0x22, {id, i}) == 0);
      CHECK(unsigned(c.gpr[2]) == id);
      CHECK(k.child_after == i + 1);
      CHECK(k.unwind == i + 1);
      CHECK(k.hle.origin == &c);
      REQUIRE(k.call(c, 0x30, {id, 0xffffffff}) == 0);
      CHECK(std::uint64_t(c.gpr[2]) == 0);
      for (unsigned selector : {0x21u, 0x22u, 0x33u}) {
        REQUIRE(k.call(c, selector, {id, 0}) == 0);
        CHECK(std::int32_t(c.gpr[2]) == -1);
      }
    }
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
  CHECK(k.threads->stats().starts == 8);
  CHECK(k.unwind == 9);
  CHECK(k.hle.origin == &k.root);
}
TEST_CASE("EE root ExitDeleteThread leaves ready children alive") {
  Kernel k;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1040) {
      CHECK(k.hle.origin == &c);
      REQUIRE(k.call(c, 0x30, {1, 0xffffffff}) == 0);
      CHECK(c.gpr[2] == 0);
      REQUIRE(k.call(c, 0x2f) == 0);
      CHECK(c.gpr[2] == 2);
      ++k.child_after;
      return k.call(c, 4, {0});
    }
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
    REQUIRE(k.call(c, 0x22, {unsigned(c.gpr[2]), 0}) == 0);
    CHECK(k.child_after == 0);
    return k.call(c, 0x24);
  };
  REQUIRE(k.run(body));
  CHECK(k.child_after == 1);
  CHECK(k.hle.terminated);
  CHECK(k.hle.origin == &k.root);
}
TEST_CASE(
    "EE TerminateThread unwinds another fiber before restart or deletion") {
  for (unsigned scenario = 0; scenario < 9; ++scenario) {
    for (bool direct : {false, true}) {
      CAPTURE(scenario);
      CAPTURE(direct);
      Kernel k;
      k.scenario = scenario;
      k.child_after = direct;
      auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
        auto &k = *static_cast<Kernel *>(opaque);
        struct Unwind {
          Kernel &k;
          ReEmotionEeContextV1 &cpu;
          ~Unwind() {
            CHECK(k.hle.origin == &cpu);
            CHECK(cpu.layout_id == REEMOTION_EE_CONTEXT_LAYOUT);
            ++k.unwind;
          }
        } unwind{k, c};
        if (c.pc == 0x1040) {
          REQUIRE(((k.scenario != 5 && k.scenario != 8) || c.gpr[4] == 2));
          CHECK(c.lifecycle_generation > k.wake_result);
          k.wake_result = c.lifecycle_generation;
          if (c.gpr[4] == 2)
            return k.call(c, 0x23);
          const auto before = ReEmotionB128(0x1122334455667788) << 64;
          c.gpr[2] = before | 0x76543210;
          unsigned action;
          const bool semaphore =
              k.scenario == 1 || k.scenario == 4 || k.scenario == 7;
          if (k.child_after) {
            ReEmotionServiceReplyV1 reply{};
            action =
                k.scenario == 2 ? reemotion_hle_change_thread_priority_v1(
                                      &k.hle, c.context_id,
                                      c.lifecycle_generation, 2, 64, &reply)
                : semaphore
                    ? reemotion_hle_wait_sema_v1(&k.hle, c.context_id,
                                                 c.lifecycle_generation, k.sema,
                                                 &reply)
                    : reemotion_hle_sleep_thread_v1(
                          &k.hle, c.context_id, c.lifecycle_generation, &reply);
            CHECK(reply.progress == unsigned(k.scenario == 2));
          } else
            action = k.scenario == 2 ? k.call(c, 0x29, {2, 64})
                     : semaphore     ? k.call(c, 0x44, {unsigned(k.sema)})
                                     : k.call(c, 0x32);
          CHECK(action == REEMOTION_HLE_HOST_FAILURE);
          if (k.scenario != 2)
            CHECK(c.gpr[2] == (before | 0x76543210));
          CHECK_FALSE(k.hle.terminated);
          ++k.blocked_return;
          return action; // The execution callback unwinds, never resumes guest.
        }
        REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
        REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
        REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
        k.sema = c.gpr[2];
        REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
        const auto id = unsigned(c.gpr[2]);
        for (auto invalid : {0u, 1u, id, 3u, 257u}) {
          REQUIRE(k.call(c, 0x25, {invalid}) == 0);
          CHECK(std::int32_t(c.gpr[2]) == -1);
        }
        if (k.scenario == 5 || k.scenario == 8)
          REQUIRE(k.call(c, 0x29, {1, 0}) == 0);
        REQUIRE(k.call(c, 0x22, {id, 1}) == 0);
        if (k.scenario >= 6)
          REQUIRE(k.call(c, 0x37, {id}) == 0);
        CHECK(k.unwind == 0);
        if (k.scenario == 3 || k.scenario == 4) {
          REQUIRE(k.call(c, 0x29, {1, 0}) == 0);
          REQUIRE(k.call(c, k.scenario == 3 ? 0x33 : 0x42,
                         {k.scenario == 3 ? id : unsigned(k.sema)}) == 0);
        }
        const auto status = k.cop0.status;
        k.cop0.status &= ~0x10001u;
        // Housekeeping must work even while guest dispatch is disabled.
        c.gpr[3] = 0x25;
        c.gpr[4] = id;
        c.gpr[2] = (ReEmotionB128(0xaabbccddeeff0011) << 64) | 99;
        auto expected = c;
        expected.gpr[2] = (c.gpr[2] & (~ReEmotionB128(0) << 64)) | id;
        ReEmotionServiceReplyV1 reply{};
        REQUIRE(reemotion_ee_syscall_v2(&k.hle, &c, 0, &reply) == 0);
        CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
        CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
        CHECK(k.cop0.status == (status & ~0x10001u));
        CHECK(k.unwind == (k.scenario == 5 || k.scenario == 8 ? 0 : 1));
        CHECK(k.blocked_return == (k.scenario == 5 || k.scenario == 8 ? 0 : 1));
        CHECK(k.hle.origin == &c);
        k.cop0.status = status;
        REQUIRE(k.call(c, 0x30, {id, 0x3300}) == 0);
        CHECK(c.gpr[2] == ((ReEmotionB128(0xaabbccddeeff0011) << 64) | 16));
        for (unsigned offset : {36u, 40u, 44u}) {
          std::uint32_t field;
          std::memcpy(&field, k.ram.data() + 0x3300 + offset, 4);
          CHECK(field == 0);
        }
        REQUIRE(k.call(c, 0x47, {unsigned(k.sema), 0x3400}) == 0);
        std::uint32_t waiters;
        std::memcpy(&waiters, k.ram.data() + 0x340c, 4);
        CHECK(waiters == 0);
        REQUIRE(k.call(c, 0x42, {unsigned(k.sema)}) == 0);
        REQUIRE(k.call(c, 0x45, {unsigned(k.sema)}) == 0);
        CHECK(unsigned(c.gpr[2]) == unsigned(k.sema));
        REQUIRE(k.call(c, 0x25, {id}) == 0);
        CHECK(std::int32_t(c.gpr[2]) == -1);
        REQUIRE(k.call(c, 0x22, {id, 2}) == 0);
        // Ready-target cases leave the root at priority0. Let the restarted
        // child run explicitly; termination must not have consumed its entry.
        REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
        CHECK(k.unwind == (k.scenario == 5 || k.scenario == 8 ? 1 : 2));
        REQUIRE(k.call(c, 0x21, {id}) == 0);
        CHECK(unsigned(c.gpr[2]) == id);
        return k.call(c, 4, {0});
      };
      auto result = k.run(body);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(k.unwind == (scenario == 5 || scenario == 8 ? 2 : 3));
      CHECK(k.threads->stats().starts == 2);
    }
  }
}
TEST_CASE(
    "EE forced release resumes retained waits without consuming signals") {
  for (unsigned scenario = 0; scenario < 4; ++scenario) {
    for (bool direct : {false, true}) {
      CAPTURE(scenario);
      CAPTURE(direct);
      Kernel k;
      k.scenario = scenario;
      k.child_after = direct;
      auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
        auto &k = *static_cast<Kernel *>(opaque);
        const bool semaphore = k.scenario & 1;
        const bool interrupt = k.scenario & 2;
        if (c.pc == 0x1040) {
          volatile unsigned retained = 0xcafebabe;
          const auto high = ReEmotionB128(0x1122334455667788) << 64;
          c.gpr[2] = high | 99;
          c.gpr[16] = high | 0x87654321;
          c.control_flags = 3;
          c.branch_pc = 0x1040;
          c.captured_target = c.after_delay_pc = 0x1050;
          if (k.child_after) {
            ReEmotionServiceReplyV1 reply{};
            const auto action =
                semaphore
                    ? reemotion_hle_wait_sema_v1(&k.hle, c.context_id,
                                                 c.lifecycle_generation, k.sema,
                                                 &reply)
                    : reemotion_hle_sleep_thread_v1(
                          &k.hle, c.context_id, c.lifecycle_generation, &reply);
            REQUIRE(action == 0);
            CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
            CHECK(reply.payload == 1);
            CHECK(reply.result_lo == UINT64_MAX);
            CHECK(c.gpr[2] == (high | 99));
          } else {
            REQUIRE(k.call(c, semaphore ? 0x44 : 0x32, {unsigned(k.sema)}) ==
                    0);
            CHECK(c.gpr[2] == (high | UINT64_MAX));
          }
          CHECK(retained == 0xcafebabe);
          CHECK(c.gpr[16] == (high | 0x87654321));
          CHECK(c.control_flags == 3);
          CHECK(c.branch_pc == 0x1040);
          CHECK(c.captured_target == 0x1050);
          CHECK(c.after_delay_pc == 0x1050);
          c.control_flags = c.branch_pc = c.after_delay_pc = 0;
          c.captured_target = 0;
          ++k.blocked_return;
          if (semaphore) {
            // Posted wakeups belong to SleepThread, not to a semaphore wait.
            for (unsigned i = 0; i < 2; ++i) {
              REQUIRE(k.call(c, 0x32) == 0);
              CHECK(std::uint32_t(c.gpr[2]) == 2);
            }
          }
          return k.call(c, 0x23);
        }
        REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
        REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
        REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
        k.sema = c.gpr[2];
        REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
        const auto id = unsigned(c.gpr[2]);
        const auto selector = interrupt ? unsigned(-0x2e) : 0x2d;
        for (auto invalid : {0u, 1u, id, 3u, 257u}) {
          REQUIRE(k.call(c, selector, {invalid}) == 0);
          CHECK(std::int32_t(c.gpr[2]) == -1);
        }
        REQUIRE(k.call(c, 0x22, {id, 0}) == 0);
        CHECK(k.blocked_return == 0);
        if (semaphore) {
          REQUIRE(k.call(c, 0x33, {id}) == 0);
          REQUIRE(k.call(c, 0x33, {id}) == 0);
        }
        c.gpr[2] = ReEmotionB128(0x12345678) << 64;
        REQUIRE(k.call(c, selector, {id}) == 0);
        CHECK(c.gpr[2] == ((ReEmotionB128(0x12345678) << 64) | id));
        CHECK(k.blocked_return == (interrupt ? 0u : 1u));
        if (interrupt) {
          REQUIRE(k.call(c, 0x30, {id, 0x3300}) == 0);
          CHECK(std::uint32_t(c.gpr[2]) == 2);
          REQUIRE(k.call(c, selector, {id}) == 0);
          CHECK(std::int32_t(c.gpr[2]) == -1);
          REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
        }
        CHECK(k.blocked_return == 1);
        REQUIRE(k.call(c, selector, {id}) == 0);
        CHECK(std::int32_t(c.gpr[2]) == -1);
        REQUIRE(k.call(c, 0x47, {unsigned(k.sema), 0x3400}) == 0);
        std::uint32_t waiters;
        std::memcpy(&waiters, k.ram.data() + 0x340c, 4);
        CHECK(waiters == 0);
        REQUIRE(k.call(c, 0x42, {unsigned(k.sema)}) == 0);
        REQUIRE(k.call(c, 0x45, {unsigned(k.sema)}) == 0);
        CHECK(std::uint32_t(c.gpr[2]) == unsigned(k.sema));
        REQUIRE(k.call(c, 0x45, {unsigned(k.sema)}) == 0);
        CHECK(std::int32_t(c.gpr[2]) == -1);
        REQUIRE(k.call(c, 0x21, {id}) == 0);
        return k.call(c, 4, {0});
      };
      auto result = k.run(body);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(k.threads->stats().waits == 1);
      CHECK(k.threads->stats().wakes == 1);
    }
  }
}
TEST_CASE(
    "EE suspension is independent of wait completion and retained frames") {
  for (unsigned scenario = 0; scenario < 8; ++scenario) {
    for (bool direct : {false, true}) {
      CAPTURE(scenario);
      CAPTURE(direct);
      Kernel k;
      k.scenario = scenario;
      k.child_after = direct;
      auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
        auto &k = *static_cast<Kernel *>(opaque);
        const bool semaphore = k.scenario == 2 || k.scenario == 4 ||
                               k.scenario == 6 || k.scenario == 7;
        if (c.pc == 0x1040) {
          volatile unsigned retained = 0xcafebabe;
          const auto high = ReEmotionB128(0xabcdef0123456789) << 64;
          c.gpr[2] = high | 99;
          if (k.scenario) {
            std::uint64_t result;
            if (k.child_after) {
              ReEmotionServiceReplyV1 reply{};
              const auto action =
                  semaphore
                      ? reemotion_hle_wait_sema_v1(&k.hle, c.context_id,
                                                   c.lifecycle_generation,
                                                   k.sema, &reply)
                      : reemotion_hle_sleep_thread_v1(&k.hle, c.context_id,
                                                      c.lifecycle_generation,
                                                      &reply);
              REQUIRE(action == 0);
              CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
              CHECK(reply.payload == 1);
              result = reply.result_lo;
              CHECK(c.gpr[2] == (high | 99));
            } else {
              REQUIRE(k.call(c, semaphore ? 0x44 : 0x32, {unsigned(k.sema)}) ==
                      0);
              result = std::uint64_t(c.gpr[2]);
              CHECK((c.gpr[2] >> 64) == (high >> 64));
            }
            CHECK(result == (k.scenario >= 5 ? UINT64_MAX
                             : semaphore     ? std::uint64_t(k.sema)
                                             : c.context_id));
            if (semaphore) {
              REQUIRE(k.call(c, 0x32) == 0);
              CHECK(std::uint32_t(c.gpr[2]) == 2);
            }
          }
          CHECK(retained == 0xcafebabe);
          ++k.blocked_return;
          return k.call(c, 0x23);
        }
        REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
        REQUIRE(k.call(c, 0x29, {1, k.scenario ? 64u : 0u}) == 0);
        REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
        k.sema = c.gpr[2];
        REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
        const auto id = unsigned(c.gpr[2]);
        const auto suspend = k.child_after ? unsigned(-0x38) : 0x37;
        const auto resume = k.child_after ? unsigned(-0x3a) : 0x39;
        for (auto selector : {suspend, resume})
          for (auto invalid : {0u, id, 3u, 257u}) {
            REQUIRE(k.call(c, selector, {invalid}) == 0);
            CHECK(std::int32_t(c.gpr[2]) == -1);
          }
        REQUIRE(k.call(c, 0x22, {id, 0}) == 0);
        REQUIRE(k.call(c, suspend, {id}) == 0);
        CHECK(std::uint32_t(c.gpr[2]) == id);
        REQUIRE(k.call(c, suspend, {id}) == 0);
        CHECK(std::int32_t(c.gpr[2]) == -1);
        REQUIRE(k.call(c, 0x30, {id, 0x3300}) == 0);
        CHECK(std::uint32_t(c.gpr[2]) == (k.scenario ? 12u : 8u));
        CHECK(k.ram[0x3324] == (k.scenario ? (semaphore ? 2 : 1) : 0));
        if (!k.scenario)
          REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
        if (semaphore)
          REQUIRE(k.call(c, 0x33, {id}) == 0);
        if (k.scenario == 3 || k.scenario == 4) {
          REQUIRE(k.call(c, resume, {id}) == 0);
          REQUIRE(k.call(c, 0x30, {id, 0}) == 0);
          CHECK(std::uint32_t(c.gpr[2]) == 4);
        }
        if (k.scenario) {
          const auto selector = k.scenario >= 5 && k.scenario <= 6 ? 0x2du
                                : k.scenario == 7                  ? 0x41u
                                : semaphore                        ? 0x42u
                                                                   : 0x33u;
          REQUIRE(
              k.call(c, selector,
                     {selector == 0x41 || selector == 0x42 ? unsigned(k.sema)
                                                           : id}) == 0);
        }
        if (k.scenario != 3 && k.scenario != 4) {
          CHECK(k.blocked_return == 0);
          REQUIRE(k.call(c, 0x30, {id, 0}) == 0);
          CHECK(std::uint32_t(c.gpr[2]) == 8);
          REQUIRE(k.call(c, 0x29, {id, 40}) == 0);
          CHECK(k.blocked_return == 0);
          REQUIRE(k.call(c, resume, {id}) == 0);
          CHECK(k.blocked_return == (k.child_after ? 0u : 1u));
          if (k.child_after)
            REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
        }
        CHECK(k.blocked_return == 1);
        REQUIRE(k.call(c, resume, {id}) == 0);
        CHECK(std::int32_t(c.gpr[2]) == -1);
        REQUIRE(k.call(c, 0x21, {id}) == 0);
        if (k.scenario != 7) {
          REQUIRE(k.call(c, 0x42, {unsigned(k.sema)}) == 0);
          REQUIRE(k.call(c, 0x45, {unsigned(k.sema)}) == 0);
          CHECK(std::uint32_t(c.gpr[2]) == unsigned(k.sema));
        }
        return k.call(c, 4, {0});
      };
      auto result = k.run(body);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(k.threads->stats().starts == 1);
    }
  }
}
TEST_CASE("Raw EE self suspension retains its no-reschedule behavior") {
  for (bool interrupt : {false, true}) {
    Kernel k;
    k.scenario = interrupt;
    auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
      auto &k = *static_cast<Kernel *>(opaque);
      if (c.pc == 0x1040) {
        REQUIRE(k.call(c, k.scenario ? unsigned(-0x38) : 0x37, {2}) == 0);
        CHECK(c.gpr[2] == 2);
        REQUIRE(k.call(c, 0x30, {2, 0}) == 0);
        CHECK(c.gpr[2] == 8);
        for (auto selector : {0x39u, unsigned(-0x3a)}) {
          REQUIRE(k.call(c, selector, {2}) == 0);
          CHECK(std::int32_t(c.gpr[2]) == -1);
        }
        ++k.child_after;
        volatile unsigned retained = 0x13579bdf;
        REQUIRE(k.call(c, 0x29, {2, 64}) == 0);
        CHECK(retained == 0x13579bdf);
        ++k.blocked_return;
        return k.call(c, 0x23);
      }
      REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
      REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
      REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
      REQUIRE(k.call(c, 0x22, {2, 0}) == 0);
      CHECK(k.child_after == 1);
      CHECK(k.blocked_return == 0);
      REQUIRE(k.call(c, 0x30, {2, 0}) == 0);
      CHECK(c.gpr[2] == 8);
      REQUIRE(k.call(c, 0x39, {2}) == 0);
      REQUIRE(k.call(c, 0x2b, {64}) == 0);
      CHECK(k.blocked_return == 1);
      return k.call(c, 4, {0});
    };
    REQUIRE(k.run(body));
  }
}
TEST_CASE("EE status queries report retained metadata and live wait queues") {
  Kernel k;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    auto word = [&](unsigned address) {
      std::uint32_t value = 0;
      for (unsigned i = 0; i < 4; ++i)
        value |= std::uint32_t(k.ram[address + i]) << (i * 8);
      return value;
    };
    if (c.pc == 0x1040) {
      REQUIRE(k.call(c, 0x44, {unsigned(k.sema)}) == 0);
      REQUIRE(k.call(c, 0x32) == 0);
      return k.call(c, 0x23);
    }
    REQUIRE(k.call(c, 0x3c, {0x4321, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
    const auto high = ReEmotionB128(0xfedcba9876543210) << 64;
    c.gpr[2] = high | 99;
    REQUIRE(k.call(c, 0x30, {0, 0x3300}) == 0);
    CHECK(c.gpr[2] == (high | 1));
    constexpr std::uint32_t root[]{1,  0x1000, 0x4000, 0x2000, 0x4321, 0,
                                   64, 0,      0,      0,      0,      0};
    for (unsigned i = 0; i < 12; ++i)
      CHECK(word(0x3300 + i * 4) == root[i]);
    const std::uint32_t metadata[]{0x11223344, 0xaabbccdd};
    std::memcpy(k.ram.data() + 0x301c, metadata, sizeof(metadata));
    std::memcpy(k.ram.data() + 0x3110, metadata, sizeof(metadata));
    REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
    k.sema = c.gpr[2];
    REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
    k.child = c.gpr[2];
    REQUIRE(k.call(c, 0x30, {unsigned(k.child), 0x3300}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 16);
    constexpr std::uint32_t child[]{16,         0x1040, 0x8000, 0x1000,
                                    0x1234,     40,     40,     0x11223344,
                                    0xaabbccdd, 0,      0,      0};
    for (unsigned i = 0; i < 12; ++i)
      CHECK(word(0x3300 + i * 4) == child[i]);
    REQUIRE(k.call(c, 0x22, {unsigned(k.child), 0}) == 0);
    REQUIRE(k.call(c, unsigned(-0x31), {unsigned(k.child), 0x3300}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 4);
    CHECK(word(0x3324) == 2);
    CHECK(word(0x3328) == unsigned(k.sema));
    REQUIRE(k.call(c, unsigned(-0x48), {unsigned(k.sema), 0x3400}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == unsigned(k.sema));
    constexpr std::uint32_t sema[]{0, 1, 0, 1, 0x11223344, 0xaabbccdd};
    for (unsigned i = 0; i < 6; ++i)
      CHECK(word(0x3400 + i * 4) == sema[i]);
    REQUIRE(k.call(c, 0x42, {unsigned(k.sema)}) == 0);
    REQUIRE(k.call(c, 0x30, {unsigned(k.child), 0x3300}) == 0);
    CHECK(word(0x3300) == 4);
    CHECK(word(0x3324) == 1);
    CHECK(word(0x3328) == 0);
    REQUIRE(k.call(c, 0x33, {unsigned(k.child)}) == 0);
    REQUIRE(k.call(c, 0x30, {unsigned(k.child), 0x3300}) == 0);
    CHECK(word(0x3300) == 16);
    CHECK(word(0x3324) == 0);
    REQUIRE(k.call(c, 0x42, {unsigned(k.sema)}) == 0);
    REQUIRE(k.call(c, 0x47, {unsigned(k.sema), 0x3400}) == 0);
    CHECK(word(0x3400) == 1);
    CHECK(word(0x340c) == 0);
    // Queries never enqueue work, switch stacks or consume a posted signal.
    const auto switches = k.threads->stats().switches;
    REQUIRE(k.call(c, 0x30, {0, 0}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    REQUIRE(k.call(c, 0x47, {unsigned(k.sema), 0x3400}) == 0);
    CHECK(word(0x3400) == 1);
    CHECK(k.threads->stats().switches == switches);
    REQUIRE(k.call(c, 0x21, {unsigned(k.child)}) == 0);
    const auto saved = k.ram;
    for (auto id : {unsigned(k.child), 256u, UINT32_MAX}) {
      REQUIRE(k.call(c, 0x30, {id, 0xffffffff}) == 0);
      CHECK(std::int32_t(c.gpr[2]) == (id == UINT32_MAX ? -1 : 0));
    }
    REQUIRE(k.call(c, 0x41, {unsigned(k.sema)}) == 0);
    for (auto id : {0u, unsigned(k.sema), UINT32_MAX}) {
      REQUIRE(k.call(c, 0x47, {id, 0xffffffff}) == 0);
      CHECK(std::int32_t(c.gpr[2]) == -1);
    }
    CHECK(k.ram == saved);
    CHECK((c.gpr[2] >> 64) == (high >> 64));
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}
TEST_CASE("EE query records validate complete writable extents before commit") {
  Kernel k;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
    const auto sema = unsigned(c.gpr[2]);
    // Only the tail is protected: no preceding output word may be written.
    const ReEmotionProtectedRangeV0 protection{1, 0x332c, 0x3330};
    k.view.protected_ranges = &protection;
    k.view.protected_count = 1;
    for (unsigned selector : {0x30u, unsigned(-0x31), 0x47u, unsigned(-0x48)}) {
      const bool thread = selector == 0x30 || selector == unsigned(-0x31);
      const unsigned size = thread ? 48 : 24;
      for (auto output :
           {0x3301u, 0x02000000u - size + 4, 0x10000000u, 0x3330u - size}) {
        CAPTURE(selector);
        CAPTURE(output);
        const auto before = k.ram;
        const auto value = (ReEmotionB128(0x12345678) << 64) | 0x87654321;
        c.gpr[2] = value;
        CHECK(k.call(c, selector, {thread ? 1u : sema, output}) ==
              REEMOTION_HLE_GUEST_FAULT);
        CHECK(k.ram == before);
        CHECK(c.gpr[2] == value);
      }
    }
    k.view.protected_ranges = nullptr;
    k.view.protected_count = 0;
    // The same backing is writable through the declared KSEG0 alias.
    REQUIRE(k.call(c, 0x30, {1, 0x80003300}) == 0);
    CHECK(k.ram[0x3300] == 1);
    REQUIRE(k.call(c, 0x47, {sema, 0xa0003400}) == 0);
    CHECK(k.ram[0x3404] == 1);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}
TEST_CASE("EE StartThread permits dispatch without an AOT startup entry") {
  Kernel k;
  k.image.thread_entries.clear();
  REQUIRE(k.run());
  CHECK(k.threads->stats().starts == 1);
  CHECK(k.unwind == 2);
  CHECK(k.child_after == 1);
}
#ifdef REEMOTION_TEST_NATIVE_SERIAL
TEST_CASE("Fresh multithread homebrew uses native entries and agrees with raw "
          "interpretation") {
  const auto package = file("REEMOTION_TEST_THREADS_HOST_ELF");
  const auto expected_bytes = file("REEMOTION_TEST_THREADS_OUTPUT");
  std::string expected;
  for (auto b : expected_bytes) {
    if (b == std::byte{'\n'})
      expected += '\r';
    expected += static_cast<char>(b);
  }
  auto source = aot::parse_ps2_elf(file("REEMOTION_TEST_THREADS_ELF"));
  REQUIRE(source);
  auto canonical_module = ir::lift_elf(*source);
  REQUIRE(canonical_module);
  auto canonical = runtime::execute_serial_ir(*canonical_module, {1000000},
                                              interpreter::Cop1Access::enabled);
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  CHECK(canonical->output == expected);
  CHECK(canonical->exit_code == 0);
  std::uint64_t cost = canonical->clock.cost_units;
  for (auto engine :
       {runtime::SerialEngine::automatic, runtime::SerialEngine::interpreter}) {
    runtime::SerialOptions options;
    options.engine = engine;
    options.cop1 = interpreter::Cop1Access::enabled;
    auto result = runtime::execute_serial_package(package, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->exit_code == 0);
    CHECK(result->output == expected);
    CHECK(result->threads.starts == 19);
    CHECK(result->threads.switches > 8);
    CHECK(result->threads.waits > 0);
    CHECK(result->threads.wakes > 0);
    CHECK(result->used_interpreter ==
          (engine == runtime::SerialEngine::interpreter));
    CHECK((result->interpreted_retired > 0) == result->used_interpreter);
    if (cost)
      CHECK(result->clock.cost_units == cost);
    else
      cost = result->clock.cost_units;
  }
}

TEST_CASE(
    "Fresh interrupt homebrew returns to native EE with preserved registers") {
  const auto *path = std::getenv("REEMOTION_TEST_INTERRUPTS_HOST_ELF");
  REQUIRE(path);
  const auto directory = std::filesystem::path(path).parent_path();
  const auto expected_bytes = file("REEMOTION_TEST_INTERRUPTS_OUTPUT");
  std::string expected;
  for (auto b : expected_bytes)
    expected += static_cast<char>(b);
  auto source = aot::parse_ps2_elf(file("REEMOTION_TEST_INTERRUPTS_ELF"));
  REQUIRE(source);
  auto canonical_module = ir::lift_elf(*source);
  REQUIRE(canonical_module);
  auto canonical = runtime::execute_serial_ir(*canonical_module, {1000000});
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  CHECK(canonical->output == expected);
  CHECK(canonical->threads.interrupts == 3);
  CHECK(canonical->threads.handlers == 5);
  {
    const auto mode = "O3";
    auto package = support::file_io::read(
        directory / (std::string("interrupts.") + mode + ".host.elf"));
    REQUIRE(package);
    auto exports = runtime::default_hle_exports();
    exports.interrupt = nullptr;
    auto unbound = runtime::load_host_package(*package,
                                              {reemotion_mmio_read_v1,
                                               reemotion_mmio_write_v1,
                                               reemotion_ee_clock_v2},
                                              exports);
    REQUIRE_FALSE(unbound);
    CHECK(unbound.error().kind == runtime::LoadErrorKind::binding);
    CHECK(unbound.error().message.find("reemotion_ee_interrupt_v1") !=
          std::string::npos);
    for (auto engine : {runtime::SerialEngine::automatic,
                        runtime::SerialEngine::interpreter}) {
      runtime::SerialOptions options;
      options.engine = engine;
      options.clock.pace = false;
      options.interpreter.instruction_limit = 1000000;
      auto result = runtime::execute_serial_package(*package, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(result->exit_code == 0);
      CHECK(result->output == expected);
      CHECK(result->threads.interrupts == 3);
      CHECK(result->threads.handlers == 5);
      CHECK(result->used_interpreter ==
            (engine == runtime::SerialEngine::interpreter));
      std::ofstream output(
          directory /
              (std::string("interrupts.") + mode +
               (engine == runtime::SerialEngine::automatic ? ".auto"
                                                           : ".interpreter") +
               ".serial.txt"),
          std::ios::binary);
      REQUIRE(output);
      output << result->output;
    }
  }
}

TEST_CASE(
    "Fresh SIF DMA homebrew uses real native calls and an explicit peer") {
  const auto *path = std::getenv("REEMOTION_TEST_SIF_DMA_HOST_ELF");
  REQUIRE(path);
  const auto directory = std::filesystem::path(path).parent_path();
  const auto expected_bytes = file("REEMOTION_TEST_SIF_DMA_OUTPUT");
  std::string expected;
  for (auto b : expected_bytes)
    expected += static_cast<char>(b);
  struct Peer {
    unsigned calls{};
    static unsigned accept(void *opaque,
                           std::span<const runtime::SifTransfer> batch) {
      auto &p = *static_cast<Peer *>(opaque);
      ++p.calls;
      const auto payload = std::array<std::uint32_t, 8>{
          0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00,
          0x01234567, 0x89abcdef, 0x76543210, 0xfedcba98};
      REQUIRE(batch.size() == (p.calls < 3 ? 2 : 1));
      for (unsigned i = 0; i < batch.size(); ++i) {
        const auto &transfer = batch[i];
        CHECK(transfer.destination ==
              (p.calls == 3 ? 0x1800 : 0x1200 + i * 0x200));
        CHECK(transfer.size == (p.calls == 3 ? 16 : i ? 7 : 20));
        CHECK(transfer.attributes == (p.calls == 3 ? 2 : i ? 0x44 : 0));
        REQUIRE(transfer.bytes.size() == (p.calls < 3 && !i ? 32 : 16));
        for (unsigned j = 0; j < transfer.bytes.size(); ++j)
          CHECK(transfer.bytes[j] ==
                std::byte(payload[j / 4] >> (8 * (j % 4))));
      }
      return 0;
    }
  };
  auto source = aot::parse_ps2_elf(file("REEMOTION_TEST_SIF_DMA_ELF"));
  REQUIRE(source);
  auto canonical_module = ir::lift_elf(*source);
  REQUIRE(canonical_module);
  Peer canonical_peer;
  auto canonical = runtime::execute_serial_ir(
      *canonical_module, {1000000}, interpreter::Cop1Access::unknown,
      interpreter::Cop2Access::unknown,
      {&canonical_peer, Peer::accept, nullptr});
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  CHECK(canonical->output == expected);
  CHECK(canonical->exit_code == 0);
  CHECK(canonical_peer.calls == 3);
  std::uint64_t cost = canonical->clock.cost_units;
  {
    const auto *mode = "O3";
    auto package = support::file_io::read(
        directory / (std::string("sif.") + mode + ".host.elf"));
    REQUIRE(package);
    for (auto engine : {runtime::SerialEngine::automatic,
                        runtime::SerialEngine::interpreter}) {
      Peer peer;
      runtime::SerialOptions options;
      options.engine = engine;
      options.sif1 = {&peer, Peer::accept, nullptr};
      auto result = runtime::execute_serial_package(*package, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(result->exit_code == 0);
      CHECK(result->output == expected);
      CHECK(peer.calls == 3);
      CHECK(result->used_interpreter ==
            (engine == runtime::SerialEngine::interpreter));
      CHECK((result->interpreted_retired > 0) == result->used_interpreter);
      if (cost)
        CHECK(result->clock.cost_units == cost);
      else
        cost = result->clock.cost_units;
      const auto *name =
          engine == runtime::SerialEngine::automatic ? "auto" : "interpreter";
      REQUIRE(support::file_io::publish(
          directory / (std::string("sif.") + mode + "." + name + ".serial.txt"),
          std::as_bytes(
              std::span(result->output.data(), result->output.size()))));
    }
    runtime::SerialOptions options;
    options.engine = runtime::SerialEngine::automatic;
    auto unbound = runtime::execute_serial_package(*package, options);
    REQUIRE_FALSE(unbound);
    CHECK(unbound.error().message.find("reason 3") != std::string::npos);
  }
}
#endif

TEST_CASE(
    "EE SDK bootstrap validates automatic stack heap and coherent cache") {
  Kernel k;
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    constexpr auto top = REEMOTION_STUB_RAM_BYTES - 4096u;
    constexpr auto base = top - 0x20000u;
    CHECK(k.call(c, 0x64, {0}) == 0);
    CHECK(k.call(c, 0x7f) == 0);
    CHECK(c.gpr[2] == 0x2000000);
    CHECK(k.call(c, 0x3d, {0x10000, UINT32_MAX}) == 3);
    k.ram[0x3200] = 0xaa;
    CHECK(k.call(c, 0x3c, {0x4321, UINT32_MAX, UINT32_MAX, 0x3200, 0x1080}) ==
          3);
    CHECK(k.ram[0x3200] == 0xaa);
    k.image.regions.push_back({base, base, 16, 0, 0, 6, 16});
    CHECK(k.call(c, 0x3c, {0x4321, UINT32_MAX, 0x20000, 0x3200, 0x1080}) == 3);
    CHECK(k.ram[0x3200] == 0xaa);
    k.image.regions.clear();
    REQUIRE(k.call(c, 0x3c, {0x4321, UINT32_MAX, 0x20000, 0x3200, 0x1080}) ==
            0);
    CHECK(c.gpr[2] == top - 0x2a0);
    CHECK(k.ram[0x3200] == 0);
    CHECK(k.call(c, 0x3c, {0x4321, UINT32_MAX, 0x20000, 0x3200, 0x1080}) == 3);
    REQUIRE(k.call(c, 0x3d, {0x10000, UINT32_MAX}) == 0);
    CHECK(c.gpr[2] == base);
    CHECK(k.call(c, 0x3d, {0xfffffff0, 0x40}) == 3);
    CHECK(k.call(c, 0x3d, {0x10000000, 0x1000}) == 3);
    CHECK(k.call(c, 0x3d, {0x10000000, 0}) == 3);
    CHECK(k.call(c, 0x3d, {top, UINT32_MAX}) == 3);
    CHECK(k.call(c, 0x3d, {0x10001, 0x100}) == 0);
    CHECK(k.call(c, 0x3d, {0x10000, UINT32_MAX}) == 0);
    REQUIRE(k.call(c, 0x3e) == 0);
    CHECK(c.gpr[2] == base);
    REQUIRE(k.call(c, 0x3d, {0x10000, 0x1000}) == 0);
    REQUIRE(k.call(c, 0x3e) == 0);
    CHECK(c.gpr[2] == 0x11000);
    REQUIRE(k.call(c, 0x7f) == 0);
    CHECK(c.gpr[2] == 0x2000000);
    for (unsigned mode = 0; mode < 4; ++mode) {
      c.gpr[2] = (ReEmotionB128(0xabcdef) << 64) | 0x12345678;
      REQUIRE(k.call(c, 0x64, {mode}) == 0);
      CHECK(c.gpr[2] == ((ReEmotionB128(0xabcdef) << 64) | 0x12345678));
    }
    CHECK(k.call(c, 0x64, {4}) == 3);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE(
    "EE OSD settings round trip without CPU results or partial failures") {
  Kernel k;
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    const ReEmotionB128 original_v0 = (ReEmotionB128(0xabcdef) << 64) | 123;
    c.gpr[2] = original_v0;
    REQUIRE(k.call(c, 0x4b, {0x3300}) == 0);
    const std::uint8_t initial[]{0x10, 0x20, 0x01, 0x00};
    CHECK(std::memcmp(k.ram.data() + 0x3300, initial, 4) == 0);
    CHECK(c.gpr[2] == original_v0);
    const std::uint8_t changed[]{0x1d, 0x20, 0xe2, 0xff};
    std::memcpy(k.ram.data() + 0x3300, changed, 4);
    REQUIRE(k.call(c, 0x4a, {0xa0003300}) == 0);
    CHECK(c.gpr[2] == original_v0);
    CHECK(k.call(c, 0x4a, {0x3301}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.call(c, 0x4a, {0x10000000}) == REEMOTION_HLE_GUEST_FAULT);
    k.ram[0x3400] = 0xa5;
    CHECK(k.call(c, 0x4b, {0x3401}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.ram[0x3400] == 0xa5);
    const ReEmotionProtectedRangeV0 protection{1, 0x3400, 0x3404};
    k.view.protected_ranges = &protection;
    k.view.protected_count = 1;
    CHECK(k.call(c, 0x4b, {0x3400}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.ram[0x3400] == 0xa5);
    k.view.protected_count = 0;
    k.view.protected_ranges = nullptr;
    REQUIRE(k.call(c, 0x4b, {0x80003400}) == 0);
    CHECK(std::memcmp(k.ram.data() + 0x3400, changed, 4) == 0);
    CHECK(c.gpr[2] == original_v0);
    // The direct ABI uses the same state and validates identity before effects.
    ReEmotionServiceReplyV1 reply{};
    CHECK(reemotion_hle_set_osd_config_param_v1(
              &k.hle, c.context_id + 1, c.lifecycle_generation, 0x3300,
              &reply) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(reply.progress == REEMOTION_HLE_NOT_STARTED);
    CHECK(reemotion_hle_get_osd_config_param_v1(&k.hle, c.context_id,
                                                c.lifecycle_generation, 0x3400,
                                                &reply) == 0);
    CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
    CHECK(reply.payload == 0);
    CHECK(std::memcmp(k.ram.data() + 0x3400, changed, 4) == 0);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE("EE kernel hooks execute copied bytes and respect direct exports") {
  Kernel k;
  // The SDK kCopy word loop is independent of the hook implementation.
  const std::uint32_t copy[]{0x24c20003, 0x2c420007, 0x1440000f, 0,
                             0x18c0000d, 0,          0x24c2ffff, 0x00021082,
                             0x24420001, 0x00021080, 0x00a21021, 0,
                             0x8ca30000, 0x24a50004, 0xac830000, 0x24840004,
                             0x14a2fffb, 0,          0x03e00008, 0x00001025};
  k.image.dependencies.push_back({0x1100, sizeof(copy), 0});
  std::memcpy(k.ram.data() + 0x1100, copy, sizeof(copy));
  const std::uint32_t query[]{0x03e00008, 0x2402002a}; // JR; result42 in slot.
  std::memcpy(k.ram.data() + 0x40000, query, sizeof(query));
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    CHECK(k.call(c, 0x74, {0x100, 0x1100}) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(k.call(c, 0x74, {0x5a, 0x1101}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.call(c, 0x74, {0x5b, 0x40000}) == REEMOTION_HLE_GUEST_FAULT);
    REQUIRE(k.call(c, 0x74, {0x5a, 0x1100}) == 0);
    // Reject overlapping physical aliases and protected destinations before
    // the helper can perform its first store or authorize a fetch range.
    const auto untouched = k.ram;
    CHECK(k.call(c, 0x5a, {0x80040000, 0x40000, 8}) ==
          REEMOTION_HLE_UNSUPPORTED);
    CHECK(k.ram == untouched);
    CHECK(k.call(c, 0x5a, {0x80075000, 0x40000, 0x10004}) ==
          REEMOTION_HLE_UNSUPPORTED);
    CHECK(k.ram == untouched);
    const ReEmotionProtectedRangeV0 protection{1, 0x1000, 0x1100};
    k.view.protected_ranges = &protection;
    k.view.protected_count = 1;
    CHECK(k.call(c, 0x5a, {0x1000, 0x40000, 8}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.ram == untouched);
    k.view.protected_ranges = nullptr;
    k.view.protected_count = 0;
    REQUIRE(k.call(c, 0x5a, {0x80075000, 0x40000, 8}) == 0);
    CHECK(std::memcmp(k.ram.data() + 0x75000, k.ram.data() + 0x40000, 8) == 0);
    REQUIRE(k.call(c, 0x74, {0x5b, 0x80075000}) == 0);
    c.gpr[2] = ReEmotionB128(0xaabbccdd) << 64;
    const auto before_cost = k.machine.ee_cost_fp8;
    REQUIRE(k.call(c, 0x5b, {0x55}) == 0);
    CHECK(c.gpr[2] == ((ReEmotionB128(0xaabbccdd) << 64) | 42));
    CHECK(k.machine.ee_cost_fp8 == before_cost);
    // A specialized service must honor the same hook, not call its old body.
    REQUIRE(k.call(c, 0x74, {0x7f, 0x80075000}) == 0);
    ReEmotionServiceReplyV1 reply{};
    CHECK(reemotion_hle_get_memory_size_v1(
              &k.hle, c.context_id, c.lifecycle_generation, &reply) == 0);
    CHECK(reply.payload == 1);
    CHECK(reply.result_lo == 42);
    CHECK_FALSE(k.hle.terminated);
    // Fetch current bytes on every invocation, including already registered
    // code.
    const std::uint32_t changed = 0x2402ffff;
    std::memcpy(k.ram.data() + 0x75004, &changed, 4);
    CHECK(k.call(c, 0x7f) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
    REQUIRE(k.call(c, 0x74, {0x1a, 0x80075000}) == 0);
    CHECK(k.call(c, unsigned(-0x1a), {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
    CHECK(k.call(c, 0x74, {0x1a, 0}) == 0);
    CHECK(k.call(c, 0x74, {4, 0x1100}) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(k.call(c, 0x74, {0x23, 0x1100}) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(k.call(c, 0x74, {0x24, 0x1100}) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(k.call(c, 0x74, {0x7f, 0}) == 0);
    CHECK(k.call(c, 0x7f) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0x02000000);
    CHECK(k.call(c, 0x74, {0x5b, 0}) == 0);
    CHECK(k.call(c, 0x5b) == REEMOTION_HLE_UNSUPPORTED);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE(
    "EE syscall table is guest visible to scalar scans and direct patches") {
  Kernel k;
  // Independent bounded word search: return matching guest address or zero.
  const std::uint32_t find[]{0x8c820000, 0x10460007, 0,         0x24840004,
                             0x0085102b, 0x1440fffa, 0,         0x03e00008,
                             0x0000102d, 0x03e00008, 0x0080102d};
  const std::uint32_t answer[]{0x03e00008, 0x2402002a};
  std::memcpy(k.ram.data() + 0x1100, find, sizeof(find));
  std::memcpy(k.ram.data() + 0x1060, answer, sizeof(answer));
  k.image.dependencies.push_back({0x1100, sizeof(find), 0});
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x74, {0x83, 0x1100}) == 0);
    REQUIRE(k.call(c, 0x74, {0x5a, 0x1060}) == 0);
    REQUIRE(k.call(c, 0x83, {0x80000000, 0x80080000, 0x1100}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 0x8001020c);
    REQUIRE(k.call(c, 0x83, {0x80000000, 0x80080000, 0x1060}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 0x80010168);
    const std::uint32_t table = std::uint32_t(c.gpr[2]) - 0x168;
    CHECK(table == 0x80010000);
    // Direct guest patches affect the same table used by specialized exports.
    const std::uint32_t target = 0x1060, clear = 0;
    std::memcpy(k.ram.data() + 0x101fc, &target, 4);
    REQUIRE(k.call(c, 0x7f) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 42);
    std::memcpy(k.ram.data() + 0x101fc, &clear, 4);
    REQUIRE(k.call(c, 0x7f) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0x02000000);
    const std::uint32_t unadmitted = 0x40000;
    std::memcpy(k.ram.data() + 0x101fc, &unadmitted, 4);
    CHECK(k.call(c, 0x7f) == REEMOTION_HLE_GUEST_FAULT);
    std::memcpy(k.ram.data() + 0x101fc, &clear, 4);
    std::memcpy(k.ram.data() + 0x10010, &target, 4);
    CHECK(k.call(c, 4, {0}) == REEMOTION_HLE_UNSUPPORTED);
    CHECK_FALSE(k.hle.terminated);
    std::memcpy(k.ram.data() + 0x10010, &clear, 4);
    const ReEmotionProtectedRangeV0 protection{1, 0x1020c, 0x10210};
    k.view.protected_ranges = &protection;
    k.view.protected_count = 1;
    const auto before = k.ram;
    CHECK(k.call(c, 0x74, {0x83, 0}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.ram == before);
    k.view.protected_ranges = nullptr;
    k.view.protected_count = 0;
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE("EE syscall table never overwrites an installed image region") {
  Kernel k;
  k.image.regions.push_back({0x10000, 0x10000, 1024, 0, 0, 6, 4});
  k.ram[0x10000] = 0x5a;
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    CHECK(k.call(c, 0x74, {0x5a, 0x1060}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.ram[0x10000] == 0x5a);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE(
    "EE kernel hook failure retains prefix effects and never retries HLE") {
  Kernel k;
  const std::uint32_t helper[]{0xac850000,
                               0xffffffff}; // Store then unsupported.
  std::memcpy(k.ram.data() + 0x1060, helper, sizeof(helper));
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x74, {0x3d, 0x1060}) == 0);
    ReEmotionServiceReplyV1 reply{};
    CHECK(reemotion_hle_setup_heap_v1(
              &k.hle, c.context_id, c.lifecycle_generation, 0x40000, 0xdeadbeef,
              &reply) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
    const std::uint8_t expected[]{0xef, 0xbe, 0xad, 0xde};
    CHECK(std::memcmp(k.ram.data() + 0x40000, expected, 4) == 0);
    CHECK(c.pc == 0x1000);
    return REEMOTION_HLE_HOST_FAILURE;
  };
  auto outcome = k.run(body);
  REQUIRE_FALSE(outcome);
  CHECK(outcome.error().message.find("Kernel syscall helper did not return") !=
        std::string::npos);
}

TEST_CASE("EE non-leaf kernel hooks borrow explicit caller SP and GP") {
  Kernel k;
  // Code is executable, but this stack/data mapping is deliberately only RW.
  // Borrowing SP must never require execute permission on stack memory.
  k.image.mapping.stages[0].ranges = {
      {0x1000, 0x100, 0x1000, 1, 5, 0, UINT32_MAX},
      {0x5000, 0x1000, 0x5000, 1, 6, 0, UINT32_MAX},
      {0x40000, 0x1000, 0x40000, 1, 6, 0, UINT32_MAX}};
  runtime::MappingBinding mapping(k.image.mapping);
  k.view.mapping = &mapping.state;
  // Allocate a frame, call a second function, restore RA/SP and return its
  // result. The callee stores the received GP and uses the allocated frame.
  const std::uint32_t helper[]{
      0x27bdffe0, 0xafbf001c, 0x0c000428, 0, // JAL 0x10a0.
      0x8fbf001c, 0x27bd0020, 0x03e00008, 0,          0, 0, 0, 0, 0, 0, 0, 0,
      0xac9c0000, 0xafa50000, 0x8fa20000, 0x03e00008, 0};
  std::memcpy(k.ram.data() + 0x1060, helper, sizeof(helper));
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x74, {0x7f, 0x1060}) == 0);
    c.gpr[29] = 0x6000;
    c.gpr[28] = 0x87654321;
    c.gpr[31] = (ReEmotionB128(0xaabbccdd) << 64) | 0x12345678;
    c.gpr[2] = ReEmotionB128(0x11223344) << 64;
    const auto before = c;
    const auto cost = k.machine.ee_cost_fp8;
    REQUIRE(k.call(c, 0x7f, {0x40000, 0x89abcdef}) == 0);
    CHECK(c.gpr[2] ==
          ((ReEmotionB128(0x11223344) << 64) | UINT64_C(0xffffffff89abcdef)));
    CHECK(c.gpr[28] == before.gpr[28]);
    CHECK(c.gpr[29] == before.gpr[29]);
    CHECK(c.gpr[30] == before.gpr[30]);
    CHECK(c.gpr[31] == before.gpr[31]);
    CHECK(c.pc == before.pc);
    CHECK(k.machine.ee_cost_fp8 == cost);
    std::uint32_t actual;
    std::memcpy(&actual, k.ram.data() + 0x40000, 4);
    CHECK(actual == 0x87654321);
    std::memcpy(&actual, k.ram.data() + 0x5fe0, 4);
    CHECK(actual == 0x89abcdef);
    const auto untouched = k.ram;
    for (auto sp : {UINT64_C(0x100006000), UINT64_C(0x6001)}) {
      c.gpr[29] = sp;
      CHECK(k.call(c, 0x7f, {0x40000, 0}) == REEMOTION_HLE_GUEST_FAULT);
      CHECK(k.ram == untouched);
    }
    c.gpr[29] = 0x6000;
    const ReEmotionProtectedRangeV0 protected_stack{1, 0x5ff0, 0x6000};
    k.view.protected_ranges = &protected_stack;
    k.view.protected_count = 1;
    CHECK(k.call(c, 0x7f, {0x40000, 0}) == REEMOTION_HLE_GUEST_FAULT);
    CHECK(k.ram == untouched);
    k.view.protected_ranges = nullptr;
    k.view.protected_count = 0;
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE("EE kernel hook cannot return with an unbalanced borrowed stack") {
  Kernel k;
  const std::uint32_t helper[]{0xac850000, 0x03e00008, 0x27bdfff0};
  std::memcpy(k.ram.data() + 0x1060, helper, sizeof(helper));
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x74, {0x7f, 0x1060}) == 0);
    c.gpr[29] = 0x6000;
    c.gpr[3] = 0x7f;
    c.gpr[4] = 0x40000;
    c.gpr[5] = 0x12345678;
    ReEmotionServiceReplyV1 reply{};
    CHECK(reemotion_ee_syscall_v2(&k.hle, &c, 0, &reply) ==
          REEMOTION_HLE_HOST_FAILURE);
    CHECK(reply.progress == REEMOTION_HLE_COMPLETED);
    CHECK(c.gpr[29] == 0x6000);
    std::uint32_t actual;
    std::memcpy(&actual, k.ram.data() + 0x40000, 4);
    CHECK(actual == 0x12345678);
    return REEMOTION_HLE_HOST_FAILURE;
  };
  auto outcome = k.run(body);
  REQUIRE_FALSE(outcome);
  CHECK(outcome.error().message.find("Kernel syscall helper did not return") !=
        std::string::npos);
}

TEST_CASE("EE interrupt Alarm hooks use their own installed table entries") {
  Kernel k;
  const std::uint32_t helper[]{0x03e00008, 0x240200fc, 0x03e00008, 0x240200fd,
                               0x03e00008, 0x240200fe, 0x03e00008, 0x240200ff};
  std::memcpy(k.ram.data() + 0x1060, helper, sizeof(helper));
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    for (unsigned i = 0; i < 4; ++i)
      REQUIRE(k.call(c, 0x74, {0xfc + i, 0x1060 + i * 8}) == 0);
    const unsigned selectors[]{0xfc, unsigned(-0xfd), 0xfe, unsigned(-0xff)};
    for (unsigned i = 0; i < 4; ++i) {
      CHECK(k.threads->has_syscall_override(selectors[i]));
      REQUIRE(k.call(c, selectors[i]) == 0);
      CHECK(c.gpr[2] == 0xfc + i);
    }
    // Legacy BIOS alarm calls are different entries, not aliases of this patch.
    for (auto code : {0x18u, 0x19u, unsigned(-0x1e), unsigned(-0x1f)})
      CHECK(k.call(c, code) == REEMOTION_HLE_UNSUPPORTED);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE("EE INTC registration preserves order arguments and GP") {
  runtime::detail::EeIntcHandlers handlers;
  const auto tail = handlers.add(11, 0x1000, UINT32_MAX, 42, 0x12345678);
  const auto head = handlers.add(11, 0x1040, 0, 43, 0x87654321);
  const auto middle = handlers.add(11, 0x1080, tail, 44, 0xabcdef00);
  REQUIRE(tail > 0);
  REQUIRE(head > 0);
  REQUIRE(middle > 0);
  auto list = handlers.snapshot(11);
  REQUIRE(list.size() == 3);
  CHECK(list[0].id == unsigned(head));
  CHECK(list[1].id == unsigned(middle));
  CHECK(list[2].id == unsigned(tail));
  CHECK(list[1].address == 0x1080);
  CHECK(list[1].argument == 44);
  CHECK(list[1].gp == 0xabcdef00);
  CHECK(handlers.add(10, 0x1000, tail, 0, 0) == -1);
  CHECK(handlers.add(15, 0x1000, 0, 0, 0) == -1);
  CHECK(handlers.add(11, 0x1001, 0, 0, 0) == -1);
  CHECK(handlers.remove(10, tail) == -1);
  CHECK(handlers.remove(11, 0) == -1);
  CHECK(handlers.snapshot(11).size() == 3);
  CHECK(handlers.remove(11, middle) == 2);
  CHECK(handlers.remove(11, middle) == -1);
  CHECK(handlers.add(10, 0x1080, UINT32_MAX, 0, 0) == middle);
  for (unsigned i = 0; i < 125; ++i)
    REQUIRE(handlers.add(2, 0x1000, UINT32_MAX, i, 0) > 0);
  CHECK(handlers.add(11, 0x1000, 0, 0, 0) == -1);
  CHECK(handlers.snapshot(11).size() == 2);
  CHECK(handlers.snapshot(2).size() == 125);
  CHECK(handlers.snapshot(15).empty());
}

namespace {
struct IntcDevice {
  runtime::EeDevices device;
  unsigned read_status{}, write_status{}, reads{}, writes{};
  explicit IntcDevice(ReEmotionMemoryViewV1 &view) : device(view) {}
};
thread_local IntcDevice *intc_device;
const runtime::MemoryExports intc_exports{
    +[](ReEmotionMemoryViewV1 *, std::uint64_t address, std::uint32_t width,
        ReEmotionB128 *out) -> unsigned {
      ++intc_device->reads;
      return intc_device->read_status
                 ? intc_device->read_status
                 : intc_device->device.read(address, width, *out);
    },
    +[](ReEmotionMemoryViewV1 *, std::uint64_t address, std::uint32_t width,
        std::uint64_t lo, std::uint64_t hi) -> unsigned {
      ++intc_device->writes;
      return intc_device->write_status
                 ? intc_device->write_status
                 : intc_device->device.write(address, width, lo, hi);
    }};
} // namespace
TEST_CASE(
    "EE interrupt delivery uses one owner snapshot or custom provider reads") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  struct Source {
    unsigned calls{};
    bool fail{};
  } source;
  k.hle.time_sync_owner = &source;
  k.hle.read_interrupt_sources = [](void *p, unsigned &intc, unsigned &dma) {
    auto &s = *static_cast<Source *>(p);
    ++s.calls;
    intc = dma = 0;
    return !s.fail;
  };
  auto result = k.run([](void *p, ReEmotionEeContextV1 &c) {
    auto &k = *static_cast<Kernel *>(p);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    auto &s = *static_cast<Source *>(k.hle.time_sync_owner);
    const auto reads = intc_device->reads;
    CHECK(k.threads->dispatch_interrupts(c) == 0);
    CHECK(s.calls == 1);
    CHECK(intc_device->reads == reads);
    s.fail = true;
    CHECK(k.threads->dispatch_interrupts(c) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(s.calls == 2);
    CHECK(intc_device->reads == reads);
    k.hle.read_interrupt_sources = nullptr;
    CHECK(k.threads->dispatch_interrupts(c) == 0);
    CHECK(s.calls == 2);
    CHECK(intc_device->reads == reads + 3);
    return k.call(c, 4, {0});
  });
  REQUIRE(result);
  intc_device = nullptr;
}

TEST_CASE(
    "EE product interrupt poll retains live CPU masks and due boundaries") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  unsigned snapshots{};
  k.hle.time_sync_owner = &snapshots;
  k.hle.read_interrupt_sources = [](void *p, unsigned &intc, unsigned &dma) {
    ++*static_cast<unsigned *>(p);
    intc = dma = 0;
    return true;
  };
  auto clock = runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE((*clock)->bind(k.machine));
  auto result = k.run([](void *p, ReEmotionEeContextV1 &c) {
    auto &k = *static_cast<Kernel *>(p);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    auto &calls = *static_cast<unsigned *>(k.hle.time_sync_owner);
    REQUIRE(k.machine.ee_cost_fp8 < k.machine.ee_next_boundary_fp8);
    CHECK(reemotion_ee_interrupt_v1(&k.machine, &c) == 0);
    CHECK(calls == 0);
    k.machine.ee_interrupt_pending = 0x400;
    CHECK(reemotion_ee_interrupt_v1(&k.machine, &c) == 0); // CPU mask disabled.
    CHECK(calls == 0);
    k.cop0.status |= 0x400;
    CHECK(reemotion_ee_interrupt_v1(&k.machine, &c) == 0);
    CHECK(calls == 1);
    k.machine.ee_interrupt_pending = 0;
    k.machine.ee_next_boundary_fp8 = k.machine.ee_cost_fp8;
    CHECK(reemotion_ee_interrupt_v1(&k.machine, &c) ==
          0); // Due, despite hint0.
    CHECK(calls == 2);
    k.machine.ee_next_boundary_fp8 = UINT64_MAX;
    return k.call(c, 4, {0});
  });
  REQUIRE(result);
  intc_device = nullptr;
}

TEST_CASE(
    "Installed kernel Timer3 delivery never acknowledges an unhandled alarm") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  k.hle.events = &device.device;
  k.cop0.status |= 0x400;
  const std::uint32_t hook[]{0x03e00008, 0};
  std::memcpy(k.ram.data() + 0x1060, hook, sizeof(hook));
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x74, {0x12c, 0x1060}) == 0);
    REQUIRE(intc_device->device.write(0x10001820, 4, 1) == 0);
    REQUIRE(intc_device->device.write(0x10001810, 4, 0x183) == 0);
    REQUIRE(intc_device->device.advance(149947));
    ReEmotionB128 pending{}, mode{};
    REQUIRE(intc_device->device.read(0x1000f000, 4, pending) == 0);
    REQUIRE((pending & (1u << 12)) != 0);
    const auto before = c;
    CHECK(k.threads->dispatch_interrupts(c) == REEMOTION_HLE_UNSUPPORTED);
    ReEmotionB128 after{};
    CHECK(intc_device->device.read(0x1000f000, 4, after) == 0);
    CHECK(after == pending);
    CHECK(intc_device->device.read(0x10001810, 4, mode) == 0);
    CHECK((mode & 0x400) != 0);
    CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
    CHECK(k.threads->stats().handlers == 0);
    return REEMOTION_HLE_UNSUPPORTED;
  };
  auto result = k.run(body);
  REQUIRE_FALSE(result);
  CHECK(result.error().message.find("Installed kernel Timer3 dispatcher") !=
        std::string::npos);
  intc_device = nullptr;
}
TEST_CASE(
    "Uploaded kernel control validates EPC and scoped resume atomically") {
  ReEmotionEeContextV1 cpu{};
  ReEmotionCop0StateV1 bank{};
  bank.layout_id = REEMOTION_COP0_LAYOUT;
  bank.status = REEMOTION_COP0_HLE_INITIAL_STATUS & ~0x1001bu;
  ReEmotionMachineV1 machine{};
  machine.cop0 = &bank;
  ReEmotionKernelDispatch dispatch{};
  cpu.pc = 0x76000;
  cpu.gpr[4] = 0x82000;
  REQUIRE(reemotion_kernel_control(&machine, &cpu, &dispatch, 0x01000043, 4,
                                   14) == 0);
  CHECK(dispatch.epc == 0x82000);
  CHECK(cpu.pc == 0x76004);
  bank.status |= 0x12;
  cpu.gpr[5] = ReEmotionB128(0xabcdef) << 64;
  REQUIRE(reemotion_kernel_control(&machine, &cpu, &dispatch, 0x0100003c, 5,
                                   14) == 0);
  CHECK(cpu.gpr[5] == ((ReEmotionB128(0xabcdef) << 64) | 0x82000));
  auto rejects = [&](unsigned opcode, unsigned reg = 0) {
    const auto before = cpu;
    const auto control = dispatch;
    const auto status = bank.status;
    CHECK(reemotion_kernel_control(&machine, &cpu, &dispatch, opcode, 4, reg) !=
          0);
    CHECK(std::memcmp(&before, &cpu, sizeof(cpu)) == 0);
    CHECK(std::memcmp(&control, &dispatch, sizeof(dispatch)) == 0);
    CHECK(bank.status == status);
  };
  cpu.gpr[4] = UINT64_C(0x100082000);
  rejects(0x01000043, 14);
  cpu.gpr[4] = 0x82001;
  rejects(0x01000043, 14);
  cpu.control_flags = 1;
  rejects(0x01000082);
  cpu.control_flags = 0;
  bank.status |= 4;
  rejects(0x01000082);
  bank.status &= ~4u;
  REQUIRE(reemotion_kernel_control(&machine, &cpu, &dispatch, 0x01000082, 0,
                                   0) == 0);
  CHECK(cpu.pc == 0x82000);
  CHECK((bank.status & 0x1e) == 0x10);
  CHECK(dispatch.phase == 1);
  CHECK(dispatch.epc_valid == 0);
  CHECK(reemotion_kernel_trampoline_opcode(1, 0x0100002b));
  CHECK_FALSE(reemotion_kernel_trampoline_opcode(2, 0x0100002b));
  CHECK_FALSE(reemotion_kernel_trampoline_opcode(1, 0x0100003c));
  CHECK_FALSE(reemotion_kernel_trampoline_opcode(1, 0x01000036)); // LW
  rejects(0x01000082);
  cpu.pc = 0x82010;
  cpu.gpr[3] = UINT64_C(0xfffffffffffffff8);
  const auto before = cpu;
  CHECK(reemotion_kernel_resume(&machine, &cpu, &dispatch, 0, 0x76100) == 3);
  CHECK(std::memcmp(&before, &cpu, sizeof(cpu)) == 0);
  dispatch.phase = 2;
  CHECK(reemotion_kernel_resume(&machine, &cpu, &dispatch, 1, 0x76100) == 3);
  CHECK(std::memcmp(&before, &cpu, sizeof(cpu)) == 0);
  REQUIRE(reemotion_kernel_resume(&machine, &cpu, &dispatch, 0, 0x76100) == 0);
  CHECK(cpu.pc == 0x76100);
  CHECK((bank.status & 0x1e) == 0x12);
  CHECK(dispatch.phase == 0);
  cpu.gpr[4] = bank.status & ~0x1bu;
  REQUIRE(reemotion_kernel_control(&machine, &cpu, &dispatch, 0x01000043, 4,
                                   12) == 0);
  CHECK((bank.status & 0x1e) == 0);
}
TEST_CASE(
    "Kernel Timer3 failures preserve committed bytes and interrupted CPU") {
  Kernel k;
  k.root.state_features = 7;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  k.hle.events = &device.device;
  k.cop0.status |= 0x400;
  const std::uint32_t kernel[]{0x24044000, 0x24050055, 0xac850000, 0xffffffff};
  const std::uint32_t resume[]{0x03e00008, 0};
  std::memcpy(k.ram.data() + 0x1060, kernel, sizeof(kernel));
  std::memcpy(k.ram.data() + 0x1080, resume, sizeof(resume));
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x74, {0x12c, 0x1060}) == 0);
    REQUIRE(k.call(c, 0x74, {8, 0x1080}) == 0);
    REQUIRE(intc_device->device.write(0x10001820, 4, 1) == 0);
    REQUIRE(intc_device->device.write(0x10001810, 4, 0x183) == 0);
    REQUIRE(intc_device->device.advance(149947));
    const auto before = c;
    const auto cost = k.machine.ee_cost_fp8;
    const auto status = k.cop0.status;
    CHECK(k.threads->dispatch_interrupts(c) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
    CHECK(k.ram[0x4000] == 0x55);
    CHECK(k.machine.ee_cost_fp8 == cost);
    CHECK(k.cop0.status == status);
    CHECK(k.threads->stats().handlers == 0);
    CHECK(k.threads->stats().interrupts == 1);
    ReEmotionB128 pending{};
    REQUIRE(intc_device->device.read(0x1000f000, 4, pending) == 0);
    CHECK((pending & (1u << 12)) == 0);
    return REEMOTION_HLE_HOST_FAILURE;
  };
  auto result = k.run(body);
  REQUIRE_FALSE(result);
  CHECK(result.error().message.find("Kernel Timer3 dispatch failed") !=
        std::string::npos);
  intc_device = nullptr;
}
TEST_CASE(
    "Runtime guest idle yields a round and resumes the retained timer wait") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  k.hle.events = &device.device;
  k.cop0.status |= 0x400;
  k.image.thread_entries.push_back({0x1084, 0});
  auto clock = runtime::EeClock::create({60, 1, false, 4, 8});
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(device.device.clock_task()));
  REQUIRE((*clock)->bind(k.machine));
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1084) {
      CHECK(k.call(c, unsigned(-0x34), {1}) == 0);
      c.pc = runtime::EeThreads::interrupt_return_pc;
      return REEMOTION_HLE_DISPATCH;
    }
    CHECK(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    CHECK(k.call(c, 0x10, {9, 0x1084, UINT32_MAX, 0}) == 0);
    CHECK(intc_device->device.write(0x1000f010, 4, 1u << 9) == 0);
    CHECK(intc_device->device.write(0x10000020, 4, 128) == 0);
    CHECK(intc_device->device.write(0x10000010, 4, 0x180) == 0);
    volatile unsigned retained = 0x12345678;
    const auto result = k.call(c, 0x32);
    CHECK(retained == 0x12345678);
    CHECK(result == 0);
    ++k.blocked_return;
    return k.call(c, 4, {0});
  };
  auto threads =
      runtime::EeThreads::create(k.machine, k.root, k.image, body, &k);
  REQUIRE(threads);
  k.threads = std::move(*threads);
  k.hle.threads = k.threads.get();
  support::coroutine::Scheduler scheduler;
  unsigned idle_rounds{};
  bool done{}, success{}, interleaved{};
  auto drive = [](Kernel &k, support::coroutine::Scheduler &s,
                  unsigned &idle_rounds, bool &done,
                  bool &success) -> support::coroutine::Task {
    for (;;) {
      auto progress = k.threads->resume();
      if (!progress) {
        done = true;
        co_return;
      }
      if (!*progress) {
        success = done = true;
        co_return;
      }
      CHECK((**progress).kind == runtime::EeRuntimeWaitKind::guest_idle);
      ++idle_rounds;
      CHECK(co_await s.sleep(std::chrono::nanoseconds::zero()));
    }
  };
  auto other = [](Kernel &k, support::coroutine::Scheduler &s,
                  unsigned &idle_rounds, bool &done,
                  bool &interleaved) -> support::coroutine::Task {
    while (!done) {
      interleaved |= idle_rounds != 0 && k.blocked_return == 0;
      CHECK(co_await s.sleep(std::chrono::nanoseconds::zero()));
    }
  };
  REQUIRE(scheduler.post(drive(k, scheduler, idle_rounds, done, success)));
  REQUIRE(scheduler.post(other(k, scheduler, idle_rounds, done, interleaved)));
  REQUIRE(scheduler.run_until_complete());
  CHECK(success);
  CHECK(interleaved);
  CHECK(idle_rounds > 0);
  CHECK(k.blocked_return == 1);
  CHECK((*clock)->stats().idle_cost_units > 0);
  intc_device = nullptr;
}

TEST_CASE("EE idle timer wakes retained waits and terminal failures unwind") {
  for (unsigned scenario = 0; scenario < 10; ++scenario) {
    CAPTURE(scenario);
    Kernel k;
    k.scenario = scenario;
    IntcDevice device(k.view);
    intc_device = &device;
    k.hle.devices = intc_exports;
    k.hle.events = &device.device;
    k.cop0.status |= 0x400;
    k.image.thread_entries.push_back({0x1084, 0});
    struct Host {
      std::uint64_t time = 1000000000;
      unsigned waits{};
      bool cancel{};
      static std::uint64_t now(void *p) { return static_cast<Host *>(p)->time; }
      static ClockWait wait(void *p, std::uint64_t deadline) {
        auto &h = *static_cast<Host *>(p);
        ++h.waits;
        h.time = deadline;
        return (!h.cancel) ? ClockWait::ready : ClockWait::cancelled;
      }
      static void stop(void *) {}
    } host;
    const runtime::EeClockHost binding{&host, Host::now, Host::wait,
                                       Host::stop};
    auto events = device.device.clock_task();
    auto clock = runtime::EeClock::create({60, 1, true, 4, 8}, &binding);
    REQUIRE(clock);
    REQUIRE((*clock)->register_task(events));
    REQUIRE((*clock)->bind(k.machine));
    host.cancel = scenario == 5; // Cancel the idle refill, not initial funding.
    auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
      auto &k = *static_cast<Kernel *>(opaque);
      if (c.pc == 0x1084) {
        ++k.child_after;
        CHECK(k.threads->in_interrupt());
        CHECK(c.control_flags == 0);
        CHECK(c.pending_operation == 0);
        CHECK(c.captured_target == 0);
        CHECK(c.gpr[6] == 0);
        REQUIRE(k.call(c, unsigned(-0x2f)) == 0);
        CHECK(c.gpr[2] == 0);
        REQUIRE(k.call(c, unsigned(-0x31), {0, 0}) == 0);
        CHECK(c.gpr[2] == 0);
        REQUIRE(k.call(c, unsigned(-0x31), {1, 0x3300}) == 0);
        CHECK(c.gpr[2] == 4);
        const auto priority = unsigned(k.ram[0x3318]);
        REQUIRE(k.call(c, unsigned(-0x2a), {0, 1}) == 0);
        CHECK(std::int32_t(c.gpr[2]) == -1);
        REQUIRE(k.call(c, unsigned(-0x2a), {1, 127}) == 0);
        CHECK(c.gpr[2] == priority);
        REQUIRE(k.call(c, unsigned(-0x31), {1, 0x3300}) == 0);
        CHECK(c.gpr[2] == 4);
        CHECK(k.ram[0x3318] == 127);
        REQUIRE(k.call(c, unsigned(-0x2a), {1, priority}) == 0);
        CHECK(c.gpr[2] == 127);
        CHECK(k.ram[0x3324] == (k.scenario == 0 || k.scenario == 6 ||
                                        k.scenario == 7 || k.scenario == 8
                                    ? 1
                                    : 2));
        REQUIRE(k.call(c, unsigned(-0x48), {unsigned(k.sema), 0x3400}) == 0);
        CHECK(c.gpr[2] == unsigned(k.sema));
        CHECK(k.call(c, 0x30, {1, 0x3300}) == REEMOTION_HLE_UNSUPPORTED);
        CHECK(k.call(c, 0x47, {unsigned(k.sema), 0x3400}) ==
              REEMOTION_HLE_UNSUPPORTED);
        CHECK(k.call(c, 0x24) == REEMOTION_HLE_UNSUPPORTED);
        CHECK(k.call(c, 0x25, {2}) == REEMOTION_HLE_UNSUPPORTED);
        CHECK(k.call(c, 0x2d, {1}) == REEMOTION_HLE_UNSUPPORTED);
        CHECK(k.call(c, 0x29, {1, 0}) == REEMOTION_HLE_UNSUPPORTED);
        CHECK(k.call(c, 0x37, {1}) == REEMOTION_HLE_UNSUPPORTED);
        CHECK(k.call(c, 0x39, {1}) == REEMOTION_HLE_UNSUPPORTED);
        if (k.scenario == 4)
          return 4;
        ++c.service_sequence;
        if (k.scenario >= 8) {
          REQUIRE(k.call(c, unsigned(-0x38), {1}) == 0);
          REQUIRE(k.call(c, unsigned(-0x31), {1, 0}) == 0);
          CHECK(c.gpr[2] == 12);
          REQUIRE(k.call(c, unsigned(-0x3a), {1}) == 0);
          REQUIRE(k.call(c, unsigned(-0x31), {1, 0}) == 0);
          CHECK(c.gpr[2] == 4);
          REQUIRE(k.call(c, unsigned(-0x2e), {1}) == 0);
        } else if (k.scenario == 0 || k.scenario == 6)
          REQUIRE(k.call(c, unsigned(-0x34), {1}) == 0);
        else
          REQUIRE(k.call(c, unsigned(-0x43), {unsigned(k.sema)}) == 0);
        c.gpr[16] = 0xdead;
        c.gpr[2] = 0;
        c.pc = runtime::EeThreads::interrupt_return_pc;
        return REEMOTION_HLE_DISPATCH;
      }
      if (c.pc == 0x1040 && k.scenario == 7) {
        REQUIRE(k.call(c, 0x44, {unsigned(k.sema)}) == 0);
        return k.call(c, 4, {0});
      }
      if (c.pc == 0x1040)
        return k.call(c, 0x23);
      REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
      REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
      k.sema = c.gpr[2];
      REQUIRE(k.call(c, 0x10, {9, 0x1084, UINT32_MAX, 0}) == 0);
      if (k.scenario == 2 || k.scenario == 7) {
        // The last ready child exits while the root provider is suspended.
        REQUIRE(k.call(c, 0x29, {1, k.scenario == 7 ? 64u : 16u}) == 0);
        REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
        REQUIRE(k.call(c, 0x22, {unsigned(c.gpr[2]), 0}) == 0);
      }
      if (k.scenario != 3)
        REQUIRE(intc_device->device.write(0x1000f010, 4, 1u << 9) == 0);
      REQUIRE(intc_device->device.write(0x10000020, 4,
                                        k.scenario == 5 ? 0xffff : 128) == 0);
      REQUIRE(intc_device->device.write(0x10000010, 4,
                                        k.scenario == 5 ? 0x182 : 0x180) == 0);
      c.service_sequence = 7;
      c.gpr[16] = 0x12345678;
      c.gpr[6] = (ReEmotionB128(0xabcdef) << 64) | 0x1234;
      if (k.scenario == 6 || k.scenario == 8) {
        c.control_flags = 3;
        c.branch_pc = 0x1000;
        c.after_delay_pc = 0x1050;
        c.captured_target = 0x1050;
      }
      volatile unsigned retained = 0xcafebabe;
      const auto result = k.scenario == 0 || k.scenario == 6 ||
                                  k.scenario == 7 || k.scenario == 8
                              ? k.call(c, 0x32)
                              : k.call(c, 0x44, {unsigned(k.sema)});
      ++k.blocked_return;
      CHECK(retained == 0xcafebabe);
      CHECK(c.gpr[16] == 0x12345678);
      CHECK(c.gpr[6] == ((ReEmotionB128(0xabcdef) << 64) | 0x1234));
      if ((k.scenario >= 3 && k.scenario <= 5) || k.scenario == 7) {
        CHECK(result == 4);
        return result;
      }
      CHECK(result == 0);
      if (k.scenario >= 8)
        CHECK(std::int32_t(c.gpr[2]) == -1);
      CHECK(c.service_sequence == 8);
      CHECK(c.control_flags == (k.scenario == 6 || k.scenario == 8 ? 3u : 0u));
      CHECK(c.captured_target ==
            (k.scenario == 6 || k.scenario == 8 ? 0x1050u : 0u));
      c.control_flags = 0;
      c.captured_target = 0;
      return k.call(c, 4, {0});
    };
    auto result = k.run(body);
    const bool failed = scenario >= 3 && scenario <= 5;
    CHECK(bool(result) == !failed);
    if (!result) {
      const char *message = scenario == 3   ? "deadlock"
                            : scenario == 4 ? "handler failed"
                                            : "cancelled";
      CHECK(result.error().message.find(message) != std::string::npos);
    }
    CHECK(k.blocked_return == 1);
    CHECK(k.child_after == (scenario == 3 || scenario == 5 ? 0u : 1u));
    CHECK((*clock)->stats().idle_cost_units +
              k.threads->stats().kernel_cost_fp8 ==
          k.machine.ee_cost_fp8);
    CHECK(((*clock)->stats().idle_cost_units > 0) == (scenario != 3));
    CHECK(host.waits == (scenario == 5 ? 2u : 1u));
    intc_device = nullptr;
  }
}
TEST_CASE(
    "EE H-SYNC Timer3 wakes a retained idle thread at its absolute edge") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  k.hle.events = &device.device;
  k.cop0.status |= 0x400;
  struct Host {
    std::uint64_t time = 1000000000;
    unsigned waits{};
    static std::uint64_t now(void *p) { return static_cast<Host *>(p)->time; }
    static ClockWait wait(void *p, std::uint64_t deadline) {
      auto &host = *static_cast<Host *>(p);
      ++host.waits;
      host.time = deadline;
      return (host.waits == 1)
                 ? ClockWait::ready
                 : ClockWait::cancelled; // Only initial funding is allowed.
    }
    static void stop(void *) {}
  } host;
  const runtime::EeClockHost binding{&host, Host::now, Host::wait, Host::stop};
  auto events = device.device.clock_task();
  auto clock = runtime::EeClock::create({60, 1, true, 4, 8}, &binding);
  REQUIRE(clock);
  REQUIRE((*clock)->register_task(events));
  REQUIRE((*clock)->bind(k.machine));
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1040) {
      ++k.child_after;
      CHECK(k.threads->in_interrupt());
      CHECK(c.gpr[4] == 12);
      CHECK(c.gpr[6] == 0);
      CHECK(c.control_flags == 0);
      CHECK(c.captured_target == 0);
      ReEmotionB128 count{};
      REQUIRE(intc_device->device.read(0x10001800, 4, count) == 0);
      CHECK(count == 3);
      REQUIRE(intc_device->device.write(0x10001810, 4, 0x403) == 0);
      REQUIRE(k.call(c, unsigned(-0x34), {1}) == 0);
      c.gpr[2] = 0;
      c.pc = runtime::EeThreads::interrupt_return_pc;
      return REEMOTION_HLE_DISPATCH;
    }
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x10, {12, 0x1040, UINT32_MAX, 0}) == 0);
    REQUIRE(intc_device->device.write(0x1000f010, 4, 1u << 12) == 0);
    REQUIRE(intc_device->device.write(0x10001820, 4, 3) == 0);
    REQUIRE(intc_device->device.write(0x10001810, 4, 0x183) == 0);
    volatile unsigned retained = 0xcafebabe;
    REQUIRE(k.call(c, 0x32) == 0);
    ++k.blocked_return;
    CHECK(retained == 0xcafebabe);
    CHECK(k.child_after == 1);
    // The raster edge stays449840. The iWakeup handler now spends8 kernel fp8
    // units before the retained SleepThread provider returns.
    CHECK(k.machine.ee_cost_fp8 == 449840 + 8);
    return k.call(c, 4, {0});
  };
  auto result = k.run(body);
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  CHECK(k.blocked_return == 1);
  CHECK(k.child_after == 1);
  CHECK(k.threads->stats().interrupts == 1);
  CHECK(k.threads->stats().handlers == 1);
  CHECK(k.threads->stats().kernel_cost_fp8 == 40); // Five admitted services.
  CHECK((*clock)->stats().idle_cost_units == 449840 - 24); // Three before wait.
  // KExit's8 units may remain under quota; force the final accepted snapshot.
  REQUIRE((*clock)->synchronize(k.machine.ee_cost_fp8));
  CHECK((*clock)->stats().cost_units == 449840 + 16);
  CHECK(host.waits == 1);
  intc_device = nullptr;
}
TEST_CASE(
    "A never-entered suspended fiber can wait or unwind without guest work") {
  for (unsigned scenario = 0; scenario < 3; ++scenario) {
    CAPTURE(scenario);
    Kernel k;
    k.scenario = scenario;
    IntcDevice device(k.view);
    intc_device = &device;
    k.hle.devices = intc_exports;
    k.hle.events = &device.device;
    k.cop0.status |= 0x400;
    k.image.thread_entries.push_back({0x1084, 0});
    struct Host {
      std::uint64_t time = 1000000000;
      unsigned waits{};
      static std::uint64_t now(void *p) { return static_cast<Host *>(p)->time; }
      static ClockWait wait(void *p, std::uint64_t deadline) {
        auto &host = *static_cast<Host *>(p);
        ++host.waits;
        host.time = deadline;
        return (host.waits == 1) ? ClockWait::ready : ClockWait::cancelled;
      }
      static void stop(void *) {}
    } host_time;
    const runtime::EeClockHost host{&host_time, Host::now, Host::wait,
                                    Host::stop};
    auto events = device.device.clock_task();
    auto clock = runtime::EeClock::create({60, 1, true, 4, 8}, &host);
    REQUIRE(clock);
    REQUIRE((*clock)->register_task(events));
    REQUIRE((*clock)->bind(k.machine));
    auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
      auto &k = *static_cast<Kernel *>(opaque);
      if (c.pc == 0x1084) {
        CHECK(c.gpr[6] == 0);
        REQUIRE(k.call(c, unsigned(-0x2f)) == 0);
        CHECK(c.gpr[2] == 0);
        REQUIRE(k.call(c, unsigned(-0x31), {2, 0}) == 0);
        CHECK(c.gpr[2] == 8);
        REQUIRE(k.call(c, unsigned(-0x3a), {2}) == 0);
        CHECK(c.gpr[2] == 2);
        ++k.child_after;
        c.gpr[2] = 0;
        c.pc = runtime::EeThreads::interrupt_return_pc;
        return REEMOTION_HLE_DISPATCH;
      }
      if (c.pc == 0x1040) {
        CHECK(k.scenario == 0);
        CHECK(k.child_after == 1);
        ++k.blocked_return;
        return k.call(c, 4, {0});
      }
      REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
      REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
      REQUIRE(k.call(c, 0x22, {2, 0}) == 0);
      REQUIRE(k.call(c, 0x37, {2}) == 0);
      if (!k.scenario) {
        REQUIRE(k.call(c, 0x10, {9, 0x1084, UINT32_MAX, 0}) == 0);
        REQUIRE(intc_device->device.write(0x1000f010, 4, 1u << 9) == 0);
        REQUIRE(intc_device->device.write(0x10000020, 4, 128) == 0);
        REQUIRE(intc_device->device.write(0x10000010, 4, 0x180) == 0);
      }
      return k.call(c, k.scenario == 1 ? 4 : 0x23, {0});
    };
    const auto result = k.run(body);
    CHECK(bool(result) == (scenario != 2));
    if (!result)
      CHECK(result.error().message.find("deadlock") != std::string::npos);
    CHECK(k.child_after == (scenario == 0 ? 1u : 0u));
    CHECK(k.blocked_return == (scenario == 0 ? 1u : 0u));
    CHECK(((*clock)->stats().idle_cost_units > 0) == (scenario == 0));
    intc_device = nullptr;
  }
}
TEST_CASE("EE interrupt priority changes defer selection outside callbacks") {
  Kernel k;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1040) {
      ++k.child_after;
      return k.call(c, 0x23);
    }
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x29, {0, 64}) == 0);
    REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
    k.child = unsigned(c.gpr[2]);
    // Keep a higher-priority child ready without entering it at StartThread.
    k.cop0.status &= ~0x10000u;
    REQUIRE(k.call(c, 0x22, {unsigned(k.child), 0}) == 0);
    k.cop0.status |= 0x10000u;
    const auto switches = k.threads->stats().switches;
    c.gpr[2] = ReEmotionB128(0x12345678) << 64;
    c.gpr[16] = (ReEmotionB128(0xabcdef) << 64) | 0x98765432;
    REQUIRE(k.call(c, unsigned(-0x2a), {unsigned(k.child), 32}) == 0);
    CHECK(c.gpr[2] == ((ReEmotionB128(0x12345678) << 64) | 40));
    CHECK(c.gpr[16] == ((ReEmotionB128(0xabcdef) << 64) | 0x98765432));
    REQUIRE(k.call(c, 0x30, {unsigned(k.child), 0x3300}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 2);
    CHECK(k.ram[0x3314] == 40); // Initial priority is not overwritten.
    CHECK(k.ram[0x3318] == 32);
    REQUIRE(k.call(c, unsigned(-0x2a), {unsigned(k.child), 127}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 32);
    for (const auto id : {256u, UINT32_MAX}) {
      REQUIRE(k.call(c, unsigned(-0x2a), {id, 0}) == 0);
      CHECK(std::int32_t(c.gpr[2]) == -1);
    }
    for (const auto priority : {128u, UINT32_MAX}) {
      REQUIRE(k.call(c, unsigned(-0x2a), {unsigned(k.child), priority}) == 0);
      CHECK(std::int32_t(c.gpr[2]) == -1);
    }
    REQUIRE(k.call(c, unsigned(-0x2a), {0, 127}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 64);
    CHECK(k.child_after == 0);
    CHECK(k.threads->stats().switches == switches);
    // Changing self requeues it behind the equal-priority child. Only an
    // ordinary scheduling service may now transfer control to that child.
    REQUIRE(k.call(c, 0x2b, {32}) == 0);
    CHECK(k.child_after == 1);
    REQUIRE(k.call(c, unsigned(-0x2a), {unsigned(k.child), 0}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 40); // Exit restores initial priority.
    REQUIRE(k.call(c, 0x30, {unsigned(k.child), 0}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 16);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}
TEST_CASE("EE interrupt priority changes preserve waiting and suspension") {
  Kernel k;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1040) {
      REQUIRE(k.call(c, 0x32) == 0);
      ++k.child_after;
      return k.call(c, 0x23);
    }
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x29, {0, 64}) == 0);
    REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
    const auto child = unsigned(c.gpr[2]);
    REQUIRE(k.call(c, 0x22, {child, 0}) == 0);
    REQUIRE(k.call(c, unsigned(-0x2a), {child, 80}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 40);
    REQUIRE(k.call(c, 0x30, {child, 0}) == 0);
    CHECK(c.gpr[2] == 4);
    REQUIRE(k.call(c, 0x37, {child}) == 0);
    REQUIRE(k.call(c, unsigned(-0x2a), {child, 10}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 80);
    REQUIRE(k.call(c, 0x30, {child, 0x3300}) == 0);
    CHECK(c.gpr[2] == 12);
    CHECK(k.ram[0x3318] == 10);
    CHECK(k.ram[0x3324] == 1);
    REQUIRE(k.call(c, 0x33, {child}) == 0);
    REQUIRE(k.call(c, unsigned(-0x2a), {child, 0}) == 0);
    CHECK(std::uint32_t(c.gpr[2]) == 10);
    REQUIRE(k.call(c, 0x30, {child, 0}) == 0);
    CHECK(c.gpr[2] == 8);
    CHECK(k.child_after == 0);
    REQUIRE(k.call(c, 0x39, {child}) == 0);
    CHECK(k.child_after == 1);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}
TEST_CASE("SDK interrupt selectors are explicit rather than negated services") {
  Kernel k;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, unsigned(-0x2f)) == 0);
    CHECK(c.gpr[2] == 1);
    REQUIRE(k.call(c, unsigned(-0x2a), {0, 1}) == 0);
    CHECK(c.gpr[2] == 0);
    REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
    const auto sema = unsigned(c.gpr[2]);
    REQUIRE(k.call(c, unsigned(-0x43), {sema}) == 0);
    CHECK(c.gpr[2] == sema);
    REQUIRE(k.call(c, unsigned(-0x46), {sema}) == 0);
    CHECK(c.gpr[2] == sema);
    REQUIRE(k.call(c, unsigned(-0x46), {sema}) == 0);
    CHECK(std::int32_t(c.gpr[2]) == -1);
    REQUIRE(k.call(c, unsigned(-0x36), {1}) == 0);
    CHECK(c.gpr[2] == 0);
    REQUIRE(k.call(c, unsigned(-0x2c), {127}) == 0);
    CHECK(c.gpr[2] == 127);
    REQUIRE(k.call(c, unsigned(-0x34), {256}) == 0);
    CHECK(std::int32_t(c.gpr[2]) == -1);
    REQUIRE(k.call(c, unsigned(-0x2e), {1}) == 0);
    CHECK(std::int32_t(c.gpr[2]) == -1);
    for (auto invalid :
         {-0x29, -0x2b, -0x2d, -0x33, -0x35, -0x37, -0x39, -0x42, -0x45}) {
      CHECK(k.call(c, unsigned(invalid), {sema}) == 3);
      CHECK(k.threads->stats().wakes == 0);
    }
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}
TEST_CASE("EE interrupt invocation preserves CPU and defers masked or nested "
          "delivery") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  k.cop0.status |= 0xc00;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1040) {
      ++k.child_after;
      CHECK(k.threads->in_interrupt());
      CHECK(k.hle.origin == &c);
      CHECK(c.gpr[4] == 2);
      CHECK(c.gpr[5] == 0x89abcdef);
      CHECK(c.gpr[6] == 0x1000);
      CHECK(c.gpr[28] == 0x12345678);
      CHECK(c.gpr[29] == 0x01fffff0);
      CHECK(c.gpr[31] == runtime::EeThreads::interrupt_return_pc);
      CHECK((k.cop0.status & 0x10019) == 0);
      CHECK(k.threads->dispatch_interrupts(c) == 0);
      CHECK(k.call(c, 0x32) == REEMOTION_HLE_UNSUPPORTED);
      CHECK(k.call(c, 4, {99}) == REEMOTION_HLE_UNSUPPORTED);
      CHECK_FALSE(k.hle.terminated);
      c.gpr[16] = 0xdeadbeef;
      c.hi0 = c.lo1 = c.sa = 42;
      c.fpr[0] = c.fcsr = 0x7f800000;
      c.gpr[2] = 0;
      c.pc = runtime::EeThreads::interrupt_return_pc;
      return REEMOTION_HLE_DISPATCH;
    }
    c.gpr[28] = 0x12345678;
    REQUIRE(k.call(c, 0x10, {2, 0x1040, UINT32_MAX, 0x89abcdef}) == 0);
    c.gpr[16] = (ReEmotionB128(0x11223344) << 64) | 0x55667788;
    c.gpr[6] = (ReEmotionB128(0xabcdef) << 64) | 0x98765432;
    c.hi0 = 0x1234;
    c.lo1 = 0x5678;
    c.sa = 7;
    c.fpr[0] = 0x3f800000;
    c.fcsr = 0x1000000;
    REQUIRE(intc_device->device.advance(294912000ULL * 8 / 60));
    const auto original = k.cop0.status;
    // Controller mask, IE/EIE, exception level and unfinished-slot gating.
    CHECK(k.threads->dispatch_interrupts(c) == 0);
    CHECK(k.child_after == 0);
    REQUIRE(intc_device->device.write(0x1000f010, 4, 4) == 0);
    for (auto status : {original & ~1u, original & ~0x10000u,
                        original & ~0x400u, original | 2u, original | 4u}) {
      k.cop0.status = status;
      CHECK(k.threads->dispatch_interrupts(c) == 0);
      CHECK(k.child_after == 0);
    }
    k.cop0.status = original;
    c.control_flags = 3;
    CHECK(k.threads->dispatch_interrupts(c) == 0);
    CHECK(k.child_after == 0);
    c.control_flags = 0;
    const auto saved = c;
    REQUIRE(k.threads->dispatch_interrupts(c) == 0);
    CHECK(k.child_after == 1);
    CHECK(std::memcmp(&c, &saved, sizeof(c)) == 0);
    CHECK(k.cop0.status == original);
    CHECK(k.hle.origin == &c);
    CHECK_FALSE(k.threads->in_interrupt());
    c.gpr[4] = 8;
    c.gpr[5] = 0x1040;
    c.gpr[6] = UINT32_MAX;
    c.gpr[7] = 0x89abcdef;
    c.gpr[8] = 0xdeadbeef;
    ReEmotionServiceReplyV1 reply{};
    CHECK(k.threads->syscall(c, 0x12, reply) == 0);
    CHECK(k.threads->dispatch_interrupts(c) == 0);
    CHECK(k.child_after == 1);
    CHECK(k.threads->stats().interrupts == 1);
    CHECK(k.threads->stats().handlers == 1);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
  intc_device = nullptr;
}

TEST_CASE("Handler2 captures one guest continuation for the whole chain") {
  for (const auto pc : {0x1000u, 0x1050u, 0x80001050u, 0xa0001050u}) {
    CAPTURE(pc);
    Kernel k;
    k.scenario = pc;
    k.image.thread_entries.push_back({0x1084, 0});
    IntcDevice device(k.view);
    intc_device = &device;
    k.hle.devices = intc_exports;
    k.cop0.status |= 0x400;
    auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
      auto &k = *static_cast<Kernel *>(opaque);
      if (c.pc == 0x1040 || c.pc == 0x1084) {
        ++k.child_after;
        const std::uint64_t expected =
            (k.scenario & 0x80000000u ? 0xffffffff00000000ULL : 0) | k.scenario;
        CHECK(c.gpr[6] == ReEmotionB128(expected));
        CHECK(c.gpr[4] == 2);
        CHECK(c.gpr[5] == k.child_after);
        // Neither this scratch argument nor the callback's return PC can
        // become the next handler's interrupted address.
        c.gpr[6] = ~ReEmotionB128(0);
        ++c.service_sequence;
        c.gpr[2] = 0;
        c.pc = runtime::EeThreads::interrupt_return_pc;
        return REEMOTION_HLE_DISPATCH;
      }
      REQUIRE(k.call(c, 0x10, {2, 0x1040, UINT32_MAX, 1}) == 0);
      REQUIRE(k.call(c, 0x10, {2, 0x1084, UINT32_MAX, 2}) == 0);
      REQUIRE(intc_device->device.write(0x1000f010, 4, 4) == 0);
      REQUIRE(intc_device->device.advance(294912000ULL * 8 / 60));
      c.pc = k.scenario;
      c.gpr[6] = (ReEmotionB128(0xabcdef) << 64) | 0x76543210;
      auto saved = c;
      REQUIRE(k.threads->dispatch_interrupts(c) == 0);
      CHECK(k.child_after == 2);
      saved.service_sequence += 2;
      CHECK(std::memcmp(&c, &saved, sizeof(c)) == 0);
      return k.call(c, 4, {0});
    };
    REQUIRE(k.run(body));
    CHECK(k.threads->stats().interrupts == 1);
    CHECK(k.threads->stats().handlers == 2);
    intc_device = nullptr;
  }
}

TEST_CASE("EE callback failure preserves acknowledged and committed effects") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  k.cop0.status |= 0xc00;
  auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1040) {
      ++k.child_after;
      k.ram[0x5000] = 42;
      return REEMOTION_HLE_UNSUPPORTED;
    }
    REQUIRE(k.call(c, 0x10, {2, 0x1040, UINT32_MAX, 0}) == 0);
    REQUIRE(intc_device->device.write(0x1000f010, 4, 4) == 0);
    REQUIRE(intc_device->device.advance(294912000ULL * 8 / 60));
    CHECK(k.threads->dispatch_interrupts(c) == 4);
    ReEmotionB128 pending{};
    REQUIRE(intc_device->device.read(0x1000f000, 4, pending) == 0);
    CHECK((pending & 4) == 0);
    CHECK(k.ram[0x5000] == 42);
    CHECK(k.hle.origin == &c);
    return 4;
  };
  auto result = k.run(body);
  REQUIRE_FALSE(result);
  CHECK(result.error().message.find("interrupt handler failed") !=
        std::string::npos);
  CHECK(k.child_after == 1);
  intc_device = nullptr;
}

TEST_CASE("Removed callback snapshots cannot match a reused handler ID") {
  runtime::detail::EeIntcHandlers handlers;
  const auto id = handlers.add(2, 0x1040, 0, 123, 456);
  REQUIRE(id > 0);
  const auto snapshot = handlers.snapshot(2).front();
  CHECK(handlers.contains(snapshot));
  REQUIRE(handlers.remove(2, id) == 0);
  REQUIRE(handlers.add(2, 0x1040, 0, 123, 456) == id);
  CHECK_FALSE(handlers.contains(snapshot));
}

TEST_CASE(
    "iSignal schedules a waiting native fiber only after callback return") {
  for (unsigned terminate : {0u, 1u}) {
    Kernel k;
    k.scenario = terminate;
    k.image.thread_entries.push_back({0x1084, 0});
    IntcDevice device(k.view);
    intc_device = &device;
    k.hle.devices = intc_exports;
    k.cop0.status |= 0xc00;
    auto body = [](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
      auto &k = *static_cast<Kernel *>(opaque);
      if (c.pc == 0x1040) {
        REQUIRE(k.call(c, 0x44, {unsigned(k.sema)}) == 0);
        ++k.child_after;
        return k.call(c, k.scenario ? 4 : 0x23, {0});
      }
      if (c.pc == 0x1084) {
        const auto switches = k.threads->stats().switches;
        CHECK(k.threads->in_interrupt());
        REQUIRE(k.call(c, unsigned(-0x43), {unsigned(k.sema)}) == 0);
        CHECK(k.child_after == 0);
        CHECK(k.threads->stats().switches == switches);
        c.gpr[2] = 0;
        c.pc = runtime::EeThreads::interrupt_return_pc;
        return REEMOTION_HLE_DISPATCH;
      }
      REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
      REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
      REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
      k.sema = c.gpr[2];
      REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
      k.child = c.gpr[2];
      REQUIRE(k.call(c, 0x22, {unsigned(k.child), 0}) == 0);
      REQUIRE(k.child_after == 0);
      REQUIRE(k.call(c, 0x10, {2, 0x1084, UINT32_MAX, 0}) == 0);
      REQUIRE(intc_device->device.write(0x1000f010, 4, 4) == 0);
      REQUIRE(intc_device->device.advance(294912000ULL * 8 / 60));
      const auto delivered = k.threads->dispatch_interrupts(c);
      CHECK(k.child_after == 1);
      CHECK(delivered == (k.scenario ? 4 : 0));
      if (delivered)
        return delivered; // KExit drains this retained provider, no guest work.
      return k.call(c, 4, {0});
    };
    REQUIRE(k.run(body));
    CHECK(k.threads->stats().handlers == 1);
    CHECK(k.hle.terminated);
    intc_device = nullptr;
  }
}

TEST_CASE(
    "EE INTC controls toggle only changed mask bits and preserve failures") {
  TestMemoryView view;
  IntcDevice device(view);
  intc_device = &device;
  auto change = [&](unsigned cause, bool enabled) {
    return runtime::detail::EeIntcHandlers::set_enabled(view, intc_exports,
                                                        cause, enabled);
  };
  REQUIRE(device.device.advance(294912000ULL * 8));
  ReEmotionB128 pending{};
  REQUIRE(device.device.read(0x1000f000, 4, pending) == 0);
  REQUIRE((pending & 4) != 0);
  REQUIRE(change(11, true));
  CHECK(*change(11, true) == 0);
  CHECK(device.writes == 1);
  CHECK(*change(2, true) == 1);
  CHECK(device.device.interrupt_pending());
  CHECK(*change(11, false) == 1);
  CHECK(*change(11, false) == 0);
  CHECK(*change(15, true) == -1);
  CHECK(device.writes == 3);
  ReEmotionB128 after{};
  REQUIRE(device.device.read(0x1000f000, 4, after) == 0);
  CHECK(after == pending);
  device.write_status = 3;
  auto failed = change(2, false);
  REQUIRE_FALSE(failed);
  CHECK(failed.error() == 3);
  CHECK(device.device.interrupt_pending());
  device.read_status = 99;
  failed = change(2, false);
  REQUIRE_FALSE(failed);
  CHECK(failed.error() == 4);
  CHECK(device.writes == 4);
  auto missing =
      runtime::detail::EeIntcHandlers::set_enabled(view, {}, 2, true);
  REQUIRE_FALSE(missing);
  CHECK(missing.error() == 3);
  intc_device = nullptr;
}
TEST_CASE(
    "EE GS services validate outputs and preserve void return registers") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  gs::Port port;
  port.owner = &k;
  port.read = [](void *p, std::uint64_t address, std::uint32_t width,
                 std::uint64_t &value) -> unsigned {
    CHECK(width == 8);
    const auto &k = *static_cast<Kernel *>(p);
    CHECK((address == 0x12001010 || address == 0x12000010));
    value = address == 0x12001010 ? k.wake_result
                                  : 0x1234567800000000ULL | k.child_after;
    return 0;
  };
  port.write = [](void *p, std::uint64_t address, std::uint32_t width,
                  std::uint64_t value, std::uint64_t) -> unsigned {
    auto &k = *static_cast<Kernel *>(p);
    CHECK(width == 8);
    ++k.scenario;
    if (address == 0x12001010)
      k.wake_result = value;
    else if (address == 0x12000010) {
      CHECK((value >> 32) == 0x12345678);
      k.child_after = value;
    } else {
      CHECK(address == 0x12000020);
      k.blocked_return = value;
    }
    return 0;
  };
  device.device.bind_graphics(port);
  REQUIRE(k.run([](void *p, ReEmotionEeContextV1 &cpu) -> unsigned {
    auto &k = *static_cast<Kernel *>(p);
    REQUIRE(k.call(cpu, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    const auto sentinel = (ReEmotionB128(0x1234) << 64) | 0x87654321;
    cpu.gpr[2] = sentinel;
    k.child_after = 0x1555;
    CHECK(k.call(cpu, 2, {1, 2, 1}) == 0);
    CHECK(k.blocked_return == 3);
    CHECK(k.child_after == 0x5555);
    CHECK(cpu.gpr[2] == sentinel);
    CHECK(k.call(cpu, 2, {1, 99, 1}) == 3);
    CHECK(k.scenario == 2);
    CHECK(k.call(cpu, 2, {0, 3, 0}) == 0);
    CHECK(k.blocked_return == 0);
    CHECK(k.child_after == 0x7555);
    CHECK(k.scenario == 4);
    CHECK(cpu.gpr[2] == sentinel);
    CHECK(k.call(cpu, unsigned(-0x71), {0x7d00}) == 0);
    CHECK(cpu.gpr[2] == sentinel);
    CHECK(k.call(cpu, unsigned(-0x70)) == 0);
    CHECK(std::uint64_t(cpu.gpr[2]) == 0x7d00);
    CHECK(std::uint64_t(cpu.gpr[2] >> 64) == 0x1234);
    std::fill_n(k.ram.data() + 0x3300, 16, 0xa5);
    CHECK(k.call(cpu, 0x80, {2, 0x3300, 0x3304, 0x3308, 0x330d}) == 3);
    for (unsigned i = 0; i < 16; ++i)
      CHECK(k.ram[0x3300 + i] == 0xa5);
    CHECK(k.call(cpu, 0x80, {2, 0x3300, 0x3304, 0x3308, 0x330c}) == 0);
    for (unsigned i = 0; i < 16; ++i)
      CHECK(k.ram[0x3300 + i] == 0);
    std::fill_n(k.ram.data() + 0x3300, 16, 0xa5);
    CHECK(k.call(cpu, 0x80, {3, 0x3300, 0x3304, 0x3308, 0x330c}) == 0);
    for (unsigned i = 0; i < 16; ++i)
      CHECK(k.ram[0x3300 + i] == 0);
    return k.call(cpu, 4, {0});
  }));
  intc_device = nullptr;
}
TEST_CASE("EE generic INTC syscalls register and control real device state") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    const auto high = ReEmotionB128(0xaabbccdd) << 64;
    c.gpr[2] = high;
    c.gpr[28] = 0x12345678;
    REQUIRE(k.call(c, 0x10, {11, 0x1040, 0, 42}) == 0);
    const unsigned id = c.gpr[2];
    CHECK(id == 1);
    CHECK((c.gpr[2] & (~ReEmotionB128(0) << 64)) == high);
    CHECK(k.call(c, 0x10, {11, 0x3000, 0, 42}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
    CHECK(k.call(c, 0x14, {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, unsigned(-0x1a), {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    CHECK(k.call(c, unsigned(-0x1b), {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    // Handler-specific controls use the same checked INTC mask bank. The
    // interrupt aliases must remain non-scheduling and preserve the result
    // convention of the ordinary controls.
    CHECK(k.call(c, 0x5d, {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    CHECK(k.call(c, unsigned(-0x5c), {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, unsigned(-0x5d), {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, 0x5c, {11}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, 0x11, {10, id}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
    CHECK(k.call(c, 0x11, {11, id}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
  intc_device = nullptr;
}

TEST_CASE("EE DMAC handlers own independent IDs and checked channel queues") {
  runtime::detail::EeDmacHandlers handlers;
  runtime::detail::EeIntcHandlers intc;
  const auto tail = handlers.add(5, 0x1000, UINT32_MAX, 42, 0x12345678);
  const auto head = handlers.add(5, 0x1040, 0, 43, 0x87654321);
  const auto middle = handlers.add(5, 0x1080, tail, 44, 0xabcdef00);
  CHECK(intc.add(5, 0x1000, 0, 0, 0) == tail);
  auto list = handlers.snapshot(5);
  REQUIRE(list.size() == 3);
  CHECK(list[0].id == unsigned(head));
  CHECK(list[1].id == unsigned(middle));
  CHECK(list[2].id == unsigned(tail));
  CHECK(list[1].argument == 44);
  CHECK(list[1].gp == 0xabcdef00);
  for (auto cause : {10u, 11u, 12u, 16u, UINT32_MAX}) {
    CHECK(handlers.add(cause, 0x1000, 0, 0, 0) == -1);
    CHECK(handlers.snapshot(cause).empty());
  }
  CHECK(handlers.add(5, 0x1001, 0, 0, 0) == -1);
  CHECK(handlers.add(6, 0x1000, tail, 0, 0) == -1);
  CHECK(handlers.remove(6, tail) == -1);
  CHECK(handlers.remove(5, middle) == 2);
  CHECK(handlers.remove(5, middle) == -1);
  CHECK(handlers.add(15, 0x1000, 0, 0, 0) == middle);
  for (unsigned i = 0; i < 125; ++i)
    REQUIRE(handlers.add(13, 0x1000, UINT32_MAX, i, 0) > 0);
  CHECK(handlers.add(14, 0x1000, 0, 0, 0) == -1);
  CHECK(handlers.snapshot(13).size() == 125);
}

TEST_CASE(
    "EE DMAC controls preserve completion bits and failed provider state") {
  std::array<std::uint8_t, 1024> ram{};
  std::array<std::uint8_t, 0x4000> spr{};
  TestMemoryView view(ram.data(), spr.data());
  IntcDevice device(view);
  intc_device = &device;
  auto change = [&](unsigned cause, bool enabled) {
    return runtime::detail::EeDmacHandlers::set_enabled(view, intc_exports,
                                                        cause, enabled);
  };
  // A real synchronous ToSPR completion supplies pending bit9 independently
  // of the HLE mask service. Reserved D_STAT bits must remain zero.
  REQUIRE(device.device.write(0x1000d410, 4, 0x100) == 0);
  REQUIRE(device.device.write(0x1000d420, 4, 1) == 0);
  REQUIRE(device.device.write(0x1000d400, 4, 0x101) == 0);
  CHECK_FALSE(device.device.interrupt_pending());
  REQUIRE(change(9, true));
  CHECK(device.device.interrupt_pending());
  CHECK(*change(9, true) == 0);
  CHECK(device.writes == 1);
  REQUIRE(device.device.write(0x1000e010, 4, 0x9c001c00) == 0);
  ReEmotionB128 observed{};
  REQUIRE(device.device.read(0x1000e010, 4, observed) == 0);
  CHECK(observed == 0x02000200);
  for (auto cause : {10u, 11u, 12u, 16u, UINT32_MAX})
    CHECK(*change(cause, true) == -1);
  auto bus = change(15, false);
  REQUIRE_FALSE(bus);
  CHECK(bus.error() == REEMOTION_HLE_UNSUPPORTED);
  CHECK(device.writes == 1);
  device.write_status = 3;
  auto failed = change(9, false);
  REQUIRE_FALSE(failed);
  CHECK(failed.error() == 3);
  CHECK(device.device.interrupt_pending());
  device.read_status = 99;
  failed = change(9, false);
  REQUIRE_FALSE(failed);
  CHECK(failed.error() == 4);
  CHECK(device.writes == 2);
  device.read_status = device.write_status = 0;
  CHECK(*change(9, false) == 1);
  CHECK_FALSE(device.device.interrupt_pending());
  for (auto cause : {13u, 14u}) {
    CHECK(*change(cause, true) == 1);
    CHECK(*change(cause, true) == 0);
    CHECK(*change(cause, false) == 1);
  }
  REQUIRE(device.device.read(0x1000e010, 4, observed) == 0);
  CHECK(observed == 0x200);
  auto missing =
      runtime::detail::EeDmacHandlers::set_enabled(view, {}, 5, true);
  REQUIRE_FALSE(missing);
  CHECK(missing.error() == 3);
  intc_device = nullptr;
}

TEST_CASE("EE generic DMAC syscalls preserve GPRs and real device masks") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    const auto high = ReEmotionB128(0xaabbccdd) << 64;
    c.gpr[2] = high;
    c.gpr[28] = 0x12345678;
    c.gpr[16] = 0x987654321;
    REQUIRE(k.call(c, 0x12, {5, 0x1040, 0, 42}) == 0);
    const unsigned id = c.gpr[2];
    CHECK(id == 1);
    CHECK((c.gpr[2] & (~ReEmotionB128(0) << 64)) == high);
    CHECK(k.call(c, 0x12, {5, 0x3000, 0, 42}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
    CHECK(k.call(c, 0x16, {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, unsigned(-0x1c), {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    CHECK(k.call(c, 0x1d, {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, unsigned(-0x1d), {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    CHECK(k.call(c, 0x5f, {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    CHECK(k.call(c, unsigned(-0x5e), {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, unsigned(-0x5f), {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, 0x5e, {5}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 1);
    CHECK(k.call(c, 0x13, {6, id}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
    CHECK(k.call(c, 0x13, {5, id}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    CHECK(c.gpr[16] == 0x987654321);
    CHECK(c.gpr[28] == 0x12345678);
    const auto before = c.gpr[2];
    CHECK(k.call(c, 0x16, {15}) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(c.gpr[2] == before);
    return k.call(c, 4, {0});
  }));
  intc_device = nullptr;
}

TEST_CASE("SIF registers share directional flags without inventing IOP boot") {
  runtime::SifRegisters sif;
  std::uint32_t value = 0xdeadbeef;
  for (unsigned id = 1; id <= 4; ++id) {
    REQUIRE(sif.read(id, value) == 0);
    CHECK(value == 0);
  }
  REQUIRE(sif.write_ee(1, 0x12345678) == 0);
  REQUIRE(sif.write_iop(2, 0x87654321) == 0);
  REQUIRE(sif.read(1, value) == 0);
  CHECK(value == 0x12345678);
  REQUIRE(sif.read(2, value) == 0);
  CHECK(value == 0x87654321);
  CHECK(sif.write_ee(2, 0xdeadbeef) == 3);
  CHECK(sif.write_iop(1, 0xdeadbeef) == 3);
  REQUIRE(sif.read(1, value) == 0);
  CHECK(value == 0x12345678);
  REQUIRE(sif.read(2, value) == 0);
  CHECK(value == 0x87654321);
  REQUIRE(sif.write_ee(3, 0x10000) == 0);
  REQUIRE(sif.write_ee(3, 0x20000) == 0);
  REQUIRE(sif.write_iop(3, 0x10000) == 0);
  REQUIRE(sif.read(3, value) == 0);
  CHECK(value == 0x20000);
  // Only an explicit peer write supplies completion flags. EE writes to
  // SMFLAG acknowledge selected bits rather than declaring a successful boot.
  REQUIRE(sif.write_iop(4, 0x70000) == 0);
  REQUIRE(sif.write_ee(4, 0x20000) == 0);
  REQUIRE(sif.read(4, value) == 0);
  CHECK(value == 0x50000);
  REQUIRE(sif.write_ee(4, UINT32_MAX) == 0);
  REQUIRE(sif.read(4, value) == 0);
  CHECK(value == 0);
  for (auto id : {0u, 5u, 0x80000000u, UINT32_MAX}) {
    value = 0xdeadbeef;
    CHECK(sif.read(id, value) == 3);
    CHECK(value == 0xdeadbeef);
    CHECK(sif.write_ee(id, UINT32_MAX) == 3);
    CHECK(sif.write_iop(id, UINT32_MAX) == 3);
  }
  runtime::SifRegisters other;
  REQUIRE(other.read(1, value) == 0);
  CHECK(value == 0);
  REQUIRE(sif.read(1, value) == 0);
  CHECK(value == 0x12345678);
}

TEST_CASE("SIF MMIO checks register holes and width before effects") {
  TestMemoryView view;
  runtime::EeDevices device(view);
  REQUIRE(device.write(0x1000f200, 4, 0x12345678) == 0);
  REQUIRE(device.write(0x1000f220, 4, 0x10000) == 0);
  REQUIRE(device.sif_registers().write_iop(4, 0x70000) == 0);
  REQUIRE(device.write(0x1000f230, 4, 0x20000) == 0);
  ReEmotionB128 value{};
  REQUIRE(device.read(0x1000f230, 4, value) == 0);
  CHECK(value == 0x50000);
  for (auto address :
       {0x1000f201ULL, 0x1000f204ULL, 0x1000f240ULL, 0x1000f250ULL}) {
    value = 0xabcdef;
    CHECK(device.read(address, 4, value) == 3);
    CHECK(value == 0xabcdef);
    CHECK(device.write(address, 4, UINT32_MAX) == 3);
  }
  for (unsigned width : {1u, 2u, 8u, 16u}) {
    value = 0xabcdef;
    CHECK(device.read(0x1000f200, width, value) == 3);
    CHECK(value == 0xabcdef);
    CHECK(device.write(0x1000f200, width, UINT32_MAX) == 3);
  }
  REQUIRE(device.read(0x1000f200, 4, value) == 0);
  CHECK(value == 0x12345678);
  REQUIRE(device.read(0x1000f220, 4, value) == 0);
  CHECK(value == 0x10000);
  CHECK_FALSE(device.interrupt_pending());
}

TEST_CASE("EE SIF HLE and MMIO share state but keep SYSREGs separate") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    const auto high = ReEmotionB128(0xaabbccdd) << 64;
    c.gpr[2] = high;
    c.gpr[16] = 0x12345678;
    REQUIRE(k.call(c, 0x7a, {4}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    CHECK(k.call(c, 0x79, {1, 0x87654321}) == 0);
    CHECK(k.call(c, 0x7a, {1}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0xffffffff87654321ULL);
    CHECK((c.gpr[2] & (~ReEmotionB128(0) << 64)) == high);
    REQUIRE(intc_device->device.write(0x1000f200, 4, 0x13579bdf) == 0);
    CHECK(k.call(c, 0x7a, {1}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0x13579bdf);
    for (auto reg : {0x80000000u, 0x80000001u, 0x80000002u}) {
      CHECK(k.call(c, 0x7a, {reg}) == 0);
      CHECK(std::uint64_t(c.gpr[2]) == 0);
      CHECK(k.call(c, 0x79, {reg, 0x87654321}) == 0);
      CHECK(k.call(c, 0x7a, {reg}) == 0);
      CHECK(std::uint64_t(c.gpr[2]) == 0xffffffff87654321ULL);
    }
    CHECK(k.call(c, 0x7a, {4}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0);
    REQUIRE(intc_device->device.sif_registers().write_iop(4, 0x70000) == 0);
    CHECK(k.call(c, 0x79, {4, 0x20000}) == 0);
    CHECK(k.call(c, 0x7a, {4}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0x50000);
    const auto before = c.gpr[2];
    for (auto reg : {0u, 5u, 0x80000003u, UINT32_MAX}) {
      CHECK(k.call(c, 0x79, {reg, 0xdeadbeef}) == 3);
      CHECK(k.call(c, 0x7a, {reg}) == 3);
      CHECK(c.gpr[2] == before);
    }
    intc_device->write_status = 3;
    CHECK(k.call(c, 0x79, {1, 0xdeadbeef}) == 3);
    CHECK(c.gpr[2] == before);
    intc_device->read_status = 99;
    CHECK(k.call(c, 0x7a, {1}) == 4);
    CHECK(c.gpr[2] == before);
    intc_device->read_status = intc_device->write_status = 0;
    CHECK(k.call(c, 0x7a, {1}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0x13579bdf);
    // Software values remain available without a physical provider; hardware
    // reads fail explicitly rather than returning a fabricated zero.
    k.hle.devices = {};
    CHECK(k.call(c, 0x7a, {1}) == 3);
    CHECK(k.call(c, 0x7a, {0x80000002}) == 0);
    CHECK(std::uint64_t(c.gpr[2]) == 0xffffffff87654321ULL);
    CHECK(c.gpr[16] == 0x12345678);
    return k.call(c, 4, {0});
  }));
  intc_device = nullptr;
}

TEST_CASE("EE SIF destination-chain HLE arms real state and preserves v0") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    c.gpr[2] = (ReEmotionB128(0x12345678) << 64) | 0x87654321;
    c.gpr[16] = 0xdeadbeef;
    const auto before = c.gpr[2];
    for (auto selector : {0x78u, unsigned(-0x78)}) {
      const auto sequence = c.service_sequence;
      CHECK(k.call(c, selector) == REEMOTION_HLE_RESUME);
      CHECK(c.gpr[2] == before);
      CHECK(c.gpr[16] == 0xdeadbeef);
      CHECK(c.service_sequence == sequence);
      ReEmotionB128 value{};
      REQUIRE(intc_device->device.read(0x1000c000, 4, value) == 0);
      CHECK(value == 0x184);
      REQUIRE(intc_device->device.read(0x1000e010, 4, value) == 0);
      CHECK(value == 0);
      REQUIRE(intc_device->device.read(0x1000f230, 4, value) == 0);
      CHECK(value == 0);
    }
    intc_device->write_status = 3;
    CHECK(k.call(c, 0x78) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(c.gpr[2] == before);
    intc_device->write_status = 99;
    CHECK(k.call(c, unsigned(-0x78)) == REEMOTION_HLE_HOST_FAILURE);
    CHECK(c.gpr[2] == before);
    k.hle.devices = {};
    CHECK(k.call(c, 0x78) == REEMOTION_HLE_UNSUPPORTED);
    CHECK(c.gpr[2] == before);
    return k.call(c, 4, {0});
  }));
  intc_device = nullptr;
}

TEST_CASE(
    "EE SIF stop preserves committed data and completion across restart") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    auto &device = intc_device->device;
    auto read = [&](std::uint64_t address) {
      ReEmotionB128 value{};
      REQUIRE(device.read(address, 4, value) == 0);
      return std::uint32_t(value);
    };
    const std::uint32_t cnt[]{0x10000001, 0x500, 0, 0, 1, 2, 3, 4};
    const std::uint32_t end[]{0x70000001, 0x510, 0, 0, 5, 6, 7, 8};
    REQUIRE(device.write(0x1000e010, 4, 0x00200000) == 0);
    REQUIRE(k.call(c, 0x78) == 0);
    REQUIRE(device.receive_sif0(std::as_bytes(std::span(cnt))) == 0);
    CHECK(read(0x1000c000) == 0x10000184);
    CHECK(k.ram[0x500] == 1);
    const auto sequence = c.service_sequence;
    c.gpr[2] = (ReEmotionB128(0xabcdef) << 64) | 0x12345678;
    c.gpr[16] = ReEmotionB128(0x11223344) << 72;
    const auto before = c;
    const auto writes = intc_device->writes;
    REQUIRE(k.call(c, 0x6b) == 0);
    CHECK(read(0x1000c000) == 0x10000084);
    CHECK(read(0x1000c010) == 0x510);
    CHECK(read(0x1000c020) == 0);
    CHECK(read(0x1000e010) == 0x00200000);
    CHECK(intc_device->writes == writes + 1);
    CHECK(device.receive_sif0(std::as_bytes(std::span(end))) == 3);
    CHECK(k.ram[0x500] == 1);
    CHECK(k.ram[0x510] == 0);
    REQUIRE(k.call(c, 0x6b) == 0);
    CHECK(intc_device->writes == writes + 1);
    CHECK(c.gpr[2] == before.gpr[2]);
    CHECK(c.gpr[16] == before.gpr[16]);
    CHECK(c.pc == before.pc);
    CHECK(c.service_sequence == sequence);
    REQUIRE(k.call(c, 0x78) == 0);
    REQUIRE(device.receive_sif0(std::as_bytes(std::span(end))) == 0);
    CHECK(k.ram[0x500] == 1);
    CHECK(k.ram[0x510] == 5);
    CHECK(read(0x1000e010) == 0x00200020);
    REQUIRE(k.call(c, 0x78) == 0);
    REQUIRE(k.call(c, 0x6b) == 0);
    CHECK(read(0x1000e010) == 0x00200020);
    CHECK(read(0x1000f230) == 0);
    CHECK(device.receive_sif0(std::as_bytes(std::span(end))) == 3);
    return k.call(c, 4, {0});
  }));
  intc_device = nullptr;
}

TEST_CASE("EE SIF stop failures do not acknowledge or complete the request") {
  Kernel k;
  IntcDevice device(k.view);
  intc_device = &device;
  k.hle.devices = intc_exports;
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x78) == 0);
    c.gpr[2] = (ReEmotionB128(0xaabbccdd) << 64) | 0x99887766;
    const auto before = c.gpr[2];
    for (auto status : {3u, 99u}) {
      intc_device->read_status = status;
      const auto writes = intc_device->writes;
      CHECK(k.call(c, 0x6b) == (status == 3 ? 3u : 4u));
      CHECK(intc_device->writes == writes);
      intc_device->read_status = 0;
      intc_device->write_status = status;
      CHECK(k.call(c, 0x6b) == (status == 3 ? 3u : 4u));
      ReEmotionB128 control{};
      REQUIRE(intc_device->device.read(0x1000c000, 4, control) == 0);
      CHECK(control == 0x184);
      CHECK(c.gpr[2] == before);
      intc_device->write_status = 0;
    }
    k.hle.devices.write = nullptr;
    const auto reads = intc_device->reads;
    CHECK(k.call(c, 0x6b) == 3);
    CHECK(intc_device->reads == reads);
    k.hle.devices = intc_exports;
    CHECK(k.call(c, unsigned(-0x6b)) == 3); // No SDK interrupt alias exists.
    CHECK(c.gpr[2] == before);
    return k.call(c, 4, {0});
  }));
  intc_device = nullptr;
}

TEST_CASE(
    "EE SIF DMA services translate guest sources and commit replies once") {
  Kernel k;
  runtime::EeDevices device(k.view);
  k.hle.sif_dma = &device;
  struct Peer {
    unsigned calls{}, status{};
    static unsigned accept(void *opaque,
                           std::span<const runtime::SifTransfer> batch) {
      auto &p = *static_cast<Peer *>(opaque);
      ++p.calls;
      if (p.status)
        return p.status;
      REQUIRE(batch.size() == 1);
      CHECK(batch[0].destination == 0x1200);
      CHECK(batch[0].size == 17);
      CHECK(batch[0].attributes == 0x44);
      REQUIRE(batch[0].bytes.size() == 32);
      CHECK(batch[0].bytes[0] == std::byte{0x5a});
      return 0;
    }
  } peer;
  device.bind_sif1({&peer, Peer::accept, nullptr});
  std::memset(k.ram.data() + 0x400, 0x5a, 32);
  const std::uint32_t descriptor[]{0xa0000400, 0x1200, 17, 0x44};
  std::memcpy(k.ram.data() + 0x3400, descriptor, sizeof(descriptor));
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    const auto high = ReEmotionB128(0xaabbccdd) << 64;
    c.gpr[2] = high;
    c.gpr[16] = 0xdeadbeef;
    const auto sequence = c.service_sequence;
    for (auto selector : {0x77u, unsigned(-0x77)}) {
      REQUIRE(k.call(c, selector, {0x3400, 1}) == 0);
      CHECK(std::uint64_t(c.gpr[2]) > 0);
      CHECK((c.gpr[2] & (~ReEmotionB128(0) << 64)) == high);
      CHECK(k.call(c, 0x76, {std::uint32_t(c.gpr[2])}) == 0);
      CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
      CHECK(k.call(c, unsigned(-0x76), {0x76543210}) == 0);
      CHECK(std::uint64_t(c.gpr[2]) == UINT64_MAX);
    }
    for (auto count : {0u, 33u, UINT32_MAX}) {
      CHECK(k.call(c, 0x77, {0x3400, count}) == 0);
      CHECK(std::uint64_t(c.gpr[2]) == 0);
    }
    for (auto address : {0x3401u, 0x01fffffcu, 0x1000c400u}) {
      const auto before = c.gpr[2];
      CHECK(k.call(c, 0x77, {address, 1}) == 3);
      CHECK(c.gpr[2] == before);
    }
    auto *dma = k.hle.sif_dma;
    REQUIRE(dma->write(0x1000e010, 4, 0x40) == 0);
    dma->bind_sif1(
        {nullptr,
         +[](void *, std::span<const runtime::SifTransfer>) { return 99u; },
         nullptr});
    const auto before = c.gpr[2];
    CHECK(k.call(c, 0x77, {0x3400, 1}) == 4);
    CHECK(c.gpr[2] == before);
    ReEmotionB128 completion{};
    REQUIRE(dma->read(0x1000e010, 4, completion) == 0);
    CHECK(completion == 0);
    dma->bind_sif1({});
    CHECK(k.call(c, 0x77, {0x3400, 1}) == 3);
    CHECK(c.gpr[2] == before);
    CHECK(c.service_sequence == sequence);
    CHECK(c.gpr[16] == 0xdeadbeef);
    k.hle.sif_dma = nullptr;
    CHECK(k.call(c, 0x77, {0x3400, 1}) == 3);
    CHECK(k.call(c, 0x76, {1}) == 3);
    return k.call(c, 4, {0});
  }));
  CHECK(peer.calls == 2);
}

TEST_CASE("SIF input polling follows committed sends and preserves completion "
          "on terminal peer failure") {
  for (unsigned mode : {0u, 1u, 2u}) {
    CAPTURE(mode);
    Kernel k;
    runtime::EeDevices device(k.view);
    struct Peer {
      runtime::EeDevices *device;
      unsigned mode, sends{}, polls{};
      static unsigned accept(void *opaque,
                             std::span<const runtime::SifTransfer>) {
        auto &p = *static_cast<Peer *>(opaque);
        ++p.sends;
        return p.mode == 2 ? 3u : 0u;
      }
      static bool poll(void *opaque) {
        auto &p = *static_cast<Peer *>(opaque);
        ++p.polls;
        ReEmotionB128 stat{};
        REQUIRE(p.device->read(0x1000e010, 4, stat) == 0);
        CHECK((stat & 0x40) != 0); // Channel completion precedes peer input.
        return p.mode != 1;
      }
    } peer{&device, mode};
    k.scenario = mode;
    k.hle.sif_dma = &device;
    k.hle.time_sync_owner = &peer;
    k.hle.synchronize_time = Peer::poll;
    device.bind_sif1({&peer, Peer::accept, nullptr});
    const std::uint32_t descriptor[]{0x400, 0x1200, 16, 0x44};
    std::memcpy(k.ram.data() + 0x3400, descriptor, sizeof(descriptor));
    auto executed = k.run([](void *opaque,
                             ReEmotionEeContextV1 &c) -> unsigned {
      auto &k = *static_cast<Kernel *>(opaque);
      c.gpr[3] = 0x77;
      c.gpr[4] = 0x3400;
      c.gpr[5] = 1;
      c.gpr[2] = (ReEmotionB128(0xaabbccdd) << 64) | 0x12345678;
      ReEmotionServiceReplyV1 reply{};
      auto status = reemotion_ee_syscall_v2(&k.hle, &c, 0, &reply);
      CHECK(reply.progress == (k.scenario == 2 ? 0 : 1));
      CHECK(status == (k.scenario == 2 ? 3u : k.scenario == 1 ? 4u : 0u));
      CHECK((c.gpr[2] >> 64) == 0xaabbccdd);
      CHECK(std::uint64_t(c.gpr[2]) == (k.scenario == 2 ? 0x12345678u : 1u));
      if (status)
        return status;
      return k.call(c, 4, {0});
    });
    CHECK(bool(executed) == (mode == 0));
    CHECK(peer.sends == 1);
    CHECK(peer.polls == (mode == 2 ? 0 : 1));
  }
}

TEST_CASE(
    "SDK query fields and semaphore metadata do not override creation counts") {
  Kernel k;
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x3c, {0x4321, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    const uint32_t parameters[]{0xffffffff, 2,          1,
                                0xffffffff, 0x76543210, 0x89abcdef};
    std::memcpy(k.ram.data() + 0x3100, parameters, sizeof(parameters));
    REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
    CHECK(c.gpr[2] == 1);
    CHECK(std::memcmp(k.ram.data() + 0x3100, parameters, sizeof(parameters)) ==
          0);
    CHECK(k.call(c, 0x45, {1}) == 0);
    CHECK(c.gpr[2] == 1);
    CHECK(k.call(c, 0x45, {1}) == 0);
    CHECK(static_cast<int32_t>(c.gpr[2]) == -1);
    const uint32_t invalid[]{0, 2, 3, 0, 0, 0};
    std::memcpy(k.ram.data() + 0x3100, invalid, sizeof(invalid));
    CHECK(k.call(c, 0x40, {0x3100}) == 0);
    CHECK(static_cast<int32_t>(c.gpr[2]) == -1);
    std::memcpy(k.ram.data() + 0x3100, parameters, sizeof(parameters));
    CHECK(k.call(c, 0x40, {0x3100}) == 0);
    CHECK(c.gpr[2] == 2);
    return k.call(c, 4, {0});
  }));
}
TEST_CASE("Priority0 child and opaque thread metadata retain FIFO switching") {
  Kernel k;
  k.scenario = 5;
  const uint32_t descriptor[]{0xffffffff, 0x1040,     0x8000,
                              0x1000,     0x1234,     0,
                              0xffffffff, 0x12345678, 0x87654321};
  std::memcpy(k.ram.data() + 0x3000, descriptor, sizeof(descriptor));
  const uint32_t sema[]{0xffffffff, 1, 0, 0xffffffff, 0x12345678, 0x87654321};
  std::memcpy(k.ram.data() + 0x3100, sema, sizeof(sema));
  auto result = k.run();
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  CHECK(k.child_after == 1);
  CHECK(k.blocked_return == 1);
  CHECK(k.unwind == 2);
  CHECK(k.threads->stats().starts == 1);
}

TEST_CASE("Bounded semaphore waiters preserve FIFO at the thread limit") {
  Kernel k;
  auto body = +[](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    if (c.pc == 0x1040) {
      const auto id = unsigned(c.gpr[4]);
      REQUIRE(k.call(c, 0x44, {unsigned(k.sema)}) == 0);
      // The root removes one middle waiter before signaling the others.
      if (id == 128) {
        CHECK(std::int32_t(c.gpr[2]) == -1);
        ++k.blocked_return;
      } else {
        CHECK(unsigned(c.gpr[2]) == unsigned(k.sema));
        if (k.wake_result == 127)
          ++k.wake_result;
        CHECK(id == ++k.wake_result);
      }
      ++k.child_after;
      return k.call(c, 0x23);
    }
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    REQUIRE(k.call(c, 0x29, {1, 64}) == 0);
    REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
    k.sema = unsigned(c.gpr[2]);
    for (unsigned id = 2; id <= 256; ++id) {
      REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
      REQUIRE(unsigned(c.gpr[2]) == id);
      REQUIRE(k.call(c, 0x22, {id, id}) == 0);
    }
    REQUIRE(k.call(c, 0x20, {0x3000}) == 0);
    CHECK(std::int32_t(c.gpr[2]) == -1);
    REQUIRE(k.call(c, 0x47, {unsigned(k.sema), 0x3400}) == 0);
    unsigned waiting = 0;
    std::memcpy(&waiting, k.ram.data() + 0x340c, sizeof(waiting));
    CHECK(waiting == 255);
    CHECK(k.child_after == 0);
    REQUIRE(k.call(c, 0x2d, {128}) == 0);
    CHECK(k.blocked_return == 1);
    // FIFO resumes at ID2; releasing ID128 must not disturb either neighbor.
    k.wake_result = 1;
    for (unsigned n = 0; n < 254; ++n)
      REQUIRE(k.call(c, 0x42, {unsigned(k.sema)}) == 0);
    CHECK(k.wake_result == 256);
    CHECK(k.child_after == 255);
    REQUIRE(k.call(c, 0x47, {unsigned(k.sema), 0x3400}) == 0);
    std::memcpy(&waiting, k.ram.data() + 0x340c, sizeof(waiting));
    CHECK(waiting == 0);
    return k.call(c, 4, {0});
  };
  REQUIRE(k.run(body));
}

TEST_CASE("Semaphore slots enforce capacity and reinitialize deleted records") {
  Kernel k;
  REQUIRE(k.run([](void *opaque, ReEmotionEeContextV1 &c) -> unsigned {
    auto &k = *static_cast<Kernel *>(opaque);
    REQUIRE(k.call(c, 0x3c, {0, 0x4000, 0x2000, 0x3200, 0x1080}) == 0);
    for (unsigned id = 1; id <= 256; ++id) {
      REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
      REQUIRE(unsigned(c.gpr[2]) == id);
    }
    REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
    CHECK(std::int32_t(c.gpr[2]) == -1);
    // Removing alternate slots leaves their neighbors live and reusable IDs
    // must receive new counts/metadata, without retaining the deleted state.
    for (unsigned id = 2; id <= 256; id += 2) {
      REQUIRE(k.call(c, 0x41, {id}) == 0);
      REQUIRE(unsigned(c.gpr[2]) == id);
      REQUIRE(k.call(c, 0x47, {id, 0x3400}) == 0);
      CHECK(std::int32_t(c.gpr[2]) == -1);
    }
    const std::uint32_t parameters[]{0, 3, 2, 0, 0x12345678, 0x87654321};
    std::memcpy(k.ram.data() + 0x3100, parameters, sizeof(parameters));
    for (unsigned id = 2; id <= 256; id += 2) {
      REQUIRE(k.call(c, 0x40, {0x3100}) == 0);
      REQUIRE(unsigned(c.gpr[2]) == id);
    }
    for (unsigned id = 1; id <= 256; ++id) {
      REQUIRE(k.call(c, 0x47, {id, 0x3400}) == 0);
      REQUIRE(unsigned(c.gpr[2]) == id);
      std::array<std::uint32_t, 6> fields{};
      std::memcpy(fields.data(), k.ram.data() + 0x3400, sizeof(fields));
      const std::array<std::uint32_t, 6> expected =
          id % 2 ? std::array<std::uint32_t, 6>{0, 1, 0, 0, 0, 0}
                 : std::array<std::uint32_t, 6>{2, 3,          2,
                                                0, 0x12345678, 0x87654321};
      CHECK(fields == expected);
    }
    for (unsigned id : {0u, 257u, UINT32_MAX}) {
      REQUIRE(k.call(c, 0x47, {id, 0x3400}) == 0);
      CHECK(std::int32_t(c.gpr[2]) == -1);
    }
    return k.call(c, 4, {0});
  }));
}
