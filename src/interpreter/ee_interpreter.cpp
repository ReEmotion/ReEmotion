#include "reemotion/interpreter/ee_interpreter.hpp"
#include "../aot/stub/cop0_semantics.h"
#include "../aot/stub/ee_access.h"
#include "../aot/stub/ee_mmi.h"
#include "memory.hpp"
#include "reemotion/ir/static_tlb.hpp"
#include "reemotion/ps2/cop1.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include "reemotion/runtime/ee_quota.hpp"
#include "reemotion/runtime/fixed_address.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

namespace reemotion::interpreter {
using O = ps2::EeOpcode;
Program::Program(ir::Module module, std::uint64_t identity)
    : module_(std::move(module)), mapping_identity_(identity) {
  // Keep canonical storage order intact while indexing execution by guest PC.
  // Jumps and fallback resumes do not follow the vector's next record.
  for (std::size_t i = 0; i < module_.instructions.size(); ++i)
    index_.emplace_back(module_.instructions[i].guest_pc, i);
  std::sort(index_.begin(), index_.end());
  leaders_.push_back(module_.entry_pc);
  for (const auto &instruction : module_.instructions) {
    if (!ps2::ee_has_delay_slot(instruction.opcode))
      continue;
    if (instruction.opcode != O::JR && instruction.opcode != O::JALR)
      leaders_.push_back(static_cast<std::uint32_t>(
          instruction.operands[instruction.operand_count - 1].value));
    if (instruction.opcode != O::JR && instruction.opcode != O::J)
      leaders_.push_back(instruction.guest_pc + 8U);
  }
  std::sort(leaders_.begin(), leaders_.end());
  leaders_.erase(std::unique(leaders_.begin(), leaders_.end()), leaders_.end());
}
bool Program::is_boundary(std::uint32_t pc) const noexcept {
  return std::binary_search(leaders_.begin(), leaders_.end(), pc);
}
const ir::GuestInstruction *Program::find(std::uint32_t pc) const noexcept {
  const auto p = std::lower_bound(
      index_.begin(), index_.end(), pc,
      [](const auto &pair, auto value) { return pair.first < value; });
  return p != index_.end() && p->first == pc ? &module_.instructions[p->second]
                                             : nullptr;
}
Result<Program, Error> prepare(ir::Module module,
                               const ir::ProfileBindings &bindings) {
  // Validate the full owned module before building its PC index. Execution
  // support remains a separate per-instruction decision at runtime.
  auto verified = ir::verify_module(module, bindings);
  if (!verified)
    return failure(
        Error{ErrorKind::invalid_module, 0, verified.error().message});
  if ((module.semantic_profile_id < 1 || module.semantic_profile_id > 3) ||
      module.timing_profile_id != 1 ||
      (module.required_features & ir::installed_source_feature))
    return failure(Error{ErrorKind::invalid_module, 0,
                         "IR execution requires numeric registry v1, timing "
                         "profile1 and startup-installed source bytes"});
  auto mapping = ir::analyze_static_tlb(module);
  if (!mapping)
    return failure(Error{ErrorKind::invalid_module, mapping.error().guest_pc,
                         mapping.error().message});
  return Program(std::move(module), runtime::mapping_identity(*mapping));
}
bool supports_opcode(O op) noexcept {
  if (ps2::ee_is_checked_arithmetic(op) || ps2::ee_is_trap(op))
    return true;
  switch (op) {
  case O::BLTZAL:
  case O::BLTZL:
  case O::BGEZL:
  case O::BLTZALL:
  case O::BGEZALL:
  case O::BLEZL:
  case O::BGTZL:
  case O::BC0FL:
  case O::BC0TL:
    return true;
  default:
    break;
  }
  if (ps2::ee_mmi_info(op))
    return true;
  if (ps2::ee_is_vu_macro(op))
    return true;
  // This inventory is narrower than decoder/frontend coverage. Unsupported
  // execution is a profile boundary, not a fabricated ReservedInstruction
  // fault.
  if (ps2::ee_is_cop1(op))
    return true;
  switch (op) {
  case O::TEQ:
  case O::MADD:
  case O::PLZCW:
  case O::PMFHL_LW:
  case O::ADDI:
  case O::ADDIU:
  case O::ADDU:
  case O::SUBU:
  case O::DADDIU:
  case O::DADDU:
  case O::DSUBU:
  case O::AND:
  case O::ANDI:
  case O::OR:
  case O::ORI:
  case O::XOR:
  case O::XORI:
  case O::NOR:
  case O::LUI:
  case O::SLT:
  case O::SLTU:
  case O::SLTI:
  case O::SLTIU:
  case O::MOVN:
  case O::MOVZ:
  case O::SLL:
  case O::SLLV:
  case O::SRL:
  case O::SRLV:
  case O::SRA:
  case O::SRAV:
  case O::DSLL:
  case O::DSLL32:
  case O::DSLLV:
  case O::DSRL:
  case O::DSRL32:
  case O::DSRLV:
  case O::DSRA:
  case O::DSRA32:
  case O::DSRAV:
  case O::BEQ:
  case O::BEQL:
  case O::BNE:
  case O::BNEL:
  case O::BGEZ:
  case O::BGEZAL:
  case O::BGTZ:
  case O::BLEZ:
  case O::BLTZ:
  case O::J:
  case O::JAL:
  case O::JR:
  case O::JALR:
  case O::LB:
  case O::LBU:
  case O::LH:
  case O::LHU:
  case O::LW:
  case O::LWU:
  case O::LD:
  case O::LQ:
  case O::SB:
  case O::SH:
  case O::SW:
  case O::SD:
  case O::SQ:
  case O::LDL:
  case O::LDR:
  case O::LWL:
  case O::LWR:
  case O::SDL:
  case O::SDR:
  case O::SWL:
  case O::SWR:
  case O::DIV:
  case O::DIVU:
  case O::DIV1:
  case O::DIVU1:
  case O::MULT:
  case O::MULTU:
  case O::MULT1:
  case O::MULTU1:
  case O::MFHI:
  case O::MFLO:
  case O::MFHI1:
  case O::MFLO1:
  case O::MTHI:
  case O::MTLO:
  case O::MTHI1:
  case O::MTLO1:
  case O::PADDUW:
  case O::POR:
  case O::MFC1:
  case O::MTC1:
  case O::LWC1:
  case O::SWC1:
  case O::SYSCALL:
  case O::BREAK:
  case O::SYNC_L:
  case O::SYNC_P:
  case O::MFC0:
  case O::TLBWI:
  case O::MTC0:
  case O::DI:
  case O::EI:
  case O::BC0F:
  case O::BC0T:
  case O::CACHE:
  case O::CTC2:
  case O::CFC2:
  case O::VCALLMS:
  case O::QMFC2:
  case O::QMTC2:
  case O::LQC2:
  case O::SQC2:
  case O::VCALLMSR:
  case O::VSUB:
  case O::VMADD:
  case O::VMSUB:
  case O::VADDA:
  case O::VSUBA:
  case O::VMULA:
  case O::VMADDA:
  case O::VMSUBA:
  case O::VADD:
  case O::VMUL:
  case O::VMAX:
  case O::VMINI:
  case O::VISUB:
  case O::VIAND:
  case O::VIOR:
  case O::VIADD:
  case O::VSQI:
  case O::VISWR:
    return true;
  default:
    return false;
  }
}
namespace {
std::uint64_t sx32(std::uint32_t bits) {
  return static_cast<std::uint64_t>(
      static_cast<std::int64_t>(std::bit_cast<std::int32_t>(bits)));
}
std::uint64_t arithmetic_right(std::uint64_t value, unsigned shift,
                               unsigned width) {
  // Build sign fill from raw unsigned bits instead of relying on a host signed
  // shift. The zero case also avoids a shift by the full operand width.
  if (width == 32)
    value &= 0xffffffffU;
  if (!shift)
    return value;
  const auto result = value >> shift;
  return value & (1ULL << (width - 1)) ? result | (~0ULL << (width - shift))
                                       : result;
}
std::uint64_t get(const ReEmotionEeContextV1 &c, unsigned n) {
  return n ? static_cast<std::uint64_t>(c.gpr[n]) : 0;
}
B128 full(const ReEmotionEeContextV1 &c, unsigned n) {
  return n ? c.gpr[n] : 0;
}
void put(ReEmotionEeContextV1 &c, unsigned n, std::uint64_t bits) {
  // Scalar writes preserve the register's upper B64; word results arrive
  // already extended according to the opcode. Writes to the constant zero
  // register vanish.
  if (n)
    c.gpr[n] = (c.gpr[n] & (B128(~0ULL) << 64)) | bits;
}
void normal(ReEmotionEeContextV1 &c, std::uint32_t pc) {
  // Clear stale delayed control together with PC. Merely advancing PC could
  // reuse the last branch's target during a later fallback continuation.
  c.pc = pc;
  c.control_flags = 0;
  c.branch_pc = 0;
  c.after_delay_pc = 0;
  c.captured_target = 0;
}
void retire(ReEmotionEeContextV1 &c) {
  // Retiring a slot consumes the branch's captured destination exactly once.
  // Full-width indirect targets remain marked for validation before the next
  // fetch.
  if (c.control_flags & 1) {
    const auto target = c.captured_target;
    const bool indirect = (c.control_flags & 4) != 0;
    normal(c, static_cast<std::uint32_t>(target));
    if (indirect) {
      c.control_flags = 6;
      c.captured_target = target;
    }
  } else
    normal(c, c.pc + 4U);
}
bool canonical_target(std::uint64_t target) {
  // Fixed EE views accept either zero-extended or sign-extended B32 addresses.
  // Do not truncate arbitrary B64 JR values and accidentally enter valid code;
  // their full bits must survive until instruction-fetch validation.
  const auto low = static_cast<std::uint32_t>(target);
  return target == low || target == sx32(low);
}
bool valid_context(const ReEmotionEeContextV1 &c) {
  // Capability binding and enablement are different: unbound means the owner
  // supplied no policy, disabled means a precise guest unusable request.
  // Captured delay state must describe the next slot, not just a plausible PC.
  constexpr auto features =
      7ULL | REEMOTION_EE_COP1_ACCESS_BOUND | REEMOTION_EE_COP1_ACCESS_ENABLED |
      REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
  return c.layout_id == REEMOTION_EE_CONTEXT_LAYOUT &&
         c.struct_bytes == REEMOTION_EE_CONTEXT_BYTES &&
         (c.state_features & 1) && !(c.state_features & ~features) &&
         (!(c.state_features & REEMOTION_EE_COP1_ACCESS_ENABLED) ||
          (c.state_features & REEMOTION_EE_COP1_ACCESS_BOUND)) &&
         (!(c.state_features & REEMOTION_EE_COP2_ACCESS_ENABLED) ||
          (c.state_features & REEMOTION_EE_COP2_ACCESS_BOUND)) &&
         (c.control_flags == 0 || c.control_flags == 3 ||
          c.control_flags == 7 || c.control_flags == 6) &&
         (!(c.control_flags & 1) ||
          (c.pc == c.branch_pc + 4U &&
           c.after_delay_pc ==
               static_cast<std::uint32_t>(c.captured_target))) &&
         (c.control_flags != 3 || canonical_target(c.captured_target));
}
bool same_control(const ReEmotionEeContextV1 &a,
                  const ReEmotionEeContextV1 &b) {
  // Generation matters as well as values: a provider can deliberately
  // invalidate a continuation while leaving its visible PC unchanged.
  return a.control_generation == b.control_generation && a.pc == b.pc &&
         a.control_flags == b.control_flags && a.branch_pc == b.branch_pc &&
         a.after_delay_pc == b.after_delay_pc &&
         a.captured_target == b.captured_target;
}
bool valid_reply(unsigned action, const ReEmotionServiceReplyV1 &r) {
  // Action chooses host control flow; progress records guest effect ownership.
  // Validate both so NotStarted cannot terminate as if committed, and Pending
  // cannot request immediate resume without an operation owner/token.
  if (r.struct_bytes != REEMOTION_SERVICE_REPLY_BYTES ||
      r.abi_version != 0x10000 || r.reserved || r.payload || r.result_lo ||
      r.result_hi || (r.flags & ~15U) || action > 5 || r.progress > 2 ||
      (r.flags & 6))
    return false;
  if (r.progress == 0 && (action == 0 || action == 5 || r.operation_token ||
                          r.flags || r.wait_ticks))
    return false;
  if (r.progress == 2 && (action != 1 || !r.operation_token))
    return false;
  return true;
}
} // namespace
static Result<Outcome, Error> execute_core(const Program *program,
                                           const runtime::GuestImage *image,
                                           ReEmotionEeContextV1 &c,
                                           const Environment &e,
                                           const RunOptions &options) {
  if (bool(options.observation.fetched) != bool(options.observation.retired))
    return failure(Error{ErrorKind::invalid_environment, c.pc,
                         "Incomplete EE execution observation binding"});
  if (!valid_context(c))
    return failure(Error{
        ErrorKind::invalid_context, c.pc,
        "Invalid EE context layout, capability or captured control state"});
  if (!e.memory || e.memory->reserved || e.memory->reserved2 ||
      !e.memory->mapping || e.memory->mapping->reserved ||
      !e.memory->mapping->identity ||
      e.memory->mapping->stage >= e.memory->mapping->stage_count)
    return failure(Error{ErrorKind::invalid_environment, c.pc,
                         "EE execution requires a valid fixed-memory view"});
  const auto identity = program ? program->mapping_identity()
                                : runtime::mapping_identity(image->mapping);
  if (e.memory->mapping->identity != identity)
    return failure(
        Error{ErrorKind::invalid_environment, c.pc,
              "EE execution mapping identity disagrees with its image"});
  if ((e.machine && e.consume_kernel_cost) ||
      (e.machine &&
       (e.machine->memory != e.memory || e.machine->hle != e.hle_machine ||
        e.machine->reserved ||
        (e.machine->ee_interrupt_pending & ~REEMOTION_EE_INTERRUPT_LINES) ||
        !e.machine->ee_next_boundary_fp8)))
    return failure(Error{ErrorKind::invalid_environment, c.pc,
                         "EE clock binding requires the same valid Machine"});
  const auto profile = program ? program->module().semantic_profile_id
                               : image->semantic_profile_id;
  c.gpr[0] = 0;
  std::uint64_t count = 0;
  std::uint64_t pending_cost = 0, current_cost = 0;
  bool clock_failed = false;
  const ir::GuestInstruction *current = nullptr;
  bool was_slot = false;
  std::uint64_t observation_token = 0;
  ir::GuestInstruction fetched;
  auto flush = [&](bool deliver = false) {
    const auto cost = std::exchange(pending_cost, 0);
    if (e.machine && cost) {
      const auto boundary = e.machine->ee_next_boundary_fp8;
      clock_failed |=
          runtime::consume_ee_cost(*e.machine, cost, e.mmio.clock) != 0;
      if (!clock_failed && deliver && !c.control_flags && e.interrupt &&
          (e.machine->ee_cost_fp8 >= boundary ||
           reemotion_ee_interrupt_ready(e.machine)))
        clock_failed |= e.interrupt(e.machine, &c) != 0;
    } else if (e.consume_kernel_cost && cost) {
      clock_failed |= !e.consume_kernel_cost(e.kernel_cost_owner, cost);
    }
    return !clock_failed;
  };
  auto stop = [&](ExitReason reason, std::string message = {},
                  Fault fault = Fault::none, std::uint64_t address = 0,
                  std::uint32_t detail = 0) -> Result<Outcome, Error> {
    c.gpr[0] = 0;
    flush();
    if (clock_failed) {
      reason = ExitReason::host_failure;
      fault = Fault::runtime;
      message = "EE clock failed after committed work; execution must stop";
    }
    return Outcome{reason, fault, count, address, detail, std::move(message)};
  };
  auto completed = [&](std::uint64_t cost) {
    // Count only retired instructions. Optional weights are caller-defined
    // accounting units, not an implied hardware cycle model; failures leave
    // this instruction uncounted even if an earlier prefix completed.
    ++count;
    if (observation_token && options.observation.retired) {
      options.observation.retired(options.observation.owner, observation_token);
      observation_token = 0;
    }
    c.published_cost += cost;
    c.gpr[0] = 0;
    if (e.machine || e.consume_kernel_cost) {
      pending_cost += current_cost;
      // Branch and slot retire separately; only a completed/annulled slot
      // reaches the outgoing control boundary. A resumed slot has no old cost.
      if (!(c.control_flags & 1) &&
          (c.control_flags == 6 ||
           (program && (program->is_boundary(c.pc) || !program->find(c.pc))) ||
           (!program && was_slot) || c.pc != current->guest_pc + 4U ||
           ps2::ee_has_delay_slot(current->opcode) ||
           current->opcode == O::SYSCALL))
        flush(true);
    }
  };
  if (c.pending_operation)
    return stop(ExitReason::unsupported,
                "Pending HLE recovery requires an operation owner; the syscall "
                "will not be repeated");
  for (;;) {
    if (clock_failed)
      return stop(ExitReason::host_failure);
    if (c.control_flags == 6) {
      // The branch slot already completed before this handoff. Validate the
      // captured destination now; never execute the transfer or its slot again.
      if (!canonical_target(c.captured_target) || (c.captured_target & 3))
        return stop(ExitReason::guest_fault,
                    "Invalid full-width indirect fetch target",
                    Fault::instruction_fetch, c.captured_target);
      const auto permission =
          reemotion_ee_address_status(e.machine, c.captured_target, 4);
      if (permission)
        return stop(permission == 2 ? ExitReason::guest_fault
                                    : ExitReason::host_failure,
                    "CPU mode denies indirect instruction fetch",
                    permission == 2 ? Fault::instruction_fetch : Fault::none,
                    c.captured_target);
      normal(c, static_cast<std::uint32_t>(c.captured_target));
    }
    if (!c.control_flags &&
        ((options.native_ready &&
          options.native_ready(options.dispatch_owner, c)) ||
         (options.dispatch_interval && count >= options.dispatch_interval)))
      return stop(ExitReason::dispatch, "Execution selection boundary");
    if (c.pc & 3)
      return stop(ExitReason::guest_fault, "Unaligned instruction fetch",
                  Fault::instruction_fetch, c.pc);
    if (options.return_pc && c.pc == *options.return_pc &&
        !(c.control_flags & 1))
      return stop(ExitReason::dispatch, "Explicit guest return gate reached");
    const auto permission = reemotion_ee_address_status(e.machine, c.pc, 4);
    if (permission)
      return stop(
          permission == 2 ? ExitReason::guest_fault : ExitReason::host_failure,
          "CPU mode denies instruction fetch",
          permission == 2 ? Fault::instruction_fetch : Fault::none, c.pc);
    const ir::GuestInstruction *instruction = nullptr;
    if (program) {
      instruction = program->find(c.pc);
      if (!instruction)
        return stop(
            ExitReason::dispatch,
            "No canonical instruction is available at the current guest PC");
    }
    if (options.instruction_limit && count >= options.instruction_limit)
      return stop(ExitReason::instruction_limit,
                  "Explicit instruction limit reached");
    if (!program) {
      std::uint32_t offset = 0;
      const auto bank = reemotion_view_address(e.memory, c.pc, 4, 1, &offset);
      const auto *bytes = bank == REEMOTION_STUB_RAM   ? e.memory->ram
                          : bank == REEMOTION_STUB_SPR ? e.memory->scratchpad
                                                       : nullptr;
      // EE has no per-startup-image execute permission. Newly uploaded code
      // may execute in ordinary mapped RAM/scratchpad, never device memory.
      if (!bytes)
        return stop(
            ExitReason::guest_fault,
            "Instruction fetch outside executable ordinary guest backing",
            Fault::instruction_fetch, c.pc);
      auto decoded = ps2::decode_ee_bytes(
          std::span<const std::byte>(
              reinterpret_cast<const std::byte *>(bytes + offset), 4),
          c.pc);
      if (!decoded)
        return stop(ExitReason::unsupported, decoded.error().message);
      // Reuse the canonical single-instruction operand adapter, never a Module.
      auto adapted = ir::lift_instruction(*decoded);
      if (!adapted)
        return stop(ExitReason::unsupported, adapted.error().message);
      fetched = *adapted;
      instruction = &fetched;
    } else {
      auto matching = detail::source_matches(e, *instruction);
      if (!matching)
        return failure(matching.error());
      if (!*matching)
        return failure(Error{ErrorKind::source_mismatch, c.pc,
                             "Guest instruction bytes differ from verified IR; "
                             "execution must stop"});
    }
    current = instruction;
    was_slot = (c.control_flags & 1) != 0;
    const auto op = instruction->opcode;
    const auto &a = instruction->operands;
    const unsigned d = a[0].index;
    if (!supports_opcode(op))
      return stop(ExitReason::unsupported,
                  "No executable semantics for " +
                      std::string(ps2::ee_mnemonic(op)) +
                      " under the selected profile");
    if ((c.control_flags & 1) && ps2::ee_has_delay_slot(op))
      return stop(ExitReason::unsupported,
                  "Control transfer in a delay slot is a restricted sequence");
    const auto cost = options.cost_weights
                          ? (*options.cost_weights)[instruction->cost_key]
                          : 0;
    current_cost = ps2::ee_cost_fp8(op, instruction->cost_key);
    if (e.machine &&
        (pending_cost > UINT64_MAX - e.machine->ee_cost_fp8 ||
         current_cost > UINT64_MAX - e.machine->ee_cost_fp8 - pending_cost))
      return stop(ExitReason::host_failure,
                  "EE weighted cost would overflow before instruction effects");
    if (cost > std::numeric_limits<std::uint64_t>::max() - c.published_cost)
      // Accounting overflow must be rejected before memory/device side effects,
      // since those effects cannot be rolled back for a later cost error.
      return stop(ExitReason::host_failure,
                  "Published execution cost would overflow");
    observation_token =
        !program && options.observation.fetched
            ? options.observation.fetched(options.observation.owner, c,
                                          instruction->source_encoding)
            : 0;
    const auto *mmi = ps2::ee_mmi_info(op);
    const auto acc =
        (mmi && (mmi->effects & 6)) || op == O::MULT || op == O::MULTU ||
        op == O::MULT1 || op == O::MULTU1 || op == O::DIV || op == O::DIVU ||
        op == O::DIV1 || op == O::DIVU1 || op == O::MFHI || op == O::MFLO ||
        op == O::MFHI1 || op == O::MFLO1 || op == O::MTHI || op == O::MTLO ||
        op == O::MTHI1 || op == O::MTLO1 || op == O::MADD || op == O::PMFHL_LW;
    const auto fpu = ps2::ee_is_cop1(op);
    if ((acc && !(c.state_features & 2)) || (fpu && !(c.state_features & 4)))
      return stop(ExitReason::unsupported,
                  "Required EE register bank is not materialized");
    auto cop1_access = e.cop1;
    // Execution-owner policy and materialized context must agree. Resolving a
    // conflict by choosing one would silently change the guest's privilege
    // observation depending on whether native or IR execution was selected.
    if (fpu && (c.state_features & REEMOTION_EE_COP1_ACCESS_BOUND)) {
      const auto bound = (c.state_features & REEMOTION_EE_COP1_ACCESS_ENABLED)
                             ? Cop1Access::enabled
                             : Cop1Access::disabled;
      if (cop1_access != Cop1Access::unknown && cop1_access != bound &&
          !(e.machine && e.machine->cop0)) {
        return failure(
            Error{ErrorKind::invalid_environment, c.pc,
                  "COP1 context and execution-owner access bindings disagree"});
      }
      cop1_access = bound;
    }
    if (fpu && cop1_access == Cop1Access::unknown)
      return stop(ExitReason::unsupported,
                  "COP1 usability is not bound by the execution owner");
    if (fpu && cop1_access == Cop1Access::disabled)
      return stop(ExitReason::guest_fault, "COP1 is disabled",
                  Fault::coprocessor_unusable, 0, 1);
    const bool vu = op == O::CTC2 || op == O::CFC2 || op == O::VCALLMS ||
                    op == O::QMFC2 || op == O::QMTC2 || op == O::LQC2 ||
                    op == O::SQC2 || op == O::VCALLMSR ||
                    ps2::ee_is_vu_macro(op);
    if (vu) {
      auto access = e.cop2;
      if (c.state_features & REEMOTION_EE_COP2_ACCESS_BOUND) {
        const auto bound = (c.state_features & REEMOTION_EE_COP2_ACCESS_ENABLED)
                               ? Cop2Access::enabled
                               : Cop2Access::disabled;
        if (access != Cop2Access::unknown && access != bound &&
            !(e.machine && e.machine->cop0))
          return failure(Error{
              ErrorKind::invalid_environment, c.pc,
              "COP2 context and execution-owner access bindings disagree"});
        access = bound;
      }
      if (access == Cop2Access::unknown)
        return stop(ExitReason::unsupported,
                    "COP2 usability is not bound by the execution owner");
      if (access == Cop2Access::disabled)
        return stop(ExitReason::guest_fault, "COP2 is disabled",
                    Fault::coprocessor_unusable, 0, 2);
      unsigned status;
      // Context-free synchronous VU providers operate only on device storage.
      // CFC2 r0 still calls the device; discarding its register result must not
      // erase the access, and a failed start must not be replayed by this loop.
      std::uint32_t bits = 0;
      B128 vector = 0;
      if (op == O::LQC2 || op == O::SQC2) {
        const bool load = op == O::LQC2;
        // Validate the required provider before any memory effect. A load's
        // successful read can already have a device effect; a later VF-write
        // failure is terminal, never an Unsupported retry/fallback boundary.
        if (load ? !e.vu0.vector_write : !e.vu0.vector_read)
          return stop(ExitReason::unsupported,
                      "No VU0 vector provider is bound");
        const auto address = get(c, a[1].index) + a[2].value;
        // Unlike LQ/SQ, COP2 quadword accesses fault instead of rounding down.
        if (address & 15)
          return stop(ExitReason::guest_fault, "Unaligned COP2 quadword access",
                      load ? Fault::address_load : Fault::address_store,
                      address);
        if (load) {
          status = detail::read(e, address, 16, vector, 0xffff);
          if (status)
            return stop(static_cast<ExitReason>(status),
                        "LQC2 memory read was not performed",
                        status == 2 ? Fault::address_load : Fault::none,
                        address);
          status = e.vu0.vector_write(e.memory, d, 0,
                                      static_cast<std::uint64_t>(vector),
                                      static_cast<std::uint64_t>(vector >> 64));
          if (status)
            return stop(ExitReason::host_failure,
                        "LQC2 VF write failed after a completed memory read",
                        Fault::runtime);
        } else {
          status = e.vu0.vector_read(e.memory, d, 0, &vector);
          if (!status) {
            status = detail::write(e, address, 16, vector, 0xffff);
            if (status)
              return stop(static_cast<ExitReason>(status),
                          "SQC2 memory write was not performed",
                          status == 2 ? Fault::address_store : Fault::none,
                          address);
          }
        }
      } else if (op == O::QMFC2) {
        if (!e.vu0.vector_read)
          return stop(ExitReason::unsupported,
                      "No VU0 vector-read provider is bound");
        status =
            e.vu0.vector_read(e.memory, a[1].index,
                              static_cast<std::uint32_t>(a[2].value), &vector);
      } else if (op == O::QMTC2) {
        if (!e.vu0.vector_write)
          return stop(ExitReason::unsupported,
                      "No VU0 vector-write provider is bound");
        const auto source = full(c, d);
        status = e.vu0.vector_write(e.memory, a[1].index,
                                    static_cast<std::uint32_t>(a[2].value),
                                    static_cast<std::uint64_t>(source),
                                    static_cast<std::uint64_t>(source >> 64));
      } else if (ps2::ee_is_vu_misc_macro(op)) {
        if (!e.vu0.macro)
          return stop(ExitReason::unsupported,
                      "No VU0 macro provider is bound");
        const auto kind = REEMOTION_VU_MACRO_IADDI +
                          static_cast<std::uint32_t>(op) - 0x01000100;
        std::uint32_t destination = a[0].index, source = a[1].index, target = 0,
                      mask = static_cast<std::uint32_t>(a[2].value);
        if (op == O::VIADDI) {
          target = mask & 31;
          mask = 0;
        } else if (op == O::VRGET || op == O::VRNEXT) {
          source = 0;
          mask = static_cast<std::uint32_t>(a[1].value);
        } else if (op == O::VRINIT || op == O::VRXOR) {
          destination = 0;
          source = a[0].index;
          mask = static_cast<std::uint32_t>(a[1].value);
        } else if (op == O::VCLIP) {
          destination = 0;
          source = a[0].index;
          target = a[1].index;
        }
        status = e.vu0.macro(e.memory, kind, destination, source, target, mask);
      } else if (ps2::ee_is_vu_unary_macro(op) || op == O::VNOP) {
        if (!e.vu0.macro)
          return stop(ExitReason::unsupported,
                      "No VU0 macro provider is bound");
        const auto id = static_cast<std::uint32_t>(op);
        const bool ftoi = id >= 0x010000f3 && id <= 0x010000f6;
        const bool itof = id >= 0x010000f7 && id <= 0x010000fa;
        const auto kind = op == O::VABS    ? REEMOTION_VU_MACRO_ABS
                          : ftoi           ? REEMOTION_VU_MACRO_FTOI
                          : itof           ? REEMOTION_VU_MACRO_ITOF
                          : op == O::VMOVE ? REEMOTION_VU_MACRO_MOVE
                          : op == O::VMR32 ? REEMOTION_VU_MACRO_MR32
                                           : REEMOTION_VU_MACRO_NOP;
        constexpr std::uint32_t scales[]{0, 4, 12, 15};
        const auto scale = ftoi   ? scales[id - 0x010000f3]
                           : itof ? scales[id - 0x010000f7]
                                  : 0;
        const bool nop = op == O::VNOP;
        status = e.vu0.macro(e.memory, kind, nop ? 0 : a[0].index,
                             nop ? 0 : a[1].index, scale, nop ? 0 : a[2].value);
      } else if (ps2::ee_is_vu_q_macro(op)) {
        if (!e.vu0.macro)
          return stop(ExitReason::unsupported,
                      "No VU0 macro provider is bound");
        const bool sqrt = op == O::VSQRT, wait = op == O::VWAITQ;
        const auto kind = op == O::VDIV ? REEMOTION_VU_MACRO_DIV
                          : sqrt        ? REEMOTION_VU_MACRO_SQRT
                          : wait        ? REEMOTION_VU_MACRO_WAITQ
                                        : REEMOTION_VU_MACRO_RSQRT;
        status = e.vu0.macro(e.memory, kind, sqrt || wait ? 0 : a[1].value,
                             sqrt || wait ? 0 : a[0].index,
                             wait ? 0 : a[sqrt ? 0 : 2].index,
                             wait ? 0 : a[sqrt ? 1 : 3].value);
      } else if (ps2::ee_is_vu_macro(op)) {
        if (!e.vu0.macro)
          return stop(ExitReason::unsupported,
                      "No VU0 macro provider is bound");
        const auto base = ps2::ee_vu_macro_base(op);
        const auto kind = base == O::VSUB      ? REEMOTION_VU_MACRO_SUB
                          : base == O::VOPMULA ? REEMOTION_VU_MACRO_OPMULA
                          : base == O::VOPMSUB ? REEMOTION_VU_MACRO_OPMSUB
                          : base == O::VMADD   ? REEMOTION_VU_MACRO_MADD
                          : base == O::VMSUB   ? REEMOTION_VU_MACRO_MSUB
                          : base == O::VADDA   ? REEMOTION_VU_MACRO_ADDA
                          : base == O::VSUBA   ? REEMOTION_VU_MACRO_SUBA
                          : base == O::VMULA   ? REEMOTION_VU_MACRO_MULA
                          : base == O::VMADDA  ? REEMOTION_VU_MACRO_MADDA
                          : base == O::VMSUBA  ? REEMOTION_VU_MACRO_MSUBA
                          : base == O::VADD    ? REEMOTION_VU_MACRO_ADD
                          : base == O::VMUL    ? REEMOTION_VU_MACRO_MUL
                          : base == O::VMAX    ? REEMOTION_VU_MACRO_MAX
                          : base == O::VMINI   ? REEMOTION_VU_MACRO_MINI
                          : base == O::VISUB   ? REEMOTION_VU_MACRO_ISUB
                          : base == O::VIAND   ? REEMOTION_VU_MACRO_IAND
                          : base == O::VIOR    ? REEMOTION_VU_MACRO_IOR
                          : base == O::VIADD   ? REEMOTION_VU_MACRO_IADD
                          : base == O::VSQI    ? REEMOTION_VU_MACRO_SQI
                                               : REEMOTION_VU_MACRO_ISWR;
        const bool acc = ps2::ee_is_vu_acc_macro(op);
        const auto component = ps2::ee_vu_macro_component(op);
        const auto operation = kind | ((component < 4   ? component + 1
                                        : component > 4 ? component
                                                        : 0)
                                       << 8);
        status = e.vu0.macro(
            e.memory, operation, acc ? 0 : a[0].index,
            acc ? a[0].index : a[1].index,
            component > 4 ? 0
            : acc         ? a[1].index
            : ps2::ee_is_vu_vector_macro(op) || ps2::ee_is_vu_integer_macro(op)
                ? a[2].index
                : 0,
            static_cast<std::uint32_t>(
                ps2::ee_is_vu_vector_macro(op)    ? a[3].value
                : ps2::ee_is_vu_integer_macro(op) ? 0
                                                  : a[2].value));
      } else if (op == O::CFC2) {
        if (!e.vu0.read)
          return stop(ExitReason::unsupported,
                      "No VU0 control-read provider is bound");
        status = e.vu0.read(e.memory, a[1].index,
                            static_cast<std::uint32_t>(a[2].value), &bits);
      } else if (op == O::CTC2) {
        if (!e.vu0.write)
          return stop(ExitReason::unsupported,
                      "No VU0 control-write provider is bound");
        status = e.vu0.write(e.memory, a[1].index,
                             static_cast<std::uint32_t>(a[2].value),
                             static_cast<std::uint32_t>(get(c, d)));
      } else {
        if (!e.vu0.start)
          return stop(ExitReason::unsupported,
                      "No VU0 start provider is bound");
        ReEmotionVuReplyV1 reply{};
        std::uint32_t pc = static_cast<std::uint32_t>(a[0].value) * 8;
        if (op == O::VCALLMSR) {
          if (!e.vu0.read)
            return stop(ExitReason::unsupported, "No CMSAR0 provider is bound");
          status = e.vu0.read(e.memory, 27, 0, &bits);
          if (status)
            return stop(status == 3 ? ExitReason::unsupported
                                    : ExitReason::host_failure,
                        "CMSAR0 read was not performed", Fault::runtime);
          // Do not mask/truncate a malformed provider result into a valid
          // entry.
          if (bits > 511)
            return stop(ExitReason::unsupported, "CMSAR0 is outside MicroMem0");
          pc = bits * 8;
        }
        status = e.vu0.start(e.memory, pc, &reply);
      }
      if (status)
        return stop(status == 3 ? ExitReason::unsupported
                                : ExitReason::host_failure,
                    "Synchronous VU0 service stopped", Fault::runtime);
      if (op == O::CFC2)
        put(c, d, sx32(bits));
      if (op == O::QMFC2 && d)
        c.gpr[d] = vector;
      retire(c);
      completed(cost);
      continue;
    }
    if (op == O::MFC0 || op == O::MTC0 || op == O::DI || op == O::EI ||
        op == O::TLBWI || op == O::CACHE) {
      const auto status = reemotion_cop0_effect(
          e.machine, &c, static_cast<std::uint32_t>(op),
          op == O::CACHE ? a[0].value : d, a[1].index, instruction->guest_pc);
      if (status)
        return stop(static_cast<ExitReason>(status),
                    "COP0 register operation was not performed",
                    status == 2 ? Fault::coprocessor_unusable : Fault::none, 0,
                    0);
      retire(c);
      completed(cost);
      continue;
    }
    if (op == O::SYNC_L || op == O::SYNC_P) {
      // Upload, synchronous start and readback are already serialized in this
      // profile. No second VU worker or host-memory fence is introduced here.
      retire(c);
      completed(cost);
      continue;
    }
    if (ps2::ee_has_delay_slot(op)) {
      // Decide before link writeback and before executing the slot; later GPR
      // changes must not alter the selected branch or full-width indirect
      // target.
      if ((op == O::JALR && a[0].index == a[1].index) ||
          (ps2::ee_is_link_branch(op) && d == 31))
        return stop(ExitReason::unsupported,
                    "Restricted branch/link register overlap");
      const auto pc = c.pc;
      const bool indirect = op == O::JR || op == O::JALR;
      std::uint64_t target = indirect ? get(c, a[op == O::JR ? 0 : 1].index)
                                      : a[instruction->operand_count - 1].value;
      bool taken = true;
      const auto lhs = get(c, d);
      const auto signed_lhs = std::bit_cast<std::int64_t>(lhs);
      switch (op) {
      case O::BC0FL:
      case O::BC0TL:
      case O::BC0F:
      case O::BC0T: {
        uint32_t condition = 0;
        const auto result =
            reemotion_cop0_condition(e.machine, &condition, e.mmio.read);
        if (result)
          return stop(static_cast<ExitReason>(result),
                      "DMAC condition could not be sampled",
                      result == 2 ? Fault::coprocessor_unusable : Fault::none);
        taken = condition == (op == O::BC0T || op == O::BC0TL);
        break;
      }
      case O::BEQ:
      case O::BEQL:
        taken = lhs == get(c, a[1].index);
        break;
      case O::BNE:
      case O::BNEL:
        taken = lhs != get(c, a[1].index);
        break;
      case O::BGEZL:
      case O::BGEZALL:
      case O::BGEZ:
      case O::BGEZAL:
        taken = signed_lhs >= 0;
        break;
      case O::BGTZL:
      case O::BGTZ:
        taken = signed_lhs > 0;
        break;
      case O::BLEZL:
      case O::BLEZ:
        taken = signed_lhs <= 0;
        break;
      case O::BLTZL:
      case O::BLTZAL:
      case O::BLTZALL:
      case O::BLTZ:
        taken = signed_lhs < 0;
        break;
      case O::BC1F:
      case O::BC1FL:
        taken = !(c.fcsr & (1U << 23));
        break;
      case O::BC1T:
      case O::BC1TL:
        taken = (c.fcsr & (1U << 23)) != 0;
        break;
      default:
        break;
      }
      if (!taken)
        target = pc + 8U;
      if (op == O::JAL || ps2::ee_is_link_branch(op) || op == O::JALR)
        put(c, op == O::JALR ? d : 31, sx32(pc + 8U));
      if (!taken && ps2::ee_annuls_delay_slot(op))
        // Annulment skips slot effects and retirement/cost. Ordinary untaken
        // branches still enter the slot with PC+8 already captured.
        normal(c, pc + 8U);
      else {
        c.pc = pc + 4U;
        c.branch_pc = pc;
        c.after_delay_pc = static_cast<std::uint32_t>(target);
        c.captured_target = target;
        c.control_flags = indirect ? 7 : 3;
      }
      completed(cost);
      continue;
    }
    if (fpu && op != O::MFC1 && op != O::MTC1 && op != O::LWC1 &&
        op != O::SWC1) {
      if (op == O::CFC1)
        put(c, d,
            sx32(a[1].index == 0
                     ? ps2::fcr0_profile
                     : (c.fcsr & ps2::fcsr_writable) | ps2::fcsr_fixed));
      else if (op == O::CTC1)
        c.fcsr = static_cast<std::uint32_t>(get(c, d)) & ps2::fcsr_writable;
      else {
        const bool accumulator = op == O::ADDA_S || op == O::SUBA_S ||
                                 op == O::MULA_S || op == O::MADDA_S ||
                                 op == O::MSUBA_S;
        const bool comparison = op == O::C_EQ_S || op == O::C_LT_S ||
                                op == O::C_LE_S || op == O::C_F_S;
        const unsigned source = (accumulator || comparison) ? 0 : 1;
        const auto fs = c.fpr[a[source].index];
        const auto ft = op == O::SQRT_S ? fs : c.fpr[a[source + 1].index];
        auto evaluated = ps2::evaluate_cop1(
            op, fs, ft, c.fpu_acc, static_cast<ps2::Cop1Precision>(profile));
        if (!evaluated)
          return stop(ExitReason::host_failure, evaluated.error().message);
        // Replace only this operation's cause bits; sticky flags accumulate.
        // Comparisons update the condition flag without overwriting an FPR.
        c.fcsr = (c.fcsr & ~evaluated->cause_mask) | evaluated->cause_value |
                 evaluated->sticky_set;
        if (accumulator)
          c.fpu_acc = evaluated->bits;
        else if (!comparison)
          c.fpr[d] = evaluated->bits;
      }
      retire(c);
      completed(cost);
      continue;
    }
    if (op == O::SYSCALL) {
      if (!flush())
        return stop(ExitReason::host_failure);
      if (!e.syscall || !e.hle_machine)
        return stop(ExitReason::unsupported,
                    "No HLE syscall provider is bound");
      if (c.service_sequence == ~0ULL)
        return stop(ExitReason::host_failure, "HLE service sequence exhausted");
      ++c.service_sequence;
      const auto before = c;
      // Keep the pre-provider snapshot after reserving its service sequence.
      // NotStarted requires no CPU mutation and releases that reservation;
      // Completed/Pending own their effects even when host control exits.
      ReEmotionServiceReplyV1 reply{};
      reply.struct_bytes = REEMOTION_SERVICE_REPLY_BYTES;
      reply.abi_version = 0x10000;
      auto *mapping = e.memory->mapping;
      const auto mapping_id = mapping->identity;
      const auto mapping_phase = mapping->stage;
      const auto *cop0 = e.machine ? e.machine->cop0 : nullptr;
      const auto asid = cop0 ? cop0->entry_hi & 255 : 0;
      const auto action = e.syscall(
          e.hle_machine, &c, static_cast<std::uint32_t>(a[0].value), &reply);
      c.gpr[0] = 0;
      if (e.memory->mapping != mapping || mapping->identity != mapping_id ||
          mapping->stage != mapping_phase ||
          (e.machine && e.machine->cop0 != cop0) ||
          (cop0 && (cop0->entry_hi & 255) != asid)) {
        if (reply.progress == 1)
          completed(cost);
        return stop(ExitReason::host_failure,
                    "HLE changed the static mapping binding");
      }
      if (e.memory->mapping != mapping || mapping->identity != mapping_id ||
          mapping->stage != mapping_phase || !valid_reply(action, reply) ||
          c.layout_id != before.layout_id ||
          c.struct_bytes != before.struct_bytes ||
          c.context_id != before.context_id ||
          c.lifecycle_generation != before.lifecycle_generation)
        return stop(ExitReason::host_failure,
                    "Invalid HLE reply or replaced context identity");
      if (!valid_context(c))
        return stop(
            ExitReason::host_failure,
            "HLE provider returned invalid CPU control or capabilities");
      const bool unchanged = same_control(before, c);
      // GPR results can change on completion, but a changed PC/control requires
      // a handoff. Advancing with our old delayed target would overwrite the
      // provider's chosen continuation or retire an instruction twice.
      if (reply.progress == 0 && std::memcmp(&before, &c, sizeof(c)) != 0)
        return stop(ExitReason::host_failure,
                    "NotStarted HLE reply changed CPU state");
      if (reply.progress == 0)
        c.service_sequence = before.service_sequence - 1;
      if (reply.progress == 1) {
        // Only Completed consumes this instruction. NotStarted may be retried;
        // Pending belongs to its operation owner and must not replay the
        // service.
        c.pending_operation = 0;
        if (unchanged)
          retire(c);
        completed(cost);
      } else if (reply.progress == 2)
        c.pending_operation = reply.operation_token;
      if (action == 0 && reply.progress == 1 && unchanged && !(reply.flags & 8))
        continue;
      return stop(action == 0 ? ExitReason::dispatch
                              : static_cast<ExitReason>(action),
                  "HLE handoff", action == 2 ? Fault::runtime : Fault::none, 0,
                  reply.detail_code);
    }
    if (mmi) {
      const auto immediate =
          mmi->schema == ps2::EeMmiSchema::simm ? a[1].value : a[2].value;
      const auto status =
          reemotion_mmi_effect(&c, static_cast<std::uint32_t>(op), d,
                               a[1].index, a[2].index, immediate);
      if (status)
        return stop(ExitReason::unsupported, "Unsupported EE MMI operation");
      retire(c);
      completed(cost);
      continue;
    }
    if (op == O::BREAK)
      return stop(ExitReason::guest_fault,
                  "Guest BREAK requires exception routing", Fault::breakpoint,
                  0, static_cast<std::uint32_t>(a[0].value));
    if (ps2::ee_is_trap(op) || ps2::ee_is_checked_arithmetic(op)) {
      const auto status = reemotion_integer_effect(
          &c, static_cast<std::uint32_t>(op), d, a[1].index, a[2].index,
          ps2::ee_is_trap(op) && instruction->operand_count == 2 ? a[1].value
                                                                 : a[2].value);
      if (status)
        return stop(
            ExitReason::guest_fault,
            ps2::ee_is_trap(op) ? "Guest trap requires exception routing"
                                : "Guest signed arithmetic overflow",
            ps2::ee_is_trap(op) ? Fault::trap : Fault::integer_overflow, 0,
            ps2::ee_is_trap(op) && instruction->operand_count == 3
                ? static_cast<std::uint32_t>(a[2].value)
                : 0);
      retire(c);
      completed(cost);
      continue;
    }
    // Values are captured before writeback, including overlapping registers.
    const auto s = get(c, a[1].index), t = get(c, a[2].index);
    std::uint64_t result = 0;
    bool write_result = true;
    switch (op) {
    case O::LUI:
      result = sx32(static_cast<std::uint32_t>(a[1].value << 16));
      break;
    case O::ADDIU:
      result = sx32(static_cast<std::uint32_t>(s) +
                    static_cast<std::uint32_t>(a[2].value));
      break;
    case O::ADDU:
      result =
          sx32(static_cast<std::uint32_t>(s) + static_cast<std::uint32_t>(t));
      break;
    case O::SUBU:
      result =
          sx32(static_cast<std::uint32_t>(s) - static_cast<std::uint32_t>(t));
      break;
    case O::DADDIU:
      result = s + a[2].value;
      break;
    case O::DADDU:
      result = s + t;
      break;
    case O::DSUBU:
      result = s - t;
      break;
    case O::AND:
      result = s & t;
      break;
    case O::ANDI:
      result = s & a[2].value;
      break;
    case O::OR:
      result = s | t;
      break;
    case O::ORI:
      result = s | a[2].value;
      break;
    case O::XOR:
      result = s ^ t;
      break;
    case O::XORI:
      result = s ^ a[2].value;
      break;
    case O::NOR:
      result = ~(s | t);
      break;
    case O::SLT:
      result = std::bit_cast<std::int64_t>(s) < std::bit_cast<std::int64_t>(t);
      break;
    case O::SLTU:
      result = s < t;
      break;
    case O::SLTI:
      result = std::bit_cast<std::int64_t>(s) <
               std::bit_cast<std::int64_t>(a[2].value);
      break;
    case O::SLTIU:
      result = s < a[2].value;
      break;
    case O::MOVN:
    case O::MOVZ:
      if ((t != 0) != (op == O::MOVN))
        write_result = false;
      else
        result = s;
      break;
    case O::SLL:
      result = sx32(static_cast<std::uint32_t>(s) << a[2].value);
      break;
    case O::SRL:
      result = sx32(static_cast<std::uint32_t>(s) >> a[2].value);
      break;
    case O::SRA:
      result =
          sx32(static_cast<std::uint32_t>(arithmetic_right(s, a[2].value, 32)));
      break;
    case O::SLLV:
      result = sx32(static_cast<std::uint32_t>(s) << (t & 31));
      break;
    case O::SRLV:
      result = sx32(static_cast<std::uint32_t>(s) >> (t & 31));
      break;
    case O::SRAV:
      result =
          sx32(static_cast<std::uint32_t>(arithmetic_right(s, t & 31, 32)));
      break;
    case O::DSLL:
    case O::DSLL32:
      result = s << (a[2].value + (op == O::DSLL32 ? 32 : 0));
      break;
    case O::DSRL:
    case O::DSRL32:
      result = s >> (a[2].value + (op == O::DSRL32 ? 32 : 0));
      break;
    case O::DSRA:
    case O::DSRA32:
      result = arithmetic_right(s, a[2].value + (op == O::DSRA32 ? 32 : 0), 64);
      break;
    case O::DSLLV:
      result = s << (t & 63);
      break;
    case O::DSRLV:
      result = s >> (t & 63);
      break;
    case O::DSRAV:
      result = arithmetic_right(s, t & 63, 64);
      break;
    case O::MFHI:
      result = c.hi0;
      break;
    case O::MFLO:
      result = c.lo0;
      break;
    case O::MTHI:
      c.hi0 = get(c, d);
      write_result = false;
      break;
    case O::MTLO:
      c.lo0 = get(c, d);
      write_result = false;
      break;
    case O::MULT:
    case O::MULTU: {
      // Pipeline0 signed and unsigned
      // products write each 32-bit half sign-extended into its 64-bit field.
      const bool unsign = op == O::MULTU;
      const auto product =
          unsign
              ? std::uint64_t(static_cast<std::uint32_t>(s)) *
                    static_cast<std::uint32_t>(t)
              : static_cast<std::uint64_t>(
                    std::int64_t(std::bit_cast<std::int32_t>(
                        static_cast<std::uint32_t>(s))) *
                    std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(t)));
      auto &lo = c.lo0;
      auto &hi = c.hi0;
      lo = sx32(static_cast<std::uint32_t>(product));
      hi = sx32(static_cast<std::uint32_t>(product >> 32));
      result = lo;
      break;
    }
    case O::DIV:
    case O::DIVU: {
      const auto dividend = static_cast<std::uint32_t>(get(c, d)),
                 divisor = static_cast<std::uint32_t>(s);
      std::uint32_t q, r;
      const bool unsign = op == O::DIVU;
      // Guest zero-divisor and INT_MIN/-1 results are explicit bit patterns.
      // Handle them before host division, which would be undefined or trap.
      if (!divisor) {
        q = !unsign && (dividend & 0x80000000U) ? 1 : 0xffffffffU;
        r = dividend;
      } else if (!unsign && dividend == 0x80000000U && divisor == 0xffffffffU) {
        q = dividend;
        r = 0;
      } else if (unsign) {
        q = dividend / divisor;
        r = dividend % divisor;
      } else {
        const auto x = std::bit_cast<std::int32_t>(dividend),
                   y = std::bit_cast<std::int32_t>(divisor);
        q = static_cast<std::uint32_t>(x / y);
        r = static_cast<std::uint32_t>(x % y);
      }
      auto &lo = c.lo0;
      auto &hi = c.hi0;
      lo = sx32(q);
      hi = sx32(r);
      write_result = false;
      break;
    }
    case O::MFC1:
      result = sx32(c.fpr[a[1].index]);
      break;
    case O::MTC1:
      c.fpr[a[1].index] = static_cast<std::uint32_t>(get(c, d));
      write_result = false;
      break;
    default: {
      unsigned width = 0;
      bool load = false, sign = false, merge = false, left = false;
      switch (op) {
      case O::LB:
        width = 1;
        load = sign = true;
        break;
      case O::LBU:
        width = 1;
        load = true;
        break;
      case O::LH:
        width = 2;
        load = sign = true;
        break;
      case O::LHU:
        width = 2;
        load = true;
        break;
      case O::LW:
        width = 4;
        load = sign = true;
        break;
      case O::LWU:
        width = 4;
        load = true;
        break;
      case O::LD:
        width = 8;
        load = true;
        break;
      case O::LQ:
        width = 16;
        load = true;
        break;
      case O::SB:
        width = 1;
        break;
      case O::SH:
        width = 2;
        break;
      case O::SW:
        width = 4;
        break;
      case O::SD:
        width = 8;
        break;
      case O::SQ:
        width = 16;
        break;
      case O::LWC1:
        width = 4;
        load = true;
        break;
      case O::SWC1:
        width = 4;
        break;
      case O::LWL:
      case O::LWR:
        width = 4;
        load = merge = true;
        left = op == O::LWL;
        sign = true;
        break;
      case O::LDL:
      case O::LDR:
        width = 8;
        load = merge = true;
        left = op == O::LDL;
        break;
      case O::SWL:
      case O::SWR:
        width = 4;
        merge = true;
        left = op == O::SWL;
        break;
      case O::SDL:
      case O::SDR:
        width = 8;
        merge = true;
        left = op == O::SDL;
        break;
      default:
        return stop(ExitReason::unsupported,
                    "Opcode has no selected executable policy");
      }
      const auto address = s + a[2].value;
      const unsigned offset = address & (width - 1);
      auto transfer = address;
      // Merge operations select bytes within an aligned word/doubleword;
      // LQ/SQ align their quadword address. Other misalignment faults before
      // either memory effects or destination writeback.
      if (merge || width == 16)
        transfer &= ~std::uint64_t(width - 1);
      else if (offset)
        return stop(ExitReason::guest_fault, "Unaligned guest memory access",
                    load ? Fault::address_load : Fault::address_store, address);
      B128 raw = op == O::SWC1 ? c.fpr[d] : full(c, d);
      auto mask = static_cast<std::uint16_t>((1U << width) - 1);
      if (merge && load) {
        mask = 0;
        for (unsigned k = left ? 0 : offset; k < (left ? offset + 1 : width);
             ++k)
          mask |= 1U << k;
      }
      if (merge && !load) {
        // Rearrange only selected source bytes. Passing the mask to memory
        // avoids a read/modify/write that could trigger extra device effects.
        B128 enabled = 0;
        mask = 0;
        for (unsigned k = left ? 0 : offset; k < (left ? offset + 1 : width);
             ++k) {
          const unsigned lane = left ? width - 1 - offset + k : k - offset;
          enabled |= B128(static_cast<std::uint8_t>(raw >> (8 * lane)))
                     << (8 * k);
          mask |= 1U << k;
        }
        raw = enabled;
      }
      const auto status = load ? detail::read(e, transfer, width, raw, mask)
                               : detail::write(e, transfer, width, raw, mask);
      if (status)
        return stop(static_cast<ExitReason>(status),
                    "Guest memory access was not performed",
                    status == 2
                        ? (load ? Fault::address_load : Fault::address_store)
                        : Fault::none,
                    address);
      // Memory has completed exactly once before load writeback. In particular
      // a load to r0 still performs its access, then discards the register
      // result.
      if (load) {
        if (width < 16)
          raw &= (B128(1) << (8 * width)) - 1;
        if (merge) {
          // Merge selected bytes with the old low register value. High64 is
          // preserved by put(); word sign extension follows the completed
          // merge.
          auto value = get(c, d);
          for (unsigned k = left ? 0 : offset; k < (left ? offset + 1 : width);
               ++k) {
            const unsigned lane = left ? width - 1 - offset + k : k - offset;
            value = (value & ~(0xffULL << (8 * lane))) |
                    (std::uint64_t(static_cast<std::uint8_t>(raw >> (8 * k)))
                     << (8 * lane));
          }
          raw = value;
        }
        if (op == O::LWC1)
          c.fpr[d] = static_cast<std::uint32_t>(raw);
        else if (width == 16) {
          // Quadword loads replace the whole GPR rather than scalar low64.
          // Even r0 loads have already performed their checked memory access.
          if (d)
            c.gpr[d] = raw;
        } else {
          auto value = static_cast<std::uint64_t>(raw);
          if (sign) {
            if (width == 1)
              value = static_cast<std::uint64_t>(
                  static_cast<std::int64_t>(std::bit_cast<std::int8_t>(
                      static_cast<std::uint8_t>(value))));
            else if (width == 2)
              value = static_cast<std::uint64_t>(
                  static_cast<std::int64_t>(std::bit_cast<std::int16_t>(
                      static_cast<std::uint16_t>(value))));
            else
              value = sx32(static_cast<std::uint32_t>(value));
          }
          put(c, d, value);
        }
      }
      write_result = false;
      break;
    }
    }
    if (write_result)
      put(c, d, result);
    retire(c);
    completed(cost);
  }
}
Result<Outcome, Error> execute(const Program &program, ReEmotionEeContextV1 &c,
                               const Environment &e,
                               const RunOptions &options) {
  return execute_core(&program, nullptr, c, e, options);
}
Result<Outcome, Error> execute_memory(const runtime::GuestImage &image,
                                      ReEmotionEeContextV1 &c,
                                      const Environment &e,
                                      const RunOptions &options) {
  if (image.semantic_profile_id < 1 || image.semantic_profile_id > 3 ||
      image.timing_profile_id != 1)
    return failure(Error{ErrorKind::invalid_environment, c.pc,
                         "Unsupported guest numeric or timing profile"});
  return execute_core(nullptr, &image, c, e, options);
}
} // namespace reemotion::interpreter
