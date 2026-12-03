#include "iop_sif_state.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <cstring>

namespace reemotion::runtime {
template <> struct RpcService<0x80000001> {
  static Result<RpcReply> invoke(IopSifPeer::Impl &p, const RpcRequest &r) {
    return p.fileio(r);
  }
};
template <> struct RpcService<0x80000006> {
  static Result<RpcReply> invoke(IopSifPeer::Impl &p, const RpcRequest &r) {
    return p.loadfile(r);
  }
};
template <> struct RpcService<0x80000003> {
  static Result<RpcReply> invoke(IopSifPeer::Impl &p, const RpcRequest &r) {
    return p.heap(r);
  }
};
template <> struct RpcService<0x0b0b0b00> {
  static Result<RpcReply> invoke(IopSifPeer::Impl &p, const RpcRequest &r) {
    return p.filexio(r);
  }
};
#define REEMOTION_DEVICE_RPC(ID)                                               \
  template <> struct RpcService<ID> {                                          \
    static Result<RpcReply> invoke(IopSifPeer::Impl &p, const RpcRequest &r) { \
      return p.device(ID, r);                                                  \
    }                                                                          \
  };
REEMOTION_DEVICE_RPC(0x80000592)
REEMOTION_DEVICE_RPC(0x80000593)
REEMOTION_DEVICE_RPC(0x80000595)
REEMOTION_DEVICE_RPC(0x80000597)
REEMOTION_DEVICE_RPC(0x8000059a)
REEMOTION_DEVICE_RPC(0x8000059c)
REEMOTION_DEVICE_RPC(0x80000100)
REEMOTION_DEVICE_RPC(0x80000101)
REEMOTION_DEVICE_RPC(0x8000010f)
REEMOTION_DEVICE_RPC(0x8000011f)
REEMOTION_DEVICE_RPC(0x80000400)
REEMOTION_DEVICE_RPC(0x09090900)
#undef REEMOTION_DEVICE_RPC
namespace {
constexpr unsigned command_buffer = 0x1000;
constexpr unsigned init = 0x80000002, reset = 0x80000003, rpc_end = 0x80000008,
                   rpc_bind = 0x80000009, rpc_call = 0x8000000a;
constexpr unsigned max_transfer = 1024 * 1024;
} // namespace
IopSifPeer::IopSifPeer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
IopSifPeer::~IopSifPeer() = default;
Result<std::unique_ptr<IopSifPeer>>
IopSifPeer::create(const std::filesystem::path &root,
                   std::span<const IopNativeModule> native, bool interpreter,
                   const std::filesystem::path &iso, PadInputSource input,
                   std::shared_ptr<AudioBuffer> audio) {
  std::shared_ptr<const support::IsoImage> disc;
  if (!iso.empty()) {
    auto opened = support::IsoImage::open(iso);
    if (!opened)
      return failure(opened.error());
    disc = std::move(*opened);
  }
  if (!root.empty()) {
    std::error_code error;
    std::filesystem::create_directories(root, error);
    if (error)
      return failure(Error{error, "Cannot create runtime storage directory"});
  }
  auto impl = std::make_unique<Impl>(root, std::move(disc));
  impl->pad_input = input;
  IopMmio mmio{
      impl.get(),
      [](void *owner, unsigned address, unsigned width,
         unsigned *out) -> unsigned {
        auto &p = *static_cast<Impl *>(owner);
        if (address == 0x1f80146e && width == 2) {
          *out = 0; // No DEV9 expansion interface is attached to this profile.
          return 0;
        }
        if (!p.port || width != 4 || address < 0x1d000000 ||
            address > 0x1d000030 || (address & 15))
          return REEMOTION_RUNTIME_UNSUPPORTED;
        return p.port->read_register((address - 0x1d000000) / 16 + 1, *out);
      },
      [](void *owner, unsigned address, unsigned width,
         unsigned value) -> unsigned {
        auto &p = *static_cast<Impl *>(owner);
        if (!p.port || width != 4 || address < 0x1d000000 ||
            address > 0x1d000030 || (address & 15))
          return REEMOTION_RUNTIME_UNSUPPORTED;
        return p.port->write_register((address - 0x1d000000) / 16 + 1, value);
      }};
  auto iop = IopRuntime::create(impl->registry, native, interpreter, mmio,
                                impl->drive, &impl->files, std::move(audio));
  if (!iop)
    return failure(iop.error());
  if (!root.empty()) {
    auto cards = (*iop)->attach_memory_cards(root);
    if (!cards)
      return failure(cards.error());
  }
  impl->iop = std::move(*iop);
  return std::unique_ptr<IopSifPeer>(new IopSifPeer(std::move(impl)));
}
Result<void> IopSifPeer::Impl::boot() {
  iop->reset();
  registry.reset();
  files.reset();
  bindings.clear();
  pending_calls.clear();
  cdvd_pending.reset();
  outgoing.clear();
  module_starts.clear();
  ee_buffer = 0;
  rpc_ready = false;
  reset_pending = false;
  poweroff_auto = false;
  fileio_results.fill(0);
  iop_tick_origin = 0;
  dispatch_until = 0;
  subscriptions.clear();
  // These providers are the explicit HLE startup profile. Capability templates
  // alone do not register anything; reboot recreates this activation here.
  auto builtins = registry.subscribe(
      *this, RpcServiceList<0x80000001, 0x80000003, 0x80000006, 0x0b0b0b00,
                            0x80000592, 0x80000593, 0x80000595, 0x80000597,
                            0x8000059a, 0x8000059c, 0x09090900>{});
  subscriptions.assign(builtins.begin(), builtins.end());
  auto optional_devices = registry.subscribe_fallback(
      *this, RpcServiceList<0x80000100, 0x80000101, 0x8000010f, 0x8000011f,
                            0x80000400>{});
  subscriptions.insert(subscriptions.end(), optional_devices.begin(),
                       optional_devices.end());
  return {};
}
void IopSifPeer::Impl::append(std::vector<std::byte> &chain, unsigned address,
                              std::span<const std::byte> bytes, bool terminal) {
  auto start = chain.size();
  chain.resize(start + 16 + bytes.size());
  iop_put(chain, start, (terminal ? 7u << 28 : 1u << 28) | bytes.size() / 16);
  iop_put(chain, start + 4, address);
  std::copy(bytes.begin(), bytes.end(), chain.begin() + start + 16);
}
Result<void> IopSifPeer::Impl::bind(std::span<const std::byte> packet) {
  const auto id = iop_get(packet, 32);
  support::log(support::LogLevel::debug, "iop-rpc", "Bind service={:#x}", id);
  auto service = registry.bind(id);
  auto binding = bindings.find(id);
  if (service && (binding == bindings.end() ||
                  binding->second.service.generation != service->generation)) {
    if (next_binding > UINT32_MAX - 16)
      return failure(iop_error("IOP RPC binding identity exhausted"));
    auto buffer = iop->allocate(64 * 1024);
    if (!buffer) {
      return failure(iop_error("IOP RPC binding allocation failed"));
    }
    if (binding != bindings.end()) {
      iop->release(binding->second.buffer);
    }
    // EE treats the remote server field as opaque. Keep it unique across
    // reset/re-registration even when an IOP RAM buffer address is reused.
    const auto record = next_binding;
    next_binding += 16;
    binding =
        bindings.insert_or_assign(id, Binding{*service, record, *buffer}).first;
  }
  std::vector<std::byte> response(64), chain;
  iop_put(response, 0, 64);
  iop_put(response, 8, rpc_end);
  for (unsigned at : {16, 20, 24, 28})
    iop_put(response, at, iop_get(packet, at));
  iop_put(response, 32, rpc_bind);
  if (service) {
    iop_put(response, 36, binding->second.record);
    iop_put(response, 40, binding->second.buffer);
  }
  append(chain, ee_buffer, response, true);
  outgoing.push_back(std::move(chain));
  return {};
}
Result<void> IopSifPeer::Impl::append_writes(std::vector<std::byte> &chain,
                                             std::span<const RpcWrite> writes) {
  struct Range {
    std::uint32_t begin, end;
  };
  std::vector<Range> ranges;
  ranges.reserve(writes.size());
  for (const auto &write : writes) {
    if (write.bytes.empty())
      continue;
    const auto address = ee_address(write.address);
    if (address > 0x02000000 || write.bytes.size() > 0x02000000 - address)
      return failure(iop_error("RPC output is outside EE RAM"));
    ranges.push_back(
        {address & ~15u,
         (address + static_cast<std::uint32_t>(write.bytes.size()) + 15u) &
             ~15u});
  }
  std::sort(ranges.begin(), ranges.end(),
            [](const auto &a, const auto &b) { return a.begin < b.begin; });
  std::size_t count = 0;
  for (const auto range : ranges) {
    if (count && range.begin <= ranges[count - 1].end)
      ranges[count - 1].end = std::max(ranges[count - 1].end, range.end);
    else
      ranges[count++] = range;
  }
  ranges.resize(count);
  // Capture bounded contiguous payloads rather than allocating a tree node,
  // capturing RAM and emitting a DMA tag separately for every sixteen bytes.
  // All publication still occurs through real SIF0 tags; last write wins on
  // overlap, and aligned edge bytes retain the pre-publication RAM snapshot.
  for (const auto range : ranges)
    for (auto address = range.begin; address < range.end;) {
      const auto bytes =
          std::min<std::uint32_t>(64 * 1024, range.end - address);
      auto captured = port->capture_ee(address, bytes);
      if (!captured)
        return failure(captured.error());
      for (const auto &write : writes) {
        const auto start = ee_address(write.address);
        const auto first = std::max(address, start);
        const auto last = std::min<std::uint64_t>(
            address + bytes, std::uint64_t(start) + write.bytes.size());
        if (first < last)
          std::memcpy(captured->data() + first - address,
                      write.bytes.data() + first - start, last - first);
      }
      append(chain, address, *captured, false);
      address += bytes;
    }
  return {};
}
Result<void> IopSifPeer::Impl::complete(const Pending &pending,
                                        RpcReply reply) {
  const auto packet = std::span(pending.packet);
  const bool other_data = iop_get(packet, 8) == 0x8000000c;
  const auto receive = ee_address(iop_get(packet, other_data ? 36 : 40)),
             size = iop_get(packet, other_data ? 40 : 44);
  if (reply.result.size() > size)
    return failure(iop_error("RPC result exceeds requested receive buffer"));
  if (!reply.result.empty())
    reply.writes.push_back({receive, std::move(reply.result)});
  std::vector<std::byte> chain;
  auto encoded = append_writes(chain, reply.writes);
  if (!encoded)
    return encoded;
  std::vector<std::byte> response(64);
  iop_put(response, 0, 64);
  iop_put(response, 8, rpc_end);
  for (unsigned at : {16, 20, 24, 28})
    iop_put(response, at, iop_get(packet, at));
  iop_put(response, 32, iop_get(packet, 8));
  append(chain, ee_buffer, response, true);
  outgoing.push_back(std::move(chain));
  // Encoded for the SIF peer, not yet a claim of guest DMA/IRQ completion.
#if REEMOTION_ENABLE_PROFILING
  if (pending.sequence) {
    profiling::point(profiling::PointKind::iop_rpc, pending.sequence, 3);
    profiling::point(profiling::PointKind::iop_rpc_time, iop->time_ticks(), 0);
  }
#endif
  if (reply.completion_command) {
    std::vector<std::byte> notification(16), command_chain;
    iop_put(notification, 0, 16);
    iop_put(notification, 8, reply.completion_command);
    append(command_chain, ee_buffer, notification, true);
    outgoing.emplace_back(std::move(command_chain));
  }
  return {};
}
Result<void> IopSifPeer::Impl::command(std::span<const std::byte> packet,
                                       SifPeerPort &port) {
  if (packet.size() < 16 || (iop_get(packet) & 255) != packet.size())
    return failure(iop_error("Malformed SIF command packet"));
  const auto command = iop_get(packet, 8);
  support::log(support::LogLevel::debug, "iop-sif", "Command={:#x} bytes={}",
               command, packet.size());
  if (command == 0x80000000) { // SIF_CMD_CHANGE_SADDR, SDK reinitialization.
    if (packet.size() != 20 || !ee_buffer)
      return failure(iop_error("Invalid SIF command receive-address change"));
    const auto address = ee_address(iop_get(packet, 16));
    if ((address & 15) || address > 0x02000000 - 128)
      return failure(iop_error("Invalid EE SIF command receive buffer"));
    ee_buffer = address;
    return {};
  }
  if (command == init) {
    if (!iop_get(packet, 12)) {
      if (packet.size() < 20)
        return failure(iop_error("Missing EE command address"));
      ee_buffer = ee_address(iop_get(packet, 16));
      if ((ee_buffer & 15) || ee_buffer > 0x02000000 - 128)
        return failure(iop_error("Invalid EE SIF command receive buffer"));
    } else {
      if (!ee_buffer)
        return failure(iop_error("RPC initialization precedes CMD setup"));
      std::vector<std::byte> response(32), chain;
      iop_put(response, 0, 24);
      iop_put(response, 8, 0x80000001);
      iop_put(response, 20, 1);
      append(chain, ee_buffer, response, true);
      outgoing.push_back(std::move(chain));
      rpc_ready = true;
    }
    return {};
  }
  if (command == reset) {
    if (packet.size() < 24 || iop_get(packet, 16) > 80 ||
        iop_get(packet, 16) > packet.size() - 24)
      return failure(iop_error("Invalid IOP reset packet"));
    if (iop_get(packet, 20))
      return failure(iop_error("Unsupported IOP reset mode"));
    auto path = iop_reboot_path(packet.subspan(24, iop_get(packet, 16)));
    if (!path)
      return failure(path.error());
    if (boot_info.generation == UINT64_MAX)
      return failure(iop_error("IOP boot generation exhausted"));
    IopBootInfo prepared;
    prepared.generation = boot_info.generation + 1;
    prepared.image_path = *path;
    std::map<std::string, std::vector<std::byte>> guest_images;
    if (!path->empty()) {
      const auto fd = files.open(*path, 1);
      if (fd < 0)
        return failure(iop_error("Cannot open requested IOPRP image"));
      struct Close {
        HostFileSystem &files;
        std::int32_t fd;
        ~Close() { files.close(fd); }
      } close{files, fd};
      const auto size = files.seek(fd, 0, 2);
      if (size < 48 || size > iop_reboot_max_bytes || files.seek(fd, 0, 0) != 0)
        return failure(iop_error("Requested IOPRP image exceeds bounds"));
      std::vector<std::byte> bytes;
      while (bytes.size() < static_cast<std::uint64_t>(size)) {
        auto part = files.read(
            fd, std::min<std::uint32_t>(1024 * 1024, size - bytes.size()));
        if (part.result <= 0 || part.bytes.size() != unsigned(part.result))
          return failure(iop_error("Cannot read complete IOPRP image"));
        bytes.insert(bytes.end(), part.bytes.begin(), part.bytes.end());
      }
      auto image = parse_iop_reboot(bytes);
      if (!image)
        return failure(image.error());
      if (image->version != 2540)
        return failure(iop_error("Unsupported IOPRP content generation"));
      prepared.image_version = image->version;
      for (const auto &file : image->files) {
        if (file.name == "RESET" || file.name == "ROMDIR" ||
            file.name == "EXTINFO")
          continue;
        // Explicit system-provider profile, not a module-load shortcut. User
        // IRX LOADFILE requests always execute their actual entry.
        constexpr std::array<std::string_view, 15> hle{
            "LOADCORE", "SIFCMD", "SIFMAN",  "THREADMAN", "IOMAN",
            "MODLOAD",  "FILEIO", "CDVDMAN", "CDVDFSV",   "LOADFILE",
            "TIMEMANI", "ROMDRV", "EESYNC",  "SYSCLIB",   "STDIO"};
        if (std::find(hle.begin(), hle.end(), file.name) != hle.end()) {
          prepared.components.push_back({file.name, IopBootProvider::hle, 0});
        } else {
          const auto source = std::span(bytes).subspan(file.offset, file.bytes);
          auto parsed = iop::parse_irx(source);
          if (!parsed)
            return failure(parsed.error());
          guest_images.emplace(
              file.name, std::vector<std::byte>(source.begin(), source.end()));
          prepared.components.push_back({file.name, IopBootProvider::guest, 0});
        }
      }
    }
    auto reset = boot();
    if (!reset)
      return reset;
    boot_info = std::move(prepared);
    boot_images = std::move(guest_images);
    iop_tick_origin = port.time_fp8() / 64;
    last_vblank_count = port.vblank_count();
    last_vblank_end_count = port.vblank_end_count();
    incoming.clear();
    // SifIopReset clears SIFINIT/CMDINIT after submitting the reset packet.
    // Acceptance must not publish new readiness that those writes would erase.
    // Poll observes their acknowledgment before publishing the completed boot.
    reset_pending = true;
    support::log(support::LogLevel::debug, "iop", "IOP reset accepted");
    return {};
  }
  if (!rpc_ready || packet.size() != 64 || !iop_get(packet, 20) ||
      !iop_get(packet, 28))
    return failure(iop_error("Invalid SIF RPC request lifecycle"));
  if (command == rpc_bind)
    return bind(packet);
  if (command == 0x8000000c) { // SIF_CMD_RPC_RDATA: copy actual IOP RAM to EE.
    const auto source = iop_get(packet, 32),
               destination = ee_address(iop_get(packet, 36)),
               bytes = iop_get(packet, 40);
    if (bytes > max_transfer || destination > REEMOTION_STUB_RAM_BYTES ||
        bytes > REEMOTION_STUB_RAM_BYTES - destination)
      return failure(iop_error("Invalid SIF other-data transfer range"));
    // This is an IOP DMA RAM address, not a CPU/MMIO load. Both emulators
    // mask it to exposed RAM; retain a checked, non-wrapping transfer extent.
    auto memory = iop->memory(source & (iop::ram_bytes - 1), bytes);
    if (!memory)
      return failure(memory.error());
    support::log(support::LogLevel::debug, "iop-sif",
                 "Other-data source={:#x} destination={:#x} bytes={}", source,
                 destination, bytes);
    RpcReply reply;
    reply.writes.push_back({destination, {memory->begin(), memory->end()}});
    return complete(Pending{{packet.begin(), packet.end()}, 0, 0},
                    std::move(reply));
  }
  if (command != rpc_call)
    return failure(
        iop_error("Unsupported SIF command " + std::to_string(command)));
  const auto record = iop_get(packet, 52);
  auto binding =
      std::find_if(bindings.begin(), bindings.end(), [&](const auto &item) {
        return item.second.record == record;
      });
  if (binding == bindings.end())
    return failure(iop_error("RPC call uses an unknown binding"));
  const auto send = iop_get(packet, 36), receive = iop_get(packet, 44);
  if (send > 64 * 1024 || receive > max_transfer || sequence == UINT64_MAX)
    return failure(iop_error("RPC request size or sequence exceeds limits"));
  auto args = iop->memory(binding->second.buffer, send);
  if (!args)
    return failure(args.error());
  RpcRequest request{iop_get(packet, 32),
                     ee_address(iop_get(packet, 40)),
                     receive,
                     {args->begin(), args->end()},
                     ++sequence};
  support::log(support::LogLevel::debug, "iop-rpc",
               "Call service={:#x} method={} send={} receive={}",
               binding->first, request.method, send, receive);
  Pending pending{{packet.begin(), packet.end()}, sequence, 0};
  auto reply = registry.call(binding->second.service, request);
  if (!reply)
    return failure(reply.error());
  if (reply->pending)
    pending_calls.emplace(sequence, std::move(pending));
  else
    return complete(pending, std::move(*reply));
  return {};
}
SifPeer IopSifPeer::input() {
  return {
      impl_.get(),
      [](void *owner, SifPeerPort &port) -> unsigned {
        auto &p = *static_cast<Impl *>(owner);
        if (p.connected)
          return p.fail("IOP SIF peer connected twice");
        p.connected = true;
        p.error.clear();
        auto boot = p.boot();
        if (!boot)
          return p.fail(boot.error().message);
        p.boot_info = {};
        p.boot_info.completed = true;
        p.iop_tick_origin = port.time_fp8() / 64;
        p.last_vblank_count = port.vblank_count();
        p.last_vblank_end_count = port.vblank_end_count();
        if (port.write_register(2, command_buffer) ||
            port.write_register(4, 0x70000))
          return p.fail("Cannot publish IOP HLE boot readiness");
        return 0;
      },
      [](void *owner, SifPeerPort &port) -> unsigned {
        auto &p = *static_cast<Impl *>(owner);
        if (!p.connected || !p.error.empty())
          return p.fail("Invalid IOP SIF poll lifecycle");
#if REEMOTION_ENABLE_PROFILING
        std::optional<profiling::SegmentScope> phase;
        phase.emplace(profiling::PointKind::iop_dispatch, port.time_fp8(), 1);
#endif
        if (p.pad_input.sample)
          (void)p.iop->set_pad_input(0, p.pad_input.sample(p.pad_input.owner),
                                     port.vblank_count());
        const auto observed = port.time_fp8() / 64;
        // All queues and device state are owned here. With no new command,
        // frame phase or module completion to process, the checked idle path
        // cannot create a reply, callback or guest instruction effect.
        const bool quiet_transport =
            !p.reset_pending && p.incoming.empty() && p.outgoing.empty() &&
            (!p.cdvd_pending ||
             (p.cdvd_pending->generation == p.drive->generation() &&
              observed >= p.iop_tick_origin &&
              (!p.cdvd_pending->due ||
               p.cdvd_pending->due > observed - p.iop_tick_origin))) &&
            p.module_starts.empty() &&
            port.vblank_count() == p.last_vblank_count &&
            port.vblank_end_count() == p.last_vblank_end_count &&
            observed >= p.iop_tick_origin;
        if (quiet_transport) {
          if (p.iop->try_advance_idle(observed - p.iop_tick_origin, 8192))
            return 0;
          if (p.defer_dispatch(port, port.time_fp8())) {
#if REEMOTION_ENABLE_PROFILING
            profiling::point(profiling::PointKind::iop_dispatch,
                             p.dispatch_until, 6);
#endif
            return 0;
          }
        }
#if REEMOTION_ENABLE_PROFILING
        phase.emplace(profiling::PointKind::iop_dispatch, port.time_fp8(), 2);
#endif
        p.port = &port;
        struct Clear {
          Impl &p;
          ~Clear() { p.port = nullptr; }
        } clear{p};
        if (p.reset_pending) {
          bool entries_complete = true;
          for (auto &component : p.boot_info.components) {
            if (component.provider != IopBootProvider::guest)
              continue;
            if (!component.module) {
              const auto image = p.boot_images.find(component.name);
              if (image == p.boot_images.end())
                return p.fail("Missing retained IOPRP module image");
              auto loaded = p.iop->load(image->second);
              if (!loaded)
                return p.fail(loaded.error().message);
              component.module = *loaded;
              auto started = p.iop->start(*loaded);
              if (!started)
                return p.fail(started.error().message);
              p.boot_images.erase(component.name);
            }
            auto module = p.iop->module(component.module);
            if (!module)
              return p.fail(module.error().message);
            if (!module->entry_completed) {
              entries_complete = false;
              break;
            }
            if (module->result != 0 && module->result != 2)
              return p.fail("IOPRP guest module did not become resident");
          }
          unsigned flags{};
          if (port.read_register(4, flags))
            return p.fail("Cannot observe IOP reset acknowledgment");
          if (entries_complete && !(flags & 0x30000)) {
            if (port.write_register(2, command_buffer) ||
                port.write_register(4, 0x70000))
              return p.fail("Cannot publish completed IOP HLE reset");
            p.reset_pending = false;
            p.boot_info.completed = true;
            support::log(support::LogLevel::debug, "iop",
                         "IOP reset completed after EE acknowledgment");
          }
        }
        // Capture/accept completed before this point. Deliver older replies
        // before processing another request to the same IOP receive buffer.
        if (!p.outgoing.empty() && port.receive_ready()) {
          auto &output = p.outgoing.front();
          if (output.dma && !output.writes.empty()) {
            auto encoded = p.append_writes(output.bytes, output.writes);
            if (!encoded)
              return p.fail(encoded.error().message);
            output.writes.clear();
          }
          if (!output.bytes.empty()) {
            const auto status = port.receive(output.bytes);
            if (status)
              return p.fail("SIF0 rejected an owned IOP transfer");
          }
          if (output.dma) {
            auto completed = p.iop->complete_sif_dma(output.dma);
            if (!completed)
              return p.fail(completed.error().message);
          }
          p.outgoing.pop_front();
        }
        if (!p.incoming.empty()) {
          auto incoming = std::move(p.incoming.front());
          p.incoming.pop_front();
          for (const auto &transfer : incoming) {
            if (transfer.address == command_buffer &&
                (transfer.attributes & 4)) {
              auto result = p.command(
                  std::span(transfer.bytes).first(transfer.size), port);
              if (!result)
                return p.fail(result.error().message);
              // Reset revokes the remainder of this old-generation batch too,
              // not only batches still queued in incoming.
              if (iop_get(transfer.bytes, 8) == reset)
                break;
            } else {
              auto destination = p.iop->memory(transfer.address, transfer.size);
              if (!destination)
                return p.fail(destination.error().message);
              std::copy_n(transfer.bytes.begin(), transfer.size,
                          destination->begin());
            }
          }
        }
#if REEMOTION_ENABLE_PROFILING
        phase.emplace(profiling::PointKind::iop_dispatch, port.time_fp8(), 3);
#endif
        const auto frames = port.vblank_count();
        const auto ends = port.vblank_end_count();
        const auto now = port.time_fp8() / 64;
        if (now < p.iop_tick_origin)
          return p.fail("IOP owner time moved backwards");
        if (frames < p.last_vblank_count ||
            frames - p.last_vblank_count > 256 ||
            ends < p.last_vblank_end_count ||
            ends - p.last_vblank_end_count > 256 ||
            frames - p.last_vblank_count + ends - p.last_vblank_end_count > 256)
          return p.fail("IOP VBlank notification range exceeds bounds");
        while (p.last_vblank_count < frames || p.last_vblank_end_count < ends) {
          const bool end = p.last_vblank_end_count < ends &&
                           p.last_vblank_end_count < p.last_vblank_count;
          auto event =
              p.iop->notify_vblank(end ? 1 : 0, now - p.iop_tick_origin);
          if (!event)
            return p.fail(event.error().message);
          if (end)
            ++p.last_vblank_end_count;
          else
            ++p.last_vblank_count;
        }
        {
#if REEMOTION_ENABLE_PROFILING
          phase.emplace(profiling::PointKind::iop_dispatch, port.time_fp8(), 4);
#endif
          auto advanced = p.iop->advance_time(now - p.iop_tick_origin, 8192);
          if (!advanced)
            return p.fail(advanced.error().message);
        }
#if REEMOTION_ENABLE_PROFILING
        phase.emplace(profiling::PointKind::iop_dispatch, port.time_fp8(), 5);
#endif
        if (p.cdvd_pending && p.cdvd_pending->stream_start &&
            p.cdvd_pending->generation == p.drive->generation()) {
          const bool primed =
              p.drive->stream_stat() >= p.drive->stream_capacity_sectors() ||
              p.drive->stream_at_end() || p.drive->error;
          p.cdvd_pending->due =
              primed ? p.iop->time_ticks() : p.drive->deadline();
        }
        if (p.cdvd_pending &&
            ((p.cdvd_pending->due &&
              p.cdvd_pending->due <= p.iop->time_ticks()) ||
             p.cdvd_pending->generation != p.drive->generation())) {
          auto completed = std::move(*p.cdvd_pending);
          p.cdvd_pending.reset();
          const bool canceled = completed.generation != p.drive->generation();
          if (canceled) {
            completed.reply.writes.clear();
            if (completed.reply.result.size() >= 4)
              iop_put(completed.reply.result, 0,
                      completed.stream_read
                          ? 0x00130000u
                          : (completed.stream_start ? 0u : UINT32_MAX));
          } else if (completed.iop_write) {
            auto &write = *completed.iop_write;
            auto target = p.iop->memory(write.address, write.bytes.size());
            if (!target)
              return p.fail(target.error().message);
            std::copy(write.bytes.begin(), write.bytes.end(), target->begin());
          }
          auto found = p.pending_calls.find(completed.sequence);
          if (found == p.pending_calls.end())
            return p.fail("Missing CDVD RPC completion");
          if (auto result =
                  p.complete(found->second, std::move(completed.reply));
              !result)
            return p.fail(result.error().message);
          p.pending_calls.erase(found);
        }
        // Ordinary IOP DMA uses CNT data tags, without RPC_END/EE interrupt.
        // Its ID stays busy until the EE SIF0 endpoint accepts these real
        // bytes.
        for (auto &dma : p.iop->take_sif_dma())
          p.outgoing.emplace_back(std::move(dma));
        for (auto &[sequence, reply] : p.iop->take_replies()) {
          auto found = p.pending_calls.find(sequence);
          if (found == p.pending_calls.end())
            return p.fail("IOP replied to an unknown RPC request");
          auto completed = p.complete(found->second, std::move(reply));
          if (!completed)
            return p.fail(completed.error().message);
          p.pending_calls.erase(found);
        }
        for (auto it = p.module_starts.begin(); it != p.module_starts.end();) {
          auto module = p.iop->module(it->second);
          if (!module)
            return p.fail(module.error().message);
          if (!module->entry_completed) {
            ++it;
            continue;
          }
          auto pending = p.pending_calls.find(it->first);
          if (pending == p.pending_calls.end())
            return p.fail("Missing module-start RPC");
          RpcReply reply;
          reply.result.resize(
              std::min(8u, iop_get(pending->second.packet, 44)));
          if (reply.result.size() < 4)
            return p.fail("Module start requires a result word");
          iop_put(reply.result, 0, module->id);
          if (reply.result.size() >= 8)
            iop_put(reply.result, 4, module->result);
          auto completed = p.complete(pending->second, std::move(reply));
          if (!completed)
            return p.fail(completed.error().message);
          p.pending_calls.erase(pending);
          it = p.module_starts.erase(it);
        }
        p.schedule_dispatch(port);
        return 0;
      },
      [](void *owner) {
        auto &p = *static_cast<Impl *>(owner);
        p.iop->reset();
        p.registry.reset();
        p.files.reset();
        p.incoming.clear();
        p.outgoing.clear();
        p.pending_calls.clear();
        p.cdvd_pending.reset();
        p.boot_images.clear();
        p.connected = false;
        p.dispatch_until = 0;
      },
      [](void *owner, std::uint64_t now) -> std::uint64_t {
        auto &p = *static_cast<Impl *>(owner);
        if (p.connected && p.error.empty() && p.dispatch_until > now &&
            p.dispatch_drive_current() && !p.reset_pending &&
            p.incoming.empty() && p.outgoing.empty() && p.module_starts.empty())
          return p.dispatch_work || (p.cdvd_pending && p.cdvd_pending->due)
                     ? p.dispatch_until
                     : 0;
        if (!p.connected || !p.error.empty() ||
            (!p.reset_pending && p.incoming.empty() && p.outgoing.empty() &&
             (!p.cdvd_pending || !p.cdvd_pending->due) && !p.iop->has_work()))
          return 0;
        auto next = now <= UINT64_MAX - 64 * 1024 ? now + 64 * 1024 : 0;
        if (p.dispatch_until > now && (!next || p.dispatch_until < next))
          next = p.dispatch_until;
        // ALU/HLE charge completion is a local IOP dispatch boundary, not an
        // EE-visible event. Keep real events and the existing1024-cycle IOP
        // quantum; ordinary advancement still pays every CPU cycle by target.
        auto deadline = p.iop->next_event_deadline();
        if (p.cdvd_pending && p.cdvd_pending->due &&
            (!deadline || p.cdvd_pending->due < deadline))
          deadline = p.cdvd_pending->due;
        if (deadline && deadline <= UINT64_MAX / 64 - p.iop_tick_origin) {
          const auto absolute = (deadline + p.iop_tick_origin) * 64;
          if (absolute > now && (!next || absolute < next))
            next = absolute;
        }
        return next;
      },
      [](void *owner, SifPeerPort &port, std::uint64_t cost) {
        auto &p = *static_cast<Impl *>(owner);
        if (!p.connected || !p.error.empty())
          return false;
        // Preserve input sampling even when no guest work can run. Connection
        // transitions affect protocol state and must not be cached away.
        if (p.pad_input.sample)
          (void)p.iop->set_pad_input(0, p.pad_input.sample(p.pad_input.owner),
                                     port.vblank_count());
        const auto observed = cost / 64;
        return !p.reset_pending && p.incoming.empty() && p.outgoing.empty() &&
               (!p.cdvd_pending ||
                (p.cdvd_pending->generation == p.drive->generation() &&
                 observed >= p.iop_tick_origin &&
                 (!p.cdvd_pending->due ||
                  p.cdvd_pending->due > observed - p.iop_tick_origin))) &&
               p.module_starts.empty() &&
               port.vblank_count() == p.last_vblank_count &&
               port.vblank_end_count() == p.last_vblank_end_count &&
               observed >= p.iop_tick_origin &&
               // Active CPU credit remains owed until the fixed event fence.
               // Do not classify it as idle or silently consume that delta.
               (p.defer_dispatch(port, cost) ||
                p.iop->try_advance_idle_exact(observed - p.iop_tick_origin,
                                              8192));
      }};
}
Sif1Receiver IopSifPeer::output() {
  return {impl_.get(),
          [](void *owner, std::span<const SifTransfer> batch) -> unsigned {
            auto &p = *static_cast<Impl *>(owner);
            if (!p.connected || !p.error.empty() || batch.empty() ||
                p.incoming.size() >= 1024)
              return p.fail("Invalid SIF1 request acceptance");
            std::vector<Impl::Transfer> captured;
            std::size_t total = 0;
            for (const auto &transfer : batch) {
              if (transfer.size > transfer.bytes.size() ||
                  transfer.size > max_transfer ||
                  transfer.destination > iop::ram_bytes ||
                  transfer.size > iop::ram_bytes - transfer.destination ||
                  (transfer.attributes & ~0x46u) ||
                  total + transfer.bytes.size() > 4 * max_transfer)
                return REEMOTION_RUNTIME_UNSUPPORTED;
              total += transfer.bytes.size();
              captured.push_back(
                  {transfer.destination,
                   transfer.size,
                   transfer.attributes,
                   {transfer.bytes.begin(), transfer.bytes.end()}});
            }
            p.incoming.push_back(std::move(captured));
            return 0;
          },
          nullptr};
}
const std::string &IopSifPeer::error() const { return impl_->error; }
const IopStats &IopSifPeer::stats() const { return impl_->iop->stats(); }
const IopBootInfo &IopSifPeer::boot_info() const { return impl_->boot_info; }
void IopSifPeer::finish_audio() { impl_->iop->finish_audio(); }
} // namespace reemotion::runtime
