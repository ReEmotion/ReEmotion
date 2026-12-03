#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "parallel_tasks.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include <array>
#include <atomic>
#include <doctest/doctest.h>
#include <latch>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
#include <mutex>
#include <thread>

using namespace reemotion;
namespace {
void word(std::vector<std::byte> &bytes, std::uint32_t value) {
  for (std::uint32_t shift = 0; shift != 32; shift += 8)
    bytes.push_back(std::byte(value >> shift));
}
ir::Module ee_module() {
  ir::SourceImage image;
  // Force outlining while keeping this fixture independent of PS2DEV.
  for (std::uint32_t i = 0; i < 1100; ++i)
    word(image.bytes, 0x25080001); // addiu r8,r8,1
  word(image.bytes, 0x03e00008);   // jr r31
  word(image.bytes, 0);
  const auto length = static_cast<std::uint32_t>(image.bytes.size());
  image.regions.push_back({0x1000, length, 0, length, 7, 4, 0x1000});
  const ir::CodeRange range{0x1000, length};
  auto module = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(module);
  return std::move(*module);
}
iop::Module iop_module() {
  // Minimal relocatable IRX: ELF header, null/.iopmod/.text sections,
  // module identity and three raw instructions. No host toolchain is needed.
  std::vector<std::byte> bytes(0xdc);
  auto put = [&](std::uint32_t at, std::uint32_t value) {
    for (std::uint32_t n = 0; n < 4; ++n)
      bytes[at + n] = std::byte(value >> (n * 8));
  };
  put(0, 0x464c457f);
  put(4, 0x00010101);
  put(16, 0x0008ff80);
  put(20, 1);
  put(32, 52);
  put(40, 52);
  put(44, 40U << 16);
  put(48, 3);
  put(52 + 40 + 4, 0x70000080);
  put(52 + 40 + 16, 0xb0);
  put(52 + 40 + 20, 32);
  put(52 + 80 + 4, 1);
  put(52 + 80 + 8, 6);
  put(52 + 80 + 16, 0xd0);
  put(52 + 80 + 20, 12);
  put(52 + 80 + 32, 4);
  put(0xb0, 0xffffffff);
  bytes[0xb0 + 26] = std::byte{'t'};
  put(0xd0, 0x24020007); // addiu v0,r0,7
  put(0xd4, 0x03e00008); // jr r31
  auto module = iop::read_irx(bytes);
  REQUIRE_MESSAGE(module, (module ? "" : module.error().message));
  return std::move(*module);
}
ps2::VuBlock vu_block() {
  std::vector<std::byte> micro;
  word(micro, 0x8000033c); // lower NOP
  word(micro, 0x400002ff); // upper NOP/E
  word(micro, 0x8000033c);
  word(micro, 0x000002ff);
  micro.resize(4096);
  auto block = ps2::build_vu_block(micro, 0);
  REQUIRE(block);
  return std::move(*block);
}
std::vector<std::byte>
link(const std::vector<std::vector<std::byte>> &objects) {
  std::vector<std::span<const std::byte>> views;
  for (const auto &object : objects)
    views.emplace_back(object);
  auto package = aot::link_objects(views);
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  return std::move(*package);
}
} // namespace

TEST_CASE("Bounded compiler admission overlaps workers and drains in order") {
  if (aot::detail::compilation_threads(2, 3) < 2)
    return; // A one-CPU affinity mask cannot exercise simultaneous workers.
  std::latch started(2), third_done(1);
  std::binary_semaphore first(0), second(0);
  std::atomic<std::uint32_t> active{}, prepared{};
  std::array<std::uint32_t, 3> completion{};
  std::uint32_t completed = 0;
  std::mutex mutex;
  const auto producer = std::this_thread::get_id();
  aot::detail::BoundedTasks tasks(2);
  for (std::uint32_t id = 0; id < 3; ++id) {
    tasks.submit([&, id] {
      CHECK(std::this_thread::get_id() == producer);
      ++prepared;
      return [&, id] {
        CHECK(std::this_thread::get_id() != producer);
        ++active;
        if (id < 2) {
          started.count_down();
          (id == 0 ? first : second).acquire();
        }
        {
          std::lock_guard lock(mutex);
          completion[completed++] = id;
        }
        --active;
        if (id == 2)
          third_done.count_down();
      };
    });
    if (id == 1) {
      started.wait();
      CHECK(active == 2);
      CHECK(prepared == 2);
      second.release(); // Admit the third unit while unit zero remains live.
    }
  }
  third_done.wait();
  first.release();
  tasks.wait();
  CHECK(completion == std::array<std::uint32_t, 3>{1, 2, 0});
  CHECK(active == 0);
}

TEST_CASE("Compiler diagnostics are task-local and destruction drains tasks") {
  std::array<std::string, 8> errors;
  std::atomic<std::uint32_t> finished{};
  {
    aot::detail::BoundedTasks tasks(aot::detail::compilation_threads(2, 8));
    for (std::uint32_t id = 0; id < errors.size(); ++id)
      tasks.submit([&, id] {
        return [&, id] {
          CHECK(aot::detail::active_task_diagnostic == nullptr);
          aot::detail::TaskDiagnosticScope scope(errors[id]);
          *aot::detail::active_task_diagnostic = "unit " + std::to_string(id);
          std::string nested;
          {
            aot::detail::TaskDiagnosticScope inner(nested);
            *aot::detail::active_task_diagnostic = "nested";
          }
          CHECK(aot::detail::active_task_diagnostic == &errors[id]);
          CHECK(nested == "nested");
          ++finished;
        };
      });
  }
  CHECK(finished == errors.size());
  for (std::uint32_t id = 0; id < errors.size(); ++id)
    CHECK(errors[id] == "unit " + std::to_string(id));
}

TEST_CASE(
    "Serial and parallel ThinLTO preserve EE IOP VU objects and final IR") {
  const auto ee = ee_module();
  const std::array iop = {iop_module()};
  const std::array vu = {vu_block()};
  aot::LoweringOptions options;
  options.optimization = aot::LlvmOptimization::o3;
  options.threads = 1;
  auto serial = aot::compile_module_to_objects(ee, options, {}, vu, iop);
  REQUIRE_MESSAGE(serial, (serial ? "" : serial.error().message));
  options.threads = 2;
  auto parallel = aot::compile_module_to_objects(ee, options, {}, vu, iop);
  REQUIRE_MESSAGE(parallel, (parallel ? "" : parallel.error().message));
  CHECK(serial->size() >= 4); // helper plus three independent guest domains
  CHECK(*serial == *parallel);
  CHECK(link(*serial) == link(*parallel));
  options.threads = 1;
  auto serial_ir =
      aot::compile_module_to_thinlto_llvm(ee, options, {}, vu, iop);
  REQUIRE_MESSAGE(serial_ir, (serial_ir ? "" : serial_ir.error().message));
  options.threads = 2;
  auto parallel_ir =
      aot::compile_module_to_thinlto_llvm(ee, options, {}, vu, iop);
  REQUIRE_MESSAGE(parallel_ir,
                  (parallel_ir ? "" : parallel_ir.error().message));
  CHECK(*serial_ir == *parallel_ir);
  std::uint32_t metadata_owners = 0;
  for (const auto &text : *parallel_ir) {
    llvm::LLVMContext context;
    llvm::SMDiagnostic error;
    auto module = llvm::parseAssemblyString(text, error, context);
    REQUIRE(module);
    CHECK_FALSE(llvm::verifyModule(*module, &llvm::errs()));
    metadata_owners +=
        text.find("section \".reemotion.guest\"") != std::string::npos;
  }
  CHECK(metadata_owners == 1);
}
