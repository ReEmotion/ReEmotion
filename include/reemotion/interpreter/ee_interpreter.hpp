#pragma once
#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/imports.hpp"
#include <optional>
#include <utility>

namespace reemotion::interpreter {
using B128 = ReEmotionB128;
enum class ErrorKind {
  invalid_module,
  invalid_context,
  invalid_environment,
  source_mismatch
};
struct Error {
  ErrorKind kind;
  std::uint32_t guest_pc;
  std::string message;
};
enum class ExitReason : std::uint32_t {
  dispatch = 1,
  guest_fault = 2,
  unsupported = 3,
  host_failure = 4,
  terminated = 5,
  instruction_limit = 6
};
enum class Fault {
  none,
  address_load,
  address_store,
  instruction_fetch,
  integer_overflow,
  breakpoint,
  trap,
  coprocessor_unusable,
  runtime
};
struct Outcome {
  ExitReason reason;
  Fault fault = Fault::none;
  std::uint64_t retired{}, bad_address{};
  std::uint32_t detail_code{};
  std::string message;
};
// Immutable, verified canonical records; no LLVM or original ELF dependency.
class Program {
  ir::Module module_;
  std::uint64_t mapping_identity_{};
  std::vector<std::pair<std::uint32_t, std::size_t>> index_;
  std::vector<std::uint32_t> leaders_;
  explicit Program(ir::Module module, std::uint64_t mapping_identity);
  friend Result<Program, Error> prepare(ir::Module,
                                        const ir::ProfileBindings &);

public:
  const ir::Module &module() const noexcept { return module_; }
  std::uint64_t mapping_identity() const noexcept { return mapping_identity_; }
  const ir::GuestInstruction *find(std::uint32_t pc) const noexcept;
  bool is_boundary(std::uint32_t pc) const noexcept;
};
[[nodiscard]] Result<Program, Error>
prepare(ir::Module module, const ir::ProfileBindings &bindings = {});
[[nodiscard]] bool supports_opcode(ps2::EeOpcode opcode) noexcept;
enum class Cop1Access { unknown, enabled, disabled };
enum class Cop2Access { unknown, enabled, disabled };
struct Environment {
  ReEmotionMemoryViewV1 *memory{};
  runtime::MemoryExports mmio{};
  ReEmotionHleMachine *hle_machine{};
  runtime::HleSyscall syscall{};
  // Materialized FPRs do not imply COP1 usability; the execution owner binds
  // it.
  Cop1Access cop1 = Cop1Access::unknown;
  runtime::Vu0Exports vu0{};
  Cop2Access cop2 = Cop2Access::unknown;
  // Optional execution-owner clock binding. Production native/IR continuation
  // shares this instance; isolated semantic tests may omit virtual timing.
  ReEmotionMachineV1 *machine{};
  // CPU-facing delivery at successful exhausted-cost boundaries only.
  decltype(&reemotion_ee_interrupt_v1) interrupt{};
  // Isolated kernel hooks keep their private CPU/privilege policy but charge
  // completed instruction blocks to the owner's clock. Mutually exclusive
  // with machine; false is terminal after the already committed prefix.
  void *kernel_cost_owner{};
  bool (*consume_kernel_cost)(void *, std::uint64_t fp8){};
};
// Explicit diagnostic limit for interpreted execution only. Zero means run
// until a handoff. Weights are caller-selected abstract costs, never
// interpreted as EE cycles.
struct RunOptions {
  std::uint64_t instruction_limit{};
  const std::array<std::uint64_t, 7> *cost_weights{};
  // An explicit caller-owned return gate, checked after full-width delayed
  // target validation and before fetching. No instruction at this PC retires.
  std::optional<std::uint32_t> return_pc{};
  // Execution-owner selection hook. Called only with normalized control at
  // committed boundaries; returning true hands off without fetching/replay.
  bool (*native_ready)(void *, const ReEmotionEeContextV1 &){};
  void *dispatch_owner{};
  std::uint32_t dispatch_interval{};
  // Optional owner-confined observation of raw-memory execution. Fetch returns
  // a token; retired receives it only after effects commit. Callbacks cannot
  // reenter execution or change CPU/memory. Canonical IR is not observed.
  struct {
    void *owner{};
    std::uint64_t (*fetched)(void *, const ReEmotionEeContextV1 &,
                             std::uint32_t encoding){};
    void (*retired)(void *, std::uint64_t token){};
  } observation{};
};
// Starts at context.pc, including a captured AOT delay slot or indirect target.
// Mutates the shared context directly. Nonzero memory status means unperformed.
[[nodiscard]] Result<Outcome, Error> execute(const Program &,
                                             ReEmotionEeContextV1 &,
                                             const Environment &,
                                             const RunOptions & = {});
// Fetch/decode current guest bytes; the image supplies permissions and policy,
// not decoded instructions. The caller supplies a validated image and retains
// its payload/backings throughout execution. Completed effects and costs
// survive handoff; failures leave the current instruction uncommitted. No
// persistent decode cache or LLVM is involved.
[[nodiscard]] Result<Outcome, Error> execute_memory(const runtime::GuestImage &,
                                                    ReEmotionEeContextV1 &,
                                                    const Environment &,
                                                    const RunOptions & = {});
} // namespace reemotion::interpreter
