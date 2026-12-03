# EE context and retained host stacks

Design revision: 1 draft. Selected layout ID: `ee-context-v1 = 1`. The complete EE record is implemented as the C11 offline lowering template, with compile-time layout assertions. container 3.28 uses this record with unified native signature 17/Machine layout 5. General Runtime allocation and the formal signature 3/ExecutionExit protocol remain implementation targets, not measured performance results. The retained host-fiber-per-EE-thread design is selected again for Runtime HLE; actual switching is implemented in the [restricted EE thread profile](ee-threads.md).

## Layout choice

Use a fixed-offset, 64-byte-aligned **832-byte EE context**. Register banks are contiguous; identity, control and completion fields fit around them. Keep machine devices, COP0/TLB, VU units, hardware event scheduling and host stacks outside this record; Runtime HLE owns kernel queues and any declared guest-visible representations. Accessing a GPR requires one constant-offset address, without a map lookup or pointer per register. The layout needs thirteen 64-byte cache lines and does not require copying a machine snapshot at each service call.

This choice favors service-call throughput and small working sets on the initial x86_64 host and later AArch64 target. Actual superiority over other layouts requires measurement. Correct, complete materialization precedes dirty-field or service-specific optimizations.

The record is process-local memory. B32/B64/B128 mean raw bits; u32/u64 mean unsigned administrative fields. Disk representations remain explicitly little-endian under the [PS2 IR specification](ps2-ir.md). Do not serialize this record or any host pointer.

## EeContext v1

| Offset | Bytes | Field | Meaning and owner |
| --- | --- | --- | --- |
| `0x000` | 4 | layout_id: u32 | 1; Runtime initializes, AOT reads |
| `0x004` | 4 | struct_bytes: u32 | 832; not a negotiable partial prefix |
| `0x008` | 4 | pc: B32 | Next uncompleted guest instruction |
| `0x00c` | 4 | control_flags: u32 | Defined below |
| `0x010` | 4 | branch_pc: B32 | Branch owning a pending delay slot |
| `0x014` | 4 | after_delay_pc: B32 | Captured successor, after target validation |
| `0x018` | 8 | captured_target: B64 | Full indirect target until fetch/address validation |
| `0x020` | 8 | context_id: u64 | Stable, nonzero Runtime identity; never a pointer |
| `0x028` | 8 | lifecycle_generation: u64 | Changes on destruction/restart; prevents ID reuse |
| `0x030` | 8 | control_generation: u64 | Changes when Runtime redirects execution or replaces a continuation |
| `0x038` | 8 | service_sequence: u64 | Origin-local sequence for a newly accepted operation; never incremented on retry/resumption |
| `0x040` | 512 | gpr[32]: B128 | `gpr[n]` at `0x040 + 16*n`; r0 remains zero |
| `0x240` | 8 | lo0: B64 | LO bits 63:0 |
| `0x248` | 8 | hi0: B64 | HI bits 63:0 |
| `0x250` | 8 | lo1: B64 | LO bits 127:64 |
| `0x258` | 8 | hi1: B64 | HI bits 127:64 |
| `0x260` | 4 | sa: B32 | Guest shift-amount state |
| `0x264` | 4 | reserved 0 | Zero |
| `0x268` | 8 | published_cost: u64 | Cumulative execution cost already published to Runtime |
| `0x270` | 8 | pending_operation: u64 | Runtime operation token; zero when absent |
| `0x278` | 8 | state_features: u64 | Implemented/materialized register-bank capabilities |
| `0x280` | 128 | fpr[32]: B32 | `fpr[n]` at `0x280 + 4*n` |
| `0x300` | 4 | fpu_acc: B32 | Actual computed accumulator bits |
| `0x304` | 4 | fcsr: B32 | Guest control/current/sticky state under the numeric profile |
| `0x308` | 8 | unit_state_generation: u64 | Runtime generation of shared CPU-unit binding |
| `0x310` | 48 | reserved 1 | Zero; adding executable meaning requires a new layout contract |

Control flags: bit 0 `InDelaySlot`; bit 1 `CapturedTargetValid`; bit 2 `TargetNeedsValidation`; bits 3..31 zero. CapturedTargetValid means the B64 target is authoritative; after_delay_pc must not substitute for it while TargetNeedsValidation is set. Branch/delay semantics, including when the target becomes fetchable, remain defined by [PS2 IR](ps2-ir.md#delayed-control-transfer). Clear unused branch fields when leaving delay mode. Invalid high target bits must produce the guest fetch/address outcome rather than silent u32 truncation.

State features: bit 0 GPR/control, bit 1 accumulator slots/SA, bit 2 FPR/ACC/FCSR, bit 8 COP1 access bound, bit 9 COP1 access enabled, bit 10 COP2 access bound and bit 11 COP2 access enabled; bits 3..7 and 12..63 are reserved. Bit9 requires bit 8 and bit 11 requires bit 10. Materialization does not imply usability: absent FPR or an unbound COP1 is Unsupported before effects; explicitly disabled access requests CoprocessorUnusable. Native execution reads these access bits. The interpreter can also use an explicit environment binding, but rejects disagreement with a bound context. Serial startup materializes the bank without enabling COP1. COP2 access gates the implemented synchronous VU0 services; broader COP0/VU capability checks remain separate dependencies.

Use `unsigned __int128` for B128 storage with `sizeof == 16`, register-bank alignment 16, record alignment 64 and every listed offset asserted. Low-width writes, sign extension and high-half preservation follow the opcode, rather than host register write behavior. Access FPR bits as B32 through defined conversions. GPR0 reads zero and ignores writes. The four accumulator slots represent two architectural 128-bit registers, not four unrelated hardware accumulators.

## Ownership and handoff

The [minimal application bootstrap](ee-startup.md) describes image/register defaults and independent guest/host stacks. It establishes direct-entry defaults; explicit guest SetupThread may later associate the bootstrap fiber with an HLE root thread. HLE service and continuation integration remain pending; no context-layout field is added by this decision.

MachineState is opaque to AOT and owns memory, CPU-unit/COP0 state, TLB/cache state, VU0/VU1, devices and hardware event queues. Runtime HLE owns guest kernel objects, ready/wait queues and thread contexts. A guest thread is not a second EE CPU. VU state is not silently cloned per guest thread. COP0 remains a separate dependency; layout 1 alone does not supply exception execution.

Each EE context has a stable address while live frames or operations reference it. The offline scalar lowerer clones this record once at native entry into a local context shared by all native blocks. It publishes the local copy to the stable caller-owned context at executable exits. Ordinary RAM/scratchpad/MMIO accesses do not publish it or receive a CPU context pointer; only load destination writeback changes local registers. CPU-observing services retain their explicit materialization/reload contract. This invocation-local representation does not change layout v1, allocate a context per guest block or introduce a process-wide register singleton; see the [LLVM backend contract](llvm-aot-backend.md#implemented-scalar-lowering). Only the active guest execution path mutates architectural state. External workers publish synchronized device events and never edit this context during AOT execution. Supported HLE adapters invoke guest handlers/callbacks on the single EE stream; see [exceptions and callbacks](exceptions-and-callbacks.md).

At each CPU-state-observing import (ordinary device MMIO is excluded):

1. Materialize every implemented guest value changed in native registers or optimized representations. Already authoritative memory fields require no redundant store. Publish completed work once using the selected cost profile.
2. Initialize the request/reply, capture origin identity, generations, control tuple and operation sequence. The stateful HLE/hardware export declares its CPU observation set.
3. Call the loader-bound export. The hardware helper owns its declared state until return or explicit dispatch; HLE may suspend the origin host fiber while a declared operation is pending.
4. Check progress/action and origin/continuation validity. Reload Runtime-modified values before any resumed guest operation. A callee-saved host register containing an old guest value is still stale.

Runtime and AOT must not both retire the same instruction or add the same cost increment. A persistent operation contains its completion owner and cost watermark. published_cost is a counter in profile units, not measured host CPU cycles, and is not a loop budget. Counter overflow is a diagnostic before wrap; do not silently reset it. Service sequence exhaustion likewise requires a new lifecycle, without colliding with outstanding tokens.

COP0/VU updates cached by native lowering must also be materialized into their declared machine records before a stateful observation. Their layouts must be versioned before a backend directly accesses them; otherwise access them through declared Runtime services. This context choice does not declare an implemented full-machine layout.

## HostFiberContext x86_64 v1

Selected HLE host execution design, still unimplemented: Original proposal: Linux System V AMD64, SSE2 baseline, retained stacks, cooperative switches at explicit Runtime boundaries. Host context is separate from EeContext. The switch is a normal host call, not an arbitrary-PC snapshot.

| Offset | Bytes | Field |
| --- | --- | --- |
| `0x00` | 8 | resume_rsp |
| `0x08` | 8 | resume_rip |
| `0x10` | 8 | rbx |
| `0x18` | 8 | rbp |
| `0x20` | 8 | r12 |
| `0x28` | 8 | r13 |
| `0x30` | 8 | r14 |
| `0x38` | 8 | r15 |
| `0x40` | 4 | mxcsr |
| `0x44` | 2 | x87_control |
| `0x46` | 2 | reserved 0, zero |
| `0x48` | 8 | reserved 1, zero |

Size 80, alignment 16. At switch-call entry, save the caller return address from `[rsp]` as resume_rip and `rsp+8` as resume_rsp. Restore the target fields and jump to resume_rip with that stack. The compiler spills caller-clobbered GPR/SIMD values before calling the switch; preserve the ABI's callee-saved set and FP controls. Guest values are already materialized before the Runtime call that can switch. Do not copy all XMM/YMM state on every switch.

Fresh fibers enter a bootstrap with a synthetic ABI-valid return frame, RSP+8 aligned to 16, and direction flag clear. Resuming an existing fiber uses its saved call continuation, not this bootstrap. AOT may reserve R12 for EeContext and R13 for MachineState internally; imported functions still receive pointers in normal argument registers and preserve R12/R13. This allocation choice is not a requirement for all backends. The selected [LLVM backend](llvm-aot-backend.md) uses ordinary pointer arguments and its own register allocation, without reserving R12/R13.

Initial stack policy: reserve 1 MiB of virtual address space per EE fiber and 256 KiB per scheduler/handler fiber, with inaccessible guard pages at both ends and demand-paged writable interiors. Do not touch the whole reservation at creation. These configurable limits concern host frames, independently of guest stack size; record and diagnose exhaustion. The switch mechanism and ABI remain unchanged if the reservation changes. Exact RSS and adequate stack limits require workload tests.

Initial profile excludes active CET shadow stacks and other continuation mechanisms needing extra switch state. Detect incompatibility at startup and report it; do not run an incomplete switch. A future profile can add shadow-stack support and AArch64 register/control layouts. Host signal masks and TLS are shared by the execution thread. Runtime updates its active guest identity before activation; errno/host TLS is not guest-thread state.

## Continuation lifecycle and performance acceptance

The fiber-specific checks below apply when implementing the selected HLE host-stack switch. State/layout correctness and safe native continuation handling remain required.

Pin host stacks, native mappings and Runtime providers while retained frames reference them. A blocked service owns persistent operation data outside the stack; its stack is merely the live call continuation. Recheck control/unit/mapping/code generations before returning to guest code. Changed PC, stale dependencies, termination and executor replacement require the explicit exit/rebuild protocol; preserving host addresses does not preserve guest validity.

Measure materialization bytes/time by service family, switching time, active stack RSS and dispatch lookup latency. Compare full-save correctness first; optimize stores only with declared observation sets. Validate offsets with compile-time assertions, r0/high-half preservation, all four accumulator slots, FPR bit round-trips, Runtime register edits, two-fiber stack-local sentinels, FP controls and suspended-call invalidation. Test guest state independently from host preserved registers. A local C++20 layout probe checked every published EE/fiber offset, size and alignment, plus the 32-byte native-exit record. The offline C11 bitcode template now checks every EE field offset, 832-byte size and 64-byte C alignment, and lowering validates its LLVM representation before typed access. The separate [EE thread increment](ee-threads.md) implements the retained assembly switch and validates nested frame/FP-control preservation; the layout probe alone is not execution evidence.

The host preservation set is checked against the [AMD64 psABI](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/low-level-sys-info.tex); [Boost.Context assembly](https://github.com/boostorg/context/blob/develop/src/asm/jump_x86_64_sysv_elf_gas.S) is an implementation reference for control-state and continuation handling. The record and allocation policies above are ReEmotion choices.

## Shared implementation header

`include/reemotion/runtime/ee_context.h` now owns the shared C/C++ layout 1 declaration and static size/alignment/offset assertions. The private Clang bitcode stub includes it. The removed BIOS machine ABI does not alter this shared context layout.
