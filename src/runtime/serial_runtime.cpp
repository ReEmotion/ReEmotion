#include "reemotion/runtime/serial_runtime.hpp"
#include "../aot/stub/static_mapping.h"
#include "ee_code_recorder.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/runtime/ee_code_cache.hpp"
#include "reemotion/runtime/ee_ipu.hpp"
#include "reemotion/runtime/ee_threads.hpp"
#include "reemotion/runtime/iop_sif.hpp"
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/crash.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/memory_hash.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include "serial_coroutine.hpp"
#include "serial_devices.hpp"
#include "serial_state.hpp"
#include "vif1_transport.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <optional>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace reemotion::runtime {
namespace {
class Mapping {
  void *address_ = MAP_FAILED;
  std::size_t bytes_{};

public:
  ~Mapping() {
    if (address_ != MAP_FAILED)
      ::munmap(address_, bytes_);
  }
  bool allocate(std::size_t bytes, int permissions) {
    bytes_ = bytes;
    address_ =
        ::mmap(nullptr, bytes, permissions, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return address_ != MAP_FAILED;
  }
  std::uint8_t *data() const { return static_cast<std::uint8_t *>(address_); }
};
struct Location {
  std::uint32_t bank, offset;
};
std::optional<Location> locate(const GuestImage &image, std::uint32_t address,
                               std::uint32_t length) {
  // These startup regions share backing through declared aliases. Checking the
  // whole extent avoids a universal mask that would also admit unmapped holes.
  if (image.mapping.stages.empty())
    return {};
  const auto &ranges = image.mapping.stages[0].ranges;
  std::uint32_t offset;
  const auto bank = reemotion_map_address(ranges.data(), ranges.size(), address,
                                          length, 4, &offset);
  if (bank == 1 || bank == 2)
    return Location{bank, offset};
  return {};
}
std::uint8_t *backing(ReEmotionMemoryViewV1 &view, const Location &location) {
  return (location.bank == REEMOTION_STUB_RAM ? view.ram : view.scratchpad) +
         location.offset;
}
} // namespace

namespace detail {
Result<void, SerialError>
install_serial_image(const GuestImage &module, ReEmotionMemoryViewV1 &view,
                     std::vector<ReEmotionProtectedRangeV0> &protection) {
  auto fail = [](std::string message) {
    return failure(
        SerialError{SerialErrorKind::unsupported, std::move(message)});
  };
  if (!view.ram || !view.scratchpad || view.reserved)
    return fail("Serial startup requires both guest backings");
  struct Installed {
    Location location;
    std::uint32_t size;
  };
  std::vector<Installed> installed;
  // Validate the entire startup description before installing any bytes.
  for (const auto &region : module.regions) {
    const auto location =
        locate(module, region.guest_start, region.memory_size);
    const auto physical =
        locate(module, region.physical_address, region.memory_size);
    // Distinct guest virtual ranges can alias the same backing. Check physical
    // agreement and backing overlap before any region can overwrite another.
    if (!location || !physical || location->bank != physical->bank ||
        location->offset != physical->offset)
      return fail("Guest initialization is outside the selected fixed mapping "
                  "or has inconsistent physical metadata");
    // This narrow startup profile has RW guest banks, not per-region read-only
    // mappings.
    if ((region.flags & 6) != 6)
      return fail(
          "Serial startup requires readable/writable guest image regions");
    for (const auto &previous : installed)
      if (previous.location.bank == location->bank &&
          location->offset < previous.location.offset + previous.size &&
          previous.location.offset < location->offset + region.memory_size)
        return fail(
            "Guest initialization regions overlap through fixed aliases");
    installed.push_back({*location, region.memory_size});
  }
  std::vector<ReEmotionProtectedRangeV0> ranges;
  // Protection is expressed in backing bytes, so every alias hits the same
  // rule. Do not mprotect a whole RAM page: it may also hold writable guest
  // data.
  for (const auto &source : module.dependencies) {
    const auto location = locate(module, source.guest_start, source.byte_count);
    if (!location)
      return fail("Instruction dependency is outside fixed guest backing");
    ranges.push_back({location->bank, location->offset,
                      location->offset + source.byte_count});
  }
  std::sort(ranges.begin(), ranges.end(), [](const auto &a, const auto &b) {
    return a.bank < b.bank || (a.bank == b.bank && a.begin < b.begin);
  });
  protection.clear();
  // Coalesce intervals within each bank, notably shared slot dependencies.
  // Adjacent code ranges may merge; unrelated writable bytes remain
  // unprotected.
  for (const auto &range : ranges) {
    if (!protection.empty() && protection.back().bank == range.bank &&
        protection.back().end >= range.begin)
      protection.back().end = std::max(protection.back().end, range.end);
    else
      protection.push_back(range);
  }
  for (std::size_t i = 0; i < installed.size(); ++i) {
    // Startup bypasses guest store helpers intentionally: original code bytes
    // must exist before code-write protection is exposed to guest execution.
    const auto &region = module.regions[i];
    auto *destination = backing(view, installed[i].location);
    std::memcpy(destination, module.bytes.data() + region.image_offset,
                region.byte_count);
    std::memset(destination + region.byte_count, 0,
                region.memory_size - region.byte_count);
  }
  // Installation is complete before protection becomes visible to guest stores.
  view.protected_ranges = nullptr;
  view.protected_count = 0;
  return {};
}
} // namespace detail

namespace {
// Declared after the scheduler owner: teardown happens only after run() has
// returned all guest/provider frames, while device/backing storage still lives.
class SifPeerSession {
  detail::SerialMemory &memory_;
  const SifPeer *peer_;
  bool attempted_{};

public:
  SifPeerSession(detail::SerialMemory &memory, const SifPeer *peer)
      : memory_(memory), peer_(peer) {}
  ~SifPeerSession() {
    memory_.sif_peer = nullptr;
    if (attempted_)
      peer_->disconnect(peer_->owner);
  }
  bool connect() {
    if (!peer_)
      return true;
    attempted_ = true;
    SifPeerPort port(memory_.devices);
    if (peer_->connect(peer_->owner, port) != 0)
      return false;
    memory_.sif_peer = peer_;
    return true;
  }
};
detail::RuntimeTask execute_module_body_task(
    const GuestImage &module, NativeEntryV1 entry, const SerialOptions &options,
    std::span<const VuNativeBlock> blocks,
    const interpreter::Program *canonical,
    std::span<const EeCodeBlock> ee_blocks, EeCodeRecorder *capture,
    detail::RuntimeScheduler &runtime, detail::SerialCompletion completion) {
  if (options.clock_source && options.clock_host)
    co_return completion.set(
        failure(SerialError{SerialErrorKind::unsupported,
                            "Choose one Runtime clock source/backend"}));
  if (options.control && options.sif_peer && !options.iop_services)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::unsupported,
                    "Pause control cannot freeze an external SIF peer"}));
  if (options.stop.stop_requested())
    co_return completion.set(failure(SerialError{
        SerialErrorKind::stopped, "Execution cancelled before guest entry"}));
  if (support::memory_hash_backend() != support::MemoryHashBackend::gxhash128)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::unsupported,
                    "Runtime requires host AES support for GxHash128"}));
  support::log(support::LogLevel::info, "ee",
               "Starting module {}; engine={} entry_pc={:#x}", module.id,
               options.engine == SerialEngine::interpreter ? "interpreter"
                                                           : "auto",
               module.entry_pc);
  if (options.engine != SerialEngine::automatic &&
      options.engine != SerialEngine::interpreter)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::unsupported, "Invalid execution engine"}));
  const bool use_native =
      !canonical && options.engine == SerialEngine::automatic;
  if (options.cop1 != interpreter::Cop1Access::unknown &&
      options.cop1 != interpreter::Cop1Access::enabled &&
      options.cop1 != interpreter::Cop1Access::disabled)
    co_return completion.set(failure(SerialError{
        SerialErrorKind::unsupported, "Invalid COP1 startup access binding"}));
  if (options.cop2 != interpreter::Cop2Access::unknown &&
      options.cop2 != interpreter::Cop2Access::enabled &&
      options.cop2 != interpreter::Cop2Access::disabled)
    co_return completion.set(failure(SerialError{
        SerialErrorKind::unsupported, "Invalid COP2 startup access binding"}));
  if (!options.hsync.valid())
    co_return completion.set(failure(SerialError{
        SerialErrorKind::unsupported, "Invalid H-SYNC startup clock binding"}));
  if (options.sif_peer &&
      (!options.sif_peer->connect || !options.sif_peer->poll ||
       !options.sif_peer->disconnect))
    co_return completion.set(
        failure(SerialError{SerialErrorKind::unsupported,
                            "SIF peer requires connect, poll and disconnect"}));
  EeIpu ipu;
  struct FinishIpu {
    EeIpu &ipu;
    ~FinishIpu() { profiling::publish(ipu.take_statistics()); }
  } finish_ipu{ipu};
  Mapping ram, scratchpad, micro, data;
  // Anonymous mappings start zeroed and are private to this run. MicroMem is
  // not populated from the native catalogue; guest EE stores perform the real
  // upload.
  if (!ram.allocate(REEMOTION_STUB_RAM_BYTES, PROT_READ | PROT_WRITE) ||
      !scratchpad.allocate(REEMOTION_STUB_SPR_BYTES, PROT_READ | PROT_WRITE) ||
      !micro.allocate(4096, PROT_READ | PROT_WRITE) ||
      !data.allocate(4096, PROT_READ | PROT_WRITE))
    co_return completion.set(failure(SerialError{
        SerialErrorKind::memory, "Cannot map guest RAM/scratchpad"}));
  detail::SerialMemory device(options.clock.refresh_numerator,
                              options.clock.refresh_denominator, options.hsync);
  device.devices.bind_ipu(ipu, &options.stop);
  device.devices.bind_sif1(options.sif1);
  const auto &graphics = options.graphics;
  const bool has_graphics = graphics.owner || graphics.read || graphics.write ||
                            graphics.gif || graphics.advance ||
                            graphics.interrupt;
  if (has_graphics &&
      (!graphics.owner || !graphics.read || !graphics.write || !graphics.gif ||
       !graphics.advance || !graphics.interrupt))
    co_return completion.set(failure(SerialError{
        SerialErrorKind::unsupported, "Incomplete GS device binding"}));
  device.devices.bind_graphics(options.graphics);
  MappingBinding mapping(module.mapping);
  device.view.mapping = &mapping.state;
  // Device, protection and backing all outlive native execution and any IR
  // continuation. Export providers retain none of the output call pointers.
  device.view.ram = ram.data();
  device.view.scratchpad = scratchpad.data();
  device.view.vu0_micro = micro.data();
  device.view.vu0_data = data.data();
  if (capture)
    capture->bind(device.view);
  auto vif1 = detail::Vif1Transport::create(
      options.vu_pair_limit, options.stop,
      options.control ? &detail::ControlAccess::notice(*options.control)
                      : nullptr);
  if (!vif1)
    co_return completion.set(
        failure(SerialError{SerialErrorKind::execution, vif1.error().message}));
  (*vif1)->bind_gif(device.devices.gif_input());
  if (!device.devices.bind_vif(
          0, {micro.data(), 4096}, {data.data(), 4096},
          {&device,
           [](void *owner, std::uint32_t pc, bool resume) {
             auto &memory = *static_cast<detail::SerialMemory *>(owner);
             ReEmotionVuReplyV1 reply{};
             return detail::vu0_start(
                 &memory.view, resume ? memory.vu_state.micro_pc : pc, &reply);
           }}) ||
      !device.devices.bind_vif1((*vif1)->port()))
    co_return completion.set(failure(
        SerialError{SerialErrorKind::memory, "Cannot bind VIF storage"}));
  // Force both processors through interpretation in IR mode.
  device.vu_blocks = options.engine == SerialEngine::interpreter
                         ? std::span<const VuNativeBlock>{}
                         : blocks;
  device.vu_pair_limit = options.vu_pair_limit;
  std::vector<ReEmotionProtectedRangeV0> protection;
  auto installed =
      detail::install_serial_image(module, device.view, protection);
  if (!installed)
    co_return completion.set(failure(installed.error()));
  // Freeze complete instruction identity immediately after installing sealed
  // package bytes, before Runtime initialization or guest writes can occur.
  std::vector<support::MemoryHash128> instruction_hashes;
  if (use_native && !ee_blocks.empty()) {
    instruction_hashes.reserve(protection.size());
    for (const auto &range : protection) {
      const auto *data =
          (range.bank == REEMOTION_STUB_RAM ? device.view.ram
                                            : device.view.scratchpad) +
          range.begin;
      instruction_hashes.push_back(support::memory_hash(
          std::as_bytes(std::span(data, range.end - range.begin))));
    }
  }
  ReEmotionEeContextV1 context{};
  // Direct entry supplies no BIOS kernel tables or GP/SP guesses. Packaged
  // guest startup instructions establish their own initial register values.
  context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  context.struct_bytes = sizeof(context);
  context.pc = module.entry_pc;
  context.context_id = 1;
  context.lifecycle_generation = 1;
  context.control_generation = 1;
  context.state_features = 7;
  if (options.cop1 != interpreter::Cop1Access::unknown) {
    context.state_features |= REEMOTION_EE_COP1_ACCESS_BOUND;
    if (options.cop1 == interpreter::Cop1Access::enabled)
      context.state_features |= REEMOTION_EE_COP1_ACCESS_ENABLED;
  }
  if (options.cop2 != interpreter::Cop2Access::unknown) {
    context.state_features |= REEMOTION_EE_COP2_ACCESS_BOUND;
    if (options.cop2 == interpreter::Cop2Access::enabled)
      context.state_features |= REEMOTION_EE_COP2_ACCESS_ENABLED;
  }
  ReEmotionHleMachine hle{&context, context.context_id,
                          context.lifecycle_generation};
  hle.devices = {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
                 reemotion_ee_clock_v2};
  hle.sif_dma = &device.devices;
  hle.events = &device.devices;
  hle.time_sync_owner = &device;
  hle.synchronize_time = [](void *owner) {
    // The send has committed. Advance all registered time consumers, then
    // expose queued replies before returning to RAM-only SDK polling code.
    return static_cast<detail::SerialMemory *>(owner)->synchronize_time();
  };
  hle.read_interrupt_sources = [](void *owner, std::uint32_t &intc,
                                  std::uint32_t &dma) {
    return static_cast<detail::SerialMemory *>(owner)->read_interrupt_sources(
        intc, dma);
  };
  if (options.sif_peer)
    hle.sif_input_next = [](void *owner, std::uint64_t now) {
      return static_cast<detail::SerialMemory *>(owner)->next_sif_event(now);
    };
  // One execution owner keeps Machine, HLE, backing and package alive through
  // the native call chain and any IR continuation, including exhausted waits.
  // HLE direct entry starts in kernel mode, not the BIOS reset/ERL state.
  // CU bits reflect explicit initial access bindings; later MTC0 owns them.
  ReEmotionCop0StateV1 cop0{REEMOTION_COP0_LAYOUT,
                            REEMOTION_COP0_HLE_INITIAL_STATUS,
                            0,
                            47,
                            0,
                            {0, 0, 0}};
  if (context.state_features & REEMOTION_EE_COP1_ACCESS_ENABLED)
    cop0.status |= 0x20000000;
  if (context.state_features & REEMOTION_EE_COP2_ACCESS_ENABLED)
    cop0.status |= 0x40000000;
  ReEmotionMachineV1 machine{&device.view, &hle, 0, 0, nullptr, 0, &cop0, 0};
  support::CrashMemory crash_cpu("EE last-published context", &context,
                                 sizeof(context));
  support::CrashMemory crash_machine("EE Machine", &machine, sizeof(machine));
  support::CrashMemory crash_cop0("EE COP0", &cop0, sizeof(cop0));
  profiling::TraceClockContext trace_clock(machine.ee_cost_fp8,
                                           std::uint64_t(ee_clock_hz) * 8);
  device.accepted_cost = &machine.ee_cost_fp8;
  device.next_boundary = &machine.ee_next_boundary_fp8;
  device.interrupt_hint = &machine.ee_interrupt_pending;
  auto clock_options = options.clock;
  clock_options.cost_units_per_tick = 8;
  std::unique_ptr<ClockSource> owned_source;
  ClockSource *source = options.clock_source;
  if (!source) {
    auto made = ClockSource::create(options.clock_host);
    if (!made)
      co_return completion.set(failure(
          SerialError{SerialErrorKind::execution, made.error().message}));
    owned_source = std::move(*made);
    source = owned_source.get();
  }
  detail::ExecutionClock execution_clock{*source};
  execution_clock.control = options.control;
  const auto clock_host = execution_clock.binding();
  auto clock = EeClock::create(clock_options, &clock_host);
  if (!clock)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::execution, clock.error().message}));
  if (options.control &&
      !(*clock)->set_execution_checkpoint(&execution_clock,
                                          detail::ExecutionClock::checkpoint))
    co_return completion.set(failure(SerialError{
        SerialErrorKind::execution, "Cannot bind pause checkpoint"}));
  auto registered = device.register_clock_tasks(**clock);
  if (!registered)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::execution, registered.error().message}));
  // Destroy the callback before its borrowed clock. stop_callback's destructor
  // also waits for an in-flight UI cancellation before the clock can be freed.
  std::stop_callback cancellation(options.stop,
                                  [&] { (*clock)->request_stop(); });
  device.local_device_io_enabled = true;
  std::uint32_t reason = REEMOTION_HLE_DISPATCH;
  std::unique_ptr<EeCodeCache> code_cache;
#if REEMOTION_ENABLE_PROFILING
  struct CodeGuardProfile {
    std::unique_ptr<EeCodeCache> &cache;
    struct Source {
      std::uint32_t pc, bytes;
      const std::byte *data;
      support::MemoryHash128 hash;
    };
    std::vector<Source> sources;
    std::size_t declared{};
    void capture(const GuestImage &image, ReEmotionMemoryViewV1 &view) {
      declared = image.dependencies.size();
      for (const auto &dependency : image.dependencies) {
        const auto where =
            locate(image, dependency.guest_start, dependency.byte_count);
        if (!where)
          continue;
        const auto *data =
            reinterpret_cast<const std::byte *>(backing(view, *where));
        sources.push_back(
            {dependency.guest_start, dependency.byte_count, data,
             support::memory_hash({data, dependency.byte_count})});
      }
    }
    ~CodeGuardProfile() {
      if (cache) {
        const auto &state = cache->state();
        std::uint64_t changed{};
        std::uint32_t first{};
        for (const auto &source : sources)
          if (support::memory_hash({source.data, source.bytes}) !=
              source.hash) {
            if (!changed)
              first = source.pc;
            ++changed;
          }
        const profiling::BinaryRecord records[]{
            {.type = profiling::RecordType::diagnostic,
             .kind = 1,
             .identity = state.manual,
             .value0 = state.epoch,
             .value1 = sources.size(),
             .value2 = declared - sources.size()},
            {.type = profiling::RecordType::diagnostic,
             .kind = 2,
             .identity = first,
             .value0 = changed}};
        profiling::publish_binary(records);
      }
    }
  } code_guard_profile{code_cache, {}, 0};
#endif
  if (use_native && !ee_blocks.empty()) {
    auto tracked = EeCodeCache::create(
        device.view, ee_blocks, {module.id, protection, instruction_hashes});
    if (!tracked)
      co_return completion.set(failure(
          SerialError{SerialErrorKind::memory, tracked.error().message}));
    code_cache = std::move(*tracked);
    machine.code = &code_cache->state();
#if REEMOTION_ENABLE_PROFILING
    code_guard_profile.capture(module, device.view);
#endif
  }
  bool used_interpreter = false;
  std::uint64_t interpreted_retired = 0;
  std::uint64_t ee_native_entries = 0, ee_overlay_native_entries = 0;
  auto execution_failure = [&](std::string message) {
#if REEMOTION_ENABLE_PROFILING
    const profiling::BinaryRecord record{.type =
                                             profiling::RecordType::diagnostic,
                                         .kind = 4,
                                         .value0 = ee_native_entries,
                                         .value1 = interpreted_retired};
    profiling::publish_binary({&record, 1});
#endif
    (*vif1)->finish();
    if (!(*vif1)->error().empty())
      message += "; " + (*vif1)->error();
    if (!device.mmio_failure.empty())
      message += "; " + device.mmio_failure;
    // Inspect only owned initialization bytes after all native frames return.
    // The seed stays freestanding; host-owned logging and teardown belong here.
    bool mapping_failure = false;
    for (const auto &r : module.regions) {
      if (context.pc < r.guest_start ||
          context.pc - r.guest_start >= r.byte_count ||
          r.byte_count - (context.pc - r.guest_start) < 4)
        continue;
      const auto at = r.image_offset + context.pc - r.guest_start;
      std::uint32_t word = 0;
      for (unsigned i = 0; i < 4; ++i)
        word |=
            std::uint32_t(std::to_integer<unsigned char>(module.bytes[at + i]))
            << (8 * i);
      if (word == 0x42000002 || (word & 0xffe0ffff) == 0x40805000) {
        mapping_failure = true;
        message =
            "Unapproved or mismatched static TLB configuration at guest PC " +
            std::to_string(context.pc) + "; " + message;
      }
      break;
    }
    const bool stopped = options.stop.stop_requested();
    support::log(stopped ? support::LogLevel::info : support::LogLevel::error,
                 mapping_failure ? "tlb" : "ee",
                 "Execution terminated; guest_pc={:#x} stage={}/{} index={} "
                 "mask={:#x} hi={:#x} lo0={:#x} lo1={:#x}; {}",
                 context.pc, mapping.state.stage, mapping.state.step_count,
                 cop0.index, cop0.page_mask, cop0.entry_hi, cop0.entry_lo0,
                 cop0.entry_lo1, message);
    return failure(SerialError{stopped ? SerialErrorKind::stopped
                                       : SerialErrorKind::execution,
                               std::move(message), device.output});
  };
  std::string thread_error;
  auto execute_guest = [&](ReEmotionEeContextV1 &cpu) -> std::uint32_t {
    crash_cpu.set_address(&cpu);
    const bool handler = hle.threads && hle.threads->in_interrupt();
    const auto return_pc = handler ? hle.threads->callback_return_pc() : 0;
    auto returned = [&] {
      if (!handler || cpu.pc != return_pc ||
          (cpu.control_flags != 0 &&
           (cpu.control_flags != 6 || cpu.captured_target != return_pc)))
        return false;
      cpu.control_flags = cpu.branch_pc = cpu.after_delay_pc = 0;
      cpu.captured_target = 0;
      return true;
    };
    for (;;) {
      std::uint32_t reason = REEMOTION_HLE_DISPATCH;
      const EeCodeBlock *selected = nullptr;
      if (code_cache && !cpu.control_flags)
        selected = code_cache->find(cpu.pc, mapping.state.stage);
#if defined(__linux__) && defined(__x86_64__)
      if (use_native && selected) {
        ++ee_native_entries;
        ee_overlay_native_entries += selected->image != module.id;
        profiling::SegmentScope segment(profiling::PointKind::ee_native,
                                        selected->image, cpu.pc);
        reason = code_cache->execute(*selected, machine, cpu);
      } else if (use_native && !code_cache && entry) {
        ++ee_native_entries;
        profiling::SegmentScope segment(profiling::PointKind::ee_native,
                                        module.id, cpu.pc);
        reason = entry(&machine, &cpu);
      }
#endif
      if (reason == REEMOTION_HLE_DISPATCH && returned())
        return reason;
      if (reason == REEMOTION_HLE_DISPATCH) {
        // Resume from the state published by native code, not from
        // Module.entry_pc. Native-fatal outcomes never enter this path and
        // cannot replay device effects.
        support::log(support::LogLevel::debug, "ee",
                     "Entering instruction interpretation; guest_pc={:#x}",
                     cpu.pc);
        const interpreter::Environment environment{
            machine.memory,
            {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
             reemotion_ee_clock_v2},
            machine.hle,
            reemotion_ee_syscall_v2,
            options.cop1,
            {reemotion_vu0_start_v1, reemotion_vu0_control_read_v1,
             reemotion_vu0_control_write_v1, reemotion_vu0_vector_read_v1,
             reemotion_vu0_vector_write_v1, reemotion_vu0_macro_v1},
            options.cop2,
            &machine,
            reemotion_ee_interrupt_v1};
        auto run_options = options.interpreter;
        if (capture) {
          run_options.observation = {
              capture,
              [](void *p, const ReEmotionEeContextV1 &c, std::uint32_t word) {
                return static_cast<EeCodeRecorder *>(p)->fetched(c, word);
              },
              [](void *p, std::uint64_t token) {
                static_cast<EeCodeRecorder *>(p)->retired(token);
              }};
        }
        if (handler)
          run_options.return_pc = return_pc;
        if (code_cache) {
          run_options.dispatch_interval = 256;
          run_options.dispatch_owner = code_cache.get();
          run_options.native_ready = [](void *p,
                                        const ReEmotionEeContextV1 &c) {
            auto &cache = *static_cast<EeCodeCache *>(p);
            return cache.find(c.pc) != nullptr;
          };
        }
        auto outcome = [&] {
          profiling::SegmentScope segment(profiling::PointKind::ee_interpreter,
                                          module.id, cpu.pc);
          return canonical ? interpreter::execute(*canonical, cpu, environment,
                                                  run_options)
                           : interpreter::execute_memory(
                                 module, cpu, environment, run_options);
        }();
        if (!outcome) {
          thread_error = outcome.error().message;
          return 4U;
        }
        used_interpreter = true;
        interpreted_retired += outcome->retired;
        reason = static_cast<std::uint32_t>(outcome->reason);
        if (reason == REEMOTION_HLE_DISPATCH && returned())
          return reason;
        if (reason == REEMOTION_HLE_DISPATCH && code_cache)
          continue;
        if (reason != REEMOTION_HLE_TERMINATED)
          thread_error = outcome->message;
      }
      return reason;
    }
  };
  SifPeerSession peer_session(device, options.sif_peer);
  bool clock_bound = false;
  auto execute_thread = [&](ReEmotionEeContextV1 &cpu) -> std::uint32_t {
    // Initial funding is a Runtime wait just like subsequent refills. Enter
    // this owner only after retained execution/dispatch state is installed.
    if (!clock_bound) {
      auto bound = (*clock)->bind(machine);
      if (!bound) {
        thread_error = bound.error().message;
        return 4U;
      }
      if (!peer_session.connect()) {
        thread_error = "SIF peer connection failed before EE entry";
        return 4U;
      }
      // Preserve bind-before-connect ordering. Connect can enqueue peer work
      // and assert device lines, which do not belong to a fresh Machine.
      device.schedule_event();
      clock_bound = true;
    }
    const auto status = execute_guest(cpu);
    // Settle the last under-budget prefix while this retained owner can still
    // hand a funding wait back to the Runtime coroutine.
    if (!hle.threads->in_interrupt()) {
      auto settled = (*clock)->update(machine);
      if (!settled) {
        thread_error = settled.error().message;
        return 4U;
      }
    }
    return status;
  };
  auto callback = [](void *opaque, ReEmotionEeContextV1 &cpu) {
    return (*static_cast<decltype(execute_thread) *>(opaque))(cpu);
  };
  auto scheduler = EeThreads::create(machine, context, module, callback,
                                     &execute_thread, options.arguments);
  if (!scheduler)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::execution, scheduler.error().message}));
  hle.threads = scheduler->get();
  execution_clock.threads = scheduler->get();
  Result<void> executed;
  std::optional<EeRuntimeWait> pending_wait;
  bool control_failed{};
  auto *control = options.control;
  auto *notice = control ? &detail::ControlAccess::notice(*control) : nullptr;
  struct FenceBinding {
    gs::Port port;
    bool bound{};
    void clear() {
      if (bound) {
        (void)port.drain(port.owner, nullptr, nullptr);
        bound = false;
      }
    }
    ~FenceBinding() { clear(); }
  } fence{graphics};
  const auto fail_control = [&](std::string message) {
    if (thread_error.empty())
      thread_error = std::move(message);
    control_failed = true;
    execution_clock.result = ClockWaitResult::failed;
    (*clock)->request_stop();
  };
  const auto stopping = [&] {
    return options.stop.stop_requested() || runtime.stop_requested() ||
           control_failed;
  };
  for (;;) {
    if (control && !stopping() && control->pause_requested()) {
      auto frozen = execution_clock.freeze(true);
      if (!frozen)
        fail_control(frozen.error().message);
      if (options.audio)
        options.audio->set_paused(true);
      (*vif1)->set_paused(true);
      while (!stopping() && control->pause_requested()) {
        const auto seen = notice->sequence();
        if ((*vif1)->stopped()) {
          fail_control("VIF1 worker stopped during pause");
          break;
        }
        std::uint32_t gs_status{};
        if (has_graphics) {
          if (!graphics.drain) {
            fail_control("GS binding cannot acknowledge pause completion");
            break;
          }
          fence.bound = true;
          gs_status = graphics.drain(graphics.owner, notice, [](void *p) {
            static_cast<support::coroutine::Notification *>(p)->notify();
          });
          if (gs_status != 0 && gs_status != 5) {
            fail_control("GS pause fence failed");
            break;
          }
        }
        if ((*vif1)->paused() && gs_status == 0)
          (void)detail::ControlAccess::publish(*control, true);
        if (!control->pause_requested())
          break;
        auto woke = co_await notice->wait(runtime, seen);
        if (!woke && !stopping())
          fail_control(woke.error().message);
      }
      fence.clear();
      (*vif1)->set_paused(false);
      while ((*vif1)->paused() && !stopping()) {
        const auto seen = notice->sequence();
        if (!(*vif1)->paused())
          break;
        auto woke = co_await notice->wait(runtime, seen);
        if (!woke && !stopping())
          fail_control(woke.error().message);
      }
      auto unfrozen = execution_clock.freeze(false);
      if (!unfrozen)
        fail_control(unfrozen.error().message);
      if (options.audio)
        options.audio->set_paused(false);
      if (!stopping())
        (void)detail::ControlAccess::publish(*control, false);
      // A new pause during resume is handled before any retained guest work.
      if (!stopping() && control->pause_requested())
        continue;
    } else if (control && !stopping())
      (void)detail::ControlAccess::publish(*control, false);
    if (stopping()) {
      execution_clock.result =
          control_failed ? ClockWaitResult::failed : ClockWaitResult::cancelled;
      (*clock)->request_stop();
    } else if (pending_wait) {
      execution_clock.result = ClockWaitResult::ready;
      const auto wait = *pending_wait;
      if (wait.kind == EeRuntimeWaitKind::time) {
        const auto seen = notice ? notice->sequence() : 0;
        auto now = execution_clock.now();
        if (!now) {
          fail_control(now.error().message);
          continue;
        }
        if (*now < wait.deadline_ns) {
          const auto delay = options.clock_host ? 0 : wait.deadline_ns - *now;
          if (notice) {
            auto woke = co_await notice->wait_for(
                runtime, seen, std::chrono::nanoseconds(delay));
            if (!woke && !stopping())
              fail_control(woke.error().message);
          } else if (!co_await runtime.sleep(std::chrono::nanoseconds(delay))) {
            if (!stopping())
              fail_control("Runtime clock wait failed");
          }
          if (options.clock_host && !stopping() &&
              (!control || !control->pause_requested())) {
            if (wait.deadline_ns > INT64_MAX - execution_clock.paused_ns)
              fail_control("Runtime adjusted deadline overflow");
            else if (source->wait_until(wait.deadline_ns +
                                        execution_clock.paused_ns) !=
                     ClockWaitResult::ready)
              fail_control("Runtime deterministic clock wait failed");
            else
              // Resume the retained clock once even when a test backend
              // incorrectly reports early success; EeClock owns validation
              // and must report that error rather than retrying indefinitely.
              pending_wait.reset();
          }
          // Notification is not completion of the retained clock wait.
          continue;
        }
      } else if (wait.kind == EeRuntimeWaitKind::guest_idle) {
        pending_wait.reset();
        if (!co_await runtime.sleep(std::chrono::nanoseconds::zero()) &&
            !stopping())
          fail_control("Runtime idle wait failed");
        continue;
      }
      pending_wait.reset();
    }
    auto progress = [&] {
      profiling::SegmentScope segment(profiling::PointKind::execution,
                                      module.id, context.pc);
      return (*scheduler)->resume();
    }();
    if (!progress) {
      executed = failure(progress.error());
      break;
    }
    if (!*progress)
      break;
    pending_wait = **progress;
  }
  if (!executed)
    co_return completion.set(execution_failure(
        (device.sif_peer_failed ? "SIF peer input failed; " : "") +
        executed.error().message +
        (thread_error.empty() ? "" : "; " + thread_error)));
  reason =
      hle.terminated ? REEMOTION_HLE_TERMINATED : REEMOTION_HLE_HOST_FAILURE;
  // A return code alone does not prove KExit: the actual provider must have
  // accepted it and recorded the terminal guest status as well.
  if (reason != REEMOTION_HLE_TERMINATED || !hle.terminated)
    co_return completion.set(execution_failure(
        "Execution stopped without KExit completion (reason " +
        std::to_string(reason) + ")"));
  // Synchronize the final under-budget tail before reporting owned statistics.
  auto synchronized = (*clock)->update(machine);
  if (!synchronized)
    co_return completion.set(failure(
        SerialError{synchronized.error().kind == EeClockErrorKind::stopped
                        ? SerialErrorKind::stopped
                        : SerialErrorKind::execution,
                    synchronized.error().message}));
  support::log(
      support::LogLevel::info, "ee",
      "Execution complete; exit_code={} serial_bytes={} interpreted_retired={} "
      "vu_starts={} vu_pairs={} vu_native_blocks={} vu_interpreted_blocks={}",
      hle.exit_code, device.transmitted_bytes, interpreted_retired,
      device.vu_starts, device.vu_retired, device.vu_native_blocks,
      device.vu_interpreted_blocks);
  const auto thread_stats = (*scheduler)->stats();
  support::log(
      support::LogLevel::info, "ee-threads",
      "Thread execution complete; starts={} switches={} waits={} wakes={}",
      thread_stats.starts, thread_stats.switches, thread_stats.waits,
      thread_stats.wakes);
  // Return owned CPU state and output; all per-run backing mappings may be
  // released when this scope ends, without invalidating the result.
  SerialResult result{hle.exit_code,
                      std::move(device.output),
                      context,
                      device.status_reads,
                      device.transmitted_bytes,
                      interpreted_retired,
                      used_interpreter,
                      device.vu_starts,
                      device.vu_retired,
                      device.vu_native_blocks,
                      device.vu_interpreted_blocks,
                      (*clock)->stats(),
                      cop0,
                      mapping.state.stage,
                      (*scheduler)->stats()};
  const auto vu1_final = (*vif1)->finish();
  result.vu1_starts = vu1_final.starts;
  result.vu1_retired = vu1_final.retired;
  result.vu1_native_blocks = vu1_final.native_blocks;
  result.vu1_interpreted_blocks = vu1_final.interpreted_blocks;
  if (!(*vif1)->error().empty())
    co_return completion.set(failure(
        SerialError{options.stop.stop_requested() ? SerialErrorKind::stopped
                                                  : SerialErrorKind::execution,
                    (*vif1)->error(), std::move(result.output)}));
  result.ee_native_entries = ee_native_entries;
  result.ee_overlay_native_entries = ee_overlay_native_entries;
  co_return completion.set(std::move(result));
}
detail::RuntimeTask execute_module_task(
    const GuestImage &module, NativeEntryV1 entry, const SerialOptions &options,
    std::span<const VuNativeBlock> blocks,
    const interpreter::Program *canonical,
    std::span<const EeCodeBlock> ee_blocks, IopSifPeer *owned_peer,
    bool instrumented, detail::RuntimeScheduler &runtime,
    detail::SerialCompletion completion) {
  detail::ControlSession control_session(options.control);
  if (!control_session.bound)
    co_return completion.set(failure(SerialError{
        SerialErrorKind::execution, "Execution control is already bound"}));
  auto created = EeCodeRecorder::create(module, options.code_capture);
  if (!created)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::unsupported, created.error().message}));
  auto capture = std::move(*created);
#if REEMOTION_ENABLE_PROFILING
  std::unique_ptr<profiling::BinarySession> binary;
  auto output = options.profiling_output;
  if (output.path.empty() && !options.code_capture.directory.empty()) {
    static std::atomic<std::uint64_t> sequence{0};
    const auto directory =
        options.code_capture.directory.parent_path() / "profiling";
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec)
      co_return completion.set(failure(
          SerialError{SerialErrorKind::execution,
                      "Cannot create profiling directory: " + ec.message()}));
    output.path = directory / ("profile-" + std::to_string(::getpid()) + "-" +
                               std::to_string(++sequence) + ".reprof");
  }
  if (!output.path.empty()) {
    auto made = profiling::BinarySession::create(output);
    if (!made)
      co_return completion.set(failure(
          SerialError{SerialErrorKind::execution, made.error().message}));
    binary = std::move(*made);
    const profiling::BinaryRecord config{
        .type = profiling::RecordType::configuration,
        .site = module.id,
        .flags = instrumented && options.engine != SerialEngine::interpreter
                     ? 1u
                     : 0u,
        .identity = module.required_features,
        .value0 = module.elf_hash ? module.elf_hash->low64 : 0,
        .value1 = module.elf_hash ? module.elf_hash->high64 : 0};
    profiling::publish_binary({&config, 1});
  }
  profiling::TraceSession profile(
      true, output.access_coverage && instrumented &&
                options.engine != SerialEngine::interpreter);
  if (instrumented && options.engine != SerialEngine::interpreter &&
      !profile.active()) {
    const profiling::BinaryRecord unavailable{
        .type = profiling::RecordType::diagnostic, .kind = 255, .flags = 1};
    profiling::publish_binary({&unavailable, 1});
  }
#else
  (void)instrumented;
  if (!options.profiling_output.path.empty())
    co_return completion.set(failure(
        SerialError{SerialErrorKind::unsupported,
                    "Binary profiling requires REEMOTION_ENABLE_PROFILING"}));
#endif
  detail::ChildExecution child;
  auto receiver = child.completion.receiver(runtime).value();
  auto posted = runtime.post(execute_module_body_task(
      module, entry, options, blocks, canonical, ee_blocks, &capture, runtime,
      detail::SerialCompletion(child.result, runtime, options.stop, &child)));
  if (!posted)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::execution, posted.error().message}));
  bool signal{};
  (void)co_await receiver.receive(signal);
  // Cancellation does not authorize releasing a child's borrowed resources.
  // Unstarted children also publish completion from their frame parameters.
  while (!child.finished)
    (void)co_await runtime.sleep(std::chrono::nanoseconds::zero());
  auto result = std::move(*child.result);
  if (owned_peer)
    owned_peer->finish_audio();
  if (!result && owned_peer && !owned_peer->error().empty())
    result.error().message += "; IOP/SIF: " + owned_peer->error();
#if REEMOTION_ENABLE_PROFILING
  profile.finish();
  if (binary) {
    auto saved = binary->finish();
    if (!saved) {
      if (!result)
        result.error().message += "; " + saved.error().message;
      else
        result = failure(SerialError{SerialErrorKind::execution,
                                     saved.error().message,
                                     std::move(result->output)});
    }
  }
#endif
  // All retained guest/provider frames and backing access finish before I/O.
  // Accepted observations survive failures and cooperative cancellation.
  {
    auto published = capture.publish();
    if (!published) {
      if (!result) {
        result.error().message += "; EE capture: " + published.error().message;
        co_return completion.set(std::move(result));
      }
      co_return completion.set(
          failure(SerialError{SerialErrorKind::execution,
                              "EE capture: " + published.error().message,
                              std::move(result->output)}));
    }
    if (result)
      result->code_capture = *published;
  }
  co_return completion.set(std::move(result));
}
} // namespace
namespace {
detail::RuntimeTask execute_package_task(std::span<const std::byte> bytes,
                                         const SerialOptions &options,
                                         detail::RuntimeScheduler &runtime,
                                         detail::SerialCompletion completion) {
  std::stop_callback cancellation(options.stop, [&] { runtime.stop(); });
  // The package owner outlives native frames, guest storage and IR fallback.
  auto package = load_host_package(
      bytes,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      default_hle_exports(),
      {reemotion_vu0_start_v1, reemotion_vu0_control_read_v1,
       reemotion_vu0_control_write_v1, reemotion_vu0_vector_read_v1,
       reemotion_vu0_vector_write_v1, reemotion_vu0_macro_v1});
  if (!package)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::package, package.error().message}));
  const auto &module = package->guest_image();
  if ((!package->entry() && options.engine != SerialEngine::interpreter) ||
      (module.semantic_profile_id < 1 || module.semantic_profile_id > 3) ||
      module.timing_profile_id != 1)
    co_return completion.set(
        failure(SerialError{SerialErrorKind::unsupported,
                            "Serial execution requires a compatible entry "
                            "and numeric registry v1 and timing profile1"}));
  auto execution = options;
  if (!options.iso_path.empty() && !options.iop_services)
    co_return completion.set(failure(SerialError{
        SerialErrorKind::unsupported, "ISO media requires IOP services"}));
  std::unique_ptr<IopSifPeer> peer;
  SifPeer input;
  if (options.iop_services) {
    if (options.sif_peer || options.sif1.accept_dma || options.sif1.accept_fifo)
      co_return completion.set(failure(
          SerialError{SerialErrorKind::unsupported,
                      "IOP services conflict with an external SIF peer"}));
    std::vector<IopNativeModule> native;
    for (const auto &iop : package->iop_modules())
      native.push_back({iop.source, iop.native_entry});
    auto created =
        IopSifPeer::create(options.data_directory, native,
                           options.engine == SerialEngine::interpreter,
                           options.iso_path, options.pad_input, options.audio);
    if (!created)
      co_return completion.set(failure(
          SerialError{SerialErrorKind::execution, created.error().message}));
    peer = std::move(*created);
    input = peer->input();
    execution.sif_peer = &input;
    execution.sif1 = peer->output();
  }
  detail::ChildExecution child;
  auto receiver = child.completion.receiver(runtime).value();
  auto posted = runtime.post(execute_module_task(
      module, package->entry(), execution, package->vu_blocks(), nullptr,
      package->ee_blocks(), peer.get(), package->has_profiling(), runtime,
      detail::SerialCompletion(child.result, runtime, options.stop, &child)));
  if (!posted)
    co_return completion.set(failure(
        SerialError{SerialErrorKind::execution, posted.error().message}));
  bool signal{};
  (void)co_await receiver.receive(signal);
  while (!child.finished)
    (void)co_await runtime.sleep(std::chrono::nanoseconds::zero());
  auto result = std::move(*child.result);
  if (peer && !peer->error().empty()) {
    if (!result) {
      result.error().kind = SerialErrorKind::execution;
      co_return completion.set(std::move(
          result)); // Keep the completed EE output and combined diagnostics.
    }
    co_return completion.set(failure(SerialError{SerialErrorKind::execution,
                                                 std::string(peer->error()),
                                                 std::move(result->output)}));
  }
  if (result && peer)
    result->iop = peer->stats();
  co_return completion.set(std::move(result));
}
detail::SerialOutcome run_runtime_task(detail::RuntimeScheduler &scheduler,
                                       detail::RuntimeTask task,
                                       detail::SerialOutput &result,
                                       std::stop_token stop) {
  auto posted = scheduler.post(std::move(task));
  if (!posted)
    return failure(SerialError{stop.stop_requested()
                                   ? SerialErrorKind::stopped
                                   : SerialErrorKind::execution,
                               posted.error().message});
  std::stop_callback cancellation(stop, [&] { scheduler.stop(); });
  auto ran = scheduler.run_until_complete();
  if (!ran)
    return failure(SerialError{
        stop.stop_requested() ? SerialErrorKind::stopped
                              : SerialErrorKind::execution,
        ran.error().message,
        result && !*result ? result->error().output : std::string{}});
  if (!result)
    return failure(SerialError{SerialErrorKind::execution,
                               "Runtime task returned without a result"});
  return std::move(*result);
}
Result<SerialResult, SerialError>
execute_module(const GuestImage &module, NativeEntryV1 entry,
               const SerialOptions &options,
               std::span<const VuNativeBlock> blocks = {},
               const interpreter::Program *canonical = nullptr,
               std::span<const EeCodeBlock> ee_blocks = {},
               IopSifPeer *owned_peer = nullptr, bool instrumented = false) {
  detail::RuntimeScheduler runtime;
  detail::SerialOutput result;
  return run_runtime_task(
      runtime,
      execute_module_task(
          module, entry, options, blocks, canonical, ee_blocks, owned_peer,
          instrumented, runtime,
          detail::SerialCompletion(result, runtime, options.stop)),
      result, options.stop);
}
} // namespace
support::coroutine::Task execute_serial_package_task(
    std::span<const std::byte> bytes, const SerialOptions &options,
    support::coroutine::Scheduler &runtime,
    std::optional<Result<SerialResult, SerialError>> &result) {
  return execute_package_task(
      bytes, options, runtime,
      detail::SerialCompletion(result, runtime, options.stop));
}
Result<SerialResult, SerialError>
execute_serial_package(std::span<const std::byte> bytes,
                       const SerialOptions &options) {
  detail::RuntimeScheduler runtime;
  detail::SerialOutput result;
  return run_runtime_task(
      runtime, execute_serial_package_task(bytes, options, runtime, result),
      result, options.stop);
}

Result<SerialResult, SerialError>
execute_serial_ir(ir::Module module, const interpreter::RunOptions &options,
                  interpreter::Cop1Access cop1, interpreter::Cop2Access cop2,
                  Sif1Receiver sif1, EeHsyncClock hsync,
                  std::span<const std::string> arguments,
                  const SifPeer *sif_peer) {
  if (module.semantic_profile_id < 1 || module.semantic_profile_id > 3 ||
      module.timing_profile_id != 1)
    return failure(SerialError{
        SerialErrorKind::unsupported,
        "Serial IR requires numeric registry v1 and timing profile1"});
  ir::ProfileBindings bindings{module.id, module.semantic_profile_id,
                               module.timing_profile_id, module.image.id};
  auto verified = ir::verify_module(module, bindings);
  if (!verified)
    return failure(
        SerialError{SerialErrorKind::unsupported, verified.error().message});
  SerialOptions execution;
  execution.engine = SerialEngine::interpreter;
  execution.interpreter = options;
  execution.cop1 = cop1;
  execution.cop2 = cop2;
  execution.sif1 = sif1;
  execution.hsync = hsync;
  execution.arguments.assign(arguments.begin(), arguments.end());
  execution.sif_peer = sif_peer;
  auto image = ir::describe_guest_image(module);
  if (!image)
    return failure(
        SerialError{SerialErrorKind::unsupported, image.error().message});
  auto prepared = interpreter::prepare(std::move(module), bindings);
  if (!prepared)
    return failure(
        SerialError{SerialErrorKind::unsupported, prepared.error().message});
  // Move changed the owner, so borrow its final payload rather than the source.
  image->bytes = prepared->module().image.bytes;
  return execute_module(*image, nullptr, execution, {}, &*prepared);
}
} // namespace reemotion::runtime
