# Runtime service catalogue

> This catalogue includes historical design requirements, not an implementation checklist. The [current documentation index](README.md) and [HLE BIOS contract](hle-bios.md) take precedence. Typed binding, retained EE fibers, restricted synchronous INTC/DMAC callbacks ([interrupt profile](exceptions-and-callbacks.md#implemented-synchronous-interrupt-profile)), current-memory fallback, read-only ISO media, IOP/RPC services ([iop-offline.md](iop-offline.md)), and hardware Vulkan GS are implemented within their documented profiles. Broader compatibility and general architectural exceptions remain pending; MMIO stays context-free.

Revision: 0.1 draft. 

## Scope and status

This document lists the services ReEmotion's Runtime must own or coordinate, and the candidate interactions needed by AOT code and the PS2 IR interpreter. The target is the standard PS2 console environment, initially validated with Hello ReEmotion on Linux x86_64 and subsequently ported to AArch64/RK3566.

**Namco arcade extension instructions and associated arcade-specific services are excluded.** Their operation codes, board interfaces, custom I/O and compatibility modules do not belong to this catalogue. PS2 hardware-profile differences and optional console peripherals are tracked independently; inclusion below does not imply every peripheral is present in every machine configuration.

All entries are design requirements or candidates, not implemented APIs. Logical service names are review labels; they do not assign binary opcode numbers, exported symbols, request layouts or frozen ABI versions. Generated code imports the required Runtime function symbols; the loader resolves their addresses. The external export set and signatures are defined separately in the [AOT Runtime import and calling ABI](aot-runtime-abi.md). A dynamic syscall dispatcher can be one such export.

The authoritative [PS2 IR specification](ps2-ir.md) defines instruction semantics, result-equivalent optimization, execution costs and fallback. The [bridge design](aot-runtime-abi.md) owns state handoff and the proposed completion/action protocol. The [memory design](static-tlb.md) owns address resolution and access routing. This catalogue owns the service inventory, the selected Runtime BIOS strategy and responsibility boundaries; opcode definitions remain in the IR document.

## Selected BIOS strategy

The initial [minimal EE startup contract](ee-startup.md) is confirmed: loader-installed guest initialization/zero-fill, deterministic bootstrap state and a Runtime-owned context/fiber before guest kernel-thread registration. Explicit guest SetupThread, SetupHeap/EndOfHeap, FlushCache and GetMemorySize are implemented in the [CRT0 HLE contract](aot-runtime-abi.md#crt0-hle-bootstrap-services). Startup does not invoke them implicitly; full SDK kernel patches and later device initialization remain separate work.

The user has selected **Runtime implementation of PS2 BIOS/kernel functionality (HLE)**, with Play! as a behavior reference. ReEmotion implements its own EE/IOP kernel services, boot-compatible state, kernel objects and service routing. Executing original BIOS kernel code is not the planned implementation path for these functions. Play! remains an external reference, not a product dependency or the source of ReEmotion's architecture.

HLE includes guest-visible results, errors, object identities, memory structures, waits, callbacks and configuration. It is not limited to returning success from syscall stubs. Direct reads/patches of kernel memory, syscall/exception tables or ROM-style service metadata require a defined compatibility surface when the chosen homebrew/profile uses them. Unsupported behavior is reported explicitly.

Guest-installed handlers and program-supplied modules can still execute as guest code through native/IR dispatch. Hardware address translation, exceptions, MMIO, DMA, graphics and sound still belong to their CPU/device models; implementing BIOS functions in Runtime does not supply those effects automatically. The exact HLE console/kernel profile and service contracts are the next design decisions.

## Service boundaries

| Label | Boundary | Role |
| --- | --- | --- |
| B | Generated code/interpreter -> stateful Runtime | Candidate bridge request; materialize the guest state that the service may observe |
| K | Trap/import dispatcher -> Runtime BIOS provider | Supported EE kernel and independent IOP service contracts; guest-installed routing is respected; SDK functions do not automatically become host imports |
| D | Generated code/interpreter or Runtime -> device subsystem | Memory/FIFO/bus/event handling behind generic access requests |
| R | Runtime internal coordination | Scheduling, context ownership, completion and code validity; usually not called as separate AOT imports |
| H | Generated code/interpreter -> pure semantic helper | Explicit inputs and outputs; no hidden mutable machine state or device effects |
| L | Host application/loader -> Runtime | Package binding and machine lifecycle, outside ordinary guest instruction execution |
| T | Developer tools -> Runtime | Optional inspection and validation facilities, outside required product execution imports |

The initial CPU-state-observing bridge uses the full materialized context for correctness. Ordinary MMIO is a device memory operation: pass machine/device identity, address, width and raw values, with no CPU context parameter, publication or reload. Providers cannot mutate CPU state through globals or retained pointers, deliver guest callbacks or switch guest threads. Device state and pending-event maintenance remain allowed; explicit CPU interaction uses a separate handoff with precise state publication. Future explicit read/write-set contracts can narrow what a service observes. Pure helpers follow the host calling convention but do not require the full stateful bridge protocol just because they are function calls. A guest function named SDL, malloc or gsKit remains guest code unless a separate, explicit substitution contract is selected.

Execution is result-equivalent. Native regions can merge/reorder/eliminate computations when observations and subsequent execution remain equivalent. Services define the boundaries at which that proof must hold. There is no requirement for one Runtime call per guest instruction or one binary import per device register.

## Common contract for stateful services

Before assigning binary layouts, each B/K operation needs a service descriptor with:

- Origin unit/context identity, semantic profile and source/recovery position, including a latched delay tuple when relevant.
- Input fields, units, register/memory read set, writable context fields and external state effects.
- Address/length/width/mask validation and whether input buffers are captured or remain shared during an asynchronous operation.
- Observation/event dependencies, timing-profile accounting and any mapping/code/context generations that may change.
- Completion point, failure categories, allowed resume/dispatch behavior and persistent continuation ownership.
- Capability/suboperation availability and independent validation evidence.

Memory widths use byte counts (1, 2, 4, 8 or 16 where supported). Guest addresses and callback entries remain guest integers. Host pointers are confined to the in-process bridge's own objects; they cannot replace guest address validation or become persistent execution-package pointers. Service implementations validate their entire required range before effects, or specify the exact supported partial-transfer behavior.

The existing progress vocabulary is NotStarted, Completed and Pending. Action is separately Resume, Dispatch, GuestFault, Unsupported or HostFailure; syscall exportv 2 also admits Terminated only with Completed. A completed effect cannot be reissued after dispatch. Pending work retains its origin, captured data and operation token outside an AOT stack frame. Resume requires the same valid continuation/context and no unfinished operation.

Some requests implement guest instructions; others are maintenance at an already valid boundary. Their descriptors state this explicitly. An optional debug snapshot, target lookup or code-invalidation notification does not automatically increment guest PC or retire another instruction. The executor owns normal instruction retirement; a service owns its declared outputs. Exception entry/control replacement uses the exception/dispatch protocol rather than ordinary PC advancement.

## Guest arguments and return conventions

Each service must define **where it obtains guest arguments and publishes results**. The common [syscall parameter transport](aot-runtime-abi.md#implemented-syscall-parameter-transport) is implemented; individual service semantics/providers remain pending. The stateful bridge transports access to a materialized guest context. Each BIOS/service adapter decodes that context according to its own guest ABI; host register allocation does not determine guest argument locations.

### Two calling boundaries

| Boundary | Parameter source | Result destination |
| --- | --- | --- |
| Guest service invocation | Saved guest registers and, where the service contract specifies it, guest memory/stack or decoded request fields | Declared guest registers, output buffers and kernel/device state |
| Native host bridge call | Host ABI arguments referencing machine/request/reply objects | Bridge action plus reply fields; these are separate from guest service return values |

AOT calls a named Runtime export through a reference resolved by the loader at package load time. Each export has its own declared host signature and origin-context/request/result contract; see the [import and calling ABI](aot-runtime-abi.md). For example, a SetupThread export can receive MachineState, origin EeContext and reply pointers, then decode r4..r8 from that context. A dynamic syscall export can decode the service selector when it is not statically known. A central `reemotion_runtime_bridge` is an optional dispatcher design, not a mandatory route for every call.

The route is:

```text
AOT materializes guest state
  -> native call invokes the Runtime symbol bound by the loader
  -> selected export receives its declared pointers/fields and validates origin
  -> service adapter reads typed guest arguments
  -> HLE implementation validates memory and performs its declared work
  -> adapter publishes guest results and bridge progress/action
  -> executor commits the origin instruction once
  -> permitted native continuation reloads Runtime-updated guest state
```

### EE syscall baseline

For the PS2SDK syscall convention observed in the current Hello ELF:

- **Service selector:** low B32 of guest GPR3 (`v1`). Preserve the raw B32 selector; several interrupt-context wrappers use negative numbers represented in two's complement. For example, the linked iSignalSema wrapper uses -0x43 (`0xffffffbd`). Blindly taking an absolute value or discarding high selector bits would change dispatch identity.
- **Arguments:** the service-specific descriptor gives exact register numbers and field widths. SetupThread uses GPR4..8. SDK register aliases can vary with ABI/disassembler settings, so use numerical register indices in definitions.
- **Return:** ordinary scalar services commonly return through GPR2 (`v0`), but each descriptor states width, extension, destination/clobbers and any output buffers. Multiword, B64, floating or structure-return cases need separate verified rules.
- **Trap encoding:** SYSCALL code20 is retained as an architectural field; it is distinct from the software selector in r3.
- **Control:** successful ordinary syscall retirement consumes its origin control tuple. A wrapper's later JR uses guest r31; the host bridge's native return address is unrelated to that guest return path.

This is not a universal MIPS function ABI or a rule that all calls have four register arguments. Guest functions, EE syscall adapters, IOP import calls and callbacks are separate contracts. Wider values, register/stack placement and any ABI padding must be verified from the selected guest ABI and actual wrappers before implementing a general argument decoder. The first implementation can use explicit per-service adapters without inventing an unverified generic `get_argument(n)` rule.

### SetupThread argument map

The baseline call is at guest PC `0x0010113c`, source word `0x0000000c`, selector `r3.low32=0x3c`. The SDK prototype names its five arguments GP, stack, stack_size, args and root_func.

| Argument | Source | Decode | Baseline value |
| --- | --- | --- | --- |
| gp | GPR4 low 32 | GuestAddr32; GP value under the kernel startup contract | `0x0029faf0` |
| stack | GPR5 low 32 | GuestAddr32 or the service-specific allocation sentinel | `0xffffffff` |
| stack_size | GPR6 low 32 | Signed B32 size, validate range before allocation/arithmetic | `0x00020000` |
| args | GPR7 low 32 | GuestAddr32 to startup argument storage, with declared write bounds | `0x002a0010` |
| root_func | GPR8 low 32 | GuestCodeAddr32; invocation through checked guest dispatch | `0x00213e80` |

`0xffffffff` is a SetupThread sentinel, not a host pointer or permission to dereference that address. Guest address fields are decoded to raw guest addresses first; the service validates and translates each actual access through the memory layer. A descriptor distinguishes data address, code address, signed size and sentinel even though each originates in low B32.

A returned stack address is published through the selected SetupThread return-register contract. In the baseline, the subsequent guest OR at `0x00101144` copies r2 into r29 (sp). It must read the Runtime-updated r2. The host bridge return value remains a BridgeAction; it is not the stack address.

### Argument decoding and result publication

Adapters interpret only the declared guest bits, regardless of values in the rest of the register. Register indices are fixed by the service descriptor; generic access must reject invalid indices, and GPR0 always reads as zero.

| Value kind | Decoding or publication rule |
| --- | --- |
| Unsigned B32 argument | Read low 32; ignore the register's upper bits |
| Signed B32 argument | Interpret low 32 as two's-complement; for example `0xffffffbd` represents -67 |
| GuestAddr32 argument | Retain raw low 32, then apply service-specific sentinel and address validation; `0xffffffff` is not a host pointer |
| Sign-extended B32 result | Sign-extend into low 64 of the declared return register; preserve upper 64 when required by that descriptor |
| B64 or multiple-register result | Use the service's declared widths, destinations and preservation/clobber rules |
| Guest output structure | Write fields through guest memory services using guest widths and byte order |

For example, a declared sign-extended result of -1 writes `0xffffffffffffffff` into r2.low 64 while preserving r2.high 64. This is not a universal BIOS return rule; address results and other service results require their own descriptors.

### Per-service calling descriptor

| Field | Required definition |
| --- | --- |
| Identity | Unit, syscall raw selector or IOP library/version/ordinal, compatible kernel profile |
| Argument locations | Exact GPR/FPR indices, guest stack offsets or request fields; no implicit host ABI placement |
| Argument types | Width, signedness, guest address/code address, bitmask, count, sentinel and validation constraints |
| Guest memory | Input/output/in-out structures, guest field layouts, sizes, bounds, alignment and capture/shared lifetime |
| Results | Register/output-buffer locations, widths/extensions, preserved/clobbered fields and guest error codes |
| Execution | Completion point, accepted waits, callback/handler control, origin-context retirement and permitted continuation |

The independent [IOP adapter](iop-offline.md) defines its supported imports/exports and RPC arguments; EE syscall conventions do not imply IOP coverage. Callback registration similarly stores a guest entry/argument description, and later invocation uses a separately specified guest call/return frame.

The CRT0 fixture covers SetupThread, SetupHeap, EndOfHeap and cache/RAM bootstrap services. Thread/semaphore services have independent execution coverage; SIF and full SDK kernel initialization remain separate work. Validate poisoned upper register bits, negative selectors/arguments, pointer sentinels, invalid buffers, Runtime-written returns, host action versus guest result, and pending completion into the correct origin context. Binary structure offsets can then be fixed around these known argument/result requirements.


## Bridge service inventory

### Memory and instruction storage

| Logical service | Trigger and inputs | Runtime-owned effects/results | Completion and continuation |
| --- | --- | --- | --- |
| `memory.read` | A guest read requiring the slow path; unit, original address, access width, transfer/merge shape and byte enables | Resolve translation/permissions/region; read RAM, ROM, scratchpad or device according to that unit's rules; return raw bits or precise fault | Complete the read once; executor applies destination writeback. Initial ordinary MMIO reads are synchronous; pre-effect scheduling may return NotStarted+Dispatch |
| `memory.write` | Slow-path store; address, width, selected bytes and captured raw data | Apply validated memory/device effect; notify visibility/code tracking when affected storage changes | Accepted register write is Completed even if it starts a later DMA/event; executor retires it once |
| `memory.fetch` | Instruction-visible bytes needed by interpreter dispatch or target validation | Resolve fetch permissions and current packaged code-storage identity; return bytes/version or precise fetch fault | Internal dispatcher use is common; no implication that every native instruction fetch calls Runtime. Runtime re-lifting is deferred |
| `memory.notify_write` | A direct RAM path has committed a write to watched/shared/code-sensitive storage | Publish the affected storage/range to visibility, dependency and event tracking | Maintenance for the already committed write; no second store or second retirement. A guarded fast path can fold this into the original access implementation |

Address lookup and fast-path descriptor caching are internal memory-layer operations. They may be inlined behind generation guards; a standalone exported `resolve_address` ABI is not required by this inventory. Fast paths must cover the complete access and relevant observer dependencies. Access merging and memory-mapped device semantics remain in the IR/memory contracts.

### EE control, traps and system operations

| Logical service | Trigger and inputs | Runtime-owned effects/results | Completion and continuation |
| --- | --- | --- | --- |
| `cpu.syscall` | EE SYSCALL; saved context, encoded trap code and software service selector/arguments | Resolve Runtime BIOS service or an explicitly installed guest handler; produce service results, wait/dispatch state or guest exception | Per-kernel-operation completion contract. A blocked thread can result from an already Completed syscall; an unfinished operation uses Pending |
| `cpu.exception` | A detected guest fetch/access/privilege/trap fault; fault kind, original address, unit and precise control state | Construct architectural exception state and select exception entry under the current CPU profile | GuestFault/Dispatch handling; failed instruction has no normal writeback. Previously completed effects remain committed |
| `cpu.exception_return` | Exception-return operation, such as a future ERET lowering | Apply exception-level/control transitions, target and interrupt eligibility; synchronize dependencies required by that operation | Dispatch to a checked guest entry. Inventory requirement for future coverage, not a claim that ERET occurs in Hello |
| `cpu.cop0` | Stateful control-register access; decoded register/subregister, read/write direction and value | Descriptor-defined masks, counters/readiness, privilege, interrupt and mapping consequences | Read returns raw value; writes update declared state. Changing assumptions can force Dispatch |
| `cpu.tlb` | Future supported TLB operations or kernel-provider mapping requests | [Deferred](pending/dynamic-tlb.md); initial EE execution uses fixed mappings | Operations requiring unavailable TLB support report Unsupported without changing translation; future updates must invalidate dependent access/native assumptions |
| `cpu.cache` | CACHE or kernel cache-management operation; decoded suboperation and address/range | Cache/tag/visibility state, required writeback, instruction-visible source changes and dependent invalidation | Completed only at the operation's specified effect boundary; unsupported cache suboperations are explicit gaps |
| `cpu.barrier` | SYNC class or another specified memory/pipeline ordering operation | Enforce the actual operation's eligible dependencies; return readiness or a wait continuation | No generic “wait for every subsystem” substitution; preserve subtype semantics |
| `cpu.interrupt_control` | EI/DI or a kernel-provider interrupt-control operation | Update declared CPU/controller fields; recompute eligible interrupts | Record the control change once; dispatch when delivery/scheduling becomes necessary |
| `cpu.coprocessor_condition` | A condition requiring external state, especially BC0's DMA condition | Observe the relevant subsystem at the selected logical time; return the captured condition | The executor uses the returned condition for the original branch; its delay slot cannot cause re-evaluation |

These entries express stateful responsibilities. A backend may inline a proven register read/mask computation or fuse operations inside an unobserved region. It must preserve the declared state/service effects at an observation boundary. Branch arithmetic, link-value computation and ordinary integer ALU operations do not automatically become bridge calls.

### Execution and coprocessor coordination

| Logical service | Trigger and inputs | Runtime-owned effects/results | Completion and continuation |
| --- | --- | --- | --- |
| `execution.resolve_target` | Indirect/dynamic guest destination or missing native entry; unit, target bits and control mode | Validate fetch, current source identity and native/IR capabilities; select a dispatch destination | Usually exits to the dispatcher; lookup success does not call an unverified host pointer |
| `execution.wait` | A specified resource/event dependency cannot yet complete; wait kind and persistent operation identity | Own pending completion, charge elapsed waits once and make the origin context runnable when eligible | Distinguish an unfinished instruction from a committed kernel wait; normal EE fiber suspension retains a live call, explicit dispatch exits require canonical recovery |
| `execution.invalidate` | Dependency mismatch or a deoptimization guard failure | Revoke affected entries; fetch and decode current executable guest bytes for uncompiled target misses | EE writes invalidate stale native code under the [current policy](ps2-ir.md#current-code-validation-policy); fallback interprets current bytes without Runtime lifting |
| `vu0.macro` | An EE COP2 operation requiring VU0 state/pipeline coordination; decoded semantic operation and operands | Register interlocks, selected-lane results/flags, macro/micro ownership, pending Q/VF results and readiness | Operation-specific immediate issue/completion/wait contract; SQC2 still accesses memory through memory semantics |

`vu0.macro` is a family label for typed operations, not an escape that executes an arbitrary raw instruction word. The IR provides the decoded opcode and operands; numerical subcomputations can use H helpers. VU0/VU1 microprogram advancement is a scheduler-owned subsystem operation. Future microcode support does not assign an EE-only bridge request to every upper/lower pair.

## Kernel-provider service inventory

The EE K families below are required responsibilities of the selected Runtime BIOS implementation. Guest syscall numbers, arguments, results and compatibility behavior follow an explicitly chosen kernel profile. A registered guest override can replace a handler through defined dispatch; an unimplemented HLE service cannot silently fall back to unavailable BIOS code.

PS2SDK declarations supply recognizable guest API names, but SDK wrappers, patches, interrupt-context variants and kernel-version differences must be resolved before assigning trap numbers or binary requests. A name linked into Hello is not proof that it is called. No bridge service-number table is inferred from symbol names.

EE thread management is owned by the ReEmotion Runtime, using Play! as a behavioral reference for guest objects, state transitions, ready queues and context switching. At most one EE guest thread executes at a time, including native and IR execution. Runtime owns thread identity, lifecycle, priorities, wakeup counts, waits and suspension; host pthread scheduling is not the guest service contract. The selected execution mechanism uses independent retained host stacks and lightweight assembly fiber switching on one host execution thread. Normal waits resume the original live Runtime call; persistent operations still belong to Runtime, and final completion/retirement occurs once. Scheduling follows explicit service/event boundaries without periodic AOT interruption. The selected [EE/fiber layouts](ee-context.md) and [exception/continuation rules](exceptions-and-callbacks.md) remain to be implemented under the [bridge contract](aot-runtime-abi.md). See the [confirmed EE thread-management decision](README.md); IOP service rules remain a separate domain.

| Logical family | Representative guest API names | Required behavior / interaction |
| --- | --- | --- |
| `kernel.thread.bootstrap` | SetupThread | Initial thread/control/GP/stack and startup argument behavior; first Hello syscall target |
| `kernel.heap.bootstrap` | SetupHeap, EndOfHeap | Define guest heap bounds and query results; guest allocation code still manages its own structures unless explicitly substituted |
| `kernel.thread.objects` | CreateThread, DeleteThread, StartThread, ExitThread, ExitDeleteThread, TerminateThread | Guest thread identities, saved contexts, entry/argument setup, lifecycle and readiness |
| `kernel.thread.scheduling` | ChangeThreadPriority, RotateThreadReadyQueue, GetThreadId, ReferThreadStatus | Ready queues, priority/identity/status and guest output-structure writes |
| `kernel.thread.waiting` | SleepThread, WakeupThread, CancelWakeupThread, SuspendThread, ResumeThread, ReleaseWaitThread | Wait state, wakeup counts, suspension and release; scheduler integration with a defined completion point |
| `kernel.semaphore` | CreateSema, DeleteSema, SignalSema, WaitSema, PollSema, ReferSemaStatus | Counts, limits, waiting queues, deletion/error rules and output structures; interrupt-context variants need their own admissibility rules |
| `kernel.interrupt.handlers` | AddIntcHandler, RemoveIntcHandler, AddDmacHandler, RemoveDmacHandler | Guest callback registration, invocation ordering, arguments and return/control restoration |
| `kernel.interrupt.masking` | EnableIntc, DisableIntc, EnableDmac, DisableDmac | Controller masking and pending-interrupt eligibility, distinct from CPU Status flags |
| `kernel.alarm` | SetAlarm, ReleaseAlarm | Scheduled callback records, cancellation, guest clock domain and eligible handler invocation |
| `kernel.exception.handlers` | SetVTLBRefillHandler, SetVCommonHandler, SetVInterruptHandler | Guest exception-entry registrations and routing under the selected kernel profile |
| `kernel.syscall.handlers` | SetSyscall, GetSyscallHandler | Guest-installed service handlers and return path; a handler's guest address goes through native/IR dispatch |
| `kernel.mapping` | PutTLBEntry, GetTLBEntry, ProbeTLBEntry | [Deferred TLB service scope](pending/dynamic-tlb.md); fixed mappings do not imply these APIs are implemented. Future services share CPU translation ownership |
| `kernel.cache` | FlushCache, SyncDCache, InvalidDCache | Kernel range/op semantics routed to the selected cache/visibility profile |
| `kernel.cpu.configuration` | GetCop0, CpuConfig, SetCPUTimer | Profile-specific control/counter configuration and timer event integration |
| `kernel.display` | SetGsCrt, GsGetIMR, GsPutIMR, SetVSyncFlag | Display configuration, GS interrupt state and guest notification storage; no substitution for rendering guest packets |
| `kernel.sif` | sceSifSetDma, sceSifDmaStat, sceSifSetDChain, sceSifSetReg, sceSifGetReg | Guest descriptors/transaction IDs, EE/IOP communication, status and software-vs-hardware register distinctions |
| `kernel.configuration` | GetOsdConfigParam, SetOsdConfigParam, MachineType, GetMemorySize | Consistent selected console/ROM configuration and guest-visible data |
| `kernel.process` | Exit, ExecPS2, LoadExecPS2, ResetEE | Defined guest execution transition/reset/exit, resource ownership and package/module policy; no implicit host process exit |
| `kernel.diagnostics` | Deci2Call, debug print path | Profile-defined diagnostic availability and transport; no silent implementation of an unknown service |
| `kernel.compatibility` | Kernel tables, object structures and patch-facing entry/data locations | Expose required guest-readable/writable ABI structures; keep guest patches and Runtime service dispatch consistent under the selected profile |

### IOP BIOS and standard module interfaces

The `kernel.sif` inventory has restricted SetReg/GetReg execution support:
physical IDs1–4 share the MMIO bank, and three software SYSREGs retain independent
EE kernel state. SetDChain and its interrupt alias arm SIF0 destination-chain
reception; explicit complete peer batches can commit payloads and DMA status.
SetDma/Stat additionally submit checked logical batches to an explicitly bound
synchronous SIF1 peer and report real accepted completion. Raw channel 6 DMA
has a separate FIFO boundary; neither path synthesizes command/RPC replies.
This does not execute an IOP or process RPC. Peer ready flags start at zero and
require explicit peer writes; see the
[register-service contract](aot-runtime-abi.md#sif-communication-register-services).

Minimal IOP offline compilation and directory loading exist, while IOP execution,
module installation and scheduling remain deferred. The previous execution path,
separate B32 ABI and service inventory are preserved in the
[pending IOP document](pending/iop-execution.md). Missing SIF/module capabilities
remain explicit and cannot be replaced by successful stubs.

Detailed entry/return, exceptions, interrupt eligibility and retained-stack recovery are selected in the [exception and callback contract](exceptions-and-callbacks.md). Callback handlers are guest entry addresses. The scheduler must arrange a recoverable guest invocation/return frame and dispatch native or IR code; Runtime cannot call a guest integer address as a host C++ function pointer. Handler execution can modify memory/controller state, so it constrains region optimization at its observation boundaries.

The graphical Hello's first syscall at guest `0x0010113c` has encoded code20=0 and software selector r3=0x3c. SetupThread consumes GP, stack parameters, arguments and root entry from saved guest state; its returned stack value is later used by the startup code. Its binary payload, exact stack allocation and thread-state rules are deferred until that SDK fixture is in scope. The current serial Hello invokes only KExit (selector r3=4, exit code in a0/r4, encoded code20=0) after main returns. Its KExit/termination implementation is validated in the [startup](ee-startup.md) and [exit ABI](host-elf.md#termination-and-unloading). A test service returning a controlled value validates the bridge only, not full kernel compatibility.

Guest errors (invalid IDs, unavailable resources or failed file requests) use the selected guest ABI's results. Missing ReEmotion support is an Unsupported capability result. These must not be conflated into a plausible guest success/error code. The interrupted/interrupt-context API variants require explicit contracts; they cannot inherit blocking behavior blindly.

Exec actions need an explicit image policy. Runtime startup loads the EE custom host execution package, not the original PS2 ELF. Guest requests outside its available EE image set need a separately supported image/loading contract or an explicit capability diagnostic. Restricted [IOP module loading/start](iop-offline.md) is implemented. [EE capture and relative AOT](ee-code-capture.md) support reached dynamic code without Runtime re-lifting; broader executable formats remain outside that contract.

## Device and bus service inventory

**Current address policy:** Runtime uses the checked packaged RAM/scratchpad/
alias/MMIO views and approved startup TLBWI/ASID stages in the
[static mapping contract](static-tlb.md). Native execution and interpretation
share those rules and backing. General [dynamic TLB](pending/dynamic-tlb.md)
and full cache/fetch timing remain deferred; missing capabilities never authorize
invented mappings or successful effects.

**Current EE code policy:** Writes, including aliases and identical values, are
allowed. [Source guards and selection](ee-overlays.md) reject stale native
execution and interpret current bytes. [Mandatory capture](ee-code-capture.md)
retains reached interpreted code for later offline AOT without Runtime re-lifting.

**Scratchpad storage:** An independent 16 KiB host backing supplies both AOT
loads/stores and interpretation after checked address/range/access resolution.
Supported DMA paths share those bytes under their own addressing and completion
contracts. Scratchpad identity alone adds no service call or hardware-latency
wait. Full cache visibility remains separate; see the
[memory contract](static-tlb.md).

Device entries are D modules behind guest MMIO/FIFO/memory and scheduler events. A generic memory bridge request routes to a device using unit/address/width/transfer shape. Device names do not automatically become separate exported bridge functions. Register maps, masks, FIFO rules and bus transfer behavior need per-device specifications.

| Device/module | Main responsibilities | Connections and observation boundaries |
| --- | --- | --- |
| EE DMAC | Channel/control state, normal/chain transfers, tags, data movement, stalls, completion and interrupt conditions | Guest RAM/scratchpad, VIF0/1, GIF, IPU and SIF; transfer scheduling and code/shared-memory notifications |
| EE INTC and CPU interrupt delivery | Pending/masked controller lines and CPU eligibility | Device assertions -> event scheduler -> recoverable guest interrupt/handler entry |
| EE timers | Counter/control state and compare/overflow events under the clock profile | MMIO, interrupts and kernel timing/alarm behavior |
| EE serial debug transmitter | SIO_ISR status reads and ordered byte writes to SIO_TXFIFO; a declared debug sink/profile | Initial [serial Hello self-test](homebrew.md#ee-serial-hello-reemotion): B32 reads at `0x1000f130`, B8 writes at `0x1000f180`; synchronous debug TX is always ready (SIO_ISR=0), output is capped at 1 MiB with pre-effect failure; separate from IOP SIO2 and kernel _print; full UART behavior remains unimplemented |
| VIF0/VIF1 | FIFO/command processing, unpack/data movement, VU memory/control and synchronization | DMA/CPU input, VU execution and VIF1 graphics forwarding |
| VU0/VU1 | Canonical registers, microprogram/data storage, pending results, execution ownership and completion | EE COP2, VIF, scheduler, shared storage and VU1 graphics effects; restricted synchronous VU0 execution is implemented; other unit/pipeline modes remain extensions |
| GIF | Graphics packet/path state, arbitration, transfers and GS submission | CPU/DMA/VIF/VU paths; packet acceptance is separate from display completion |
| GS | Register/VRAM state, drawing/transfer semantics, display scanout and interrupt/CSR behavior | GIF/register operations, video events and host presentation backend |
| IPU | Command/FIFO/bitstream processing and guest-visible decode results | DMA input/output, status reads, availability and interrupts |
| SIF and interprocessor bus | EE/IOP registers, packet/data transport, handshake and completion | Both CPU contexts, DMA, interrupt state and optional higher-level RPC providers |
| Deferred IOP core and devices | See the [pending IOP scope](pending/iop-execution.md); no active implementation requirement | SIF/peripheral dependencies remain explicit support gaps |
| SIO2 / controller / memory-card path | Serial command/response behavior and selected peripheral models | IOP DMA/interrupts, input state, persistent guest storage and command completion |
| SPU2 / sound path | Register/sample-memory/voice behavior and transfers | IOP-side accesses/DMA, audio events and host audio backend |
| CD/DVD subsystem | Disc/media commands, results/status, transfer completion and applicable drive/mechanical-control behavior | IOP modules, interrupt/DMA paths and read-only/recorded media backend policy |
| USB controller and devices | Guest controller transactions plus configured console peripherals | IOP memory/interrupts, input/device models; optional per-profile capabilities |
| DEV9-associated expansion devices | Configured network/storage interface behavior, transfers and completion | Applicable console expansion profile, IOP and host storage/network providers; optional |
| Other console MMIO/boot controls | Explicitly documented serial/debug, boot/ROM and miscellaneous registers for the selected console | Register availability and errors; no catch-all “unknown register succeeds” handler |

The device set is a standard-console responsibility map, not a declaration of complete hardware implementation. Retail model/firmware profiles determine which optional devices and registers exist. Namco-specific board/media/input modules remain outside this map.

The selected BIOS strategy provides Runtime HLE for kernel/standard service interfaces. SIF RPC, LOADFILE/IRX handling, file I/O and device libraries need explicit built-in providers or supported guest modules with defined interfaces. They are not universally direct EE syscalls. An HLE provider must declare protocol IDs, guest-memory buffers, completion/event behavior and errors. Intercepting a guest SDK function merely because its symbol is known is not an implicit service selection.

The [GS rendering/presentation backend](gs-vulkan.md) is deferred. Current EE validation is headless; GS/device responsibilities below remain requirements for later graphics compatibility, not implemented stubs. GS host rendering, audio output, disc/file access and input collection are backend responsibilities behind device/provider interfaces. They consume guest-defined state/results. A host text-drawing API cannot stand in for Hello's guest graphics path without a separate proven substitution contract.

## Internal Runtime coordination inventory

| Logical service | Owner and responsibility | Interaction with bridge |
| --- | --- | --- |
| `context.manage` | Own unit/thread contexts, readiness and canonical recovery state | Keeps the origin context alive through operation completion and retirement |
| `runtime.maintain` | Common internal time/event maintenance for stateful service interfaces | Runs as part of existing BIOS/kernel, MMIO, synchronization and wait calls; not a separate mandatory AOT import |
| `scheduler.advance` | Advance relevant units and due events under the selected profile | Used by service waits, device observations and kernel scheduling |
| `scheduler.select` | Select runnable context, resume a compatible retained EE fiber or choose a valid native/IR entry | Own scheduler stack; ordinary switches preserve live stacks, actual discarded frames cannot supply recovery |
| `operation.complete` | Own operation tokens, captured buffers/results, completion and cancellation rules | Prevents duplicate effects and double accounting; publishes results to the origin only |
| `interrupt.route` | Record source assertions, controller state, eligibility and permitted delivery | Invokes an architectural exception/guest callback at a recoverable point |
| `callback.dispatch` | Construct guest handler invocation/return and enforce its unit/ABI/profile | Resolves guest callback PC through normal execution selection |
| `memory.track` | Mapping/storage aliases, visible writes, observer dependencies and fast-path generations | Coordinates CPU/device/DMA access and watched direct writes |
| `code.validate` | Native/IR source dependencies and context/mapping/profile compatibility | Checks entries/returns and revokes stale translated regions |
| `code.relift` | Fetch current guest-visible instructions, decode/lift bounded IR and verify it | Fallback source when no matching valid IR/native exists; emits no host instructions |
| `ir.execute` | Execute canonical IR using shared state/services/helpers | Provides interpreter fallback and independent region reference execution |
| `capability.resolve` | Report opcode, suboperation, kernel/device/provider/profile support | Keeps unsupported semantics distinct from guest errors and package corruption |

The execution model remains a Wine-like loader and interface compatibility Runtime. Stateful entry performs required time/event maintenance; accounting and effects are recorded once. The newly selected [EE clock design](ee-clock.md) adds block/control-flow count reporting and frame-budget waits after VU instruction support. This supersedes the earlier prohibition on block/backedge accounting; implementation is pending. Timer/event progression remains separate from host frame pacing. No host-signal preemption is required. Guest callbacks, interrupts and thread changes retain explicit stateful contracts; MMIO cannot perform hidden CPU handoff. See [Runtime entry maintenance](aot-runtime-abi.md).

Runtime may coordinate units on one host thread initially. Host threads are an implementation choice; they do not remove guest event ordering or storage-visibility requirements. A scheduler operation can advance only the subsystems relevant to an observation rather than indiscriminately draining every device.

## Pure semantic helper inventory

H helpers use explicit raw-value inputs and return computed results/flag deltas. They have no device effects, scheduler changes, guest-address dereferences or hidden context mutation. An arithmetic helper can still produce guest flag data; applying that data to architectural state remains an executor/retirement responsibility. A future helper needing machine observation must move to an appropriate stateful contract.

EE/VU numerical helpers may implement the selected [approximate floating-point profile](ps2-ir.md#approximate-floating-point-execution) using host arithmetic. Hardware bit identity is not required; the helper and native fast path must declare compatible numeric, special-value and flag policies.

| Helper family | Explicit computation | State publication |
| --- | --- | --- |
| `value.integer` | Width/extension/shift/compare rules and guarded multiply/divide special cases | Executor applies GPR/accumulator writes and preserved bits |
| `value.mmi` | Lane counts, packing, permutation, saturation and accumulator-derived results | Executor applies specified B64/B128 destinations |
| `value.ee_fpu` | Profile-specific raw B32 arithmetic/conversion/comparison and FCSR deltas | Executor publishes result/current/sticky flags at an equivalent boundary |
| `value.vu_numeric` | Profile-specific vector/component arithmetic and MAC/STATUS deltas | Stateful VU execution schedules/publishes results; helper itself does not wait or update Q |
| `value.merge` | Compute selected-byte register results/store payloads from explicit bytes and old value | Actual read/write, faults and device byte-enable behavior remain memory services |

These families can be inlined or called through versioned host helper bindings. They are not mandatory Runtime calls for every arithmetic instruction. Helper ABI/profile compatibility must still be declared in the host execution package. Numerical algorithms and opcode contracts remain in the IR document.

## Package lifecycle and optional tools

| Logical service | Boundary | Responsibility |
| --- | --- | --- |
| `package.bind` | L | Validate host package, ABI/profile/capability requirements, guest images, relocations and service/helper imports |
| `machine.initialize` | L | Create configured storage, units, devices and boot/context state from declared package/profile inputs |
| `machine.run` | L | Enter the scheduler and return explicit stopped/failed/host-control outcomes |
| `machine.reset` | L | Reset the declared scope, revoke contexts/entries/pending work safely and establish profile-defined state |
| `machine.shutdown` | L | Stop owned work and release backend resources; guest Exit does not implicitly terminate the host process |
| `debug.observe` | T | Optional controlled checkpoint/snapshot/breakpoint and trace export through consistent state |
| `debug.modify` | T | Optional explicit edits with context/mapping/code invalidation and event coordination |
| `validation.compare` | T | Compare independent reference/optimized execution at observation/recovery boundaries |

Package binding and reset are required lifecycle responsibilities. Save states, full remote debugging and tracing are optional tooling designs; they need not become mandatory guest bridge imports. Ordinary product execution does not depend on Play! or its debugger.

## Hello ReEmotion evidence and priorities

The current ELF's whole-EE inventory and initial image are recorded in [PS2 IR baseline evidence](ps2-ir.md#baseline-executable-and-evidence). The following observations are local static/reference evidence, not a complete dynamic Runtime-call list.

| Evidence | Services implicated | Coverage limitation |
| --- | --- | --- |
| `__start`, BSS range `[0x00297b80,0x002b20d0)` | RAM/image initialization, writes and startup boundary snapshots | Bulk clear/elimination is allowed when observation equivalence is proven |
| SYSCALL at `0x0010113c`, selector r3=0x3c | `cpu.syscall`, `kernel.thread.bootstrap` | First service known from startup; real SetupThread behavior remains to be implemented |
| Linked SetupHeap/EndOfHeap, thread and semaphore wrappers | Kernel heap/thread/semaphore families | Symbol linkage proves availability in the ELF, not runtime invocation |
| Linked SIF DMA/RPC and IRX-loading routines; 20 embedded IRX images | SIF, IOP/module providers, memory visibility and completion | Which modules/services first-frame execution actually uses requires tracing |
| CACHE suboperations 0x10/0x14/0x18 and COP0 accesses | Cache/tag, translation/interrupt state and dependencies | Static instruction presence; service suboperations must be validated independently |
| GS store at `0x0013ed2c`, EA `0x12000090` | `memory.write`, GS state | One observed static access site, not a full graphics backend specification |
| Vsync poll at `0x00101798`, EA `0x12001000` | `memory.read`, GS/video events and synchronization waits | Play! sampled this PC and displayed Hello; no complete instruction/service trace exists |
| QMTC2/VDIV/VWAITQ/VMULQ/SQC2 in a linked driver | VU0 macro/readiness, pure VU helpers and memory write | A static requirement for whole-EE coverage; not established as part of the displayed-frame trace |

Implementation priorities:

| Stage | Required service subset | Acceptance |
| --- | --- | --- |
| P0: bootstrap bridge | Package binding, context/image setup, basic RAM, explicit startup test boundaries, target dispatch/fallback, syscall trap and a controlled SetupThread test service | Native startup reaches syscall; inputs are correct; Runtime changes are visible on continuation; optimized/reference boundary results match |
| P1: real startup and Hello frame (implemented within profile) | Thread/heap behavior, traced kernel/SIF/IOP dependencies, cache/COP0 operations, DMA/GIF/GS/video events and required arithmetic helpers | Original SDL Hello complete images, real native execution and current-byte interpretation; capability gaps remain explicit |
| P2: broader console compatibility | Remaining kernel families, CPU operations, VU/IOP execution coverage and configured peripheral/media services | Self-test programs for each service/profile; capability and dynamic coverage reports |

P0 and the restricted P1 integration have execution coverage. The functional GS
programme is accepted, while its GIF multi-path inputs and wider devices remain
separate work. Current priorities are in the [game-startup roadmap](pending/game-startup.md).
Homebrew success does not establish commercial-game startup; services absent
from the implemented profile remain explicit gaps. No stage includes Namco
arcade support.

## Remaining service-specific contracts

1. Which EE kernel profile and guest-visible compatibility structures are supported first; IOP profile/module choices remain deferred, and how do installed guest handlers override their routes?
2. What are the exact read/write sets, outputs and completion points for SetupThread and subsequent traced services?
3. Which next stateful exports need a new request layout, and which operations remain scheduler/internal responsibilities? Individual loader-bound imports and optional dynamic dispatch are already selected.
4. Which guest buffers are captured on acceptance, and which remain shared until completion?
5. How do profiles declare memory/clock/device visibility and optional provider capabilities?
6. Which exact helpers and required service suboperations are included in the first provider capability set? Import/layout versions and eager binding already follow the selected ABI/container contracts.

For each selected service, the next design step is its explicit binary input/output schema, allowed action/progress combinations, retirement ownership, generation changes and independently checkable boundary tests. The catalogue's labels are not a substitute for these definitions.

## Sources and reference roles

- [EE Core Instruction Set Manual, version 6.0](https://docs.alexrp.com/mips/ee_insns.pdf): architectural traps, COP0/cache/barrier behavior, and references to coprocessor operations. Instruction-level semantics are consolidated in the IR specification.
- [EE Core User's Manual, version 6.0](https://github.com/DarrenRainey/PS2-Programming-Docs/blob/master/EE_Core_Users_Manual.pdf): CPU state, addressing, interrupts and exception ownership.
- [PS2SDK syscall wrappers](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/src/kernel.S) and [syscall selectors](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/syscallnr.h): guest trap routing, including negative interrupt-context selectors; cross-checked against the linked Hello wrappers.
- [PS2SDK kernel declarations](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/kernel.h): representative guest kernel APIs; the locally installed declarations were inspected at `$PS2SDK/ee/include/kernel.h`.
- [PS2SDK SIF DMA declarations](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/sifdma.h) and [LOADFILE declarations](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/loadfile.h): guest DMA descriptors and module/RPC interactions; APIs are not automatically host bridge imports.

- [Deferred IOP references and service discussion](pending/iop-execution.md): IOP library/module contracts are outside current implementation scope.

The local Play! EE/IOP/device source is secondary behavior-comparison material. It helps locate observations and existing approximations; its HLE choices, service numbers and module architecture are not adopted as ReEmotion's design. Hardware details and guest API mappings must be checked against primary documentation and the selected console/kernel profile before implementation claims.

## Implemented synchronous VU0 services

The eight restricted homebrew fixtures use EE CTC2/CFC2/VCALLMS through explicit
context-free exports 10–12. CCR28 reset accepts 0/2, CCR29 reports busy, and VCALLMS
finishes current uploaded microcode before returning. Their detailed contracts,
state-preserving reset and terminal partial-failure semantics belong to
[VU execution](vu-execution.md#synchronous-ee-upload-and-vu0-services); signatures
and exact eager-binding requirements belong to the [ABI](aot-runtime-abi.md#synchronous-vu0-service-abi).
Fixed MicroMem/DataMem accesses use shared ordinary backing, separate from MMIO.
This implementation does not provide async VU, VIF/DMA or full pipelines.
