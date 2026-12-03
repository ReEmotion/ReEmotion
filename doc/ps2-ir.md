# PS2 IR specification

Specification revision: 1.2 draft with implemented extensions below. Ordinary
modules use wire 3.0 with CRC32C image/dependency checksums and guest-installed
source descriptors. Source metadata for capture, original ELF identity or
relative binding selects wire 3.1. The reader validates these layouts; older wire
generations are rejected. Neither format is a product execution payload.
Current-memory validation and overlay version selection are implemented;
guest-copy descriptors alone do not install or activate code. Runtime BIOS HLE
is the selected application profile.

## Contracts and scope

PS2 IR is the canonical offline representation of guest instructions. Shared
semantics feed ReEmotion's interpreter and ahead-of-time host compiler; Runtime
interprets current instruction bytes rather than loading canonical IR. This
document combines the semantic specification, implemented extensions and
explicitly deferred architectural behavior. It does not claim full PS2 compatibility.

The first semantic domain was the **entire EE main executable** of
[Hello ReEmotion](../tests/homebrew/hello-reemotion/main.cpp), including linked
SDL2, gsKit, SDK and driver code. Integer, FPU, MMI, COP0 and EE COP2 macro
instructions extend that baseline. Restricted [IOP execution](iop-offline.md),
[VU0 execution](vu-execution.md) and runtime-uploaded [VU1 interpretation](vu1-execution.md)
are now implemented as separate domains. The original 112-opcode matrix remains
the historical EE inventory, not the current total or evidence for those domains.

“Must” states a required contract. “Profile” selects a versioned behavior or timing policy where instruction encoding alone is insufficient. Hardware-defined behavior is the reference, except where the selected execution profile explicitly permits an approximation; the user has approved this relaxation for floating-point arithmetic. Hardware-undefined cases have explicitly named diagnostic or deterministic policies; they must not be represented as hardware-guaranteed results.

Three independent capabilities must be recorded: **semantic definition**, **interpreter implementation**, and **native backend implementation**. A static inventory is separate from a dynamic trace and from validation. Every opcode below has a design definition. The current offline implementation lifts and verifies 384 opcode classes and supports wire 3.0. The interpreter implements 383 classes under the selected functional/numeric policies; the native backend implements 383. Separate tests exercise IR semantics and native/IR handoffs; full CPU/VU execution and hardware-conformance validation remain future work.

### Result-equivalent execution

The native compiler targets **equivalent observable results**, as confirmed by the user. It may change the execution steps, eliminate intermediate values, combine instructions and replace a proven region with an equivalent computation. Instruction-level canonical IR defines the reference semantics and supports fallback; it does not constrain the number or ordering of host instructions to match the guest sequence.

Equivalence is evaluated for the same input and admissible external events under the selected execution profile. Observation boundaries include Runtime services, device interactions, accepted interrupts, guest exception entry, fallback/dispatch, and program outputs. At such boundaries, preserve the state needed by the observer and subsequent guest execution, including relevant registers, RAM, control state and pending operations. Intermediate values that cannot be observed or affect subsequent behavior need not be computed or stored. CPU-state-observing services receive the materialized context, which must be correct at their handoff. Ordinary context-free MMIO observes its explicit device-memory parameters and ordered effects; it cannot inspect guest registers or trigger CPU callbacks/scheduling. Precise state is published on a failing access exit. A future explicit service-effects contract may narrow CPU-state observation sets.

An infinite-running homebrew has frame, input and service observations even without a final process exit. Equivalent results therefore include its continuing behavior, not only one matching screenshot. Timing need not reproduce hardware cycles; it must preserve the event, wait and timer behavior promised by the chosen profile. The user also permits approximate floating-point arithmetic. Numerical outputs and downstream decisions are evaluated under the declared numeric profile and workload acceptance criteria rather than against a requirement for hardware bit identity. Memory/device access rules, recoverable control state and completion protocols still apply.

For example, fold a sequence of constant operations into one host value, remove overwritten register assignments, or replace a BSS-clear loop with an equivalent bulk zero operation when its memory range is ordinary writable RAM and no intervening observer or possible fault can distinguish the replacement. If an event can observe a partial region, split at a recoverable boundary or provide a correct reconstruction. Device operations may be combined/reordered only when their observable effects and dependencies are proven equivalent.

BIOS/kernel functions use [Runtime HLE](hle-bios.md) in the selected application execution profile. Canonical SYSCALL retains its source encoding and architectural identity; HLE lowering handles the request through an explicit stateful Runtime contract. Original guest BIOS execution is deferred.

### Approximate floating-point execution

The initial implementation direction is host floating-point arithmetic for both EE FPU and VU operations. Reproducing PS2 arithmetic circuits, every rounding bit or identical intermediate values is not a prerequisite. The proposed profile name `host-fp-fast-v1` distinguishes this direction from hardware-conformance profiles; its numeric ID and complete parameters are not frozen or implemented. The package's semantic-profile manifest must declare the numeric policy, and both the interpreter and native backend must support it.

The user has selected **finite saturation for EE COP1 exponent 255 arithmetic inputs**: preserve the sign and replace exponent 255 with the host single-precision maximum finite magnitude. Thus input bits `0x7f800000` and `0x7fffffff` normalize to `0x7f7fffff`; `0xff800000` and `0xffffffff` normalize to `0xff7fffff`. This happens when arithmetic or a numeric comparison consumes the value. Raw register moves and memory transfers retain the original bits. This deliberately loses the EE extended finite range rather than introducing host Infinity/NaN from those input encodings; it is a numerical-profile compatibility choice, not merely a last-bit approximation. The interpreter implements the [COP1 numeric profile below](#implemented-cop1-numeric-profile); numeric registry revision 1 and native COP1 lowering are implemented, while VU-specific policy remains separate work.

| Aspect | Approximate-profile contract |
| --- | --- |
| Arithmetic | Prefer host scalar/SIMD add, subtract, multiply, divide and square root; instruction tables still define operands and destinations |
| Rounding and transformations | Declare host rounding, contraction/FMA and reassociation policy; changed low bits are allowed within the selected validation criteria |
| Exceptional values | Declare handling of exponent-zero and exponent 255 inputs, signed zero, overflow, underflow and division by zero; retain compatibility adapters where required by the workload |
| Flags and conversions | Define current/sticky flag updates and float-to-integer rounding/clamping; preserve unrelated fields and avoid undefined host conversions |
| Raw transfers | Moves, loads/stores, register reinterpretation, sign-bit operations and component masks remain bit operations on their actual inputs |
| Handoff | Save and restore the actual computed bits and pending state; fallback does not recompute earlier work or switch numeric policy silently |
| Validation | Use numeric tolerances and workload behavior; exact hardware-result comparison is an optional conformance diagnostic |

Approximation may change a comparison fed by an earlier rounded result, a converted coordinate or a floating-point-derived address. Do not require every such outcome to match the hardware trace, and do not treat arbitrary divergence as acceptable. Exercise threshold-sensitive branches, conversions, rendering and continued execution as workload tests. Accesses still pass through the normal guest address/permission/device rules, and control flow still honors captured branch decisions and recovery state.

Tests must declare absolute/relative error or ULP criteria where appropriate, plus output/behavior criteria. No universal error threshold, image tolerance or unrestricted project-wide fast-math policy has been selected. Record differences and unresolved acceptance limits explicitly; an unspecified tolerance cannot establish validation coverage. Host ISA requirements and allowed transformations are native dependencies, so the later AArch64 backend can use different host operations while meeting the same selected acceptance criteria.

## Translation and execution pipeline

```text
PS2 ELF -> lifting -> canonical PS2 IR -> lowering -> host-native code
        -> custom host ELF -> Runtime
```

The offline compiler parses executable inputs, discovers code from bounded
evidence, creates initial guest images, lifts instructions and lowers supported
regions. The product host ELF contains native code, source identity bytes and
startup images, never canonical PS2 IR. Explicit IOP IRX inputs can add independent
native definitions and original relocatable IRX bytes; arbitrary embedded data
is not automatically activated as an IOP module. Runtime loads/maps the
**custom host ELF** and installs startup bytes; only image zero initializes EE
memory. Later captured sources never overwrite guest memory merely by loading
a package.

At dispatch, Runtime selects EE native candidates by actual PC/leader, mapping
stage and admitted source length plus GxHash128, or interprets current guest
memory. Offline deduplication still compares full bytes. Code changes invalidate
stale execution; restoring known bytes permits AOT selection again. See
[EE overlays](ee-overlays.md) and [mandatory capture/relative AOT](ee-code-capture.md).
Unsupported guest opcodes, reserved encodings and malformed packages remain
distinct outcomes. Runtime neither reopens the original ELF nor invokes LLVM/JIT.

The [architecture overview](README.md), [memory layer](static-tlb.md), and [context bridge](aot-runtime-abi.md) describe their respective responsibilities. This document owns IR representation, opcode contracts, canonical execution, encoding, and validity. Backend-derived SSA or low-level IR is disposable compiler data and is not the packaged execution representation.

## Baseline executable and evidence

| Property | Baseline |
| --- | --- |
| Input artifact | `build-homebrew/hello-reemotion/hello-reemotion.elf` |
| SHA-256 | `e411f5de83906dfa0a6ec29c81fb7a4089b20093ca521b194e1e0038036fc4f8` |
| Guest format | ELF32, little-endian, R5900, ET_EXEC |
| Entry | `0x001010d0`, `__start` |
| Main load image | Guest base `0x00100000`, file offset `0x80`, file bytes `0x197b08`, memory bytes `0x1b20d0` |
| BSS | `[0x00297b80, 0x002b20d0)` |
| `.text` scan | `0x11d558` bytes; 292,182 aligned 32-bit slots |
| Inventory | 115 disassembler spellings; 112 encoding-normalized candidate classes |
| Embedded secondary programs | 20 IRX images in `.data`; separate IOP domain |

The scan uses the PS2DEV R5900 objdump with `-d -z -M no-aliases,gpr-names=numeric`, readelf section/program headers, and symbol ranges. The `-z` option includes zero-filled runs. Even this disassembler prints aliases: `dli` with primary opcode `0x0d` becomes `ORI`, `negu` with SPECIAL function `0x23` becomes `SUBU`, and `dnegu` with function `0x2f` becomes `DSUBU`. Register moves encoded as OR/ADDU retain their real opcode. `sync` and `sync.p` are separate registry variants of the same hardware instruction with different stype classes. `vmulq.xyzw` is `VMULQ` with mask `0xf`.

A zero word is a valid `SLL r0,r0,0` when fetched as code. Zero runs between functions can also be padding. They do not become reachable IR just because objdump prints SLL. Sized STT_FUNC symbols (2,835 in this build) are supporting evidence, not an authoritative partition: `_init` contains BGEZAL without a covering sized function, and handwritten startup code can lack sizes. No separately identified embedded data table was found inside the scanned `.text`; plausible data-shaped encodings cannot be ruled out by disassembly alone.

The offline lifter uses section permissions, symbols, relocations, entry/control-flow discovery and explicit data ranges together. It preserves undecided bytes in the guest image, reports classification uncertainty, and supports on-demand lifting at legal fetch positions. A missing static block does not make its guest PC illegal. The appendix catalogs all 112 candidates, including uncertain/padding cases; it does not assert that every sample is reached.

Existing Play! validation artifacts at `build-homebrew/hello-reemotion/validation/` record a displayed Hello frame, frames advancing to 95, and a sample EE PC `0x00101798` in the vsync poll. This is program-level evidence for the reference emulator. It is not a complete instruction trace, a ReEmotion execution result, or proof of all 112 classes being executed. A debugger connection pauses the reference VM during its handshake; collect future traces with this state change accounted for.

## Semantic types and machine state

All values are raw bit patterns unless an opcode requests an interpretation. `B8`, `B16`, `B32`, `B64`, `B128` mean fixed-width bits; `P32` is a guest virtual PC/address, not a host pointer. Lane zero occupies the least-significant bits. RAM and serialized guest values use little-endian byte order. Vector names x/y/z/w map to 32-bit lanes 0/1/2/3.

The EE GPR bank has 32 B128 registers. Reads of r0 return all zero; writes to r0 are discarded **after** any required faults, reads, stalls or device effects. A discarded load destination does not cancel the load. Scalar operands generally read the low 64 bits. The common write functions are:

| Rule | Destination modification |
| --- | --- |
| `W32(v)` | Sign-extend low B32 to B64; replace bits 63:0; preserve bits 127:64 |
| `Z64(v)` | Zero-extend a narrower unsigned value into B64; replace low 64; preserve upper 64 |
| `W64(v)` | Replace low B64; preserve upper 64 |
| `W128(v)` | Replace all B128 |
| `WF(v)` | Replace the complete B32 FPR |
| `WV(mask,v)` | Replace selected B32 VF lanes only; preserve all unselected lanes |

Unsigned instruction names do not imply zero-extending a word result. For example ADDIU, ADDU, MULTU word halves and DIVU word results use W32. Arithmetic wraps at the specified width unless the opcode specifies saturation or an exception. Shifts mask variable counts; signed behavior is defined by bit operations, without C++ signed overflow, out-of-range casts, negative shifts or shifts by a type's width.

The HI/LO architectural B128 registers are represented by four B64 slots: `lo0`, `hi0`, `lo1`, `hi1`. Slot 0 corresponds to bits 63:0; slot 1 to bits 127:64. Scalar MULT/DIV/MADD touch slot 0, preserving slot 1. The state also includes SA, COP0/TLB/cache state, FPR[32], FPU ACC/FCSR, VU0/VU1 register files, and all implemented pending results. FPU ACC and SA are preserved by every first-revision opcode in this inventory.

| Bank ID | Bank | Width and valid index |
| --- | --- | --- |
| `0x01` | EE GPR | B128, 0..31; operand read/write width comes from schema |
| `0x02` | EE accumulator slots | B64, 0=lo0, 1=hi0, 2=lo1, 3=hi1 |
| `0x03` | EE COP0 | B32, 0..31; implemented register descriptors govern masks/effects |
| `0x04` | EE FPR | B32, 0..31 |
| `0x05` | EE FPU special | B32, 0=ACC, 1=FCSR |
| `0x07` | EE FCR view | B32, index 0=implementation/revision,31=FCSR |
| `0x16` | VU0 COP2 CCR view | B32, indices 0..31; aliases VI/control state |
| `0x06` | EE control | Typed fields; PC, delay tuple, exception record, retired count, timing and pending token |
| `0x10` / `0x11` | VU0 / VU1 VF | B128, 0..31; VF0 is `(0,0,0,1.0)` |
| `0x12` / `0x13` | VU0 / VU1 VI | B16, 0..15; VI0 is constant zero |
| `0x14` / `0x15` | VU0 / VU1 special | Typed ACC, I, Q, P, MAC, STATUS, CLIP and pipeline resources |
| `0x20` | IOP GPR (reserved domain) | B32, 0..31 |
| `0x21` | IOP special (reserved domain) | HI, LO, COP0, load-delay and control state |

Constants in a bank cannot be bypassed through aliases or Runtime edits. Memory mappings, hardware state and device-event queues remain Runtime-owned; supported guest kernel scheduling and queues belong to Runtime HLE. State handoff materializes registers/control/pipelines, without copying all RAM. Native and interpreted execution share this state and the same memory/device services. Recovery state also retains a B64 latched indirect target and a target-kind tag when an indirect jump has not yet completed its target fetch; the B32 PC fields cannot erase invalid high target bits.

### Raw-value storage contract

In-memory register storage uses `unsigned __int128` for raw B128 values. The implementation must verify 16-byte size and enforce 16-byte register-bank alignment. This storage choice does not prescribe host register allocation or disk encoding.

Value operations follow the width and preservation rules above. For example, sign-extending `0x80000000` gives `0xffffffff80000000`; a W32 write of `0xffffffff` replaces low 64 with all ones and preserves high 64. Signed comparisons interpret two's-complement bits, and arithmetic right shifts fill from the source sign bit with a width-masked count. Implementations must avoid host-language undefined behavior.

## Module, block and instruction model

A `Module` belongs to one execution unit and one semantic profile. It owns immutable canonical records, a block directory, source spans, entry indices and dependency metadata. A `Block` is an analysis/translation grouping of instructions; it is not an execution legality boundary. A `GuestInstruction` contains one decoded guest instruction and all operands needed to execute it. One EE source word becomes one canonical record. Native lowering may remove that record's computation or combine its effects with other records when observable results remain equivalent; source/recovery metadata retains the canonical relationship.

A block ends at control transfer, a chosen scheduling boundary, unsupported-native coverage, or an analysis limit. A delayed branch's slot can reside in another block. The interpreter must be able to resume at every verified instruction record with either normal control or an already-latched delay tuple. A block containing a branch and slot must also support normal direct entry into the slot's address when that address is legally reached independently.

Canonical IR has no persistent compiler temporaries and no host register names, absolute host addresses, function pointers or native continuation pointers. All source instructions retain their guest PC and original encoding. Metadata may mark direct targets and source spans, but it cannot alter opcode semantics.

Opcode IDs are unsigned B32. Bits 31:24 reserve the domain: `0x01` EE, `0x02` IOP, `0x03` VU0 micro, `0x04` VU1 micro. IDs `0x01000001` through `0x01000070` are assigned explicitly in the original inventory appendix; the BIOS extension appends TLBWI at `0x01000071`. This initial assignment is alphabetic for readability; future IDs are append-only and **must not be regenerated by sorting**. Retired IDs are never reused. A new incompatible semantic meaning needs a new ID or semantic-profile major version. EE COP2 remains in domain 1, because it is an EE instruction operating on VU0 state.

### Operands and schemas

The semantic tables give operands in canonical order, destination first. `d,s,t` are EE GPR indices, `fd,fs,ft` are FPR indices, `vd,vs,vt` are VU0 VF indices, and `c` is a COP0 register. Implicit banks/control state are in the opcode definition rather than serialized as arbitrary writable state references.

| Operand form | Kind | Stored value / validation |
| --- | --- | --- |
| GPR/FPR/VF/COP0 reference | Reg=1 | bank, index, width, optional lane mask; value=0 |
| `si16` | SignedImm=2 | B64 two's-complement sign extension of source imm16; range -32768..32767 |
| `ui16` | UnsignedImm=3 | 0..65535, no sign extension |
| `sa` | UnsignedImm=3 | 0..31, including DSLL32/DSRA32/DSRL32; their opcode adds 32 |
| `target` | GuestTarget=4 | B32 aligned target, computed from the encoding and PC |
| `stype`, `cacheop`, `interlock` | UnsignedImm=3 | respectively 0..31, 0..31, 0..1 |
| `code20` / `code10` | UnsignedImm=3 | syscall bits 25:6 / TEQ bits 15:6, unsigned |
| `component` | Component=5 | x=0, y=1, z=2, w=3 |
| `mask` | LaneMask=6 | B4; x=8, y=4, z=2, w=1; zero mask allowed |

GPR refs have schema width 8, 16, 32, 64 or 128 even though storage is always 128. Scalar GPR refs have mask zero; FPR/COP0 refs have width 32 and mask zero. Full VF refs have width 128 and mask 15; selected VF refs repeat the explicit mask operand, with width 128. A VDIV component source ref has width 32, mask `8 >> component`, and a following Component operand. An immediate's bank/index/mask are zero and its width is its source field width (16, 5, 1, 20 or 10). Component width is 2; LaneMask width is 4; GuestTarget width is 32. This redundancy is verified rather than trusted.

Conditional writes are still destinations. `rd=0` on MULT/MULTU/MADD suppresses only the GPR result. Operand roles, state reads/writes, effects and lowering constraints are derived from the opcode schema, never accepted as unchecked package annotations. Source-word fields must reproduce every operand, including immediate extension, target and lane selection.

### Decoding and reserved bits

The decoder matches the hardware opcode/function/format, checks architecturally fixed fields, and only then constructs canonical operands. Observed common bits in an ELF are **not** decoder masks. In the appendix, the mask/value pair describes one canonical decode class; source bits outside its variable fields must satisfy that class. Implementations must check the cited manual's encoding diagram and distinguish fixed-zero bits, meaningful fields and fields explicitly ignored by hardware.

A reserved guest encoding produces ReservedInstruction, not a generic “unsupported IR” record. A valid instruction outside the registry produces a semantic-support gap until its domain is extended. `SLL r0,r0,0` remains SLL, with ordinary retirement and timing; a backend may remove its data computation, not its observable boundary/cost. Nonzero syscall/TEQ code fields are retained even if guest software ignores them. Register-selection availability is separate from encoding validity: reading an unimplemented COP0 register reports a support gap unless hardware specifies its value.

## Instruction execution and retirement

An instruction attempt is identified by `(context_id, code_epoch, unit, pc, sequence)`. Fetch, decode availability, privilege, operand readiness and memory checks happen before committing that instruction's architectural outputs. The source operands are captured before any destination change, including a destination that aliases a source. Guest faults report the original source PC and access address. A pure instruction computes in temporary state and applies its complete write set once.

The canonical control tuple is `pc`, `in_delay_slot`, `branch_pc`, `after_delay_pc`; `pc` always identifies the next **unretired** instruction. Initial normal execution has the flag false. For a completed non-branch, the successor is `pc+4` in normal mode, or the latched `after_delay_pc` in delay mode. In the latter case the flag is cleared. PC addition is guest B32 modulo arithmetic, followed by architectural fetch checks.

### Delayed control transfer

For every first-revision branch or jump:

1. Capture comparison operands/condition or indirect target from the pre-instruction state.
2. Compute the selected successor: conditional target if true, otherwise `branch_pc+8`.
3. Apply any link write, commit the branch and its cost.
4. Set `pc=branch_pc+4`, `in_delay_slot=true`, and retain `branch_pc` plus the selected `after_delay_pc`.
5. Execute and retire the slot once; then consume the latched successor.

J/JAL select `(pc+4 & 0xf0000000) | (index26 << 2)`. Relative targets are `pc+4 + (sign_extend(imm16) << 2)` computed without shifting a negative C++ integer. The immediate is represented by the validated target in canonical IR. JR/JALR retain a captured B64 target until the EE address/fetch resolver accepts it; truncating an invalid target to a convenient B32 address is forbidden. Misaligned target fetch faults occur at the architecture's target-fetch boundary after the slot, not by discarding the slot. An indirect branch stores its captured B64 target in the recovery state; after the slot, the resolver validates that target under the then-current mapping/privilege state and produces the normalized P32 or a precise fetch fault. It does not publish a target-fetch exception before executing the slot. Direct branch targets use the P32 successor directly.

JAL/JALR write sign-extended guest `pc+8` into low 64 bits of the link GPR. **BGEZAL writes r31 regardless of whether its branch is taken.** JALR reads its source before updating rd. Hardware restrictions such as JALR with `rd=rs`, BGEZAL with `rs=r31`, branch-in-delay-slot, and SYNC-in-delay-slot have a `restricted-sequence` policy: default diagnostic termination before the restricted instruction's new effects, or an explicitly versioned deterministic emulator policy. They must not silently become a fabricated hardware ReservedInstruction exception. No likely branch occurs in the original Hello inventory; the BIOS extension below adds BEQL/BNEL with explicit annulment, without retiring or charging an annulled slot as an executed instruction.

A handoff in a slot preserves the tuple; neither executor re-evaluates the old branch. Guest interrupt acceptance is handled through the explicit Runtime service/control protocol with an exact recovery tuple; it does not imply host-timer preemption at arbitrary native PCs. A synchronous slot fault leaves that instruction unretired and requests guest exception entry with EPC equal to the branch PC and Cause.BD=1. Outside a slot, EPC is the faulting PC and BD=0. Exception entry, including nested EXL/ERL rules, vectors, Cause, BadVAddr/TLB and coprocessor error fields, is performed by Runtime's EE exception controller, not by a host exception handler. Previously retired link writes and other instructions are not rolled back.

### Completion and control transfer are independent

The following generic hardware-request protocol refines the [bridge contract](aot-runtime-abi.md). It remains an unimplemented stateful draft, distinct from current context-free MMIO status codes. It also supplies the draft stateful HLE syscall service protocol under the selected execution profile. CPU-observing helpers materialize state before calls; reload occurs only for a compatible continuation. Host and guest stacks remain distinct.

| Progress | Required handling |
| --- | --- |
| NotStarted | No requested irreversible effect; instruction stays unretired; reschedule/retry or choose another executor |
| Completed | Effect and result are recorded exactly once; apply the remaining instruction writeback/PC/cost exactly once before dispatch |
| Pending | Runtime owns a persistent continuation, captured operands/results and completion identity; instruction remains unretired until completion; never issue it again |

| Action | Meaning after progress handling |
| --- | --- |
| Resume | Same context, dependencies valid, no pending operation; reload Runtime-updated state and continue at its canonical PC |
| Dispatch | Explicit executor exit to scheduling/recovery for another PC/context or invalid native dependencies; the host continuation must match the selected HLE context and recovery state |
| GuestFault | Supply precise architectural exception information; do not commit the failed instruction's normal outputs |
| Unsupported | Valid semantics/service not implemented; report the capability gap |
| HostFailure | Package, host or invariant failure; do not disguise it as a guest fault |

Requests identify unit, source instruction, exception/delay tuple, source snapshot, access kind/address/width/byte enables, timing and an operation token. Types include MemoryRead, MemoryWrite, CoprocessorCondition, Cop0Access, CacheOperation, Barrier, SyscallTrap, PipelineWait and ExceptionEntry. Results supply operation progress, typed result bits, action and state/mapping/code generation changes. Schema-derived state effects determine what is saved; the correctness baseline saves all implemented state before a call.

The origin context remains alive until its operation and retirement are resolved. Runtime can request another runnable context, but cannot commit the old instruction into that other context. Pending state lives in Runtime/context storage, never solely in an AOT stack frame. A synchronous MMIO write that starts DMA is **Completed** when the register write is accepted; the DMA transfer is a separate event. Device effects are logged with an identity so a Completed→Dispatch transition cannot replay them. GuestFault is incompatible with an instruction already marked normally Completed; devices must prevalidate faults or use their explicitly modeled bus-transfer semantics.

The executor owns normal instruction retirement and applies declared service results once. In the selected HLE execution profile, SYSCALL materializes its precise origin/delay tuple, calls the bound service export, then resumes only after completed compatible state reload or exits explicitly. Source code20 remains distinct from r3/v1. Architectural exception-vector execution is a separate capability, not silently supplied by HLE. Missing services fail explicitly.

Runtime HLE owns supported EE scheduling/callbacks. The selected retained host stack per guest thread preserves blocked Runtime calls, but changed control/code/context state cannot resume incompatible native semantics. Persistent operation identity and exactly-once effects remain required; see [HLE strategy](hle-bios.md).


### Cost, readiness and event checks

IR stores a **cost key**, not a count of host instructions. The first functional profile `functional-ee-v1` charges one base EE tick per retired EE instruction, plus explicit waits to a resource/event timestamp. A faulting attempt contributes no retired-instruction base tick; time already spent waiting remains charged. This is a deterministic prototype profile, not a cycle-accurate EE throughput claim. Profile IDs are execution-package dependencies.

The selected [EE clock](ee-clock.md) will advance virtual ticks from original
retired guest instructions and pace one NTSC/PAL vertical-refresh interval.
That accounting is not implemented yet. VU micro availability currently uses
internal steps: DIV/SQRT latency 7 and RSQRT13 leave 6/12 steps after issue;
FMAC dependencies retain latency 4. These counters are not published EE cycles.
EE macros use the separate serialized completion profile below. Future clock,
resource/event and pending-operation integration must never charge work twice.

The user selected Runtime accounting calls at block/control-flow boundaries,
including long loops, followed by a frame wait when the guest budget is exhausted
ahead of the host deadline. This supersedes the earlier no-budget-check proposal.
The native call chain resumes after the wait; no host signal takeover is needed.
Cost keys remain schema metadata, not cycle values. Timer/device observation and
interrupt delivery require virtual time and event contracts beyond wall pacing.
See [Runtime entry maintenance](aot-runtime-abi.md).

The reference interpreter accounts cost at instruction boundaries. Optimized native regions may batch accounting for publication at existing Runtime boundaries, while respecting the selected profile's service-observation requirements; removed computations do not make guest timers advance according to fewer host instructions. Executors service due pipeline/device events before an instruction reads a resource. Pending VF writes carry destination/mask, value, flags, issue/ready times and ordering; pending Q carries its result and associated STATUS flag changes. Canonical state must reproduce these across AOT/IR transitions. AOT optimizations cannot hoist a device-dependent condition over an event check or elide resource readiness.

## Opcode semantics

Each row below is a complete first-revision operand schema, read/write contract and result rule when combined with its named execution class. Unlisted registers/bits remain unchanged. All classes include source fetch faults, retirement, timing and precise control rules above. Exceptions are guest exceptions unless marked support/host errors. Instruction encodings and stable IDs appear in the coverage appendix.

| Class | Exceptions, effects and lowering requirements |
| --- | --- |
| P | Pure computation; no arithmetic overflow trap for the listed wrap operations. Explicit-width host arithmetic is allowed; preserve untouched bits and r0. |
| H | Integer accumulator/readiness operation. Serialize the specified HI/LO dependencies; guard host divide zero/overflow; never let host arithmetic trap. |
| B | Delayed control transfer. Capture pre-state, link/retire, preserve delay tuple and target-fetch faults; emit explicit host control flow. BC0/BC1 add their coprocessor usability checks. |
| M | Guest memory operation. Alignment/address/TLB refill/invalid/modified-store and bus faults follow the EE resolver. Runtime handles devices; direct RAM lowering requires the entire access to be proven safe. |
| F | COP1 usability fault, raw B32 EE arithmetic/flags; no IEEE arithmetic guest exceptions. Use shared bit-semantic helpers unless native equivalence is proven. |
| S | Architectural system operation with masks, exception rules and code/mapping dependencies. A declared hardware helper may implement it; SYSCALL uses a declared HLE adapter in the selected profile; full architectural exception routing remains a separate capability. |
| V | COP2 usability fault plus VU0 readiness/interlocks/pipeline events; common Runtime/VU semantic helpers. Preserve selected lanes, flags and pending results. |

The tables intentionally distinguish GPR access width from storage width. For memory rows, `base` reads low B64; encoded offset is si16. COP1/COP2 memory operations add F/V usability before issuing memory effects. Restricted word arithmetic operands that the hardware leaves undefined use profile `low32-word-v1`: compute from low B32 deterministically, preserving the documented W32 output shape. This is a compatibility policy, not proof of hardware behavior for malformed word operands.

### Integer and bit operations

| Opcode | Canonical operands | State read -> state written | Value rule | Class |
| --- | --- | --- | --- | --- |

| `ADDIU` | `d:64, s:32, si16` | s -> d | low 32(s) + sx16(si16) modulo 2^32; W32; no overflow trap. | P |
| `ADDU` | `d:64, s:32, t:32` | s, t -> d | low 32(s) + low 32(t) modulo 2^32; W32; no overflow trap. | P |
| `SUBU` | `d:64, s:32, t:32` | s, t -> d | low 32(s) - low 32(t) modulo 2^32; W32; no overflow trap. | P |
| `DADDIU` | `d:64, s:64, si16` | s -> d | low 64(s) + sx16(si16) modulo 2^64; W64. | P |
| `DADDU` | `d:64, s:64, t:64` | s, t -> d | low 64(s) + low 64(t) modulo 2^64; W64. | P |
| `DSUBU` | `d:64, s:64, t:64` | s, t -> d | low 64(s) - low 64(t) modulo 2^64; W64. | P |
| `AND` | `d:64, s:64, t:64` | s, t -> d | Low B64 s & t; W64. | P |
| `OR` | `d:64, s:64, t:64` | s, t -> d | Low B64 s \| t; W64. | P |
| `XOR` | `d:64, s:64, t:64` | s, t -> d | Low B64 s ^ t; W64. | P |
| `NOR` | `d:64, s:64, t:64` | s, t -> d | Low B64 ~(s \| t); W64. | P |
| `ANDI` | `d:64, s:64, ui16` | s -> d | Zero-extend ui16 to B64; s & ui16; W64. | P |
| `ORI` | `d:64, s:64, ui16` | s -> d | Zero-extend ui16 to B64; s \| ui16; W64. | P |
| `XORI` | `d:64, s:64, ui16` | s -> d | Zero-extend ui16 to B64; s ^ ui16; W64. | P |
| `LUI` | `d:64, ui16` | immediate -> d | W32(ui16 << 16); upper GPR half preserved. | P |
| `SLT` | `d:64, s:64, t:64` | s, t -> d | Signed B64 comparison s < t; W64(0 or 1). | P |
| `SLTU` | `d:64, s:64, t:64` | s, t -> d | Unsigned B64 comparison s < t; W64(0 or 1). | P |
| `SLTI` | `d:64, s:64, si16` | s -> d | Signed B64 comparison against sign-extended si16 interpreted at B64; W64(0 or 1). | P |
| `SLTIU` | `d:64, s:64, si16` | s -> d | Unsigned B64 comparison against sign-extended si16 interpreted at B64; W64(0 or 1). | P |
| `SLL` | `d:64, t:32, sa` | t -> d | B32 left logical; count sa; W32. Arithmetic shifts replicate the B32 sign bit. | P |
| `SRL` | `d:64, t:32, sa` | t -> d | B32 right logical; count sa; W32. Arithmetic shifts replicate the B32 sign bit. | P |
| `SRA` | `d:64, t:32, sa` | t -> d | B32 right arithmetic; count sa; W32. Arithmetic shifts replicate the B32 sign bit. | P |
| `SLLV` | `d:64, t:32, s:64` | t, s -> d | B32 left logical; count low 64(s) & 31; W32. Arithmetic shifts replicate the B32 sign bit. | P |
| `SRLV` | `d:64, t:32, s:64` | t, s -> d | B32 right logical; count low 64(s) & 31; W32. Arithmetic shifts replicate the B32 sign bit. | P |
| `SRAV` | `d:64, t:32, s:64` | t, s -> d | B32 right arithmetic; count low 64(s) & 31; W32. Arithmetic shifts replicate the B32 sign bit. | P |
| `DSLL` | `d:64, t:64, sa` | t -> d | B64 left logical; count sa; W64. | P |
| `DSRL` | `d:64, t:64, sa` | t -> d | B64 right logical; count sa; W64. | P |
| `DSRA` | `d:64, t:64, sa` | t -> d | B64 right arithmetic; count sa; W64. | P |
| `DSLL32` | `d:64, t:64, sa` | t -> d | B64 left logical; count sa+32; W64. | P |
| `DSRL32` | `d:64, t:64, sa` | t -> d | B64 right logical; count sa+32; W64. | P |
| `DSRA32` | `d:64, t:64, sa` | t -> d | B64 right arithmetic; count sa+32; W64. | P |
| `DSLLV` | `d:64, t:64, s:64` | t, s -> d | B64 left logical; count low 64(s) & 63; W64. | P |
| `DSRLV` | `d:64, t:64, s:64` | t, s -> d | B64 right logical; count low 64(s) & 63; W64. | P |
| `DSRAV` | `d:64, t:64, s:64` | t, s -> d | B64 right arithmetic; count low 64(s) & 63; W64. | P |
| `MOVN` | `d:64, s:64, t:64` | s, t, old d -> d (conditional) | If low 64(t) != 0, W64(s); otherwise preserve the entire d. | P |
| `MOVZ` | `d:64, s:64, t:64` | s, t, old d -> d (conditional) | If low 64(t) == 0, W64(s); otherwise preserve the entire d. | P |

### Multiplication, division and MMI

`SX32` constructs a B64 sign extension, including unsigned product halves. `A64=(low32(hi0)<<32)|low32(lo0)`. Signed word multiplication uses exact signed mathematical values but produces a modulo B64 bit pattern, without C++ signed-overflow dependence. Multiplication/addition do not alter FCSR or VU flags.

| Opcode | Canonical operands | State read -> state written | Value rule | Class |
| --- | --- | --- | --- | --- |

| `MULT` | `d:64, s:32, t:32` | s, t -> lo0, hi0, d | P=signed 32(s)*signed 32(t); lo0=SX32(P[31:0]), hi0=SX32(P[63:32]); W32(P) to d; slot 1 preserved. | H |
| `MULTU` | `d:64, s:32, t:32` | s, t -> lo0, hi0, d | P=unsigned 32(s)*unsigned 32(t); lo0=SX32(P[31:0]), hi0=SX32(P[63:32]); W32(P) to d; slot 1 preserved. | H |
| `MADD` | `d:64, s:32, t:32` | s, t, lo0, hi0 -> lo0, hi0, d | P=A64 + signed 32(s)*signed 32(t) modulo 2^64; lo0=SX32(P[31:0]), hi0=SX32(P[63:32]); W32(P) to d; slot 1 preserved. | H |
| `DIV` | `s:32, t:32` | s, t -> lo0, hi0 | Signed B32 quotient/remainder; lo0=SX32(quotient), hi0=SX32(remainder); special cases below; no GPR result. | H |
| `DIVU` | `s:32, t:32` | s, t -> lo0, hi0 | Unsigned B32 quotient/remainder; lo0=SX32(quotient), hi0=SX32(remainder); special cases below; no GPR result. | H |
| `MFHI` | `d:64` | hi0 -> d | W64(hi0); no word truncation. | H |
| `MFLO` | `d:64` | lo0 -> d | W64(lo0); no word truncation. | H |
| `MTLO` | `s:64` | s -> lo0 | Copy low B64 to lo0, preserving lo1 and both HI slots. | H |
| `PLZCW` | `d:64, s:64` | s -> d | For each low B32 lane: number of leading bits equal to its sign bit, minus one; all-zero/all-one yields 31; pack two B32 counts into low B64; W64. | P |
| `PMFHL_LW` | `d:128` | lo0, hi0, lo1, hi1 -> d | W128 with low-to-high words [lo0.low 32, hi0.low 32, lo1.low 32, hi1.low 32]; discard high 32 of each slot. | H |

DIV truncates signed quotient toward zero and gives remainder the dividend's sign. `0x80000000 / 0xffffffff` produces quotient `0x80000000` and remainder zero. DIVU treats both inputs as unsigned B32. Both have no integer divide-by-zero guest exception.

The manual leaves divisor-zero results undefined. Profile `divzero-r5900-conventional-v1` deterministically selects DIV quotient `1` for a negative dividend and `0xffffffff` otherwise, with remainder equal to the dividend; DIVU selects `0xffffffff` and the same remainder. This profile requires independent hardware/reference vectors before claiming hardware fidelity. A stricter diagnostic profile may stop on undefined arithmetic but must identify that policy explicitly. Native x86 DIV/IDIV must be guarded for zero and signed-overflow cases. Neither a host SIGFPE nor C++ undefined behavior is permitted.

### Loads, stores and merge accesses

The effective-address helper adds the encoded signed offset to the low B64 base using unsigned bit arithmetic, then applies EE virtual-address rules. It retains the original address for diagnostics. The resolver owns legal address width, translation, privilege and region checks; callers cannot indiscriminately mask invalid high bits into RAM. All loads complete address/translation/device checks even when their destination is r0.

| Opcode | Canonical operands | State read -> state written | Value rule | Class |
| --- | --- | --- | --- | --- |

| `LB` | `d:64, base:64, si16` | base, memory -> d | Read 1 byte(s); alignment 1; W32(sign-extended B8). | M |
| `LBU` | `d:64, base:64, si16` | base, memory -> d | Read 1 byte(s); alignment 1; Z64(B8). | M |
| `LH` | `d:64, base:64, si16` | base, memory -> d | Read 2 byte(s); alignment 2; W32(sign-extended B16). | M |
| `LHU` | `d:64, base:64, si16` | base, memory -> d | Read 2 byte(s); alignment 2; Z64(B16). | M |
| `LW` | `d:64, base:64, si16` | base, memory -> d | Read 4 byte(s); alignment 4; W32(B32). | M |
| `LWU` | `d:64, base:64, si16` | base, memory -> d | Read 4 byte(s); alignment 4; Z64(B32). | M |
| `LD` | `d:64, base:64, si16` | base, memory -> d | Read 8 byte(s); alignment 8; W64(B64). | M |
| `LQ` | `d:128, base:64, si16` | base, memory -> d | Read 16 byte(s); clear EA bits 3:0 before translation, no misalignment-only fault; W128(B128). | M |
| `LWL` | `d:64, base:64, si16` | base, old d, selected memory bytes -> d | 4-byte left merge, formula below; W32; no natural-alignment fault. | M |
| `LWR` | `d:64, base:64, si16` | base, old d, selected memory bytes -> d | 4-byte right merge, formula below; W32; no natural-alignment fault. | M |
| `LDL` | `d:64, base:64, si16` | base, old d, selected memory bytes -> d | 8-byte left merge, formula below; W64; no natural-alignment fault. | M |
| `LDR` | `d:64, base:64, si16` | base, old d, selected memory bytes -> d | 8-byte right merge, formula below; W64; no natural-alignment fault. | M |
| `SB` | `t:8, base:64, si16` | base, t -> selected memory | Write low B8, 1 byte(s); alignment 1; no GPR change. | M |
| `SH` | `t:16, base:64, si16` | base, t -> selected memory | Write low B16, 2 byte(s); alignment 2; no GPR change. | M |
| `SW` | `t:32, base:64, si16` | base, t -> selected memory | Write low B32, 4 byte(s); alignment 4; no GPR change. | M |
| `SD` | `t:64, base:64, si16` | base, t -> selected memory | Write low B64, 8 byte(s); alignment 8; no GPR change. | M |
| `SQ` | `t:128, base:64, si16` | base, t -> selected memory | Write low B128, 16 byte(s); clear EA bits 3:0 before translation, no misalignment-only fault. | M |
| `SWL` | `t:32, base:64, si16` | base, t -> selected memory bytes | 4-byte left store merge, formula below; preserve unselected memory; no natural-alignment fault. | M |
| `SWR` | `t:32, base:64, si16` | base, t -> selected memory bytes | 4-byte right store merge, formula below; preserve unselected memory; no natural-alignment fault. | M |
| `SDL` | `t:64, base:64, si16` | base, t -> selected memory bytes | 8-byte left store merge, formula below; preserve unselected memory; no natural-alignment fault. | M |
| `SDR` | `t:64, base:64, si16` | base, t -> selected memory bytes | 8-byte right store merge, formula below; preserve unselected memory; no natural-alignment fault. | M |
| `LWC1` | `ft:32, base:64, si16` | base, memory -> ft | Aligned 4-byte load, raw WF(B32); FCSR unchanged. | M+F |
| `SWC1` | `ft:32, base:64, si16` | base, ft -> memory | Aligned 4-byte store of raw FPR bits; FCSR unchanged. | M+F |
| `SQC2` | `vt:128, base:64, si16` | base, VU0 VF[vt], pipeline -> memory | Wait for preceding macro writes; aligned 16-byte VF store; alignment violation faults (unlike SQ); no automatic wait for a running microprogram. | M+V |
| `LQC2` | `vt:128, base:64, si16` | base, memory -> VU0 VF[vt] | Aligned16-byte raw transfer; misalignment faults, not LQ rounding. VF00 discards only the register write. No automatic microprogram wait. | M+V |

For merge operations let `N=4` for word or `N=8` for doubleword, `b=EA & ~(N-1)`, and `o=EA & (N-1)`. `mem[k]` denotes byte at `b+k`; `reg[k]` is byte k of the low N-byte register value, both little-endian:

```text
LWL/LDL: for k=0..o       result[N-1-o+k] = mem[k]
LWR/LDR: for k=o..N-1     result[k-o]     = mem[k]
SWL/SDL: for k=0..o       mem[k]         = reg[N-1-o+k]
SWR/SDR: for k=o..N-1     mem[k]         = reg[k-o]
```

Other destination bytes are preserved; word merges then apply W32 to the merged B32, while doubleword merges use W64. The old destination is a source, even when the surrounding compiler treats a pair as one unaligned load. A pair comprises two guest instructions with separate faults, effects and retirement. If the second faults, the first remains committed.

A Runtime access describes selected byte enables and transfer shape; MMIO merging must not be implemented as an invented read/modify/write. Such a read could acknowledge an interrupt or clear a register. RAM fast paths may use byte operations after proving the complete selected range accessible. Device/bus implementations must preserve the guest transfer's supported widths and byte enables, or return an explicit support gap. Crossing pages/regions cannot cause an unmodeled partial write or widen an access to unintended device bytes.

### Branches and jumps

| Opcode | Canonical operands | State read -> state written | Value rule | Class |
| --- | --- | --- | --- | --- |

| `BEQ` | `s:64, t:64, target` | s, t -> delay control | Latch low 64(s)==low 64(t); execute slot for both outcomes. | B |
| `BNE` | `s:64, t:64, target` | s, t -> delay control | Latch low 64(s)!=low 64(t); execute slot for both outcomes. | B |
| `BGEZ` | `s:64, target` | s -> delay control | Latch signed 64(s)>=0; execute slot for both outcomes. | B |
| `BGTZ` | `s:64, target` | s -> delay control | Latch signed 64(s)>0; execute slot for both outcomes. | B |
| `BLEZ` | `s:64, target` | s -> delay control | Latch signed 64(s)<=0; execute slot for both outcomes. | B |
| `BLTZ` | `s:64, target` | s -> delay control | Latch signed 64(s)<0; execute slot for both outcomes. | B |
| `BGEZAL` | `s:64, target` | s -> delay control, r31 | Latch signed 64(s)>=0; W64(sign-extended pc+8) to r31 unconditionally; execute slot for both outcomes. | B |
| `BC0F` | `target` | Runtime DMA completion signal -> delay control | Check COP0 usability, sample !CPCOND0 once before slot; both outcomes execute slot. | B+S |
| `BC0T` | `target` | Runtime DMA completion signal -> delay control | Check COP0 usability, sample CPCOND0 once before slot; both outcomes execute slot. | B+S |
| `BC1F` | `target` | FCSR.C -> delay control | Check COP1 usability, sample !FCSR.C once before slot; both outcomes execute slot. | B+F |
| `BC1T` | `target` | FCSR.C -> delay control | Check COP1 usability, sample FCSR.C once before slot; both outcomes execute slot. | B+F |
| `J` | `target` | PC, source target -> delay control | Latch target before slot; execute slot, then fetch target. | B |
| `JAL` | `target` | PC, source target -> delay control, r31 | Latch target before slot; write W64(sign-extended pc+8) link; execute slot, then fetch target. | B |
| `JR` | `s:64` | s -> delay control | Latch target before slot; execute slot, then fetch target. | B |
| `JALR` | `d:64, s:64` | s -> delay control, d | Latch target before slot; write W64(sign-extended pc+8) link; execute slot, then fetch target. | B |

CPCOND0 is the EE's external DMA transfer-termination condition. Runtime's DMAC model derives it from the current controller state at the guest observation time. It is not a constant, a generic COP0 register bit, or a condition inferred by scanning host memory. BC0 samples an external device condition through its declared Runtime observation interface, which maintains the relevant device events; this is not a generic loop-budget check. BC1 conditions read bit 23 of FCSR after earlier FPU writes are visible.

### COP0, barriers, cache and traps

| Opcode | Canonical operands | State read -> state written | Value rule | Class |
| --- | --- | --- | --- | --- |

| `MFC0` | `d:64, c:32` | COP0 descriptor state -> d | Check COP0 usability; read descriptor-defined B32; W32; preserve upper GPR half. | S |
| `TLBWI` | `none` | COP0 Index/PageMask/EntryHi/EntryLo0/EntryLo1 -> indexed TLB entry | Check COP0 usability; write selected entry with masked VPN/PFN and combined G bit; apply architectural translation visibility. Fixed-memory execution does not implement this operation. | S |
| `MTC0` | `t:32, c:32` | t, old COP0 -> COP0/mapping state | Check COP0 usability; masked low-B32 write via descriptor; obey readiness, translation/cache/interrupt consequences. | S |
| `DI` | `none` | Status -> Status.EIE, interrupt eligibility | If EDI or EXL or ERL or KSU==0, set EIE=0; otherwise NOP; do not change IE; no COP0-usability exception for this operation. | S |
| `EI` | `none` | Status -> Status.EIE, interrupt eligibility | If EDI or EXL or ERL or KSU==0, set EIE=1; otherwise NOP; do not change IE; no COP0-usability exception for this operation. | S |
| `CACHE` | `cacheop, base:64, si16` | base, COP0 tag/cache state -> cache/TagLo/code visibility | Check COP0 usability; dispatch specified cache operation; translation faults per suboperation; masks/effects below. | S |
| `SYNC_L` | `stype` | preceding memory/write buffers -> ordered completion | Require stype bit 4=0; wait for preceding loads/stores and drain accelerated/writeback buffers; no guest exception; restricted in a slot. | S |
| `SYNC_P` | `stype` | eligible preceding pipeline operations -> ordered completion | Require stype bit 4=1; exclude multiply, divide, multicycle COP1/COP2 and pending load waits; restricted in a slot. | S |
| `SYSCALL` | `code20` | code20, guest/control state -> architectural exception | Canonical architectural Syscall trap; selected HLE profile uses an explicit service/completion adapter rather than BIOS vector execution. No fallthrough before completion. Source code20 is distinct from the guest selector in r3. | S |
| `TEQ` | `s:64, t:64, code10` | s, t -> exception state if equal | If low 64(s)==low 64(t), Trap exception without normal retirement; otherwise retire normally; code 10 retained for diagnostics. | S |

COP0 usability is true in effective kernel mode or when Status.CU0=1. COP1/COP2 require their respective CU bits. Effective kernel mode includes EXL/ERL. EI/DI follow their own predicate above. They affect interrupt eligibility, with delivery through the next permitted Runtime service/control boundary under the selected profile, rather than through a host process interrupt mask.

The current ELF accesses COP0 registers 12 (Status), 28 (TagLo) and writes 6 (Wired). Each descriptor has a read mask, write mask, readiness rule and service callback. For this initial contract: Status exposes CU[31:28], DEV[23], BEV[22], CH[18], EDI[17], EIE[16], IM[15,11:10], BEM[12], KSU[4:3], ERL[2], EXL[1], IE[0]; reserved bits are read as zero and cannot acquire writable state under the selected register profile. A Status write recalculates privileges, interrupt eligibility and fast-path assumptions. Wired keeps bits 5:0, zeros the rest and resets Random to 47; values greater than 47 invoke the hardware-undefined policy. TagLo retains B32 data/tag bits as set by the specific cache operation. Additional COP0 registers require their own descriptor and masks; “copy an arbitrary array cell” is insufficient.

CACHE keeps the full five-bit suboperation. Supported hardware suboperations and their required service effects are:

| cacheop | Operation | Required state/effect |
| --- | --- | --- |
| 0x00 | IXLTG | Indexed I-cache tag -> TagLo |
| 0x01 | IXLDT | Indexed I-cache data -> TagLo; steering/BHT metadata -> TagHi |
| 0x02 | BXLBT | Indexed BTAC fetch/tag -> TagLo; target -> TagHi |
| 0x04 | IXSTG | TagLo -> indexed I-cache tag; possible instruction visibility change |
| 0x05 | IXSDT | TagLo data and TagHi steering/BHT -> indexed I-cache; code visibility change |
| 0x06 | BXSBT | TagLo fetch/tag and TagHi target -> indexed BTAC entry |
| 0x07 | IXIN | Invalidate indexed I-cache entry |
| 0x0a | BHINBT | Invalidate matching BTAC entry |
| 0x0b | IHIN | Invalidate matching I-cache entry |
| 0x0c | BFH | Flush BTAC |
| 0x0e | IFL | Fill I-cache line from translated storage |
| 0x10 | DXLTG | Indexed D-cache tag -> TagLo; present in Hello |
| 0x11 | DXLDT | Indexed D-cache data -> TagLo |
| 0x12 | DXSTG | TagLo -> indexed D-cache tag |
| 0x13 | DXSDT | TagLo -> indexed D-cache data |
| 0x14 | DXWBIN | Write dirty indexed D-cache line back, invalidate; present in Hello |
| 0x16 | DXIN | Invalidate indexed D-cache entry |
| 0x18 | DHWBIN | Write dirty matching D-cache line back, invalidate; present in Hello |
| 0x1a | DHIN | Invalidate matching D-cache entry |
| 0x1c | DHWOIN | Write dirty matching D-cache line back without invalidation |

Index/tag formats, cache hit Status.CH updates, required SYNC sequences and address faults are the operation-specific rules in the cited EE manual, not generic host cache operations. The Hello suboperations are DXLTG (read TagLo), DXWBIN and DHWBIN (writeback/invalidation). Their semantic-support capability must be separate from the generic CACHE decoder. A functional coherent-memory profile may simplify cache residency, but must name the simplification, give consistent observable TagLo/CH results, and cannot claim exact cache compatibility. Unknown/reserved cacheop values require a documented decode/undefined policy, not an automatic successful NOP.

## EE FPU semantics

FPRs are B32 storage. The following describes hardware-reference EE numeric behavior; the approximate profile above may replace arithmetic details according to its declared policy. Exponent-zero inputs are treated as signed zero; no denormal arithmetic is introduced. Exponents 1..255 describe finite values, so guest `0x7f800000` is not host infinity and guest `0x7fc00000` is not host NaN. The largest magnitude bit patterns are `0x7fffffff` and `0xffffffff`. Overflow saturates; underflow produces signed zero. EE rounding is toward zero, and the core lacks IEEE guard/round/sticky arithmetic behavior. Even host arithmetic configured to truncate cannot be assumed bit-identical.

The hardware-reference profile `ee-fpu-v1` defines raw-bit arithmetic results and FCSR deltas. Exact hardware execution, if later offered, needs independently sourced conformance vectors for documented least-bit differences and underspecified circuit behavior. It is not required for the initial approximate implementation. The tables below retain the architectural operation, state footprint and reference flag rules; approximate arithmetic is interpreted through the selected profile rather than by requiring identical result bits. Play! supplies behavior comparison, not a hardware last-bit oracle.

FCSR bits: C=23, I=17, D=16, O=15, U=14, SI=6, SD=5, SO=4, SU=3. Cause bits specified by an operation are overwritten; sticky bits are ORed with newly raised conditions, never cleared merely because the current operation succeeds. Other bits remain unchanged. The EE rounding field is fixed to toward-zero under its control-register rules. No listed FPU arithmetic operation raises an IEEE floating-point arithmetic guest exception; COP1 unusable remains possible.

| Opcode | Canonical operands | State read -> state written | Value rule | Class |
| --- | --- | --- | --- | --- |

| `ADD_S` | `fd:32, fs:32, ft:32` | fs, ft, FCSR -> fd, FCSR | EE fs + ft, WF; set current O/U for overflow/underflow and OR SO/SU; I/D/C unchanged. | F |
| `SUB_S` | `fd:32, fs:32, ft:32` | fs, ft, FCSR -> fd, FCSR | EE fs - ft, WF; set current O/U for overflow/underflow and OR SO/SU; I/D/C unchanged. | F |
| `MUL_S` | `fd:32, fs:32, ft:32` | fs, ft, FCSR -> fd, FCSR | EE fs * ft, WF; set current O/U for overflow/underflow and OR SO/SU; I/D/C unchanged. | F |
| `DIV_S` | `fd:32, fs:32, ft:32` | fs, ft, FCSR -> fd, FCSR | EE division fs/ft; signed max for zero divisor; overwrite I/D and OR SI/SD; O/U/C unchanged; overflow clamp/underflow signed zero. | F |
| `SQRT_S` | `fd:32, ft:32` | ft, FCSR -> fd, FCSR | EE sqrt(abs(ft)); negative nonzero sets I/SI, clear current D; preserve signed zero; overflow clamp/underflow signed zero; O/U/C unchanged. Encoded source is ft. | F |
| `ABS_S` | `fd:32, fs:32` | fs, FCSR -> fd, FCSR | WF; Clear input sign bit; overwrite O=U=0; sticky flags unchanged. | F |
| `NEG_S` | `fd:32, fs:32` | fs, FCSR -> fd, FCSR | WF; Toggle input sign bit; overwrite O=U=0; sticky flags unchanged. | F |
| `MOV_S` | `fd:32, fs:32` | fs -> fd | WF; Copy raw B32; FCSR entirely unchanged. | F |
| `C_EQ_S` | `fs:32, ft:32` | fs, ft -> FCSR.C | EE numeric comparison fs == ft; signed zeros compare equal; only C changes; no host NaN/unordered rules. | F |
| `C_LT_S` | `fs:32, ft:32` | fs, ft -> FCSR.C | EE numeric comparison fs < ft; signed zeros compare equal; only C changes; no host NaN/unordered rules. | F |
| `C_LE_S` | `fs:32, ft:32` | fs, ft -> FCSR.C | EE numeric comparison fs <= ft; signed zeros compare equal; only C changes; no host NaN/unordered rules. | F |
| `CVT_S_W` | `fd:32, fs:32` | raw fs -> fd | Interpret fs as signed B32 integer; convert with EE toward-zero rounding; WF; FCSR unchanged. | F |
| `CVT_W_S` | `fd:32, fs:32` | fs -> fd | Truncate EE number toward zero to signed B32; exponent >0x9d clamps to 0x7fffffff / 0x80000000 by sign; WF integer bits; FCSR unchanged. | F |
| `MFC1` | `d:64, fs:32` | raw fs -> d | W32(FPR[fs]); bit transfer without numeric conversion; FCSR unchanged. | F |
| `MTC1` | `t:32, fs:32` | low 32(t) -> fs | Copy raw B32; no conversion; FCSR unchanged. | F |
| `C_F_S` | `fs:32, ft:32` | no numeric input -> FCSR.C | Clear C unconditionally; other flags unchanged. | F |
| `ADDA_S/SUBA_S/MULA_S` | `fs:32, ft:32` | fs, ft, FCSR -> ACC, FCSR | Add/subtract/multiply into implicit ACC; O/U causes overwritten and SO/SU accumulated. | F |
| `MADD_S/MSUB_S` | `fd:32, fs:32, ft:32` | fs, ft, ACC, FCSR -> fd, FCSR | ACC plus/minus fs*ft; ACC is read and preserved. Numeric profile defines intermediate rounding/clamp and flag adaptation. | F |
| `MADDA_S/MSUBA_S` | `fs:32, ft:32` | fs, ft, ACC, FCSR -> ACC, FCSR | ACC plus/minus fs*ft into ACC. | F |
| `RSQRT_S` | `fd:32, fs:32, ft:32` | fs, ft, FCSR -> fd, FCSR | fs/sqrt(abs(ft)); overwrite I/D and accumulate SI/SD; negative nonzero ft raises I, zero ft raises D; O/U/C preserved. | F |
| `MAX_S/MIN_S` | `fd:32, fs:32, ft:32` | raw fs, ft, FCSR -> fd, FCSR | Select raw operand by EE finite-bit ordering, including exponent 0/255; clear current O/U, preserve sticky flags. | F |
| `CFC1` | `d:64, fcr:32` | FCR0 or 31 -> d | Sign-extend readable B32 into GPR low 64, preserve high 64; fixed/reserved register bits follow the control profile. | F |
| `CTC1` | `t:32, fcr31:32` | low 32(t) -> FCSR flags | Update only writable C/I/D/O/U/SI/SD/SO/SU; fixed bits do not change guest rounding. | F |
| `BC1F/BC1T/BC1FL/BC1TL` | `target:32` | FCSR.C -> delayed control | Capture C before slot execution; F tests false, T tests true; L annuls an untaken slot. No FPR/ACC write. | B+F |

DIV.S zero tests use the EE numeric interpretation (including exponent-zero operands). For nonzero/zero, sign is the operand-sign XOR, result is signed maximum, D=1 and I=0; for zero/zero result is signed maximum, I=1 and D=0. Successful division clears current I and D while preserving their sticky flags. SQRT.S uses ft (bits 20:16), clears D, sets I for a negative nonzero operand and ORs SI; negative zero remains negative zero. ABS.S/NEG.S are raw sign operations with O/U clearing, whereas MOV.S has no flag change. This distinction must survive optimization.

A shared helper returns `{B32 result, cause_mask, cause_value, sticky_set}` so preservation is explicit. Native code must preserve the host FP environment across Runtime calls and may never borrow host exception flags as FCSR. The approximate backend may use host arithmetic directly where its profile permits, with explicit adaptations for incompatible special values and conversions. Validate numerical error and flag/conversion behavior independently. Hardware bit-result proofs apply only to an exact-conformance claim; approximation does not relax the host-call ABI.

### Implemented COP1 numeric profile

`ee-cop1-host-saturating-v1` is the default policy shared by the interpreter and native backend. `reemotion_cop1` exposes context-free `evaluate_cop1(opcode, fs_bits, ft_bits, acc_bits, precision)` returning the result and explicit FCSR delta. Both execution paths commit the delta and destination after evaluation. The private C numeric core in `src/aot/stub/cop1_numeric.h` is compiled into template bitcode and reused by the interpreter adapter. Numeric registry revision 1 resolves the three semantic-profile IDs below; this is an explicit execution contract, distinct from arbitrary local inspection bindings.

| Concern | Profile rule |
| --- | --- |
| Arithmetic input | Exponent0 becomes signed zero; exponent 255 becomes signed host maximum finite; ordinary normalized encodings retain their value. ACC inputs follow the same rule. Numeric compares use these normalized operands. |
| Arithmetic | Host IEEE binary32 with toward-zero rounding. ADD/SUB/MUL/DIV and roots use host operations; no EE guard-bit/circuit emulation is claimed. |
| Output | Overflow saturates to signed `0x7f7fffff`; nonzero magnitude below the minimum normal becomes signed zero. Double-width host classification detects underflow even if host FTZ flushes the binary32 result. |
| Multiply-add | Separate binary32 multiply and add/subtract, with no FMA contraction or reassociation. Clamp/flush the product before consuming it with ACC; O/U and sticky conditions combine the two steps. This is the selected approximation, not the hardware ACC-overflow circuit. |
| Division/roots | Guard zero divisors before host division; DIV zero/zero sets I, other zero-divisor cases set D. SQRT returns sqrt(abs(ft)), preserving signed zero and marking negative nonzero inputs invalid. RSQRT uses a rounded binary32 root followed by division; a zero ft returns maximum with ft's sign and raises D. |
| Raw sign/selection | MOV copies bits; ABS clears and NEG toggles the sign. MIN/MAX order raw finite encodings, including exponent 0/255, without input saturation; -0 orders below +0. These are bit-preserving selection operations. |
| Conversion | CVT.S.W reads signed integer bits and converts toward zero. CVT.W.S truncates normalized numeric input and clamps to signed 32 bounds before any host integer cast. No conversion flags are invented. |
| Flags | Apply only the operation's cause mask, OR sticky flags, preserve other flags. O/U classification follows this profile's finite range; flags are not host exception bits and do not establish hardware circuit fidelity. |
| Host environment | Strict Clang FP compilation; save the calling thread's environment, mask exceptions and establish toward-zero rounding for numeric evaluation, then restore rounding/masks/accrued flags before returning or invoking Runtime. |

FPR0 is ordinary writable storage. Read all explicit FPR inputs and ACC before destination writes, including overlapping fd/fs/ft. CFC1 FCR31 reads `(stored_flags & 0x0083c078) | 0x01000001`; CTC1 stores only the writable mask. The context's mutable FCSR field need not duplicate hardwired bit 24/RM bits. FCR0 reads selected synthetic `0x2e00`: EE implementation0x2e and revision 0 are this deterministic execution profile's choices, not an observation about arbitrary PS2 hardware.

All COP1 classes require a materialized FPR/control/ACC bank and explicitly enabled COP1 access before effects. Disabled access requests CoprocessorUnusable; unbound access is Unsupported. Branches use the shared captured-slot protocol and do not re-test C when recovering a slot. New arithmetic does not enable COP1 implicitly in the serial startup owner.

Tests use independent ordinary/special-value vectors, saturation/flush/conversion boundaries, cause/sticky preservation, fd overlap, FPR0, all branch variants and captured-slot recovery. Ordinary DIV7/3 and SQRT2 vectors use absolute bounds 5e-7 and 3e-7 respectively; these are fixture-specific tolerances, not workload-wide error guarantees. PS2DEV assembly checks encodings, and canonical text/wire tests check representation. Native packages exercise all 34 COP1 classes, selected profiles, host-environment restoration and AOT/IR/AOT recovery. No hardware/Play! execution or full EE floating-point conformance is claimed. The reference index records the inspected PCSX2/Play! paths and their limits.

### Configurable COP1 precision

COP1 supports offline per-application precision selection, independently of LLVM optimization level. O3 preserves the selected policy. Numeric registry revision 1 has these implemented descriptors:

| Preset / semantic ID | Versioned descriptor | Numeric policy |
| --- | --- | --- |
| `compatible` (default), 1 | `ee-cop1-host-saturating-v1` | The policy above: toward-zero binary32, saturation/flush, separate multiply/add and explicit FCSR deltas. |
| `fast`, 2 | `ee-cop1-host-nearest-v1` | Same normalization/flags/steps, but ordinary arithmetic, roots and CVT.S.W use nearest rounding. No reciprocal approximation, contraction or reassociation is enabled. |
| `accurate`, 3 | `ee-cop1-guard-truncating-v1` | Compatible policy except ADD/SUB, including the ACC addition/subtraction, align with one guard bit and discard lower bits before a truncating result. This is a limited EE-style correction, not complete hardware fidelity. |

All three descriptors retain exponent-zero signed-zero inputs, exponent 255 signed-maximum inputs, finite output saturation/flush, bounded truncating CVT.W.S and separate rounded/clamped multiply/add steps. `accurate` still sacrifices the EE extended finite range and does not model all multiplier/ACC/division circuits. For example, `1 - 2^-25` yields `0x3f7fffff` in compatible and `0x3f800000` in fast/accurate; `1 + 3*2^-25` yields 1 in compatible/accurate and the next binary32 value in fast. These distinguish the descriptors without implying general game error bounds.

All presets preserve raw register/memory transfers, destination/component selection, bounded conversions, explicit FCSR ownership, CPU-state handoff and device effects. A relaxed arithmetic result does not permit dropping flags or speculating a memory/Runtime operation. No blanket LLVM `fast` flag is selected. Contraction must not cross an observable intermediate result or FCSR dependency; where such a dependency exists, retain the two operations or explicitly compute the required flag effects.

`reemotion-lower --fp-profile compatible|fast|accurate` selects the offline descriptor. Without an override, lowering resolves the module's semantic binding. An override binds the generated guest initialization descriptor and native code together; it never changes the standalone source module or original bytes. Package interpretation uses the same numeric binding as native execution. Unknown descriptors are rejected, without an automatic downgrade or independently mutable Runtime precision setting.

COP1 objects carry an 32-byte `.reemotion.abi` marker with semantic ID and numeric registry revision 1. The linker emits container 3.25 and the loader validates agreement with the guest initialization descriptor before publishing an entry. Manifest offset 124 records numeric registry revision 1 for every package, including the default non-COP1 profile; offset 144 retains the semantic ID. Earlier container revisions are rejected. Wire 3.0 is unchanged; explicit ProfileBindings resolve the registry ID during independent IR loading. [Host ELF](host-elf.md) owns the byte-level extension. Profile identity participates in native artifact/cache identity.

Changing an application's profile requires rebuilding its native package; a Runtime toggle cannot alter already compiled rounding/contraction. A game override must select a declared profile explicitly, without guessing from a title or silently rewriting its arithmetic. Future VU arithmetic has a separate descriptor because its normalization, pipelines and flags differ from COP1.

Acceptance is per profile: independent edge-case/flag/conversion tests; native/interpreter comparisons at observation boundaries; host FP environment restoration; descriptor round trips and mismatch rejection; and application-specific numerical/workload checks. Approximate profiles use declared error bounds, whereas hardware-exact claims require hardware evidence for the covered operations. Existing DIV/SQRT fixture tolerances do not establish a general game compatibility threshold. Measure performance separately from these correctness checks.

## EE COP2 macro semantics

These are EE instructions acting on VU0, not VU microinstruction records. COP2 usability precedes effects. VF0 reads `(0,0,0,0x3f800000)` and ignores writes; ignored writes do not erase pipeline/time/flag effects. VU arithmetic and MAC/STATUS semantics use VU-specific rules, distinct from COP1's FCSR rules. The approximate profile applies to VU arithmetic as well; it does not change lane selection, state ownership or pending-result publication.

MAC is a B16 flag set: Z occupies bits 3:0, S 7:4, U 11:8 and O 15:12, with x/y/z/w in descending bit order in each group. STATUS is B12: Z/S/U/O/I/D occupy bits 0/1/2/3/4/5; sticky ZS/SS/US/OS/IS/DS occupy bits 6/7/8/9/10/11. For selected MULq lanes, Z reflects a zero result, S the VU-defined negative-result predicate (including the specified clamped-result rules), U underflow and O overflow under the VU profile. Selected lanes replace their MAC fields; MAC fields for inactive lanes are cleared to zero, while their VF destination lanes remain unchanged. The operation's selected-lane conditions are OR-reduced into current STATUS Z/S/U/O, and sticky counterparts accumulate them; D/I and their sticky fields remain unchanged. With a zero destination mask, no VF lane is written, all MAC lane fields are cleared, current STATUS Z/S/U/O consequently clear, and sticky fields retain their prior accumulated values. This is not the flag-preserving behavior of a VU NOP. DIV updates D/I and sticky DS/IS without changing MAC. Bits outside these defined flag fields have no writable state in this profile. Flag deltas are queued with their operation's result and applied in pipeline order.

| Opcode | Canonical operands | State read -> state written | Value rule | Class |
| --- | --- | --- | --- | --- |

| `QMTC2` | `t:128, vd:128, interlock` | GPR[t], macro/micro readiness -> VF[vd] | Copy all B128; wait for preceding conflicting macro results; interlock=1 additionally waits for microprogram completion, interlock=0 does not. | V |
| `VDIV` | `vs.component:32, component_s, vt.component:32, component_t` | VF selected components, DIV resource -> pending Q/status | Issue VU division; latch sources; reserve DIV resource; publish Q and D/I plus sticky DS/IS at ready time; no VF write. | V |
| `VWAITQ` | `none` | pending Q, clock -> visible Q/STATUS, clock | Wait until previously issued DIV/SQRT/RSQRT result is visible; no pending result means no extra wait; no host spin loop. | V |
| `VMULQ` | `vd:128, vs:128, CCR22:32, mask` | VF[vs] selected lanes, visible Q, flags -> pending VF[vd]/MAC/STATUS | Per selected lane VU product vs[lane]*Q; preserve unselected lanes; Q has no automatic data dependency wait; publish flags/result on pipeline schedule. | V |

The table describes the hardware pending-result model. Micro DIV/SQRT/RSQRT
queue Q, WAITQ publishes it and upper Q consumers can observe the old result.
The implemented synchronous EE macro profile instead publishes each producer's
Q and D/I before returning, matching eager macro publication in both reference
emulators. An EE WAITQ still drains a legal existing pending result. This profile
does not model hardware macro latency; removing WAITQ from hardware code can
change observations. The Hello sequence's second VDIV uses VF0.x as numerator.

The VU hardware-reference helper handles exponent-zero flush, exponent-255 finite values, sign/zero/overflow/underflow and operation-specific arithmetic approximation as defined by the VU manual. The initial host profile may use native arithmetic with its declared special-value and flag policy, without matching every hardware result bit. For VDIV: nonzero/zero raises D/DS, zero/zero raises I/IS, yields signed maximum; overwrite current D/I and preserve their sticky counterparts. VMULQ updates selected-lane MAC O/U/S/Z and corresponding STATUS aggregate/sticky fields per VU rules, clearing inactive-lane MAC fields and preserving unrelated D/I/CLIP state. VF0 destination writes remain discarded; result/status scheduling still occurs. Register hazards wait for the relevant pending write to become visible, not for every unrelated pipeline operation.

Implemented micro readiness follows the 7/13 FDIV and 4 FMAC step policy in
[VU execution](vu-execution.md); pending Q/flags live in StateV7. A macro/micro
ownership change is serialized and must honor outstanding effects. SQC2 checks
16-byte alignment; encoded QMTC2 interlock 0/1 remains preserved, while the current
synchronous owner does not implement asynchronous interlocks or EE cycle timing.

## Lowering and interpreter contract

The interpreter dispatches on verified opcode ID and decoded operands. It uses canonical context, arithmetic helpers, Runtime services and retirement, without decoding the raw word during ordinary execution. The raw word is used for verification/diagnostics and validity. An interpreter capability includes numeric profile and relevant operand/suboperation support, not just an opcode name.

Native lowering accepts the same verified records and target description. It emits host code, relocations, normal/delay entry mappings, source dependencies and recovery maps. A missing native implementation creates a clean dispatch boundary before that guest instruction; valid IR remains executable. The confirmed first backend lowers through [LLVM IR](llvm-aot-backend.md), choosing scalar i128, fixed vectors or pairs according to the guest operation. Packed lanes use explicit lane semantics, and target legalization determines native SIMD use. No choice changes the canonical write-preservation rules.

Every possible guest fault, observable service/event boundary and supported exit must reconstruct the required architectural state, including preserved bits, delay control, relevant clocks and pipelines. A native region can use different intermediate computations and need not materialize context or offer a native exit at every canonical instruction. An interior fallback/debug boundary requires reconstruction or a controlled reference-mode replay from before any unreplayable effect; it cannot resume from an invented intermediate guest state. Initial code generation materializes full state at each bridge; later optimization can reduce saves with explicit service contracts and reconstruction. A partly completed irreversible operation is never replayed.

Optimizations preserve observable exceptions, memory/device dependencies, required pending results and the selected profile's timing behavior. They may fold constants, eliminate dead assignments, reorder independent computations, fuse instructions and replace proven regions with equivalent helpers. Two unaligned accesses may be combined when successful results and any possible fault/partial-commit observations are preserved or the distinguishing cases are proven impossible. A load to r0 may disappear only when both faults and observable read effects are excluded. Moving a consumer across a Q wait or replacing a polling loop requires proving the observed value/event behavior equivalent. Guest branch conditions and targets use the values captured by execution under the selected numeric profile, even if host control flow is transformed; an approximate arithmetic result may differ from the hardware-reference value. Irreversible device operations cannot be speculated or replayed without an explicit equivalent-effects contract.

The initial ABI uses Linux x86_64 System V for host calls; AArch64 follows later. The bridge saves guest state before caller-clobbered native values are lost, preserves host callee-saved registers, maintains stack alignment and restores host FP state. ABI details remain in the bridge document; the wire IR has no dependence on that ABI.

## IR disk encoding

The following proposed wire format is explicit and independent of C++ object layout. All integers are little-endian. Offsets are unsigned byte offsets relative to the module's first byte, except named image offsets. Tables/records start on 8-byte boundaries, and all reserved bytes and padding are zero. Load with checked byte reads; do not `reinterpret_cast` packed bytes into C++ objects. Wire version is separate from semantic and timing profile versions.

### Module header: 144 bytes

| Offset | Field | Type / constraint |
| --- | --- | --- |
| 0 | magic | 8 bytes: `52 45 50 53 32 49 52 00` (`REPS2IR\0`) |
| 8 | wire_major | u16, 3 |
| 10 | wire_minor | u16, 0 without identity/provenance;1 with these fields |
| 12 | header_bytes | u32, 144 |
| 16 | module_bytes | u64, exact module extent |
| 24 | module_id | u32, unique nonzero package module ID |
| 28 | unit | u8: 1=EE, 2=IOP, 3=VU0 micro, 4=VU1 micro |
| 29 | address_bits | u8, 32 for EE |
| 30 | source_bits | u16, 32 for EE; reserved micro schema uses 64 |
| 32 | semantic_profile_id | u32, compatible policy binding resolves its version/parameters |
| 36 | timing_profile_id | u32, compatible policy binding resolves its version/parameters |
| 40 | required_features | u64, semantic domains required by this module |
| 48 | block_count | u32 |
| 52 | instruction_count | u32 |
| 56 | blocks_offset | u64 |
| 64 | instructions_offset | u64 |
| 72 | source_spans_offset | u64 |
| 80 | source_span_count | u32 |
| 84 | source_metadata_flags | u32: wire 3.0 zero;3.1 bit 0 runtime capture, bit 1 original ELF ID, bit 2 relative captured source; other bits zero |
| 88 | source_image_id | u64, nonzero ID of this module's owned image |
| 96 | entry_pc | u32; zero when no entry |
| 100 | entry_flags | u32; bit 0=has_entry, other bits zero |
| 104 | regions_offset | u64, 144 in canonical encoding |
| 112 | region_count | u32 |
| 116 | region_record_bytes | u32, 40 |
| 120 | image_bytes_offset | u64, module-relative payload offset |
| 128 | image_byte_count | u64, initialized bytes only |
| 136 | image_crc32c | u32, CRC32C of the complete initialized payload |
| 140 | original_elf_hash_offset | u32: zero when absent; otherwise image end |

Wire 3.1 requires nonzero source metadata flags. When bit 1 is set, a 16-byte
GxHash128 of the complete original ELF follows initialized image bytes (u64
low/high), before alignment padding. Bit0 marks runtime-captured source, whose
unknown thread/callback parameters remain Runtime-checked without inferred
roots. Neither field changes instruction semantics or source CRC32C. Wire 3.0
inputs retain zero fields 84/140 and no identity trailer. Relative source
requires runtime-capture provenance and one complete owned extent at canonical
zero. Only an additional image can lower relatively; startup keeps its ordinary
mapping/installation contract. Guest PC-dependent execution uses a runtime base,
while guest immediate operands retain their original meanings.

Feature bits 0..4 denote EE scalar, FPU, MMI, COP0 and COP2 macro semantics. Bit5 (`0x20`) denotes guest-installed source descriptors; bits 6..63 remain reserved. This is a required source-activation capability, not an ignorable metadata hint. Interpreter/native capabilities are not encoded by setting these bits: they describe the module's semantic requirements. A package manifest assigns unique profile IDs to exact named revisions, including word/divzero/cache policies; unknown or incompatible profiles reject execution.

### Owned image regions: 40 bytes per region

A complete module carries all guest initialization bytes and their memory descriptions, including original code, constants, strings and writable data. It can be parsed, verified and lowered after the original ELF is deleted. BSS and padding that must start zero are represented by lengths rather than expanded payloads. The module carries an entry address; it does not invent GP/SP values or supply implemented Runtime/device capabilities.

| Offset | Field | Type / constraint |
| --- | --- | --- |
| 0 | guest_start | u32, guest virtual start |
| 4 | memory_size | u32, nonzero total initialized plus zero-fill extent |
| 8 | initialized_bytes | u32, at most memory_size |
| 12 | flags | u32, ELF PF_X=1, PF_W=2, PF_R=4; other bits zero |
| 16 | image_offset | u64, relative to this module's initialized byte array |
| 24 | alignment | u32, nonzero power of two; ELF alignment 0/1 normalizes to 1 |
| 28 | physical_address | u32, retained ELF metadata; not an alternate Runtime mapping |
| 32 | installation | u32, 0 startup, 1 guest_copy |
| 36 | copy_source | u32, zero for startup; guest virtual source of a guest_copy |

Records partition the initialized image in their listed order, without gaps, overlaps or unowned payload bytes. A zero-initialized-only region has initialized_bytes=0 and references the current payload end. Guest memory extents must not overlap or exceed the 32-bit address space. The zero-fill range starts at guest_start+initialized_bytes and has memory_size-initialized_bytes bytes. Permission metadata describes original load regions; candidate code classification and code-write protection remain separate contracts.

### Guest-installed source descriptors

Wire 3.0 includes installation descriptors in every 40-byte region record. A module with at least one `guest_copy` region must set required feature0x20; a startup-only module must clear it. Both use minor 0. Reject unknown installation kinds, descriptors without the required feature, or that feature without descriptors.

A `guest_copy` region owns **expected later bytes**, not startup initialization. It has nonzero initialized_bytes equal to memory_size, no zero-fill, and a copy_source range wholly contained in initialized startup bytes. Expected bytes must equal those source bytes. Regions still partition the owned payload and may not overlap guest virtual extents. Dependencies and instruction records may refer to the expected target, but the normal Module entry must be backed by a startup executable region.

Parsing/lifting this descriptor does not execute the copy, prove its path ran, allocate RAM, initialize the target, protect it at startup or make its native/IR records eligible for execution. A future execution consumer must explicitly support guest installation, verify actual instruction-visible bytes/dependencies and establish valid target activation. It must not infer activation from PC, the descriptor, ROMDIR presence or a completed unrelated write. These descriptors remain a separate offline annotation; product overlay selection checks actual current bytes through the [EE catalogue](ee-overlays.md). A descriptor is not proof that a copy completed. The standalone module path still rejects unsupported guest-copy installation modes; program-collection overlays use independent expected-source records instead. Runtime does not reconstruct canonical IR.

### Block directory: 32 bytes per block

Offsets 0/4/8/12: `block_id`, `first_instruction_index`, `instruction_count`, reserved (all u32). Offsets 16/20: `first_guest_pc`, reserved flags (u32, zero). Offsets 24/28: `first_source_span_index`, `source_span_count` (u32). Blocks partition the canonical record sequence without overlapping indices; each has at least one instruction. IDs are unique/nonzero within a module. Source ranges can overlap for code dependencies; record ownership cannot. Blocks normally describe sequential source PCs, but delayed execution edges do not require slot/target membership in the same block. A branch record is the last control-transfer record of its analysis block; a following slot may have its own block.

### GuestInstruction common header: 32 bytes

| Offset | Field | Type / constraint |
| --- | --- | --- |
| 0 | record_bytes | u32, `32 + 16*operand_count` in wire 3.0 |
| 4 | opcode_id | u32, stable registry ID |
| 8 | guest_pc | u32, unit-aligned guest source address |
| 12 | cost_key | u32, schema-derived: 1=P/H, 2=M, 3=B, 4=S, 5=F, 6=V |
| 16 | source_encoding | u64; EE word in low 32 bits, high 32 zero |
| 24 | operand_count | u16, exact schema count |
| 26 | unit | u8, equal to module unit and opcode domain |
| 27 | source_bytes | u8, 4 for EE; future VU pair uses 8 |
| 28 | reserved flags | u32, zero |

For combined classes, priority for cost-key selection is memory, then branch, then VU, then FPU, then system, then pure/HI-LO. SYNC costs are system; PLZCW is pure. A cost key chooses a profile rule, never an arbitrary producer-supplied cycle count. Record indices count records rather than byte offsets. A checked offset index can be built on load.

### Operand payload: 16 bytes per operand

| Offset | Field | Type / constraint |
| --- | --- | --- |
| 0 | kind | u8, one of the schema kinds above |
| 1 | bank | u8, zero for non-registers |
| 2 | index | u16, register index; zero otherwise |
| 4 | width | u16, schema width in bits |
| 6 | lane_mask | u8, schema mask, upper nibble zero |
| 7 | reserved | u8, zero |
| 8 | value | u64, immediate/target/component/mask; zero for registers |

There are no inline host pointers or C++ unions. No first-revision instruction needs a B128 literal; future literals require a separately specified constant-pool extension rather than overloading the u64 field. Raw 128-bit initial/snapshot data is encoded as 16 little-endian bytes, low byte first, with no host alignment assumption.

A source-span record is 24 bytes: guest start u32 at 0, byte count u32 at 4, image offset u64 at 8, CRC32C u32 at 16 and reserved-zero u32 at 20. The checksum covers exactly that span's initial instruction bytes. Spans include delay-slot and lookahead dependencies and are checked against image bounds and guest mapping. CRC32C uses the Castagnoli polynomial (reflected0x82f63b78), initial state0xffffffff and final XOR0xffffffff; the empty checksum is 0. Store the result as a little-endian u32. Hardware and software paths must produce identical values. CRC32C is a checksum/index key, not cryptographic authentication or collision-safe code identity; native activation guards compare complete bytes.

Wire 3.0 allows only the specified tables, record stream, owned initialization image and zero alignment padding. Canonical layout is header, region table, block table, instruction stream, source-span table, initialized bytes and 0..7 zero bytes to align the final extent to eight bytes. All offsets must match this order and lengths exactly; no hidden trailing payload is accepted. The image CRC32C covers initialized bytes, excluding final wire padding.

An empty module without regions or instructions has no entry, all counts zero, image_byte_count=0, CRC32C=0 and all table/payload offsets at 144. Data-only regions are allowed without an execution entry. Nonempty executable modules require an aligned entry backed by an executable initialized region and a canonical record. Every instruction record has executable initialized backing.

Wire 3.0 replaces all previous wire encodings; readers reject versions 1 and 2 without migration. Rebuild modules and host packages from their inputs. Opcode IDs, semantic profiles and instruction/operand schemas remain unchanged. Unknown executable opcodes, versions or required capabilities are rejected before native execution.

### Verifier rules

Verification is required before interpreting or lowering imported IR and before trusting a runtime-lifted module. It checks:

1. Header identity/version/unit/profile/features and all reserved bits; resource caps for module bytes, records, operands and source spans.
2. Checked offset/count/length arithmetic before allocation. Every region is in bounds, aligned and non-overlapping; record lengths/counts consume exactly the instruction stream extent.
3. IDs and ownership: no duplicate module/block IDs, duplicate source-PC records within a module's source identity, missing block partition or invalid record/source references.
4. Opcode/domain agreement, operand count/order/kind/bank/index/width/mask/value range, cost key, source length, source-PC alignment and high source-encoding bits.
5. The hardware decode mask/fixed fields and normalized operands agree with the source word. Valid schema fields cannot forge a different target, register or immediate from the retained encoding.
6. Validate owned region partition, permissions, zero-fill/address bounds, entry and the complete image digest. Source PCs have executable initialized backing; raw words match image bytes/digests. Future Runtime re-lifted records would bind to their current instruction-visible source snapshot; that capability is deferred.
7. Direct targets are architecturally encoded targets. They need not name a statically present record; external/dynamic targets go through dispatch/fetch, not verifier fabrication of an illegal instruction.
8. Every requested semantic/suboperation/profile dependency exists; unsupported interpreter or backend capabilities are reported independently. A trusted decoder producing a valid unsupported operation is not classified as package corruption.

Malformed IR is a host/package error and never allowed to write guest registers, call devices or enter native code. Verifiers validate encoding syntax without pretending to prove a program never reaches a restricted execution sequence. Dynamic restrictions depend on the control tuple/operand values and are checked at execution.

### Instruction-header encoding example

For `ADDIU r2, r0, 1` at PC `0x00100000`, the header uses opcode `0x01000003`, source word `0x24020001`, cost key 1, EE unit 1 and source length 4. Three 16-byte operands follow the 32-byte header, giving an 80-byte record.

| Header byte range | Little-endian bytes |
| --- | --- |
| 0..7: length / opcode | `50 00 00 00 03 00 00 01` |
| 8..15: PC / cost | `00 00 10 00 01 00 00 00` |
| 16..23: source encoding | `01 00 02 24 00 00 00 00` |
| 24..31: operand count / unit / source length / reserved | `03 00 01 04 00 00 00 00` |

Encode fields explicitly; copying an in-memory object is not a serializer. The complete record also requires operand encoding and verifier checks.

Runtime function references are imports resolved by the loader at host-package load time; generated execution uses ordinary host calls. Export signatures and x86_64 host mechanics are defined in [AOT Runtime import and calling ABI](aot-runtime-abi.md).

## Host ELF execution package

The implemented [container 3.29 envelope](host-elf.md) packages the startup entry,
independent initialization description and optional fixed/relative native
catalogues. It contains no wire 3.0/3.1 PS2 IR, opcode records or IR blocks.
Standalone IR retains owned bytes as an offline compiler/test format. Runtime
fallback fetches current executable guest memory through the shared executor,
without a runtime lifter or original ELF.

## Fallback and code validity

### Current code validation policy

The current execution contract replaces the earlier code-write-abort policy. Guest code stores,
including identical values and alias writes, are allowed. The execution owner
tracks candidate backing pages, and mandatory source guards leave stale native
code before its next changed instruction. A source mismatch publishes captured
PC/delay state and charges only committed prefix work. Completed stores and
device effects are never replayed. The loader installs startup bytes only;
future overlay candidates do not initialize RAM.

At an EE selection boundary, source matching uses admitted length and GxHash128.
CRC32C remains the package integrity check; offline deduplication compares full bytes.
No match means checked raw-memory interpretation. Known bytes may return to a
catalogued native leader. Independent canonical IR tests still reject source
mismatches rather than executing stale records. Page tracking, guards, ownership
and bounded offline discovery are specified in [EE overlays](ee-overlays.md).
General dynamic TLB, JIT and instruction-cache timing remain outside this scope.

### Dispatch and independent validity

Validity is keyed by execution unit, guest PC, source-storage identity, instruction-visible content/version, mapping generation and semantic profile. Guest aliases to the same storage share dependency identity. Validation covers all code dependencies of a translated region, not just its first word. No source mismatch permits use of stale native code or stale IR.

Dispatch is a bounded, non-recursive operation:

```text
if context owns an unfinished request:
    complete/wait for that request; do not replay its instruction
validate instruction fetch and control mode
resolve current instruction-visible source identity
if compatible native entry and all its dependencies are valid:
    enter native code with canonical state
else:
    fetch current bytes from aligned executable ordinary guest backing
    decode and interpret using the shared instruction executor
    report Unsupported for unavailable encoding/semantics
```

A missing native entry is normal. Package fallback observes current instruction bytes rather than relying on old canonical records. Check full-width indirect targets, mapping and executable permissions before fetch. Product stores may update code; source guards and selection reject stale compiled instructions without a runtime lifter. Standalone IR execution separately requires its captured source words to match backing bytes.

Remaining instruction-visibility/coherence work is in the
[dynamic-code document](pending/dynamic-code.md). Runtime fallback neither
reloads the original ELF nor generates host code. Mandatory EE capture supplies
evidence to later offline AOT. Unsupported legal instructions remain capability
gaps rather than automatically fabricated ReservedInstruction exceptions.

The current dispatcher can return from raw interpretation to a matching native
leader in `auto`, rechecking source identity, mapping and profile before entry.
`interpreter` bypasses native entries. A Runtime register edit requires native
reload even when code remains valid. A new PC/context, invalid generation or
incompatible entry forces explicit recovery. HLE waits retain owner frames and
must preserve their independent validity; startup dependencies or the absence
of an AOT root cannot alone invalidate a thread/callback continuation.

## Extension domains

### IOP

Domain2 and IOP banks remain distinct from EE wire records. Restricted IOP
IRX parsing/relocation, raw execution, offline native definitions and services
are implemented in the independent [IOP contract](iop-offline.md). The package
retains original relocatable IRX, never canonical IOP IR. EE coverage is not
IOP coverage; broader hardware and startup services remain incomplete.

### VU0 and VU1 microprograms

The implemented standalone VU0 decoder/interpreter and offline native
blocks are described in [VU execution](vu-execution.md). Their host-only paired
records and 1056-byte VU state do not add canonical wire 3.0 records or change EE
opcode IDs. Container 3.29 retains a domain-tagged VU catalogue and CRC32C/full-byte
validation for VU0 selection. VU1 metadata is validated but its native entries
are ignored; runtime uploads always execute through the VU1 interpreter.
Synchronous EE-to-VU upload/start is implemented; canonical micro-domain wire
integration remains separate work.

Runtime engine selection and VU0 current-byte execution are specified in
[VU execution](vu-execution.md); [VU1 execution](vu1-execution.md) owns its
runtime-uploaded interpreter path and removed discovery scope. Neither extends
the accepted canonical wire schemas or implies complete VU pipeline support.

Domains 3/4 preserve one **64-bit upper/lower pair** per GuestInstruction, with micro-PC units and legal pair alignment defined by the VU profile. A future VU_PAIR opcode owns decoded upper and lower payloads, I/E/M/D/T controls, source encoding and paired issue semantics. The extension framing/schema must be specified before such records are accepted; wire 3.0 EE readers reject them rather than truncating to B32.

Both halves capture sources according to VU paired-issue and forwarding rules, schedule results with resource readiness, and resolve simultaneous destinations according to the VU specification. An I-bit pair's lower word supplies an immediate instead of an ordinary lower operation. E/M/D/T flags affect termination, synchronization/debug and interrupts as defined by the selected unit. Pair retirement is distinct from later VF/Q/P/ACC/flag availability. State includes pending lane writes, DIV/EFU pipelines, branch delay, clip history, micro/macro ownership and memory/graphics effects. VU1-only operations such as XGKICK are capability-gated.

The complete MMI registry below defines lane widths, signed saturation, cross-lane permutation and accumulator-bank mappings. Future COP0/TLB and likely-branch opcodes need new IDs and their own precise commit rules. Shared pure helpers are encouraged; collapsing multiple semantically different guest instructions into a generic “execute source word” escape operation is prohibited.

## Worked IR examples

Examples use readable canonical operands; the wire records use IDs and typed payloads. Addresses/words in the source examples are from the baseline ELF. Comments describe effects, without implying those instructions are all reached in a collected dynamic trace.

### Startup and BSS clearing

```text
Module EE, entry=0x001010d0
pc          word        canonical IR
001010d0    00805025    OR       r10, r4, r0
001010d4    3c09002a    LUI      r9, 0x002a
001010d8    3c020029    LUI      r2, 0x0029
001010dc    24427b80    ADDIU    r2, r2, 31616
001010e0    3c03002b    LUI      r3, 0x002b
001010e4    246320d0    ADDIU    r3, r3, 8400
001010e8    0043082b    SLTU     r1, r2, r3
001010ec    10200006    BEQ      r1, r0, target=0x00101108
001010f0    00000000    SLL      r0, r0, 0          # executed branch slot
001010f4    00000000    SLL      r0, r0, 0
001010f8    7c400000    SQ       r0, r2, 0          # 16-byte zero store
001010fc    0804043a    J        target=0x001010e8
00101100    24420010    ADDIU    r2, r2, 16         # captured jump's slot
```

The reference loop visits the BSS interval in 16-byte steps. Offline image initialization already zero-fills BSS. Native lowering may replace the loop with a bulk clear, or remove redundant clearing, when the final memory/register/control results and any possible intervening observations are equivalent. Its accounting follows the chosen timing profile rather than the number of generated host stores. Native fallback after J leaves `pc=0x00101100`, `branch_pc=0x001010fc`, `after_delay_pc=0x001010e8`, with delay mode set. The interpreter adds 16 once, consumes the latched target, and does not execute J again.

### First syscall and a changed register

```text
00101108    ad2a0154    SW       r10, r9, 340
0010110c    3c04002a    LUI      r4, 0x002a
00101110    2484faf0    ADDIU    r4, r4, -1296
00101114    3c050000    LUI      r5, 0
00101118    24a5ffff    ADDIU    r5, r5, -1
0010111c    3c060002    LUI      r6, 2
00101120    24c60000    ADDIU    r6, r6, 0
00101124    3c07002a    LUI      r7, 0x002a
00101128    24e70010    ADDIU    r7, r7, 16
0010112c    3c080021    LUI      r8, 0x0021
00101130    25083e80    ADDIU    r8, r8, 16000
00101134    0080e025    OR       r28, r4, r0
00101138    2403003c    ADDIU    r3, r0, 60
0010113c    0000000c    SYSCALL  code20=0
00101140    080400f4    J        target=0x001003d0
00101144    0040e825    OR       r29, r2, r0
```

At the syscall, r3=60 is the HLE service selector, distinct from code20. Arguments include r4=`0x0029faf0`, r5.low 32=`0xffffffff`, r6=`0x00020000`, r7=`0x002a0010`, r8=`0x00213e80`. Materialize exact guest state and route through the declared SetupThread/dynamic HLE adapter, respecting overrides. The adapter's guest result in r2 is separate from host Action. Subsequent guest code observes it only after compatible completed reload; delay-slot continuation and noncompleted outcomes cannot use unconditional PC+4.


### Drawing-related integer/FPU path

```text
001018e0    c620003c    LWC1     f0, r17, 60
001018f0    46800060    CVT_S_W  f1, f0
001018f4    3409ffff    ORI      r9, r0, 0xffff  # objdump may say dli
00101900    0248102a    SLT      r2, r18, r8
00101908    0242f80b    MOVN     r31, r18, r2
00101910    46000842    MUL_S    f1, f1, f0
00101930    46000864    CVT_W_S  f1, f1
00101944    44070800    MFC1     r7, f1
```

These are selected instructions in `gsKit_clear`, with intervening instructions omitted, not a complete contiguous block. Integer-valued FPR bits first convert to EE single precision and later back to integer bits. MFC1 sign-extends those bits to the low GPR half. The renderer eventually constructs guest DMA/GIF packets; IR does not include a host “draw Hello” opcode. Packet stores, DMA register effects and GS events use ordinary guest instruction and Runtime semantics.

### GS MMIO and a poll loop

```text
0013ed28    3c031200    LUI      r3, 0x1200
0013ed2c    fc620090    SD       r2, r3, 144      # EA=0x12000090

00101798    dc621000    LD       r2, r3, 4096    # r3=0x12000000, GS CSR
0010179c    30420008    ANDI     r2, r2, 8
001017a0    1040fffd    BEQ      r2, r0, target=0x00101798
001017a4    00000000    SLL      r0, r0, 0
```

SD becomes one MemoryWrite of width 8 to a device region. If accepted and a scheduling event becomes due, Runtime returns Completed+Dispatch; the executor retires SD once before dispatch. LD polls the device model at its observation time; it is not a direct mmap load from host RAM. The loop's guest cost advances events until the observed bit changes. An optimization cannot freeze the first read or retry an accepted write after fallback.

### COP2 division, wait and store

```text
001c9ac4    48a20800    QMTC2    r2, vf1, interlock=0
001c9ac8    4a010bbc    VDIV     vf1.x, x, vf1.x, x
001c9acc    4a0003bf    VWAITQ
001c9ad4    4be0085c    VMULQ    vf1, vf1, mask=0xf
001c9ad8    fba10000    SQC2     vf1, r29, 0
```

The sequence occurs in `init_mx4sio_driver`; an intervening instruction is omitted. With nonzero vf1.x, VDIV's mathematical quotient is one, but Q is published at its ready time. VWAITQ may return Pending+Dispatch. Resuming completes its saved wait, accounts elapsed time once, retires VWAITQ once and advances; it does not issue VDIV again. VMULQ reads visible Q and queues selected VF/flag results. SQC2 waits for that result and performs one aligned store. A latched old Q and a pending new Q remain separate across every handoff.

### Missing native entry and changed code

```text
AOT commits A -> missing native target B, state published
interpret current bytes at B -> known native leader C -> AOT at C

store changes candidate instruction B -> dirty/manual validation
source guard before B -> publish captured control and committed prefix cost
select matching AOT version or interpret new B; never replay the store
restore previous B bytes -> its old native candidate can match again
```

Aliases share backing identity. Hash matches alone are insufficient. Ordinary
memory writes retain their existing whole-access validation and completion
rules. No original ELF, external IR or runtime compiler participates.

## Validation and acceptance

This revision delivers design coverage, reproducible static evidence and compilable examples. It does not deliver ReEmotion execution coverage. A future capability report has one row per opcode **and suboperation/profile**, with semantic-defined, decoded, interpreter-supported, backend-supported, independent-tested and program-traced fields. Marking an opcode defined cannot mark it executed. Numeric last-bit conformance and cache-accurate behavior require separate evidence.

### Static inventory and classification acceptance

Reproduce the baseline hash and whole `.text` scan, normalize aliases by encoding, and compare the 112-class set to the registry. Preserve symbol/section/function-size provenance, per-class counts, sample PC/word and uncertain regions. Decode every candidate with proper hardware masks; manually inspect assembly outside sized functions and zero-run boundaries. Relocations/data classifications and discovered CFG edges belong in a machine-readable compiler report. Every new build gets its own hash/inventory; 112 is a baseline observation, not a permanent ISA limit.

The static appendix gives a matching encoding/sample for each class and hardware manual reference. A dynamic trace must separately log PC, raw word, execution unit and whether it is a delay slot, with enough before/after state to compare instructions. Do not infer actual execution of seldom-used driver/FPU code from its linkage into Hello.

### Instruction-boundary tests

| Test group | Required cases and assertions |
| --- | --- |
| Low-width preservation | Initialize upper 64 with a sentinel; W32 negative/positive, LWU vs LW, unsigned multiply/divide halves; untouched bits remain exact |
| r0 | Discard arithmetic destination; load to r0 still faults/reads device; GPR0/VF0 constants survive Runtime edits |
| Shift/compare | Counts 0/31/32/63 and variable masking; sign-bit boundary signed/unsigned comparison; no host UB |
| Multiply/divide | Positive/negative products, rd=0/alias, HI/LO slot preservation, MADD carry/wrap, INT_MIN/-1, DIV/DIVU zero under selected undefined profile |
| MMI | PLZCW all-zero/all-one/sign transitions per lane; PMFHL word order with four distinct accumulator sentinels |
| Aligned memory | Widths 1/2/4/8/16, page/region edges, permissions and TLB errors; LQ/SQ clear EA low 4; SQC2 instead faults on misalignment |
| Merge memory | Every offset for N=4/8, old destination bytes, word sign extension, store byte enables; fault on the second of a pair preserves first commit |
| Delayed control | Taken/not-taken, BGEZAL link on both outcomes, JR/JALR target capture, slot changes condition/source, independent normal entry into slot |
| Exceptions | Normal/slot faults, link already committed, EPC/BD/BadVAddr/Cause/CE, invalid target fetch, nested EXL/ERL; restricted sequence policy separately |
| COP0/system | Status/Wired/TagLo masks, EI/DI predicates and NOP cases, BC0 event changes, SYNC subtype behavior, each Hello CACHE suboperation, syscall code vs r3 |
| FPU | ±0, exponent-zero/exponent255 policies, max/overflow/underflow, raw moves, current vs sticky flags, negative sqrt, divide zero, conversions and numeric tolerances; hardware least-bit vectors are optional conformance tests |
| COP2 | QMTC2 interlock 0/1, component ordering, masked/zero-mask VMULQ with inactive MAC fields cleared, old Q before ready, VWAITQ after pending completion, VF0, flag preservation, pipeline handoff |

Concrete memory vectors: with bytes `[0x10,0x20,0x30,0x40]` at an aligned word and old low 32=`0xaabbccdd`, LWL at offset 1 produces `0x2010ccdd`; LWR at offset 1 produces `0xaa403020`, sign-extended to low 64=`0xffffffffaa403020`. With EA ending in `0x3`, SQ writes the containing aligned 16 bytes, while SQC2 raises AddressError before any store. These expected values are calculated independently from the byte-transfer rules.

Floating-point fixtures must identify their numeric profile, tolerance and expected flag/conversion policy, including FCSR preserved fields. Hardware-reference fixtures record PS2 hardware/manual provenance; approximate fixtures measure numerical error and workload outcomes. Host IEEE values alone do not establish hardware behavior for exponent 255 or final-bit arithmetic. Conventional undefined-case fixtures must label the selected policy. Tests must cover register aliasing and preserved destination bits rather than merely comparing a helper to itself.

### Serialization and hostile input

Round-trip every opcode/operand schema including min/max immediates, all register indices, components, masks, nonzero syscall/TEQ codes and source words. Compare exact canonical bytes, reconstructed values and verifier results. Run on little- and big-endian reader models; byte order must not depend on the host. Test B128 raw initial-data round trips with non-symmetric bytes.

Reject truncated headers/operands, record-size/count disagreement, overlong modules, integer-overflow offsets/counts, misalignment, overlaps, nonzero reserved bits, duplicate IDs/PC ownership, bad indices, unit/opcode conflicts, wrong masks/widths, invalid source encoding, source/operand disagreement, bad spans/digests, incompatible wire/profile versions and unknown required features. Invalid modules cannot cause allocations beyond caps, device calls or native entry. Optional/native unsupported features must disable only the applicable native entry when independently valid IR can execute.

A deterministic byte vector for ADDIU r2,r0,1 at PC `0x00100000` has a 32-byte header with record size 80, ID `0x01000003`, cost key1, source `0x24020001`, operand count 3, unit 1, source size 4, all reserved/high source bytes zero. Its operands are GPR d/index 2/width 64, GPR s/index 0/width 32, SignedImm width 16/value 1. Round-trip validation must rederive them from the word.

### AOT to IR to AOT differential execution

Start independent canonical contexts, RAM and devices from the same package state. Run a reference IR path and an optimized native/interpreter path. The default correctness test compares matching observation/recovery boundaries, including Runtime calls, device/event observations, guest exceptions, frame outputs and fallback exits. Optimized intermediate values and instruction traces need not match. Compare:

- Register/control state, HI/LO slots, SA, COP0, flags and pending-state ownership according to the selected profile. Compare discrete state exactly when required; compare arithmetic-produced FPR/ACC/VU values with declared tolerances. Raw transfers must preserve their actual source bits, even when those bits came from approximate arithmetic.
- Guest RAM and outputs: compare exact bytes for discrete/transfer contracts and typed tolerances for identified floating-point output fields. Do not apply blanket byte tolerances to RAM. Check mapping/source generations, valid PC/latched-successor state and threshold-sensitive control flow under workload criteria.
- Guest-visible timer/counter values, waits and event dependencies promised by the timing profile. Internal retired counts and cost accumulation may be batched; compare exact internal counts only when the chosen profile or diagnostic contract requires them.
- Observable device effects/results and their dependency order, including address, data and transfer semantics. Equivalent request coalescing is allowed only with a declared effects contract; an internal request-log shape need not match when external behavior does. Operation tokens still prevent replay.

Force: missing native entry; interpreter-only opcode; normal-only entry while in delay mode; uncompiled target misses with valid executable guest bytes; Runtime register/PC changes; Completed+Resume and Completed+Dispatch; NotStarted retry; Pending event wait/resume; interrupt becoming eligible. In all cases, assert no duplicate retirement, no double charge, no duplicate device effect, and no continuation relying on an abandoned native frame.

Initial code-protection tests require AOT and IR store attempts, identical-value writes, alias writes, partial/merge stores, cross-boundary and bulk writes, Runtime-mediated writes and later supported DMA writes. Assert fatal termination, diagnostic identity, unchanged protected bytes and no native/IR continuation. Verify ordinary data on the same host page remains writable. Inject stale source bindings and missing IR to verify explicit failure without re-lifting. Code-update recovery and remapping tests belong to the deferred dynamic-code/TLB scopes.

Also exercise Runtime HLE waits and switches: kernel/register/memory changes survive, the selected guest target executes, and completed device effects/accounting are not replayed. A suspended incompatible native continuation must exit or rebuild rather than resume stale guest semantics. These are execution-boundary tests, not changes to opcode IDs or IR wire encoding.

An optional instruction-step diagnostic backend can force AOT/IR transitions and compare state at each guest boundary, including before a branch slot. For optimized regions, force transitions only at supported exits or use a reconstruction/reference-mode path. Missing arbitrary interior native entries are not a correctness failure. Single-opcode unit tests continue to check the canonical semantics independently.

Shared helpers can hide common bugs, so also use independently derived integer/byte/exception vectors and PS2 hardware/manual arithmetic fixtures. Play! supplies additional behavior comparison with pinned version/program and debugger-session provenance. For exact claims resolve discrepancies against hardware semantics. For the selected approximate profile, report numeric and behavioral differences against its acceptance criteria rather than automatically adopting Play!'s policy or requiring hardware bit identity.

### Implementation milestones and status

| Milestone | Acceptance | Status in this document |
| --- | --- | --- |
| Specification | 112 candidate schemas/IDs, hardware references, encoding, recovery/fallback, examples | Designed; static catalog checked |
| Offline packaging | PS2 ELF -> owned canonical IR -> LLVM PIC object -> custom host ELF | Implemented for the serial subset; container 3.25 has one normal entry, without generic recovery indices |
| Runtime bootstrap | Load/bind package, install image and enter native/IR execution | Implemented for the fixed-memory headless serial profile |
| Minimal execution | Interpreter + x86_64 lowering with shared context and service handoff | Serial executes through real MMIO and KExit; broader service execution remains pending |
| Whole EE decode | All classified EE code in this ELF decoded; undecided bytes/extension dependencies reported | Required next coverage stage |
| Whole EE semantics | Every first-revision opcode and Hello suboperation implemented and independently tested under declared profiles | Required; approximate numeric validation and optional hardware conformance tracked separately |
| Hello reference parity | Kernel/IOP/device/graphics services sufficient for first frame and continued loop; state/effect comparisons | Play! program validation exists; ReEmotion parity not yet established |
| Fallback robustness | Missing native entry, raw instruction fetch, uncompiled target misses, pending waits and execution transitions pass; code changes select current source versions | Captured-slot recovery, native/interpreter transitions and bounded overlay discovery are implemented; JIT and general pending recovery remain deferred |

Validate implementation layout probes and encoding fixtures against the published field/byte contracts. Check English prose, internal anchors and relative links. Documentation validation is not an emulator test result. The first native backend target is Linux x86_64; the resource-constrained AArch64/RK3566 port remains a later backend/runtime validation target.

## Current offline implementation

Lifting, source-span CRC32C, instruction verification and block construction
execute serially. Candidate ranges and records retain input order; validation
reports the first error in that order. Decoded frontend records are lifted
directly; verification checks their canonical decode and original owned bytes.
The offline tools expose no worker-count option or thread-pool parameter. See
the [development guide](development.md#offline-analysis).

`include/reemotion/ir/ps2_ir.hpp` defines the in-memory Module, Block, GuestInstruction, typed operands and source-image dependencies. It implements the existing wire 3.0 fields without serializing C++ object layouts. Current decoder/frontend coverage is **384 opcode classes**, grouped below. This is decoding, canonical lifting, verification, owned-source handling, wire 3.0 and inspection coverage. Interpreter execution covers 383 classes listed below under the fixed-memory functional profile; broader CPU/unit support remains explicit. The headless serial application runs through real MMIO and HLE KExit in both native and IR modes. LLVM lowering implements 383 classes, including indexed static TLB initialization. Object emission/linking for the supported backend subset is separate from execution and loading.

| Group | Implemented canonical opcodes |
| --- | --- |
| Integer arithmetic and logic | ADDI, ADDIU, ADDU, AND, ANDI, DADDIU, DADDU, DSUBU, LUI, MOVN, MOVZ, NOR, OR, ORI, SLT, SLTI, SLTIU, SLTU, SUBU, XOR, XORI |
| Shifts | SLL, SLLV, SRA, SRAV, SRL, SRLV, DSLL, DSLL32, DSLLV, DSRA, DSRA32, DSRAV, DSRL, DSRL32, DSRLV |
| Control | BEQ, BEQL, BNE, BNEL, BGEZ, BGEZAL, BGTZ, BLEZ, BLTZ, J, JAL, JALR, JR |
| Integer memory | LB, LBU, LD, LH, LHU, LQ, LW, SB, SD, SH, SQ, SW |
| HI/LO, MMI and SA | DIV, DIVU, MFHI, MFLO, MTLO, MULT, MULTU, MTHI and all 107 entries of the complete MMI/SA registry below |
| COP1 | All34 EE COP1 classes: register/control/memory, single-precision/accumulator arithmetic, comparisons/conversions and ordinary/likely branches; schemas below |
| COP2 macro/start | CFC2, CTC2, QMFC2, QMTC2, VSUB, VSQI, VISWR, VIADD, VADD, VMUL, VMAX, VMINI, VISUB, VIAND, VIOR, VMADD, VMSUB, VADDA, VSUBA, VMULA, VMADDA, VMSUBA, VCALLMS, VCALLMSR |
| COP2 broadcast | All48 x/y/z/w forms of VADD, VSUB, VMADD, VMSUB, VMAX, VMINI, VMUL, VADDA, VSUBA, VMADDA, VMSUBA and VMULA; schemas below |
| System/control | BREAK, CACHE, MFC0, MTC0, SYNC_L, SYNC_P, SYSCALL, TLBWI, DI, EI, ERET |

Cost keys are local schema handles: pure/HI-LO=1, memory=2, delayed control=3, system=4, COP1=5 and COP2=6, not measured cycle counts. The original 112-class design inventory and its IDs remain unchanged; BIOS additions use the append-only registry below.

A SYSCALL record is 48 bytes (32-byte instruction header plus one 16-byte operand), with code20 taken from source bits 25:6. No wire/opcode revision is needed. Text inspection includes, for example:

```text
ee.syscall uimm20(0) [pc=0x00100000, word=0x0000000c, cost=4]
```

The syscall has no delay slot of its own. Its canonical record does not replace code20 with the runtime value of r3 or preselect a host Exit or other kernel service. A syscall may appear inside an analysis block or as an independently recorded branch slot; source dependencies preserve that case without claiming execution support. The selected executor uses the [HLE service adapter](hle-bios.md#syscall-and-parameter-transport), preserving precise state and completion; full architectural guest-vector execution remains a separate capability.

The ELF adapter scans executable-section candidates, failing explicitly on unsupported/reserved words, duplicate PCs, missing entry coverage, unaligned/trailing bytes or unavailable branch-slot dependencies. It is a conservative static candidate lifter, not a proof that all candidate bytes are reachable instructions. It preserves every candidate instruction, including zero-register operations. Analysis blocks split at candidate boundaries, the entry, known direct targets and after control transfers. Delay-slot records remain independent; each branch-ending block also references the slot's original bytes, even when they are owned by another block. External direct targets need not have a local record. Source gaps and restricted dynamic sequences are not converted into invented instructions or guest exceptions.

The Module owns a SourceImage that concatenates file-initialized PT_LOAD payloads and retains each nonempty memory region's guest/physical address, full memory extent, permissions and alignment. BSS-only regions remain descriptors; no guest RAM/BSS is allocated. Source offsets address the owned byte image rather than original ELF offsets. The module also records the ELF entry. `parse_module(bytes)` and `read_module(path)` reconstruct this state without any original ELF or caller-supplied image. A standalone module is complete IR input, distinct from the custom host ELF accepted by Runtime startup.

The serializer and parser implement the 144-byte wire 3.0 header, 40-byte region records, 32-byte block records, variable instruction records, 16-byte operands, 24-byte CRC32C source spans and initialized payload. Reserved fields and final padding are zero. The verifier checks owned region partition/address bounds, permissions, entry backing, image and source digests, block ownership/sequential PCs, unique IDs/PCs, opcode/operand agreement, cost keys and branch-slot dependencies. It validates syntax and source integrity, not guest execution. The current subset has at most four operands, EE domain only and implemented EE frontend required_features=1 for modules with instructions. Modules without instructions use features=0; a completely empty module has the canonical 144-byte encoding. Version 1 external-image modules are rejected.

Resource limits are 256 MiB per module/initialized source image, 1,048,576 instructions, at most one block per instruction, at most two source-span records per instruction and 65,535 source regions. Unsupported domains/opcodes/wire versions and incompatible profile bindings fail explicitly. Source bytes are compared with the encoded instruction even after digest validation; a matching digest alone does not authorize execution.

ProfileBindings declare compatible module/image/semantic/timing IDs for the caller. Defaults of 1 are local inspection handles, not globally assigned numeric/timing profiles. They contain no guest bytes or mappings. The verifier requires exact compatible bindings; an execution consumer must resolve the profile IDs to supported named/versioned policies. Independent loading does not depend on an external ELF or image manifest and does not freeze the floating-point or timing registry.

The `reemotion-ir` frontend defaults to deterministic text inspection, provides explicit JSON output and can emit a self-contained verified binary module and reload it using --load-ir. [Development instructions](development.md#offline-ps2-ir-lifting) describe its CLI and PS2DEV/doctest validation. Unit tests cover the published ADDIU byte vector, all 384 implemented opcode schemas, source digests, initialization data/zero-fill, round trips, malformed input and independent loading after deleting the source ELF. These frontend tests establish static/wire behavior; interpreter, loader and actual serial execution have separate suites and capability limits. LLVM IR generation is validated separately by the offline backend tests.

### Canonical EE interpreter

`reemotion_ir_interpreter` implements `prepare(Module, ProfileBindings)` and `execute(Program, EeContextV1, Environment, RunOptions)` in `include/reemotion/interpreter/ee_interpreter.hpp`. Preparation verifies and owns the module and builds a sorted guest-PC index. Execution uses the canonical opcode/operands directly, without decoding source words, calling LLVM, reopening a PS2 ELF or allocating guest RAM. IR block order is not execution order. The caller installs the owned image/zero-fill and supplies its shared context and fixed memory/device bindings.

The current functional profile uses `low32-word-v1` and `divzero-r5900-conventional-v1`. It implements all current scalar integer arithmetic/shifts, 28 delayed-control classes, integer memory including byte-enabled merges and LQ/SQ, both multiply/divide pipelines and HI/LO transfers, the complete MMI/SA registry below, all 34 EE COP1 classes under `ee-cop1-host-saturating-v1`, HLE SYSCALL transport, a BREAK fault request and synchronous SYNC_L/SYNC_P/CTC2/CFC2/VCALLMS/VCALLMSR/QMFC2/QMTC2/LQC2/SQC2/VSUB/VIADD/VSQI/VISWR/VADD/VMUL/VMAX/VMINI/VISUB/VIAND/VIOR/VMADD/VMSUB/VADDA/VSUBA/VMULA/VMADDA/VMSUBA plus all 48 arithmetic/selection broadcasts: **383 opcode classes**. `supports_opcode` reports this opcode-level capability; suboperation, environment and materialized-bank checks still apply. GPR0 is normalized, W32 sign-extends into low 64, W64 preserves high 64 and packed/quadword writes update the full 128 bits. Missing accumulator or FPR `state_features` is Unsupported before effects. FPR materialization does not imply COP1 usability: the environment must explicitly bind enabled/disabled access; unknown access is Unsupported, and disabled access reports CoprocessorUnusable before memory/register effects. The serial owner leaves COP1 access unbound until its startup policy is specified. Raw floating-point transfers preserve exponent 255 encodings; arithmetic normalization is not applied to them.

ERET is the remaining frontend class without application execution support; it requires an architectural exception-return contract. The MMI/SA execution profile below now covers MTSA. BC0F/T sample DMAC state and CACHE uses the selected [coherent profile](ee-devices.md). MFC0/MTC0 and EI/DI use the restricted [COP0 register profile](cop0.md); unsupported register descriptors still stop before effects. TLBWI and approved ASID changes use the packaged [static mapping plan](static-tlb.md). This support gap is distinct from ReservedInstruction. General dynamic TLB mutation stays deferred; VU0 uses its separate restricted interpreter. IOP has an independent offline domain, not execution support. Architectural exceptions are reported as precise fault requests; the interpreter does not execute guest exception vectors.

Control recovery shares layout 1 with AOT. A delayed branch captures its condition/fullB64 target and commits its link before setting slot PC/control. Likely-false branches skip the slot entirely. A published slot (`control_flags=3/7`) executes only that slot and consumes the saved target; it never reissues the branch/link. A completed indirect transfer (`control_flags=6`) validates its complete target before using its low 32 PC. Invalid high bits/alignment report InstructionFetch; missing canonical records return Dispatch. A slot instruction may also execute as an ordinary normal-PC entry. Restricted branch-in-slot and overlapping JALR/BGEZAL sequences return Unsupported. A fault leaves the current PC, branch tuple and destination untouched, while earlier retired instructions/link effects remain committed.

Native and IR paths share the package's [static mapping plan](static-tlb.md) and the same RAM/scratchpad backings. IR memory supports 1/2/4/8/16-byte little-endian transfers. LQ/SQ clear low address bits before translation; other normal transfers check natural alignment. Merge transfers preserve old destination bytes and select explicit memory byte enables. Partial MMIO transfers return Unsupported before invoking a device; no invented device read/modify/write or widened read is issued. Nonzero memory status means unperformed; unknown status becomes HostFailure. A full masked RAM store checks all selected backing bytes against code protection before its first write, including identical values and aliases. Protected writes trap fatally. Before every IR instruction, actual backing bytes are compared with its verified source encoding; mismatch is a terminal source-validity error, not permission to interpret stale IR or re-lift dynamically.

SYSCALL uses the same signature 8 provider and code20/register inputs as native lowering. The shared context is already materialized; the provider may update supported guest registers. Reply structure, progress/action, identity and continuation are checked, r0 is normalized, Completed retires once and consumes any saved slot continuation, and provider-directed control returns Dispatch without overwriting the new PC. NotStarted does not retire and must leave CPU state unchanged. Its unaccepted service-sequence increment is rolled back so a later native/IR retry presents the same sequence; Completed/Pending retain the accepted sequence. Pending retains its token/current continuation and exits; entering with a pending token reports Unsupported without repeating the service. Completed+Terminated returns after retirement, allowing the execution owner to unload only after all frames return. Pending resumption, general guest scheduling and exception-vector execution remain separate capabilities.

`Outcome` reports Dispatch/GuestFault/Unsupported/HostFailure/Terminated plus the explicit diagnostic InstructionLimit, retired count, fault category, full bad address and provider detail. `Result` failures distinguish invalid module/context/environment and terminal source mismatch. Optional caller-supplied cost-key weights increment `published_cost` only for retired instructions, with overflow checked before effects. These are abstract test/execution weights, not EE cycles; default execution publishes no timing. An optional instruction limit stops only IR execution at a recoverable boundary. It is not an AOT checkpoint, timer or scheduler.

The serial execution owner prefers native and continues Dispatch by fetching and decoding current executable guest memory. `--engine interpreter` forces EE/VU interpretation; the independent `execute_serial_ir(Module)` API retains canonical execution for testing. Both paths share instruction semantics. Package fallback never builds a full runtime Module, resumes arbitrary native interior PCs or restarts entry. Pending recovery and generic multi-module selection remain future integration. Tests compare terminal context/output, captured slots, unsupported fetches, non-replayed effects and accepted costs, including native targets absent from offline IR. Restricted VU0 fixtures retain full EE integration evidence; no graphical Hello, IOP or cycle-accuracy claim follows.

### EE append-only opcode extensions

The following append-only opcode schemas are general EE decoder/IR functionality. Existing IDs and wire 3.0 guest-copy descriptors are preserved; source descriptors alone do not implement runtime installation/activation, and the current lowering/linker/loader reject that feature.

| ID | Opcode | Canonical operands | mask:value | Manual page |
| --- | --- | --- | --- | --- |
| 0x01000071 | TLBWI | none | ffffffff:42000002 | 339 |
| 0x01000072 | ADDI | d:64, s:32, si16 | fc000000:20000000 | 25 |
| 0x01000073 | BEQL | s:64, t:64, target 32 | fc000000:50000000 | 31 |
| 0x01000074 | BNEL | s:64, t:64, target 32 | fc000000:54000000 | 45 |
| 0x01000075 | BREAK | ui20 | fc00003f:0000000d | 46 |
| 0x01000076 | POR | d:128, s:128, t:128 | fc0007ff:700004a9 | 253 |
| 0x01000077 | DIV1 | s:32, t:32 | fc00ffff:7000001a | 138 |
| 0x01000078 | DIVU1 | s:32, t:32 | fc00ffff:7000001b | 140 |
| 0x01000079 | MFHI1 | d:64 | ffff07ff:70000010 | 146 |
| 0x0100007a | MFLO1 | d:64 | ffff07ff:70000012 | 147 |
| 0x0100007b | MULT1 | d:64, s:32, t:32 | fc0007ff:70000018 | 155 |
| 0x0100007c | MULTU1 | d:64, s:32, t:32 | fc0007ff:70000019 | 157 |
| 0x0100007d | PADDUW | d:128, s:128, t:128 | fc0007ff:70000428 | 172 |
| 0x0100007e | MTHI | s:64 | fc1fffff:00000011 | 89 |
| 0x0100007f | MTHI1 | s:64 | fc1fffff:70000011 | 149 |
| 0x01000080 | MTLO1 | s:64 | fc1fffff:70000013 | 150 |
| 0x01000081 | MTSA | s:64 | fc1fffff:00000029 | 151 |

DI and EI retain original IDs0x0100001a and 0x01000028, no operands and exact encodings0x42000039 and 0x42000038. ERET appends ID0x01000082, no operands and exact encoding0x42000018 (manual p316). All three require bits 20:6 zero and cost_key4.

Operand count determines the existing wire record length:32 bytes with none,48 with one,64 with two and 80 with three. For these scalar schemas, operand reserved fields/lane masks remain zero. These are canonical opcode semantics and lowering requirements; decoding/IR coverage is distinct from executable backend support:

- **ADDI:** signed lowB32 source plus signed 16 immediate; signed overflow raises IntegerOverflow before destination write. Otherwise W32 writes low 64 and preserves high 64. Do not use unchecked host signed overflow or silently lower to ADDIU.
- **BEQL/BNEL:** compare lowB64, capture the condition, then execute the slot only when taken. The false path advances to PC+8 without slot effects, exceptions or execution cost. Retaining the source slot is not retiring it. Taken-target/delay exceptions use the normal precise branch rules; lowering must not speculate observable slot effects onto the false path.
- **BREAK:** retain unsigned bits 25:6 as code20, enter the architectural Breakpoint exception and do not commit normal fallthrough. No delay slot of its own. It is not a host debugger or BIOS-service import. Precise PC/BD and vector rules apply when executed in another instruction's slot.
- **POR:** bitwise OR of all 128 source bits, W128 destination; r0 writes discarded, no arithmetic flags or scalar high-half preservation. Do not substitute the scalar low 64 OR.
- **DIV1/DIVU1:** same quotient/remainder, special-value and numeric-profile rules as DIV/DIVU above, reading lowB32 operands and writing sign-extended word halves to lo1/hi1. Preserve lo0/hi0 and all GPRs. Guard host division corner cases; these instructions do not raise integer divide-by-zero exceptions.
- **MFHI1/MFLO1:** W64 copy from hi1/lo1 to destination, preserving destination high 64 and both accumulator slots. **MULT1/MULTU1:** same signed/unsigned B32 product and W32 destination as MULT/MULTU, writing lo1/hi1 instead of lo0/hi0; preserve slot 0. rd=0 discards only the GPR result. No instruction in these families has a delay slot or commits a partial result on a host failure.
- **PADDUW:** independently add four unsigned B32 lanes and clamp each sum to 0xffffffff; W128 writes all lanes. Sources are read before any destination update, including overlaps. No flags, arithmetic exception or partial-lane commit; lowering uses widened adds/clamps or equivalent saturating host operations, not scalar B128 addition.
- **MTHI/MTHI1/MTLO1:** copy source lowB64 to hi0/hi1/lo1 respectively, preserving the other accumulator half and all GPRs. No extension, arithmetic flags, delay slot or exception. Reserved rt/rd/sa fields are zero. Lowering must not conflate pipeline 0 and pipeline 1 state.
- **MTSA:** restore the opaque SA state from source lowB64, leaving GPRs unchanged. The manual restricts arbitrary SA writes and recent SA-dependent instruction sequences; this is not an unrestricted numeric shift-count setter. The executable functional representation and saved-value restrictions are specified in [complete MMI and SA execution](#complete-mmi-and-sa-execution).
- **DI/EI:** if Status.EDI or EXL or ERL is set, or KSU selects kernel, clear/set Status.EIE respectively; otherwise no operation. Preserve other Status fields and all GPRs. No own delay slot or documented exception. Lowering must model the conditional Status effect and consequent interrupt eligibility rather than call a BIOS service.
- **ERET:** when Status.ERL=1 select ErrorEPC and clear ERL; otherwise select EPC and clear EXL. Preserve unrelated state, check COP0 usability and resolve the resulting instruction-visible target. No link, implicit PC+4, own delay slot or normal fallthrough. Execution in a branch delay slot is restricted. Architectural state transition/target activation must commit together; native code cannot return to an old host continuation merely because ERET resembles a return.
- **TLBWI:** read Index, PageMask, EntryHi and EntryLo0/1; combine the G bits with AND and apply documented PageMask masking to the indexed entry. No GPR result/delay slot. The implemented static profile validates the expected PC and configuration against the packaged initialization step before atomically updating the indexed bank and mapping stage. Unapproved writes report Unsupported before mutation. General dynamic translation, exception-vector execution and ERET remain outside this profile; see [static TLB](static-tlb.md).

LWC1/SWC1 retain the original registry schemas: FPR32, baseGPR64, signed 16 offset, cost_key2, raw 32 memory transfer, four-byte alignment, COP1 usability/address checks before effects. Arithmetic saturation does not apply to their raw bits. COP0/cache/barrier records keep cost_key4; ADDI/POR/HI-LO records key1, likely branches key3, BREAK key4. Execution cost publication remains pending.

### COP2 and additional EE representation

The frontend now implements 384 classes. Existing IDs are reused for QMTC2(0x0100004f), MFC1(0x0100003d), MTC1(0x01000044), LWU(0x0100003a), LDL/LDR(0x01000030/31), LWL/LWR(0x01000038/39), SDL/SDR(0x01000052/53) and SWL/SWR(0x01000066/67). Their memory/bit-transfer semantics remain the canonical rules above. Merged loads read the old destination and preserve unaffected bits; merged stores have byte enables and cannot be replaced by a device read/modify/write.

Append-only additions are:

| ID | Opcode | Canonical operands | Encoding class | Semantic evidence |
| --- | --- | --- | --- | --- |
| 0x01000083 | CFC2 | GPR64, CCR32, interlock 1 | ffe007fe:48400000 | VU p234 |
| 0x01000084 | CTC2 | GPR32, CCR32, interlock 1 | ffe007fe:48c00000 | VU p235 |
| 0x01000085 | QMFC2 | GPR128, VF128/mask 15, interlock 1 | ffe007fe:48200000 | VU p237 |
| 0x01000086 | VSUB | VF128/mask, VF128/mask, VF128/mask, mask 4 | fe00003f:4a00002c | VU p315; micro SUB flags/result rules |
| 0x01000087 | VSQI | VF128/mask, VI16, mask 4 | fe0007ff:4a00037d | VU p313; micro SQI |
| 0x01000088 | VISWR | VI16, VI16, mask 4 | fe0007ff:4a0003ff | VU p263; micro ISWR |
| 0x01000089 | VIADD | VI16, VI16, VI16 | ffe0003f:4a000030 | VU p257; micro IADD |
| 0x0100008a | CFC1 | GPR64, FCR32 | ffe007ff:44400000 | EE p353 |
| 0x0100008b | CTC1 | GPR32, FCR32 | ffe007ff:44c00000 | EE p354 |
| 0x0100008c | ADDA.S | FPR32, FPR32; implicit FPU ACC | ffe007ff:46000018 | EE 344; FPU numeric-profile rules |

Bank0x07 is the FCR view (indices 0 and 31); bank 0x16 is the COP2 CCR view (indices 0..31), aliasing the documented VI/control fields rather than adding independent storage. Existing VF bank 0x10 and VI bank 0x12 retain their meanings. CFC1 requires FCR0 or 31; CTC1 requires 31. COP2 transfers preserve interlock bit 0 and require bits 10:1 zero. VI references in arithmetic/memory macros require indices 0..15. VF masks use x=8,y=4,z=2,w=1, including zero. Full VF transfers use mask 15. VSUB retains the same explicit mask in all three VF operands and its fourth LaneMask operand; the verifier checks this redundancy.

CFC2 sign-extends CCR low 32 into GPR low 64, preserving GPR high 64; VI0..15 are mapped as zero-extended 16-bit values. CTC2 transfers raw GPR low 32 under the addressed CCR's masks/effects, without floating-point normalization. QMFC2/QMTC2 transfer all 128 raw bits. Interlock0 still honors conflicting macro producers; interlock 1 additionally observes the microprogram interlock rules. VSUB writes only selected VF lanes and updates VU arithmetic flags under its numeric profile. VSQI stores selected lanes then increments its VI address modulo 16 bits; VISWR stores the VI low 16 value into each selected memory word under VU address rules; VIADD wraps 16 bits, discarding VI0 writes. Operand reads precede writes, including overlapping registers. These four macros execute in native EE and canonical interpretation through the [serialized macro contract](vu-execution.md#synchronous-ee-macro-execution); asynchronous hardware interlocks remain unimplemented.

CFC1 sign-extends raw FCR32 into GPR low 64. MFC1/MTC1 preserve raw bits without numeric normalization. CTC1 obeys FCSR writable bits and does not perform arithmetic. ADDA.S adds its two FPR inputs into FPU ACC under the selected numeric/flag profile. All require the appropriate coprocessor usability checks before architectural effects; missing implementation is Unsupported, not fabricated ReservedInstruction.

COP2 records use cost_key6; COP1 register/control/arithmetic records use 5; memory records use 2. The fixed-capacity in-memory operand array now holds 4 operands. Wire records remain 32+16*count bytes (VSUB is 96); existing wire 3.0 records are byte-compatible. New opcodes/kinds/views are checked against the canonical decoder, so older consumers fail explicitly on unsupported schemas. Existing scalar lane masks remain zero.

The following append-only macro IDs extend the existing schemas. All are
implemented by decoding, canonical IR, interpretation and native lowering.
These are ordinary vector/integer/ACC forms; broadcast and I/Q schemas are listed
separately below. A vector record repeats the lane mask in its three VF
operands and fourth LaneMask, and verification rejects mismatches.

| ID | Opcode | Ordered operands | Mask:value | Hardware reference |
| --- | --- | --- | --- | --- |
| 0x0100009c | VADD | VF128/mask, VF128/mask, VF128/mask, mask 4 | fe00003f:4a000028 | VU p241; micro ADD result/flags |
| 0x0100009d | VMUL | VF128/mask, VF128/mask, VF128/mask, mask 4 | fe00003f:4a00002a | VU p296; micro MUL result/flags |
| 0x0100009e | VMAX | VF128/mask, VF128/mask, VF128/mask, mask 4 | fe00003f:4a00002b | VU p278; micro MAX raw selection, no flags |
| 0x0100009f | VMINI | VF128/mask, VF128/mask, VF128/mask, mask 4 | fe00003f:4a00002f | VU p282; micro MINI raw selection, no flags |
| 0x010000a0 | VISUB | VI16, VI16, VI16 | ffe0003f:4a000031 | VU p262; micro ISUB, modulo 16 |
| 0x010000a1 | VIAND | VI16, VI16, VI16 | ffe0003f:4a000034 | VU p259; micro IAND, raw 16 |
| 0x010000a2 | VIOR | VI16, VI16, VI16 | ffe0003f:4a000035 | VU p261; micro IOR, raw 16 |
| 0x010000a3 | VMADD | VF128/mask fd, fs, ft, mask 4; implicit ACC source | fe00003f:4a000029 | VU p270; micro MADD |
| 0x010000a4 | VMSUB | VF128/mask fd, fs, ft, mask 4; implicit ACC source | fe00003f:4a00002d | VU p287; micro MSUB |
| 0x010000a5 | VADDA | VF128/mask fs, ft, mask 4; implicit ACC destination | fe0007ff:4a0002bc | VU p245; micro ADDA |
| 0x010000a6 | VSUBA | VF128/mask fs, ft, mask 4; implicit ACC destination | fe0007ff:4a0002fc | VU p319; micro SUBA |
| 0x010000a7 | VMULA | VF128/mask fs, ft, mask 4; implicit ACC destination | fe0007ff:4a0002be | VU p300; micro MULA |
| 0x010000a8 | VMADDA | VF128/mask fs, ft, mask 4; implicit ACC source/destination | fe0007ff:4a0002bd | VU p274; micro MADDA |
| 0x010000a9 | VMSUBA | VF128/mask fs, ft, mask 4; implicit ACC source/destination | fe0007ff:4a0002fd | VU p291; micro MSUBA |

ACC writer records have three operands, with mask redundancy in both sources.
Their encoded fd-shaped bits extend the opcode; no invented VF destination or
ACC operand is serialized. ACC effects are defined by the opcode. Unselected
ACC lanes retain raw bits; VMADD/VMSUB preserve ACC and update selected VF lanes.
All seven share the experimental VU flag policy and separately rounded product
then ACC add/subtract, with no FMA. Empty masks still follow arithmetic flag
publication, without changing register lanes. Failed service calls commit no
effects; successful calls preserve the stopped micro-PC/completion tuple.

All operands are captured before writeback, preserving overlapping sources.
Vector writes preserve unselected lanes and discard only VF00 writeback;
integer writes discard VI00. Integer dest bits and the high bit of each encoded
VI index must be zero. Macro execution preserves MicroMem/TPC and obeys the
[synchronous service contract](vu-execution.md#synchronous-ee-macro-execution).

The PS2DEV assembly fixture exercises the preceding pre-MMI classes with independently specified words/operands, including interlock and mask variants. The complete EE/VU transfer fixture adds LQC2/SQC2, also checked against literal decoder vectors. Current application lowering supports 383 classes, matching the currently executable interpreter registry; opcode-level support remains separate from required device and materialized-state checks. KExit and debug serial providers are implemented; broader HLE/kernel execution is pending.


### EE I/Q scalar macro schemas

These22 classes reuse the four-operand VF or three-operand implicit-ACC
schemas, replacing ft with a fixed CCR21:I32 (I) or CCR22:I32 (Q) read. Scalar
operands have no lane mask; fs and destination use the explicit mask 4. VF and
CCR are separate banks: the encoded ft bits 20:16 must be zero, never a VF00
dependency. Raw words, cost_key6, independent loading and wire 3.0 are retained.

| ID | Opcode | Low function/extension | Destination | Scalar read |
| --- | --- | --- | --- | --- |
| 0x0100006d | VMULQ | 0x1c | fd | CCR22 |
| 0x10000db | VMAXI | 0x1d | fd | CCR21 |
| 0x10000dc | VMULI | 0x1e | fd | CCR21 |
| 0x10000dd | VMINII | 0x1f | fd | CCR21 |
| 0x10000de | VADDQ | 0x20 | fd | CCR22 |
| 0x10000df | VMADDQ | 0x21 | fd | CCR22 |
| 0x10000e0 | VADDI | 0x22 | fd | CCR21 |
| 0x10000e1 | VMADDI | 0x23 | fd | CCR21 |
| 0x10000e2 | VSUBQ | 0x24 | fd | CCR22 |
| 0x10000e3 | VMSUBQ | 0x25 | fd | CCR22 |
| 0x10000e4 | VSUBI | 0x26 | fd | CCR21 |
| 0x10000e5 | VMSUBI | 0x27 | fd | CCR21 |
| 0x10000e6 | VMULAQ | 0x1fc | implicit ACC | CCR22 |
| 0x10000e7 | VMULAI | 0x1fe | implicit ACC | CCR21 |
| 0x10000e8 | VADDAQ | 0x23c | implicit ACC | CCR22 |
| 0x10000e9 | VMADDAQ | 0x23d | implicit ACC | CCR22 |
| 0x10000ea | VADDAI | 0x23e | implicit ACC | CCR21 |
| 0x10000eb | VMADDAI | 0x23f | implicit ACC | CCR21 |
| 0x10000ec | VSUBAQ | 0x27c | implicit ACC | CCR22 |
| 0x10000ed | VMSUBAQ | 0x27d | implicit ACC | CCR22 |
| 0x10000ee | VSUBAI | 0x27e | implicit ACC | CCR21 |
| 0x10000ef | VMSUBAI | 0x27f | implicit ACC | CCR21 |

Type1 functions use mask 0xfe1f003f; type 3 extensions use 0xfe1f07ff.
VF forms are `fd(mask), fs(mask), scalar:i32, mask4`; ACC forms are
`fs(mask), scalar:i32, mask4`. The opcode determines the fixed scalar index;
the verifier rejects a mismatched bank/index/width/mask or noncanonical source.
Successful macro execution captures the shared scalar before masked writes,
preserves I/Q and inactive lanes, and uses the corresponding base operation's
ACC/flag/raw-selection semantics. No source image is read to recover I/Q.
Q consumers read published Q; Q producers/waits are separate capabilities.
See the [macro contract](vu-execution.md#synchronous-ee-macro-execution)
and source comparison.

VMULQ reuses original inventory ID0x0100006d. ID0x010000da is unassigned;
the other 21 scalar IDs0x010000db–ef retain their assignments. An earlier
duplicate VMULQ assignment is rejected, without a wire alias or migration.

### EE Q producer/wait schemas

| ID | Opcode | Ordered operands | Mask:value | Manual page |
| --- | --- | --- | --- | --- |
| 0x0100006c | VDIV | VFfs32/single-lane, Component2 fsf, VFft32/single-lane, Component2 ftf | fe0007ff:4a0003bc | 252 |
| 0x010000f0 | VSQRT | VFft32/single-lane, Component2 ftf | fe60ffff:4a0003bd | 314 |
| 0x010000f1 | VRSQRT | Same as VDIV | fe0007ff:4a0003be | 310 |
| 0x0100006e | VWAITQ | none | ffffffff:4a0003bf | 323 |

VDIV/VWAITQ reuse existing IDs. VSQRT/VRSQRT append IDsf0/f1. Component
kind 5 has bank/index/mask 0, width 2 and value 0–3. Each VF scalar read has width 32,
value 0 and mask 8>>component. VF indices remain 0–31, including constant VF00.
fsf occupies bits 22:21 and ftf24:23; SQRT fixes fs/fsf0 and WAITQ fixes all fields.
Q and D/I writes are implicit in the opcode, with no serialized destination.
All four use cost_key6, no own delay slot and unchanged wire 3.0 record fields.
Text prints `component2(N)`; verification re-derives every operand from the word.
Current interpreter/native execution transports these parameters through
signature 15 kinds 19–22 under the [EE Q publication](vu-execution.md#ee-q-publication)
profile. Rejection preserves device state and current EE continuation.

### EE unary, transfer and outer-product macro schemas

All records retain wire 3.0 and cost_key6. VF indices are0–31; mask 4 is an
unsigned width 4 operand. Unary/transfer records order destination VF128,
source VF128, mask 4. Destination and source use the selected mask, except MR32:
its source footprint is rotate-right-one(mask 4), because x/y/z/w read y/z/w/x.
Operands are re-derived from original encoding during verification.

| ID | Opcode | Mask:value | Manual page |
| --- | --- | --- | --- |
| 0x010000f2 | VABS | fe0007ff:4a0001fd | 240 |
| 0x010000f3 | VFTOI0 | fe0007ff:4a00017c | 253 |
| 0x010000f4 | VFTOI4 | fe0007ff:4a00017d | 254 |
| 0x010000f5 | VFTOI12 | fe0007ff:4a00017e | 255 |
| 0x010000f6 | VFTOI15 | fe0007ff:4a00017f | 256 |
| 0x010000f7 | VITOF0 | fe0007ff:4a00013c | 264 |
| 0x010000f8 | VITOF4 | fe0007ff:4a00013d | 265 |
| 0x010000f9 | VITOF12 | fe0007ff:4a00013e | 266 |
| 0x010000fa | VITOF15 | fe0007ff:4a00013f | 267 |
| 0x010000fb | VMOVE | fe0007ff:4a00033c | 285 |
| 0x010000fc | VMR32 | fe0007ff:4a00033d | 286 |
| 0x010000fd | VOPMULA | ffe007ff:4bc002fe | 305 |
| 0x010000fe | VOPMSUB | ffe0003f:4bc0002e | 306 |
| 0x010000ff | VNOP | ffffffff:4a0002ff | 304 |

VOPMULA orders fs VF128/mask 14, ft VF128/mask 14, mask 4(14), with implicit
ACC destination. VOPMSUB prepends fd VF128/mask 14. Both fix xyz, capture
cyclic source lanes before writeback and preserve w. VNOP has no operands
or delay slot of its own; it can occur in an EE branch slot.
FTOI/ITOF scaling is implicit in the stable opcode, not a new immediate field.
Runtime execution uses signature 15 kinds 23–30; the
[VU macro contract](vu-execution.md#ee-unary-transfer-and-outer-product-macros)
owns numerical conversion, raw transfer and flag behavior.

### EE integer, memory, random and clipping macro schemas

All records retain wire 3.0 and COP2 cost 6. VI indices are0–15 and width 16;
VF vector operands have width 128, scalar VF operands width 32 and one-bit
read masks. Component2 remains kind 5. No Runtime kind is serialized.

| ID | Opcode | Ordered operands | Mask:value | Manual page |
| --- | --- | --- | --- | --- |
| 0x01000100 | VIADDI | VI it, VI is, signed 5 immediate | ffe0003f:4a000032 | 258 |
| 0x01000101 | VMFIR | VF ft/mask, VI is, mask 4 | fe0007ff:4a0003fd | 281 |
| 0x01000102 | VMTIR | VI it, VF fs/single lane, Component2 fsf | ff8007ff:4a0003fc | 295 |
| 0x01000103 | VLQI | VF ft/mask, VI is, mask 4 | fe0007ff:4a00037c | 269 |
| 0x01000104 | VLQD | Same as VLQI | fe0007ff:4a00037e | 268 |
| 0x01000105 | VSQD | VF fs/mask, VI it, mask 4 | fe0007ff:4a00037f | 312 |
| 0x01000106 | VILWR | VI it, VI is, mask 4 | fe0007ff:4a0003fe | 260 |
| 0x01000107 | VRGET | VF ft/mask, mask 4; implicit R read | fe00ffff:4a00043d | 307 |
| 0x01000108 | VRNEXT | Same as VRGET; implicit R update | fe00ffff:4a00043c | 309 |
| 0x01000109 | VRINIT | VF fs/single lane, Component2 fsf; implicit R write | ff9f07ff:4a00043e | 308 |
| 0x0100010a | VRXOR | Same as VRINIT; implicit R read/write | ff9f07ff:4a00043f | 311 |
| 0x0100010b | VCLIP | VF fs/mask 14, VF ft/single w, mask 4(14) | ffe007ff:4bc001ff | 251 |

VIADDI immediate values are sign-extended through the canonical u64 payload.
VMTIR/RINIT/RXOR fix ftf0; RINIT/RXOR also fix ft0. RGET/RNEXT fix fs0.
VI reserved high register bits are checked independently of family masks.
Original words determine every operand during verification. All are ordinary
EE instructions without their own delay slots; they may execute in an EE slot.
Signature 15 kinds 31–42 transport validated scalar parameters to the shared
[macro semantics](vu-execution.md#ee-integer-memory-random-and-clipping-macros).

### EE broadcast macro schemas

The following 48 append-only IDs implement x/y/z/w broadcasts. VF operands
retain width 128; `ft/N` denotes its one-bit read mask x=8,y=4,z=2,w=1.
That mask does not equal or depend on the destination mask. The opcode suffix
encodes the component, so four/three operands and wire 3.0 remain unchanged.
All records use COP2 cost 6 and ordinary non-delayed EE retirement.

| ID | Opcode | Ordered VF operands | Mask:value | Hardware reference |
| --- | --- | --- | --- | --- |
| 0x010000aa | VADDX | fd/mask, fs/mask, ft/8, mask 4 | fe00003f:4a000000 | VU p244 |
| 0x010000ab | VADDY | fd/mask, fs/mask, ft/4, mask 4 | fe00003f:4a000001 | VU p244 |
| 0x010000ac | VADDZ | fd/mask, fs/mask, ft/2, mask 4 | fe00003f:4a000002 | VU p244 |
| 0x010000ad | VADDW | fd/mask, fs/mask, ft/1, mask 4 | fe00003f:4a000003 | VU p244 |
| 0x010000ae | VSUBX | fd/mask, fs/mask, ft/8, mask 4 | fe00003f:4a000004 | VU p318 |
| 0x010000af | VSUBY | fd/mask, fs/mask, ft/4, mask 4 | fe00003f:4a000005 | VU p318 |
| 0x010000b0 | VSUBZ | fd/mask, fs/mask, ft/2, mask 4 | fe00003f:4a000006 | VU p318 |
| 0x010000b1 | VSUBW | fd/mask, fs/mask, ft/1, mask 4 | fe00003f:4a000007 | VU p318 |
| 0x010000b2 | VMADDX | fd/mask, fs/mask, ft/8, mask 4 | fe00003f:4a000008 | VU p273 |
| 0x010000b3 | VMADDY | fd/mask, fs/mask, ft/4, mask 4 | fe00003f:4a000009 | VU p273 |
| 0x010000b4 | VMADDZ | fd/mask, fs/mask, ft/2, mask 4 | fe00003f:4a00000a | VU p273 |
| 0x010000b5 | VMADDW | fd/mask, fs/mask, ft/1, mask 4 | fe00003f:4a00000b | VU p273 |
| 0x010000b6 | VMSUBX | fd/mask, fs/mask, ft/8, mask 4 | fe00003f:4a00000c | VU p290 |
| 0x010000b7 | VMSUBY | fd/mask, fs/mask, ft/4, mask 4 | fe00003f:4a00000d | VU p290 |
| 0x010000b8 | VMSUBZ | fd/mask, fs/mask, ft/2, mask 4 | fe00003f:4a00000e | VU p290 |
| 0x010000b9 | VMSUBW | fd/mask, fs/mask, ft/1, mask 4 | fe00003f:4a00000f | VU p290 |
| 0x010000ba | VMAXX | fd/mask, fs/mask, ft/8, mask 4 | fe00003f:4a000010 | VU p280 |
| 0x010000bb | VMAXY | fd/mask, fs/mask, ft/4, mask 4 | fe00003f:4a000011 | VU p280 |
| 0x010000bc | VMAXZ | fd/mask, fs/mask, ft/2, mask 4 | fe00003f:4a000012 | VU p280 |
| 0x010000bd | VMAXW | fd/mask, fs/mask, ft/1, mask 4 | fe00003f:4a000013 | VU p280 |
| 0x010000be | VMINIX | fd/mask, fs/mask, ft/8, mask 4 | fe00003f:4a000014 | VU p284 |
| 0x010000bf | VMINIY | fd/mask, fs/mask, ft/4, mask 4 | fe00003f:4a000015 | VU p284 |
| 0x010000c0 | VMINIZ | fd/mask, fs/mask, ft/2, mask 4 | fe00003f:4a000016 | VU p284 |
| 0x010000c1 | VMINIW | fd/mask, fs/mask, ft/1, mask 4 | fe00003f:4a000017 | VU p284 |
| 0x010000c2 | VMULX | fd/mask, fs/mask, ft/8, mask 4 | fe00003f:4a000018 | VU p299 |
| 0x010000c3 | VMULY | fd/mask, fs/mask, ft/4, mask 4 | fe00003f:4a000019 | VU p299 |
| 0x010000c4 | VMULZ | fd/mask, fs/mask, ft/2, mask 4 | fe00003f:4a00001a | VU p299 |
| 0x010000c5 | VMULW | fd/mask, fs/mask, ft/1, mask 4 | fe00003f:4a00001b | VU p299 |
| 0x010000c6 | VADDAX | fs/mask, ft/8, mask 4; implicit ACC | fe0007ff:4a00003c | VU p248 |
| 0x010000c7 | VADDAY | fs/mask, ft/4, mask 4; implicit ACC | fe0007ff:4a00003d | VU p248 |
| 0x010000c8 | VADDAZ | fs/mask, ft/2, mask 4; implicit ACC | fe0007ff:4a00003e | VU p248 |
| 0x010000c9 | VADDAW | fs/mask, ft/1, mask 4; implicit ACC | fe0007ff:4a00003f | VU p248 |
| 0x010000ca | VSUBAX | fs/mask, ft/8, mask 4; implicit ACC | fe0007ff:4a00007c | VU p322 |
| 0x010000cb | VSUBAY | fs/mask, ft/4, mask 4; implicit ACC | fe0007ff:4a00007d | VU p322 |
| 0x010000cc | VSUBAZ | fs/mask, ft/2, mask 4; implicit ACC | fe0007ff:4a00007e | VU p322 |
| 0x010000cd | VSUBAW | fs/mask, ft/1, mask 4; implicit ACC | fe0007ff:4a00007f | VU p322 |
| 0x010000ce | VMADDAX | fs/mask, ft/8, mask 4; implicit ACC | fe0007ff:4a0000bc | VU p277 |
| 0x010000cf | VMADDAY | fs/mask, ft/4, mask 4; implicit ACC | fe0007ff:4a0000bd | VU p277 |
| 0x010000d0 | VMADDAZ | fs/mask, ft/2, mask 4; implicit ACC | fe0007ff:4a0000be | VU p277 |
| 0x010000d1 | VMADDAW | fs/mask, ft/1, mask 4; implicit ACC | fe0007ff:4a0000bf | VU p277 |
| 0x010000d2 | VMSUBAX | fs/mask, ft/8, mask 4; implicit ACC | fe0007ff:4a0000fc | VU p294 |
| 0x010000d3 | VMSUBAY | fs/mask, ft/4, mask 4; implicit ACC | fe0007ff:4a0000fd | VU p294 |
| 0x010000d4 | VMSUBAZ | fs/mask, ft/2, mask 4; implicit ACC | fe0007ff:4a0000fe | VU p294 |
| 0x010000d5 | VMSUBAW | fs/mask, ft/1, mask 4; implicit ACC | fe0007ff:4a0000ff | VU p294 |
| 0x010000d6 | VMULAX | fs/mask, ft/8, mask 4; implicit ACC | fe0007ff:4a0001bc | VU p303 |
| 0x010000d7 | VMULAY | fs/mask, ft/4, mask 4; implicit ACC | fe0007ff:4a0001bd | VU p303 |
| 0x010000d8 | VMULAZ | fs/mask, ft/2, mask 4; implicit ACC | fe0007ff:4a0001be | VU p303 |
| 0x010000d9 | VMULAW | fs/mask, ft/1, mask 4; implicit ACC | fe0007ff:4a0001bf | VU p303 |

Capture ft's selected lane before any masked destination write, including fd=ft.
Capture fs and ACC lanes before overlapping updates. Ordinary and ACC writes
preserve inactive raw lanes; VF00 only discards writeback. MAX/MINI retain raw
selection/no flag effects; other families use the shared experimental FMAC
profile and separate product/ACC rounding. Arithmetic with VF00 zero still
normalizes numeric input. This intentionally differs from Play!'s raw-move
optimization; it is not a hardware bit-identity claim. Fixed-field, malformed
operand and unsupported-service handling retain the existing precise commit
and no-replay rules. Native and canonical interpretation use the
[broadcast macro contract](vu-execution.md#synchronous-ee-macro-execution).

### COP1 opcode completion

The decoder/frontend implements 384 EE classes;34 are EE COP1, and the interpreter and native backend support all 34 under the versioned profiles above. Native lowering totals 383 classes. Reuse the original inventory IDs for ABS.S, ADD.S, BC1F/T, C.EQ/LE/LT.S, CVT.S.W/W.S, DIV.S, MOV.S, MUL.S, NEG.S, SQRT.S and SUB.S. CFC1/CTC1/ADDA.S keep 0x0100008a–8c and their existing operands. No existing record, bank, opcode ID or wire 3.0 field is changed.

Additional IDs are append-only:

| ID | Opcode | Canonical operands | Encoding mask:value | EE manual page |
| --- | --- | --- | --- | --- |
| 0x0100008d | BC1FL | target 32; implicit FCSR.C | ffff0000:45020000 | 346 |
| 0x0100008e | BC1TL | target 32; implicit FCSR.C | ffff0000:45030000 | 348 |
| 0x0100008f | C_F_S | FPR32 fs, FPR32 ft | ffe007ff:46000030 | 350 |
| 0x01000090 | RSQRT_S | FPR32 fd, FPR32 fs, FPR32 ft | ffe0003f:46000016 | 375 |
| 0x01000091 | SUBA_S | FPR32 fs, FPR32 ft; implicit ACC destination | ffe007ff:46000019 | 378 |
| 0x01000092 | MULA_S | FPR32 fs, FPR32 ft; implicit ACC destination | ffe007ff:4600001a | 373 |
| 0x01000093 | MADD_S | FPR32 fd, FPR32 fs, FPR32 ft; implicit ACC source | ffe0003f:4600001c | 359 |
| 0x01000094 | MSUB_S | FPR32 fd, FPR32 fs, FPR32 ft; implicit ACC source | ffe0003f:4600001d | 367 |
| 0x01000095 | MADDA_S | FPR32 fs, FPR32 ft; implicit ACC source/destination | ffe007ff:4600001e | 361 |
| 0x01000096 | MSUBA_S | FPR32 fs, FPR32 ft; implicit ACC source/destination | ffe007ff:4600001f | 369 |
| 0x01000097 | MAX_S | FPR32 fd, FPR32 fs, FPR32 ft | ffe0003f:46000028 | 363 |
| 0x01000098 | MIN_S | FPR32 fd, FPR32 fs, FPR32 ft | ffe0003f:46000029 | 365 |

### VU microprogram start

| ID | Opcode | Operands | Fixed mask:value | Hardware basis |
|---|---|---|---|---|
| 0x01000099 | VCALLMS | unsigned Imm15 | ffe0003f:4a000038 | VU manual p249 |
| 0x0100009a | VCALLMSR | VU0 CCR27 B32 | ffffffff:4a00d839 | VU manual p250 |

Imm15 retains the encoded address divided by 8. It is not an EE branch target;
VCALLMSR retains its fixed CMSAR0 register operand (bank 0x16, vu0_ccr, index 27,
width 32); its canonical text is `vcallmsr c2r27`. The start uses CMSAR0 low 16
multiplied by 8; it is not a guessed immediate or EE target. Neither start has
an EE delay slot. Canonical cost_key is 6. Execution
requires CU2/readiness checks and an explicit VU start/completion contract;
VCALLMS and VCALLMSR are executable in the synchronous VU0 profile. VCALLMSR reads CCR27, validates its complete instruction index in 0–511 and starts at index*8. Wire 3.0 and prior opcode IDs are unchanged. MicroMem0
bytes remain owned guest data. The independent [offline discovery/kernel pass](llvm-aot-backend.md#offline-vu0-upload-discovery-and-kernels)
associates upload-store xrefs and guarded microprogram candidates with these
records without reclassifying VU bytes as EE instructions or startup installation.

Only the EE condition bit is accepted: BC1 uses rt0–3; comparisons require the entire encoded fd/condition field zero. ABS/MOV/NEG/CVT require ft zero; SQRT requires fs zero and reads ft; accumulator-only forms require fd zero. Fixed-field violations are ReservedEncoding; uncovered formats/operations remain UnsupportedEncoding. FPR operands have bank 4/width 32/zero lane mask, direct branches have one target 32 operand, and accumulator references are implicit. FPR0 is writable. Capture all inputs before writes; branch/link/slot and exception commit rules remain the shared IR rules. COP1 branches use cost_key3, memory uses 2 and other COP1 uses 5. Canonical verification, typed text/JSON and independent wire round trips cover these schemas without claiming VU or native execution.

### Text inspection format v2

The text form is a deterministic, typed inspection representation for snapshots and line-pattern tests. It describes mutable guest registers, not host SSA values, and is not LLVM IR. The printer verifies the module before producing output. It uses LF line endings, classic-locale numeric formatting and no timestamps, host paths or process pointers. Text parsing/assembly is not implemented; wire 3.0 is the loadable binary interchange format.

```text
; ReEmotion PS2 IR text v3 (wire 3.0)
module @m1 [unit=ee, address_bits=32, source_bits=32, semantic_profile=1, timing_profile=1, required_features=1, source_image=@image1, entry=0x00100000] {
  image @image1 {
    region @r0 [address=0x00100000, physical=0x00100000, initialized=8, memory=8, zero_fill=0, flags=7, alignment=4] {
      data [address=0x00100000, image_offset=0] = bytes "\x01\x00\x02$\x00\x00\x00\x00"
    }
  }
  source_span @s0 [pc=0x00100000, bytes=8, image_offset=0, crc32c=0xe5756489]

  block %b1 [pc=0x00100000, first=0, count=1, deps=[@s0]]:
    ee.addiu gpr.r2:i64, gpr.r0:i32, simm16(1) [pc=0x00100000, word=0x24020001, cost=1]
}
```

By default the image section displays all initialized code/data bytes in chunks of at most 32 bytes. Printable ASCII stays literal; quote/backslash and CR/LF/tab are escaped; other bytes use `\xhh`. An embedded message appears as `bytes "Hello ReEmotion!\r\n\x00..."`; no symbol or string name is invented. Region fields record zero-fill without expanding thousands of zeros. These bytes are the program's memory initialization, not instruction operands. `source_span` separately records which original instruction bytes a block depends on.

`TextFormatOptions{include_data=false}` and CLI `--no-data` replace initialized-byte rows with `; data omitted (N initialized bytes)` while retaining image regions, zero-fill, dependencies and instructions. This is a text-only inspection option; verification still checks the complete image, binary emission still owns all bytes, and default snapshots are unchanged. JSON rejects the flag.

Operands retain canonical order. Registers use `gpr.rN:iW` (access width, not storage width), signed immediates use `simm16(decimal)`, unsigned immediates use `uimmW(decimal)` and direct targets use `target32(0xhhhhhhhh)`. Memory operations retain `register, base, offset` operands. Instructions include guest PC, original word and schema cost key. Source dependencies and block ownership are explicit. The module's entry field selects its initial guest PC; modules without an entry print `entry=none`. Whole-text golden tests and substring checks validate the structural printer independently of ELF paths.

## Opcode coverage and encoding matrix

This registry assigns stable IDs and records the entire **112-class static candidate set**. In each row, `word` is a numeric little-endian instruction word (memory stores its least-significant byte first), not an instruction sequence in textual byte order. `mask:value` is the canonical class test `(word & mask)==value`; operand fields are the complementary schema-defined fields. Masks are checked against encoding diagrams, not inferred from invariant bits in this build. A class test does not establish runtime reachability or all register/suboperation support.

Classifications: C=encoding-valid candidate in a sized function; A=encoding-valid assembly candidate outside sized-function coverage; Z=C plus zero-word runs that may be padding. None is a complete dynamic-coverage claim. All rows have design semantics above; interpreter/native execution support is unimplemented in this documentation change. EE/VU numbers refer to **printed manual pages**, not zero-based PDF page indices. Function names give sample provenance; ELF symbol membership alone does not prove bytes are code.

| ID | Candidate -> canonical | Unit/class | Sample PC | word | Decode mask:value | Scan count | Classification / sample symbol | Semantic basis |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |

| `0x01000001` | `abs.s` -> `ABS_S` | EE / F | `0x00148fdc` | `46006005` | `ffff003f:46000005` | 2 | C; `SDL_copysignf` | EE 342 |

| `0x01000002` | `add.s` -> `ADD_S` | EE / F | `0x0011012c` | `46010000` | `ffe0003f:46000000` | 561 | C; `SDL_ConvertStereoToMono` | EE 343 |

| `0x01000003` | `addiu` -> `ADDIU` | EE / P | `0x00100000` | `24020001` | `fc000000:24000000` | 32,984 | C; `gsKit_set_test` | EE 26 |

| `0x01000004` | `addu` -> `ADDU` | EE / P | `0x001002a0` | `00a21021` | `fc0007ff:00000021` | 11,800 | C; `gsKit_queue_exec_real.part.0` | EE 27 |

| `0x01000005` | `and` -> `AND` | EE / P | `0x001002b8` | `00641824` | `fc0007ff:00000024` | 2,369 | C; `gsKit_queue_exec_real.part.0` | EE 28 |

| `0x01000006` | `andi` -> `ANDI` | EE / P | `0x001003b4` | `30420002` | `fc000000:30000000` | 3,798 | C; `gsKit_queue_exec_real.part.0` | EE 29 |

| `0x01000007` | `bc0f` -> `BC0F` | EE / B+S | `0x00100284` | `4100fff9` | `ffff0000:41000000` | 6 | C; `gsKit_queue_exec_real.part.0` | EE 290 |

| `0x01000008` | `bc0t` -> `BC0T` | EE / B+S | `0x0010026c` | `41010008` | `ffff0000:41010000` | 18 | C; `gsKit_queue_exec_real.part.0` | EE 292 |

| `0x01000009` | `bc1f` -> `BC1F` | EE / B+F | `0x00116700` | `4500ffeb` | `ffff0000:45000000` | 165 | C; `SDL_Convert_F32_to_U16_Scalar` | EE 345 |

| `0x0100000a` | `bc1t` -> `BC1T` | EE / B+F | `0x001166d4` | `4501fff6` | `ffff0000:45010000` | 147 | C; `SDL_Convert_F32_to_U16_Scalar` | EE 347 |

| `0x0100000b` | `beq` -> `BEQ` | EE / B | `0x00100004` | `10a2003e` | `fc000000:10000000` | 20,559 | C; `gsKit_set_test` | EE 30 |

| `0x0100000c` | `bgez` -> `BGEZ` | EE / B | `0x001006b0` | `0441000e` | `fc1f0000:04010000` | 389 | C; `smod_get_mod_by_name` | EE 32 |

| `0x0100000d` | `bgezal` -> `BGEZAL` | EE / B | `0x0021d4e8` | `04110001` | `fc1f0000:04110000` | 3 | A; `_init` | EE 33 |

| `0x0100000e` | `bgtz` -> `BGTZ` | EE / B | `0x0010ce8c` | `1cc00006` | `fc1f0000:1c000000` | 373 | C; `SDL_BufferQueueDrainCallback` | EE 36 |

| `0x0100000f` | `blez` -> `BLEZ` | EE / B | `0x00104890` | `18a0003a` | `fc1f0000:18000000` | 649 | C; `audsrv_play_audio` | EE 38 |

| `0x01000010` | `bltz` -> `BLTZ` | EE / B | `0x00100514` | `0440000e` | `fc1f0000:04000000` | 897 | C; `smem_write_word.isra.0` | EE 40 |

| `0x01000011` | `bne` -> `BNE` | EE / B | `0x00100120` | `14e0ffc3` | `fc000000:14000000` | 7,595 | C; `gsKit_set_test` | EE 44 |

| `0x01000012` | `c.eq.s` -> `C_EQ_S` | EE / F | `0x0011b7d8` | `46140032` | `ffe007ff:46000032` | 84 | C; `SDL_GestureProcessEvent` | EE 349 |

| `0x01000013` | `c.le.s` -> `C_LE_S` | EE / F | `0x001166cc` | `46000836` | `ffe007ff:46000036` | 83 | C; `SDL_Convert_F32_to_U16_Scalar` | EE 351 |

| `0x01000014` | `c.lt.s` -> `C_LT_S` | EE / F | `0x0011a96c` | `4601c034` | `ffe007ff:46000034` | 146 | C; `dollarNormalize.isra.0` | EE 352 |

| `0x01000015` | `cache` -> `CACHE` | EE / S | `0x00214028` | `bd180000` | `fc000000:bc000000` | 13 | C; `loop1` | EE 298–313 |

| `0x01000016` | `cvt.s.w` -> `CVT_S_W` | EE / F | `0x001018f0` | `46800060` | `ffff003f:46800020` | 239 | C; `gsKit_clear` | EE 355 |

| `0x01000017` | `cvt.w.s` -> `CVT_W_S` | EE / F | `0x00101930` | `46000864` | `ffff003f:46000024` | 130 | C; `gsKit_clear` | EE 356 |

| `0x01000018` | `daddiu` -> `DADDIU` | EE / P | `0x00101420` | `6442081f` | `fc000000:64000000` | 222 | C; `sbv_patch_disable_prefix_check` | EE 49 |

| `0x01000019` | `daddu` -> `DADDU` | EE / P | `0x0010377c` | `0202802d` | `fc0007ff:0000002d` | 6,986 | C; `gsKit_texture_send` | EE 50 |

| `0x0100001a` | `di` -> `DI` | EE / S | `0x00216358` | `42000039` | `ffffffff:42000039` | 1 | C; `DIntr` | EE 314 |

| `0x0100001b` | `div` -> `DIV` | EE / H | `0x00102978` | `0043001a` | `fc00ffff:0000001a` | 83 | C; `gsKit_init_screen` | EE 51 |

| `0x0100001c` | `div.s` -> `DIV_S` | EE / F | `0x001140a0` | `4616c603` | `ffe0003f:46000003` | 83 | C; `SDL_ResampleAudio` | EE 357 |

| `0x0100001d` | `divu` -> `DIVU` | EE / H | `0x00114f94` | `00a4001b` | `fc00ffff:0000001b` | 65 | C; `SDL_BuildAudioCVT` | EE 53 |

| `0x0100001e` | `dsll` -> `DSLL` | EE / P | `0x00100024` | `00084478` | `ffe0003f:00000038` | 6,840 | C; `gsKit_set_test` | EE 54 |

| `0x0100001f` | `dsll32` -> `DSLL32` | EE / P | `0x00100088` | `0005173c` | `ffe0003f:0000003c` | 2,829 | C; `gsKit_set_test` | EE 55 |

| `0x01000020` | `dsllv` -> `DSLLV` | EE / P | `0x001c76f0` | `00821014` | `fc0007ff:00000014` | 21 | C; `SDL_LoadBMP_RW` | EE 56 |

| `0x01000021` | `dsra` -> `DSRA` | EE / P | `0x00116d30` | `000421fb` | `ffe0003f:0000003b` | 11 | C; `SDL_MixAudioFormat` | EE 57 |

| `0x01000022` | `dsra32` -> `DSRA32` | EE / P | `0x00109a08` | `0004203f` | `ffe0003f:0000003f` | 297 | C; `SDLTest_TextWindowCreate` | EE 58 |

| `0x01000023` | `dsrav` -> `DSRAV` | EE / P | `0x001cd79c` | `00621017` | `fc0007ff:00000017` | 2 | C; `next_is_type_qual.isra.0` | EE 59 |

| `0x01000024` | `dsrl` -> `DSRL` | EE / P | `0x00130194` | `0002fa3a` | `ffe0003f:0000003a` | 303 | C; `SDL_JoystickOpen` | EE 60 |

| `0x01000025` | `dsrl32` -> `DSRL32` | EE / P | `0x0010013c` | `0005283e` | `ffe0003f:0000003e` | 4,233 | C; `gsKit_set_test` | EE 61 |

| `0x01000026` | `dsrlv` -> `DSRLV` | EE / P | `0x001143b4` | `00821016` | `fc0007ff:00000016` | 37 | C; `SDL_SupportedAudioFormat` | EE 62 |

| `0x01000027` | `dsubu` -> `DSUBU` | EE / P | `0x0010d92c` | `0045102f` | `fc0007ff:0000002f` | 106 | C; `open_audio_device` | EE 64 |

| `0x01000028` | `ei` -> `EI` | EE / S | `0x0013dea4` | `42000038` | `ffffffff:42000038` | 6 | C; `vsync_handler` | EE 315 |

| `0x01000029` | `j` -> `J` | EE / B | `0x00101004` | `0808533e` | `fc000000:08000000` | 1,157 | C; `PowerOffThread` | EE 65 |

| `0x0100002a` | `jal` -> `JAL` | EE / B | `0x001003ec` | `0c084fbc` | `fc000000:0c000000` | 9,995 | C; `_main` | EE 66 |

| `0x0100002b` | `jalr` -> `JALR` | EE / B | `0x00100c14` | `0320f809` | `fc1f07ff:00000009` | 523 | C; `PowerOff_ee_rpc_handler` | EE 67 |

| `0x0100002c` | `jr` -> `JR` | EE / B | `0x001000f8` | `03e00008` | `fc1fffff:00000008` | 4,210 | C; `gsKit_set_test` | EE 68 |

| `0x0100002d` | `lb` -> `LB` | EE / M | `0x001007b0` | `8065ffff` | `fc000000:80000000` | 897 | C; `smod_get_mod_by_name` | EE 69 |

| `0x0100002e` | `lbu` -> `LBU` | EE / M | `0x0010001c` | `90c80007` | `fc000000:90000000` | 9,037 | C; `gsKit_set_test` | EE 70 |

| `0x0100002f` | `ld` -> `LD` | EE / M | `0x00100058` | `dce50000` | `fc000000:dc000000` | 12,249 | C; `gsKit_set_test` | EE 71 |

| `0x01000030` | `ldl` -> `LDL` | EE / M | `0x00106710` | `68470007` | `fc000000:68000000` | 70 | C; `pte_threadDestroyCommon.part.0` | EE 72 |

| `0x01000031` | `ldr` -> `LDR` | EE / M | `0x00106724` | `6c470000` | `fc000000:6c000000` | 70 | C; `pte_threadDestroyCommon.part.0` | EE 74 |

| `0x01000032` | `lh` -> `LH` | EE / M | `0x001029c4` | `86040000` | `fc000000:84000000` | 273 | C; `gsKit_init_screen` | EE 76 |

| `0x01000033` | `lhu` -> `LHU` | EE / M | `0x00100750` | `9622000c` | `fc000000:94000000` | 825 | C; `smod_get_mod_by_name` | EE 77 |

| `0x01000034` | `lq` -> `LQ` | EE / M | `0x0021956c` | `78900000` | `fc000000:78000000` | 11 | C; `longjmp` | EE 141 |

| `0x01000035` | `lui` -> `LUI` | EE / P | `0x0010010c` | `3c080002` | `ffe00000:3c000000` | 8,557 | C; `gsKit_set_test` | EE 78 |

| `0x01000036` | `lw` -> `LW` | EE / M | `0x00100008` | `8c860070` | `fc000000:8c000000` | 24,685 | C; `gsKit_set_test` | EE 79 |

| `0x01000037` | `lwc1` -> `LWC1` | EE / M+F | `0x001018e0` | `c620003c` | `fc000000:c4000000` | 1,689 | C; `gsKit_clear` | EE 358 |

| `0x01000038` | `lwl` -> `LWL` | EE / M | `0x0010fbc0` | `8887001b` | `fc000000:88000000` | 381 | C; `SDL_ConvertMonoToStereo` | EE 80 |

| `0x01000039` | `lwr` -> `LWR` | EE / M | `0x0010fbc4` | `98870018` | `fc000000:98000000` | 381 | C; `SDL_ConvertMonoToStereo` | EE 82 |

| `0x0100003a` | `lwu` -> `LWU` | EE / M | `0x00104464` | `9caf000c` | `fc000000:9c000000` | 104 | C; `gsKit_prim_list_triangle_goraud_texture_uv_3d` | EE 84 |

| `0x0100003b` | `madd` -> `MADD` | EE / H | `0x0011410c` | `71e30000` | `fc0007ff:70000000` | 53 | C; `SDL_ResampleAudio` | EE 142 |

| `0x0100003c` | `mfc0` -> `MFC0` | EE / S | `0x00211b88` | `40026000` | `ffe007ff:40000000` | 18 | C; `nanosleep` | EE 318 |

| `0x0100003d` | `mfc1` -> `MFC1` | EE / F | `0x00101944` | `44070800` | `ffe007ff:44000000` | 163 | C; `gsKit_clear` | EE 364 |

| `0x0100003e` | `mfhi` -> `MFHI` | EE / H | `0x00113fc8` | `00001010` | `ffff07ff:00000010` | 115 | C; `SDL_ResampleAudio` | EE 85 |

| `0x0100003f` | `mflo` -> `MFLO` | EE / H | `0x00102984` | `00001812` | `ffff07ff:00000012` | 248 | C; `gsKit_init_screen` | EE 86 |

| `0x01000040` | `mov.s` -> `MOV_S` | EE / F | `0x00116c18` | `46000506` | `ffff003f:46000006` | 346 | C; `SDL_MixAudioFormat` | EE 366 |

| `0x01000041` | `movn` -> `MOVN` | EE / P | `0x00101908` | `0242f80b` | `fc0007ff:0000000b` | 278 | C; `gsKit_clear` | EE 87 |

| `0x01000042` | `movz` -> `MOVZ` | EE / P | `0x00101954` | `0128380a` | `fc0007ff:0000000a` | 805 | C; `gsKit_clear` | EE 88 |

| `0x01000043` | `mtc0` -> `MTC0` | EE / S | `0x002166e4` | `40836000` | `ffe007ff:40800000` | 8 | C; `GetSyscallHandler` | EE 328 |

| `0x01000044` | `mtc1` -> `MTC1` | EE / F | `0x00101970` | `44880800` | `ffe007ff:44800000` | 393 | C; `gsKit_clear` | EE 371 |

| `0x01000045` | `mtlo` -> `MTLO` | EE / H | `0x00114104` | `00400013` | `fc1fffff:00000013` | 33 | C; `SDL_ResampleAudio` | EE 90 |

| `0x01000046` | `mul.s` -> `MUL_S` | EE / F | `0x00101910` | `46000842` | `ffe0003f:46000002` | 752 | C; `gsKit_clear` | EE 372 |

| `0x01000047` | `mult` -> `MULT` | EE / H | `0x00100d3c` | `00431018` | `fc0007ff:00000018` | 3,271 | C; `gsKit_texture_size` | EE 154 (also 91) |

| `0x01000048` | `multu` -> `MULTU` | EE / H | `0x001e5bd8` | `00440019` | `fc0007ff:00000019` | 9 | C; `__muldf3` | EE 156 (also 92) |

| `0x01000049` | `neg.s` -> `NEG_S` | EE / F | `0x00148fe8` | `46000007` | `ffff003f:46000007` | 26 | C; `SDL_copysignf` | EE 374 |

| `0x0100004a` | `nor` -> `NOR` | EE / P | `0x0011a0a0` | `00031827` | `fc0007ff:00000027` | 58 | C; `SDL_EventState` | EE 93 |

| `0x0100004b` | `or` -> `OR` | EE / P | `0x0010005c` | `00aa2825` | `fc0007ff:00000025` | 24,057 | C; `gsKit_set_test` | EE 94 |

| `0x0100004c` | `ori` -> `ORI` | EE / P | `0x00100010` | `3409ffff` | `fc000000:34000000` | 1,049 | C; `gsKit_set_test` | EE 95 |

| `0x0100004d` | `plzcw` -> `PLZCW` | EE / P | `0x00104374` | `7040c804` | `fc1f07ff:70000004` | 2 | C; `gsKit_prim_list_triangle_goraud_texture_uv_3d` | EE 215 |

| `0x0100004e` | `pmfhl.lw` -> `PMFHL_LW` | EE / H | `0x001e6444` | `70001030` | `ffff07ff:70000030` | 1 | C; `__muldi3` | EE 228 |

| `0x0100004f` | `qmtc2` -> `QMTC2` | EE / V | `0x001c9ac4` | `48a20800` | `ffe007fe:48a00000` | 1 | C; `init_mx4sio_driver` | VU 238 |

| `0x01000050` | `sb` -> `SB` | EE / M | `0x00100100` | `a0c50007` | `fc000000:a0000000` | 2,639 | C; `gsKit_set_test` | EE 97 |

| `0x01000051` | `sd` -> `SD` | EE / M | `0x00100060` | `fce50000` | `fc000000:fc000000` | 8,287 | C; `gsKit_set_test` | EE 98 |

| `0x01000052` | `sdl` -> `SDL` | EE / M | `0x00100710` | `b0470007` | `fc000000:b0000000` | 59 | C; `smod_get_mod_by_name` | EE 99 |

| `0x01000053` | `sdr` -> `SDR` | EE / M | `0x00100714` | `b4470000` | `fc000000:b4000000` | 59 | C; `smod_get_mod_by_name` | EE 101 |

| `0x01000054` | `sh` -> `SH` | EE / M | `0x00101c60` | `a4c00000` | `fc000000:a4000000` | 701 | C; `gsKit_set_clamp` | EE 103 |

| `0x01000055` | `sll` -> `SLL` | EE / P | `0x00100040` | `00000000` | `ffe0003f:00000000` | 37,285 | Z; `gsKit_set_test` | EE 104 |

| `0x01000056` | `sllv` -> `SLLV` | EE / P | `0x00104384` | `012f7804` | `fc0007ff:00000004` | 1,293 | C; `gsKit_prim_list_triangle_goraud_texture_uv_3d` | EE 105 |

| `0x01000057` | `slt` -> `SLT` | EE / P | `0x00101900` | `0248102a` | `fc0007ff:0000002a` | 1,257 | C; `gsKit_clear` | EE 106 |

| `0x01000058` | `slti` -> `SLTI` | EE / P | `0x00100cac` | `28840011` | `fc000000:28000000` | 651 | C; `gsKit_texture_size` | EE 107 |

| `0x01000059` | `sltiu` -> `SLTIU` | EE / P | `0x00100c30` | `2cc20015` | `fc000000:2c000000` | 1,659 | C; `gsKit_texture_size` | EE 108 |

| `0x0100005a` | `sltu` -> `SLTU` | EE / P | `0x00100020` | `00e9382b` | `fc0007ff:0000002b` | 1,172 | C; `gsKit_set_test` | EE 109 |

| `0x0100005b` | `sq` -> `SQ` | EE / M | `0x001010f8` | `7c400000` | `fc000000:7c000000` | 12 | C; `__start` | EE 287 |

| `0x0100005c` | `sqc2` -> `SQC2` | EE / M+V | `0x001c9ad8` | `fba10000` | `fc000000:f8000000` | 1 | C; `init_mx4sio_driver` | VU 239 |

| `0x0100005d` | `sqrt.s` -> `SQRT_S` | EE / F | `0x001490e4` | `460c0004` | `ffe0f83f:46000004` | 1 | C; `SDL_sqrtf` | EE 376 |

| `0x0100005e` | `sra` -> `SRA` | EE / P | `0x00100b70` | `00031c03` | `ffe0003f:00000003` | 1,536 | C; `slib_get_exp_lib.constprop.0` | EE 110 |

| `0x0100005f` | `srav` -> `SRAV` | EE / P | `0x00109608` | `00621007` | `fc0007ff:00000007` | 56 | C; `SDLTest_DrawCharacter` | EE 111 |

| `0x01000060` | `srl` -> `SRL` | EE / P | `0x00100abc` | `00041082` | `ffe0003f:00000002` | 1,971 | C; `slib_get_exp_lib.constprop.0` | EE 112 |

| `0x01000061` | `srlv` -> `SRLV` | EE / P | `0x001460c8` | `01b46806` | `fc0007ff:00000006` | 1,974 | C; `SDL_SW_BlitTriangle` | EE 113 |

| `0x01000062` | `sub.s` -> `SUB_S` | EE / F | `0x001140a4` | `4618a681` | `ffe0003f:46000001` | 278 | C; `SDL_ResampleAudio` | EE 377 |

| `0x01000063` | `subu` -> `SUBU` | EE / P | `0x001018ac` | `03a2e823` | `fc0007ff:00000023` | 2,562 | C; `gsKit_clear` | EE 115 |

| `0x01000064` | `sw` -> `SW` | EE / M | `0x0010006c` | `ac4a001c` | `fc000000:ac000000` | 15,088 | C; `gsKit_set_test` | EE 116 |

| `0x01000065` | `swc1` -> `SWC1` | EE / M+F | `0x0010fc00` | `e440000c` | `fc000000:e4000000` | 804 | C; `SDL_ConvertMonoToStereo` | EE 379 |

| `0x01000066` | `swl` -> `SWL` | EE / M | `0x0010fc1c` | `a882001b` | `fc000000:a8000000` | 177 | C; `SDL_ConvertMonoToStereo` | EE 117 |

| `0x01000067` | `swr` -> `SWR` | EE / M | `0x0010fc20` | `b8820018` | `fc000000:b8000000` | 177 | C; `SDL_ConvertMonoToStereo` | EE 119 |

| `0x01000068` | `sync` -> `SYNC_L` | EE / S | `0x00100264` | `0000000f` | `fffffc3f:0000000f` | 39 | C; `gsKit_queue_exec_real.part.0` | EE 121 |

| `0x01000069` | `sync.p` -> `SYNC_P` | EE / S | `0x00100268` | `0000040f` | `fffffc3f:0000040f` | 16 | C; `gsKit_queue_exec_real.part.0` | EE 121 |

| `0x0100006a` | `syscall` -> `SYSCALL` | EE / S | `0x0010113c` | `0000000c` | `fc00003f:0000000c` | 59 | C; `__start` | EE 122 |

| `0x0100006b` | `teq` -> `TEQ` | EE / S | `0x0010297c` | `006001f4` | `fc00003f:00000034` | 154 | C; `gsKit_init_screen` | EE 123 |

| `0x0100006c` | `vdiv` -> `VDIV` | EE / V | `0x001c9ac8` | `4a010bbc` | `fe0007ff:4a0003bc` | 2 | C; `init_mx4sio_driver` | VU 252; 129 |

| `0x0100006d` | `vmulq.xyzw` -> `VMULQ` | EE / V | `0x001c9ad4` | `4be0085c` | `fe1f003f:4a00001c` | 1 | C; `init_mx4sio_driver` | VU 298 |

| `0x0100006e` | `vwaitq` -> `VWAITQ` | EE / V | `0x001c9acc` | `4a0003bf` | `ffffffff:4a0003bf` | 1 | C; `init_mx4sio_driver` | VU 323 |

| `0x0100006f` | `xor` -> `XOR` | EE / P | `0x00114ff4` | `02372026` | `fc0007ff:00000026` | 122 | C; `SDL_BuildAudioCVT` | EE 135 |

| `0x01000070` | `xori` -> `XORI` | EE / P | `0x001002e4` | `38420001` | `fc000000:38000000` | 154 | C; `gsKit_queue_exec_real.part.0` | EE 136 |

`sync`/`sync.p` accept all five stype bits but their class masks distinguish bit 4; low stype bits are retained, not invented as new semantics. The PMFHL row fixes fmt to LW; other fmt values are distinct future definitions. QMTC2 permits the encoded interlock bit. VDIV retains both component selectors; VMULQ retains all four mask bits even though only `.xyzw` occurs here. SLL's sample is zero and may also serve as executed NOP; opcode-wide counts cannot partition all zero words into instruction/padding without CFG evidence.

The three BGEZAL samples occur outside sized-function coverage; the listed `_init` encoding `0x04110001` is a real link branch, not an alias or zero fill. Aliases `dli`, `negu`, `dnegu` are folded into ORI/SUBU/DSUBU counts. No extra opcode is created for `move`, `nop` or a disassembler's numeric-register naming convention. Embedded IRX/data bytes are excluded from EE `.text` inventory and kept in the initial guest image.

## Sources and semantic authority

The instruction tables and numeric/flag contracts are based on primary hardware manuals. IR IDs, wire encoding, package metadata, cost profiles and Runtime interfaces are ReEmotion design decisions.

- [EE Core Instruction Set Manual, version 6.0](https://docs.alexrp.com/mips/ee_insns.pdf): encoding diagrams, integer/MMI, COP0/cache, FPU instruction effects; printed pages cited in the matrix. MULT/MULTU use EE three-operand forms, not only the base MIPS forms.
- [EE Core User's Manual, version 6.0](https://github.com/DarrenRainey/PS2-Programming-Docs/blob/master/EE_Core_Users_Manual.pdf): register/control/address/exception architecture; Status pages 73–74, Wired 68, TagLo 86, FPU format/rounding pages 155–165.
- [VU User's Manual, version 6.0](https://github.com/DarrenRainey/PS2-Programming-Docs/blob/master/VU_Users_Manual.pdf): VU numeric and flag behavior (pages 39–42), paired microprogram extension requirements, DIV page 129, MULq page 109, and EE macro pages cited in the matrix.
- [GCC documentation for 128-bit integers](https://gcc.gnu.org/onlinedocs/gcc/_005f_005fint128.html): host implementation extension; it defines storage availability, not PS2 arithmetic semantics.

For secondary behavior comparison, inspect the pinned local Play! files `Source/MA_MIPSIV.cpp`, `Source/ee/MA_EE.cpp`, `Source/COP_FPU.cpp`, `Source/ee/COP_VU.cpp` and `Source/ee/VUShared.cpp`. Play! is not a normative ISA source or a product runtime dependency. Changes to its approximation strategy do not change this IR contract.

Remaining implementation decisions include exact helper algorithms/conformance fixtures for documented arithmetic circuit differences, a cache-accurate service implementation, loader integration and formal recovery extensions to the implemented [container 3.25 metadata/relocation contract](host-elf.md), extended VU schemas, and reactivation of the [deferred IOP proposal](pending/iop-execution.md). They do not remove first-revision opcode definitions. Track their implementation and validation status explicitly rather than broadening a static “covered” label into a compatibility promise.

### Synchronous COP2 execution binding

CTC2/CFC2/VCALLMS/VCALLMSR retain their existing canonical IDs/operands, cost_key6 and
wire 3.0. Context bits 10/11 bind/enable COP2 access; unknown is Unsupported and
disabled reports precise CoprocessorUnusable before effects. The interpreter
accepts an explicit Cop2Access owner binding and rejects disagreement with context.
CTC2/CFC2 support VI and selected special registers according to the
[CCR contract](vu-execution.md#vu0-ccr-and-register-start-contract). FBRST accepts
only 0/2; reserved and VU1 registers remain Unsupported. Interlock0/1 is passed without
loss. CFC2 uses W32 and always invokes access for r0. VCALLMS starts imm15*8,
finishes VU0 synchronously and then retires its EE instruction once. If it is an
EE delay slot, capture remains from before the slot call; successful completion
uses the saved target. Failures do not retire EE or replay committed VU pairs.
SYNC_L retires as an ordering no-op in this serialized functional profile.
QMFC2/QMTC2 preserve their existing IDs and full 128 raw operands. LQC2 appends
ID0x0100009b; SQC2 uses its allocated ID0x0100005c. Both use `(VF128/mask 15,
GPR64 base, signed 16 offset)`, cost_key2, primary masks
`fc000000:d8000000` and `fc000000:f8000000`. These canonical records keep
wire 3.0 unchanged. Their interpreter/native execution checks COP2 access first,
uses 16-byte alignment faults and preserves raw bits without numeric conversion.
QMFC2 replaces the whole GPR rather than preserving its upper half. Failed
LQC2 vector write after a successful memory read is terminal, preventing replay
of a potentially effectful read. See the context-free signatures 13/14 in the
[ABI contract](aot-runtime-abi.md#synchronous-vu0-service-abi).
[VU execution](vu-execution.md#synchronous-ee-upload-and-vu0-services) owns reset,
backing, restricted numeric/execution semantics and terminal partial failures.

### Graphical Hello frontend extension

The original IDs BC0F/T(0x01000007/08), MADD(0x0100003b), PLZCW(0x0100004d),
PMFHL_LW(0x0100004e) and TEQ(0x0100006b) now have decoder, canonical verifier,
wire 3.0 and text support. Their operand schemas and effects remain those in
the original inventory above. TEQ code 10 accepts all ten bits; BC0 targets use
B32 PC-relative wrap and retain a separate slot dependency. Legal uncovered
BC0 likely forms remain Unsupported rather than Reserved. All five PMFHL modes are now implemented; other mode values are reserved.
Fixed-field violations in supported classes remain reserved encodings.

There are384 frontend classes and 383 executable interpreter/native classes.
See [SDL EE coverage](llvm-aot-backend.md#sdl-hello-ee-instruction-coverage) for
execution boundaries and validation evidence. Full graphical-ELF lifting does
not imply HLE kernel, DMAC, SIF/IOP or GS support.


## Complete MMI and SA execution

The decoder, canonical verifier/lifter, independent-IR interpreter, current-memory
interpreter and native backend implement the 107 operations below. Fourteen IDs
already existed; the 93 additions append0x0100010c..0x01000168. MTSA gains execution
support under the functional SA convention. The full EE registry has 384 decode
classes and 383 application execution classes; ERET remains unsupported. Wire 3.0,
This EE change preserves public context/Runtime layouts; the current container
revision is documented separately in [host ELF](host-elf.md).

`include/reemotion/ps2/ee_mmi.def` is the architectural registry for encoding,
operand schema, implicit effects and new weighted costs. It is not a generic
raw-word execution operation: every canonical record has its own stable opcode
and verified typed operands. `src/aot/stub/ee_mmi.h` contains the shared C semantics.
The interpreter calls them directly; native code sees their bitcode definitions.
Lowering translates operand references and records the exact GPR write set.
Helpers remain ordinary inline and make no Runtime imports or memory accesses.

### Operand and commit rules

In the table, `d/s/t` denote explicit GPR operands, B/H/W mean 8/16/32-bit
little-endian lanes, and numbered lane 0 is the least significant lane. Unless
marked scalar, sources and destinations are128-bit. Canonical `rrr` order is
`d,s,t`, except PSLLVW/PSRLVW/PSRAVW use assembler order `d,data,count` (encoded
rd,rt,rs). Unary operations use `d,t`; PLZCW uses `d,s`, both 64-bit. Scalar
multiply/add uses `d:64,s:32,t:32`; scalar pipeline 1 division uses`s:32,t:32`.
Pipeline1 transfers and MFSA/MTSA use 64-bit operands. Immediate packed shifts
use`d:128,t:128,uimm5`; MTSAB/MTSAH use`s:32,uimm16` with only the specified low
immediate bits contributing. PMFHL modes have distinct IDs and canonical names
`pmfhl.lw/.uw/.slw/.lh/.sh`; PMTHL is`pmthl.lw`.

Capture every source, implicit accumulator and SA value before writeback,
including overlapping operands. Packed destinations overwrite all 128 bits.
Scalar results replace low 64 and preserve high 64; W32 results sign-extend into
low 64. Reads of r0 are zero; writes discard only the GPR result, retaining HI/LO
or SA effects. No operation changes FCSR, VU flags, guest memory or delayed
control state, and none raises integer overflow/division exceptions. There is
no instruction-local partial commit. An absent required HI/LO bank returns
Unsupported before effects or retirement. A normal/delay-slot instruction retires
and is charged exactly once by the existing control-flow/quota machinery.

`accR/accW` below mean the four HI/LO64 fields as a logical 128-bit LO and 128-bit
HI bank; source and destination subfields follow the rules below. SA is always
part of the EE context. Reserved fixed fields and unsupported PMFHL/PMTHL modes
are rejected by the decoder; unrelated uncovered encodings stay Unsupported.

### Arithmetic and permutation rules

- PADD/PSUB wrap per lane. PADDS/PSUBS clamp to the signed lane bounds;
  PADDU/PSUBU clamp to 0..2^width-1. PADSBH subtracts in halfwords 0..3 and adds
  in 4..7. PCGT uses signed comparison, PCEQ bit equality, and both produce all
  ones or zero per lane. PMAX/PMIN are signed; PABS clamps abs(INT_MIN) to INT_MAX.
- PAND/POR/PXOR/PNOR operate on full bit patterns. PEXTL/PEXTU interleave the
  lower/upper source halves, t first then s. PPAC selects even lanes from t
  then s. PEXT5 expands RGB5A1 into byte positions 3..7/11..15/19..23/31;
  PPAC5 selects those fields back, clearing unused bits.
- PCPYLD concatenates low 64(s):low 64(t); PCPYUD concatenates
  high 64(t):high 64(s). PINTH interleaves t.halfword 0..3 with s.halfword 4..7;
  PINTEH interleaves even halfwords of t and s. Within each 64-bit group,
  PEXEH exchanges halfwords 0/2, PEXCH1/2, PREVH reverses four halfwords, and
  PCPYH replicates its lowest halfword. PEXEW exchanges words 0/2, PEXCW1/2,
  and PROT3W selects words 1,2,0,3.
- PSLL/PSRL/PSRA perform lane-local shifts; halfword counts mask to 15 and
  word counts to 31. PS*VW takes word lanes 0/2 from the data and count operands,
  masks each count to 31, and sign-extends each resulting word into its64-bit
  destination lane. Arithmetic right shifts explicitly fill sign bits.
- PMULTW/PMULTUW produce two 64-bit products from word lanes 0/2, also writing
  sign-extended low/high 32 halves into LO/HI64 slots. PMADDW/PMADDUW/PMSUBW
  combine each product with `(HI.word[2*i]<<32)|LO.word[2*i]`, modulo 64 bits,
  before the same destination/accumulator writeback. The word-product families
  retain the manual's sign-extended-word input precondition, including unsigned
  variants; outside that domain this
  implementation deterministically uses low 32, without a hardware claim.
- PMULTH produces eight signed 16x16 products. Products0/1,4/5 populate LO
  words 0/1,2/3; products 2/3,6/7 populate HI in the same order. PMADDH/PMSUBH
  add/subtract modulo 32 into those words. PHMADH sums each adjacent product
  pair; PHMSBH subtracts the even product from the odd. The GPR result selects
  LO.word 0,HI.word 0,LO.word 2,HI.word 2. For horizontal operations the manual
  leaves odd accumulator words undefined: the deterministic selected rule is
  odd products for PHMADH and complemented odd products for PHMSBH, matching
  the inspected PCSX2 convention. Play! clears these words instead.
- PDIVW/PDIVUW divide signed/unsigned word lanes 0/2, storing sign-extended
  quotient/remainder in LO/HI64 slots. PDIVBW divides all four signed word
  lanes by the signed lowest halfword of t and stores four 32-bit results in
  LO/HI. DIV1/DIVU1 use scalar bank 1. Zero divisor and INT_MIN/-1 use the
  existing `divzero-r5900-conventional-v1` rule, with guarded host division.
- MADD/MADDU/MADD1/MADDU1 combine the signed/unsigned word product with the
  selected scalar accumulator modulo 64. MULT1/MULTU1 omit accumulation.
  LO/HI halves and destination word sign-extend; the other bank is preserved.
  PLZCW independently counts redundant sign bits in the low two words.
- PMFHI/PMFLO and PMTHI/PMTLO transfer full 128-bit banks. PMTHL.LW replaces
  only LO words 0/2 from source 0/2 and HI words 0/2 from source 1/3; odd words
  are preserved. PMFHL.LW reads those even words; .UW reads odd words in the
  same alternating LO,HI order. .SLW reconstructs each signed 64 accumulator,
  clamps to signed 32, then sign-extends each 64-bit result. .LH selects the
  low 16 of each accumulator word in LO0,LO1,HI0,HI1,LO2,LO3,HI2,HI3 order;
  .SH signed-clamps each 32-bit word to 16 instead of truncating.

The mathematical PMADDW/PMSUBW rule follows manual pp220/241, including carry
between product halves. PCSX2's interpreter contains additional multiply-error
corrections that differ from this rule; they are not adopted as a hardware
specification. This increment establishes functional policy consistency, not
physical EE validation or undocumented multiplication-error reproduction.

### SA functional representation

SA is opaque in the hardware programming contract: MFSA values are saved and
later restored by MTSA, rather than interpreted by guest software. The selected
functional representation is a byte count 0..15, consistent with PCSX2 and
Play!'s visible MFSA convention. MTSAB computes`(low32(s)^imm16)&15`;
MTSAH computes`((low32(s)^imm16)&7)*2`. MFSA copies that representation into
low 64; MTSA restores its low 4 bits. Arbitrary MTSA inputs have no hardware
conformance claim. QFSRV logically shifts the 256-bit concatenation s:t right
by`SA*8`, selecting low 128. SA0 selects t without a host shift by 128.

Pipeline hazards are not cycle simulated. The homebrew places three NOPs at SA
and result observation boundaries to respect documented separation. SA survives
blocks, Runtime handoffs and delayed control like other context fields. Changing
SA in a branch slot commits only when the slot completes. MFSA/MTSA and QFSRV
use the same representation in native and both interpreter entrypoints.

### Stable opcode and effect registry

Encoding/mask columns describe fixed fields; variable operands occupy all other
bits. Costs below are three-bit fixed-point policy 2 estimates, not measured
latencies. Existing cost assignments are retained; new packed ordinary,
multiply and divide classes use 14,24 and 176 units respectively. These weights
are consumed by the existing quota Pass, never by arithmetic helpers.

| Opcode | Stable ID | Encoding / fixed mask | Schema | Writes / implicit reads | New/default fp8 weight |
| --- | --- | --- | --- | --- | --- |
| MADD | `0x0100003b` | `0x70000000/0xfc0007ff` | scalar | d,accR,accW | 16 |
| MADDU | `0x0100010c` | `0x70000001/0xfc0007ff` | scalar | d,accR,accW | 16 |
| PLZCW | `0x0100004d` | `0x70000004/0xfc1f07ff` | unary | d | 9 |
| MFHI1 | `0x01000079` | `0x70000010/0xffff07ff` | read | d,accR | 9 |
| MTHI1 | `0x0100007f` | `0x70000011/0xfc1fffff` | write | accW | 9 |
| MFLO1 | `0x0100007a` | `0x70000012/0xffff07ff` | read | d,accR | 9 |
| MTLO1 | `0x01000080` | `0x70000013/0xfc1fffff` | write | accW | 9 |
| MULT1 | `0x0100007b` | `0x70000018/0xfc0007ff` | scalar | d,accR,accW | 16 |
| MULTU1 | `0x0100007c` | `0x70000019/0xfc0007ff` | scalar | d,accR,accW | 16 |
| DIV1 | `0x01000077` | `0x7000001a/0xfc00ffff` | div | accW | 112 |
| DIVU1 | `0x01000078` | `0x7000001b/0xfc00ffff` | div | accW | 112 |
| MADD1 | `0x0100010d` | `0x70000020/0xfc0007ff` | scalar | d,accR,accW | 16 |
| MADDU1 | `0x0100010e` | `0x70000021/0xfc0007ff` | scalar | d,accR,accW | 16 |
| PMFHL_LW | `0x0100004e` | `0x70000030/0xffff07ff` | read | d,accR | 9 |
| PMFHL_UW | `0x0100010f` | `0x70000070/0xffff07ff` | read | d,accR | 14 |
| PMFHL_SLW | `0x01000110` | `0x700000b0/0xffff07ff` | read | d,accR | 14 |
| PMFHL_LH | `0x01000111` | `0x700000f0/0xffff07ff` | read | d,accR | 14 |
| PMFHL_SH | `0x01000112` | `0x70000130/0xffff07ff` | read | d,accR | 14 |
| PMTHL_LW | `0x01000113` | `0x70000031/0xfc1fffff` | write | accR,accW | 14 |
| PSLLH | `0x01000114` | `0x70000034/0xffe0003f` | shift | d | 14 |
| PSRLH | `0x01000115` | `0x70000036/0xffe0003f` | shift | d | 14 |
| PSRAH | `0x01000116` | `0x70000037/0xffe0003f` | shift | d | 14 |
| PSLLW | `0x01000117` | `0x7000003c/0xffe0003f` | shift | d | 14 |
| PSRLW | `0x01000118` | `0x7000003e/0xffe0003f` | shift | d | 14 |
| PSRAW | `0x01000119` | `0x7000003f/0xffe0003f` | shift | d | 14 |
| PADDW | `0x0100011a` | `0x70000008/0xfc0007ff` | rrr | d | 14 |
| PSUBW | `0x0100011b` | `0x70000048/0xfc0007ff` | rrr | d | 14 |
| PCGTW | `0x0100011c` | `0x70000088/0xfc0007ff` | rrr | d | 14 |
| PMAXW | `0x0100011d` | `0x700000c8/0xfc0007ff` | rrr | d | 14 |
| PADDH | `0x0100011e` | `0x70000108/0xfc0007ff` | rrr | d | 14 |
| PSUBH | `0x0100011f` | `0x70000148/0xfc0007ff` | rrr | d | 14 |
| PCGTH | `0x01000120` | `0x70000188/0xfc0007ff` | rrr | d | 14 |
| PMAXH | `0x01000121` | `0x700001c8/0xfc0007ff` | rrr | d | 14 |
| PADDB | `0x01000122` | `0x70000208/0xfc0007ff` | rrr | d | 14 |
| PSUBB | `0x01000123` | `0x70000248/0xfc0007ff` | rrr | d | 14 |
| PCGTB | `0x01000124` | `0x70000288/0xfc0007ff` | rrr | d | 14 |
| PADDSW | `0x01000125` | `0x70000408/0xfc0007ff` | rrr | d | 14 |
| PSUBSW | `0x01000126` | `0x70000448/0xfc0007ff` | rrr | d | 14 |
| PEXTLW | `0x01000127` | `0x70000488/0xfc0007ff` | rrr | d | 14 |
| PPACW | `0x01000128` | `0x700004c8/0xfc0007ff` | rrr | d | 14 |
| PADDSH | `0x01000129` | `0x70000508/0xfc0007ff` | rrr | d | 14 |
| PSUBSH | `0x0100012a` | `0x70000548/0xfc0007ff` | rrr | d | 14 |
| PEXTLH | `0x0100012b` | `0x70000588/0xfc0007ff` | rrr | d | 14 |
| PPACH | `0x0100012c` | `0x700005c8/0xfc0007ff` | rrr | d | 14 |
| PADDSB | `0x0100012d` | `0x70000608/0xfc0007ff` | rrr | d | 14 |
| PSUBSB | `0x0100012e` | `0x70000648/0xfc0007ff` | rrr | d | 14 |
| PEXTLB | `0x0100012f` | `0x70000688/0xfc0007ff` | rrr | d | 14 |
| PPACB | `0x01000130` | `0x700006c8/0xfc0007ff` | rrr | d | 14 |
| PEXT5 | `0x01000131` | `0x70000788/0xffe007ff` | unary | d | 14 |
| PPAC5 | `0x01000132` | `0x700007c8/0xffe007ff` | unary | d | 14 |
| PABSW | `0x01000133` | `0x70000068/0xffe007ff` | unary | d | 14 |
| PCEQW | `0x01000134` | `0x700000a8/0xfc0007ff` | rrr | d | 14 |
| PMINW | `0x01000135` | `0x700000e8/0xfc0007ff` | rrr | d | 14 |
| PADSBH | `0x01000136` | `0x70000128/0xfc0007ff` | rrr | d | 14 |
| PABSH | `0x01000137` | `0x70000168/0xffe007ff` | unary | d | 14 |
| PCEQH | `0x01000138` | `0x700001a8/0xfc0007ff` | rrr | d | 14 |
| PMINH | `0x01000139` | `0x700001e8/0xfc0007ff` | rrr | d | 14 |
| PCEQB | `0x0100013a` | `0x700002a8/0xfc0007ff` | rrr | d | 14 |
| PADDUW | `0x0100007d` | `0x70000428/0xfc0007ff` | rrr | d | 14 |
| PSUBUW | `0x0100013b` | `0x70000468/0xfc0007ff` | rrr | d | 14 |
| PEXTUW | `0x0100013c` | `0x700004a8/0xfc0007ff` | rrr | d | 14 |
| PADDUH | `0x0100013d` | `0x70000528/0xfc0007ff` | rrr | d | 14 |
| PSUBUH | `0x0100013e` | `0x70000568/0xfc0007ff` | rrr | d | 14 |
| PEXTUH | `0x0100013f` | `0x700005a8/0xfc0007ff` | rrr | d | 14 |
| PADDUB | `0x01000140` | `0x70000628/0xfc0007ff` | rrr | d | 14 |
| PSUBUB | `0x01000141` | `0x70000668/0xfc0007ff` | rrr | d | 14 |
| PEXTUB | `0x01000142` | `0x700006a8/0xfc0007ff` | rrr | d | 14 |
| QFSRV | `0x01000143` | `0x700006e8/0xfc0007ff` | rrr | d,saR | 14 |
| PMADDW | `0x01000144` | `0x70000009/0xfc0007ff` | rrr | d,accR,accW | 24 |
| PSLLVW | `0x01000145` | `0x70000089/0xfc0007ff` | rrr | d | 14 |
| PSRLVW | `0x01000146` | `0x700000c9/0xfc0007ff` | rrr | d | 14 |
| PMSUBW | `0x01000147` | `0x70000109/0xfc0007ff` | rrr | d,accR,accW | 24 |
| PMFHI | `0x01000148` | `0x70000209/0xffff07ff` | read | d,accR | 14 |
| PMFLO | `0x01000149` | `0x70000249/0xffff07ff` | read | d,accR | 14 |
| PINTH | `0x0100014a` | `0x70000289/0xfc0007ff` | rrr | d | 14 |
| PMULTW | `0x0100014b` | `0x70000309/0xfc0007ff` | rrr | d,accW | 24 |
| PDIVW | `0x0100014c` | `0x70000349/0xfc00ffff` | div | accW | 176 |
| PCPYLD | `0x0100014d` | `0x70000389/0xfc0007ff` | rrr | d | 14 |
| PMADDH | `0x0100014e` | `0x70000409/0xfc0007ff` | rrr | d,accR,accW | 24 |
| PHMADH | `0x0100014f` | `0x70000449/0xfc0007ff` | rrr | d,accW | 24 |
| PAND | `0x01000150` | `0x70000489/0xfc0007ff` | rrr | d | 14 |
| PXOR | `0x01000151` | `0x700004c9/0xfc0007ff` | rrr | d | 14 |
| PMSUBH | `0x01000152` | `0x70000509/0xfc0007ff` | rrr | d,accR,accW | 24 |
| PHMSBH | `0x01000153` | `0x70000549/0xfc0007ff` | rrr | d,accW | 24 |
| PEXEH | `0x01000154` | `0x70000689/0xffe007ff` | unary | d | 14 |
| PREVH | `0x01000155` | `0x700006c9/0xffe007ff` | unary | d | 14 |
| PMULTH | `0x01000156` | `0x70000709/0xfc0007ff` | rrr | d,accW | 24 |
| PDIVBW | `0x01000157` | `0x70000749/0xfc00ffff` | div | accW | 176 |
| PEXEW | `0x01000158` | `0x70000789/0xffe007ff` | unary | d | 14 |
| PROT3W | `0x01000159` | `0x700007c9/0xffe007ff` | unary | d | 14 |
| PMADDUW | `0x0100015a` | `0x70000029/0xfc0007ff` | rrr | d,accR,accW | 24 |
| PSRAVW | `0x0100015b` | `0x700000e9/0xfc0007ff` | rrr | d | 14 |
| PMTHI | `0x0100015c` | `0x70000229/0xfc1fffff` | write | accW | 14 |
| PMTLO | `0x0100015d` | `0x70000269/0xfc1fffff` | write | accW | 14 |
| PINTEH | `0x0100015e` | `0x700002a9/0xfc0007ff` | rrr | d | 14 |
| PMULTUW | `0x0100015f` | `0x70000329/0xfc0007ff` | rrr | d,accW | 24 |
| PDIVUW | `0x01000160` | `0x70000369/0xfc00ffff` | div | accW | 176 |
| PCPYUD | `0x01000161` | `0x700003a9/0xfc0007ff` | rrr | d | 14 |
| POR | `0x01000076` | `0x700004a9/0xfc0007ff` | rrr | d | 14 |
| PNOR | `0x01000162` | `0x700004e9/0xfc0007ff` | rrr | d | 14 |
| PEXCH | `0x01000163` | `0x700006a9/0xffe007ff` | unary | d | 14 |
| PCPYH | `0x01000164` | `0x700006e9/0xffe007ff` | unary | d | 14 |
| PEXCW | `0x01000165` | `0x700007a9/0xffe007ff` | unary | d | 14 |
| MFSA | `0x01000166` | `0x00000028/0xffff07ff` | sread | d,saR | 9 |
| MTSA | `0x01000081` | `0x00000029/0xfc1fffff` | swrite | saW | 9 |
| MTSAB | `0x01000167` | `0x04180000/0xfc1f0000` | simm | saW | 9 |
| MTSAH | `0x01000168` | `0x04190000/0xfc1f0000` | simm | saW | 9 |

### Validation boundary

The grouped `homebrew-ee` suite contains 163 independently written literal
input/expected vectors covering every registry entry plus saturation, sign,
shift, permutation, divide and accumulator-carry boundaries. PS2DEV assembles
real instructions; the runner compares the labeled probe words to independent
literal encodings. Every report prints actual and expected GPR/LO/HI/SA raw words
before PASS/FAIL, even when a result is wrong. Host doctest uses the same literal
contract, not helper-generated expectations, and adds overlaps, r0, missing bank,
SA save/restore and delayed commit checks. Native O3 and both interpreter forms
are compared; whole-homebrew native execution does not use EE fallback.

The unique Debug runner retains x86_64/AArch64 objects and final optimized LLVM
units, plus auto/interpreter serial outputs. AArch64 evidence is structural
verification/code generation, not execution. Emulator sources and the manual
were inspected; no new Play! or physical PS2 run is claimed. Full ISA support,
complete timing hazards, exception-vector execution and undocumented hardware
quirks remain separate work. See the source index.

## Checked scalar arithmetic and conditional control

The decoder, canonical IR verifier, independent-IR interpreter, current-memory
interpreter and native backend add the following 25 classes. Existing IDs remain
fixed. The registry now contains 384 decoded and 383 executable application
classes; ERET remains unsupported. These counts do not imply complete EE
architectural exception or device coverage. Wire 3.0 and published
execution layouts are unchanged.

The table uses canonical operand order. `g64` denotes a GPR low 64 operand,
`g32` its low 32, `s16` a signed immediate represented as sign-extended B64,
`u10` the preserved software trap code, and `target32` a wrapping guest PC.
Encoding columns use `mask:value`; operand bits are not fixed fields.

| ID | Opcode | Canonical operands | Encoding | Cost key |
| --- | --- | --- | --- | --- |
| `0x01000169` | `ADD` | g64 d, g32 s, g32 t | `fc0007ff:00000020` | 1 |
| `0x0100016a` | `SUB` | g64 d, g32 s, g32 t | `fc0007ff:00000022` | 1 |
| `0x0100016b` | `DADD` | g64 d, g64 s, g64 t | `fc0007ff:0000002c` | 1 |
| `0x0100016c` | `DADDI` | g64 t, g64 s, s16 | `fc000000:60000000` | 1 |
| `0x0100016d` | `DSUB` | g64 d, g64 s, g64 t | `fc0007ff:0000002e` | 1 |
| `0x0100016e` | `BLTZAL` | g64 s, target 32 | `fc1f0000:04100000` | 3 |
| `0x0100016f` | `BLTZL` | g64 s, target 32 | `fc1f0000:04020000` | 3 |
| `0x01000170` | `BGEZL` | g64 s, target 32 | `fc1f0000:04030000` | 3 |
| `0x01000171` | `BLTZALL` | g64 s, target 32 | `fc1f0000:04120000` | 3 |
| `0x01000172` | `BGEZALL` | g64 s, target 32 | `fc1f0000:04130000` | 3 |
| `0x01000173` | `BLEZL` | g64 s, target 32 | `fc1f0000:58000000` | 3 |
| `0x01000174` | `BGTZL` | g64 s, target 32 | `fc1f0000:5c000000` | 3 |
| `0x01000175` | `BC0FL` | target 32 | `ffff0000:41020000` | 3 |
| `0x01000176` | `BC0TL` | target 32 | `ffff0000:41030000` | 3 |
| `0x01000177` | `TGE` | g64 s, g64 t, u10 | `fc00003f:00000030` | 4 |
| `0x01000178` | `TGEU` | g64 s, g64 t, u10 | `fc00003f:00000031` | 4 |
| `0x01000179` | `TLT` | g64 s, g64 t, u10 | `fc00003f:00000032` | 4 |
| `0x0100017a` | `TLTU` | g64 s, g64 t, u10 | `fc00003f:00000033` | 4 |
| `0x0100017b` | `TNE` | g64 s, g64 t, u10 | `fc00003f:00000036` | 4 |
| `0x0100017c` | `TGEI` | g64 s, s16 | `fc1f0000:04080000` | 4 |
| `0x0100017d` | `TGEIU` | g64 s, s16 | `fc1f0000:04090000` | 4 |
| `0x0100017e` | `TLTI` | g64 s, s16 | `fc1f0000:040a0000` | 4 |
| `0x0100017f` | `TLTIU` | g64 s, s16 | `fc1f0000:040b0000` | 4 |
| `0x01000180` | `TEQI` | g64 s, s16 | `fc1f0000:040c0000` | 4 |
| `0x01000181` | `TNEI` | g64 s, s16 | `fc1f0000:040e0000` | 4 |

### Arithmetic and trap commit

ADD/SUB perform checked signed 32 arithmetic and sign-extend their result into
low 64. DADD/DADDI/DSUB perform checked signed 64 arithmetic; DADDI sign-extends
imm16. Successful scalar writes preserve the destination's high 64. Sources
are captured before writeback, including overlapping operands. r0 discards
only the result: overflow detection still occurs. The functional 32-bit profile
uses source low 32 and makes no hardware claim for non-sign-extended operands
whose behavior the manual leaves undefined.

The shared C stub evaluates unsigned bit patterns and explicit overflow tests;
it never relies on host signed overflow or unchecked `nsw`/`nuw`. Overflow
returns GuestFault before current-instruction effects, retirement or cost.
Previously committed work remains published exactly once.

Traps compare low 64. TGE/TLT and immediate counterparts use signed ordering;
TGEU/TLTU and their immediate counterparts use unsigned ordering. **Every trap
immediate is sign-extended first, including TGEIU/TLTIU.** TEQ/TEQI test equality;
TNE/TNEI test inequality. Register forms preserve all code 10 bits from 15:6;
immediate forms have no software code operand. A false condition retires
normally. A true condition requests GuestFault/trap without retiring or charging
the current instruction; IR/raw diagnostics preserve code 10, or zero for
immediate forms. No guest exception vector is executed.

### Conditional links and likely slots

Signed conditions use source low 64. Direct targets wrap in 32 bits as
`PC+4+sign_extend(imm16)*4`. All conditional link forms update r31.low 64 with
sign-extended `PC+8`, even when not taken, preserving high 64. Capture the
predicate before updating the link or executing the slot. Ordinary conditional
links execute the slot on either path; likely forms annul it when not taken.
An annulled slot has no register/device effects, faults, retirement or cost.
The interpreter keeps its existing Unsupported result for source-r31
conditional links. Native behavior for this hardware-undefined combination is
not part of the execution contract or a hardware-conformance claim.

BC0FL/BC0TL use the same checked DMAC D_STAT/PCR observation as BC0F/BC0T,
sampled once before the slot. Sampling failure prevents branch commitment.
No new provider or Runtime import is introduced. Normal entry into a slot,
precise failed-slot control publication and pending-slot resumption retain the
existing rules; a failed slot never replays the captured branch or link.

### Analysis and evidence

Shared family predicates classify checked arithmetic, traps and conditional
links. VU discovery and thread analysis evaluate known scalar constants with the
same pure C operations, invalidate unknown destinations, and stop proven
faulting paths. Conditional links retain distinct call histories; likely slots
fork before effects. Static TLB initialization can prove signed branch paths
and checked arithmetic without assuming a final mapping early. Budgets and
fallthrough-first ordering are unchanged. Semantic and quota Passes still run
on the complete raw CFG before bounded outlining.

The grouped EE homebrew prints literal actual/expected scalar results,
nontriggering traps, both signed branch outcomes and BC0 likely observations.
Overflow and taken-trap evidence uses isolated native/IR/raw snippets because
architectural exception dispatch remains unavailable. Native snippets compare
complete CPU state and committed cost; raw execution uses an explicit diagnostic
boundary before fetching beyond the snippet. Tests also cover r0, overlap,
annulled MMIO/faults, code 10, PC wrap and delayed recovery.

The real SDK startup fixture selects `libkernel.a(memset.o)`, rather than forcing
newlib's scalar implementation. It performs 672 real calls across 16 alignments,
14 boundary lengths and three fill values, checking return pointers, every
written byte and untouched canaries. Link-map inspection proves symbol origin.
The test oracle is independent of the production helper. No new physical PS2 or
Play! execution is claimed. See the source index.
