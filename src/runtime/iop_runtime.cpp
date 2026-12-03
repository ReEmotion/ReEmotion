#include "iop_state.hpp"
#include "reemotion/interpreter/iop_interpreter.hpp"
#include "reemotion/ps2/iop_cycles.h"
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <cstring>

namespace reemotion::runtime {
using profiling::RuntimeMetric;
namespace {
// These are owner-recognized return gates, not mapped executable RAM.
constexpr unsigned module_return = 0xfffffff0, rpc_return = 0xfffffff4;
#if REEMOTION_ENABLE_PROFILING
// Timestamp context only: retain the actual IOP counter alongside the existing
// EE virtual-time anchor. No scheduling or guest-time changes are made here.
class IopProgressTrace {
  const std::uint64_t &ticks_;
  const bool idle_;
  profiling::SegmentScope scope_;

public:
  IopProgressTrace(const std::uint64_t &ticks, std::uint64_t target,
                   std::uint64_t budget, bool idle)
      : ticks_(ticks), idle_(idle),
        scope_(profiling::PointKind::iop_sync, target,
               std::uint32_t(std::min(budget, std::uint64_t(UINT32_MAX)))) {
    profiling::point(profiling::PointKind::iop_time, ticks_, idle_ ? 2 : 0);
  }
  ~IopProgressTrace() {
    profiling::point(profiling::PointKind::iop_time, ticks_, idle_ ? 3 : 1);
  }
};
#endif
} // namespace
IopRuntime::IopRuntime(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
IopRuntime::~IopRuntime() { reset(); }
Result<void>
IopRuntime::attach_memory_cards(const std::filesystem::path &root) {
  auto result = impl_->hardware.attach_cards(root);
  if (!result)
    return failure(iop_error(result.error().message));
  return {};
}
Result<std::unique_ptr<IopRuntime>>
IopRuntime::create(RpcRegistry &registry,
                   std::span<const IopNativeModule> native, bool force,
                   IopMmio mmio, std::shared_ptr<CdvdDrive> drive,
                   HostFileSystem *files, std::shared_ptr<AudioBuffer> audio) {
  if (bool(mmio.read) != bool(mmio.write))
    return failure(iop_error("Incomplete IOP MMIO binding"));
  auto impl = std::make_unique<Impl>(registry);
  impl->natives.assign(native.begin(), native.end());
  impl->force_interpreter = force;
  impl->mmio = mmio;
  auto media_ready = impl->hardware.initialize(std::move(audio));
  if (!media_ready)
    return failure(iop_error(media_ready.error().message));
  impl->drive = drive ? std::move(drive) : std::make_shared<CdvdDrive>();
  if (!files) {
    impl->owned_files = std::make_unique<HostFileSystem>(
        std::filesystem::path{}, impl->drive->image);
    files = impl->owned_files.get();
  }
  impl->host_files = files;
  return std::unique_ptr<IopRuntime>(new IopRuntime(std::move(impl)));
}
Result<std::span<std::byte>> IopRuntime::Impl::memory(std::uint32_t address,
                                                      std::size_t bytes) {
  if (address >= 0x80000000 && address < 0xc0000000)
    address &= 0x1fffffff;
  if (address > ram.size() || bytes > ram.size() - address)
    return failure(iop_error("IOP memory range is outside RAM"));
  return std::span(ram).subspan(address, bytes);
}
Result<std::uint32_t> IopRuntime::Impl::allocate(std::uint32_t bytes,
                                                 std::uint32_t fixed) {
  if (!bytes || bytes > iop::ram_bytes - 0x10000)
    return failure(iop_error("Invalid IOP allocation size"));
  bytes = (bytes + 255) & ~255u;
  std::uint32_t address = fixed ? fixed : 0x10000;
  if (address & 255)
    return failure(iop_error("IOP fixed allocation must be 256-byte aligned"));
  for (const auto &[at, size] : allocations) {
    if (address <= at && bytes <= at - address)
      break;
    if (address < at + size) {
      if (fixed)
        return failure(iop_error("IOP fixed allocation overlaps live storage"));
      address = at + size;
    }
  }
  if (address > ram.size() || bytes > ram.size() - address)
    return failure(iop_error("IOP RAM allocation exhausted"));
  allocations.emplace(address, bytes);
  std::fill_n(ram.begin() + address, bytes, std::byte{});
  return address;
}
Result<std::string> IopRuntime::Impl::string(std::uint32_t address,
                                             std::size_t max) {
  std::string text;
  for (std::size_t n = 0; n < max; ++n) {
    if (n > UINT32_MAX - address)
      break;
    auto byte = memory(address + n, 1);
    if (!byte)
      return failure(byte.error());
    if ((*byte)[0] == std::byte{})
      return text;
    text.push_back(static_cast<char>((*byte)[0]));
  }
  return failure(iop_error("Unterminated IOP string"));
}
std::uint32_t IopRuntime::Impl::read(void *p, std::uint32_t address,
                                     std::uint32_t width,
                                     std::uint32_t *value) {
  auto &self = *static_cast<Impl *>(p);
  if (address >= 0x80000000 && address < 0xc0000000)
    address &= 0x1fffffff;
  if (width == 4 && address >= 0x1f801070 && address <= 0x1f801078 &&
      !(address & 3)) {
    *value = address == 0x1f801070
                 ? self.interrupt_status | (self.hardware.dma_irq() ? 8u : 0u) |
                       self.hardware.sound_interrupt()
             : address == 0x1f801074 ? self.interrupt_mask
                                     : self.interrupt_control;
    if (address == 0x1f801078)
      self.interrupt_control = 0;
    return 0;
  }
  if (IopHardware::owns(address)) {
    std::uint32_t result{};
    const auto status =
        self.hardware.read(address, width, result, self.execution_tick());
    if (!status)
      *value = result;
    return status;
  }
  if (IopCounters::owns(address)) {
    self.interrupt_status |= self.counters.advance(self.execution_tick());
    std::uint32_t result{};
    const auto status = self.counters.read(address, width, result);
    if (!status)
      *value = result;
    return status;
  }
  auto bytes = self.memory(address, width);
  if (!bytes)
    return self.mmio.read
               ? self.mmio.read(self.mmio.owner, address, width, value)
               : REEMOTION_RUNTIME_UNSUPPORTED;
  if (width != 1 && width != 2 && width != 4)
    return REEMOTION_RUNTIME_UNSUPPORTED;
  *value = 0;
  for (unsigned n = 0; n < width; ++n)
    *value |= std::to_integer<std::uint32_t>((*bytes)[n]) << (8 * n);
  return 0;
}
std::uint32_t IopRuntime::Impl::write(void *p, std::uint32_t address,
                                      std::uint32_t width,
                                      std::uint32_t value) {
  auto &self = *static_cast<Impl *>(p);
  if (address >= 0x80000000 && address < 0xc0000000)
    address &= 0x1fffffff;
  if (width == 4 && address >= 0x1f801070 && address <= 0x1f801078 &&
      !(address & 3)) {
    if (address == 0x1f801070)
      self.interrupt_status &= value;
    if (address == 0x1f801074)
      self.interrupt_mask =
          (self.interrupt_mask & UINT64_C(0xffffffff00000000)) | value;
    if (address == 0x1f801078)
      self.interrupt_control = value & 1;
    return 0;
  }
  if (IopHardware::owns(address)) {
    return self.hardware.write(address, width, value, self.execution_tick());
  }
  if (IopCounters::owns(address)) {
    self.interrupt_status |= self.counters.advance(self.execution_tick());
    return self.counters.write(address, width, value);
  }
  auto bytes = self.memory(address, width);
  if (!bytes)
    return self.mmio.write
               ? self.mmio.write(self.mmio.owner, address, width, value)
               : REEMOTION_RUNTIME_UNSUPPORTED;
  if (width != 1 && width != 2 && width != 4)
    return REEMOTION_RUNTIME_UNSUPPORTED;
  for (unsigned n = 0; n < width; ++n)
    (*bytes)[n] = std::byte(value >> (8 * n));
  return 0;
}
Result<std::uint32_t> IopRuntime::load(std::span<const std::byte> bytes) {
  impl_->idle_valid = false;
  auto image = iop::parse_irx(bytes);
  if (!image)
    return failure(image.error());
  // Keep an owned SDK ModuleInfo record and its name outside executable bytes.
  auto base = impl_->allocate(image->memory + image->alignment +
                              iop_module_record_bytes);
  if (!base)
    return failure(base.error());
  const auto address = (*base + image->alignment - 1) & ~(image->alignment - 1);
  auto installed = iop::install_irx(*image, impl_->ram, address);
  if (!installed) {
    impl_->allocations.erase(*base);
    return failure(installed.error());
  }
  if (impl_->next_module == UINT32_MAX) {
    impl_->allocations.erase(*base);
    return failure(iop_error("IOP module identity exhausted"));
  }
  const auto id = impl_->next_module++;
  Impl::Module module;
  module.allocation = *base;
  module.record = (address + image->memory + 3) & ~3u;
  module.info = {
      id,    address, installed->entry, installed->gp, installed->memory,
      false, 0};
  module.installed = std::move(*installed);
  module.image = std::move(*image);
  module.installed_bytes.assign(impl_->ram.begin() + address,
                                impl_->ram.begin() + address +
                                    module.info.bytes);
  for (const auto &library : module.installed.exports) {
    const auto begin = library.address - address;
    const auto end = begin + 20 + (library.functions.size() + 1) * 4;
    module.export_ranges.emplace_back(begin, end);
  }
  std::sort(module.export_ranges.begin(), module.export_ranges.end());
  for (const auto &segment : module.image.segments) {
    if (!(segment.flags & 4))
      continue;
    auto begin = segment.address;
    const auto end = begin + std::uint32_t(segment.bytes.size());
    for (const auto &[table_begin, table_end] : module.export_ranges) {
      if (table_end <= begin || table_begin >= end)
        continue;
      if (begin < table_begin)
        module.code_ranges.emplace_back(begin, table_begin);
      begin = std::min(end, table_end);
    }
    if (begin < end)
      module.code_ranges.emplace_back(begin, end);
  }
  if (!impl_->force_interpreter)
    for (const auto &native : impl_->natives)
      if (native.source.size() == bytes.size() &&
          std::equal(bytes.begin(), bytes.end(), native.source.begin())) {
        module.native = native.entry;
        break;
      }
  for (const auto &library : module.installed.imports)
    for (unsigned n = 0; n < library.functions.size(); ++n)
      impl_->gates.emplace(
          library.functions[n],
          Impl::Gate{id, library.ordinals[n], library.name, library.version});
  impl_->modules.emplace(id, std::move(module));
  impl_->sync_loadcore();
  return id;
}
void IopRuntime::Impl::sync_loadcore() {
  // The low HLE-owned area is excluded from the ordinary allocator. Only
  // genuinely installed modules and registered guest libraries are published.
  constexpr auto internals = iop_loadcore_internals;
  unsigned previous = 0;
  iop_put(ram, internals + 16,
          modules.empty() ? 0 : modules.begin()->second.record);
  iop_put(ram, internals + 20, modules.size());
  iop_put(ram, internals + 24, next_module);
  for (auto &[id, module] : modules) {
    const auto at = module.record;
    if (previous)
      iop_put(ram, previous, at);
    previous = at;
    std::fill_n(ram.begin() + at, iop_module_record_bytes, std::byte{});
    iop_put(ram, at + 4, at + iop_module_info_bytes);
    iop_put(ram, at + 8, module.image.version);
    iop_put(ram, at + 12, id);
    iop_put(ram, at + 16, module.info.entry);
    iop_put(ram, at + 20, module.info.gp);
    iop_put(ram, at + 24, module.info.base);
    unsigned text = 0, data = 0, bss = 0;
    for (const auto &s : module.image.segments) {
      if (s.flags & 4)
        text += s.memory;
      else {
        data += s.bytes.size();
        bss += s.memory - s.bytes.size();
      }
    }
    iop_put(ram, at + 28, text);
    iop_put(ram, at + 32, data);
    iop_put(ram, at + 36, bss);
    std::memcpy(ram.data() + at + iop_module_info_bytes,
                module.image.name.c_str(), module.image.name.size());
  }
  previous = 0;
  for (const auto &[name, library] : libraries) {
    iop_put(ram, library.table.address, previous);
    previous = library.table.address;
  }
  iop_put(ram, internals, previous);
  iop_put(ram, internals + 4,
          libraries.empty() ? 0 : libraries.begin()->second.table.address);
}
Result<unsigned> IopRuntime::Impl::create_thread(unsigned module,
                                                 unsigned entry, unsigned stack,
                                                 unsigned priority) {
  if ((entry & 3) || !memory(entry, 4) || priority < 1 || priority > 126 ||
      stack < 256 || stack > 1024 * 1024 || next_thread == UINT32_MAX)
    return failure(iop_error("Invalid IOP thread descriptor"));
  auto allocation = allocate(stack);
  if (!allocation)
    return failure(allocation.error());
  Thread thread;
  thread.id = next_thread++;
  thread.module = module;
  thread.entry = entry;
  thread.stack = *allocation;
  thread.stack_bytes = (stack + 255) & ~255u;
  thread.priority = priority;
  thread.initial_priority = priority;
  thread.cpu.pc = entry;
  thread.cpu.gpr[29] = *allocation + thread.stack_bytes - 16;
  thread.cpu.gpr[31] = module_return;
  if (const auto m = modules.find(module); m != modules.end())
    thread.cpu.gpr[28] = m->second.info.gp;
  const auto id = thread.id;
  threads.emplace(id, std::move(thread));
  return id;
}
Result<void> IopRuntime::start(std::uint32_t id,
                               std::span<const std::byte> args) {
  impl_->idle_valid = false;
  auto found = impl_->modules.find(id);
  if (found == impl_->modules.end() || found->second.info.started ||
      args.size() > 4096)
    return failure(iop_error("IOP module cannot be started"));
  auto thread = impl_->create_thread(id, found->second.info.entry, 8192, 32);
  if (!thread)
    return failure(thread.error());
  auto &t = impl_->threads.at(*thread);
  if (!args.empty()) {
    auto memory = impl_->memory(t.stack, args.size());
    std::copy(args.begin(), args.end(), memory->begin());
    // A module entry receives argc/argv. Arguments are NUL-separated words.
    auto argv = (t.stack + args.size() + 3) & ~3u;
    unsigned count = 0, offset = 0;
    while (offset < args.size()) {
      if (count == 64 || args.back() != std::byte{}) {
        impl_->allocations.erase(t.stack);
        impl_->set_wait(t, Impl::Wait::dormant);
        impl_->threads.erase(*thread);
        return failure(iop_error("Invalid IRX start arguments"));
      }
      iop_put(impl_->ram, argv + count * 4, t.stack + offset);
      while (offset < args.size() && args[offset++] != std::byte{}) {
      }
      ++count;
    }
    iop_put(impl_->ram, argv + count * 4, 0);
    t.cpu.gpr[4] = count;
    t.cpu.gpr[5] = argv;
  }
  if (auto ready = impl_->make_ready(t); !ready)
    return ready;
  found->second.info.started = true;
  return {};
}
void IopRuntime::Impl::return_from(Thread &thread, std::uint32_t result) {
  if (thread.cpu.load_pending && thread.cpu.load_reg)
    thread.cpu.gpr[thread.cpu.load_reg] = thread.cpu.load_value;
  thread.cpu.load_pending = 0;
  thread.cpu.branch_pending = 0;
  thread.cpu.pc = thread.cpu.gpr[31];
  thread.cpu.gpr[2] = result;
  thread.cpu.gpr[0] = 0;
}
void IopRuntime::Impl::set_wait(Thread &thread, Wait wait) {
#if REEMOTION_ENABLE_PROFILING
  profiling::point(profiling::PointKind::iop_thread,
                   (std::uint64_t(thread.id) << 32) |
                       (std::uint64_t(thread.wait) << 24) |
                       (std::uint64_t(wait) << 16) | thread.priority,
                   thread.cpu.pc);
  profiling::point(profiling::PointKind::iop_thread_time, ticks, thread.id);
#endif
  auto head = [&](Wait state) -> Thread ** {
    if (state == Wait::ready)
      return &ready_head;
    if (state == Wait::delay)
      return &delay_head;
    if (state == Wait::cdvd)
      return &cdvd_head;
    if (state == Wait::cdvd_stream)
      return &cdvd_stream_head;
    return nullptr;
  };
  if (thread.scheduled) {
    if (thread.schedule_previous)
      thread.schedule_previous->schedule_next = thread.schedule_next;
    else
      *head(thread.wait) = thread.schedule_next;
    if (thread.schedule_next)
      thread.schedule_next->schedule_previous = thread.schedule_previous;
    thread.schedule_previous = thread.schedule_next = nullptr;
    thread.scheduled = false;
  }
  idle_valid = false;
  thread.wait = wait;
  auto **link = head(wait);
  if (!link)
    return;
  Thread *previous = nullptr;
  auto before = [&](const Thread &other) {
    if (wait == Wait::ready)
      return thread.priority < other.priority ||
             (thread.priority == other.priority &&
              thread.ready_order < other.ready_order);
    if (wait == Wait::delay && thread.wake_tick != other.wake_tick)
      return thread.wake_tick < other.wake_tick;
    return thread.id < other.id;
  };
  while (*link && !before(**link)) {
    previous = *link;
    link = &previous->schedule_next;
  }
  thread.schedule_previous = previous;
  thread.schedule_next = *link;
  if (*link)
    (*link)->schedule_previous = &thread;
  *link = &thread;
  thread.scheduled = true;
}
Result<void> IopRuntime::Impl::wake_delayed() {
  if (!delay_head || delay_head->wake_tick > ticks)
    return {};
  // Preserve the former ID-order admission when multiple delays are due at
  // this owner boundary, even if they have different elapsed deadlines.
  std::vector<Thread *> due;
  while (delay_head && delay_head->wake_tick <= ticks) {
    auto *thread = delay_head;
    set_wait(*thread, Wait::dormant);
    due.push_back(thread);
  }
  std::sort(due.begin(), due.end(),
            [](auto *a, auto *b) { return a->id < b->id; });
  for (auto *thread : due) {
#if REEMOTION_ENABLE_PROFILING
    profile.add(RuntimeMetric::iop_thread_visits);
#endif
    if (auto ready = make_ready(*thread); !ready)
      return ready;
  }
  return {};
}
Result<void> IopRuntime::Impl::make_ready(Thread &thread) {
  if (next_ready_order == UINT64_MAX)
    return failure(iop_error("IOP ready queue identity exhausted"));
  thread.ready_order = ++next_ready_order;
  set_wait(thread, Wait::ready);
  return {};
}
Result<void> IopRuntime::Impl::finish(Thread &thread) {
  if (thread.rpc) {
    const auto server = servers.find(thread.rpc_server);
    if (server == servers.end() || server->second.thread != thread.id)
      return failure(iop_error("Accepted IOP RPC lost its server"));
    const auto &request = thread.rpc->second;
#if REEMOTION_ENABLE_PROFILING
    profiling::point(profiling::PointKind::iop_rpc, thread.rpc->first, 2);
    profiling::point(profiling::PointKind::iop_rpc_time, ticks, thread.id);
#endif
    auto result = memory(thread.cpu.gpr[2], request.receive_size);
    if (!result)
      return failure(result.error());
    RpcReply reply;
    reply.result.assign(result->begin(), result->end());
    replies.emplace_back(thread.rpc->first, std::move(reply));
    thread.rpc.reset();
    // Return to the retained sceSifRpcLoop gate. No guest call is replayed.
    thread.cpu.pc = thread.rpc_continuation;
    set_wait(thread, Wait::rpc);
    thread.wait_id = server->second.record;
    thread.rpc_server = 0;
  } else {
    auto found = modules.find(thread.module);
    if (found != modules.end())
      found->second.info.result = static_cast<std::int32_t>(thread.cpu.gpr[2]);
    if (found != modules.end() && thread.entry == found->second.info.entry)
      found->second.info.entry_completed = true;
    if (found != modules.end() && found->second.stopping &&
        thread.entry == found->second.info.entry) {
      if ((thread.cpu.gpr[2] & 3) != 1)
        return failure(
            iop_error("IRX stop entry did not return NON_RESIDENT_END"));
      for (const auto &[id, other] : threads)
        if (other.module == thread.module && other.id != thread.id &&
            other.wait != Wait::dormant)
          return failure(iop_error("IRX stop left a live module thread"));
      for (const auto &[id, server] : servers)
        if (threads.contains(server.thread) &&
            threads.at(server.thread).module == thread.module)
          return failure(iop_error("IRX stop left a registered server"));
      found->second.stopping = false;
      found->second.info.started = false;
    }
    set_wait(thread, Wait::dormant);
  }
  return {};
}
Result<RpcReply> IopRuntime::Impl::rpc(void *owner, const RpcRequest &request) {
  auto &server = *static_cast<Server *>(owner);
  server.runtime->idle_valid = false;
  if (request.arguments.size() > 64 * 1024 || request.receive_size > 64 * 1024)
    return failure(
        iop_error("IOP RPC transfer exceeds the supported buffer limit"));
  if (!server.runtime->memory(server.buffer, request.arguments.size()))
    return failure(iop_error("IOP RPC request buffer is outside RAM"));
  server.requests.emplace_back(request.sequence, request);
#if REEMOTION_ENABLE_PROFILING
  profiling::point(profiling::PointKind::iop_rpc, request.sequence, 0);
  profiling::point(profiling::PointKind::iop_rpc_time, server.runtime->ticks,
                   server.thread);
  profiling::point(profiling::PointKind::iop_rpc_method, server.record,
                   request.method);
#endif
  ++server.runtime->stats.rpc_calls;
  RpcReply reply;
  reply.pending = true;
  return reply;
}
std::uint64_t IopRuntime::time_ticks() const noexcept { return impl_->ticks; }
Result<void> IopRuntime::advance_time(std::uint64_t absolute_tick,
                                      std::uint64_t budget) {
  if (absolute_tick < impl_->ticks)
    return failure(iop_error("IOP absolute time moved backwards"));
  if (try_advance_idle(absolute_tick, budget))
    return {};
#if REEMOTION_ENABLE_PROFILING
  IopProgressTrace trace(impl_->ticks, absolute_tick, budget, false);
#endif
  return advance(std::min(budget, absolute_tick - impl_->ticks));
}
bool IopRuntime::try_advance_idle(std::uint64_t absolute_tick,
                                  std::uint64_t budget) {
  if (absolute_tick < impl_->ticks)
    return false;
  const auto admitted = std::min(budget, absolute_tick - impl_->ticks);
  const auto until = impl_->ticks + admitted;
  if (impl_->idle_current() &&
      (!impl_->idle_until || until < impl_->idle_until)) {
#if REEMOTION_ENABLE_PROFILING
    IopProgressTrace trace(impl_->ticks, absolute_tick, budget, true);
    impl_->profile.add(RuntimeMetric::iop_idle_fast_calls);
    impl_->profile.add(RuntimeMetric::iop_idle_fast_ticks, admitted);
#endif
    // No guest instruction, due callback, DMA, drive or counter event can
    // occur here. Counter values are materialized before guest work resumes.
    impl_->ticks = until;
    return true;
  }
  return false;
}
bool IopRuntime::try_advance_idle_exact(std::uint64_t absolute_tick,
                                        std::uint64_t budget) {
  if (absolute_tick < impl_->ticks || absolute_tick - impl_->ticks > budget)
    return false;
  return try_advance_idle(absolute_tick, budget);
}
bool IopRuntime::set_hsync(std::uint32_t numerator, std::uint32_t denominator) {
  impl_->idle_valid = false;
  return impl_->counters.set_hsync(numerator, denominator);
}
std::uint64_t IopRuntime::next_deadline() const { return query_deadline(true); }
std::uint64_t IopRuntime::next_event_deadline() const {
  return query_deadline(false);
}
std::uint64_t IopRuntime::query_deadline(bool include_cpu_completion) const {
#if REEMOTION_ENABLE_PROFILING
  impl_->profile.add(RuntimeMetric::iop_deadline_queries);
#endif
  if (impl_->idle_current())
    return impl_->idle_next;
  std::uint64_t next{};
  const auto offer = [&](std::uint64_t tick) {
    if (tick > impl_->ticks && (!next || tick < next))
      next = tick;
  };
  if (include_cpu_completion && impl_->instruction_debt)
    offer(impl_->ticks + impl_->instruction_debt);
  for (auto *thread = impl_->delay_head; thread; thread = thread->schedule_next)
    if (thread->wake_tick > impl_->ticks) {
      offer(thread->wake_tick);
      break;
    }
  if (impl_->interrupts_enabled && impl_->interrupt_control &&
      !impl_->callbacks.empty())
    offer(impl_->callbacks.front().due_tick);
  if (impl_->alarm_count && impl_->interrupts_enabled &&
      impl_->interrupt_control)
    for (const auto &alarm : impl_->alarms)
      if (alarm && !alarm->queued)
        offer(alarm->handler.due_tick);
  offer(impl_->counters.next_event(impl_->interrupt_mask &
                                   ~impl_->interrupt_status));
  offer(impl_->drive->deadline());
  offer(impl_->hardware.next_event());
  return next;
}
Result<void> IopRuntime::notify_vblank(std::uint32_t phase,
                                       std::uint64_t at_tick) {
  if (phase > 1)
    return failure(iop_error("Invalid IOP VBlank phase"));
  auto &p = *impl_;
  p.idle_valid = false;
  at_tick = std::max(at_tick, p.ticks);
  if (!p.callbacks.empty() && p.callbacks.back().due_tick > at_tick)
    return failure(iop_error("IOP callback event time is out of order"));
  std::vector<Impl::VblankHandler> handlers;
  for (const auto &handler : p.vblank_handlers)
    if (handler && handler->phase == phase)
      handlers.push_back(*handler);
  if (handlers.size() > 256 - p.callbacks.size())
    return failure(iop_error("IOP callback queue exceeds its bound"));
  std::stable_sort(
      handlers.begin(), handlers.end(),
      [](const auto &a, const auto &b) { return a.priority < b.priority; });
  for (auto handler : handlers) {
    handler.due_tick = at_tick;
    p.callbacks.push_back(handler);
  }
  return {};
}
Result<void> IopRuntime::advance(std::uint64_t budget) {
  auto &p = *impl_;
  p.idle_valid = false;
#if REEMOTION_ENABLE_PROFILING
  p.profile.add(RuntimeMetric::iop_advance_calls);
  profiling::SegmentScope segment(profiling::PointKind::iop, budget);
  p.profile.add(RuntimeMetric::iop_budget_ticks, budget);
  if (!budget)
    p.profile.add(RuntimeMetric::iop_zero_budget);
  if (budget == 1)
    p.profile.add(RuntimeMetric::iop_one_budget);
#endif
  if (budget > UINT64_MAX - p.ticks)
    return failure(iop_error("IOP virtual time overflow"));
#if REEMOTION_ENABLE_PROFILING
  std::optional<profiling::SegmentScope> phase;
  phase.emplace(profiling::PointKind::iop, p.ticks, 1);
#endif
  for (auto &[id, server] : p.servers) {
    auto found = p.threads.find(server.thread);
    if (server.requests.empty() || found == p.threads.end() ||
        found->second.wait != Impl::Wait::rpc)
      continue;
    auto &t = found->second;
    t.rpc = std::move(server.requests.front());
    server.requests.pop_front();
    const auto &request = t.rpc->second;
#if REEMOTION_ENABLE_PROFILING
    profiling::point(profiling::PointKind::iop_rpc, t.rpc->first, 1);
    profiling::point(profiling::PointKind::iop_rpc_time, p.ticks, t.id);
#endif
    auto data = p.memory(server.buffer, request.arguments.size());
    std::copy(request.arguments.begin(), request.arguments.end(),
              data->begin());
    t.cpu.pc = server.function;
    t.cpu.gpr[4] = request.method;
    t.cpu.gpr[5] = server.buffer;
    t.cpu.gpr[6] = request.arguments.size();
    t.cpu.gpr[31] = rpc_return;
    t.cpu.branch_pending = t.cpu.load_pending = 0;
    if (auto ready = p.make_ready(t); !ready)
      return ready;
    t.wait_id = server.record;
    t.rpc_server = server.record;
  }
#if REEMOTION_ENABLE_PROFILING
  phase.reset();
#endif
  const auto alarm_due = [&] {
    return p.alarm_count &&
           std::any_of(p.alarms.begin(), p.alarms.end(),
                       [&](const auto &alarm) {
                         return alarm && !alarm->queued &&
                                alarm->handler.due_tick <= p.ticks;
                       });
  };
  while (budget || alarm_due() ||
         (p.drive->deadline() && p.drive->deadline() <= p.ticks) ||
         (p.hardware.next_event() && p.hardware.next_event() <= p.ticks)) {
#if REEMOTION_ENABLE_PROFILING
    phase.emplace(profiling::PointKind::iop, p.ticks, 2);
    p.profile.add(RuntimeMetric::iop_iterations);
#endif
    if (p.alarm_count)
      for (auto &alarm : p.alarms) {
        if (!alarm || alarm->queued || alarm->handler.due_tick > p.ticks)
          continue;
        if (p.callbacks.size() == 256)
          return failure(iop_error("IOP alarm callback queue exceeds bounds"));
        const auto &event = alarm->handler;
        const auto at =
            std::upper_bound(p.callbacks.begin(), p.callbacks.end(),
                             event.due_tick, [](auto tick, const auto &queued) {
                               return tick < queued.due_tick;
                             });
        p.callbacks.insert(at, event);
        alarm->queued = true;
      }
    if (const auto status = p.hardware.advance_dma(p.ticks, p.ram))
      return failure(iop_error("IOP DMA failed after acceptance; status " +
                               std::to_string(status)));
    if (p.hardware.take_sio2_interrupt())
      p.interrupt_status |= 1u << 17;
    if (p.drive->deadline() && p.drive->deadline() <= p.ticks) {
      auto command = p.drive->complete(p.ticks);
      if (!command)
        return failure(command.error());
      if (*command) {
        auto &completed = **command;
        if (!completed.bytes.empty()) {
          auto target = p.memory(completed.destination, completed.bytes.size());
          if (!target)
            return failure(target.error());
          std::copy(completed.bytes.begin(), completed.bytes.end(),
                    target->begin());
        }
        if (p.cdvd_callback && completed.reason) {
          if (p.callbacks.size() == 256)
            return failure(iop_error("IOP CDVD callback queue exceeds bounds"));
          auto event = *p.cdvd_callback;
          event.argument = completed.reason;
          event.due_tick = p.ticks;
          const auto at = std::upper_bound(p.callbacks.begin(),
                                           p.callbacks.end(), event.due_tick,
                                           [](auto tick, const auto &queued) {
                                             return tick < queued.due_tick;
                                           });
          p.callbacks.insert(at, event);
        }
      }
    }
    if (auto resumed = p.resume_cdvd_stream(); !resumed)
      return resumed;
    if (!p.drive->busy())
      while (p.cdvd_head) {
#if REEMOTION_ENABLE_PROFILING
        p.profile.add(RuntimeMetric::iop_thread_visits);
#endif
        if (auto ready = p.make_ready(*p.cdvd_head); !ready)
          return ready;
      }
    if (!budget)
      break;
    p.interrupt_status |= p.counters.advance(p.ticks);
    if (p.interrupts_enabled && p.interrupt_control) {
      const auto lines =
          (p.interrupt_status | (p.hardware.dma_irq() ? 8u : 0u) |
           p.hardware.sound_interrupt() | p.hardware.dma_interrupts()) &
          p.interrupt_mask & ~p.queued_interrupts;
      for (std::uint32_t line = 0; line < 46; ++line) {
        if (!(lines & (UINT64_C(1) << line)))
          continue;
        const auto handler = p.interrupt_handlers.find(line);
        if (handler == p.interrupt_handlers.end())
          continue;
        if (p.callbacks.size() == 256)
          return failure(
              iop_error("IOP interrupt callback queue exceeds bounds"));
        const auto &h = handler->second;
        const Impl::VblankHandler event{
            line,     0,
            h.entry,  h.argument,
            h.module, h.generation,
            p.ticks,  Impl::CallbackKind::interrupt};
        const auto at =
            std::upper_bound(p.callbacks.begin(), p.callbacks.end(),
                             event.due_tick, [](auto tick, const auto &queued) {
                               return tick < queued.due_tick;
                             });
        p.callbacks.insert(at, event);
        p.queued_interrupts |= UINT64_C(1) << line;
      }
    }
#if REEMOTION_ENABLE_PROFILING
    phase.emplace(profiling::PointKind::iop, p.ticks, 3);
#endif
    if (p.instruction_debt) {
      // Device progress and IRQ queuing above remain live during instruction
      // latency. CPU callbacks/preemption wait for the instruction boundary.
      auto paid = std::min(budget, std::uint64_t(p.instruction_debt));
      const auto deadline = next_deadline();
      if (deadline)
        paid = std::min(paid, deadline - p.ticks);
      p.instruction_debt -= paid;
      p.ticks += paid;
      budget -= paid;
      continue;
    }
    if (!p.callback && p.interrupts_enabled && p.interrupt_control &&
        !p.callbacks.empty() && p.callbacks.front().due_tick <= p.ticks) {
      const auto event = p.callbacks.front();
      const auto irq = p.interrupt_handlers.find(event.phase);
      const bool interrupt = event.kind == Impl::CallbackKind::interrupt;
      const bool live =
          interrupt ? (irq != p.interrupt_handlers.end() &&
                       irq->second.generation == event.generation &&
                       (p.interrupt_mask & (UINT64_C(1) << event.phase)))
          : event.kind == Impl::CallbackKind::cdvd
              ? p.cdvd_callback &&
                    p.cdvd_callback->generation == event.generation
          : event.kind == Impl::CallbackKind::alarm
              ? std::any_of(p.alarms.begin(), p.alarms.end(),
                            [&](const auto &alarm) {
                              return alarm && alarm->handler.generation ==
                                                  event.generation;
                            })
              : std::any_of(p.vblank_handlers.begin(), p.vblank_handlers.end(),
                            [&](const auto &h) {
                              return h && h->generation == event.generation;
                            });
      if (!live) {
        if (interrupt)
          p.queued_interrupts &= ~(UINT64_C(1) << event.phase);
        p.callbacks.pop_front();
        continue;
      }
      const auto module = p.modules.find(event.module);
      if (module == p.modules.end())
        return failure(iop_error("IOP callback owner is no longer loaded"));
      if (!p.callback_stack) {
        auto allocated = p.allocate(8192);
        if (!allocated)
          return failure(allocated.error());
        p.callback_stack = *allocated;
      }
      p.callback.emplace();
      auto &frame = *p.callback;
      frame.callback = true;
      if (event.kind == Impl::CallbackKind::alarm)
        frame.alarm_generation = event.generation;
      frame.module = event.module;
      frame.cpu.pc = event.entry;
      frame.cpu.gpr[4] = event.argument;
      frame.cpu.gpr[28] = module->second.info.gp;
      frame.cpu.gpr[29] = p.callback_stack + 8192 - 32;
      frame.cpu.gpr[31] = Impl::callback_return;
      frame.wait = Impl::Wait::ready;
      if (interrupt) {
        p.queued_interrupts &= ~(UINT64_C(1) << event.phase);
        // Explicit HLE dispatcher acknowledgment, including DMA subinterrupts.
        if (event.phase >= 32)
          p.hardware.acknowledge_dma_interrupt(event.phase);
        else
          p.interrupt_status &= ~(1u << event.phase);
      }
      p.callbacks.pop_front();
    }
    if (auto ready = p.wake_delayed(); !ready)
      return ready;
    // Quota exhaustion does not change queue order: the head keeps running.
    // make_ready/block/priority/exit operations maintain the next selection.
    Impl::Thread *thread = p.ready_head;
#if REEMOTION_ENABLE_PROFILING
    if (thread)
      p.profile.add(RuntimeMetric::iop_thread_visits);
#endif
    if (p.callback)
      thread = &*p.callback;
    if (!thread) {
#if REEMOTION_ENABLE_PROFILING
      p.profile.add(RuntimeMetric::iop_idle_iterations);
#endif
      auto next = p.ticks + budget;
      if (p.delay_head)
        next = std::min(next, p.delay_head->wake_tick);
      if (!p.callbacks.empty() && p.interrupts_enabled && p.interrupt_control)
        next = std::min(next, p.callbacks.front().due_tick);
      const auto timer =
          p.counters.next_event(p.interrupt_mask & ~p.interrupt_status);
      if (timer)
        next = std::min(next, timer);
      if (p.drive->deadline())
        next = std::min(next, p.drive->deadline());
      if (p.hardware.next_event())
        next = std::min(next, p.hardware.next_event());
      if (p.alarm_count && p.interrupts_enabled && p.interrupt_control)
        for (const auto &alarm : p.alarms)
          if (alarm && !alarm->queued)
            next = std::min(next, alarm->handler.due_tick);
      budget -= next - p.ticks;
      p.ticks = next;
      continue;
    }
    auto &t = *thread;
#if REEMOTION_ENABLE_PROFILING
    phase.emplace(profiling::PointKind::iop, p.ticks, 4);
    profiling::point(profiling::PointKind::iop_schedule, p.ticks, t.id);
#endif
    if (t.callback && t.cpu.pc == Impl::callback_return &&
        !t.cpu.branch_pending) {
      if (t.alarm_generation) {
        for (auto &alarm : p.alarms) {
          if (!alarm || alarm->handler.generation != t.alarm_generation)
            continue;
          const auto delay = t.cpu.load_pending && t.cpu.load_reg == 2
                                 ? t.cpu.load_value
                                 : t.cpu.gpr[2];
          if (!delay) {
            alarm.reset();
            --p.alarm_count;
          } else {
            if (delay > UINT64_MAX - p.ticks)
              return failure(iop_error("IOP repeated alarm deadline overflow"));
            alarm->handler.due_tick = p.ticks + delay;
            alarm->queued = false;
          }
          break;
        }
      }
      p.callback.reset();
      continue;
    }
    if (t.cpu.pc == Impl::driver_return && !t.cpu.branch_pending) {
      if (!t.driver_call)
        return failure(iop_error("IOP driver returned without a pending call"));
      auto call = std::move(*t.driver_call);
      t.driver_call.reset();
      const auto value = t.cpu.gpr[2];
      const bool success = static_cast<std::int32_t>(value) >= 0;
      auto result = value;
      using Kind = Impl::DriverCall::Kind;
      if (call.kind == Kind::init || call.kind == Kind::deinit) {
        if (success) {
          if (call.kind == Kind::deinit)
            p.drivers.erase(call.name);
          else if (!p.drivers.emplace(call.name, call.driver).second)
            return failure(
                iop_error("IOP driver registration changed during callback"));
        }
        result = success ? 0 : UINT32_MAX;
      } else {
        auto file = p.files.find(call.fd);
        if (file == p.files.end() || !file->second.pending)
          return failure(iop_error("IOP file callback lost its descriptor"));
        file->second.pending = false;
        if (call.kind == Kind::open)
          result = success ? call.fd : value;
        if ((call.kind == Kind::open && !success) ||
            (call.kind == Kind::close && success)) {
          std::fill_n(p.ram.begin() + file->second.record, 16, std::byte{});
          p.files.erase(file);
        }
      }
      t.cpu.gpr[31] = call.return_pc;
      p.return_from(t, result);
      t.cpu.gpr[28] = call.return_gp;
      continue;
    }
    if ((t.cpu.pc == module_return || t.cpu.pc == rpc_return) &&
        !t.cpu.branch_pending) {
      auto finished = p.finish(t);
      if (!finished)
        return finished;
      continue;
    }
    if (const auto gate = p.gates.find(t.cpu.pc); gate != p.gates.end()) {
      if (t.cpu.branch_pending)
        return failure(
            iop_error("IOP import gate entered with pending branch"));
      std::uint32_t cycles{};
      auto called = p.invoke(t, gate->second, cycles);
      if (!called)
        return called;
      if (!cycles || cycles > UINT64_MAX - p.ticks)
        return failure(iop_error("IOP import cycle charge is invalid"));
#if REEMOTION_ENABLE_PROFILING
      // Issued IOP cycles, including any remainder paid by later quotas.
      profiling::point(profiling::PointKind::iop_import, cycles, 0x80000000);
#endif
      // HLE completes atomically once. Its remaining CPU charge follows the
      // same owner path as a partial long instruction: no next CPU/callback,
      // no future EE time, while DMA/timers/audio continue at their deadlines.
      const auto deadline = next_deadline();
      const auto admitted =
          deadline ? std::min(budget, deadline - p.ticks) : budget;
      const auto charged = std::min(admitted, std::uint64_t(cycles));
      p.instruction_debt = cycles - charged;
      budget -= charged;
      p.ticks += charged;
      continue;
    }
#if REEMOTION_ENABLE_PROFILING
    phase.emplace(profiling::PointKind::iop, p.ticks, 5);
#endif
    auto instruction = p.memory(t.cpu.pc, 4);
    const auto physical_pc = t.cpu.pc >= 0x80000000 && t.cpu.pc < 0xc0000000
                                 ? t.cpu.pc & 0x1fffffff
                                 : t.cpu.pc;
    bool executable = false;
    Impl::Module *module = nullptr;
    for (auto &[id, candidate] : p.modules)
      for (const auto &s : candidate.image.segments)
        if ((s.flags & 4) && physical_pc >= candidate.info.base + s.address &&
            physical_pc - candidate.info.base - s.address < s.bytes.size()) {
          executable = true;
          module = &candidate;
        }
    if (!instruction || (t.cpu.pc & 3) || !executable)
      return failure(
          iop_error("IOP instruction fetch is outside executable modules"));
    for (const auto &[begin, end] : module->export_ranges)
      if (physical_pc - module->info.base >= begin &&
          physical_pc - module->info.base < end)
        return failure(
            iop_error("IOP instruction fetch enters export metadata"));
    const auto deadline = next_deadline();
    const auto admitted =
        deadline ? std::min(budget, deadline - p.ticks) : budget;
    const auto first_cycles =
        reemotion_iop_instruction_cycles_v1(iop_get(*instruction));
    const bool partial = admitted < first_cycles;
    const auto credit = partial ? std::uint64_t(first_cycles) : admitted;
    if (credit > UINT64_MAX - p.ticks)
      return failure(iop_error("IOP instruction time overflow"));
    ReEmotionIopMachineV1 machine{REEMOTION_IOP_MACHINE_LAYOUT,
                                  sizeof(ReEmotionIopMachineV1),
                                  &p,
                                  Impl::read,
                                  Impl::write,
                                  module->info.base,
                                  module->info.bytes,
                                  credit,
                                  0,
                                  0};
    std::uint32_t status = 1;
    std::uint32_t changed = UINT32_MAX;
    if (module->native) {
      bool valid = true;
#if REEMOTION_ENABLE_PROFILING
      std::uint64_t compared_bytes{};
#endif
      auto ranges = std::span(module->code_ranges);
      const std::uint32_t offset = physical_pc - module->info.base;
      std::pair<std::uint32_t, std::uint32_t> current;
      // A budget of exactly one cannot execute another constant instruction,
      // including a pending branch slot. Check its complete original word now;
      // the next owner invocation checks the next actual PC. Larger budgets
      // retain the whole-module proof and stores still return to the owner.
      if (credit == 1 &&
          std::any_of(ranges.begin(), ranges.end(), [&](const auto &range) {
            return range.first <= offset && range.second >= offset &&
                   range.second - offset >= 4;
          })) {
        current = {offset, offset + 4};
        ranges = {&current, 1};
      }
      for (const auto &[begin, end] : ranges) {
#if REEMOTION_ENABLE_PROFILING
        compared_bytes += end - begin;
#endif
        if (!std::equal(module->installed_bytes.begin() + begin,
                        module->installed_bytes.begin() + end,
                        p.ram.begin() + module->info.base + begin)) {
          valid = false;
          if (changed == UINT32_MAX) {
            const auto mismatch =
                std::mismatch(module->installed_bytes.begin() + begin,
                              module->installed_bytes.begin() + end,
                              p.ram.begin() + module->info.base + begin);
            changed =
                std::uint32_t(mismatch.first - module->installed_bytes.begin());
          }
        }
      }
#if REEMOTION_ENABLE_PROFILING
      profiling::point(profiling::PointKind::iop,
                       (compared_bytes << 32) | module->info.base, 0x80000005);
#endif
      if (valid) {
#if REEMOTION_ENABLE_PROFILING
        phase.reset();
        p.profile.add(RuntimeMetric::iop_native_calls);
#endif
        {
#if REEMOTION_ENABLE_PROFILING
          profiling::SegmentScope segment(
              profiling::PointKind::iop_native_execute,
              (std::min(admitted, std::uint64_t(UINT32_MAX)) << 32) |
                  module->info.base,
              t.cpu.pc);
#endif
          p.active_credit = credit;
          p.active_machine = &machine;
          status = module->native(&machine, &t.cpu);
          p.active_machine = nullptr;
        }
        p.stats.native_retired += machine.retired;
      }
    }
#if REEMOTION_ENABLE_PROFILING
    phase.reset();
#endif
    if (status == 1 && !machine.retired) {
#if REEMOTION_ENABLE_PROFILING
      phase.emplace(profiling::PointKind::iop, p.ticks, 8);
#endif
      if (!p.force_interpreter) {
        const std::uint32_t reason = !module->native         ? 1u
                                     : changed != UINT32_MAX ? 2u
                                                             : 4u;
        if (!(module->reported_fallbacks & reason)) {
          module->reported_fallbacks |= reason;
          const char *region = "none";
          if (changed != UINT32_MAX) {
            region = "instruction-or-embedded-data";
            for (const auto &library : module->installed.exports)
              if (module->info.base + changed >= library.address &&
                  module->info.base + changed - library.address < 20)
                region = "export-library-header";
          }
          support::log(support::LogLevel::warn, "iop-aot",
                       "Interpreter fallback: module={} base=0x{:x} pc=0x{:x} "
                       "reason={} changed_offset=0x{:x} region={}",
                       module->image.name, module->info.base, t.cpu.pc,
                       reason == 1   ? "no-matching-native"
                       : reason == 2 ? "executable-bytes-changed"
                                     : "native-dispatch-miss",
                       changed, region);
        }
      }
      p.active_credit = credit;
      p.active_machine = &machine;
      status = iop::execute_word(machine, t.cpu, iop_get(*instruction));
      p.active_machine = nullptr;
      p.stats.interpreted_retired += machine.retired;
    }
#if REEMOTION_ENABLE_PROFILING
    phase.emplace(profiling::PointKind::iop, p.ticks, 6);
#endif
    if (machine.remaining > credit)
      return failure(
          iop_error("IOP native entry increased its admitted budget"));
    const auto consumed = credit - machine.remaining;
    if (partial && machine.retired &&
        (machine.retired != 1 || consumed != first_cycles))
      return failure(iop_error(
          "IOP native cycle policy mismatch; rebuild the AOT package"));
    const auto charged = std::min(consumed, admitted);
    p.instruction_debt = consumed - charged;
    budget -= charged;
    p.stats.retired += machine.retired;
    p.ticks += charged;
#if REEMOTION_ENABLE_PROFILING
    profiling::point(profiling::PointKind::iop,
                     (std::min(consumed, std::uint64_t(UINT32_MAX)) << 32) |
                         std::min(machine.retired, std::uint64_t(UINT32_MAX)),
                     0x80000006);
#endif
    if (status != 0 && status != 1)
      return failure(iop_error(
          "IOP execution stopped at PC " + std::to_string(t.cpu.pc) +
          " with status " + std::to_string(status) + " in " +
          module->image.name + " base " + std::to_string(module->info.base) +
          " instruction " + std::to_string(iop_get(*instruction)) +
          (t.rpc && p.servers.contains(t.rpc_server)
               ? " RPC buffer " +
                     std::to_string(p.servers.at(t.rpc_server).buffer) +
                     " function " +
                     std::to_string(p.servers.at(t.rpc_server).function)
               : "")));
    if (!machine.retired)
      return failure(iop_error("IOP execution made no progress"));
  }
#if REEMOTION_ENABLE_PROFILING
  phase.emplace(profiling::PointKind::iop, p.ticks, 7);
#endif
  p.interrupt_status |= p.counters.advance(p.ticks);
  // Establish a reusable idle interval only after successful owner processing.
  // Queued RPCs are admitted at the next ordinary advance, never cached away.
  const bool runnable =
      std::any_of(p.threads.begin(), p.threads.end(), [](const auto &item) {
        return item.second.wait == Impl::Wait::ready;
      });
  const bool requests =
      std::any_of(p.servers.begin(), p.servers.end(), [](const auto &item) {
        return !item.second.requests.empty();
      });
  const bool irq =
      p.interrupts_enabled && p.interrupt_control &&
      ((p.interrupt_status | (p.hardware.dma_irq() ? 8u : 0u) |
        p.hardware.sound_interrupt() | p.hardware.dma_interrupts()) &
       p.interrupt_mask);
  if (!p.instruction_debt && !runnable && !requests && !p.callback && !irq &&
      !alarm_due()) {
    p.idle_next = next_deadline();
    p.idle_until = p.idle_next;
    // Even masked counters must latch their real events before observation.
    const auto counter = p.counters.next_event(UINT32_MAX);
    if (counter && (!p.idle_until || counter < p.idle_until))
      p.idle_until = counter;
    const auto offer = [&](std::uint64_t at) {
      if (at && (!p.idle_until || at < p.idle_until))
        p.idle_until = at;
    };
    offer(p.hardware.next_event());
    offer(p.drive->deadline());
    if (p.interrupts_enabled && p.interrupt_control && !p.callbacks.empty())
      offer(p.callbacks.front().due_tick);
    if (!p.idle_until || p.idle_until > p.ticks) {
      p.idle_work = has_work();
      p.idle_drive_deadline = p.drive->deadline();
      p.idle_drive_busy = p.drive->busy();
      p.idle_drive_generation = p.drive->generation();
      p.idle_valid = true;
    }
  }
  return {};
}
Result<void> IopRuntime::stop(std::uint32_t id) {
  impl_->idle_valid = false;
  auto found = impl_->modules.find(id);
  if (found == impl_->modules.end() || !found->second.info.started ||
      !found->second.info.entry_completed ||
      (found->second.info.result & 3) != 2 || found->second.stopping)
    return failure(iop_error("IOP module is not a removable resident"));
  for (const auto &[record, server] : impl_->servers)
    if (server.subscription.active && impl_->threads.contains(server.thread) &&
        impl_->threads.at(server.thread).module == id)
      if (!server.requests.empty() || impl_->threads.at(server.thread).rpc)
        return failure(iop_error("IOP module has an accepted RPC call"));
  auto entry = impl_->create_thread(id, found->second.info.entry, 8192, 32);
  if (!entry)
    return failure(entry.error());
  auto &thread = impl_->threads.at(*entry);
  thread.cpu.gpr[4] = UINT32_MAX;
  if (auto ready = impl_->make_ready(thread); !ready)
    return ready;
  found->second.stopping = true;
  found->second.info.entry_completed = false;
  return {};
}
Result<void> IopRuntime::unload(std::uint32_t id) {
  impl_->idle_valid = false;
  auto found = impl_->modules.find(id);
  if (found == impl_->modules.end() || found->second.info.started)
    return failure(iop_error("IOP module must be stopped before unload"));
  for (const auto &[name, driver] : impl_->drivers)
    if (driver.module == id)
      return failure(iop_error("IOP module still owns a registered driver"));
  for (const auto &handler : impl_->vblank_handlers)
    if (handler && handler->module == id)
      return failure(iop_error("IOP module still owns a VBlank handler"));
  if (impl_->cdvd_callback && impl_->cdvd_callback->module == id)
    return failure(iop_error("IOP module still owns a CDVD callback"));
  for (const auto &alarm : impl_->alarms)
    if (alarm && alarm->handler.module == id)
      return failure(iop_error("IOP module still owns an alarm"));
  if (impl_->callback && impl_->callback->module == id)
    return failure(iop_error("IOP module has a retained callback"));
  for (const auto &[name, library] : impl_->libraries)
    if (library.module == id)
      for (const auto &[other, module] : impl_->modules)
        if (other != id)
          for (const auto &import : module.installed.imports)
            if (import.name == name)
              return failure(
                  iop_error("IOP export library still has loaded clients"));
  std::erase_if(impl_->libraries,
                [id](const auto &item) { return item.second.module == id; });
  for (auto it = impl_->threads.begin(); it != impl_->threads.end();)
    if (it->second.module == id) {
      impl_->allocations.erase(it->second.stack);
      impl_->set_wait(it->second, Impl::Wait::dormant);
      it = impl_->threads.erase(it);
    } else
      ++it;
  std::erase_if(impl_->gates,
                [id](const auto &item) { return item.second.module == id; });
  impl_->allocations.erase(found->second.allocation);
  impl_->modules.erase(found);
  impl_->sync_loadcore();
  return {};
}
Result<std::span<std::byte>> IopRuntime::memory(std::uint32_t address,
                                                std::size_t bytes) {
  impl_->idle_valid = false;
  return impl_->memory(address, bytes);
}
Result<IopModuleInfo> IopRuntime::module(std::uint32_t id) const {
  auto found = impl_->modules.find(id);
  if (found == impl_->modules.end())
    return failure(iop_error("Unknown IOP module"));
  return found->second.info;
}
Result<std::uint32_t> IopRuntime::allocate(std::uint32_t size,
                                           std::uint32_t fixed) {
  return impl_->allocate(size, fixed);
}
bool IopRuntime::release(std::uint32_t address) {
  if (address == impl_->file_records)
    return false;
  if (address == impl_->callback_stack && address)
    return false;
  for (const auto &[id, module] : impl_->modules)
    if (address == module.allocation)
      return false;
  for (const auto &[id, thread] : impl_->threads)
    if (address == thread.stack)
      return false;
  return impl_->allocations.erase(address) != 0;
}
std::vector<std::pair<std::uint64_t, RpcReply>> IopRuntime::take_replies() {
  return std::exchange(impl_->replies, {});
}
const IopStats &IopRuntime::stats() const { return impl_->stats; }
bool IopRuntime::set_pad_input(std::uint32_t port, PadInput input,
                               std::uint64_t frame) {
  return impl_->hardware.set_pad_input(port, input, frame);
}
std::vector<IopSifDma> IopRuntime::take_sif_dma() {
  return std::exchange(impl_->sif_dma, {});
}
Result<void> IopRuntime::complete_sif_dma(std::uint32_t id) {
  impl_->idle_valid = false;
  const auto found = impl_->sif_dma_pending.find(id);
  if (found == impl_->sif_dma_pending.end())
    return failure(iop_error("SIF DMA completion uses a stale or unknown ID"));
  impl_->sif_dma_bytes -= found->second;
  impl_->sif_dma_pending.erase(found);
  return {};
}
void IopRuntime::Impl::report_profile() {
#if REEMOTION_ENABLE_PROFILING
  const auto snapshot = profile.take();
  profiling::publish(snapshot);
  const profiling::BinaryRecord retired{.type =
                                            profiling::RecordType::diagnostic,
                                        .kind = 5,
                                        .value0 = stats.native_retired,
                                        .value1 = stats.interpreted_retired};
  profiling::publish_binary({&retired, 1});
#endif
}
void IopRuntime::finish_audio() {
  impl_->hardware.finish();
#if REEMOTION_ENABLE_PROFILING
  impl_->report_profile();
#endif
}
bool IopRuntime::has_work() const {
#if REEMOTION_ENABLE_PROFILING
  impl_->profile.add(RuntimeMetric::iop_work_queries);
#endif
  if (impl_->idle_current())
    return impl_->idle_work;
  if (impl_->instruction_debt || impl_->drive->deadline() ||
      impl_->hardware.next_event() || !impl_->sif_dma_pending.empty())
    return true;
  if (impl_->interrupts_enabled && impl_->interrupt_control &&
      ((impl_->interrupt_status | (impl_->hardware.dma_irq() ? 8u : 0u) |
        impl_->hardware.sound_interrupt() | impl_->hardware.dma_interrupts()) &
       impl_->interrupt_mask))
    return true;
  if (impl_->callback ||
      (!impl_->callbacks.empty() && impl_->interrupts_enabled &&
       impl_->interrupt_control))
    return true;
  if (impl_->alarm_count && impl_->interrupts_enabled &&
      impl_->interrupt_control)
    return true;
  if (impl_->ready_head || impl_->delay_head)
    return true;
  for (const auto &[id, server] : impl_->servers)
    if (!server.requests.empty())
      return true;
  return false;
}
void IopRuntime::reset() {
  if (!impl_)
    return;
#if REEMOTION_ENABLE_PROFILING
  impl_->report_profile();
#endif
  impl_->idle_valid = false;
  for (const auto &[id, server] : impl_->servers)
    impl_->registry.unsubscribe(server.subscription);
  impl_->servers.clear();
  impl_->queues.clear();
  impl_->gates.clear();
  impl_->libraries.clear();
  impl_->drivers.clear();
  impl_->files.clear();
  impl_->file_records = 0;
  impl_->host_files->reset();
  impl_->callback.reset();
  impl_->callbacks.clear();
  impl_->cdvd_callback.reset();
  for (auto &alarm : impl_->alarms)
    alarm.reset();
  impl_->alarm_count = 0;
  for (auto &handler : impl_->vblank_handlers)
    handler.reset();
  impl_->callback_stack = 0;
  impl_->queued_interrupts = 0;
  impl_->ready_head = impl_->delay_head = impl_->cdvd_head =
      impl_->cdvd_stream_head = nullptr;
  impl_->threads.clear();
  impl_->modules.clear();
  impl_->allocations.clear();
  impl_->semaphores.clear();
  impl_->events.clear();
  impl_->interrupt_handlers.clear();
  impl_->hardware.reset();
  impl_->counters.reset();
  impl_->security_handlers.fill(0);
  impl_->check_kelf_path = 0;
  impl_->drive->reset();
  impl_->sif_initialized = impl_->sif_chain_enabled = false;
  impl_->replies.clear();
  impl_->sif_dma.clear();
  impl_->sif_dma_pending.clear();
  impl_->sif_dma_bytes = 0;
  std::fill(impl_->ram.begin(), impl_->ram.end(), std::byte{});
  impl_->ticks = 0;
  impl_->instruction_debt = 0;
  impl_->active_machine = nullptr;
  impl_->interrupt_status = impl_->interrupt_mask = 0;
  impl_->interrupt_control = 1;
  impl_->interrupts_enabled = true;
}
} // namespace reemotion::runtime
