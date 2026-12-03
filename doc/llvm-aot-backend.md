# LLVM AOT backend

Decision: LLVM is the selected offline AOT code generator (replacing an earlier QBE assessment). It lowers EE, VU0, and IOP IR into PIC host objects linked by ReEmotion's custom offline linker into container 3.29 packages.

The offline frontend, lowering, and package linker share `reemotion-aot` with `ir`, `lower`, and `link` subcommands (`reemotion-ir`, `reemotion-lower`, and `reemotion-link` are `argv[0]`-selected symlinks to the same executable; see [command layout](development.md#unified-offline-executable)). Regular regression artifacts use `O3`; other optimization levels remain developer inspection options.

> For adopted loop-local SSA regions and post-optimization vector-preserving helper copies, see [ee-ssa-regions.md](ee-ssa-regions.md) and [ee-vector-call-pass.md](ee-vector-call-pass.md).

## EE quota fast/slow Pass

At `O2`/`O3`, `EeQuotaFastPathPass` validates the C seed helper pair (`reemotion_stub_consume_v1` and private `reemotion_stub_consume_boundary_v1`), requires one owned boundary call and one slow clock call, and marks only the boundary helper `cold`/`noinline` before splitting and ordinary optimization. Fast-body inlining stays under normal LLVM policy; `none`/`ssa` retain the unmodified seed policy. Both the text pipeline and production ThinLTO preparation apply the Pass without changing guest ABIs, Runtime imports, or container layout.

## Working Context across context-free providers

Non-`none` region preparation adds a private alias-scope domain for the invocation-local EE Context alongside host/guest/control memory scopes. Direct accesses through that allocation participate, while audited context-free memory, clock, and source-check helpers exclude this domain so LLVM can keep values in registers across context-free calls without compromising guest memory/device ordering. Unknown calls, CPU-observing handoffs, and shared publications do not receive that scope guarantee. See [profiling history](profiling.md).

## IOP store continuation

At `O2`/`O3`, IOP lowering continues natively through ordinary RAM stores whose normalized physical access is proven disjoint from the current executable-source envelope (preserving load-delay capture and `LO16` relocation). Unsupported relocation shapes, MMIO, potential source writes, and errors retain owner handoff. See [IOP contract](iop-offline.md#cpu-and-native-contract).

## Bounded return predictions

<a id="bounded-return-predictions"></a>

Optimized EE lowering records direct `JAL` continuation candidates, walks each callee's owned instruction CFG (bounded to 512 instructions per callee, 64 candidates per return, and 1,000,000 visits overall), and emits dispatch hints at `JR r31`. Full 64-bit fetch validation and exact target comparison still guard every predicted return; misses fall back to the shared indirect dispatcher. Constant-entry region specialization admits up to 96 reachable LLVM blocks and 1,024 IR instructions within a 16,384-clone / 1,000,000-added-IR budget.

## Wait-loop acceleration, memory specialization, and block source guards

- **`EeWaitLoopPass`**: Recognizes side-effect-free INTC wait blocks, 64-bit GS CSR VBlank waits (`0x12001000`; `FINISH` is deliberately excluded), and bounded IPU BUSY waits, emitting per-edge proof facts so lowering can insert guarded event-wait imports (`ee-clock.md`) while keeping active polling accounted as idle time rather than fabricated retired instructions.
- **Specialized ordinary memory helpers**: Optimized lowering specializes scalar access width through private guest/raw/mapping C helpers, keeping `PC`/delay/`r0` recovery preparation on failure edges only and retaining full access/COP0/alignment checks in C.
- **Block-level source guards & page predicates**: Source guards validate complete guest CFG blocks at entry/backedges (using one private constant pool per image) rather than every individual instruction. For fixed single-stage images, source markers forward physical bank/offset constants so certified clean pages can skip redundant manual comparisons ([ee-overlays.md](ee-overlays.md#preserve-clean-pages-during-manual-checking)); at `O2`/`O3`, up to 4,096 shared 4 KiB constant page-range predicates per module bound code growth.

## Pipeline and ownership

```text
EE PS2 ELF -> canonical ReEmotion PS2 IR -> ReEmotion lowering
          -> LLVM guest semantics/metadata -> mandatory syscall/source-guard/quota Passes
          -> bounded region partitioning -> parallel pre-link optimization/summaries
          -> serial ThinLTO index analysis -> parallel imports/backends
          -> mandatory PackageMetadataPass -> host object code
          -> ReEmotion multi-object linker + container3.28 -> custom host ELF
          -> Runtime loader -> native execution / current guest instruction fallback
```

ReEmotion owns guest semantics, lifting, state materialization, guest address checks, Runtime import descriptions and source/recovery dependencies. LLVM optimizes and generates host code. ReEmotion's linker constructs the execution package, whose [container contract](host-elf.md) remains authoritative. LLVM IR/bitcode does not replace canonical [PS2 IR](ps2-ir.md) or its disk encoding and interpreter.

Use LLVM's offline target-machine/object emission facilities; assembly output can remain a diagnostic option. The [LLVM code generator documentation](https://llvm.org/docs/CodeGenerator.html) describes instruction selection, legalization, register allocation and emission. ReEmotion selects a host target and emits a relocatable object before the final link. LLVM ORC/runtime JIT is excluded. Unrecognized VU programs are selected for interpreter execution first; a future non-LLVM block JIT follows the separate [VU execution design](vu-execution.md). LLVM libraries are dependencies of the offline compiler, not mandatory libraries in the loader/interpreter on RK3566.

## EE overlay collections and current-byte dispatch

`EeProgram` is an offline collection of one startup image and possible later
images. Lowering joins generated definitions before semantic Passes and bounded
partitioning. It does not merge overlay installation metadata into startup.
The mandatory order is syscall specialization, source guards, quota insertion
and region construction; ordinary optimization follows. Lowering supplies
instruction words, captured control and committed-prefix metadata. C helpers
own source validation and state publication. PackageMetadataPass writes the
single EE catalogue owner after optimization. See [EE overlays](ee-overlays.md).

Program collections can contain several versions at the same guest PC.
Independent EE image identities keep their mapping constants, entry tables and
bounded compilation domains distinct. Full source bytes survive in the host
package without serialized PS2 IR. Runtime selection and raw interpretation
have no LLVM dependency.


## Private compiler containers

LLVM21 is required by the offline toolchain. Lookup-only instruction/block
indices, propagation bytes and KnownBits use DenseMap; membership uses DenseSet.
Guest32 keys are widened to 64 bits to keep LLVM21 sentinel values outside the
guest domain. Syscall BasicBlock indices address contiguous Banks storage, and
MapVector preserves first-marker function grouping. Short LLVM arguments,
metadata and CallInst lists use SmallVector with capacities 8/8/16.

These are private implementation choices, not public IR or Runtime types.
Reverse-xref predecessor lists and byte-merge keys remain sorted and unique;
return/root sets and PC-ordered scans retain ordered traversal. Hash iteration
must not determine discovery budgets, diagnostics, native root order or package
layout. No bucket reference/iterator survives an insertion into the same table.
The [development policy](development.md#offline-container-choices) describes
linker ordering, dependency boundaries and real-task performance measurement.
No ABI, wire or container revision accompanies these substitutions.

## Offline VU0 upload discovery and kernels

`reemotion_vu_discovery` inventories every canonical EE `VCALLMS` and `VCALLMSR`,
builds incoming CFG xrefs and reverse slices, then explores from the module entry
with bounded path-sensitive register and byte-memory propagation. Reverse slices
describe possible callers; they do not prune exploration because a resolved
indirect target can add an edge absent from the initial graph.
It follows direct calls, captured full-width indirect targets, normal/likely
branch slots, constant arithmetic and byte/halfword/word/doubleword/quadword copies.
Low and high GPR halves are tracked independently: scalar writes preserve the
high half, LQ/SQ round effective addresses to 16 bytes, and unknown halves never
become invented upload bytes. CTC2/CFC2 track CMSAR0's low 16 bits; VCALLMSR uses
that value multiplied by 8. Reset preserves explicitly known CMSAR0 contents;
unknown startup contents remain unknown. Starts in executed branch slots use
the same snapshot capture as ordinary starts; false likely slots are skipped.
RAM aliases share byte identities. Conflicting branch paths produce separate
guarded candidates. Unknown writes, unsupported effects, missing targets,
instruction writes and budget exhaustion are reported. FBRST reset 2 preserves
uploaded instruction contents. Earlier VU starts invalidate known VU data;
CFC2/QMFC2 results become unknown. No guest function boundaries are inferred.
QMTC2 and checked LQC2 preserve EE GPR knowledge; SQC2 writes unknown VF bytes
into the tracked image (VF00 is known), invalidating any overlapping upload
knowledge. Unknown destinations remain analysis boundaries.
CFG edges overapproximate possible control; return-continuation xrefs guide
discovery but never prove a JR target.

Each candidate owns its start offset, expected lower/upper instruction bytes,
CRC32C, EE call PC, upload-store xrefs and observed call-site stack (outermost
first). Resolved direct/indirect transfer xrefs and register-start entry candidates
are also reported. Captured call frames and stack-memory propagation recover
nested returns without inferring guest function identities. Each captured upload
snapshot drives a VU worklist: known direct targets, both conditional successors,
return continuations and conservatively propagated VI constants identify leaders.
Conflicts merge to unknown, preserving unresolved-edge diagnostics. A branch or E
and its slot terminate a block, not discovery of all later called routines.
Unknown upload bytes are never scanned as code; loops converge without unfolding. `resolved=true` means at least one guarded snapshot was found, not
that every incoming path was resolved. Default bounds are524288 analyzed EE
instructions and 64 calls/path variants/call depth. CFG edges are capped at four
times that budget; each call receives its deterministic share of the reverse-walk
and forward-analysis budgets. This covers repeated uploads in the unified VU0 suite.
The inventory is complete
for the supplied canonical records, not undiscovered EE code. Unresolved starts,
VIF/DMA uploads, dynamically generated programs and paths beyond analysis
boundaries still need Runtime discovery/fallback.

Offline analysis executes serially. Inventory/initial xrefs are built once;
each call owns its propagation state and a fixed share of the total analysis
budget. The first min(call_count,max_paths,max_instructions) calls receive
instruction quotas whose sum is the total budget; remainder goes to earlier
calls. Reverse quotas are four times those instruction quotas. Per-call
path/depth bounds remain max_paths. Unused quota is not redistributed. Reports,
candidates and discovered edges merge in inventory order after all calls have
been analyzed against the initial graph. Complete raw LLVM construction remains serial. Partitioned optimization and
object emission use the compiler workers described below; discovery has no
worker option. CRC32C only
indexes/checks bytes; the execution guard still compares every expected micro
byte before effects.

Known EE branches, calls and returns update one propagation state in place.
Only unresolved conditions fork the byte-memory state: ordinary branches copy
after the slot, likely branches before it. The taken state moves into the
worklist and fallthrough remains first, preserving candidate/diagnostic order
and per-call budgets. `collect_vu0_blocks` sorts borrowed report entries by
micro-PC and full bytes before copying unique blocks. `--include-vu` uses that
same report for blocks and boundary diagnostics instead of repeating discovery.
Analysis is still per call; this does not claim shared whole-module exploration.
VU1 snapshot discovery and the explicit VIF input collector have been removed.
VU1 always interprets current uploaded bytes; do not extend this VU0
EE-store/VCALLMS model to VIF traffic.

Discovery consumes an independently loaded wire 3.0 Module, including its
owned startup data. It does not consult ELF symbols or the original file. A
candidate describes expected *later* MicroMem0 contents, never an additional
startup region. EE IR stays in its existing domain and wire format; micro bytes
are not decoded as EE instructions.

The experimental `aot/vu_lowering.hpp` APIs generate independent VU kernels.
`reemotion-lower --vu-only` emits verified LLVM text or PIC ELF64 objects from
discovered candidates, without lowering EE invocation instructions. Shared
`reemotion_vu_decode` defines the upper NOP/ADD/SUB/MUL/MADD/MSUB and their
ADDA/SUBA/MULA/MADDA/MSUBA accumulator forms, ABS, MAX/MINI,
FTOI0/4/12/15, ITOF0/4/12/15 and OPMULA/OPMSUB, and lower
NOP/LQ/SQ/ILW/ILWR/ISW/ISWR/LQI/SQI/LQD/SQD/MOVE/MR32/MFIR/MTIR/
IADD/IADDI/IADDIU/ISUB/ISUBIU/IAND/IOR/DIV/SQRT/RSQRT/WAITQ subset. All listed
FMAC operations have vector, four-broadcast and scalar-I/Q forms. I-pair mode
treats the raw lower word as LOI, storing I only after upper operand capture;
arithmetic observes old I and applies the numeric profile without changing its
raw storage. I adds no wait, flag effect or Runtime import and survives reset/E.
Lower B/BAL/IBEQ/IBNE/
IBLTZ/IBGTZ/IBLEZ/IBGEZ/JR/JALR provide captured delayed control. VI bases and signed
LQ/SQ displacements follow VU0 qword wrapping. Shared C semantic helpers in
`stub/vu_semantics.h` are embedded through `vu_stub.c` and used by the independent
interpreter. Both halves capture inputs before committing their results; upper
VF writes cancel a competing lower VF write at whole-register granularity,
including disjoint masks. Arithmetic may share a pair with a lower branch,
store or integer transfer. Selected VF source dependencies advance shared availability before operand
capture; ACC forwarding needs no padding. This introduces neither host waits nor
extra retirement. Conditional VI old-value history uses the bounded shared
state policy; delayed FMAC/status/clip events use the shared bounded flag queue.
Integer loads retain three remaining
availability steps in the existing VI counters. Updating loads retain their VI
update even when upper VF priority cancels the lower VF write. Undefined
integer-load masks and unsupported VU1-window addresses reject before pair
effects. These rules share the ordinary-inline C core; no Runtime import or
container/state layout change is required. Discovery propagates integer/base
updates but invalidates VI constants written by loads.
Selection and ABS preserve raw bits; fixed-point conversion guards precede
floating-to-integer conversion. These operations preserve flags. Fixed xyz
outer operations use rotated input dependencies and the existing separately
rounded product/subtraction profile. Shared C helpers implement these operations
for interpreter and native blocks without new Runtime imports. StateV7 and
container 3.28 remain unchanged; full numeric contracts belong to the VU document.
Ordinary inline hints leave optimization to LLVM.

The shared FDIV core retains published Q separately from pending result/steps/D/I.
Ordinary Q consumers never wait. WAITQ/new FDIV and VF source waits publish
completed Q before paired operand capture; accepted issue steps age pending Q.
The selected DIV/SQRT7 and RSQRT13 timeline survives blocks and engine changes.
Full validation precedes any aging/publication, and E completion drains Q.
This extension requires StateV7/1056, `_v7` native symbols and container 3.28;
no product Runtime import or wire 3.0 change is added. Numerical exceptional
results and delayed D/I semantics are owned by the [VU contract](vu-execution.md#q-result-and-fdiv-observation).

CLIP and all FC*/FM*/FS* flag operations share the C semantics module. Native
blocks preserve the pending flag queue across calls and match interpreter
publication/paired-source ordering. StateV7 keeps earlier offsets and appends
clip/working clip at 944/948, queue storage at 952, count/reserved at 1032/1036.
container 3.28 rejects earlier state/container contracts; signature 9 remains the
same scalar/pointer shape. Flag-check results bypass the conditional old-VI
window. See [delayed flags](vu-execution.md#delayed-flag-observation) for the
selected four-step timeline and setter/FDIV interaction.

RINIT/RXOR/RGET/RNEXT are also specialized from ordinary-inline shared C
semantics. StateV7 appends raw 23 R at 1040/reserved-zero at 1044, size 1056;
container 3.28 and `_v7` symbols reject older experimental layouts. Neither a
Runtime random-service import nor host RNG is introduced. RNEXT's R update
survives VF00, empty masks and upper-priority VF cancellation. Operands capture
the old pair image; the owning [R contract](vu-execution.md#r-register-and-deterministic-random-sequence)
specifies raw transfer and readiness rules.

```text
reemotion_vu0_m<ID>_b<N>_v7(micro*, data*, state*, pair_limit:u64, reply*) -> u32
```

Each independent block captures control before its slot and returns the next PC;
there are no direct links. StateV7 is 1056 bytes/alignment 16; readiness survives
block boundaries. Full source and entry-state guards precede effects. A rejected
later pair retains earlier retirement. Zero budgets use an unbounded body; bounded
calls support precise branch/E-slot stops. The [VU contract](vu-execution.md)
owns exact operations, state layout, reply and completion rules. Numeric profile
`vu0-host-nearest-saturating-experimental-v1` remains unchanged; ordinary inline
C helpers share interpreter/native semantics. Full pipelines and P remain
unsupported. VU1 uses its separate signature 25 contract described below.

`--vu-only` emits isolated block IR/objects; these still lack a normal EE entry and
are rejected as complete product packages. `--include-vu` adds statically supported
blocks to ordinary EE lowering and conflicts with --vu-only. The object API also
accepts an explicit block collection, allowing controlled package tests independent
of EE VU invocation or upload analysis. EE and VU definitions are
merged before shared optimization and object emission; LLVM types stay internal.

Descriptors in `.reemotion.vu.blocks` refer to native symbols by name, without
pointer relocations. Our multi-object linker resolves them to the optional
[container 3.28 catalogue](host-elf.md#vu0-block-directory). Original bytes remain
available in the package. The loader binds code/source records; the independent
selector validates current MicroMem and chooses native or interpretation. No
runtime LLVM or JIT is introduced. EE upload/VCALLMS integration uses the separate synchronous services below. Tests compare
O3 native/interpreted full state and DataMem, mixed-engine continuation and all
four verified optimization modes. Play! is separate homebrew behavior evidence.

## Implemented scalar lowering

The offline library `reemotion_llvm_lowering` exposes `lower_module_to_llvm(Module, LoweringOptions, ProfileBindings)` as `Result<string, LoweringError>`. The same public header exposes `compile_module_to_object` returning `Result<vector<byte>, CodegenError>`. Neither API exposes LLVM types. Input is verified canonical EE PS2 IR; wire 3.0 and opcode IDs are unchanged. Native coverage is 383 classes, matching the currently executable interpreter registry. It includes scalar integer/shift/control/memory, both multiply/divide pipelines, the complete 107-entry MMI/SA registry, precise arithmetic/trap fault requests, all 34 COP1 classes and 126 synchronous COP2 classes. Fresh serial IR, objects and packages pass offline validation. Synthetic native packages exercise COP1 and syscall contracts; the serial Runtime executes the fresh fixture with real KExit and debug serial providers.

Each Module preserves one public `reemotion_lowered_m<ID>` wrapper. Large guest CFGs are outlined into bounded, package-hidden region functions before generic optimization. Its external native startup switch admits Module.entry_pc and proved thread roots. A normal context PC outside that set returns Dispatch with that PC preserved, rather than restarting the module or entering a middle instruction. Additional recovery entries are not implemented. The caller installs the module PC for first entry; successful imported calls continue inside the existing native invocation. Thread roots come only from explicit syscall/descriptor facts; ordinary guest function boundaries or parameter conventions are not guessed. At the LLVM entry, `clone_context(local_context, shared_context)` initializes one 64-byte-aligned, 832-byte local context. Every native block accesses that same local record through the named C struct loaded from embedded bitcode. There is no process-wide mutable register object or context allocation per guest block. The caller-owned shared context has a stable address for Runtime; it is synchronized only at handoff/exit boundaries. Reads of r0 return zero and instruction writes are discarded; its memory field is normalized at supported entry, imported-call and dispatch boundaries and after successful imports. Word operations use i32 wraparound and explicit sign extension; low-64 writes merge preserved high-64 bits from the current destination field. Ordinary edges pass state through the invocation-local context. This does not prescribe physical host registers.

Control flow follows guest addresses rather than analysis-block order. Lowering groups straight-line instructions into native regions, splitting at the module entry, direct branch/call targets and branch/JAL continuations reached by native edges. Regions are emitted on demand from those edges. Canonical IR block boundaries do not force LLVM block boundaries. Memory status paths can split a region, with the successful path continuing subsequent instructions directly. Branch conditions, JR B64 targets and JAL links are captured before executing the delay slot inline. If an actual guest edge also targets the slot, its ordinary semantics get a separate region. A control transfer in a slot or a missing canonical slot is an explicit lowering error. Direct local targets use ordinary LLVM branches. JR/JALR compare the complete i64 target against known call continuations and internal candidates discovered from startup data or block-local constants, using sign-extended guest PCs; they do not enumerate every guest instruction. Other indirect destinations dispatch for native/IR target resolution, including otherwise valid local instructions without a selected native path. Sparse return matching does not infer guest function boundaries or validate arbitrary address aliases. Missing sequential/direct targets dispatch at the successor PC. Unknown indirect targets dispatch after completing the slot, retaining the full target in context.captured_target with flags CapturedTargetValid|TargetNeedsValidation; context.pc contains advisory low bits only. They are not silently accepted or classified as architectural faults.

The function uses typed GEPs into the loaded `struct.ReEmotionEeContextV1`, including its GPR array and control fields; it does not reconstruct the type or address fields by a separate byte-offset scheme. The caller supplies valid, 64-byte-aligned storage for its entire lifetime. Layout ID/size failures return HostFailure; missing GPR/control features or non-normal entry mode returns Unsupported. Delay-mode re-entry is not implemented. The invocation-local record is authoritative while AOT runs. PC and the captured control tuple are recorded locally before memory access for precise failure recovery. Ordinary RAM, scratchpad and MMIO accesses do not publish the shared record or pass either context pointer to a memory provider. Dispatch and memory-failure exits copy the complete local record back, preserving the successor PC or uncompleted instruction/delay tuple. Invalid-layout or unsupported-entry-mode returns leave the shared record unchanged. Ordinary calculations and resolved edges do not update context.pc; guest PCs remain in canonical IR and inspection metadata. Host instruction addresses need not correspond one-to-one with guest PCs. Unmodified fields, including FPU, identity and reserved state, are preserved by the full-record copies. External workers must not mutate the EE record during free-running AOT execution. Ordinary edges perform no context handoff or thread dispatch. EeQuotaPass inserts quota calls at the selected region/control boundaries; only exhaustion enters Runtime pacing.

All EE outputs use `transitional-lowering-v6; native-signature 17; machine-layout 4;
context-free-mmio-v1; entry-clone; static-mapping-v1; memory-view-layout 3;
discovered-thread-entries; ee-weighted-fp8-policy 2`. Entry is always
`reemotion_lowered_m<ID>(machine*, shared_context*) -> u32`, independent of
SYSCALL presence. Typed Machine GEPs load its memory view and optional HLE owner;
ordinary MMIO/VU providers still receive only MemoryView. Machine layout 5 is 64
bytes/alignment 16, EE context remains 832 bytes/alignment 64 and MemoryView is 64.
`reemotion.native_entries` retains the guest entry PC and LLVM function reference
for inspection, not as a product loader index. PS2 IR wire 3.0 is unchanged.

The output retains an external constant `reemotion_image_m<ID>` containing all initialized bytes, plus named metadata `reemotion.regions`, `reemotion.module` and `reemotion.instructions`. Region operand order is guest_start, memory_size, initialized_bytes, flags, image_offset, alignment, physical_address. Module metadata records module_id, entry_pc, semantic_profile_id, timing_profile_id, source_image_id and the transitional contract label. Instruction metadata retains guest_pc, opcode_id, original encoding and cost_key even when optimized instructions disappear. These are inspection metadata, not a new package/wire schema. BSS is described by region lengths, not allocated or expanded. Cost keys select categories in the shared weighted EE policy; their numeric values are not cycle counts.

### Quota template boundary

The embedded C seed contains Machine layout 5 and ordinary `extern inline`
`reemotion_stub_consume_v1(machine*, block_cost:u64) -> u32`. Preparation removes
Clang O0 noinline and retains inlinehint, without always_inline or volatile.
Layout loading validates all eight field types/offsets,64-byte size, the entry's
align 16 Machine pointer, helper C signature and signature 18 declaration.
The helper's add-overflow check precedes its cost store; the below-boundary path
contains no Runtime call. O3 verification retains an exhausted-only call path.
Quota sites rely on the live, initialized Machine established before execution;
they do not repeat null, reserved-zero or boundary-initialization checks.

Lowering emits constant weighted costs at region/control-flow exits and completed
prefix costs on failures. SYSCALL flushes its preceding prefix and charges only
Completed. Signature 18 is explicitly imported. Under budget without an eligible
pending interrupt no EE state is published; a clock failure publishes the
accurate terminal exit. Production
native/IR execution shares cumulative Machine accounting and absolute frame
pacing. The [clock design](ee-clock.md) owns weights and timing limits;
Timer/VBlank pending events are implemented; guest callback delivery and VU cycle conversion remain unimplemented.

### Stateful SYSCALL transport

SYSCALL-bearing modules use the same signature 17 entry. They load the HLE owner
from Machine field 1. Proved closed-profile services use direct scalar exports; other sites preserve signature 8's state publication/reload protocol.

```text
native signature17:
  reemotion_lowered_m<ID>(machine*, shared_context*) -> u32 reason
import signature8, export ABI2.0:
  reemotion_ee_syscall_v2(hle_machine*, shared_context*, code20:u32, reply*) -> u32 action
```

The following generic handoff applies only to unproved/non-specialized sites. The HLE machine is opaque and independent of MemoryViewV1. Before the ordinary host call, the C helper records the exact syscall PC and captured delay tuple, increments service_sequence, and publishes the complete local context to the stable shared record. Only that shared pointer crosses the import boundary. The helper initializes reply layout 1, calls the bound export and validates its response. The generic C helper reloads the shared context and normalizes r0. Service selection uses raw low 32 of r3/v1; code20 retains the instruction's unsigned 20 operand. Arguments/results remain service-specific guest registers or checked guest memory, not a guessed generic host argument list.

| Progress/action | Lowered behavior |
| --- | --- |
| NotStarted + non-Resume/non-Terminated action | Preserve the uncompleted syscall position and exit; no effects, flags or operation token are permitted |
| Completed + Resume | Commit once and continue only when identity/control are unchanged and EventDue is clear |
| Completed + another action | Commit once when identity/control are unchanged, publish and return the action |
| Pending + Dispatch | Preserve the origin and persistent nonzero operation token, publish and exit |
| Malformed response | HostFailure without ordinary instruction retirement |

Completed advances to PC+4 or the captured branch continuation. Indirect slot exits preserve the full B64 target and validation flags. Runtime control/identity changes preserve its replacement state and prevent stale native continuation; a nominal Resume becomes Dispatch. A nonzero pending_operation at native entry returns Unsupported, preventing accepted work from being reissued before pending recovery exists. Unapproved mapping changes remain unsupported; current instruction-source guards handle ordinary code-byte changes without replay. The reply/output pointer cannot be retained. wait_ticks is transported but not charged as execution cost.

For KExit, guest r3.low 32=4, r4.low 32=the exit code and code20=0. A provider records that guest result in Runtime-owned execution state and returns Completed + Terminated(5). Lowering publishes the completed state and returns 5 to the loader, without running the defensive guest loop or terminating the embedding host process. The serial provider implements KExit. Mock tests exercise general transport variations separately from real serial execution. Payload is None and result_lo/result_hi are zero in this transport; guest return registers carry service results.

### Embedded C template

```text
C stub -> Clang21, O0 -> generated/aot/ee_context_stub.seed.bc
       -> reemotion-stub-prepare -> generated/aot/ee_context_stub.bc
       -> xxd -i -> generated/aot/ee_context_stub.bc.h
       -> offline lowering library
```

The public `runtime/ee_context.h` defines raw unsigned 128-bit GPRs and compile-time checks for every published offset, the 832-byte size and 64-byte alignment. `runtime/hle_abi.h` declares the opaque HLE machine, syscall import and 64-byte, 16-byte-aligned reply with asserted offsets. The private `src/aot/stub/ee_context_stub.h` includes these declarations. C templates and package memory support live in `src/aot/stub/`; LLVM bitcode validation/loading lives in `src/aot/template/`. `tools/stub-prepare/` owns both the preparation implementation and its thin executable; normalization/binding is shared through `reemotion_stub_template`. The C source defines the two-argument Machine entry template, explicit-output clone/sync functions, memory helpers and the syscall reply validator. The temporary entry reads PC so Clang retains the named struct and function.

Lowering only translates guest semantics and constructs control flow, constants
and helper calls. `ee_execution.c` owns entry validation, coprocessor access
checks, PC/control publication, status normalization and the complete syscall
handoff. The latter publishes shared state, invokes HLE, reloads results,
validates continuation and chooses committed cost without replay. `vu_stub.c`
owns native byte/state guards, budget checks and reply/FP restoration;
`fp_stub.c` owns COP1 environment policy. The host backend binds scalar FP
save/restore adapters to target intrinsics. These execution helpers use ordinary
inline hints, leaving inlining to LLVM. Unused definitions are removed even in
raw mode so their external declarations do not become unused package imports.

Clang21 produces an unoptimized freestanding Linux x86_64 seed using C11, PIC, no debug/unwind information and no automatic optnone. This seed target is a controlled frontend configuration, not the final output target. The build-only `reemotion-stub-prepare` tool checks the restricted scalar C interface subset, rejects aggregate ABI parameters/returns, non-C calling conventions, inline assembly, vector C interfaces, unsupported intrinsics and non-64-bit pointer conversions, then removes the seed triple, DataLayout, CPU/features, tuning attributes and Clang module flags. It adds the version marker `reemotion.stub.template = portable64-le-v1`. No optimization passes run during preparation. The generated embedded template is shared, unbound IR for little-endian Linux x86_64 and AArch64 LP64 layouts, not a general facility for retargeting arbitrary Clang output. Compilation flags remain independent of host build type and sanitizers. C sources/headers, Clang, the preparation executable and xxd are build dependencies; LLVM21 is required for the offline tools. The package-owned memcpy/memmove/memset module follows the same seed/preparation pipeline and retains its intentional noinline/optnone loop definitions.

Each lowering owns a fresh LLVMContext and parses the embedded bytes with BitReader. No .bc file or build tool is accessed during lowering. Loading requires the unbound marker, no triple/DataLayout or target attributes and compatible scalar signatures. It installs the selected TargetMachine triple and DataLayout before layout checks or optimization. The selected layout must be little-endian, have 64-bit default pointers/indices and 16-byte i128 ABI alignment. Verification checks the defined C entry signature, all context field types/counts/offsets/size, the shared memory-view/range layouts and explicit-pointer clone/sync/helper/import signatures. Inline attributes are not validation requirements. Incompatible or damaged templates return `stub_module`. The loaded Module, struct and entry are retained; lowering replaces the temporary entry body, clears original attributes and installs the selected backend attributes. The embedded package memory module is independently bound to the same target before linking.

EE/VU lowering and object emission support Linux x86_64 and AArch64. The target is selected before loading, layout validation and optimization; `--target x86_64|aarch64` defaults to the compiler host. Target-specific optimization results must never be used as the shared template. Merely removing a triple/DataLayout from an optimized module is insufficient. The custom linker, container host profile and native loader/stack bridge currently support x86_64 packages only; AArch64 objects establish code-generation coverage, not end-to-end execution.

All PS2 IR initialization data and metadata are added to the loaded Module. LLVM named metadata is for inspection, not a load-time registry. The mandatory `PackageMetadataPass` converts this metadata into `.reemotion.guest`, the ABI marker and VU block descriptions after final optimization. Object generation does not serialize the original PS2 IR Module. Container discovery uses the explicit manifest; no `.reemotion.ir` is emitted.

The C record's 64-byte allocation alignment is a caller requirement asserted by the C source; LLVM's structural type ABI alignment is 16 bytes for this field layout. LLVM identified types do not encode C record over-alignment. Direct register accesses retain their natural i128 alignment without claiming that every field has 64-byte alignment.

### Separate compilation views and merged optimization

`LoweringOptions.module_output` selects combined, AOT or stub LLVM text.
CLI `--emit aot-llvm` exports generated EE/VU functions, owned initialization
bytes and guest metadata; helper bodies are absent, with conservative external
declarations. `--emit stub-llvm` exports the selected input's helper module,
without guest functions/data. Both accept independent none/ssa/O2/O3 optimization
after target binding, and the views can be linked as LLVM IR.

Required syscall specialization and quota transforms run on the complete raw
CFG, before region partitioning or generic optimization. Regions contain at most
512 guest instructions; branch/slot paths share a two-instruction atom. Cross-region values use
storage in the retained wrapper frame, and identical private region signatures
allow musttail transfers without growing the host stack. Only generated region
functions are noinline; C helpers remain ordinary inline. No new quota or
interrupt boundary is added by outlining.

Combined text links the seed and runs the selected pipeline once over bounded
functions. AOT/stub text views remain independently inspectable. Object output
groups at most sixteen related bounded functions into each summary unit,
with separate EE, IOP-module and VU domains and one helper seed. Grouping shares
helper imports without merging the region function bodies. Each bounded unit runs the selected ThinLTO pre-link
pipeline before summary generation, so import decisions see simplified helper
bodies rather than Clang O0 temporaries. LLVM ThinLTO combines summaries and computes imports serially, then performs
selective imports, final optimization and code generation on independent workers.
No whole-AOT O3 runs before this partition, and no second merged O3 follows it.
`--emit thinlto-llvm --output module.thinlto` uses the identical partitioned
object pipeline, including selective imports, backend optimization and the one
`PackageMetadataPass` owner. LLVM's post-optimization hook verifies and prints
each final module, then skips machine code generation. The output directory has
ordered `unit-N.ll` files and a `REEMOTION-THINLTO-LLVM-1` `modules.list` manifest.
These are the actual final per-unit modules, including residual helper calls and
cross-unit declarations; they are not the earlier combined/AOT/stub text views.
No extra merge or optimization changes the inspected output. `--include-vu` and
repeated `--iop-irx` work as for object output; `--vu-only` is not accepted.
Output publication/replacement is transactional and refuses unrelated files.

Raw domain modules cross internal boundaries as LLVM modules/bitcode, never
printed and reparsed LLVM assembly. PackageMetadataPass runs after backend
optimization in the one metadata-owning unit. Its symbolic VU/IOP references
are validated by the self linker, independently of optimized declarations.
No public execution ABI or container revision changes.

### Partitioned compiler concurrency

`LoweringOptions.threads` is a fixed-width u32. `--threads N` applies to
`--emit obj`, `objects` and `thinlto-llvm`. Zero, the default, asks LLVM for
available physical cores, respecting the process CPU availability; explicit one
runs serially. Explicit positive counts are limited by available CPU resources
and unit count. Early combined/AOT/stub text views and standalone `--vu-only`
do not accept this option. The runner's `--jobs` still controls CMake only.

The full guest CFG, mandatory syscall/quota transforms, outlining and grouping
remain serial. Only after grouping does a bounded LLVM worker pool optimize
pre-link units and produce summaries. Admission occurs before cloning and raw
bitcode serialization, so at most the effective concurrency of units is active
or waiting. The producer alone touches the original LLVMContext; workers receive
owned bytes and create their own LLVMContext, Module, TargetMachine and analyses.
There is no whole-AOT O3 or printed-IR round trip.

All summaries finish before serial combined-index analysis. A ThinBackendProc
adapter submits import/optimization/codegen to LLVM's backend pool. Shared input
bitcode, import maps and the index remain alive until the backend drains. No
worker uses another worker's mutable LLVM objects. Preallocated task slots own
output and diagnostics; a scoped thread-local sink associates LLVM diagnostics
with the active task. Results and the first failure are collected in stable unit
order after draining. Failed stages do not publish partial output sets.

`PackageMetadataPass` still runs exactly once, after optimization in the metadata
owner. Final-IR export uses the same backend hook as object generation. Changing
worker count does not change grouping, object order, symbols, layout, container
version or execution semantics. Info logs report requested/effective concurrency
and stage timings; per-unit elapsed diagnostics are debug level.

Fixture-free concurrency tests compare serial/parallel EE, IOP and VU object
sets, final IR and self-linked packages. They also exercise bounded admission,
overlapping workers, task-local diagnostics and destruction draining. The unique
runner includes these in normal Debug regression and its explicit `--tsan`
route. Installed LLVM is not sanitizer-instrumented; that route checks project
worker ownership and cannot prove the absence of races inside LLVM itself.
Release performance is measured manually with five equal-input/configuration
runs for each worker setting, reporting median elapsed time and peak memory.
No performance threshold belongs to the default tests.

### Fixed-memory C helpers and transitional MMIO providers

These are transitional entry 17 and MMIO5/6 contracts emitted in
[container 3.28](host-elf.md), distinct from the formal ExecutionExit draft.
The serial owner supplies Machine, backings/protection and real providers.
Broader memory/device profiles and execution recovery remain pending.

```text
reemotion_lowered_m<ID>(machine*, context*) -> u32 exit_reason
reemotion_stub_read_v0(memory_view*, address:u64, width:u32, out_bits:B128*) -> u32 status
reemotion_stub_write_v0(memory_view*, address:u64, width:u32, bits_lo:u64, bits_hi:u64) -> u32 status
reemotion_mmio_read_v1(memory_view*, physical:u64, width:u32, out_bits:B128*) -> u32 status
reemotion_mmio_write_v1(memory_view*, physical:u64, width:u32, bits_lo:u64, bits_hi:u64) -> u32 status
```

The two `reemotion_stub_*` functions have ordinary C inline definitions in embedded bitcode. Lowering calls those definitions, never reconstructing their memory operations. It gives them internal linkage. Raw `none` output retains their bodies and calls for inspection; LLVM decides whether to inline under the selected optimization pipeline. The external `reemotion_mmio_*` declarations are reached only for MMIO. Both write interfaces explicitly declare two u64 arguments, low half followed by high half; their LLVM signatures require no target-specific B128 coercion. SB passes a zero-extended byte and zero high half. Signature 6 retains its existing x86_64 machine-level argument sequence. `clone_context(destination, source)` and `sync_context(destination, source)` are void, ordinary inline functions with explicit pointers; no struct return or hidden sret is used. The caller allocates and aligns the complete context to 64 bytes. LLVM may split these aggregate copies into field accesses; no hard-coded register-slot reconstruction or manually created phi is required.

The shared C declarations in `include/reemotion/runtime/memory_abi.h` define the view and MMIO providers; `include/reemotion/runtime/imports.hpp` defines their signature/version/layout requirements. Layout 3 is 64 bytes: RAM pointer 0, scratchpad 8, protected ranges 16, count u32 at 24, reserved u32 at 28, VU0 MicroMem32, DataMem40, mapping-state pointer 48 and reserved u64 at 56. Each protected range is 12 bytes: u32 bank, begin and exclusive end. Banks1/2/4/5 identify RAM/scratchpad/VU MicroMem/DataMem by physical backing offsets. Runtime installs validated instruction protection before entry, including all native dependencies and aliases. Backings, view, ranges, mapping adapters and context must not overlap and must outlive execution. Pointers are process-local. The owner supplies 32 MiB RAM and 16 KiB scratchpad; ordinary accesses use the path's packaged constant table. [Static mapping](static-tlb.md) defines approved transitions and broader limitations.

The fixed profile accepts zero-extended or sign-extended B32 addresses in B64 storage; other high bits fault. Guest addresses are classified before producing any host backing pointer. Effective-address addition still wraps in B64. Selected views are:

| Guest interval (end exclusive) | Access path |
| --- | --- |
| 00000000–02000000, 20000000–22000000, 30000000–32000000, 80000000–82000000, a 0000000–a 2000000 | Same RAM pointer plus low 25 backing offset |
| 70000000–70004000 | Separate scratchpad pointer plus offset |
| Physical 10000000–10010000 and 12000000–12002000; corresponding kseg0/kseg1 aliases | External MMIO provider with normalized physical address |
| Other addresses, including VU storage, BIOS and IOP views | GuestFault in this narrow fixed profile |

All RAM aliases normalize to one backing pointer, so LLVM sees writes and reads to the same bytes even across aliases. There is no host-pointer cast of a guest address, page-fault MMIO path or signal preemption. Dynamic TLB changes remain deferred; this helper cannot accept them silently. MMIO windows only classify potential device access: the provider must validate individual registers, widths and permissions and explicitly report unsupported devices. These windows do not implement GS or guarantee valid behavior for reserved registers.

Helpers support widths 1/2/4/8/16 with natural alignment. Native EE lowering uses 1 for LB/SB,4 for LW/SW/LWC1/SWC1 and 8 for LD/SD; other EE memory classes remain separately gated. Unsupported widths return Unsupported. Full access bounds are checked; RAM/scratchpad reads zero-extend raw bits into the i128 output and do not touch context. Stores write only the requested low bytes, including both explicit halves at width 16. Before an ordinary store, overlap of any written backing byte with a protected range causes `llvm.trap`, terminating execution before mutation, including identical writes and all aliases. Adjacent data sharing a page remains writable. The current helper scans the provider's protected ranges; no fastest-performance claim is made. Missing required backings, a missing nonempty range list or nonzero reserved field returns HostFailure. Invalid/unmapped addresses return GuestFault without effects.

Entry exits are1 Dispatch,2 GuestFault,3 Unsupported and 4 HostFailure. There is no guest-return-to-host sentinel: JR uses its guest target. MMIO returns 0 for synchronous completion or a nonzero code before any effect; unknown status is normalized to HostFailure by generated code. Pending, accepted asynchronous work, post-effect errors and retained waits cannot be expressed through these temporary providers.

Before the helper call, the local context records the current uncompleted instruction and captured delay tuple. The context-free MMIO provider receives only the memory view, normalized physical address, width and raw data/output pointer. It must not access CPU state through globals, retained pointers or another view, invoke guest callbacks, switch guest threads, or alter guest PC/registers. It may perform the requested device effect and maintain device state/pending events. CPU-state work uses a separate explicit Runtime handoff; a pre-effect request can return Dispatch and let the generated exit publish the precise local context first. A successful read supplies raw bits; lowering applies only the load destination writeback: integer extension with preserved GPR high half, or raw FPR32 for LWC1. Loads into r0 still perform the access. Successful accesses continue without shared-context synchronization. Nonzero status leaves guest memory/devices unchanged; lowering publishes local state on the failure exit and never retries a completed effect. Providers must not retain the output pointer or fabricate completion for unsupported devices. Architectural exception handoff remains separate. Runtime HLE owns supported syscall interpretation, scheduling and callbacks; this memory-access contract does not implement those paths.

External MMIO calls remain opaque to optimization: no readonly, memory(none), speculatable, noalias or capture restriction is asserted. Ordinary memory accesses are visible LLVM loads/stores and may be optimized under the selected result-equivalent execution profile. Known RAM/scratchpad addresses can eliminate the MMIO path entirely. Completion/cost/exception integration and protection for other Runtime/device writers remain product implementation work.

Output uses TargetMachine DataLayout with explicit x86-64/AVX2 or cortex-a 55/NEON selection. Default `ssa` runs SROA, mem2reg, InstCombine and SimplifyCFG; `O2` and `O3` use their corresponding standard pipelines. No forced-inlining pass is installed. `none` retains the single local context alloca, typed accesses and visible helper definitions. Optimized modes can scalarize local fields; calls and whole-record synchronization may retain some storage. Verification runs before and after optimization. LLVM21.x with both X86 and AArch64 is required.

## Performance direction

The initial representation is one local context initialized at entry, with an explicit shared-context copy at CPU-state handoff/exit boundaries. Ordinary successful MMIO does not copy or observe this context. LLVM may eliminate redundant accesses and introduce phi nodes when needed, while opaque service calls expose the current state and invalidate cached assumptions. Do not force context accesses to be volatile or assert unproven alias/effect attributes. Further region optimization must preserve the full-context bridge and observation/recovery boundaries. Eliminating unnecessary stores across services requires explicit observation sets, not guessed Runtime behavior.

Express packed guest work as vectors where the operation has matching lane semantics. LLVM has arbitrary-width integers and fixed vectors, and provides both loop and SLP vectorization; see its [vectorizer documentation](https://llvm.org/docs/Vectorizers.html). Explicit vector lowering reduces dependence on the optimizer recognizing packed operations from a long scalar sequence. Target legalization may still split or expand an operation. Inspect native code and benchmark representative kernels.

| Guest value/operation | Selected lowering direction |
| --- | --- |
| Raw B128 storage | i128, a fixed vector or two i64 values as appropriate; preserve context layout and little-endian lane order |
| Low-word/low-doubleword writes | Explicit extension and merging with preserved high bits; do not inherit host register zero-extension |
| Packed integer MMI | Vector lanes of the required width; explicit saturation, shuffle and accumulator behavior |
| VU vector arithmetic | Four float lanes with masks/preserved components and profile-specific flags/pending results |
| Scalar integer/FPU work | Scalar LLVM operations, with explicit guest corner cases and numeric profile |
| Ordinary RAM | Checked/translated host storage accesses; eliminate repeated checks only under valid region/mapping proofs |
| MMIO | Context-free imports with explicit device-memory parameters and ordered effects |
| SYSCALL, kernel waits and callbacks | Loader-bound HLE service exports under a declared execution profile. SYSCALL handoff is implemented; kernel providers, waits and native continuation recovery remain pending |
| Precise guest faults | Explicit checks and materializing exit paths before the failing operation's effects |

An i128 arithmetic operation is not a request for one 128-bit SIMD instruction. Packed lanes require vector operations; a scalar i128 add carries between lane boundaries. Instruction selection and hardware support determine the final sequence. Keep `unsigned __int128` as the raw C++ context storage type without prescribing physical registers.

The selected host profile 2 is Linux x86_64 SysV with AVX2 and OS-enabled AVX
register state, using explicit `x86-64` CPU and `+avx2,-fma` features. It is not
an implicit build-machine-native target. EE lowering, VU lowering and object
emission use the same feature selection. The linker writes host profile 2 in
manifest offset 16; the loader rejects profile 1 and unavailable AVX2 before
mapping or execution. Container 3.28 and the C signatures/layouts remain unchanged;
packages built for profile 1 must be rebuilt. AArch64 object generation uses
cortex-a 55/+neon; packaging still needs its own host/container/stack profile.

VU native arithmetic now uses the private C `vu_simd.h` helper for four-component
ADD/SUB/MUL, their ACC/MADD/MSUB forms and outer products, including broadcasts
and scalar-I/Q inputs. Clang fixed vectors produce constrained `<4 x float>`
arithmetic and `<4 x double>` range diagnostics. Internal values may be vectors;
all non-intrinsic helper interfaces remain scalar/pointer C signatures. The seed
verifier admits only four-lane float/double vectors, rejecting scalable vectors,
vector C parameters/returns and target-specific intrinsics. Target binding still
precedes optimization; this does not turn arbitrary optimized IR into portable IR.

Inactive components are zeroed before arithmetic and ignored during flags and
writeback. Product rounding/normalization precedes ACC addition/subtraction;
contraction, FMA and reassociation remain disabled. Masked destination preservation,
operand capture, delayed flags and readiness retain the existing contracts.
The interpreter and host Runtime macro provider keep the scalar numeric path,
providing an independent execution comparison. This is explicit lane arithmetic,
not whole-matrix recognition or an asserted performance improvement.

Measure optimization/code-generation settings against runtime throughput, code size, instruction-cache cost and memory use. O3 is an experiment, not proof of maximum performance; compare O2 and workload-specific passes. PGO/LTO may be evaluated later with genuine guest workloads and preserved Runtime/recovery boundaries. LLVM does not itself prove PS2/result equivalence or guarantee a faster whole program than QBE.

## Guest semantics and LLVM validity

The lowering must produce defined LLVM behavior for every guest input admitted by the chosen profile. LLVM UB/poison rules are explained in the [IR Undefined Behavior manual](https://llvm.org/docs/UndefinedBehavior.html). Do not let guest arithmetic special cases become optimizer assumptions or a host trap.

- Emit modulo integer operations without no-wrap assumptions unless a proof justifies them. Trapping guest arithmetic uses explicit overflow detection and the fault path.
- Normalize shift counts and check signed division zero/overflow cases before reaching the division. Preserve the IR-defined guest result/fault policy.
- Validate conversion ranges and numeric special cases before unsafe float-to-integer operations; floating-point approximation does not authorize LLVM undefined behavior.
- Construct fully defined raw register/lane values. Do not substitute undef/poison for guest bits needed by a callback, Runtime read or fallback. Freeze is not a substitute for recovering a guest value.
- Assert alignment only for proven host context/storage alignment. Form guest RAM pointers after range/address validation; do not infer inbounds/noalias/dereferenceable facts from unchecked guest integers.

The numeric profile remains [owned by PS2 IR](ps2-ir.md#approximate-floating-point-execution). Select FMA/contraction, reassociation, exceptional-value handling and acceptance tolerances explicitly. Blanket fast-math is not selected; approximate results do not establish that NaNs, infinities or signed zero are absent. Flags, raw transfers and state handoff retain their contracts.

### Precision configuration for COP1 lowering

The [COP1 precision contract](ps2-ir.md#configurable-cop1-precision) implements per-application `compatible` (default), `fast` and `accurate` presets, independently of `none/ssa/O2/O3`. `LoweringOptions.fp_profile` and CLI `--fp-profile` select a descriptor; absence resolves the module's semantic binding. Unknown policies fail. The accurate-v1 descriptor adds a guard-bit ADD/SUB correction; it is not complete hardware-exact arithmetic.

Lowering validates the FPR bank and context COP1 access binding before each instruction's effects. Missing/unbound capability returns Unsupported; disabled access returns a precise GuestFault. It captures raw operands before writeback, applies explicit FCSR deltas, and preserves GPR high halves for transfers. LWC1/SWC1 use the existing checked memory helpers with raw four-byte payloads. COP1 branches capture C before the slot and share ordinary/likely branch recovery. No COP1 usability is inferred from serial startup or a materialized bank.

Lowering records the selected numeric descriptor in LLVM metadata; the package Pass emits the matching guest description and 32-byte ABI marker. All emitted packages use [container 3.28](host-elf.md), whose numeric registry revision 1 resolves IDs1..3. The loader rejects missing/mismatched policy information before execution. LLVM metadata `reemotion.numeric` is additional inspection information. Rebuild a package to change precision; no new Runtime numeric import or context layout is introduced.

### Profile-specific helpers in the C stub

`src/aot/stub/cop1_stub.c` and `cop1_stub.h` provide the adapters; `cop1_numeric.h` owns the private shared C core. They compile into the same embedded template bitcode as context/memory helpers. The interpreter's `src/ps2/cop1.cpp` reuses the core without LLVM. Lowering does not invoke a compiler or load helper files at Runtime.

The families are `reemotion_cop1_compatible_v1`, `reemotion_cop1_fast_v1` and `reemotion_cop1_accurate_v1`. Lowering selects one at compile time and passes the stable opcode as a constant. There is no per-instruction Runtime precision branch or dispatcher. Numeric methods use ordinary C `inline`, without `always_inline`; template preparation clears Clang O0's injected `noinline` and preserves an ordinary inline hint. LLVM decides whether to inline and specialize these package-local calls. Optimization tests verify semantics, not mandatory inlining or phi counts.

Numeric helper inputs are raw B32 fs/ft/ACC values. Its explicit output is the same logical four-field record used by the interpreter: result bits, cause mask, cause value and sticky set. Prefer an explicit output pointer to keep the source interface independent of aggregate-return ABI coercion. Lowering captures all sources before the helper, then applies the destination and FCSR delta after success. Helpers do not receive a CPU context, touch a mutable register singleton, access MMIO, invoke Runtime or commit guest state. Raw moves/memory transfers and COP1 branch control retain their existing direct semantics and do not need a numeric helper solely because a precision preset is selected.

Share policy definitions, bit normalization and edge-case rules with interpreter evaluation so the implementations cannot acquire independent defaults. Whether a particular operation uses a common C numeric core or two implementations, compare both against independent vectors and against each other at execution boundaries. Keep output-record layout assertions in the shared header and validate loaded helper signatures through the Clang-produced types. Missing helper/policy support is a lowering error at the affected guest PC; do not substitute another family.

The stub is compiled with strict FP and no contraction. Constrained LLVM rounding operands describe the assumed environment; they do not themselves switch hardware rounding. The private `host_target` component defines package-local environment helpers after target binding: SSE MXCSR intrinsics on x86, FPCR/FPSR intrinsics on AArch64. The opaque internal u64 token holds MXCSR or low 32 FPCR/high 32 FPSR. Helpers mask exceptions, clear flush/default-NaN controls and accrued status, establish nearest for fast or toward-zero otherwise, then restore caller controls and status. VU uses nearest and checks the corresponding target controls before effects. No freestanding libc/fenv imports are emitted. The portable seed contains neither architecture's intrinsics. Host COP1, VU interpretation and Runtime macros use the shared `platform/fp_environment.h` scope with the same policies. AArch64 execution evidence and package-loading support remain pending.

Native tests cover all numeric classes and profiles against independent vectors and the interpreter, raw/control/memory/branch behavior, usability faults, delay-slot retry, caller FP restoration and AOT -> IR -> AOT state. The loader/linker tests validate numeric persistence and mismatch rejection. No hardware conformance or performance benchmark is implied.

## Runtime calls, retained stacks and recovery

Public entries and hardware imports use their declared C-compatible signatures and host ABI. LLVM chooses physical registers; do not reserve R12/R13 by assuming argument values remain there. The selected retained host-fiber-per-EE-thread design uses lightweight assembly switching; switching and supported blocking syscall continuations are implemented under the [EE thread profile](ee-threads.md); general pending recovery/callbacks remain deferred.

Future CPU-observing hardware calls may update their declared machine state. Keep them opaque to guest-region optimization until their effects are specified. Do not annotate them as memory-free, read-only, speculatable or guaranteed to return without proof. Runtime HLE uses explicit declared stateful calls for supported callbacks/scheduling; a context pointer alone does not authorize hidden effects.

Generate explicit stores before the import and reloads on compatible Resume. Use non-tail calls where the retained-call/reply/exit contract requires a frame; propagate nonlocal guest exits through generated caller epilogues. Every restored continuation checks lifecycle, guest control mode and native/mapping validity before running guest semantics. Completed device effects and cost publication remain origin-bound and occur once.

LLVM's [Language Reference](https://llvm.org/docs/LangRef.html) defines memory-effect attributes, calling conventions and call/tail semantics. These annotations are semantic promises; incorrect annotations can remove the bridge observations. Mark host exports nounwind only when their declared contract forbids unwinding across the boundary; providers must handle their own host errors. Do not use LLVM exception unwinding for guest faults. Stable public entry/recovery identifiers and extents must be preserved/extracted after optimization and linking; an unverified debug location is not an executable recovery recipe.

The initial backend uses explicit materialized exits rather than stack maps or arbitrary host-PC deoptimization. Inline ordinary computations only where exception/control/entry behavior remains recoverable; retain required entries and recovery glue. MMIO stays a Runtime call. The [EE clock design](ee-clock.md) implements weighted block/control-flow accounting and frame pacing; hardware Timer/event delivery remains separate work. It supersedes the previous prohibition on loop/backedge accounting, without host-signal takeover.

## ELF linking and dependency checks

`compile_module_to_objects` emits ordered selected-target PIC ELF64 ET_REL units through partitioned ThinLTO backends. The singular inspection API normalizes these objects into one relocatable object without repeating optimization. PackageMetadataPass emits guest initialization layout 3, including complete static mapping tables, and the transitional ABI marker in one metadata owner; serialized PS2 IR is absent. Hidden freestanding memory support comes from embedded Clang bitcode in the helper unit. Native host unwind tables are disabled. No external compiler or linker runs during object emission.

`reemotion-link` is our own multi-object linker. It assigns segment/section addresses, applies checked PC32/PLT32/GOT relative relocations, generates import thunks/slots and emits [container 3.28](host-elf.md). Neither LLD nor GNU ld is used. The implemented generic ReEmotion loader binds the explicit Runtime registry to package slots; there is no PT_DYNAMIC/dynsym or system dynamic-loader involvement. Local GOT pointers use the custom base-fixup table. The explicit registry accepts MMIO5/6, generic HLE8, synchronous VU0 exports 10–15, exhausted-only clock 18 and direct HLE19–22; other unresolved names fail.

Optimization/legalization may create libc/compiler-runtime calls, for example a memory helper or wide arithmetic helper. Audit all final undefined symbols and relocations. Either inline the operation, link verified offline support code or declare an actual versioned Runtime helper contract; no undeclared host-library dependency or guessed function signature is permitted. Keep the generated ELF free of unsupported initialization, TLS and unwinding dependencies.

## Local evidence and implementation work

A temporary x86_64 probe was compiled with the installed ROCm LLVM build reporting `23.0.0git`, source revision `46fcb339fb61119b337f973c7ca9e710a319fdd0` plus vendor patch revision `440716f8b87be9d8e20ed910e10e5b6d14d57cf6`. This identifies an assessment tool, not a pinned product dependency. Its configured targets are AMDGPU, SPIRV and X86; this installation does not provide the required AArch64 backend.

This historical assessment used a different loading route from the selected product architecture. The probe passed LLVM O3/verification, emitted a PIC object and ran through the host dynamic loader. It checked a three-pointer SysV mock Runtime call, word sign extension and upper-half preservation, reload after Runtime edits, explicit action exit, scalar FP, four independently wrapping i32 lanes and a 128-bit bit copy. Disassembly showed SSE2 PADDD for the packed add and an XMM move for the raw copy. The final shared object had one declared test JUMP_SLOT. These are isolated codegen/ABI checks, not measured emulator speedups or product-loader/fiber/exception validation.

The fixed-memory stub revision passed the ordinary Clang21/LLVM21.1.8 Debug build and unified runner: 58 doctest cases and 24 Python tests. Coverage includes clone isolation, single entry allocation, exit writeback, context-free MMIO with unchanged CPU records, full context/view layouts, incompatible bitcode, independent lowering, register and delay-control ordering, native C helper RAM aliases/scratchpad, MMIO statuses and pre-write abort, ordinary-memory execution without MMIO and preservation of fixed MMIO addresses across calls. Inlining is not an acceptance requirement. Generated none/ssa/O2 modules pass LLVM verification; the runner retains the current default serial.ll. Phi counts are not test assertions or acceptance criteria; verification and state/control-flow contracts determine correctness. The current O3 serial assembly has no context copies in the normal device-access loop; remaining copies are at entry and exits. Its frame reserves 960 bytes, so full-record initialization and exit publication still have visible costs. These are static code-generation observations, not a guest execution benchmark.

Remaining product work includes kernel/device providers, interpreter/target resolution and native recovery across guest kernel control changes. No product retained-call or HLE service protocol is implemented by the temporary memory interface. Future execution tests must compare observable guest state and device effects across native/IR and handler transitions.

### VCALLMSR lowering

VCALLMSR is the 67th supported native class. It reads CMSAR0 through existing
control signature 11, checks status and the full unsigned index against 511,
then calls start signature 10 with index*8. A failed read or invalid index cannot
call start. Read/start failures publish precise unretired EE PC and captured
slot control; success neither copies nor exposes the local CPU context. CCR
widths and access directions belong to the provider, while CFC2 applies the
existing W32 sign-extension/high-half-preservation rule. This introduces no
new import, signature or container revision.

The offline-linking revision adds verified none/ssa/O2/O3 object emission and custom container 3.28 packaging tests. `serial.O3.o` and `serial.host.elf` are retained by the unified runner. Structural linking and independent guest-description validation do not establish native guest execution or product loader correctness.

Acceptance for the offline-link revision: ordinary Debug build and the unique runner pass 66 doctest cases and 29 Python tests. This covers object/link structure, package memory helpers and independent IR; it does not execute guest code.

## Current HLE integration boundary

[Runtime BIOS HLE](hle-bios.md) supplies supported kernel services. EE decoding/IR, context bitcode, scalar lowering, memory helpers, native object/linking and the generic loader form the current infrastructure.

The current fresh serial fixture lowers, compiles and links through SYSCALL. Native mock ABI tests cover all four optimization modes, shared-context identity, low 32 selectors, code20, service register updates, exactly-once completion, pending non-replay and terminal exit. These are transport/control-flow checks. The serial Runtime now executes the fresh package with real KExit and debug serial providers through cleanup. Broader devices, pending recovery and fibers remain pending.

## Raw-instruction fallback boundary

Native Dispatch continues through `execute_memory` using the existing layout 1 PC/control tuple. Each step fetches current guest RAM/scratchpad bytes through the package's active mapping stage under executable region permissions, decodes one instruction and feeds the same execution core as standalone PS2 IR interpretation. No complete runtime Module, external IR file, original ELF, LLVM or unverified decode cache is used. MMIO is never an instruction source. Captured slots and full B64 indirect targets continue without replaying native work. Memory/MMIO remains context-free and HLE uses explicit stateful transport.

The serial Runtime selects auto/interpreter. Auto chooses validated catalogue entries and uses current-byte interpretation on a miss; interpreter forces EE/IOP/VU interpretation. There is no strict native mode. Dispatch preserves Machine costs and device effects, including captured-slot recovery. Interpretation can return to a catalogued leader. The [EE overlay contract](ee-overlays.md) owns multi-image inputs, source guards and native candidate identity. JIT, dynamic TLB and general pending recovery remain outside this increment.

## Mandatory project Pass pipeline

`src/aot/passes/` is an independent LLVM New Pass Manager component. Lowering records original opcode, cost category, guest PC and committed prefixes at operand-bearing internal quota markers. Markers also carry the current Machine/context/reply and captured continuation SSA values, so insertion never depends on block names or potentially dead arithmetic. Lowering does not compute weighted costs or generate quota control flow.

`EeSyscallSpecializationPass` runs after guest CFG construction and before
EeQuotaPass, optimization and splitting, including none. Lowering emits an
operand-bearing `reemotion_marker_syscall_v1` with Machine/local/shared pointers,
code20, r3.low 32 and reply, plus PC/stage/opcode provenance. The Pass analyzes
known bits of integer SSA values and the invocation-local GPR fields over all
LLVM predecessors, startup roots, indirect tables and loop backedges. Equal
facts survive joins; conflicts become unknown. Unrecognized writes/calls discard
knowledge. Private `reemotion.gpr.effects` metadata states helper write masks;
it is not a LLVM memory-effect attribute. Analysis exhaustion keeps generic calls.

Only a proved zero-code20 registered selector selects its C direct helper.
Specialization repeats conservatively after proved calls become v0-only effects;
remaining sites become the existing generic handoff. All syscall markers are
removed before output. The Pass neither implements kernel services nor emits
CPU execution checks with IRBuilder. [Direct HLE](aot-runtime-abi.md#direct-hle-service-specialization)
helpers extract explicit arguments, perform restricted writeback and preserve the
retained-stack protocol. Unknown services retain full generic publish/reload.

Direct adapters take the shared CPU as an additional private C argument, never
as a scalar Runtime-export argument. Only the two blocking adapters publish and
merge its service_sequence for idle interrupt callbacks. GPRs and delay state
remain in the invocation-local record. The Pass supplies this pointer from its
existing marker; the C seed owns the sequence checks and terminal error rules.

`EeQuotaPass` runs before generic optimization and before AOT/stub splitting, including `none`. It computes policy 2 weights with `ps2/ee_cost.hpp`, handles dynamic syscall completion using the C helper and inserts quota calls plus terminal failure edges. The C seed owns overflow/status checks, precise state publication and failure behavior. All markers are removed before output. Original cost survives optimized-away guest arithmetic; likely annulment, slot costs and failures retain their committed-prefix rules.

Combined text merges stub definitions before one optimization pipeline over bounded functions. Object emission uses bounded pre-link pipelines and parallel ThinLTO backend imports/optimization, then runs `PackageMetadataPass` in the metadata owner before native emission. This Pass reads only LLVM metadata and the initialization global; it emits guest layout 3, numeric ABI and VU/IOP descriptors, then removes the redundant inspection image global. It neither reserializes nor separately derives package information from the original `ir::Module`. Text views retain readable initialization and metadata. All four optimization modes run mandatory passes and LLVM verification; ordinary inline remains advisory.

COP1 decode/canonical IR, interpreter execution and native lowering cover all 34 EE COP1 classes under the [versioned numeric descriptors](ps2-ir.md#configurable-cop1-precision). Native coverage totals 62 classes. Unsupported classes still fail with their guest PC; packages never silently drop them. Numeric helpers are package-local definitions from embedded C bitcode, with ordinary inline hints and no Runtime numeric import. Synchronous EE-to-VU execution covers smoke, arithmetic, control, memory and upper fixtures; broader native ISA support and hardware-conformance validation remain separate work.

## Implemented synchronous EE-to-VU lowering

The current subset adds ADDU/SUBU/XOR/SLTU/SRL/DSLL32/DSRL32/LD/SD/SW/SYNC_L
and CTC2/CFC2/VCALLMS to the previous 48 classes, totaling 62. Word arithmetic
wraps in i32 and sign-extends;64-bit operations preserve destination high 64.
SRL uses logical 32-bit shift followed by word writeback. DSLL32/DSRL32 shift
low 64 by imm5+32. SYNC_L is an ordering no-op under this serial profile; opaque
VU/device calls preserve the necessary upload/start/read observation order.

COP2 gates check bound/enabled bits 10/11 before a device call. Unbound exits 3;
disabled exits 2 with exact PC/delay state. The generated call passes only view and
explicit scalar parameters/output. CFC2 low 32 results sign-extend to low 64 with
high 64 preserved; r0 still calls. CTC2 passes raw low 32. VCALLMS passes imm15*8
and the existing 16-byte VU reply. Successful calls stay in the current invocation,
without publishing/reloading EE context. Failure publishes exact local PC and
captured branch state; only Unsupported3 is a pre-effect rejection. Other VU
statuses are terminal HostFailure4, including a partial VU prefix.

The C bitcode validator checks view layout 3/64 bytes, all offsets, the six
scalar provider signatures and 16-byte reply. Embedded template portability is
unchanged: target/layout binding precedes optimization, and product execution
remains x86_64. CMake tracks the new shared `vu0_abi.h` dependency.

`--include-vu` now produces complete fixture objects with EE code and discovered
VU blocks, then our linker emits container 3.28. Runtime owns zeroed backings and
binds explicit providers; it does not preinstall microprograms from the directory.
Fresh full fixtures run through EE reset/upload/start/wait/readback/SIO/KExit in
native and IR. Separate none/ssa/O2/O3 verification and object checks remain
structural evidence; O3 full execution has independent serial expectations and
path counters. See [VU execution](vu-execution.md#synchronous-ee-upload-and-vu0-services)
for supported services, continuation and failure rules.

The native backend supports 383 EE classes, including QMFC2/QMTC2/LQC2/SQC2.
QMFC2 stores a complete i128 GPR; QMTC2 passes low/high i64 halves. LQC2 uses
the existing i128 read scratch and then calls VF write; SQC2 reads VF into the
scratch and passes both halves to the memory helper. Successful operations do
not copy/reload EE context. No volatile state or speculative/provider memory
attributes are added. COP2 checks precede memory effects; the completed-read
LQC2 failure path is terminal 4 even if VF write returns 3. Seed-only wrappers
are removed before code generation, so unused VF services do not become imports
in unrelated modules, including unoptimized objects.

VSUB/VIADD/VSQI/VISWR, VADD/VMUL/VMAX/VMINI/VISUB/VIAND/VIOR,
VMADD/VMSUB/VADDA/VSUBA/VMULA/VMADDA/VMSUBA and the fixture's
B64 DADDIU/DSLL setup raise native
coverage includes all 48 x/y/z/w broadcasts of these upper
arithmetic/selection operations, all 22 I/Q consumers and four Q producer/wait
classes. Canonical macro operands become scalar constants in
signature 15 calls; no raw EE word is decoded by Runtime, and no CPU context
is passed or copied on success. The provider reuses the shared VU
arithmetic/memory core under the
[synchronous macro contract](vu-execution.md#synchronous-ee-macro-execution).
Failed calls publish precise PC/captured control and cannot retire or replay
the instruction. The seed wrapper is removed before object emission even in
opt none, so unrelated packages do not import macro execution. Container 3.28
expands the explicitly typed macro binding to kinds 1..42 without changing wire 3.0, EE context 1,
memory view 3 or VU state 7. DADDIU/DSLL wrap low 64 without nsw/nuw and preserve
the destination's high 64.
I/Q opcodes normalize to selector 5/6 with target 0, while canonical IR retains
the CCR21/22 dependency. These calls consume the shared published scalar and
do not pass its value from an EE GPR or a fictitious VF target.

ACC writers lower three canonical operands to destination 0 plus VF source,
target and mask. VMADD/VMSUB retain ordinary VF destination operands. The
service uses shared VU arithmetic, so both paths preserve ACC/masks/flags
without adding CPU-context transfers or a second arithmetic implementation.
Broadcast opcodes normalize to base kind plus the scalar selector in the same
signature 15 parameter. The canonical ft operand has the selected single-lane
read mask, independent of the write mask; no extra wire operand is needed.

Q producers carry VF32 single-lane reads plus Component2 operands. Lowering
passes typed fs/ft component constants to kinds 19–21; WAITQ uses kind 22 and
four zeros. Implicit Q and flag writes remain entirely inside the context-free
provider. No CPU clone/sync, raw word decoding or local arithmetic is added.
Provider completion/failure follows the existing COP2 gates and captured-slot
exit protocol in all optimization modes.

Unary/transfer macros use destination/source VF constants and mask, with
conversion scale 0/4/12/15 in target. OPMULA has implicit destination 0 and
OPMSUB retains its explicit VF destination; both use mask 14. VNOP passes four
zeros with kind 30. All14 classes call the existing context-free signature 15.
MR32's canonical source footprint describes rotated reads; Runtime receives
the destination mask and captures source lanes before writeback. No numerical
implementation is duplicated in LLVM lowering.

The twelve remaining integer/memory/random/clipping macros normalize to
signature 15 kinds 31–42. Signed VIADDI imm5 is transported as its checked five
encoding bits; scalar transfer/random components remain explicit constants.
Updating loads/stores and CLIP use the shared device state without publishing
EE registers. Native coverage includes 118
macros. Micro and macro integer loads share the corrected no-write empty-mask
rule. Container 3.28 requires the current contract; LLVM remains offline-only.

## SDL Hello EE instruction coverage

The frontend now accepts 266 EE opcode classes; the interpreter and native
backend each support 264 classes. The original graphical fixture can be rebuilt
and its entire executable-section candidate set lifted to a standalone module.
This does not establish reachability or distinguish every embedded datum from
an instruction, and the graphical application is not yet executable.

The added frontend classes reuse the original design IDs: BC0F/T, MADD, PLZCW,
PMFHL_LW and TEQ. MADD assembles low 32(HI/LO), adds a signed 32 product modulo 64,
then sign-extends both result halves and preserves pipeline 1. PLZCW counts
leading sign bits minus one in each low 32 lane and preserves high 64. PMFHL_LW
writes all 128 bits in LO0/HI0/LO1/HI1 word order. TEQ retains code 10, compares
low 64 and requests Trap before retirement when equal; BREAK and overflowing
ADDI likewise terminate with exact PC and captured slot state. Exception-vector
routing remains outside this CPU increment.

Native coverage now includes the existing interpreter's scalar shifts,
comparisons, conditional moves, delayed branches, both multiply/divide
pipelines, HI/LO transfers, normal byte/half/word/double/quadword memory,
byte-enabled unaligned merges and POR/PADDUW. The native backend keeps
register-width and delay capture semantics; checked integer/accumulator and
masked-memory effects live in the ordinary-inline C seed. The portable
shared-template intrinsic registry admits scalar ctlz for PLZCW.

Partial MMIO merges are Unsupported before provider invocation. Full byte-mask
merges may use one ordinary MMIO access; no read/modify/write or partial device
transaction is synthesized. Selected backing bytes are checked for code write
protection before any store. Loads to r0 still access memory. SYNC_L/P are
ordered no-ops in the current serialized, coherent functional profile, without
hardware pipeline/cache timing claims.

Remaining execution boundaries are ERET and MTSA. BC0F/T now sample DMAC state
through an ordinary-inline C helper before the slot; CACHE supports DXLTG,
DXWBIN and DHWBIN in the coherent-memory profile. Other cache operations reject.
Exception return and MTSA's restricted sequences still require review.

The existing unified runner rebuilds the SDL fixture with `$PS2SDK/ports`,
checks complete lifting and retains `hello.ir` and `hello.ps2ir`. Independently
specified assembly encodings, wire round trips, special integer values,
precise slot faults and native/interpreter register/RAM/cost comparisons cover
the added CPU paths. Full SDL lowering, object generation and own linking now
have compilation coverage in `none` mode. [EE devices](ee-devices.md) implement
synchronous GIF/scratchpad transfer and event state; SIF/IOP execution, kernel
startup and GS presentation remain separate work.

## Shared indirect transfers

Indirect EE transfers share one full-B64 return-target switch per mapping stage.
Each site captures its source before the slot and charges committed work before
entering that shared switch. A control-only phi carries the captured address;
register state remains in the entry-local context. This avoids duplicating all
known continuations and internal candidates at every JR in large SDL modules. Unknown targets still
publish complete state and Dispatch, without replaying the slot or its cost.

## IOP native definitions

[IOP compilation and execution](iop-offline.md) owns the independent 32-bit IRX
input, shared load-delay C execution core and base-relative native definitions.
Optional IOP modules are
merged with unoptimized EE/VU definitions before the selected AOT/helper
optimization pipeline. PackageMetadataPass emits symbol-named IOP descriptions;
the own linker resolves directory VAs. Container 3.28 preserves original IRX
bytes and typed native entries. Runtime installs real relocations and selects
native by full source equality, otherwise interpreting current IOP RAM. Stores
that can affect source return to the owner to revalidate executable bytes;
proven disjoint RAM stores continue in native code. Both host targets have
LLVM/object validation; only x86 has package loading/execution. Freestanding memory definitions are merged
after final optimization to preserve backend legalization targets.

## COP0 register helpers

Approved static TLBWI extends native/interpreter coverage to 264 classes. Before
lowering, bounded initialization analysis produces the complete default and
stage-specific mapping plan. Readonly mapping globals belong to the AOT half,
not the C seed half. Memory helper calls carry explicit constant tables/counts;
CFG identities include guest PC and mapping stage. Mapping metadata retains
independent facts even when LLVM folds away a table. PackageMetadataPass emits
them into guest layout 2 after final optimization. It does not reanalyze source
IR. [Static mapping](static-tlb.md) owns ASID/Global, initialization, commit,
loader and fallback rules. Helper validation and commits remain ordinary-inline
C code; no forced inline or optimization-count criterion is added.

MFC0/MTC0 and EI/DI lower through ordinary-inline `reemotion_stub_cop0_v1` and
share `stub/cop0_semantics.h` with interpretation. Machine layout 5 supplies a
Runtime-owned COP0 bank; the backend does not clone it with EE context or expose
it through MMIO. Status writes update the entry-local CU enabled fields, which
are published at existing recovery boundaries. Failed operations preserve
precise PC/control and charge only the committed prefix. Current native coverage
is 264 classes, with descriptor restrictions specified in [COP0 execution](cop0.md).

## Native EE thread startup discovery

Lowering first publishes typed instruction/provenance facts and initialization metadata. The mandatory New PM EeThreadPass consumes these LLVM facts before native region construction, discovers supported CreateThread roots and the SetupThread return trampoline, and discards its temporary facts. Lowering builds the corresponding guest CFG and stage-qualified startup switch; it does not infer thread roots independently. EeSyscallSpecializationPass then proves explicit service calls from the complete LLVM CFG; EeQuotaPass handles original committed costs before generic optimization. PackageMetadataPass emits the surviving roots into guest initialization layout 3/header 144. See [EE threads](ee-threads.md) for the bounded proof, syscall scope and retained-stack lifecycle. Only startup/restart enters this switch; ordinary scheduling resumes the same imported host call. AArch64 has structural/object checks, with retained-stack execution still limited to Linux x86_64.


## CRT0 scalar HLE services

The shared HLE registry includes SetupHeap, EndOfHeap, FlushCache and GetMemorySize.
Their proved selectors specialize through the same mandatory Pass as thread
services. C adapters extract guest parameters and validate replies; lowering
adds no allocator/cache implementation or context publication for these calls.
The installed-CRT0 fixture covers all optimization modes, direct native execution
and AArch64 object generation. Full SDK kernel patch/timer initialization remains
a separate dependency; see the [service contract](aot-runtime-abi.md#crt0-hle-bootstrap-services).

## CPU mode and memory adapters

Lowering passes Machine to ordinary-inline `reemotion_stub_guest_*_static_v1`
adapters. The C seed's shared `ee_access.h` checks effective KSU/EXL/ERL and the
whole B32 address extent before the existing constant mapping and backing helper.
MMIO/VU providers retain their context-free MemoryView ABI; DMA and HLE kernel
memory operations keep their explicit privileged access.

Native entry validates fetch eligibility. High known instruction PCs and captured
indirect targets use `reemotion_stub_fetch_v1` before execution/dispatch. A known
low PC is eligible in every admitted mode and introduces no additional call.
These are semantic permission checks, not arbitrary-PC entries or periodic
checkpoints. MTC0 and delay slots can retire before the subsequent fetch fails;
quota publication retains only that committed prefix and failure publishes its
precise PC/control tuple. See [COP0 segment eligibility](cop0.md#cpu-segment-eligibility).

## Bootstrap descriptor analysis

EeThreadPass uses owned LLVM startup facts to follow the 23 implemented scalar
services. Successful SetupThread handles the SDK automatic-stack sentinel with
checked bounds and writes the known empty argument vector. Stack-relative stores
can build thread descriptors outside installed image regions. Low-B64 LQ/SQ facts
propagate a copied function word; unknown bytes and writes invalidate it. Device
writes preserve RAM facts only when the single-stage package mapping proves the
serial TX byte register. GetOsdConfigParam invalidates its guest output.

These facts identify startup roots; they do not expose arbitrary-PC entry or
assume every kernel hook returns without memory effects. SDK-installed hooks
remain an analysis boundary on paths that invoke them. Other known paths can
discover the SDK helper root without assuming hook purity. Runtime accepts
priority 0 and opaque descriptor metadata; it rejects native StartThread when
the package lacks its root. See [EE startup discovery](ee-threads.md#sdk-descriptor-and-bootstrap-discovery-coverage).

## Internal indirect candidates

Before native CFG emission, EeIndirectTargetPass consumes owned initialization,
region and instruction facts. Aligned initialized non-instruction words naming
decoded PCs become candidate internal destinations. ELF RWE segments can contain
both text and tables, so execute permission alone cannot classify those words.
Block-local LUI/ADDIU/ORI/OR facts also discover materialized code addresses,
including constructor helpers and callbacks passed to functions or stored for
later JALR. Named stores preserve GPR facts, and modeled unrelated register
operations preserve other known registers. This includes DADDU, DSUBU and
DADDIU: they invalidate only their destination. A common LUI callback address
must survive B64 copies which prepare unrelated arguments before ADDIU/ORI. Collect a candidate when its address
is constructed, without requiring an adjacent indirect call. Unmodeled effects
and control boundaries discard register facts; values must match the complete
sign-extended guest PC. This is not a memory-alias or callback-registration proof.

A separate address-building hint retains a LUI base across direct JAL calls
until a modeled local destination write or another control boundary discards
it. This covers SDK callbacks whose upper address is kept in a register and
completed after intervening calls. A callee may clobber that register: the hint
can therefore add a spurious candidate, but never establishes a constant GPR,
callee-save guarantee, direct edge or fresh entry. Runtime still uses the actual
full-B64 target. JAL discards its link-register hint before the slot; unrelated
loads, integer destination writes and canonical NOPs preserve other hints.

Candidates share the existing per-stage full-B64 switch with return sites. They
do not add fresh-invocation/thread entries, assert table immutability or replace
guest memory reads. A changed table selects its current target; absent candidates
still Dispatch after the slot and original cost commit. Initialization words can
produce extra candidates, which only expand supported internal execution paths.
There is no claim of complete indirect reachability or dynamic-code discovery.

Native/raw/canonical tests cover populated writable tables, duplicate/non-code/
unaligned values, changed table entries, slot effects and equal costs. The real
SDK fixture additionally exercises constant constructor calls, its priority 0
helper and the TimerHandler_callback → AlarmHandler → user callback chain.
An independent native test overwrites an address base inside the callee and
checks that dispatch follows the new guest value, with equal state/cost and
exactly one slot effect, despite the earlier syntactic candidate.
Scheduled times, callback ID/argument, interrupt masking, rescheduling and
cancellation have independent serial expectations. The Runtime's Handler2
adapter supplies the published guest continuation as `last_pc`, or zero during
HLE idle; the actual SDK chain forwards and checks it. This adds no LLVM helper
or public import and does not implement kernel SetAlarm syscalls.
EeThreadPass follows implemented SIF DMA send/query/arm services, including
their interrupt selectors. A send invalidates memory-backed facts because
explicit peer input may commit DMA before it returns. Later native callback
roots require fresh proofs; incoming data cannot preserve an earlier descriptor
constant merely because the source package initialized it. A local concrete
AddIntcHandler/AddDmacHandler registration also supplies a native root candidate
when earlier SDK control flow prevents whole-path analysis, as for the SIF
receive handler. Unknown arguments and nonzero code20 do not justify candidates;
Runtime validates the actual registration. The
[SDK CMD/RPC fixture](development.md#sdk-cmd-and-rpc-fixture) checks guest
protocol execution against a serialized test peer; product IOP services remain
separate.

The original SDL native path now arms SIF0 and reaches the SDK's CMDINIT
polling loop. A deterministic clock-provider cancellation checks that waiting
boundary without EE fallback. Generic SIF DMA services now have an explicit
synchronous peer binding; their serial fixture checks all four modes native-first.
This absent-peer regression remains explicitly unbound. The product CLI now
binds the queued IOP/RPC HLE profile by default; `--iop disabled` selects the
old unbound profile. Custom IRX integration has separate native-first evidence;
SDL first-frame rendering and general SDK handler discovery remain incomplete. See the
[SIF contracts](ee-devices.md#sif-register-bank).

## Native interrupt roots and quota delivery

EeThreadPass also recognizes modeled AddIntcHandler/AddDmacHandler registrations
and proves their function argument, emitting role 3 records in
`reemotion.thread.entries`. Lowering translates these roots into the same
stage-qualified startup dispatcher; it does not add every guest PC as an entry.
PackageMetadataPass includes them in the existing guest entry table, deduplicated
with thread roots. Unknown registration targets on modeled paths fail with their
syscall PC; installed hooks and unmodeled paths remain analysis boundaries.

EeQuotaPass selects `reemotion_stub_quota_events_v1` when callback roots exist.
The ordinary-inline C helper owns all checks and publication. A successful,
normal outgoing boundary publishes CPU state and calls signature 23 on exhaustion
or an eligible pending line from Machine layout 5. Device synchronization retains
the controller-masked hint across CPU masking. Its C helper checks COP0 IE/EIE,
EXL/ERL and IM2/IM3, so enabling a pending interrupt needs no new clock call.
It preserves the interrupted local register values, refreshes service sequence
and access bindings, and validates mapping/provider identity before continuation.
Failure and delay-state paths do not deliver interrupts. There is no CPU access
in MMIO or the device-only clock provider. Under budget with no eligible pending
line there is no Runtime call or context publication.
Callback JR returns through the existing full-B64 Dispatch path; the host owner
recognizes its exact return gate before considering interpreter fallback.

`hello-reemotion-interrupts` covers both target verifiers/objects and all four
optimization modes. Linux x86_64 native and auto require no EE fallback; raw and
canonical interpretation check the same serial effects. Handler order, arguments,
GP, negative return, return-slot stores, DMA visibility and register restoration
are execution evidence. They do not establish general SDK callback discovery,
architectural vector execution, Alarm semantics, IOP or SDL first-frame support.


## Complete EE MMI and SA lowering

All107 entries in `ps2/ee_mmi.def` use shared C semantics in
`src/aot/stub/ee_mmi.h`, compiled into the embedded stub. Lowering supplies stable
opcode and canonical operand references to the existing integer helper; it does
not recreate packed arithmetic with IRBuilder. An exact destination write mask
is attached to the helper call for semantic Pass analysis. Accumulator/SA-only
operations have no GPR destination effect. Analysis that cannot prove a packed
result invalidates its destination facts, including upper bits; existing POR
constant propagation is retained for VU upload discovery.

Source capture precedes all overlapping destination writes. Scalar W32/W64
preserves high 64; packed writes replace 128 bits. Accumulator bank requirements
fail before effects. New costs flow through the existing EeQuotaPass and slot
submission rules; helpers do not publish time. Ordinary inline remains a hint,
with no inlining or phi-count requirement. B128 temporary values stay inside C
function bodies to avoid target-specific aggregate/by-value C ABI coercions.

The normal partitioned object-set and ThinLTO pipelines are unchanged, including
whole-CFG semantic passes before outlining and one package metadata owner. No
whole-AOT O3 compile or Runtime LLVM dependency is introduced. The grouped EE
suite checks native-first execution, independent literal state expectations,
raw/IR interpretation, current cost and delayed commit. x86_64 and AArch64 O3
object sets and final LLVM units are retained under `build/homebrew/homebrew-ee`.
Container 3.28, wire 3.0 and public execution ABIs remain unchanged. Functional
numeric conventions and hardware-undefined restrictions are specified in
[PS2 IR](ps2-ir.md#complete-mmi-and-sa-execution).

## Checked scalar and conditional-control lowering

The 25-class increment appends IDs0x01000169..0x01000181. Checked scalar arithmetic
and all conditional traps call ordinary-inline C helpers in `stub/ee_integer.h`.
Lowering supplies typed operands, marks exact successful GPR effects and retains
precise failure publication. It does not synthesize execution-helper arithmetic
with IRBuilder or impose inlining. Trap helpers have an empty GPR write set.

Conditional links capture the low 64 predicate before their unconditional link
write and slot. Likely paths fork before the slot; BC0 likely samples the real
DMAC condition once. Existing committed-prefix markers and EeQuotaPass charge
only retired work. Faulting helpers and annulled slots cannot charge again.
Shared control-family classification extends call continuations, native roots
and conservative discovery without introducing arbitrary resume entries.

Full-CFG semantic passes, bounded private regions and serial ThinLTO remain
unchanged. Ordinary generated artifacts use O3; x86_64 executes native first,
while AArch64 receives final-IR/object structural checks. No optimization matrix,
phi threshold or required-inlining criterion is introduced. The [instruction
contract](ps2-ir.md#checked-scalar-arithmetic-and-conditional-control) defines
operand and fault semantics. Container 3.28 and public ABIs remain unchanged.


## Domain-tagged VU1 block AOT

`lower_module_with_vu_to_llvm` and object-set generation accept domain-tagged
`VuBlock` records. VU1 blocks are rebuilt using 16 KiB snapshots; generated
`reemotion_vu1_m<ID>_b<N>_v7` definitions use signature 25 and an explicit borrowed
VIF input record. Shared C helpers own domain validation, FP handling and pair
semantics. No new arithmetic or validation implementation lives in lowering.
The C seed uses ordinary inline, without inlining or phi-count requirements.

VU0 and VU1 definitions remain separate ThinLTO domains, with at most sixteen
related roots per unit. Generated VU1 globals survive the same domain selection
and final package metadata owner as VU0. PackageMetadataPass carries unit identity
into signature 9/25 object descriptors; the linker writes container 3.28 directory
layout 2 with an explicit unit field. Runtime has no LLVM/compiler dependency.

The grouped EE regression supplies explicit DVP snapshot roots through the
public library API, compiles O3 objects, self-links, loads and executes the full
VIF1 sequence native-first. Independent native/interpreter comparisons include
full CPU/DataMem, current-byte rejection and budget continuation. Automatic
The offline VIF1 trace collector now reconstructs snapshots and MSCNT roots from
explicit MPG/MSCAL/MSCNT input; the package regression uses these derived blocks.
Automatic EE/DMA input collection in `--include-vu` is still pending; ordinary
CLI misses continue through the current-byte VU1 interpreter.


## Private EE region ABI and static grouping

External fixed/relative EE wrappers retain their existing C ABI and own the
64-byte-aligned working Context and captured frame for the complete invocation.
Split EE regions use `preserve_nonecc` with a common signature:
`i32(EEContext*, Machine*, RegionFrame*, i32 entry, i128 value 0, i128 value 1,
[up to four typed SSA values])`.
Context and Machine are direct parameters, not reloaded frame captures. The
wrapper uses a non-tail call; internal transfers use matching `musttail` calls
immediately followed by return. Runtime and profiling imports keep normal C
calling conventions, including any required live-value spills. No physical
register assignment is hardcoded.

Split IOP regions now also use `preserve_nonecc`. Their private signature is now
`i32(IopCpu*, IopMachine*, RegionFrame*, i32 entry)`: CPU and Machine pointers
are direct operands rather than frame reloads. Their public native wrapper
keeps the C ABI and explicitly uses a non-tail call so its captured frame
remains alive. Every cross-region transfer has the matching convention and
`musttail`; Runtime callbacks retain C. Small unpartitioned modules keep their
ordinary C entry. This changes neither the public IOP layout nor exact
instruction-prefix credit, retirement, memory callbacks or delay-slot state.
EE region generation is unchanged. See
[the calling-convention measurements](profiling.md)
and [direct-context follow-up](profiling.md).

The 512 budget continues to count semantic atom weights/non-atom blocks; it is
not an unbounded whole-function merge. EE grouping coalesces bounded LLVM SCCs,
then source-backed backwards-edge PC intervals to cover loops obscured by shared
dispatch/recovery edges. Branch/slot atoms remain indivisible. Oversized groups
retain bounded splitting. Original atom metadata appends source PC, and private
function metadata carries intervals; neither changes guest IR wire/container
formats. Decisions use static structure for every input, not retail addresses,
profile rows or game identifiers. Hash traversal does not select group order.
Recognized bounded loop groups now occupy separate regions rather than sharing
cold prefix/suffix packing. Internal-only PHIs remain in SSA; entry/cross-region
PHIs retain frame recovery. Up to four scalar (at most 64 bits) or fixed-vector
(at most 128 bits) cross-region values retain their types in matching musttail
parameters. Backward region liveness controls live-through forwarding; dead
payload edges use zero placeholders. Other values retain the storage fallback.

Eligible cyclic single-entry EE specializations own a local working Context,
allowing ordinary SROA and loop optimization after helper inlining. Region exits
copy back to the retained owner, and musttail forwards that stable owner's address.
Initial admission, shared dispatchers and direct multi-bank accumulator/FP writers
retain the previous representation. No global inline policy, Runtime ABI or
execution-boundary change is introduced. See [bounded SSA regions](ee-ssa-regions.md)
for eligibility, liveness, publication and actual generated-code validation.

Two fixed GPR slots have per-destination register assignments. Selection uses
recognized constant-index GPR1–31 integer accesses, ties by register index.
Unknown memory aliases and volatile/atomic accesses conservatively disable
promotion for that region; the initial region is excluded until entry cloning
has initialized the working Context. Loop Context candidates also skip this cache
because their localized entry owns SSA promotion. A slot is selected only if its static
access count exceeds twice the number of opaque calls: each such call otherwise
requires materialization and reload. This is a conservative cost floor, not a
claim to predict dynamic hotness. At most two full 128-bit values are carried.

Selected loads/stores become local SSA operations with byte-range masks, retaining
upper bits and the lowerer's existing sign-extension behavior. PHIs are created
by LLVM mem2reg. Transfers forward values according to the destination mapping;
values not carried onward are written back. Incoming slots are conservatively
considered potentially dirty. Calls materialize before invocation and reload
on continuation; returns and unknown tail exits materialize, with no reload
inserted between musttail and return. Work-frame/scratch disjointness comes from
the wrapper's separate allocations; unresolved aliases are not asserted away.
No global readonly/invariant/noalias promise is added to the CPU record.
The slot pass derives offsets from the shared C ABI header, not a second numeric
layout definition. FPR/HI/LO/COP2 and guest instruction accounting are unchanged.

`--opt none` skips optional loop/GPR optimization while retaining bounded
partitioning and the internal ABI. An initial unconditional GPR version exceeded
the existing256MiB combined-object cap for the unoptimized SDL fixture. The fix
preserves that cap, and the original SDL full-image regression passes again.
Never mix object units from different compiler/configuration output sets; use
the existing atomic complete-directory publication.

See [profiling](profiling.md) for retained and
rejected measurements. AArch64 compilation is distinct from board execution.


## Compile-time static memory specialization

The existing TLB analysis previously made the mapping tables constant while the
ordinary memory calls still used a generic table-pointer/count helper. LLVM was
free to leave that helper out of line; compilation of a static table did not
promise compilation away of the lookup loop. Current hardware samples confirmed
that loop remained in the actual package.

For optimized EE outputs, lowering builds one constant integer decision tree per
validated stage and privately clones the ordinary C read/write helper chains to
use it. The tree consumes full address-extension, complete-extent and permission
conditions and writes the physical offset only on the same successful match.
Stage selection is still made by the existing static path and checked transition
model. The original packaged tables, generic helper and guest-visible semantics
remain unchanged; no Runtime cache, new host import, guest ABI or container change
is added. Unknown effective addresses still execute comparisons. There is no
assumption that arbitrary incoming GPR values are immutable/constant.

Construction independently checks nonempty disjoint ranges and 32-bit interval
bounds before sorting. If those conditions do not hold, it retains the generic
first-match helper, preserving precedence rather than inventing a new mapping.
The same C helpers retain null/alignment/COP0/backing checks and error ordering;
Runtime still synchronizes MMIO time. This specialization applies to ordinary
read/write lowering in fixed and relative EE domains; unoptimized output and
merge/source-check helper paths stay generic. It does not inline full source
validation per guest instruction or remove any check.

The private LLVM representation grows with the already-bounded stage/range facts,
not runtime history. Constant-input oracle tests compare generated decisions with
the original C lookup on holes, permissions, exact ends, crossing extents, signed
extensions and invalid B64 addresses; the inlined decisions fold completely to
literal returns. They do not prove all addresses in a whole guest program will
become constants. The selected access/MMIO/stage tests and actual AArch64 object
emission pass. See [measured evidence](profiling.md).

## Opening-movie native code follow-up

The optimized EE backend directly emits portable LLVM vectors for packed MMI
arithmetic, saturation, comparisons, shuffles, multiply/accumulate, accumulator
moves and SA operations. Sources are captured before writes, r0 stays zero,
B128 writes and partial scalar writes retain their existing semantics, and
accumulator admission occurs before effects. Remaining instructions keep the
shared semantic helper. LLVM targets both x86-64 and Cortex-A55; AArch64 object
emission and C-seed compilation do not constitute RK3566 execution.

A complete nonoverlapping low 32 MiB mapping can use a fixed-width RAM path.
Full-width address, extent, alignment, permission, current CPU segment eligibility,
backing and required protection-shape checks precede the access. All failed
proofs call the original checked C chain; overlap/partial/custom mappings keep
first-match semantics. Explicit access-coverage capture uses the original helper
path. A validated COP0 bank is checked again after clock/IRQ/syscall returns;
ordinary providers cannot mutate backing bindings or reach CPU Context state.

The same private checked path now covers complete 16 KiB scratchpad mappings and
the positive RAM mirrors at 0x20000000/0x30000000. Each requires a nonoverlapping
static stage, the expected bank/offset/extent and the instruction's permission.
The mirrors additionally require an equivalent complete low-RAM mapping before
rebasing. Scratchpad fallback retains the full original address; missing backing,
invalid privilege, alignment and boundary failures keep checked C behavior.
All fast paths still validate live CPU eligibility and required backing shape.
The separate RAM/mirror bodies cost code size; a shared-body alternative was
measured and rejected for losing the observed speed gain. See profiling below.

Optimized native calls now capture RAM, scratchpad and COP0 bindings plus the
read/write backing-shape predicates once after admission. The private snapshot
occupies 32 bytes on the supported 64-bit targets and lives in the retained frame;
it is not a guest/container structure or a process cache. Fast dynamic accesses
retain full address, width, alignment, extent, permission and live Status checks.
They use the captured pointer/shape instead of repeatedly validating owner/view
links. None mode and explicit access coverage keep their original helper paths;
compile-time-proven accesses retain the existing memory Pass.

Ordinary MemoryView providers cannot change these backing/COP0 bindings or the
reserved/protected-list shape fields. Clock, IRQ and syscall handoffs compare
them before continuing; a changed binding terminates the native chain with its
completed effects/cost retained. Status values remain mutable and are read live
through the validated COP0 pointer. Guest address/segment checks are not cached.
The full generic width/stage fallback stays shared as a cold noinline helper
where a fast path exists, rather than being duplicated into every guest loop.
Coldness is a compiler hint and never bypasses a failed proof or MMIO effect.

Native admission proves Context/control storage disjoint from guest backings.
Scoped alias metadata describes those accesses, without readonly/invariant
Context or noalias pointer attributes. Actual host calls remain observable and
may update architectural state. The quota fast path only handles an under-budget,
nonoverflowing, noninterrupting continuation; the cold helper handles all other
cases with the existing committed cost and publication rules.

Constant-key small region entries use bounded private clones (at most 256 raw IR
instructions/32 blocks,16384 clones and one million added instructions). They
are importable helpers rather than separate exported ThinLTO roots. Unknown or
large entries keep the shared dispatcher and musttail/frame ownership. Normal
region weight remains 512; proven EE loop components/intervals can retain up to
2048 weight to reduce loop transfers. Every guest CFG block still admits its
source, and all quota/access checks remain. Legal root pairs are sorted by
(PC,stage) and checked with binary membership, including relative entries.
The guest ABI and container format are unchanged.

See [profiling](profiling.md) for OFF measurements, output checks, compilation
cost and the still-unmet Play! performance target.

A private EE semantic Pass recognizes one complete, position-independent
38-instruction byte-reservoir refill idiom from owned instruction/operand/cost
metadata. It requires every word and decoded operand, rather than a game ID,
PC, symbol, region number or a partial loop signature. It retains the original
CFG for all declines, internal entries and precise continuations. None mode,
explicit access coverage and relocatable images retain literal lowering.

Fusion requires a nonoverlapping mapping stage with complete readable/writable
low RAM and executable coverage of the whole idiom. The runtime helper checks
live low-RAM privilege, the complete aligned object, the actual bounded read
footprint and disjoint object/input/source storage. A sign-extended end value
above low RAM (including LW -1) is only compared with the input pointer; it is
not dereferenced or mistaken for a required allocation extent. Such linear
inputs still prove every byte read; actual wrapping rings prove their bounds. Dirty/manual/unbound source mode compares ALL152
source bytes on every admission; a pristine execution-owner source certificate
can avoid that comparison. Writes cannot change any byte of this idiom, and no
validity survives an actual device/IRQ callback. A malformed or unproved case
falls back before producing effects.

The helper computes the same scalar GPR clobbers (preserving upper 64 lanes),
ring wrap, reservoir bits and total. Its descriptor keeps eight original
branch/slot block costs derived from the original cost keys. Each logical block
uses the normal quota/interrupt rule. When the complete bounded refill cost is
strictly below the next boundary and no eligible IRQ exists, its observer-free
steps can share one cost update and final state publication. Near-boundary work
retains the original block-by-block continuation path. A real observer publishes the exact block
state and exits to its original continuation; cancellation publishes that same
prefix once and terminates. Final JR still uses the ordinary full-width indirect
target checks. It neither skips active parsing nor invents virtual idle time.

The 30-word immutable descriptor and fixed local work state allocate no guest or
host heap storage. The quiet/events quota choice is an internal function pointer,
so a quiet snippet does not acquire an unnecessary Runtime IRQ import. No public
ABI, container, worker, media timing or audio path changes. Performance/output
acceptance and the remaining Play! gap are recorded in [profiling](profiling.md).

Native ADDI now uses LLVM `sadd.with.overflow.i32` directly, sign-extending the
successful low word while preserving the upper 64 GPR lane. Overflow exits before
that instruction's effects/cost, retaining earlier branch/slot prefixes and
r0 trap behavior. This removes an opaque generic integer helper from SDK copy
loops; no PC/game recognizer, ABI/container or quota/source/access change is
involved. The measured OFF gain and exact-output acceptance are in
[profiling](profiling.md).

For phase diagnosis, repeatable `--profiling-point <hex-PC>` chooses source
block arrivals instead of every-region timing. Its optimization-visible source
markers become instantaneous kind 11 calls in the final Pass. It is distinct
from the default purely post-optimization region instrumentation, and may
influence optimizer decisions. See
[source-arrival evidence](profiling.md).
## Scalar integer semantic specialization

The subsequent `--profiling --profiling-helpers` mode instruments selected
surviving package helper definitions only, after serial/ThinLTO optimization.
It leaves default region/import and selected guest-source modes separate and
rejects combinations with source points or access coverage. Kind54 pairs actual
helper entries/exits; refill kind 55 is an instantaneous actual-return-value
point using existing hooks. Inlined copies have no forced boundary. Plain
packages receive no probes. See [helper subdivision and raw counts](profiling.md).

`EeIntegerPass` runs before AOT/Stub separation and region partitioning in both
the serial LLVM-view and product ThinLTO pipelines. For scalar multiply,
multiply-accumulate, divide, HI/LO moves and PLZCW, it specializes the existing
C semantic body using the already validated constant opcode/register/immediate
operands. It prunes the dispatch, reduces the private arithmetic body and
explicitly inlines it into native EE code. This exposes ordinary LLVM arithmetic
and Context accesses to later optimization without a per-operation generic
decoder call. No new arithmetic model, Runtime import, guest cost or ABI is
introduced. `--opt none` retains the generic form.

The Pass retains each original instruction's atom on expanded instructions,
including failure paths; region partitioning cannot split the instruction's
architectural commit. Materialization guards, signed/unsigned behavior, HI/LO
banks, divide edge cases, r0 and upper 64 preservation follow the existing C
semantics. Manual inlining invalidates function analyses before subsequent CFG
reduction. C helper identities are internal implementation details, not new
alias/invariance promises about Context.

Play!73cbd1ae `MA_MIPSIV_Templates.cpp::Template_Mult32` and
`ee/MA_EE.cpp::MULT1`, and PCSX2 3c8df07e
`x86/ix86-32/iR5900MultDiv.cpp`, independently emit direct scalar arithmetic and
HI/LO writeback. This Pass follows that code-generation principle using the
project's own semantic source, without copying GPL implementation code.

For the tested game,612 source helper calls in 249 constant operand forms are
expanded. Final generated EE static call sites change from 1089
`reemotion_integer_effect` plus 61 `reemotion_mmi_effect` to 164 integer-effect
calls for other operations. Static sites include cloned region entries; these
numbers are neither dynamic executions nor instruction counts or CPU shares.
LLVM IR is an intermediate representation; final host instructions are x86-64
or AArch64 machine code. Fewer IR instructions alone do not prove speed.

The retained OFF comparison improves median first 6s owner CPU by 2.75%, with all
full image/PCM comparisons exact. See
[profiling evidence](profiling.md).
Serial AOT, ThinLTO on both targets, existing scalar interpreter comparisons,
and AArch64 object emission pass. This increment does not rewrite the IOP
instruction dispatcher or complete the faster-than-Play goal.
# IOP constant-instruction expansion

The generated IOP entry matches the shared C seed's `strictfp` attribute, as
the EE entry already does. This is needed even for integer instructions: LLVM
otherwise rejects inlining the C helper into the generated function because
the attributes conflict. Seed normalization removes O0's implicit `noinline`
from the two IOP execution layers and relocation helper. The execution layers
are `alwaysinline` so ThinLTO can expose the known instruction word and fold
the generic decoder; an ordinary hint alone leaves the large decoder out of
line. This changes offline compilation, not the interpreter implementation.

The C semantics retain budget, exception, load-delay and checked callback handling.
The subsequent [IOP CFG/quota increment](iop-offline.md#continuous-native-cfg-and-compile-time-cycle-costs)
validates entry invariants once, directly links normal native control flow and
uses mandatory `IopQuotaPass` to compute constant instruction-cycle charges.
Potential source writes and MMIO still return to the owner.
No `noalias`, `readonly` or invariant promise is added. Old native-retirement
accounting described execution through the compiled entry, and did not prove
that instruction decoding had already disappeared. The controlled homebrew's
new package has no direct call/jump references to either generic execute entry.
See [profiling](profiling.md) for measured
benefit, compile cost and the remaining efficiency gap.

## EE machine-code quality experiments

The code-quality audit records production AVX2 and
Cortex-A55 assembly, controlled LLVM pipeline experiments, complete-context
equivalence and code-size limits. It prioritizes lane-aware loop/entry-local
state, packed multiply-add idioms and bounded regions. Inlining remains LLVM's
decision and is the last optimization priority. The follow-up rejects blind
i128/vector/half-split SSA promotion: ordinary calls cause register shuffles or
stack spills, and all three promoted variants regress the controlled kernels.
Its experimental pipelines are not product changes or retail speedup evidence.
The typed parameter study additionally compares
Context-mediated transfers with i32/i64/vector payloads before optimization.
It motivates a bounded, type-aware value bank with explicit observation facts
and call-pressure costing, without changing the current private ABI yet.
The internal call/SSA research separates ordinary private
calls from cyclic musttail transfers, tests multi-value returns and bounded
stack behavior, and compares owner-local Context promotion with explicit PHIs.
It refines the next Pass toward bounded SSA islands without a global tailcc switch.
