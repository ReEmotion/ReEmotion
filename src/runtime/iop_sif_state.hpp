#pragma once
#include "iop_state.hpp"
#include "reemotion/runtime/host_filesystem.hpp"
#include "reemotion/runtime/iop_sif.hpp"
#include "reemotion/support/logger.hpp"
#include <algorithm>
#include <deque>

namespace reemotion::runtime {
struct IopSifPeer::Impl {
  explicit Impl(const std::filesystem::path &root,
                std::shared_ptr<const support::IsoImage> media)
      : disc(std::move(media)), drive(std::make_shared<CdvdDrive>(disc)),
        files(root, disc) {}
  RpcRegistry registry;
  std::shared_ptr<const support::IsoImage> disc;
  std::shared_ptr<CdvdDrive> drive;
  HostFileSystem files;
  std::unique_ptr<IopRuntime> iop;
  PadInputSource pad_input{};
  struct Transfer {
    unsigned address, size, attributes;
    std::vector<std::byte> bytes;
  };
  std::deque<std::vector<Transfer>> incoming;
  struct Outgoing {
    std::vector<std::byte> bytes;
    std::vector<RpcWrite> writes;
    std::uint32_t dma{};
    Outgoing(std::vector<std::byte> chain) : bytes(std::move(chain)) {}
    Outgoing(IopSifDma batch)
        : writes(std::move(batch.writes)), dma(batch.id) {}
  };
  std::deque<Outgoing> outgoing;
  struct Binding {
    RpcBinding service;
    unsigned record{}, buffer{};
  };
  std::map<unsigned, Binding> bindings;
  struct Pending {
    std::vector<std::byte> packet;
    std::uint64_t sequence{};
    unsigned module{};
  };
  std::map<std::uint64_t, Pending> pending_calls;
  struct CdvdPending {
    std::uint64_t sequence{}, generation{}, due{};
    RpcReply reply;
    std::optional<RpcWrite> iop_write;
    bool stream_read{};
    bool stream_start{};
  };
  std::optional<CdvdPending> cdvd_pending;
  std::map<std::uint64_t, unsigned> module_starts;
  std::vector<RpcSubscription> subscriptions;
  std::uint64_t sequence{}, iop_tick_origin{};
  std::uint64_t last_vblank_count{};
  std::uint64_t last_vblank_end_count{};
  // A fixed deadline from the last completed IOP turn, never now+quantum on
  // each observation. Deferring dispatch does not charge or skip guest time.
  std::uint64_t dispatch_until{}, dispatch_ee_writes{};
  std::uint64_t dispatch_drive_deadline{}, dispatch_drive_generation{};
  bool dispatch_drive_busy{}, dispatch_work{};
  bool dispatch_drive_current() const {
    return dispatch_drive_deadline == drive->deadline() &&
           dispatch_drive_generation == drive->generation() &&
           dispatch_drive_busy == drive->busy();
  }
  bool dispatch_current(const SifPeerPort &port) const {
    return dispatch_until && dispatch_ee_writes != UINT64_MAX &&
           dispatch_ee_writes == port.ee_register_writes() &&
           dispatch_drive_current();
  }
  bool defer_dispatch(const SifPeerPort &port, std::uint64_t cost) const {
    return dispatch_current(port) && cost < dispatch_until &&
           cost / 64 >= iop_tick_origin &&
           cost / 64 - iop_tick_origin >= iop->time_ticks();
  }
  void schedule_dispatch(const SifPeerPort &port) {
    auto tick = iop->time_ticks();
    auto next = tick <= UINT64_MAX - 1024 ? tick + 1024 : UINT64_MAX;
    const auto event = iop->next_event_deadline();
    if (event && event < next)
      next = event;
    if (cdvd_pending && cdvd_pending->due && cdvd_pending->due < next)
      next = cdvd_pending->due;
    dispatch_until = next <= UINT64_MAX / 64 - iop_tick_origin
                         ? (next + iop_tick_origin) * 64
                         : 0;
    dispatch_ee_writes = port.ee_register_writes();
    dispatch_drive_deadline = drive->deadline();
    dispatch_drive_generation = drive->generation();
    dispatch_drive_busy = drive->busy();
    dispatch_work = iop->has_work();
  }
  unsigned next_binding = 0x40000000;
  unsigned ee_buffer{};
  bool connected{}, rpc_ready{}, reset_pending{};
  IopBootInfo boot_info;
  std::map<std::string, std::vector<std::byte>> boot_images;
  bool poweroff_auto{};
  std::array<std::uint32_t, 2> fileio_results{};
  std::string error;
  SifPeerPort *port{}; // callback-scoped; never retained across poll()
  std::uint32_t fail(std::string message) {
    if (error.empty()) {
      error = std::move(message);
      support::log(support::LogLevel::error, "iop-sif", "{}", error);
    }
    return REEMOTION_RUNTIME_HOST_FAILURE;
  }
  Result<void> boot();
  Result<void> command(std::span<const std::byte>, SifPeerPort &);
  Result<void> bind(std::span<const std::byte>);
  Result<void> complete(const Pending &, RpcReply);
  Result<void> append_writes(std::vector<std::byte> &,
                             std::span<const RpcWrite>);
  Result<RpcReply> fileio(const RpcRequest &);
  Result<RpcReply> fileio_extended(const RpcRequest &);
  Result<RpcReply> filexio(const RpcRequest &);
  Result<RpcReply> loadfile(const RpcRequest &);
  Result<RpcReply> heap(const RpcRequest &);
  Result<RpcReply> device(std::uint32_t service, const RpcRequest &);
  Result<RpcReply> cdvd(std::uint32_t service, const RpcRequest &);
  void append(std::vector<std::byte> &, unsigned, std::span<const std::byte>,
              bool);
  static unsigned ee_address(unsigned address) {
    if (address >= 0x20000000 && address < 0x22000000)
      address -= 0x20000000;
    if (address >= 0x80000000 && address < 0xc0000000)
      address &= 0x1fffffff;
    return address;
  }
  static Result<std::string> text(std::span<const std::byte> bytes,
                                  unsigned offset) {
    if (offset >= bytes.size())
      return failure(iop_error("Missing RPC string"));
    auto begin = bytes.begin() + offset,
         end = std::find(begin, bytes.end(), std::byte{});
    if (end == bytes.end())
      return failure(iop_error("Unterminated RPC string"));
    return std::string(reinterpret_cast<const char *>(&*begin), end - begin);
  }
};
} // namespace reemotion::runtime
