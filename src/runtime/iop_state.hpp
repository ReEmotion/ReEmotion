#pragma once
#include "iop_counters.hpp"
#include "iop_hardware.hpp"
#include "reemotion/runtime/host_filesystem.hpp"
#include "reemotion/runtime/iop_runtime.hpp"
#include "reemotion/support/profiling.hpp"
#include <array>
#include <deque>
#include <map>
#include <optional>

namespace reemotion::runtime {
// SDK guest records are encoded explicitly; these are not host C++ layouts.
inline constexpr unsigned iop_loadcore_internals = 0x8000;
inline constexpr unsigned iop_module_info_bytes = 48;
inline constexpr unsigned iop_module_name_bytes = 256;
inline constexpr unsigned iop_module_record_bytes =
    iop_module_info_bytes + iop_module_name_bytes;
inline constexpr unsigned iop_thread_info_bytes = 68;
struct IopRuntime::Impl {
  enum class Wait {
    dormant,
    ready,
    sleep,
    semaphore,
    event,
    rpc,
    delay,
    cdvd,
    cdvd_stream
  };
  static constexpr std::uint32_t driver_return = 0xffffffec;
  static constexpr std::uint32_t callback_return = 0xffffffe8;
  enum class CallbackKind { vblank, interrupt, cdvd, alarm };
  struct VblankHandler {
    std::uint32_t phase{}, priority{}, entry{}, argument{}, module{};
    std::uint64_t generation{};
    std::uint64_t due_tick{};
    CallbackKind kind{};
  };
  struct Driver {
    std::uint32_t module{}, address{}, operations{};
  };
  struct DriverCall {
    enum class Kind { init, deinit, open, close, file } kind{};
    std::string name;
    Driver driver;
    std::uint32_t return_pc{};
    std::uint32_t fd{};
    std::uint32_t return_gp{};
  };
  struct Thread {
    Thread() {}
    ReEmotionIopCpuV1 cpu{};
    std::uint32_t id{}, module{}, entry{}, stack{}, stack_bytes{},
        priority = 32, initial_priority = 32, attributes{}, option{};
    Wait wait = Wait::dormant;
    Thread *schedule_previous{}, *schedule_next{};
    bool scheduled{};
    std::uint64_t ready_order{};
    std::uint32_t wait_id{}, wait_bits{}, wait_mode{}, wait_output{}, wakeups{},
        rpc_continuation{}, rpc_server{};
    std::uint64_t wake_tick{};
    std::optional<std::pair<std::uint64_t, RpcRequest>> rpc;
    std::optional<DriverCall> driver_call;
    struct StreamRead {
      std::uint32_t address{}, sectors{}, done{}, error_address{};
      std::uint64_t generation{};
    };
    std::optional<StreamRead> stream_read;
    bool callback{};
    std::uint64_t alarm_generation{};
  };
  struct Module {
    IopModuleInfo info;
    unsigned allocation{}, record{};
    iop::IrxImage image;
    iop::InstalledIrx installed;
    ReEmotionIopNativeV1 native{};
    std::vector<std::byte> installed_bytes;
    // Executable section bytes excluding validated export records (data even
    // when the linker places them in .text). Never admit record PCs as code.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> code_ranges;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> export_ranges;
    bool stopping{};
    // Diagnostic only: report each native rejection class once per module.
    std::uint32_t reported_fallbacks{};
  };
  struct Gate {
    std::uint32_t module, ordinal;
    std::string library;
    std::uint16_t version;
  };
  struct Sema {
    std::uint32_t count{}, max{};
    std::deque<unsigned> waiting;
  };
  struct Event {
    std::uint32_t bits{}, attr{};
    std::deque<unsigned> waiting;
  };
  struct Server {
    Impl *runtime{};
    std::uint32_t record{}, function{}, buffer{}, queue{}, thread{};
    RpcSubscription subscription;
    std::deque<std::pair<std::uint64_t, RpcRequest>> requests;
  };
  explicit Impl(RpcRegistry &registry)
      : registry(registry), ram(iop::ram_bytes) {}
  RpcRegistry &registry;
  std::vector<std::byte> ram;
  std::vector<IopNativeModule> natives;
  std::map<unsigned, Module> modules;
  std::map<unsigned, Thread> threads;
  // Non-owning owner-local intrusive queues; map nodes retain stable addresses.
  // A thread belongs to at most one of these lists, according to its wait
  // state.
  Thread *ready_head{}, *delay_head{}, *cdvd_head{}, *cdvd_stream_head{};
  void set_wait(Thread &, Wait);
  Result<void> wake_delayed();
  Result<void> resume_cdvd_stream();
  std::uint64_t next_ready_order{};
  Result<void> make_ready(Thread &);
  std::map<unsigned, Gate> gates;
  std::map<unsigned, std::uint32_t> allocations;
  std::map<unsigned, Sema> semaphores;
  std::map<unsigned, Event> events;
  std::map<unsigned, Server> servers;
  std::map<unsigned, unsigned> queues;
  struct Library {
    unsigned module;
    iop::IrxLibrary table;
  };
  std::map<std::string, Library> libraries;
  std::map<std::string, Driver> drivers;
  struct File {
    Driver driver;
    std::string name;
    std::uint32_t record{};
    std::int32_t host = -1;
    bool pending{};
  };
  std::map<std::uint32_t, File> files;
  std::uint32_t file_records{};
  std::unique_ptr<HostFileSystem> owned_files;
  HostFileSystem *host_files{};
  std::array<std::optional<VblankHandler>, 16> vblank_handlers;
  std::deque<VblankHandler> callbacks;
  std::optional<Thread> callback;
  std::uint32_t callback_stack{};
  std::uint64_t next_vblank_generation{};
  std::uint64_t queued_interrupts{};
  std::uint64_t next_interrupt_generation{};
  std::optional<VblankHandler> cdvd_callback;
  std::uint64_t next_cdvd_generation{};
  struct Alarm {
    VblankHandler handler;
    bool queued{};
  };
  std::array<std::optional<Alarm>, 64> alarms;
  // Owner-local occupancy. Empty tables need no per-instruction-loop scan;
  // deadlines and slot order are unchanged whenever an alarm is live.
  unsigned alarm_count{};
  std::uint64_t next_alarm_generation{};
  std::vector<std::pair<std::uint64_t, RpcReply>> replies;
  std::vector<IopSifDma> sif_dma;
  std::map<std::uint32_t, std::uint32_t> sif_dma_pending;
  std::uint32_t next_sif_dma = 1, sif_dma_bytes{};
  unsigned next_module = 1, next_thread = 1, next_sema = 1, next_event = 1;
  std::uint64_t ticks{};
  // Instruction/HLE effects have committed, but the CPU cannot dispatch
  // another instruction/callback until the remaining CPU charge has elapsed.
  std::uint32_t instruction_debt{};
  // Borrowed only during a native/interpreted call on this same owner.
  const ReEmotionIopMachineV1 *active_machine{};
  std::uint64_t active_credit{};
  std::uint64_t execution_tick() const {
    return ticks +
           (active_machine ? active_credit - active_machine->remaining : 0);
  }
  // Owner-only quiescent interval. Invalidate before every external mutation;
  // public queries may reuse it, and advance_time never crosses its boundary.
  bool idle_valid{}, idle_work{};
  std::uint64_t idle_until{}, idle_next{};
  std::uint64_t idle_drive_deadline{}, idle_drive_generation{};
  bool idle_drive_busy{};
  bool idle_current() {
    // EE CDVD services share the drive on this owner and may enqueue work
    // without entering IopRuntime. Never let that bypass invalidation.
    if (idle_valid && (idle_drive_deadline != drive->deadline() ||
                       idle_drive_busy != drive->busy() ||
                       idle_drive_generation != drive->generation()))
      idle_valid = false;
    return idle_valid;
  }
  profiling::RuntimeCounters profile;
  void report_profile();
  IopStats stats;
  bool force_interpreter{};
  IopMmio mmio;
  std::uint32_t interrupt_status{}, interrupt_control = 1;
  std::uint64_t interrupt_mask{}; // Upper bits are HLE DMA subinterrupts.
  bool interrupts_enabled = true;
  bool sif_initialized{}, sif_chain_enabled{};
  struct InterruptHandler {
    unsigned module{}, entry{}, argument{}, mode{};
    std::uint64_t generation{};
  };
  std::map<unsigned, InterruptHandler> interrupt_handlers;
  IopHardware hardware;
  IopCounters counters;
  std::array<unsigned, 2> security_handlers{};
  unsigned check_kelf_path{};
  std::shared_ptr<CdvdDrive> drive;
  Result<std::span<std::byte>> memory(std::uint32_t, std::size_t);
  Result<std::uint32_t> allocate(std::uint32_t, std::uint32_t fixed = 0);
  Result<std::string> string(std::uint32_t, std::size_t max = 4096);
  Result<void> invoke(Thread &, const Gate &, std::uint32_t &cycles);
  Result<void> ioman(Thread &, std::uint32_t ordinal);
  Result<void> finish(Thread &);
  void sync_loadcore();
  void return_from(Thread &, std::uint32_t);
  Result<unsigned> create_thread(unsigned module, unsigned entry,
                                 unsigned stack, unsigned priority);
  static std::uint32_t read(void *, std::uint32_t, std::uint32_t,
                            std::uint32_t *);
  static std::uint32_t write(void *, std::uint32_t, std::uint32_t,
                             std::uint32_t);
  static Result<RpcReply> rpc(void *, const RpcRequest &);
};
inline Error iop_error(const std::string &message) {
  return {std::make_error_code(std::errc::operation_not_supported), message};
}
inline std::uint32_t iop_get(std::span<const std::byte> b, std::size_t at = 0) {
  std::uint32_t v = 0;
  for (unsigned n = 0; n < 4; ++n)
    v |= std::to_integer<std::uint32_t>(b[at + n]) << (8 * n);
  return v;
}
inline void iop_put(std::span<std::byte> b, std::size_t at, std::uint32_t v) {
  for (unsigned n = 0; n < 4; ++n)
    b[at + n] = std::byte(v >> (8 * n));
}
} // namespace reemotion::runtime
