# EE exceptions, interrupts and guest callbacks

> The implemented synchronous HLE interrupt profile below takes precedence over the broader exception/callback proposals. Architectural exception routing, alarm adapters, and nested or blocking callbacks remain design work.

This document records the implemented restricted profile and broader selected
exception/callback design. Architectural exception execution is not implemented.
IOP exception/module behavior is [deferred](pending/iop-execution.md).

## Implemented synchronous interrupt profile

Container 3.25 requires Machine layout 4 and signature 23
`reemotion_ee_interrupt_v1(machine*, shared_cpu*)` when referenced.
EeThreadPass discovers constant AddIntcHandler/AddDmacHandler targets from
lowering facts and records role 3 native startup roots. Unknown targets on a
modeled registration path fail compilation. PackageMetadataPass retains the
stage-qualified roots in the existing guest layout 3 entry table. This does not
discover all SDK-installed hooks or admit arbitrary fresh native PCs.

EeQuotaPass selects the ordinary-inline C event quota helper for modules with
discovered handlers. It charges original work and calls the clock as usual;
after a successful exhausted boundary with a normal outgoing continuation, or
an eligible pending controller hint, it publishes that exact PC/register state
and calls signature 23. Under budget with no eligible pending line, no CPU
handoff occurs. Device synchronization maintains the Machine's pending lines;
CPU masking does not clear them. Re-enabling IE/EIE or IM2/IM3 makes them eligible
at the next normal committed boundary, without a clock call or synthetic cost.
Failed prefixes, unfinished slots and full-width indirect
dispatch tuples do not deliver callbacks. MMIO only updates device state.
Raw/canonical interpretation performs the same explicit post-commit delivery
when its execution owner supplies the interrupt provider.

Eligibility requires IE/EIE, clear EXL/ERL, the appropriate CPU IM2/IM3 bit and
controller pending/mask state. DMAC causes are processed high to low before
INTC causes low to high. The controller snapshot is acknowledged per cause
before its ordered handler chain; a signed-negative B32 result stops that chain.
Registration generations prevent removed/reused IDs from invoking stale
snapshots. New registrations wait for a later selection.

The single owner retains the outer native/provider frame on its thread's host
stack and invokes a separate 832-byte CPU copy on that stack. Blocking and nested
callbacks are unsupported, so no independently parked callback fiber or
persistent asynchronous InvocationFrame is required by this profile. The
callback uses the reserved final 4 KiB RAM page as its independent guest stack;
image/thread overlap and protection are checked before acknowledgment.
Its guest RA is the explicit return gate `0x01fffffc`, recognized only while an
interrupt invocation is active, after JR's full target and slot complete. There
is no fabricated instruction at the gate or guest-PC-to-host-pointer cast.

Arguments are cause/channel in r4, registered argument in r5, interrupted guest
address in r6 and captured GP in r28. Entry clears IE/EIE and KSU for kernel
execution. Return restores the interrupted GPR/control/HI/LO/SA/FPR/FCSR and
original COP0 Status, while retaining service sequencing, memory/device effects,
cost and nonblocking ready-queue changes. Only then may scheduling switch threads.
Mapping identity/stage, ASID and provider bindings must remain compatible.

Handler2's `addr` is the published guest continuation PC captured once before
controller acknowledgment and shared across the selected INTC/DMAC chains.
Sign-extend its B32 value into r6.low 64 and clear r6.high 64. It identifies the
next uncompleted guest instruction at the supported committed boundary, not a
host instruction, CPU record, instruction buffer or callback entry. No EPC
register or architectural exception entry is synthesized. The value has no host
pointer lifetime; dereferencing it still requires ordinary guest access checks.
Callback clobbers cannot change another handler's captured value or the outer
CPU. A pending event raised during a handler is selected on a later delivery.

During idle delivery no guest instruction is running. This HLE profile passes
zero, matching its absent user-thread identity; it does not pass a blocked
syscall's PC or invent an idle BIOS instruction. This explicit idle convention
is not evidence of a hardware or BIOS idle EPC. A guest requiring architectural
idle/kernel exception addresses remains outside the profile.

Supported callback services are explicit iWakeup/iCancelWakeup/iRotate,
iSignal/iPoll, interrupt controller masks, SIF interrupt aliases,
handler registration/removal and GetThreadId. Ordinary blocking services and
KExit are rejected before effects. A handler that fails or misses its return
gate terminates the enclosing execution; acknowledged DMA/device effects and
committed guest writes cannot be replayed through fallback.

The serial `hello-reemotion-interrupts` fixture exercises real Timer0 and
H-SYNC Timer3 compares and fromSPR completion, ordered handlers, negative return, captured arguments/GP,
data visibility, register clobbers and acknowledgments. Native/auto require no
EE fallback; raw and canonical execution provide independent comparisons.
Timer3 prints the actual COUNT and checks its independent expected value 3,
INTC12, argument, GP, interrupted address and acknowledgment. A retained-stack
test additionally checks its exact external deadline and idle wakeup without
retiring synthetic guest work. This does not invoke kernel SetAlarm.
The real SDK startup fixture additionally requires multiple Timer2 overflows
and monotonic GetTimerSystemTime, exercising its compiled TimerHandler_callback
and the pending transition across DIntr/EIntr. SDK SetTimerAlarm additionally
exercises TimerHandler_callback, AlarmHandler and a rescheduling application
callback. It checks ID/argument, scheduled times, actual-time bounds, interrupt
masking and cancellation without an IOP peer. Callbacks additionally check that
`last_pc` lies in guest executable text during runnable execution and is zero
while idle. Additional alarms signal a semaphore and wake a sleeping thread
while all EE threads are blocked. The scheduler advances idle time through the
shared clock, then uses the same explicit interrupt invocation on the retained
provider stack. Its private callback frame clears delayed control without
changing the outer syscall tuple. Direct wait adapters synchronize only the
service sequence; stale shared GPRs are not syscall parameter sources.
The uploaded kernel SetAlarm/ReleaseAlarm hooks have masked allocation and
cancellation coverage through explicit caller SP/GP. Scoped Timer3 delivery now
executes their admitted Intc12Handler, user trampoline and ResumeIntrDispatch
bytes, including its private EPC/Status/ERET transitions. Application callbacks
retain the real trampoline RA and use native roots first. Missing required
installed entries reject before acknowledgment; failures after committed work
are terminal and never replay the dispatcher. Rescheduling and idle WaitSema
wakeup have separate real-SDK fixture checks. See
[kernel helpers](aot-runtime-abi.md#guest-installed-scalar-kernel-helpers).
This is not general architectural vector/ERET execution, general Alarm support, nested
interrupts, IOP/SIF protocol completion or SDL presentation.

## Distinct transfers

| Transfer | Trigger | State and return rule |
| --- | --- | --- |
| Synchronous architectural exception | Faulting guest fetch/operation or an unhandled architectural trap | Materialize fault state, update the applicable COP0 fields, select guest exception routing; return through architectural exception semantics |
| HLE syscall | Recognized EE kernel service | Decode the saved guest ABI, execute the Runtime implementation; complete/return through Action and Progress |
| Device interrupt | Eligible pending guest interrupt at an explicit Runtime boundary | Enter interrupt routing; preserve interrupted continuation under the selected kernel profile |
| Kernel interrupt/alarm handler | A registered guest handler selected by HLE interrupt routing | Invoke guest code with a kernel callback frame and typed return gate |
| Ordinary library callback | Completion/notification specified by a service | Invoke using that service's guest function ABI; blocking/reentrancy rules are per service |
| Unsupported operation or host failure | Missing capability, corrupt package or implementation failure | Explicit support/failure diagnostic; never invent a guest exception or success |

A host call to a Runtime function and a guest call to a handler are different operations. A guest integer PC is resolved to validated native or IR execution, never cast to a host function pointer. Host signals are not the timer or scheduler mechanism.

## Where events can enter

Existing stateful Runtime interfaces are event-observation boundaries: syscall, MMIO, synchronization and resource waits. Runtime publishes already completed work once, updates relevant timer/device state, processes queued input/completions and decides whether an interrupt/callback is due. Host input collection can run independently and enqueue events with synchronization; it cannot edit an executing EE context.

The implemented [EE clock design](ee-clock.md) uses weighted block/control-flow accounting and exhausted-frame waits in native and IR execution. Pure native loops report committed work through the quota helper; only exhaustion calls the bound Runtime clock. Timer/VBlank pending events exist; VU time conversion remains unimplemented. Counting or sleeping alone does not deliver a CPU interrupt: the implemented profile uses an explicit CPU import after successful exhaustion and precise continuation publication. No arbitrary host-PC interruption or signal takeover is selected, and no hardware-cycle interrupt latency is currently promised.

A boundary has two explicit phases:

1. Before an operation starts: state identifies the uncompleted guest instruction. A synchronous validation failure is reported here without its memory/device effects.
2. After completion: publish the result, retire once, update the successor/control tuple, then deliver eligible asynchronous events. Interrupted PC is the next uncompleted instruction, not the PC of a completed syscall/MMIO transaction.

An internally suspended operation can service events while it waits; its token and completion ownership survive handler execution. Merely accepting an asynchronous transaction is not the same as completing its guest result. Every service declares which phase its wait belongs to. Pure helpers do not secretly invoke handlers.

## Synchronous exceptions and precise state

The lowering backend must provide a recoverable state at every possible architectural fault. It can prevalidate a proven-safe region or emit a materializing slow path; this does not require storing a context per guest instruction. Earlier observable operations remain committed. The faulting operation does not write its normal destination or retire. Do not move an irreversible MMIO effect ahead of a check which could fault that instruction.

Exception inputs are captured before any handler modifies state:

| Input | Meaning |
| --- | --- |
| Origin | Context ID, lifecycle/control generation, originating guest thread ID |
| Instruction | Guest PC, raw instruction, unit and source binding/generation |
| Control | Normal/delay mode, owning branch PC, captured successor and full indirect target |
| Fault | Exception class, access kind/width, effective virtual address, coprocessor number where applicable |
| Completion | Operation sequence/token, progress, result publication and cost watermark |

These are Runtime-owned fault/invocation records; they are not a new unversioned disk IR format. Address translation must identify the architectural fault class: alignment, translation, permissions, bus/device access and legal encoding are distinct. A legal operation absent from ReEmotion is Unsupported, rather than ReservedInstruction. Raw `__int128` host signed overflow or an x86 divide trap must never determine guest fault behavior; lowering explicitly handles guest arithmetic cases.

For EE level 1, record Cause.ExcCode and applicable fault-address/coprocessor information. With EXL clear, save the fault PC in EPC, or the owning branch PC for a delay-slot fault and set BD accordingly, then enter EXL. With EXL already set, preserve EPC/BD and use the common-vector rule. Relevant address exceptions update the documented address/TLB fields, rather than assigning BadVAddr for every exception. These rules and interrupt gating are specified in the [EE Core User's Manual v6, sections 3.2 and 4.1](https://github.com/DarrenRainey/PS2-Programming-Docs/blob/master/EE_Core_Users_Manual.pdf).

The routing table uses the selected machine/kernel profile and COP0 state:

| Level 1 route | Normal vector | Bootstrap vector |
| --- | --- | --- |
| TLB refill with EXL clear | `0x80000000` | `0xbfc00200` |
| Common | `0x80000180` | `0xbfc00380` |
| Interrupt with EXL clear | `0x80000200` | `0xbfc00400` |

BEV selects the bootstrap alternative. Level 2 Reset/NMI/debug/performance-counter routing uses separate ErrorEPC/ERL/BD2 semantics and is a separately declared implementation capability. Do not model it as a level 1 interrupt. ERET selects the applicable saved return PC and clears the corresponding exception level; it is not an ordinary delayed JR and does not implicitly add 4 to EPC. Instruction details are checked against the [EE Core Instruction Set Manual](https://docs.alexrp.com/mips/ee_insns.pdf), not inferred from x86 behavior.

ReEmotion's BIOS HLE owns default kernel routing. A registered SetVTLBRefillHandler, SetVCommonHandler or SetVInterruptHandler affects its declared vector slot under the kernel compatibility profile; this is not arbitrary symbol-name replacement. If a program supplies a raw vector handler, execute the handler as guest code through a valid entry or IR. Default HLE handling must implement a supported documented outcome, or report an unhandled guest exception with its state. It must not skip the instruction, endlessly retry it or assume original BIOS code is present.

A recognized HLE syscall can use its direct service adapter without executing a BIOS exception prologue/ERET. The service profile must specify any guest-visible COP0 effects and custom-syscall-handler precedence. A SetSyscall override points to guest execution and requires a declared invocation contract. Unknown services produce a capability diagnostic; forwarding to a fake BIOS is not fallback.

### Delay-slot fault example

```text
branch at 0x1000 has captured successor 0x2000
load at 0x1004 faults before its destination/memory effect
fault tuple: pc=0x1004, branch_pc=0x1000, InDelaySlot=1
exception entry: EPC=0x1000, BD=1 (if EXL was clear)
```

A raw handler can repair the mapping and return to EPC, deliberately retrying the branch and delay instruction, or change EPC to another valid target. Handler code controls that architectural return. Do not automatically use 0x1008 or the old native continuation. A handler choosing to emulate/skip the fault must account for branch semantics itself. On ERET, materialize the resulting guest state and dispatch; v1 does not resume the failed native call in place. Handler register and memory changes survive unless its own ABI explicitly restores them.

## Host exit and continuation protocol

Synchronous fault glue returns GuestFault with NotStarted for the failing operation. Generated epilogues propagate the nonlocal exit through retained AOT frames and return to the scheduler, using the [native entry-exit contract](host-elf.md#native-entry-and-explicit-exit-contract). The scheduler then enters the selected exception handler. No C++ exception unwinds AOT frames, and no arbitrary host signal context is resumed as guest state.

For ordinary interrupts/callbacks at an existing imported call, the original call can remain suspended. Its host stack and origin context stay pinned. A handler executes on a separate scheduler-managed host fiber; after handler completion the original call resumes only if its control tuple, lifecycle and native dependencies remain compatible. Otherwise the still-mapped return glue issues Dispatch and explicitly exits the old AOT chain. The glue must not execute guest semantics from invalidated source code.

A changed register value alone is compatible when the continuation accepts it through reload. A changed guest PC, control mode, unit binding, terminated origin or invalid native dependency is not compatible. Recheck at the call return and at any enclosing generated guest-return continuation before executing guest work. Continuing host epilogues to dispose frames is safe; continuing stale translated guest instructions is not. Providers/mappings remain pinned until all relevant frames have exited.

## Interrupt selection and acknowledgment

Maintain pending device causes separately from their delivery records. Eligibility requires the relevant pending/mask state and EE interrupt-enable conditions; EXL/ERL or disabled IE/EIE prevent ordinary interrupt delivery. Masked pending causes remain pending. Device status reads, mask writes and acknowledgment follow their device contracts. A host input event is not itself an EE interrupt until the emulated controller/service produces one.

Assign a monotonic Runtime event ID plus device/source generation. Selection captures the cause and handler registrations. Completing one invocation prevents replay of that same delivery record; a still-asserted level source may legitimately create a later delivery after re-evaluation. Acknowledging a device source, acknowledging the CPU interrupt and marking a callback invocation returned are distinct operations.

The initial HLE interrupt profile follows Play!'s handler-list model as a **compatibility reference**: INTC handlers are selected by cause; DMAC handlers by channel; saved guest GP and registered arguments accompany invocation; a signed-negative handler result ends the corresponding chain. Its implementation also acknowledges controller causes before its handler loop. ReEmotion must specify and test acknowledgment timing per device/profile, rather than treating this reference as a universal Sony guarantee. See Play! PS2OS handler assembly (`Play!/Source/ee/PS2OS.cpp`). Callback order/next insertion, handler 2 arguments and reentrancy need exact per-service adapters.

Initial HLE interrupt execution is non-nested for ordinary maskable interrupts. Events arriving during a handler remain queued/pending. A guest explicitly re-enabling nested delivery requires a supported nested kernel profile; do not silently recurse on the host stack. Synchronous faults inside a handler still follow architectural EXL rules. Preserve the original outer invocation record for diagnostics and require supported fault routing; an unsupported nested-fault path stops explicitly.

## Guest callback arguments and return gates

Registration stores a guest entry, declared prototype/service ID, guest argument values, captured GP where required, registration generation, and owner/lifetime. Guest pointers remain guest integers. Validate executable fetch at invocation, and revalidate source identity rather than trusting the registration-time native address.

| Callback family | Confirmed interface shape or required adapter |
| --- | --- |
| AddIntcHandler / AddDmacHandler | Signed32 handler(cause/channel); publish argument in guest r4; interpret the low 32 return in r2 as signed |
| Handler2 variants | r4/r5 contain cause/channel and registered arg; r6.low 64 contains the sign-extended published B32 continuation, or zero during HLE idle; it is a guest address value, never a host pointer |
| SetAlarm / iSetAlarm | void handler(s32 alarm_id, u16 time, void* common); r4/r5/r6 with profile-defined integer extension; retain registered guest common |
| Raw exception vector | CPU exception entry state, not an ordinary r4-based function prototype; returns through ERET |
| Library completion callbacks | Use that library's declared argument/return ABI; do not infer it from interrupt or syscall conventions |

The prototypes above are checked in the installed [PS2SDK kernel header](https://github.com/ps2dev/ps2sdk/blob/329e2bb43287e16af16c4dde1c614e2662c24468/ee/kernel/include/kernel.h). Handler2's EPC-valued argument also has bounded local kernel-disassembly evidence in the source index. The synchronous adapter above does not establish every BIOS's kernel side effects, exception latency, idle EPC or kernel SetAlarm behavior. Other callback families require their own verified adapter rather than invented argument values.

For an HLE function callback, establish the guest ABI stack in guest memory, set its arguments/GP and put a **Runtime-owned guest return gate** in r31. Its host fiber stack is independent. The guest gate occupies a reserved kernel-profile address range, with explicit fetch/dispatch semantics; loader-installed guest images cannot overlap it. Package guest permissions and profiles account for this reservation. Gate PCs are guest addresses managed by Runtime, never host addresses embedded in guest RA.

A normal JR r31 completes its delay slot before gate recognition. The gate validates the active invocation ID/type, captures guest return values and returns InvocationReturn to the scheduler. It does not increment the interrupted PC or repeat the originating service. A raw exception handler uses ERET and never this function-return gate. Wrong gate/type, an absent active frame or an invalid fetch is diagnosed under the applicable guest/control contract, without accidentally completing another callback.

## Invocation frame and scheduler ownership

Use a Runtime-owned InvocationFrame; do not store its persistent identity only in host stack locals.

| Field group | Required contents |
| --- | --- |
| Identity | Nonzero invocation ID, parent ID, originating guest thread/context ID and lifecycle generation |
| Trigger | Event ID/device generation or originating service sequence/token; callback kind and registration generation |
| Entry | Guest PC, profile/prototype ID, captured GP/arguments, selected source binding |
| Preservation | Interrupted context snapshot and control tuple, required guest ABI preservation set, unit-state binding |
| Continuation | Parent fiber, saved control/code/mapping generations, completion/retirement watermark |
| Execution | Handler context/fiber, host stack/native/provider pins, running/parked/returned/abandoned state |
| Result | Captured guest return values and exact-once publication/chain decision |

State transitions are Prepared -> Active -> Returned, with optional Active <-> Parked and terminal Abandoned. Returned/Abandoned cannot re-enter. Failed preparation produces no handler execution or originating-operation replay. Registration removal prevents future selections; an already active invocation pins its descriptor until its profile-defined completion/cancellation. Check generations before invoking a queued, removed or replaced handler.

A callback fiber is **not a new PS2 thread**. It is an execution frame associated with a guest thread or kernel interrupt context. GetThreadId and interrupt-context checks use that declared guest identity, not a host fiber ID. At most one EE execution context is active. Runtime installs/restores active identity at every fiber activation. Separate callback contexts can share guest RAM/devices and machine COP0/VU state without making those objects thread-private.

For HLE interrupt callbacks, keep an interrupted-context snapshot, execute the handler under kernel interrupt rules and restore the interrupted register/control state promised by that kernel profile on return. Shared memory, device acknowledgment and ready-queue changes remain committed. A software callback uses its ordinary function ABI: restore its declared callee-preserved state and propagate declared return/output effects; it does not unconditionally discard all guest register changes. Raw exception handling uses the architectural context directly and must not restore a pre-fault register snapshot over the handler's edits.

Blocking thread APIs are prohibited in interrupt callbacks except explicitly supported nonblocking/i-prefixed variants. Enforce the selected guest error or an explicit compatibility gap; never turn SleepThread into a host wait while EXL delivery is active. A permitted iWakeupThread can change ready queues, but switching to another guest thread occurs after leaving interrupt context. The parent fiber may remain suspended if another thread is selected then.

An ordinary callback may block only if its service contract allows it. Its parked leaf frame stays associated with the originating guest thread, and the scheduler resumes that leaf before its parent call can return. It is not independently runnable as another guest thread. A callback making the same service recursively must obey that service's reentrancy/ownership contract; persistent tokens distinguish accepted operations. Disallow or explicitly support a recursive operation rather than overwriting its parent's request.

## Completion, errors and lifetime

A completed service result and its device effects are published once before any following asynchronous invocation. Callback execution does not rewind RAM or reissue DMA/MMIO. An operation accepted before a blocking callback remains owned by its origin even if another guest thread runs. Use its token to complete it after wakeup; never select the destination through the current active thread pointer.

Thread termination/restart abandons associated guest continuations and removes runnable invocation frames. Cancel only operations whose service supports cancellation; accepted irreversible device work is drained or reported with its actual completion state. Disposal runs on the scheduler stack after the target stops executing. Release host stack/native/provider pins after all frames and outstanding operations cease referencing them. Generation checks prevent an old alarm/completion from writing into a reused thread ID.

Host failures preserve any already committed completion status. Catch Runtime implementation exceptions within the host service; convert them to HostFailure without unwinding generated code. An unexpected SIGSEGV/SIGILL or host stack overflow is an implementation/process diagnostic, not automatically AdEL/RI. Guest memory faults come from explicit translation/validation semantics.

## Worked execution flows

```text
Completed syscall -> retire once -> pending interrupt selected
    parent imported call suspended with retained host stack
    HLE interrupt fiber invokes registered guest handler (native or IR)
    handler JR/slot -> typed return gate -> restore interrupt context
    update ready queues -> resume parent when eligible
    validate continuation -> return Completed/Resume -> reload -> continue
```

```text
Same flow, but handler modifies guest code used by the parent
    device result remains Completed
    handler return invalidates parent native dependency
    parent call returns Completed/Dispatch through safe mapped glue
    epilogues exit the AOT chain -> scheduler chooses valid IR/new entry
    completed syscall is not issued again
```

```text
Synchronous load fault -> NotStarted/GuestFault -> exit AOT frames
    COP0 exception entry -> guest raw handler through native/IR
    handler repairs mapping and ERET -> dispatch from selected return PC
    faulting load may retry; earlier completed device operations do not
```

## Acceptance tests and remaining work

| Case | Required observation |
| --- | --- |
| Normal and delay-slot load/store faults | Correct fault PC/EPC/BD, no failing destination/write commit |
| Fault while EXL is set | Outer EPC/BD preserved; correct nested/common routing |
| ERET with unchanged/edited saved PC | Valid fetch/dispatch; no automatic pc+4 or failed-call Resume |
| Masked interrupt, later enabled | Pending retained, delivered only at eligible Runtime boundary |
| Timer or input arrives during pure native loop | Queue remains coherent; no forced AOT interruption |
| Completed MMIO/syscall followed by handler | One device effect, one result/retirement/cost publication |
| JR return gate with side-effecting delay slot | Slot commits once before InvocationReturn |
| Native entry missing/stale for handler | Independently valid IR executes; missing semantics is explicit |
| Handler changes source or Runtime edits PC | Parent exits through valid glue; stale guest semantics never resume |
| Interrupt iWakeupThread and blocked ordinary callback | Ready queues/leaf ownership correct; one active EE execution path |
| Handler removal, thread restart, late completion | Generation/lifetime checks; no wrong-origin writes or use-after-free |
| Register/GP/FP control preservation | Guest profile and host ABI tested separately; actual FP bits preserved in handoff |
| Fault vs legal unsupported operation vs host failure | Distinct diagnostic and completion state |

Implement per-service adapters against PS2 development references and compare selected behavior with Play!. Test exception instructions outside the current static inventory using dedicated homebrew; neither this document nor that inventory implements ERET or all handler code. Exact guest stack templates, handler 2/alarm details, numeric/timing profile parameters and level 2 support remain capability work. The architectural choice, invocation ownership, retained-stack behavior and exit rules above are selected and no longer pending scheduling-mechanism questions.
