# AOT Runtime import and calling ABI

> Active HLE design. [Strategy and implementation boundary](hle-bios.md) take precedence over historical prototype wording below. Syscall parameter transport, eager typed binding, KExit, serial devices, and the retained-stack thread/semaphore profile are implemented; broader kernel and devices remain pending. Context-free MMIO keeps its existing contract.

Revision: stateful services 1.0 draft plus implemented syscall export 2.0 / signature 8 and native signatures 17/26; container 3.29 imports, relocations, native mapping, and typed binding implemented.

Container 3.29 adds relative EE catalogue entries with signature 26:
`u32 (Machine*, EeContext*, const EeBinding*)`. The immutable 16-byte binding
contains four u32s: guest base, source extent, entry offset and mapping stage.
It belongs to the retained execution-owner call frame. Fixed startup entries
keep signature 17; CPU/Machine/MemoryView layouts and Runtime imports stay the
same. The loader validates the catalogue kind and Runtime validates actual
source before invoking its separately typed native pointer. Old packages are
rejected and must be rebuilt. See [EE capture and binding](ee-code-capture.md).

## Execution model

**An AOT program calls Runtime functions through ordinary host calls. The loader resolves their symbol addresses when loading the custom host ELF.** This is the selected interaction model, analogous to calling dynamically bound functions from a shared object.

The offline compiler emits Runtime symbol references in its host objects.
ReEmotion's linker resolves cross-object/internal relocations and emits custom
thunks, binding slots and versioned import records. The loader maps the package,
applies local GOT base fixups, validates the typed export registry and fills
slots before execution. Native code calls the resolved function address without
a mandatory central bridge dispatcher.

The term bridge describes state preparation, the host call and result/recovery handling around it. A syscall dispatcher may still be one exported Runtime function when the guest service selector is dynamic. It is one import among others, not the only form of Runtime entry.

```text
Offline AOT:
  guest operation -> host instructions + Runtime symbol calls -> PIC objects
                  -> own linker -> container3.29 with thunks/slots/imports

Load:
  map host ELF -> apply local GOT base fixups -> bind Runtime slots
              -> validate entry/dependencies -> enable execution

Execute SYSCALL (implemented closed HLE profile):
  explicit scalar arguments or generic published state -> bound Runtime call
  -> optional internal fiber suspension/resumption
  -> process final completion/control result -> reload or explicit dispatch exit

Execute ordinary MMIO (debug serial implemented, broader devices pending):
  call bound provider with explicit memory parameters -> synchronous status
  -> continue locally on success; publish precise context and exit on failure
```

The loader resolves the host package entry, as in a loader/interface compatibility model. AOT runs native code and calls Runtime exports for BIOS/kernel, MMIO, synchronization and resource services. Common stateful entry maintenance handles the accounting and events required by that service. The quota Pass inserts weighted original-instruction charges at committed control/region boundaries. Only exhaustion calls Runtime pacing; pacing does not switch EE threads. No timer/signal preemption is implemented. Pure numerical helpers have no hidden event effects. The save/call/reload protocol applies to exports that observe or modify CPU state. Ordinary MMIO passes explicit memory parameters and does not publish/reload CPU context, access it indirectly, run guest callbacks or schedule a guest thread; a required CPU interaction uses a separate explicit handoff. Device effects and the completion protocol remain in force; see [Runtime entry maintenance](aot-runtime-abi.md).

Runtime supplies its own implementations of PS2 BIOS/kernel functionality. The [service catalogue](runtime-services.md) owns those responsibilities and [guest argument conventions](runtime-services.md#guest-arguments-and-return-conventions). The [context bridge](aot-runtime-abi.md) owns save/call/load and completion/dispatch. The [PS2 IR specification](ps2-ir.md) owns instruction semantics and observable equivalence.

IOP uses a separate [native execution and RPC contract](iop-offline.md), with
CPU layout 1/192 and Machine layout 1/64. These records are not EE contexts or
new EE Runtime imports. The EE signature/context IDs below retain their meanings.

This revision specifies a concrete first ABI draft for imported calls, return codes and shared service records. The complete 832-byte C context template and transitional package writer are implemented; native package loading and the separate signature 8 syscall transport are implemented. General pending services and guest callbacks remain drafts; supported synchronous thread services use retained fibers. The draft must be versioned consistently by both compiler and Runtime. The initial host is Linux x86_64 using System V AMD64 ABI, LP64 and the AVX2 host profile. An AArch64 package will use its own host calling/relocation profile while keeping service semantics.

## Export and import contracts

Each exposed Runtime function has a stable C-linkage name and a shared declared signature. MMIO and draft stateful v1 exports use the `_v1` suffix and record version `0x00010000` (major 1, minor 0). The implemented syscall transport uses `_v2`/export ABI0x00020000 while retaining reply layout 1. An incompatible signature or layout requires a new major contract/export; exact v1 record sizes and reserved fields are validated. All linked components use the same declarations and context/request/reply layouts. Runtime may use C++ internally; exported calls do not expose STL objects, references to compiler-private state or C++ exceptions.

| Contract item | Required information |
| --- | --- |
| Symbol | Export name, provider and ABI version; distinct from guest PC, syscall selector and IR opcode |
| Host signature | Argument count/order/types and return type under the package's calling profile |
| State layout | Required context/request/reply layout IDs, sizes, alignment and fixed-width fields |
| Semantics | Guest argument/result mapping, writable state, effects and capabilities |
| Completion | Allowed progress/action results and ownership of instruction retirement |
| Binding | Required/optional import policy, provider lifetime and relocation/import-slot metadata |

The service catalogue is broader than the external import set. Device internals, scheduler coordination and kernel implementation helpers need not be separately exported. Only functions actually referenced by generated code require imports in that package. Pure numerical helpers can also be exported with explicit value/input/output signatures; they do not automatically observe the full guest context.

### Draft stateful export signatures and reply record

The initial function signatures return a B32 Action code, with results/progress in caller-provided records or the declared guest context. MachineState and EeContext are Runtime-owned objects. EeContext uses the selected [layout ID1, 832-byte record](ee-context.md); its pointee layout is a separate declared dependency: the loader must verify the package's exact context layout ID before native code accesses fields. MachineState remains opaque to AOT. Runtime validates/pins the origin context, and the caller cannot pass an arbitrary process pointer as a guest context.

The shared contract uses fixed-width fields and 8-byte host pointers. `ServiceReply` is 64 bytes with 16-byte alignment. Exports use C linkage and return a u32 Action; no host exception may cross the call boundary. The export/signature mapping appears in the import signature table below.

| Code family | Numeric values |
| --- | --- |
| Action | 0 Resume; 1 Dispatch; 2 GuestFault; 3 Unsupported; 4 HostFailure |
| Progress | 0 NotStarted; 1 Completed; 2 Pending |
| Payload | 0 None; 1 RawBits |

| Reply offset | Field | Contract |
| --- | --- | --- |
| 0 / 4 | struct_bytes / abi_version | u32, exactly 64 / 0x00010000 for this revision |
| 8 / 12 | progress / payload | u32 codes from the table above; unknown codes fail ABI validation |
| 16 / 24 | result_lo / result_hi | Raw B128 result as two u64 halves; unused bits zero; None requires both zero |
| 32 | operation_token | u64 persistent operation identity; Pending requires nonzero |
| 40 | wait_ticks | u64 newly elapsed wait ticks already accounted by Runtime; caller must not charge these again |
| 48 | flags | u32: bit 0 ContextWritten, bit 1 MappingChanged, bit 2 CodeChanged, bit 3 EventDue; all other bits zero |
| 52 | detail_code | u32 service diagnostic/host capability detail; guest error results use their guest ABI locations |
| 56 | reserved | u64, zero |

The caller initializes the reply before calling; Runtime writes defined output on every return. SetupThread/syscall adapters publish their guest result in the declared context fields and use Payload.None. Memory read uses Payload.RawBits for the requested raw value; the executor applies guest extension/merge rules. The initial policy reloads state on valid Resume and dispatches conservatively for MappingChanged, CodeChanged or EventDue. ContextWritten alone permits Resume after reload when the origin is unchanged. EventDue means an eligible event still requires delivery/dispatch; it is cleared when internal handler delivery has completed. An already handled event or a masked pending source alone does not force Dispatch. MappingChanged/CodeChanged remain conservative returned-dispatch flags in v1.

The Action in EAX and Progress in reply are independent. NotStarted has no accepted operation token/result. Completed may carry a completed effect identity; Pending owns captured work and cannot Resume. Host errors after a completed effect retain Completed progress. Unknown codes, invalid reserved fields or contradictory progress/action combinations are host ABI failures, never guest success.

### Initial memory-read request

This record transports memory parameters rather than obtaining them from a syscall's GPR convention. It is a candidate v1 record for the full-access read path; byte-merge, device-suboperation and other access extensions require a declared capability and a separately specified record/export.

`MemoryReadRequest` is 64 bytes with 16-byte alignment. The memory-read export takes this request as a read-only pointer and writes a `ServiceReply`.

| Request offset | Field | Contract |
| --- | --- | --- |
| 0 / 4 | struct_bytes / abi_version | u32, exactly 64 / 0x00010000 |
| 8 | unit | u32, 1 for EE; other domains require their own capability |
| 12 | access | u32, 0 data read or 1 instruction fetch |
| 16 | width_bytes | u32, 1, 2, 4, 8 or 16 for supported data accesses; 4 for EE fetch |
| 20 | reserved 0 | u32, zero |
| 24 / 28 | guest_pc / source_word | u32 source position and original instruction encoding |
| 32 / 40 | context_id / context_generation | u64 origin identity and lifecycle generation |
| 48 | guest_address | u64 adapted transfer address |
| 56 | original_address | u64 original effective address, retained for fault metadata |

Data width is 1, 2, 4, 8 or 16 bytes subject to the source instruction/device capability; instruction fetch is 4 bytes for EE. Validate version/size, origin identity/generation, source position, access shape and all reserved fields before any effect. Both the original effective address and the adapted transfer address remain B64. For ordinary full loads they are equal; for EE LQ the transfer address clears the original address's low four bits. Validate this relationship under the source-instruction contract, and retain the original address for precise fault metadata. Delay/control information comes from the pinned origin context. The request cannot redirect an exception/result to another context.

These are in-process LP64 records whose size, alignment and offsets must match the declared contract. Do not serialize their host object representation into the ELF: disk IR/import metadata uses explicit encoding, and provider addresses are always bound at load time. Complete CPU/FPU/VU context definitions remain separate layout dependencies; a core-only mock context cannot claim complete machine-state handoff.

The implemented HLE profile uses scalar dedicated exports when the syscall Pass
proves code20=0 and the service selector. Unknown selectors retain signature 8.
Restricted guest-installed scalar hooks take precedence in the common service
core for both transports; specialization never bypasses their live table. See
[kernel helpers](#guest-installed-scalar-kernel-helpers) for the execution limits.

Dedicated exports take explicit low 32 guest parameters and scalar origin identity; they never decode arguments from a CPU pointer. The generic export remains the CPU-observing adapter for unproved calls. See [direct HLE services](#direct-hle-service-specialization) for the implemented parameter/result contract.

### Shared record layout IDs

Container descriptors use layout 0 for an absent record/context, layout 1 for ServiceReply v1 in the reply namespace and EeContext v1 in the context namespace, and layout 2 for MemoryReadRequest v1 in the request namespace. Namespace and signature are part of validation; equal numbers in different namespaces do not make records interchangeable. ExecutionExit layout 1 belongs to the separate native-entry-exit namespace and is defined in [host ELF](host-elf.md#native-entry-and-explicit-exit-contract).

### Initial import signature IDs

The package/provider contract descriptors use these draft IDs in addition to the exported name/version. They identify semantics and pointee record contracts, not just the number of host pointers.

| ID | Signature family | Initial export names |
| --- | --- | --- |
| 1 | EE stateful v1: MachineState*, EeContext*, ServiceReply* -> u32 Action | `reemotion_ee_setup_thread_v1`, `reemotion_ee_syscall_v1` |
| 2 | Memory-read v1: MachineState*, const MemoryReadRequest*, ServiceReply* -> u32 Action | `reemotion_memory_read_v1` |

Current container 3.29 uses the following contracts. Fixed EE entries use
signature 17, including modules without SYSCALL; captured relative entries use
signature 26 with their borrowed binding. Retired entry IDs4/7 and
clock draft ID16 have no execution compatibility path; signature 8 remains the
existing stateful syscall export.

| ID | Signature family | Name / role |
| --- | --- | --- |
| 5 | MemoryViewV1*, u64 physical, u32 width, B128* output -> u32 status | `reemotion_mmio_read_v1` |
| 6 | MemoryViewV1*, u64 physical, u32 width, u64 bits_lo, u64 bits_hi -> u32 status | `reemotion_mmio_write_v1` |
| 8 | ReEmotionHleMachine*, EeContextV1*, u32 code20, ServiceReplyV1* -> u32 Action | `reemotion_ee_syscall_v2` |
| 9 | micro*, data*, VuStateV7*, pair_limit:u64, VuReplyV1* -> u32 | Package-local VU block; not an import |
| 10 | MemoryViewV1*, micro_pc:u32, VuReplyV1* -> u32 | `reemotion_vu0_start_v1` |
| 11 | MemoryViewV1*, register:u32, interlock:u32, u32* -> u32 | `reemotion_vu0_control_read_v1` |
| 12 | MemoryViewV1*, register:u32, interlock:u32, value:u32 -> u32 | `reemotion_vu0_control_write_v1` |
| 13 | MemoryViewV1*, VF:u32, interlock:u32, B128* -> u32 | `reemotion_vu0_vector_read_v1` |
| 14 | MemoryViewV1*, VF:u32, interlock:u32, low:u64, high:u64 -> u32 | `reemotion_vu0_vector_write_v1` |
| 15 | MemoryViewV1*, opcode:u32, destination:u32, source:u32, target:u32, mask:u32 -> u32 | `reemotion_vu0_macro_v1` |
| 17 | MachineV1*, EeContextV1* -> u32 exit_reason | Fixed EE native entry |
| 18 | MachineV1* -> u32 status | `reemotion_ee_clock_v2`; exhausted quota only |
| 23 | MachineV1*, EeContextV1* -> u32 status | `reemotion_ee_interrupt_v1`; explicit post-commit CPU delivery |
| 26 | MachineV1*, EeContextV1*, const EeBindingV1* -> u32 exit_reason | Relative EE native entry; not a Runtime import |

Signature 23 uses ABI0x10000, provider contract0x4545494e54000002,
MemoryView layout 3 and context layout 1, input 64/output832. HleExports binds this
typed member only when imported. It requires the current shared context and
stable identity; Runtime preserves its architectural continuation and registers,
retaining service sequencing and refreshed access bindings. A nonzero status is
terminal after the accepted cost; no service/DMA/handler effect is retried.
The [interrupt profile](exceptions-and-callbacks.md#implemented-synchronous-interrupt-profile)
owns eligibility, arguments, return gates and scheduling restrictions.

### Shared Machine layout 5

The public C declaration is `include/reemotion/runtime/machine_abi.h`. Machine
is 80 bytes/alignment 16, using ten 8-byte fields on supported little-endian LP64
targets. Runtime owns the record and its pointed-to objects across native and
IR execution; pointers are process-local and never serialized in the container.

| Offset | Field | Contract |
| --- | --- | --- |
| 0 | `memory` pointer | MemoryView layout 3/64 bytes; backing outlives execution |
| 8 | `hle` opaque pointer | Explicit syscall owner; required when invoked |
| 16 | `ee_cost_fp8` u64 | Cumulative accepted estimated cost |
| 24 | `ee_next_boundary_fp8` u64 | Nonzero next time boundary, in the same units |
| 32 | `clock_service` opaque pointer | Provider-owned clock binding |
| 40 | `reserved` u64 | Must be zero |
| 48 | `cop0` pointer | Optional Runtime-owned COP0 bank layout 2/832 bytes |
| 56 | `ee_interrupt_pending` u64 | Device-owned controller-masked INTC/DMAC lines, bits 10/11 only |
| 64 | `code` pointer | Execution-owner EE source tracking state; borrowed through retained frames |
| 72 | `reserved2` u64 | Must be zero |

Eight cost units represent one estimated EE tick. Only the execution owner
updates the counters. Native entry loads memory/HLE pointers from this record;
MMIO/VU still receive only MemoryView, while signature 8 still receives the
explicit HLE pointer and shared CPU context. The 832-byte EE layout is unchanged.

The execution owner lends only the pending scalar to device synchronization,
alongside accepted cost and the next boundary. Device reads, writes and clock
advancement refresh it from controller state, without reading CPU state. Clearing
a controller cause/mask clears its line; CPU IE/EIE or IM changes do not erase
it. The C event quota helper combines this hint with COP0 eligibility at normal
committed boundaries. A previously masked pending event can therefore invoke
signature 23 below the next time boundary, without calling signature 18 or
recharging earlier work. Failure prefixes and unfinished delay tuples never do.

`reemotion_stub_consume_v1(machine*, block_cost:u64) -> u32` is an ordinary
`extern inline` C helper, without always_inline. Its caller supplies a live,
initialized Machine throughout execution; quota sites do not repeat null,
reserved-zero or boundary-initialization checks. Addition overflow returns 4
HostFailure and leaves cost unchanged. After accepting cost, a value below the boundary returns 0 without
calling Runtime. At or beyond the boundary it calls signature 18. Success must
advance the boundary strictly beyond accepted cost and preserve overshoot.
Nonzero/unknown status or a non-advancing successful provider returns 4, without
rolling back cost. The caller must terminate rather than retrying accepted work.

Signature 18 uses export ABI0x00020000, provider contract0x4545434c4b000005,
input_bytes64/output_bytes0 and view/context requirements 0/0; its signature
requires Machine layout 5. It must not modify memory/HLE identity, observe EE
registers, invoke CPU callbacks or retain caller pointers. Production binds a
Runtime-owned EeClock using eight cost units per tick. Lowering records committed original guest work; the mandatory quota Pass emits
weighted region and prefix costs. Both raw-instruction and independent IR
interpretation use the same Machine and policy. Exhaustion
paces absolute refresh deadlines and resumes the native chain. Optional event
callbacks select earlier Timer/VBlank boundaries. Explicit signature 23 owns the
restricted guest interrupt invocation; VU time conversion remains absent.
See [EE timing](ee-clock.md).

Signature ID3 is reserved for the public native-entry signature defined in [host ELF](host-elf.md#native-entry-and-explicit-exit-contract); it is not a Runtime import signature. A registered provider descriptor declares its signature ID, ABI revision, context layout requirement, record sizes and supported service capability. The package declares the same requirements for its imports. The loader compares them during binding; it does not derive types from ELF STT_FUNC or cast an arbitrary same-name function into a compatible import. New incompatible signatures receive new IDs and major export contracts. Additional stateful exports are added from the service catalogue with explicit definitions.

### Implemented syscall parameter transport

The shared declaration is `include/reemotion/runtime/hle_abi.h`. Signature 8 uses C linkage, export ABI0x00020000, EE context layout 1, reply layout 1 and provider contract0x484c455359530002. The opaque HLE machine has an explicit lifetime independent of the memory view. The loader eagerly binds an explicitly supplied `HleSyscall` function pointer. A missing provider is a binding error before entry; MemoryViewV1 cannot be cast to this machine.

```text
reemotion_ee_syscall_v2(hle_machine*, shared_context*, code20:u32, reply*) -> u32 action
```

The four host arguments transport Runtime identity, guest state, the instruction's code20 and completion output. Guest syscall arguments remain in their declared register/memory locations. The selector is raw low 32 of r3/v1; adapters interpret signed/negative selectors without destroying those bits. Per-service contracts determine widths, extension and pointer validation. Guest service return values are written to the declared context/buffers, independently of host EAX. This export requires Payload.None and zero result_lo/result_hi. The 64-byte reply is stack-local/alignment 16 and cannot be retained; persistent work lives in Runtime-owned storage.

For the current KExit fixture:

```text
guest: r3.low32 = 4; r4.low32 = exit_code; syscall code20 = 0
AOT:   publish local context
       action = reemotion_ee_syscall_v2(hle_machine, shared_context, 0, &reply)
       reload shared context; validate and retire completion once
KExit provider: record exit_code; reply.progress = Completed; action = Terminated(5)
AOT:   publish completed state; return5 to the execution caller
```

On System V AMD64, RDI holds machine, RSI shared context, EDX code20, RCX reply, and EAX the returned action. LLVM generates this host calling sequence from the shared C declaration. The guest's r3/r4 are fields in context; they are not those host argument registers. KExit termination affects the guest execution instance, not the embedding host process. The serial Runtime implements KExit and returns the recorded guest status after instance cleanup.

Terminated returns through the native epilogue to loader/host-owned execution code so it can unload the mmap package and release resources. The provider must leave code mappings alive until this return completes. The execution owner records the guest status and prevents future entry, drains/disposes any live worker/callback/fiber references, then releases mappings and instance storage. See [termination and unloading](host-elf.md#termination-and-unloading). Termination is a lifecycle outcome; no guest instruction resumes afterwards.

The caller materializes the exact syscall PC/captured delay tuple, increments service_sequence and publishes the complete shared context before calling. It reloads afterwards; the invocation-local context never escapes. Completed retires once to PC+4 or the captured branch successor when origin identity/control is unchanged. Changed control prevents stale continuation and preserves the Runtime-selected position. Completed+Resume continues only with compatible identity/control and no EventDue; otherwise a nominal Resume becomes Dispatch. Completed+Terminated returns 5 from native signature 17. NotStarted has no effects and cannot Resume/Terminate or supply flags/token/wait_ticks. Pending requires Dispatch and a nonzero persistent token; entry rejects outstanding pending_operation as Unsupported until pending recovery is implemented. MappingChanged/CodeChanged, invalid headers/reserved fields, unknown actions/progress or unsupported payloads become HostFailure without normal retirement. Cost publication, wait charging, fibers and general callback/exception recovery remain pending.

Tests generate, link, bind and execute synthetic packages in none/ssa/O2/O3 against explicit mock providers. They validate shared-context identity, selector/code20 separation, register result reload, delay capture, terminal return and non-replay. They do not establish broader kernel services. Separate serial Runtime tests execute the fresh fixture with real KExit/MMIO providers through cleanup. Signatures1–3 and their broader stateful memory/fiber contracts below remain drafts.

## Loader symbol resolution

The host package retains the imported names and relocation/call-binding information; it contains no absolute Runtime function address from the compiler's process. ELF symbols and RELA records are offline object inputs and inspection data. Runtime resolution consumes the custom manifest/import records, not a standard ELF dynamic symbol/relocation table. The selected segment, metadata and relocation subset is defined in the [host ELF contract](host-elf.md).

The loader performs these tasks before entering native code:

1. Validate host ISA/calling profile, package version and required context/service/helper contracts.
2. Map the host load segments and retain the package's load base and extents.
3. Enumerate Runtime imports, resolve each name/version against the declared Runtime provider and check its registered signature/layout contract. ELF symbol names alone do not encode a C function's full type.
4. Validate and apply declared local GOT base fixups, then fill checked import slots. The linker has already checked/applied PC-relative relocations; the loader does not redo them or rewrite native instructions.
5. Report a missing/incompatible required export as a load/binding error. An optional export needs an explicit capability/fallback path; it cannot silently become a null call or successful stub.
6. Finish mapping protections and publish valid native entries. Keep providers alive for as long as bound entries can execute.

The initial policy is eager binding at load time. Implementing lazy resolution is unnecessary for the first prototype. Runtime uses an explicit typed export registry containing names, addresses and versioned contracts; symbol resolution belongs to our loader. The Runtime does not assume a pre-existing host symbol address inside the guest instruction data.

container 3.29 uses ReEmotion-defined import descriptors and page-isolated binding slots, discovered through PT_NOTE and its manifest. It has no PT_DYNAMIC, dynsym, system-loader dependency or ELF dynamic relocations. Our linker resolves cross-object and PC-relative relocations offline, generating jump thunks for PLT32 and slots for GOT references. The loader resolves Runtime imports from the explicit export registry, applies declared local GOT base fixups, and seals binding pages. See the exact [container 3.29 wire contract](host-elf.md).

The shared C memory declarations are in `include/reemotion/runtime/memory_abi.h`; their version/signature/layout inventory is in `runtime/imports.hpp`. Signature 4 is the transitional two-pointer native entry,5 is context-free MMIO read, and 6 is context-free MMIO write. Signature 7 is the explicit HLE-machine native entry and 8 is syscall exportv 2; their shared declarations are in `hle_abi.h`. Memory-view layout 1 belongs to its own namespace and identifies the 32-byte v0 view; context layout 0 means no CPU context is passed. MMIO exports return the transitional pre-effect status, not a ServiceReply Action; syscallv 2 uses the reply/action protocol above. The linker emits requirements; the implemented loader validates them and binds explicitly supplied typed providers before exposing an entry. Write explicitly passes low/high u64 halves, retaining the existing x86_64 signature 6 machine-level calling sequence; the shared template requires no by-value B128 ABI conversion. IDs1..3 retain their previous meanings.

## x86_64 calling convention

Each imported call obeys the exact declared System V signature. The three-pointer draft examples are:

| Function | RDI | RSI | RDX | Host return |
| --- | --- | --- | --- | --- |
| SetupThread export | MachineState pointer | Origin EeContext pointer | ServiceReply pointer | EAX: control action |
| Memory-read export | MachineState pointer | MemoryReadRequest pointer | MemoryReadReply pointer | EAX: control action |
| Draft syscallv 1 export | MachineState pointer | Origin EeContext pointer | ServiceReply pointer | EAX: control action |

Implemented syscallv 2 instead uses RDI=HLE machine, RSI=shared context, EDX=code20, RCX=reply and EAX=action. Further integer/pointer arguments use R8, R9 and then ABI-defined stack placement. The initial stateful examples avoid variadic calls, aggregate-by-value arguments, hidden structure returns and by-value B128 guest state. A different helper signature must have its own ABI declaration; a floating/raw value cannot be placed in a register merely because another export uses that register.

The argument-register locations, preservation and stack rules follow the [System V AMD64 psABI](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/low-level-sys-info.tex). ReEmotion's pointer signatures, symbol versioning and state materialization are project design decisions.

### Registers and state ownership

| Host resource | AOT responsibility |
| --- | --- |
| RAX, RCX, RDX, RSI, RDI, R8..R11 | Treat as caller-clobbered across imported calls; preserve any live compiler values before the call |
| XMM0..XMM15 | Treat as caller-clobbered; materialize/spill required values before the call |
| RBX, RBP, R12..R15 | Imported callees preserve them; an AOT entry that changes them must restore its own host caller's original values on exit |
| RSP | Keep a valid per-fiber host frame; preserve its stack across suspension, restore the caller's frame on actual exit |
| RFLAGS | Do not retain a guest branch decision only in host condition flags across a call; direction flag is clear at host-call boundaries |
| MXCSR/x87 environment | Preserve ABI-required control state; restore the agreed host environment before Runtime calls and AOT exit if guest lowering changed it |

A preserved host register holding a cached guest value can still become semantically stale if Runtime updates the corresponding context field. Register preservation is not permission to reuse that old guest value. Consume the control action first, then reload the required Runtime-updated state when Resume is valid.

Full context materialization is the correctness baseline for CPU-state-observing service calls. Ordinary MMIO is exempt: its device-access signature must not accept or indirectly access EeContext. The offline context-free prototypes are described separately in the [LLVM backend](llvm-aot-backend.md#fixed-memory-c-helpers-and-transitional-mmio-providers); their container 3.29 signatures 5/6 are documented, while broader device/kernel providers remain unimplemented; debug serial and KExit are implemented; MMIO and syscallv 2 slots have explicit native loader binding. The implemented [direct HLE contracts](#direct-hle-service-specialization) avoid full publication/reload at proved service calls through explicit scalar parameters and restricted replies. Unknown services retain the generic baseline. A pure helper with explicit inputs has a different observation contract; normal host ABI liveness preservation is sufficient when it has no hidden guest-state effects.

Guest arithmetic may use the selected [approximate floating-point profile](ps2-ir.md#approximate-floating-point-execution). This changes numerical validation, not host ABI preservation: save/reload the actual computed bits and restore the agreed host FP control environment at imported-call boundaries.

### Host stack and guest stack

Immediately before the pointer-only call, host RSP is a multiple of 16. At callee entry, RSP+8 is a multiple of 16 because the call pushed its return address. Allocate request/reply and spill storage within an explicit host frame; do not retain live call-crossing data in the red zone. Align any B128 storage to its declared 16-byte requirement. Backend frame calculations must account for every push, allocation and nested call.

Guest r29/sp remains a guest value pointing into guest memory. It never becomes host RSP when invoking a Runtime export. A guest function's link/return state remains guest state; a native call's return address belongs to the generated host frame. Runtime cannot retain request/reply pointers into that frame after AOT exits. Pending operations capture their persistent data in Runtime-owned storage.

### EE fiber suspension

The selected host execution strategy retains an independent host stack for each EE guest thread and uses a lightweight assembly context switch on one host execution thread. Runtime owns the guest scheduler; a separate scheduler stack selects and activates fibers. A normal wait/thread switch suspends the live imported call. Resumption continues that same call and then returns to its original AOT caller, without replaying the service or resolving a new AOT entry for every thread switch. Ordinary service calls that do not switch threads return directly. The [bridge](aot-runtime-abi.md) owns the detailed fiber lifecycle contract.

The internal switch obeys System V AMD64 function-call rules: preserve RBX, RBP, R12-R15, host stack/continuation and the agreed floating-point control environment. Caller-clobbered GPR/SIMD values remain the caller's responsibility; this is not a full arbitrary-instruction register snapshot. Guest state still uses save/call/reload. Signal masks and host TLS remain properties of the shared host execution thread; Runtime updates the current guest identity explicitly. No periodic or signal-driven switch is introduced.

A suspended frame is live, not abandoned. Request/reply/spill storage in it remains allocated until return or explicit frame disposal, but persistent accepted-operation state belongs to Runtime and identifies its origin independently of stack pointers. An internally pending wait does not return Pending+Resume. After completion, a compatible live call can return Completed+Resume; actual returned Dispatch still selects an explicit exit/recovery path. After suspension, recheck origin lifecycle/control and native/mapping dependencies before continuing guest execution.

Host stacks, saved host addresses and switch records are process-local and never part of disk IR or serialized package state. Keep native mappings and bound providers alive while retained frames can reference them; invalid guest translations must use safe check/exit glue rather than execute stale guest semantics. Thread termination/restart and incompatible continuation recovery require explicit cleanup/rebuild rules. [Selected host layout, stack reservations and platform constraints](ee-context.md#hostfibercontext-x86_64-v1) remain to be built and tested. Incompatible continuation exit and handler invocation follow [exceptions and callbacks](exceptions-and-callbacks.md). The selected continuation model is a compiler/Runtime execution-contract dependency: packages/providers using the older discard-on-switch policy are not implicitly interchangeable. Existing draft import IDs, reply fields and action/progress numbers are unchanged; host execution profile ID1 is declared by the [container contract](host-elf.md).

## Import-call example

This Intel-syntax fragment is a call-site template, not a complete runnable AOT block. It assumes an aligned host frame, materialized guest state, r12=origin context and r13=MachineState. `REPLY_OFF` is generated from the shared reply layout/frame allocator. The import slot is populated by loader symbol binding.

```asm
; package import: reemotion_ee_setup_thread_v1
; guest service arguments already reside in the origin EeContext
mov  rdi, r13
mov  rsi, r12
lea  rdx, [rsp + REPLY_OFF]
call qword ptr [rip + import_reemotion_ee_setup_thread_v1]

; EAX is the host control action, not guest v0.
; Consume reply progress and retire/dispatch exactly once.
; Reload the Runtime-updated context only on a valid Resume path.
```

The slot contains a host function address resolved for this loaded package. Its guest service implementation reads the materialized parameters and writes its declared results. A direct/PLT call can implement the same contract when the selected relocation model supports it. Compiler-generated code must not embed a guessed process address or infer Runtime argument locations from the previous guest register allocator.

## Results and AOT continuation

For the example stateful exports, EAX reports control action using the existing bridge vocabulary; reply reports completion and result/error details. The v1 draft codes and reply layout are specified above; the caller validates them before using the results. The import mechanism does not alter their meanings:

- Completed: the service effect/result exists; commit the originating instruction once, then Resume or Dispatch as allowed.
- NotStarted: no service effect; preserve the uncompleted position and reschedule/retry according to the contract.
- Pending: Runtime owns accepted work and its origin; a returned Pending requires Dispatch and an explicit exit path. An internally suspended fiber call has not returned this reply and can retain its live frame.
- GuestFault, Unsupported or HostFailure: follow the precise exception/capability/host-error path, preserving any already completed effects.

For SetupThread, the guest return is written to its declared r2/v0 result location. EAX remains the control action. The subsequent translated guest code reads the updated r2 after permitted reload. Memory reads instead return raw bits through their reply so the executor performs opcode-defined destination writeback. Every export specifies which side owns each output; it cannot be committed twice.

Runtime returns normally through the host ABI to the AOT call site, possibly after an internal fiber suspension. AOT checks final progress, control/context identity and code/mapping generations. It either reloads and continues on the retained call chain or takes the explicit exit/recovery path. Resume is invalid when the origin lifecycle/control changes, a wait remains unfinished or the continuation's dependencies are stale; other fibers having run meanwhile does not by itself invalidate Resume.

The loader also publishes the package's AOT entry addresses for initial entry and explicit native/IR dispatch. Their complete entry/exit record layout is a separate contract still to specify. Those entries must preserve their declared host ABI and return with recoverable guest state; they do not use a guest PC as a host function pointer. Normal guest thread switches retain their AOT/Runtime frames and resume through the assembly switch. Scheduler activation uses separate stacks rather than recursively running another guest thread on the old thread's call chain.

## Verification before implementation claims

Verify the following using generated fixtures and the actual loader implementation:

- An AOT object contains the expected undefined Runtime symbol and call-binding relocation; the provider exposes the exact declared symbol.
- Loader resolution yields the provider's actual address, independent of its address during offline compilation.
- Different compatible provider instances can be bound without rewriting guest semantics; missing/incompatible required exports fail binding before execution.
- At each import, argument pointers refer to the correct live objects, stack alignment holds, caller-clobbered live values survive via materialization/spills, and host callee-saved values survive AOT exit.
- Runtime-updated guest results are reloaded; control action and guest return value remain separate.
- Pending work survives native-frame exit; Completed+Dispatch does not replay effects.
- Retained nested frames/local values survive fiber switches; callee-saved registers, stack alignment and FP controls are restored. Completed waits return once to the correct origin, with one retirement and no repeated effects.
- Termination/restart, stale code/PC changes during suspension and provider/stack lifetime follow explicit exit/rebuild rules. These tests require the actual assembly switch and are not established by the existing mock import fixture.
- Dynamic syscall selection, negative selectors and guest-installed handler overrides route correctly.

The loader, complete EE context, selected relocation subset and signature 17/8 transport have implementation tests. Mock validation does not establish actual Runtime services. Broader per-service records, fibers and recovery metadata remain pending. The selected model is ordinary imported calls with load-time symbol resolution.

### Local prototype validation

A layout probe verified the declared record sizes, alignment and offsets. A native ELF shared-object fixture compiled with PIC and `-fno-plt` retained an undefined `reemotion_ee_setup_thread_v1` reference and an `R_X86_64_GLOB_DAT` binding relocation. An eagerly loaded Runtime provider satisfied that import before calling the fixture.

The fixture checked the three argument pointers, callee-entry stack alignment, SetupThread-shaped register inputs with poisoned upper bits/sentinel, Completed/Resume codes, preservation of the guest return register's upper half and reload of the modified low half. A second provider implementation returned a different guest result to the same unchanged call-side object. Loading without the required provider rejected the missing symbol before execution.

Artifacts are retained in `build/doc/runtime-abi/`, consolidated from the former `build-doc/` directory. These are historical local build outputs; relocation of the artifacts is not a new validation run. The fixture uses the host dynamic loader and mock CPU/kernel objects. It verifies import/call mechanics and draft record layouts; it is not the PS2 AOT compiler, ReEmotion's package loader, real SetupThread, full context handoff or pending-operation validation. Those capabilities remain to be implemented.

## Sources

- [ELF gABI symbol tables](https://gabi.xinuos.com/elf/05-symtab.html): named definitions/references and function symbol identity.
- [ELF gABI relocation](https://gabi.xinuos.com/elf/06-reloc.html): the mechanism for adjusting symbolic references when objects are linked/loaded.
- [System V AMD64 psABI machine interface](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/low-level-sys-info.tex): host argument registers, caller/callee preservation, stack and floating-environment rules.

## Independent VU block entry

VU1 additionally uses [signature 25 with explicit VIF inputs](#vu1-native-blocks-and-vif-inputs).
Signature 9 is the implemented experimental v7 block entry, not an EE Runtime
import: `(micro*, data*, ReEmotionVuStateV7*, pair_limit:u64, reply*) -> u32`.
State layout 7 is 1056 bytes/alignment 16; reply layout 1 is 16 bytes/alignment 8.
Raw23 R, published/pending Q, D/I readiness and delayed MAC/status/clip events survive
block calls and native/IR changes;
they are state fields, not new Runtime imports. container 3.29 requires this exact
layout; earlier block entries/packages must be regenerated.
The [VU contract](vu-execution.md#interpreter-and-offline-entry) specifies codes,
retirement and continuation. The [container 3.29 directory](host-elf.md#vu0-block-directory)
uses package-relative code/source addresses; bound process pointers exist only
inside the owning loaded package. Signatures1..8 keep their existing meanings.
EE VCALLMS is separately implemented through signature 10; direct uploads use shared ordinary memory, not signature 9. Control access uses signatures 11/12.

## Synchronous VU0 service ABI

The C declarations in `runtime/vu0_abi.h` use view layout 3/64 bytes, ABI0x10000,
provider contract0x5655300000000002 and no EE context. ID10 outputs the existing
16-byte/alignment 8 VU reply. IDs11/12 preserve the encoded interlock 0/1 and carry
explicit CCR number and low 32 value/output. Export pointers are supplied through
`load_host_package(..., Vu0Exports)`; they are resolved eagerly like MMIO imports.
Unreferenced exports need not be supplied.

IDs13/14 transfer a complete raw VF through `vector_read_v1(view*, reg:u32,
interlock:u32, out:B128*)` and `vector_write_v1(view*, reg:u32, interlock:u32,
lo:u64, hi:u64)`. The output is 16-byte aligned and borrowed only during the call;
write halves avoid target-dependent by-value 128 coercion. Both accept VF0..31
and interlock 0/1. Reads have no state effects; writes replace four lanes and
clear their synchronous readiness. VF00 reads `(0,0,0,0x3f800000)` and discards
writes. Busy or failed devices return terminal 4; invalid parameters return 3
without effects. No floating-point normalization occurs.

LQC2 performs a checked memory read before the VF write. Any subsequent vector
provider failure is terminal 4, including 3: the completed read may have consumed
an MMIO effect and cannot be replayed by fallback. Missing interpreter providers
are rejected before memory access; native imports are bound before entry.
SQC2's effect-free VF read precedes its checked memory store. QMFC2 replaces the
entire destination GPR; QMTC2 reads all 128 bits. Destination r0 discards only the
register write. These successful calls preserve the current local EE call chain.

Completed0 continues the native EE call chain without context copies. Unsupported3
means no VU instruction has committed and device state/data are unchanged.
HostFailure4 terminates the current instance, preserving any committed VU prefix;
it must not resume EE or replay the call. Unknown status values are terminal.
Read/write errors have no effects and leave the output untouched. The execution
owner publishes precise EE PC/branch state only on exit. Disabled COP2 produces
GuestFault2 at the calling instruction; IR additionally reports
CoprocessorUnusable/detail2. Native fault routing can inspect the packaged COP2
instruction and precise control tuple; exception-vector execution is not provided.

Services cannot access CPU state indirectly, callback EE, switch threads or retain
caller outputs. Their VU state, backing and borrowed package directory remain
alive for the entire call. No Pending, asynchronous acceptance or EE/VU overlap
is represented. Register masks, reset ownership and synchronous busy behavior
belong to [VU execution](vu-execution.md#synchronous-ee-upload-and-vu0-services).

Selected VI/special CCR widths and access directions are specified by the
[CCR contract](vu-execution.md#vu0-ccr-and-register-start-contract). CMSAR0 is
per-device state and survives reset. VCALLMSR composes signatures 11 and 10:
require both before effects, read CCR27/interlock0, validate the complete index
in 0–511, then start at index*8. Failure preserves precise EE control without
replay; successful completion retires once. The composition changes neither
the public ABI nor the context/view/state layouts.

Signature 15 executes one normalized macro operation against stopped VU0 storage.
The opcode parameter uses base-kind bits 7:0 and vector 0/broadcast1..4/I5/Q6 in
bits 10:8. Only upper arithmetic/selection kinds permit a broadcast; reserved
bits and unsupported combinations reject without effects. Broadcast reads ft's
selected lane independently of the write mask and before overlapping writes.
I/Q selectors require target 0 and read shared scalars, without modifying them;
MAX/MINI have no Q form. Q consumption requires drained state.
Kinds19–22 are DIV/SQRT/RSQRT/WAITQ with selector 0. DIV/RSQRT use
destination=fs component, source=fs VF, target=ft VF and mask=ft component.
SQRT fixes destination/source0; WAITQ fixes all operands 0. Components are0–3.
Only these kinds accept pending Q, interlock and publish Q/D/I before returning;
they preserve vector/integer/ACC storage, DataMem and micro control. Internal
availability advancement does not imply host pacing or extra EE retirement.
Kinds23–27 encode ABS/FTOI/ITOF/MOVE/MR32 with VF destination/source, mask 0–15
and selector 0. Conversion target is scale 0/4/12/15; other unary targets are0.
Kinds28/29 encode OPMULA/OPMSUB with fixed xyz mask 14; OPMULA has destination 0.
Kind30 NOP requires every operand 0. These calls preserve the existing raw
transfer/conversion/outer semantics rather than passing encoded instructions.
Kinds31–42 require selector 0. IADDI target holds encoded imm5, mask 0; MFIR uses
VF destination/VI source and a lane mask. MTIR uses VI destination/VF source
with its component in mask. LQI/LQD/SQD/ILWR use a destination VF/VI and source
VI address, target 0 and a lane mask. RGET/RNEXT use VF destination, source/target0
and a lane mask; RINIT/RXOR require destination/target0 with VF source and its
component in mask. CLIP requires destination 0, VF source/target and mask 14.
The raw lane/VI/flag rules remain in the owning VU contract; no CPU state or
new callback/pending behavior is introduced.
Kinds12/13 read implicit ACC and write VF; kinds 14..18 use destination 0 for
implicit ACC writeback with explicit VF sources. Unselected lanes retain their
bits. Product and ACC arithmetic round separately under the VU numeric profile.
The provider validates operands/address/state before effects, and every nonzero
return leaves device state and DataMem unchanged. Completed0 retires the EE
instruction once; Unsupported3 exits precisely; other statuses are terminal 4.
Success does not publish/reload either EE context. The declaration and typed
export live in `runtime/vu0_abi.h` and `runtime/imports.hpp`; container 3.29 binds
only references actually emitted. The [macro execution contract](vu-execution.md#synchronous-ee-macro-execution)
owns widths, flag publication and TPC preservation.

## Implemented retained EE thread handoffs

Signature 8 now implements the restricted [EE thread/semaphore profile](ee-threads.md) through the same register transport. The provider may suspend its synchronous call on an owned host fiber. Reply pointers stay on that live stack and are not stored in wait records. Wake resumes the original call with one Completed result; ExitThread returns Terminated through that thread's native frames and KExit drains the instance before unmapping. Signature 17 remains the two-pointer entry; no per-syscall continuation symbols or arbitrary guest-PC host pointers are imported. Container 3.29 supplies proved startup roots in guest layout 3. Restricted synchronous interrupt callbacks are implemented through signature 23; general persistent Pending recovery remains deferred.

## Direct HLE service specialization

ExitDeleteThread (`0x24`) remains on generic signature 8. It completes with
Terminated and no v0 writeback, without terminating the whole instance. Guest
and provider frames return before the final transfer to the dispatcher; only
the dispatcher then releases the host stack and deletes the thread record.
The HLE owner must no longer borrow a deleted CPU, and a reused ID receives a
fresh lifecycle generation. It is unavailable inside interrupt callbacks.
See [thread ownership](ee-threads.md#switching-and-ownership). This service adds
no direct import or container revision.

Normal TerminateThread (`0x25`) also stays on generic signature 8. The target
ID is a0.low 32; successful completion writes that ID to v0.low 64 while keeping
v0.high 64 and other caller registers. Invalid, current or dormant targets return
completed -1. The provider detaches a live target from its queue and borrows
the dispatcher to unwind its retained frames before returning success. The
cancelled invocation returns terminal HostFailure internally, without setting
instance termination or retrying the service; completed effects remain committed.
Its CPU and dormant record survive until restart/deletion, and the caller's HLE
identity is restored before return. No guest code executes during cleanup,
including targets not yet entered, and no live stack is unmapped. The interrupt
variant `-0x26` remains Unsupported; callbacks reject the normal selector.

ReleaseWaitThread (`0x2d`) and iReleaseWaitThread (`-0x2e`) also use generic
signature 8 with a0.low 32 as the explicit target ID. They complete with that ID,
or -1 for an absent/nonwaiting target, writing only v0.low 64. A successful
release removes semaphore membership before publishing readiness (or leaving
the target suspended) and makes the
retained SleepThread/WaitSema call complete with -1. Posted wake counts and
semaphore counts are preserved. The normal selector may schedule; the interrupt
selector only makes the target ready, with callback selection deferred until
restoration. Replies and local contexts remain on their owning retained stacks;
the provider does not retain their pointers. There is no terminal unwind, new
import or retry of the already completed release. See
[forced wait release](ee-threads.md#forced-wait-release).

SuspendThread (`0x37`), raw _iSuspendThread (`-0x38`), ResumeThread (`0x39`)
and iResumeThread (`-0x3a`) use generic signature 8 transport. Their explicit
a0.low 32 target produces completed target-ID or -1 in v0.low 64, preserving
v0.high 64 and other banks. Suspension does not complete an existing wait, and
a completed wait cannot resume guest work while suspension remains. Normal/raw
suspension preserve the original no-immediate-reschedule quirk; normal
resumption may schedule, while its interrupt variant only updates readiness.
Only interrupt variants are admitted in callbacks. SDK public iSuspendThread's
self-request/helper flow executes as guest code. No new direct export or
container revision is introduced. See
[suspension ownership](ee-threads.md#suspension-and-resumption).

Container 3.29 provides twenty-three independently bound `reemotion_hle_<name>_v1`
exports. The native signature 17, Machine layout 5, EE context layout 1 and
248-byte manifest remain unchanged. Generic signature 8 remains available for
unknown selectors, unsupported services and nonzero code20. Native direct calls
and the generic adapter use one Runtime parameter/result core.

Every direct export returns a u32 action and accepts an opaque HLE owner,
context_id:u64, lifecycle_generation:u64, the listed u32 guest arguments and a
borrowed ServiceReply pointer. It never receives Machine or an EE context. Origin
IDs must name the current live fiber. Argument pointers remain guest addresses
and undergo existing mapping/protection checks. Public C calling conventions are
selected by the host backend, not guest EABI register placement.

| Signature | Selector and exported suffix | Guest arguments |
| --- | --- | --- |
| 19 | 0x23 exit_thread; 0x2f get_thread_id; 0x32 sleep_thread | none |
| 20 | 0x04 kexit | signed low 32 status |
| 20 | 0x20 create_thread; 0x40 create_sema | descriptor address |
| 20 | 0x21 delete_thread; 0x33 wakeup_thread; 0x35 cancel_wakeup_thread | thread ID |
| 20 | 0x2b rotate_thread_ready_queue | priority |
| 20 | 0x41 delete_sema; 0x42 signal_sema; 0x44 wait_sema; 0x45 poll_sema | semaphore ID |
| 21 | 0x22 start_thread | thread ID, argument |
| 21 | 0x29 change_thread_priority | thread ID, priority |
| 19 | 0x3e end_of_heap; 0x7f get_memory_size | none |
| 20 | 0x64 flush_cache | cache operation |
| 20 | 0x4a set_osd_config_param; 0x4b get_osd_config_param | settings word address |
| 21 | 0x3d setup_heap | heap start, size |
| 22 | 0x3c setup_thread | GP, stack base, stack size, argc/argv buffer, return epilog |

The export ABI is 0x10000 with provider contract0x484c455350000001, context/view
layout 0 and input/output bytes 0/64. Reply storage retains its64-byte layout,
but direct reply version 0x10001 is distinct from the generic0x10000 transport.
Payload0 has no register result and requires zero result_lo. Payload1 supplies a
signed-B32 result sign-extended to result_lo. result_hi, flags, operation_token,
wait_ticks and reserved must be zero. detail_code may carry a diagnostic.
NotStarted has no payload/effects; Completed retires once. Pending and Dispatch
are unavailable. Resume requires Completed; KExit/ExitThread require Completed
and Terminated. A terminal HostFailure may retain Completed effects.

The ordinary-inline C adapter applies a valid payload only to r2.low 64,
preserving r2.high 64. KExit/ExitThread leave r2 untouched. No other GPR, HI/LO,
SA, FPR, ACC or FCSR bank is written. The adapter owns sequence advancement,
pending clearing and PC/delay continuation; NotStarted restores the sequence.
It validates the existing mapping identity/stage and ASID handoff constraints.
After suspension it refreshes only bound COP1/COP2 enabled bits from shared COP0.
Malformed replies or mapping corruption terminate without retry or fallback.

No complete context publication/reload occurs on a direct service's successful
path. The local record remains live on its retained host stack. Entry cloning
and normal failure/termination/Dispatch publication remain required. Runtime does
not retain a local CPU pointer or a reply pointer in a persistent wait record.
External services may modify guest memory, queues and device/kernel state, so
no pure/readonly/speculatable memory attributes are promised.

The private C direct adapters also receive the stable shared CPU pointer, which
does not cross the scalar Runtime export. SleepThread/WaitSema publish only its
service_sequence before calling the provider and merge callback sequencing on
return. All register banks and the suspended delay tuple remain local. During
idle waits, Runtime invokes an independent normal-control callback CPU, preserving
the outer wait state and retaining accepted device effects. A failed wait after
callback effects is terminal; it must not roll back that callback sequence or
retry through the generic adapter.

SDK interrupt selectors have distinct identities: iRotateThreadReadyQueue is
-0x2c, iChangeThreadPriority -0x2a, iWakeupThread -0x34,
iCancelWakeupThread -0x36, iSignalSema -0x43 and
iPollSema -0x46. Runtime maps these explicitly to the shared service core;
negating the ordinary positive selector is incorrect. A callback can wake its
associated sleeping thread, but ordinary WakeupThread still rejects itself.
The SDK's _iGetThreadId selector -0x2f queries the same identity as GetThreadId;
idle callbacks see zero rather than the host-stack owner's blocked thread ID.

iChangeThreadPriority uses generic signature 8 with explicit thread ID/priority
arguments and the normal signed-B32 previous-priority result. It preserves the
upper 64 bits of v0 and all other register banks. Unlike normal0x29, it only
updates priority/ready membership, without immediately selecting another thread,
including outside callbacks. Waiting and suspension remain unchanged. Idle
TH_SELF has no running user target and returns completed-1. Callback selection
is deferred until complete handler restoration. See
[priority changes](ee-threads.md#priority-changes); dedicated exports remain
limited to their existing positive selectors.

`HleExports` is a typed optional export set, containing signature 8 and the twenty-three
direct functions. The loader binds only actual imports; unavailable names or
incompatible contracts reject loading. Old containers are rejected before entry.
AArch64 LLVM/object generation checks scalar signatures, but fiber/package
execution evidence remains Linux x86_64 only.


## CRT0 HLE bootstrap services

The explicit HLE registry also provides SetupHeap (`0x3d`, two arguments),
EndOfHeap (`0x3e`, no arguments), FlushCache (`0x64`, one argument), and
GetMemorySize (`0x7f`, no arguments). They use the existing scalar direct ABI and
mandatory specialization Pass, with generic syscall transport sharing the same
service core. Container 3.29, signatures 19–22 and reply layout are unchanged.

SetupThread accepts either an explicit aligned stack or the SDK's `0xffffffff`
stack sentinel. The latter places the stack below the final 4 KiB of 32 MiB EE RAM.
The range must not overlap an installed guest region. Validate the stack, argument
buffer and return code address before registering the root or writing argc/argv.
The returned SP is stack-top minus`0x2a0`, aligned to 16; the guest CRT0 installs it.
No host stack address is exposed.

Launch arguments are explicit host-owned strings, copied when the scheduler is
created and installed only when the guest calls SetupThread. No package path,
argv[0], SetupThread call or alternate CRT0 start record is synthesized. The
selected HLE contract admits up to 15 arguments and 256 payload bytes including
one NUL per string; embedded NUL bytes reject host configuration. Empty strings,
spaces and option-looking strings are literal bytes, without shell parsing.

The output follows SDK guest 32 `sargs`: little-endian argc at 0, sixteen 32-bit
argv slots at 4 and payload at 68. Reserve a zero argv[argc], zero unused pointer
slots and retain the destination's guest address alias in every pointer. An
empty list writes only eight bytes (argc and argv[0]); a nonempty list writes
68 plus its actual payload length, at most 324 bytes. Trailing unused payload
storage is untouched. This also admits small custom empty-argument fixtures.
Validate the complete aligned writable range and native-code protection before
any argument byte, thread registration or stack metadata changes. Pointer
arithmetic cannot wrap B32; failure has no current service effect. Generic and
specialized transports share this implementation; the specialized method still
receives only guest scalar parameters, never the local CPU pointer. Container 3.29
and existing imports/signatures remain unchanged.

SetupHeap records a per-thread guest heap limit, without allocating or clearing
memory. Size`0xffffffff` selects the thread's stack base; an explicit size selects
start+size with checked arithmetic and writable-memory validation. EndOfHeap
returns that limit. libc owns allocation and its own alignment requirements;
SetupHeap does not impose a new 16-byte alignment on the SDK's `_end` symbol.
GetMemorySize returns the selected 32 MiB EE RAM profile. Results preserve v0's
high 64 bits through the existing signed-B32 writeback contract.

FlushCache accepts only SDK operations 0–3 (data writeback, data invalidate,
instruction invalidate, or both). The serialized coherent profile needs no host
cache operation and preserves v0. Cache service completion does not remove code
protection, approve self-modifying code, or refresh compiled dependencies. Other
operations return Unsupported before effects.

`hello-reemotion-startup` links the installed PS2DEV CRT0 and prints independent
stack, argument, heap and RAM checks through EE serial MMIO. Its explicit local
`_InitSys`/libc adapters isolate bootstrap services. It also exercises explicit
kernel-helper upload/lookup and INTC registration/control, but does not validate
the complete SDK initialization, hardware timer callbacks or filesystem drivers.
Native/auto/raw execution and canonical IR comparison cover this boundary.

## Session OSD configuration

GetOsdConfigParam (`0x4b`) writes one little-endian 32-bit word to checked writable
guest memory. SetOsdConfigParam (`0x4a`) reads one aligned word from ordinary
readable guest memory before changing instance-owned settings. Neither service
returns a register result; both preserve v0 and all other register banks through
the existing direct/generic transport. Invalid alignment, MMIO, holes or protected
write destinations fail before settings or destination bytes change. They do not
require SetupThread to have run.

The deterministic default is`0x00012010`: English/non-Japanese, OSD2/version 1,
4:3, RGB and UTC. This is a selected HLE profile, not a console model or NVRAM
assertion. All32 bits round trip, including version bits 13–15. The SDK's
InitExecPS2 probe can set/read/restore them without forcing an old-kernel patch.

GetOsdConfigParam2 (`0x6f`) is a separate extended configuration *read* service.
The current no-GS profile exposes a bounded four-byte view and validates the
guest address, byte count and offset before writing the requested bytes. It is a
configuration query, not a filesystem or VFS operation. SetOsdConfigParam2
(`0x6e`) and the persistent storage semantics behind the extended record remain
unsupported until the VFS and persistence model is specified. No RTC, NVRAM,
kernel patch registration or fabricated BIOS storage is implied. Source
declarations and probe evidence are indexed in EE startup sources.

VFS, file-device providers and persistent OSD storage are deliberately outside
the current startup profile. Their ownership, path model, guest-visible errors,
and interaction with IOP/SIF will be designed separately; an OSD configuration
query must not be treated as evidence that a VFS exists.

## Guest-installed scalar kernel helpers

Generic signature 8 supports SetSyscall (`0x74`, number/address). Each execution
instance owns 256 optional guest-address hooks. A zero address clears a hook;
nonzero addresses must be aligned and belong to original instruction dependencies
or a verified kernel upload. Nonzero overrides of KExit/ExitThread/ExitDeleteThread reject because
their native callers require terminal replies. Hooks for other services take
precedence over both generic and specialized built-ins; failure never retries the
built-in service. No new container imports or ABI layouts are introduced.

The 256 B32 slots now reside in reserved physical EE RAM `0x10000..0x103ff`.
SetSyscall and dispatch use the same current bytes, so guest SDK scans through
the normal KSEG aliases and direct table patches observe real installed values.
HLE accesses its physical table independently of guest TLB stages; guest loads,
stores and helper fetches keep their existing translation/access checks.
Overlap with an installed image region leaves the table unavailable and makes
SetSyscall fault; protected native ranges reject writes before effects. No host-only shadow table or
invented kernel instruction sequence supplies scan results. Directly patched
handler targets still undergo the ordinary executable/admission checks.

The SDK installs Copy (`0x5a`) before uploading its alarm/TLB helper blobs, then
installs GetEntryAddress (`0x5b`) to query guest-resident entry tables. The current
profile executes such scalar helpers with the shared raw instruction executor:
five explicit B32 arguments, a fresh private CPU record and a caller-owned return
gate. The gate is checked only after full-B64 target validation and completion of
the delay slot; it does not fetch or retire an artificial return instruction.
Current RAM bytes are fetched on every invocation. There is no host substitution
of resolver tables, source ELF dependency, runtime IR Module or runtime compiler.

Copy extents are checked before execution, including four-byte rounding,
alignment, native code protection, RAM backing and physical overlap. Uploads are
limited to 64 KiB each and 32 per instance. Successful execution must leave the
requested bytes at the destination before its range is admitted for helper fetch.
This is upload admission, not proof that every byte is an instruction. Decoding
and executable-region checks remain active. Native application dependencies stay
protected; copying arbitrary application code does not create a native entry.

The generic syscall adapter explicitly captures the published caller's low-B64
SP and GP as values. The private helper CPU receives them without borrowing the
caller CPU. A nonzero SP must be aligned and have read/write RAM below it before
execution; each subsequent access still uses normal checks and native code
protection. The helper must restore SP on return. Its frame uses the actual
guest stack, not an invented mapping or reserved page; execute permission on
stack bytes is not required. A zero SP still admits
early leaf bootstrap hooks. Specialized calls do not capture stale shared GPRs
and retain the stackless private-helper path.

Ordinary scalar hooks have no nested syscall, scheduler or privileged COP0
bindings; the scoped Timer3 adapter below is separate. This is not unrestricted
kernel function execution. Kernel-HLE instruction work
does not add application EE cost.
An unperformed unsupported helper returns NotStarted; a failure after a retired
prefix is terminal HostFailure with Completed progress, retaining prior memory
effects. A successful return writes signed-B32 v0 only. SetSyscall's special
`0x12c` entry records the SDK Timer3 handler and enables its real INTC mask bit;
this registration does not deliver its callback.

The real SDK startup fixture invokes installed SetAlarm/ReleaseAlarm hooks
(`0xfc/0xfe`) and their interrupt entries (`-0xfd/-0xff`, installed slots
`0xfd/0xff`). The negative entries are distinct from the normal calls and legacy
BIOS alarm selectors. With interrupts masked, it checks two allocations,
cancellation through both variants, missing IDs, comparator disable and no
callback. It releases these requests before restoring interrupts. This checks
the actual uploaded allocator/list code and Timer3 accesses; no host Alarm list
or fabricated result replaces them.

Kernel Timer3 delivery executes the admitted uploaded Intc12Handler, its user
trampoline and the installed slot 8 ResumeIntrDispatch bytes. A private control
adapter admits Status/EPC transfers, EI/DI and user-mode ERET only within this
synchronous invocation. It does not add EPC to the public COP0 bank or implement
ordinary application ERET, exception vectors or nested interrupts. No private
Machine is passed to the instruction interpreter or memory providers.
The private user-trampoline profile admits only SP/integer construction, NOP,
JALR and the return syscall; it cannot interpret arbitrary user memory or COP0
operations without the application's real CPU permissions.

The kernel handler borrows the reserved final RAM page. The actual SDK
trampoline selects its guest user stack and calls the application with the
registered GP and real RA. The owner invokes a proven native callback entry in
auto mode; missing native roots use application interpretation. Interpreter mode uses the shared application executor. Return
must reach that exact uploaded trampoline after completing the JR delay slot.
Only then may syscall code 0/selector-8 enter the installed resume hook; its guest
instructions restore kernel Status, SP and RA. Application services and costs
retain their normal contracts; private kernel plumbing is not application work.

Required installed entries are checked before acknowledging INTC12. After
acknowledgment, a bad transition, instruction, return or callback is terminal:
previous stores, device effects and application costs are retained, never
retried. The interrupted CPU/status are restored and scheduling is deferred
until the complete handler returns. INTC12 is also an idle wake source when the
kernel handler is installed. Ordinary AddIntcHandler Timer3 callbacks retain
their existing invocation contract and run after the kernel handler.

The real SDK fixture additionally checks two callbacks with interrupt-form
rescheduling and a third callback waking WaitSema from idle. It prints actual
IDs/target/common, user-mode masks, GP and the SDK trampoline's return address.
These checks do not establish arbitrary installed-kernel execution or complete
SDK library shutdown.

## INTC handler registration and control

These services currently use generic signature 8; there are no new direct exports.
AddIntcHandler/AddIntcHandler2 share selector`0x10`, with cause, function, next and
argument in a0–a3. The adapter also captures the freshly published GP as an
explicit scalar input to the common service core. This fifth value is not guest
a4, and overridden guest hooks retain their ordinary a0–a4 arguments. No service
reads an unpublished native local CPU record.

Each instance owns 128 handler slots with positive IDs. Causes0–14, aligned
admitted code addresses and insertion references are checked before changes.
Next0 prepends,`0xffffffff` appends, and another ID inserts before that handler
in the same cause queue. Invalid arguments or exhaustion return signed-B32 -1
without modifying the queue. Registration stores the function, argument and GP.
RemoveIntcHandler (`0x11`, cause/ID) returns the remaining handler count for that
cause; invalid/mismatched IDs return -1. Removal and shutdown own record lifetime.

At explicit synchronous delivery, both INTC and DMAC Handler2 callbacks receive
cause/channel in a0, the captured argument in a1 and the interrupted guest
continuation address in a2. Capture that address once per delivery, sign-extend
B32 into low 64 and zero high 64. Idle delivery passes zero because no user
instruction is running. This is never a host pointer or the retained wait's
syscall PC. The [callback profile](exceptions-and-callbacks.md#implemented-synchronous-interrupt-profile)
owns preservation, return, idle limitations and kernel-disassembly evidence.
No new Runtime export, signature or container revision is needed.

EnableIntc/DisableIntc (`0x14/0x15`) and interrupt-context variants
(`0x1a/0x1b`, including negative selectors) read the real INTC_MASK. They toggle
only a changed bit and return 1 for a change,0 for an already matching state,
or -1 for an invalid cause. Provider failure is propagated before service
completion; pending bits are not acknowledged by these services. They can run
before thread bootstrap, remain serialized, and never deliver guest callbacks
through the MMIO provider. Explicit synchronous callback delivery is separate
from these registration/mask services; architectural interrupt entry remains pending.

The handler-specific controls EnableIntcHandler/DisableIntcHandler
(`0x5c/0x5d`) and EnableDmacHandler/DisableDmacHandler (`0x5e/0x5f`) use the
same checked controller-mask banks in this profile. Their negative interrupt
aliases (`-0x5c` through `-0x5f`) are admitted only in an interrupt callback;
they do not select a thread or invoke a handler. A successful call returns the
same changed/no-change result as the corresponding controller operation and
preserves pending completion bits. No separate handler-enable bit or callback
side effect is fabricated.

## DMAC handler registration and control

Generic signature 8 also implements AddDmacHandler/AddDmacHandler2 (`0x12`),
RemoveDmacHandler (`0x13`), EnableDmac/DisableDmac (`0x16/0x17`) and
interrupt-context aliases (`0x1c/0x1d`, including negative selectors). There
are no new specialized exports or container revision. Registration transports
a0–a3 and freshly published GP exactly as INTC registration does. Guest hooks
continue to receive their ordinary arguments before the built-in service.

DMAC owns a separate 128-slot ID bank with the same checked insertion/removal
rules. Supported causes are channel completion 0–9, stall 13, MFIFO14 and bus
error 15; causes 10–12 are reserved. Addresses must be admitted executable code.
The records preserve function, argument and GP; registration itself does not
invoke callbacks. The explicit CPU handoff uses the same Handler2 adapter as INTC.

Mask services read D_STAT at`0x1000e010` and toggle only the requested high-half
bit when its state changes. They return 1 for a change,0 for no change and -1
for a reserved/out-of-range cause. They never acknowledge low-half pending
bits. A failed provider call leaves the current service uncompleted; unknown
provider statuses become HostFailure. Bus error 15 has no D_STAT mask and an
attempt to enable/disable it reports Unsupported without a register write.
Channel starts, stall/MFIFO events, interrupt delivery and SIF packet
acknowledgment are separate capabilities; registration does not implement them.

The CRT0 homebrew checks registration, independent IDs, mask transitions,
negative aliases and removals in all optimization modes and engines. Unit tests
also preserve actual synchronous DMA completion across mask changes and provider
failures. Native remains the primary execution path without EE fallback.

## SIF communication register services

Generic signature 8 implements sceSifSetReg (`0x79`, a0 register/a1 value) and
sceSifGetReg (`0x7a`, a0 register). These calls may run before thread bootstrap.
Successful SetReg returns 0 in the selected HLE profile; GetReg returns the raw
B32 register value sign-extended into v0.low 64, preserving v0.high 64 and other
CPU banks. Guest-installed overrides are consulted before the built-in service.
Unknown IDs and unsupported writes remain uncompleted Unsupported requests;
provider failures retain the current service's register/return state.

Physical IDs1–4 are MSCOM, SMCOM, MSFLAG and SMFLAG, shared with aligned B32 MMIO
at`0x1000f200/210/220/230`. EeDevices owns one `SifRegisters` bank per instance.
EE assigns MSCOM, sets MSFLAG bits and clears SMFLAG bits; a serialized peer
assigns SMCOM, clears MSFLAG and sets SMFLAG. This profile rejects reverse
communication-address writes, unsupported widths and register holes. Readback
never manufactures a completed DMA, interrupt, RPC or IOP boot state.

Software IDs`0x80000000..0x80000002` are SYSREG_SUBADDR, SYSREG_MAINADDR and
SYSREG_RPCINIT. The EE kernel instance owns three separate raw B32 words;
these are not physical addresses or flag aliases. Reads/writes need no MMIO
provider, preserve all 32 bits and never dereference stored guest pointers.
Recording RPCINIT does not run an RPC service or set the physical peer flags.
Both software and physical storage start at zero in this HLE profile. An
explicit IOP/provider must publish its actual boot/command-ready flags.

SIF0 destination-chain setup uses generic signature 8, selector`0x78` or its
negative interrupt alias`-0x78`. The built-in service writes channel 5 CHCR
`0x184` through the checked device provider. A successful arm completes the
void service without changing v0 or any other GPR; CPU retirement/sequence
updates remain the calling executor's responsibility. Missing/failed providers
leave the service uncompleted. Unknown provider status becomes HostFailure.
Overrides are consulted under the normalized service identity. No input is
implicitly consumed by this call and it does not acknowledge D_STAT or set
peer flags. Repeated arming remains valid at a complete-tag boundary.

`sceSifStopDma` uses selector`0x6b` through generic signature 8, without an
interrupt alias. In the serialized receive profile it clears SIF0 CHCR.STR,
preserving the other channel fields, committed RAM/scratchpad bytes, D_STAT
pending/mask bits and SIF flags. An already stopped channel needs no write.
The void service leaves all GPRs unchanged; checked provider failure leaves the
request uncompleted. No input is queued or consumed while stopped; a later
SifSetDChain arms a new complete-tag receive boundary. This does not model
cancelling a partially transferred tag/payload or concurrent DMA.

The [restricted receive profile](ee-devices.md#sif0-destination-chain-reception)
accepts explicit peer input and publishes real DMA completion after its memory
effects. The execution owner delivers registered DMAC callbacks under its
restricted interrupt profile. Device transport alone never manufactures boot
or RPC completion. The explicitly bound product IopSifPeer owns HLE boot/reset,
registered providers and actual IRX execution; only that owner publishes its
completed initialization. Its contracts are independent of the EE imports.

The optional [serialized peer session](ee-devices.md#serialized-peer-lifecycle-and-input)
provides connection/input/cleanup without a new guest ABI. Its callback-scoped
port has only device capabilities. Incoming replies reach the real guest CMD
and RPC handlers through DMAC5, not through a host-written syscall result or a
peer callback into EE. Product IOP services remain separate from this transport.

### SIF DMA submission and query

Generic signature 8 implements SifSetDma/0x77 and SifDmaStat/0x76, including
their negative interrupt aliases. Normalize before guest-override lookup. The
submission takes a0 as a guest array address and a1 as its descriptor count;
each 16-byte little-endian record contains source, destination, size and attributes.
Snapshot all descriptor words and translate source addresses through the current
static mapping with read permission before submitting the complete device batch.
MMIO/device sources and malformed/unsupported records remain NotStarted without
v0 writeback. Counts outside 1–32 return 0 (nothing queued) in this selected HLE
profile. This deliberately does not copy Play!'s count-zero coercion.

The explicit [SIF1 peer](ee-devices.md#sif1-synchronous-send) must accept all
transfers before the service returns a positive opaque ID. SifDmaStat takes
a0 as that ID and returns-1 for completed or unknown IDs. This synchronous
profile has no queued transactions or artificial 1000-tick delay. Results use
signed B32 extension into v0.low 64 and preserve high 64 and other CPU banks.
Missing bindings or provider rejection leave the service uncompleted;
invalid provider statuses normalize to HostFailure. CPU retirement and quota
accounting remain in the existing caller and occur only once.

The typed device binding is host-owned implementation state in the HLE instance,
not a guest import or CPU pointer supplied to the peer. `SerialOptions.sif1` and
the canonical IR execution API allow explicit peers for integration/testing;
CLI execution binds the product IOP peer by default; `--iop disabled` leaves it
unbound. The serial DMA fixture checks ordinary/interrupt calls,
aliases, scratchpad, distinct IDs, query results and absent peer-ready flags.

The CRT0 fixture prints actual register values, tests MMIO/HLE coherence and
software storage, and verifies that software RPCINIT cannot invent peer boot.
Independent tests publish explicit peer register writes to check directional
flags, validation and provider failures. This is register-service execution
evidence, not evidence of an executed IOP. Independent receive tests cover
destination tags, IRQ termination, backing bounds and no-effect rejection.

## Thread and semaphore status queries

Generic signature 8 handles ReferThreadStatus/0x30, iReferThreadStatus/-0x31,
ReferSemaStatus/0x47 and iReferSemaStatus/-0x48. Arguments are object ID in
r4.low 32 and guest output address in r5.low 32. These services complete
synchronously without queue mutation, guest callbacks or thread selection.
Only the explicit interrupt variants are permitted inside an interrupt callback.

Thread results are SDK status bits:1 RUN,2 READY,4 WAIT or 16 DORMANT in the
implemented scheduler. ID0 means the current user thread, or no user record
during idle callbacks. A null output returns status only. A48-byte output stores
twelve B32 fields in SDK order: status, function, stack, stack size, GP, initial
priority, current priority, attr, option, waitType, waitId, wakeupCount.
Missing in-range records return 0; out-of-range IDs return-1. Neither writes output.

Semaphore results are the object ID, or-1 if absent. Its24-byte output stores
count/max/init/waiters/attr/option. The output address is always interpreted as
a guest memory address, not an optional status-only request. Snapshot actual
queued waiters and retained metadata; do not consume available counts.

Both outputs are explicit little-endian records. Check the whole aligned writable
RAM/scratchpad range, including aliases, static permissions and code protection,
before the first store. A rejected output is NotStarted+GuestFault and leaves
both memory and v0 unchanged. Completed results sign-extend B32 into v0.low 64,
preserving its high 64 and every other register under the generic handoff rules.
No new export, signature or container revision is needed. The owning scheduler
details and idle semantics are in [EE threads](ee-threads.md#status-queries).

## SDK creation descriptors

CreateSema validates the 24-byte guest structure before effects. Maximum at 4 and
initial count at 8 determine state; maximum must be positive and fit signed B32,
and initial must not exceed it. Input count/wait words are query fields and do
not seed state. Attr/option at 16/20 are opaque stored metadata in this FIFO
profile. CreateThread similarly takes function/stack/GP/initial priority from the
SDK36-byte descriptor, admits priorities 0..127 and preserves attr/option at 28/32.
Input status/current priority do not create runnable state. StartThread remains
explicit. Auto selects a packaged native root when available and permits
interpretation of a valid guest entry when no native candidate is available.

Generic and specialized calls share these rules through the scalar core. No new
exports, reply fields or container revision are introduced. This functional
metadata treatment does not implement attribute-selected scheduling or all BIOS
thread behavior. The status queries above expose the retained fields. See
[EE threads](ee-threads.md#sdk-descriptor-and-bootstrap-discovery-coverage).


## VU1 native blocks and VIF inputs

Container 3.29 directory layout 2 distinguishes VU0/domain0 and VU1/domain1.
Signature 9 remains the five-argument VU0 block. Signature 25 is the six-argument
VU1 block: `(micro*, data*, StateV7*, pair_limit:u64, reply*, vif_inputs*) -> u32`.
It is a package-local native entry, not a Runtime import. `vif_inputs` is a
borrowed eight-byte C record: TOP u32 at 0 and ITOP u32 at 4. It remains valid and
unchanged during synchronous execution; no EE context or CPU pointer is passed.
XTOP reads TOP low 10; XITOP reads ITOP low 10. Each MicroMem/DataMem is 16 KiB.

Result codes,16-byte reply, committed-prefix accounting, full-byte entry guard,
FP save/restore and PairLimit resume match the existing VU block protocol.
Signature 25 and its checked metadata remain part of the package format, but
the VU1 execution entry ignores native candidates and interprets current uploaded
bytes. VU0 selection remains domain-specific. Provider-level partial failure remains
terminal, while the independent selector/interpreter supports resumable budgets.
CPU StateV7/1056, EE context, Machine, MemoryView and Runtime imports are unchanged.
See [VU1 execution](vu1-execution.md) and the [directory](host-elf.md#vu0-block-directory).


### Package-private EE region calls

Split EE region functions use the private `preserve_nonecc` interface documented
in [LLVM AOT backend](llvm-aot-backend.md#private-ee-region-abi-and-static-grouping).
They are not C native entries. Public signature 17/26 wrappers retain their
Machine-first C ABI, stable working storage and normal return; all private calls
must use the matching convention/signature. Guest/container layouts are unchanged.
