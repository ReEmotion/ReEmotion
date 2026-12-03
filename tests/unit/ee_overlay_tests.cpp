#include "compiler_fixture.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/aot/ee_program.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/file_io.hpp"
#include "serial_state.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <sys/mman.h>

namespace {
using namespace reemotion;
std::uint32_t word(std::span<const std::byte> bytes, std::size_t offset) {
  REQUIRE(offset + 4 <= bytes.size());
  std::uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i)
    value |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (8 * i);
  return value;
}
void publish(const std::filesystem::path &path,
             std::span<const std::byte> bytes) {
  auto result = support::file_io::publish(path, bytes);
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
}
std::uint32_t entry_symbol(const aot::Ps2Elf &elf) {
  for (std::size_t i = 0; i < elf.sections().size(); ++i) {
    const auto &section = elf.sections()[i];
    if (section.type != 2)
      continue;
    REQUIRE(section.entry_size == 16);
    REQUIRE(section.link < elf.sections().size());
    auto symbols = elf.section_data(i), names = elf.section_data(section.link);
    REQUIRE(symbols);
    REQUIRE(names);
    for (std::size_t p = 0; p + 16 <= symbols->size(); p += 16) {
      auto index = word(*symbols, p);
      REQUIRE(index < names->size());
      const char *name = reinterpret_cast<const char *>(names->data() + index);
      REQUIRE(std::memchr(name, 0, names->size() - index));
      if (std::string_view(name) == "serial_overlay_entry")
        return word(*symbols, p + 4);
    }
  }
  FAIL("Grouped EE fixture has no overlay entry symbol");
  return 0;
}
class Mapping {
  void *base_;
  std::size_t bytes_;

public:
  explicit Mapping(std::size_t bytes)
      : base_(::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)),
        bytes_(bytes) {
    REQUIRE(base_ != MAP_FAILED);
  }
  ~Mapping() { ::munmap(base_, bytes_); }
  Mapping(const Mapping &) = delete;
  Mapping &operator=(const Mapping &) = delete;
  std::uint8_t *data() { return static_cast<std::uint8_t *>(base_); }
};
} // namespace

TEST_CASE("EE discovery preserves ERET as an unsupported boundary") {
  using namespace reemotion;
  ir::SourceImage source;
  // A valid ordinary entry and an independently evidenced exception-return
  // root.
  const std::array words{0x24020007u, 0x03e00008u, 0u, 0x42000018u};
  for (auto value : words)
    for (unsigned i = 0; i < 4; ++i)
      source.bytes.push_back(std::byte(value >> (8 * i)));
  source.regions.push_back({0x100000, 16, 0, 16, 5, 4, 0x100000});
  const std::array roots{0x100000u, 0x10000cu};
  std::vector<aot::EeDiscoveryBoundary> boundaries;
  auto image =
      aot::discover_ee_image(source, roots, {}, "boundary", boundaries, 64);
  REQUIRE(image);
  REQUIRE(image->module.instructions.size() == 3);
  CHECK(std::none_of(
      image->module.instructions.begin(), image->module.instructions.end(),
      [](const auto &i) { return i.opcode == ps2::EeOpcode::ERET; }));
  CHECK(std::any_of(boundaries.begin(), boundaries.end(), [](const auto &b) {
    return b.pc == 0x10000c && b.message.find("ERET") != std::string::npos;
  }));
  auto objects = test::compile_objects(image->module);
  REQUIRE_MESSAGE(objects, (objects ? "" : objects.error().message));
  // The original bytes remain untouched for precise raw-memory rejection.
  CHECK(word(image->module.image.bytes, 12) == 0x42000018u);
  const std::array only_eret{0x10000cu};
  CHECK_FALSE(aot::discover_ee_image(source, only_eret, {}, "unsupported",
                                     boundaries, 64));
}

TEST_CASE("Grouped EE overlays select current native versions and resume after "
          "uncompiled code") {
  const char *path = std::getenv("REEMOTION_TEST_EE_ELF");
  REQUIRE(path);
  const auto directory = std::filesystem::path(path).parent_path();
  auto elf = aot::read_ps2_elf(path);
  REQUIRE(elf);
  const auto entry = entry_symbol(*elf);
  std::vector<std::byte> bytes(elf->file_bytes().begin(),
                               elf->file_bytes().end());
  for (unsigned i = 0; i < 4; ++i)
    bytes[24 + i] = std::byte((entry >> (8 * i)) & 255);
  const auto startup = directory / "overlay-startup.elf";
  publish(startup, bytes);

  aot::EeProgramOptions discovery;
  for (const auto *name : {"overlay-v1.bin", "overlay-v2.bin"})
    discovery.overlays.push_back({directory / name, 0x80000, {0x80000}});
  auto program = aot::read_ee_program(startup, discovery);
  REQUIRE_MESSAGE(program, (program ? "" : program.error().message));
  REQUIRE(program->images.size() == 3);
  std::vector<ir::Module> overlays;
  for (std::size_t i = 1; i < program->images.size(); ++i) {
    auto &module = program->images[i].module;
    CHECK(module.entry_pc == 0x80000);
    REQUIRE(module.instructions.size() == 3);
    CHECK(module.instructions[0].source_encoding ==
          (i == 1 ? 0x24020015 : 0x2402002a));
    overlays.push_back(module);
  }
  auto wire = aot::serialize_ee_program(*program);
  REQUIRE(wire);
  publish(directory / "overlay.ps2ir", *wire);
  auto text = aot::format_ee_program(*program, false);
  REQUIRE(text);
  publish(directory / "overlay.ir", std::as_bytes(std::span(*text)));
  // Compile the standalone collection, not the original guest ELF or paths.
  auto restored = aot::parse_ee_program(*wire);
  REQUIRE(restored);
  auto &module = restored->images.front().module;
  const ir::ProfileBindings bindings{module.id, module.semantic_profile_id,
                                     module.timing_profile_id, module.image.id};
  aot::LoweringOptions lowering{aot::LlvmOptimization::o3};
  lowering.threads = 1;
  auto objects = reemotion::test::compile_objects(module, lowering, bindings,
                                                  {}, {}, overlays);
  REQUIRE_MESSAGE(objects, (objects ? "" : objects.error().message));
  std::vector<std::span<const std::byte>> inputs;
  for (const auto &object : *objects)
    inputs.emplace_back(object);
  auto package = aot::link_objects(inputs);
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  publish(directory / "overlay.host.elf", *package);

  std::ifstream expected_file(std::filesystem::path(__FILE__).parent_path() /
                              "../homebrew/homebrew-ee/overlay-expected.txt");
  REQUIRE(expected_file);
  std::string expected, line;
  while (std::getline(expected_file, line))
    expected += line + "\r\n";
  auto automatic = runtime::execute_serial_package(*package);
  REQUIRE_MESSAGE(automatic, (automatic ? "" : automatic.error().message));
  INFO(automatic->output);
  CHECK(automatic->output == expected);
  CHECK(automatic->exit_code == 0);
  CHECK(automatic->used_interpreter);
  CHECK(automatic->interpreted_retired >= 3);
  CHECK(automatic->ee_overlay_native_entries == 3);
  CHECK(automatic->ee_native_entries > automatic->ee_overlay_native_entries);
  runtime::SerialOptions options;
  options.engine = runtime::SerialEngine::interpreter;
  auto interpreted = runtime::execute_serial_package(*package, options);
  REQUIRE_MESSAGE(interpreted,
                  (interpreted ? "" : interpreted.error().message));
  CHECK(interpreted->output == expected);
  CHECK(interpreted->exit_code == 0);
  CHECK(interpreted->ee_native_entries == 0);
  CHECK(interpreted->ee_overlay_native_entries == 0);
  CHECK(std::memcmp(&automatic->context, &interpreted->context,
                    sizeof(automatic->context)) == 0);
  CHECK(automatic->clock.cost_units == interpreted->clock.cost_units);
  CHECK(automatic->context.service_sequence == 1);
  REQUIRE(automatic->code_capture);

  runtime::SerialOptions collecting;
  collecting.code_capture = runtime::EeCodeCaptureOptions{directory / "ee"};
  auto observed = runtime::execute_serial_package(*package, collecting);
  REQUIRE_MESSAGE(observed, (observed ? "" : observed.error().message));
  CHECK(observed->output == expected);
  CHECK(observed->clock.cost_units == automatic->clock.cost_units);
  REQUIRE(observed->code_capture);
  CHECK_FALSE(observed->code_capture->truncated);
  auto capture_bytes = support::file_io::read(observed->code_capture->paths[0]);
  REQUIRE(capture_bytes);
  auto saved_file = support::parse_ee_code_file(*capture_bytes);
  REQUIRE(saved_file);
  REQUIRE(saved_file->origins.size() == 2);
  CHECK(saved_file->origins[0].pc == 0x80000);
  CHECK(saved_file->origins[1].pc == 0x90000);
  auto capture = std::optional(
      support::ee_code_capture(*saved_file, saved_file->origins[0]));
  REQUIRE(capture->elf_hash);
  CHECK(*capture->elf_hash == support::memory_hash(bytes));
  CHECK(capture->startup_entry == entry);
  REQUIRE(capture->records.size() == 1);
  CHECK(capture->records[0].pc == 0x80000);
  CHECK(capture->records[0].bytes.size() == 12);
  CHECK(word(capture->records[0].bytes, 0) == 0x2402003f);

  // Mapping control lacks its initialization prefix; ERET, a JR without its
  // captured slot and an unknown word have no compilable entry atom. Retain
  // these bytes without failing compilation or publishing a native entry.
  for (const auto encoding :
       {0x42000002U, 0x40855000U, 0x42000018U, 0x03e00008U, 0x4c000000U}) {
    auto mapping_capture = *capture;
    auto &record = mapping_capture.records[0];
    record.bytes.resize(4);
    for (unsigned i = 0; i < 4; ++i)
      record.bytes[i] = std::byte(encoding >> (8 * i));
    record.hash = support::memory_hash(record.bytes);
    auto encoded = support::encode_ee_code_capture(mapping_capture);
    REQUIRE(encoded);
    const auto input = directory / "mapping-capture.eec";
    publish(input, *encoded);
    auto separate = *program;
    const std::array paths{input};
    auto imported = aot::append_ee_code_captures(separate, paths);
    REQUIRE(imported);
    CHECK(*imported == 0);
    CHECK(separate.images.size() == program->images.size());
    CHECK(aot::serialize_ee_program(separate));
    CHECK(std::filesystem::exists(input));
  }

  auto importing = discovery;
  importing.code_captures.push_back(observed->code_capture->paths[0]);
  auto expanded = aot::read_ee_program(startup, importing);
  REQUIRE_MESSAGE(expanded, (expanded ? "" : expanded.error().message));
  REQUIRE(expanded->images.size() == 4);
  auto expanded_wire = aot::serialize_ee_program(*expanded);
  REQUIRE(expanded_wire);
  auto independent = aot::parse_ee_program(*expanded_wire);
  REQUIRE(independent);
  std::vector<ir::Module> captured_overlays;
  for (std::size_t i = 1; i < independent->images.size(); ++i)
    captured_overlays.push_back(independent->images[i].module);
  auto rebuilt =
      reemotion::test::compile_objects(independent->images[0].module, lowering,
                                       bindings, {}, {}, captured_overlays);
  REQUIRE_MESSAGE(rebuilt, (rebuilt ? "" : rebuilt.error().message));
  inputs.clear();
  for (const auto &object : *rebuilt)
    inputs.emplace_back(object);
  auto expanded_package = aot::link_objects(inputs);
  REQUIRE(expanded_package);
  publish(directory / "overlay-captured.host.elf", *expanded_package);
  auto accelerated = runtime::execute_serial_package(*expanded_package);
  REQUIRE_MESSAGE(accelerated,
                  (accelerated ? "" : accelerated.error().message));
  CHECK(accelerated->output == expected);
  CHECK(accelerated->ee_overlay_native_entries == 5);
  CHECK(accelerated->clock.cost_units == automatic->clock.cost_units);
  CHECK(std::memcmp(&accelerated->context, &automatic->context,
                    sizeof(automatic->context)) == 0);

  // Completed evidence is still published on an instruction-limit failure.
  collecting.engine = runtime::SerialEngine::interpreter;
  collecting.interpreter.instruction_limit = 1;
  auto limited = runtime::execute_serial_package(*package, collecting);
  REQUIRE_FALSE(limited);
  CHECK(limited.error().kind == runtime::SerialErrorKind::execution);
  std::uint32_t retained = 0;
  for (const auto &session :
       std::filesystem::directory_iterator(observed->code_capture->directory)) {
    auto data = support::file_io::read(session.path());
    REQUIRE(data);
    auto saved = support::parse_ee_code_file(*data);
    REQUIRE(saved);
    retained += !saved->origins.empty();
  }
  CHECK(retained >= 2);
  std::stop_source cancel;
  cancel.request_stop();
  collecting.stop = cancel.get_token();
  auto stopped = runtime::execute_serial_package(*package, collecting);
  REQUIRE_FALSE(stopped);
  CHECK(stopped.error().kind == runtime::SerialErrorKind::stopped);
}

TEST_CASE(
    "A retained native frame rejects code changed by its clock provider") {
  // The first branch's quota call retains the native caller. The provider
  // writes the upcoming target through RAM, as cooperative guest work could.
  constexpr std::array<std::uint32_t, 7> words{0x24040001, 0x10000002, 0,  0,
                                               0x24040002, 0x24030004, 0xc};
  ir::SourceImage source;
  for (auto w : words)
    for (unsigned i = 0; i < 4; ++i)
      source.bytes.push_back(std::byte((w >> (8 * i)) & 255));
  source.regions.push_back(
      {0x1000, sizeof(words), 0, sizeof(words), 7, 4, 0x1000});
  const ir::CodeRange range{0x1000, sizeof(words)};
  auto module = ir::lift_image(std::move(source), 0x1000, {&range, 1});
  REQUIRE(module);
  auto objects =
      reemotion::test::compile_objects(*module, {aot::LlvmOptimization::o3});
  REQUIRE_MESSAGE(objects, (objects ? "" : objects.error().message));
  std::vector<std::span<const std::byte>> inputs;
  for (const auto &object : *objects)
    inputs.emplace_back(object);
  auto package = aot::link_objects(inputs);
  REQUIRE(package);
  const auto read = +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t,
                        unsigned __int128 *) -> std::uint32_t { return 3; };
  const auto write =
      +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t, std::uint64_t,
          std::uint64_t) -> std::uint32_t { return 3; };
  struct Observation {
    std::uint32_t calls{};
  } observed;
  const auto clock = +[](ReEmotionMachineV1 *machine) -> std::uint32_t {
    ++static_cast<Observation *>(machine->clock_service)->calls;
    constexpr std::uint32_t replacement = 0x2404002a;
    for (unsigned i = 0; i < 4; ++i)
      machine->memory->ram[0x1010 + i] = replacement >> (8 * i);
    machine->ee_next_boundary_fp8 = UINT64_MAX;
    return 0;
  };
  auto loaded = runtime::load_host_package(*package, {read, write, clock},
                                           runtime::default_hle_exports());
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  Mapping ram(REEMOTION_STUB_RAM_BYTES), scratch(REEMOTION_STUB_SPR_BYTES);
  std::memcpy(ram.data() + 0x1000, module->image.bytes.data(),
              module->image.bytes.size());
  TestMemoryView memory(ram.data(), scratch.data());
  ReEmotionEeContextV1 cpu{};
  cpu.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  cpu.struct_bytes = sizeof(cpu);
  cpu.state_features = 1;
  cpu.context_id = 7;
  cpu.lifecycle_generation = 9;
  cpu.pc = 0x1000;
  ReEmotionHleMachine hle{&cpu, 7, 9};
  auto cache = runtime::EeCodeCache::create(memory, loaded->ee_blocks());
  REQUIRE(cache);
  ReEmotionMachineV1 machine{
      &memory, &hle, 0, 1, &observed, 0, nullptr, 0, &(*cache)->state(), 0};
  CHECK(loaded->entry()(&machine, &cpu) == REEMOTION_HLE_DISPATCH);
  CHECK(observed.calls == 1);
  CHECK(cpu.pc == 0x1010);
  CHECK(cpu.control_flags == 0);
  CHECK(cpu.gpr[4] == 1);
  CHECK(cpu.service_sequence == 0);
  CHECK_FALSE(hle.terminated);
  const auto accepted = machine.ee_cost_fp8;
  CHECK(accepted > 0);
  interpreter::Environment environment;
  environment.memory = &memory;
  environment.mmio = {read, write, clock};
  environment.hle_machine = &hle;
  environment.syscall = reemotion_ee_syscall_v2;
  environment.machine = &machine;
  auto result = interpreter::execute_memory(loaded->guest_image(), cpu,
                                            environment, {20});
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  CHECK(result->reason == interpreter::ExitReason::terminated);
  CHECK(hle.exit_code == 42);
  CHECK(cpu.service_sequence == 1);
  CHECK(result->retired == 3);
  CHECK(machine.ee_cost_fp8 > accepted);
  CHECK(observed.calls == 1);
}

TEST_CASE(
    "Content-addressed EE AOT binds one native body at different guest bases") {
  const auto lift = [](std::span<const std::uint32_t> words, std::uint32_t id,
                       std::uint32_t start, bool relative) {
    ir::SourceImage image;
    image.id = id;
    image.runtime_capture = image.relocatable = relative;
    for (const auto w : words)
      for (unsigned i = 0; i < 4; ++i)
        image.bytes.push_back(std::byte(w >> (8 * i)));
    const auto size = static_cast<std::uint32_t>(image.bytes.size());
    image.regions.push_back({start, size, 0, size, 7, 4, start});
    const ir::CodeRange range{start, size};
    const std::array relative_ranges{ir::CodeRange{0, 40},
                                     ir::CodeRange{40, size - 40}};
    auto module = ir::lift_image(
        std::move(image), start,
        relative ? std::span<const ir::CodeRange>(relative_ranges)
                 : std::span<const ir::CodeRange>(&range, 1),
        {id, 1, 1, id});
    REQUIRE(module);
    return std::move(*module);
  };
  constexpr std::array startup_words{0x24030004U, 0x0000000cU};
  constexpr std::array relative_words{
      0x03e08025U, // or s0,ra,zero
      0x04110003U, // bal +3: offset20, link offset12
      0x24020005U, // slot: v0=5
      0x0200f825U, // restore outer ra
      0x03e00008U, // return through ra
      0x25290001U, // slot and local target: t1++
      0x00491021U, // v0 += t1
      0x03e04025U, // t0 = actual link PC
      0x03e00008U, 0U,
      0x0c004000U, // JAL: encoded absolute low target0x10000
      0x240a0009U, // slot: t2=9
      0x02000008U, 0U};
  auto startup = lift(startup_words, 1, 0x1000, false);
  auto relative = lift(relative_words, 2, 0, true);
  auto wire = ir::serialize_module(relative, {2, 1, 1, 2});
  REQUIRE(wire);
  auto restored = ir::parse_module(*wire, {2, 1, 1, 2});
  REQUIRE(restored);
  CHECK(restored->image.relocatable);
  auto syscall_words = relative_words;
  syscall_words[11] =
      0x0000000c; // JAL delay slot: unsupported syscall selector.
  auto syscall_source = lift(syscall_words, 3, 0, true);
  std::vector<std::uint32_t> long_words(600, 0x24420001); // addiu v0,v0,1
  long_words.push_back(0x03e00008);
  long_words.push_back(0);
  auto long_source = lift(long_words, 4, 0, true);
  const std::array additional{*restored, syscall_source, long_source};
  auto objects = reemotion::test::compile_objects(
      startup, {aot::LlvmOptimization::o3}, {}, {}, {}, additional);
  REQUIRE_MESSAGE(objects, (objects ? "" : objects.error().message));
  std::vector<std::span<const std::byte>> inputs;
  for (const auto &object : *objects)
    inputs.emplace_back(object);
  auto bytes = aot::link_objects(inputs);
  REQUIRE_MESSAGE(bytes, (bytes ? "" : bytes.error().message));
  const auto read = +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t,
                        unsigned __int128 *) -> std::uint32_t { return 3; };
  const auto write =
      +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t, std::uint64_t,
          std::uint64_t) -> std::uint32_t { return 3; };
  struct Checkpoint {
    std::uint32_t base{}, calls{};
  } checkpoint;
  const auto clock = +[](ReEmotionMachineV1 *m) -> std::uint32_t {
    auto &p = *static_cast<Checkpoint *>(m->clock_service);
    ++p.calls;
    const std::uint32_t changed = 0x25290002; // upcoming t1++ becomes t1+=2
    for (unsigned i = 0; i < 4; ++i)
      m->memory->ram[p.base + 20 + i] = changed >> (8 * i);
    m->ee_next_boundary_fp8 = UINT64_MAX;
    return 0;
  };
  auto loaded = runtime::load_host_package(*bytes, {read, write, clock},
                                           runtime::default_hle_exports());
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  const auto relative_count =
      std::count_if(loaded->ee_blocks().begin(), loaded->ee_blocks().end(),
                    [](const auto &b) { return b.relative; });
  REQUIRE(relative_count >= 3);
  Mapping ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  TestMemoryView memory(ram.data(), spr.data());
  constexpr std::array bases{0x80000U, 0x90000U, 0x20080000U, 0x80080000U,
                             0x70000100U};
  for (const auto base : bases) {
    auto *destination = base == 0x70000100U ? spr.data() + 0x100
                                            : ram.data() + (base & 0x1fffffffU);
    std::memcpy(destination, relative.image.bytes.data(),
                relative.image.bytes.size());
  }
  std::memcpy(ram.data() + 0xa0000, syscall_source.image.bytes.data(),
              syscall_source.image.bytes.size());
  for (const auto base : {0xc0000U, 0xd0000U})
    std::memcpy(ram.data() + base, long_source.image.bytes.data(),
                long_source.image.bytes.size());
  auto cache = runtime::EeCodeCache::create(memory, loaded->ee_blocks());
  REQUIRE(cache);
  runtime::EeRelativeNativeEntry shared_native = nullptr;
  for (const auto base : bases) {
    CAPTURE(base);
    for (const auto offset : {0U, 40U}) {
      CAPTURE(offset);
      ReEmotionEeContextV1 cpu{};
      cpu.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      cpu.struct_bytes = sizeof(cpu);
      cpu.state_features = 1;
      cpu.context_id = cpu.lifecycle_generation = 1;
      cpu.pc = base + offset;
      cpu.gpr[31] = cpu.gpr[16] = 0x1200;
      cpu.gpr[9] = 6;
      auto reference = cpu;
      ReEmotionMachineV1 machine{
          &memory, nullptr, 0, UINT64_MAX,         nullptr,
          0,       nullptr, 0, &(*cache)->state(), 0};
      const auto *candidate = (*cache)->find(cpu.pc);
      REQUIRE(candidate);
      CHECK(candidate->relative);
      CHECK(candidate->source.size() == relative.image.bytes.size());
      if (!shared_native)
        shared_native = candidate->relative_entry;
      CHECK(candidate->relative_entry ==
            shared_native); // Same host body, every base/entry.
      CHECK((*cache)->execute(*candidate, machine, cpu) ==
            REEMOTION_RUNTIME_DISPATCH);
      const auto target =
          offset ? ((base + 44U) & 0xf0000000U) | 0x10000U : 0x1200U;
      CHECK(cpu.pc == target);
      if (!offset) {
        CHECK(cpu.gpr[2] == 12);
        CHECK(cpu.gpr[8] ==
              std::uint64_t(std::int64_t(std::int32_t(base + 12))));
        CHECK(cpu.gpr[9] == 8);
      } else {
        CHECK(cpu.gpr[10] == 9);
        CHECK(cpu.gpr[31] ==
              std::uint64_t(std::int64_t(std::int32_t(base + 48))));
      }
      interpreter::RunOptions options;
      options.return_pc = target;
      options.instruction_limit = 100;
      interpreter::Environment environment;
      environment.memory = &memory;
      environment.mmio = {read, write, clock};
      environment.machine = &machine;
      // Resolve native's completed indirect boundary without another effect.
      const auto accepted = machine.ee_cost_fp8;
      auto normalized = interpreter::execute_memory(loaded->guest_image(), cpu,
                                                    environment, options);
      REQUIRE(normalized);
      CHECK(normalized->retired == 0);
      CHECK(machine.ee_cost_fp8 == accepted);
      ReEmotionMachineV1 interpreted_machine{
          &memory, nullptr, 0, UINT64_MAX,         nullptr,
          0,       nullptr, 0, &(*cache)->state(), 0};
      environment.machine = &interpreted_machine;
      auto interpreted = interpreter::execute_memory(
          loaded->guest_image(), reference, environment, options);
      REQUIRE_MESSAGE(interpreted,
                      (interpreted ? "" : interpreted.error().message));
      CHECK(interpreted->reason == interpreter::ExitReason::dispatch);
      CHECK(std::memcmp(&reference, &cpu, sizeof(cpu)) == 0);
      CHECK(interpreted_machine.ee_cost_fp8 == machine.ee_cost_fp8);
    }
  }
  CHECK_FALSE((*cache)->find(0xfffffff0));
  CHECK_FALSE((*cache)->find(0x10000000));
  // More than512 guest instructions require partitioned native regions.
  // The binding/base must survive their musttail transfers at either base.
  for (const auto base : {0xc0000U, 0xd0000U}) {
    ReEmotionEeContextV1 large{};
    large.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    large.struct_bytes = sizeof(large);
    large.state_features = 1;
    large.context_id = large.lifecycle_generation = 1;
    large.pc = base;
    large.gpr[31] = 0x1200;
    ReEmotionMachineV1 large_machine{
        &memory, nullptr, 0, UINT64_MAX,         nullptr,
        0,       nullptr, 0, &(*cache)->state(), 0};
    const auto *large_entry = (*cache)->find(base);
    REQUIRE(large_entry);
    CHECK(large_entry->relative);
    // Force instruction validation in every region, so a lost base cannot
    // accidentally pass a straight-line arithmetic-only observation.
    REQUIRE((*cache)->prepare_write(1, base, long_source.image.bytes.size()));
    CHECK((*cache)->execute(*large_entry, large_machine, large) ==
          REEMOTION_RUNTIME_DISPATCH);
    CHECK(large.pc == 0x1200);
    CHECK(large.gpr[2] == 600);
    CHECK(large_machine.ee_cost_fp8 == 5418);
  }
  // Failure in a relocated JAL slot retains direct-branch flags and its
  // actual PC/target. Only the link instruction is committed and charged.
  ReEmotionEeContextV1 delayed{};
  delayed.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  delayed.struct_bytes = sizeof(delayed);
  delayed.state_features = 1;
  delayed.context_id = delayed.lifecycle_generation = 1;
  delayed.pc = 0xa0028;
  delayed.gpr[3] = 0x7fffffff;
  ReEmotionHleMachine delayed_hle{&delayed, 1, 1};
  ReEmotionMachineV1 delayed_machine{
      &memory, &delayed_hle, 0, UINT64_MAX,         nullptr,
      0,       nullptr,      0, &(*cache)->state(), 0};
  const auto *delayed_entry = (*cache)->find(delayed.pc);
  REQUIRE(delayed_entry);
  CHECK((*cache)->execute(*delayed_entry, delayed_machine, delayed) ==
        REEMOTION_RUNTIME_UNSUPPORTED);
  CHECK(delayed.pc == 0xa002c);
  CHECK(delayed.control_flags == 3);
  CHECK(delayed.branch_pc == 0xa0028);
  CHECK(delayed.captured_target == 0x10000);
  CHECK(delayed.gpr[31] == 0xa0030);
  CHECK(delayed_machine.ee_cost_fp8 == 9);
  // A malformed binding rejects before cloning state or charging work.
  const auto *bound = (*cache)->find(0x80000);
  REQUIRE(bound);
  for (const auto binding :
       std::array{ReEmotionEeBindingV1{0x80001, 56, 0, 0},
                  ReEmotionEeBindingV1{0x80000, 52, 0, 0},
                  ReEmotionEeBindingV1{0x80000, 56, 56, 0},
                  ReEmotionEeBindingV1{0x80000, 56, 4, 0},
                  ReEmotionEeBindingV1{0x80000, 56, 0, 1},
                  ReEmotionEeBindingV1{0xfffffff0, 56, 0, 0}}) {
    ReEmotionEeContextV1 untouched{};
    untouched.pc = binding.base + binding.entry_offset;
    const auto before = untouched;
    ReEmotionMachineV1 invalid_machine{
        &memory, nullptr, 0, UINT64_MAX,         nullptr,
        0,       nullptr, 0, &(*cache)->state(), 0};
    CHECK(bound->relative_entry(&invalid_machine, &untouched, &binding) ==
          REEMOTION_RUNTIME_UNSUPPORTED);
    CHECK(std::memcmp(&untouched, &before, sizeof(before)) == 0);
    CHECK(invalid_machine.ee_cost_fp8 == 0);
  }
  // A retained frame must check the upcoming instruction at the bound base.
  ReEmotionEeContextV1 cpu{};
  cpu.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  cpu.struct_bytes = sizeof(cpu);
  cpu.state_features = 1;
  cpu.context_id = cpu.lifecycle_generation = 1;
  cpu.pc = checkpoint.base = 0x90000;
  cpu.gpr[31] = 0x1200;
  cpu.gpr[9] = 6;
  ReEmotionMachineV1 machine{
      &memory, nullptr, 0, 1, &checkpoint, 0, nullptr, 0, &(*cache)->state(),
      0};
  const auto *candidate = (*cache)->find(cpu.pc);
  REQUIRE(candidate);
  CHECK((*cache)->execute(*candidate, machine, cpu) ==
        REEMOTION_RUNTIME_DISPATCH);
  CHECK(checkpoint.calls == 1);
  CHECK(cpu.pc == 0x90014);
  CHECK(cpu.gpr[2] == 5);
  CHECK(cpu.gpr[9] == 6);
  CHECK(cpu.published_cost == 0);
  CHECK(machine.ee_cost_fp8 == 29); // OR9 + branch11 + committed slot9.
  CHECK_FALSE((*cache)->find(0x90000));
  CHECK((*cache)->find(0x80000)); // Other binding still matches.
  REQUIRE((*cache)->prepare_write(1, 0x90000, relative.image.bytes.size()));
  std::memcpy(ram.data() + 0x90000, relative.image.bytes.data(),
              relative.image.bytes.size());
  CHECK((*cache)->find(0x90000));
}

TEST_CASE(
    "Block guards allow active self modification and reject the next entry") {
  std::uint32_t base = 0x1000;
  bool next_block = false, complete_proof = false;
  SUBCASE("cross page") { base = 0x1ff0; }
  SUBCASE("ordinary") {}
  SUBCASE("delay slot writes the next block") { next_block = true; }
  SUBCASE("certified page proof") { complete_proof = true; }
  std::array<std::uint32_t, 8> words{
      0x01004021U, // t0 = address of upcoming addiu
      0x3c092404,
      0x3529002a, // t1 = addiu a0, zero, 42
      0xad090000,  0,
      0x24040002,      // overwrite upcoming instruction, execute old 2
      0x1000fff9,  0}; // loop: guard must observe changed source
  if (next_block)
    words = {0x01004021U, 0x3c092404, 0x3529002a, 0x10000001,
             0xad090000,  0x24040002, 0,          0};
  const auto expected_pc = next_block ? base + 20 : base;
  const auto expected_register = next_block ? 0 : 2;
  ir::SourceImage source;
  for (auto w : words)
    for (unsigned i = 0; i < 4; ++i)
      source.bytes.push_back(std::byte((w >> (8 * i)) & 255));
  source.regions.push_back({base, sizeof(words), 0, sizeof(words), 7, 4, base});
  const ir::CodeRange range{base, sizeof(words)};
  auto module = ir::lift_image(std::move(source), base, {&range, 1});
  REQUIRE(module);
  auto objects =
      reemotion::test::compile_objects(*module, {aot::LlvmOptimization::o3});
  REQUIRE_MESSAGE(objects, (objects ? "" : objects.error().message));
  std::vector<std::span<const std::byte>> inputs;
  for (const auto &object : *objects)
    inputs.emplace_back(object);
  auto package = aot::link_objects(inputs);
  REQUIRE(package);
  const auto read = +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t,
                        unsigned __int128 *) -> std::uint32_t { return 3; };
  const auto write =
      +[](ReEmotionMemoryViewV1 *, std::uint64_t, std::uint32_t, std::uint64_t,
          std::uint64_t) -> std::uint32_t { return 3; };
  struct Observation {
  } observed;
  const auto clock = +[](ReEmotionMachineV1 *) -> std::uint32_t { return 4; };
  auto loaded = runtime::load_host_package(*package, {read, write, clock},
                                           runtime::default_hle_exports());
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  Mapping ram(REEMOTION_STUB_RAM_BYTES), scratch(REEMOTION_STUB_SPR_BYTES);
  std::memcpy(ram.data() + base, module->image.bytes.data(),
              module->image.bytes.size());
  TestMemoryView memory(ram.data(), scratch.data());
  ReEmotionEeContextV1 cpu{};
  cpu.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  cpu.struct_bytes = sizeof(cpu);
  cpu.state_features = 1;
  cpu.context_id = 7;
  cpu.lifecycle_generation = 9;
  cpu.pc = base;
  cpu.gpr[8] = base + 20; // runtime address: not a discovered code entry
  ReEmotionHleMachine hle{&cpu, 7, 9};
  const std::array coverage{ReEmotionProtectedRangeV0{
      1, base, base + std::uint32_t(module->image.bytes.size())}};
  const std::array hashes{support::memory_hash(module->image.bytes)};
  auto cache = runtime::EeCodeCache::create(
      memory, loaded->ee_blocks(),
      complete_proof ? runtime::EeCodeCoverage{module->id, coverage, hashes}
                     : runtime::EeCodeCoverage{});
  REQUIRE(cache);
  ReEmotionMachineV1 machine{&memory, &hle,    0, UINT64_MAX,         &observed,
                             0,       nullptr, 0, &(*cache)->state(), 0};
  CHECK(loaded->entry()(&machine, &cpu) == REEMOTION_HLE_DISPATCH);
  CHECK(cpu.pc == expected_pc);
  CHECK(cpu.gpr[4] ==
        expected_register); // current block completed using original AOT code
  const auto cost = machine.ee_cost_fp8;
  CHECK(cost > 0);
  CHECK((*cache)->state().manual != 0);
  // No second protection fault: writable/manual source still needs comparison.
  ram.data()[base + 20] = 43;
  CHECK(loaded->entry()(&machine, &cpu) == REEMOTION_HLE_DISPATCH);
  CHECK(machine.ee_cost_fp8 == cost);
  CHECK(cpu.gpr[4] == expected_register);
  cpu.pc = base;
  std::memcpy(ram.data() + base, module->image.bytes.data(),
              module->image.bytes.size());
  CHECK(loaded->entry()(&machine, &cpu) == REEMOTION_HLE_DISPATCH);
  CHECK(machine.ee_cost_fp8 == cost * 2);
  CHECK(cpu.gpr[4] == expected_register);
}
