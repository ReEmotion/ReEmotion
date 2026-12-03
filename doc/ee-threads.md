# EE threads and retained native stacks

> [Game pause/resume](runtime-pausing.md) adds coordinated owner parking without changing device time or clearing accepted work: EE/IOP/SPU2 stop at the Runtime handoff, VIF1/VU1 acknowledges its preserved slice boundary, SDL stays active, accepted GS work drains, and queued audio is retained for resume.
>
> EE services pay kernel tick budgets in the owner clock, and product interrupt observation uses owner controller state within the published device/IOP handoff bound while keeping COP0 masks live (see [profiling.md](profiling.md)).

Synchronous INTC/DMAC callbacks retain the interrupted native frame on its
thread's host stack. They use a separate CPU copy and reserved kernel guest
stack, rather than a new EE thread. iWakeup/iSignal/iRotate may change readiness
but selection occurs only after the handler returns. Blocking callbacks remain
unsupported. See the [implemented interrupt profile](exceptions-and-callbacks.md#implemented-synchronous-interrupt-profile).

The implemented increment runs one EE execution stream on one Linux x86_64
host thread. Native execution is the primary path. Each started guest thread
owns an 832-byte EE context and a guarded 8 MiB host stack. The dispatcher owns
a separate guarded 256 KiB stack. Guest stacks remain ordinary mapped guest
memory; guest SP never becomes host RSP. The same scheduler can run the raw
instruction or independent canonical-IR interpreter.

Thread and semaphore records occupy fixed arrays of optional slots. Records
are constructed in place, so borrowed thread/CPU addresses remain stable across
waits, switches and other slot insertions. Each thread embeds optional stack
ownership; stack resources cannot be copied or moved. Stack storage remains a
guarded, lazily backed `mmap` allocation, reclaimed only after the final transfer
to the dispatcher. Deletion resets the slot; reuse constructs a fresh record.

## Scheduling boundaries

Ready threads occupy intrusive FIFO queues for priorities 0 through 127. A
128-bit nonempty bitmap selects the smallest occupied priority. Priority0 is
also available to the SDK's explicitly created helper. A running thread remains
at its queue head unless raw self-suspension has removed it. Creating
a dormant thread does not run it. Start, wake, semaphore signal/deletion and
priority changes may select a higher-priority ready thread. Equal-priority
threads keep their order until explicit rotation or blocking.

This increment switches only inside supported thread/semaphore syscalls.
Clock exhaustion continues the same native chain after pacing. Registered
interrupt callbacks can wake threads through their explicit nonblocking services.
There is no automatic quantum rotation,
signal takeover, host pthread per guest thread or arbitrary-PC native recovery.
Blocking requires IE/EIE enabled with EXL/ERL clear. Unsupported blocking leaves
the current instruction unstarted. A lack of ready threads and supported wake
sources is a terminal deadlock diagnostic rather than fabricated progress.

When every thread is blocked or suspended, a retained provider owns an
idle loop. It synchronizes accepted costs, invokes eligible pending callbacks,
and advances virtual time to the next device/frame boundary only if a registered,
CPU/controller-enabled timer or VBlank source can raise a future interrupt.
The ordinary clock still paces complete frames and handles cancellation. Idle
time is included in total fp8 time and separately reported as idle_cost_units;
it is not retired guest work. Synchronous DMA has no invented future latency.
A real callback may reschedule itself without waking a thread; no arbitrary
iteration limit manufactures a wakeup. request_stop remains available.

If the last ready thread exits, the dispatcher resumes a blocked provider to
continue this loop. Its wait is rechecked, never completed just because it was
selected for idle processing. Interrupt code uses a separate normal-control CPU
frame; an outer syscall's saved delay tuple remains on its original stack.
Only readiness changes after handler return can resume ordinary guest work.
GetThreadId and the SDK's _iGetThreadId return zero during idle callbacks: the
blocked provider is an ownership anchor, not a running guest thread. No guest
idle stack or executable idle routine is synthesized.

## Implemented services

The generic signature 8 syscall import reads the selector from r3.low 32,
arguments from r4 onward and checked guest structures. Signed B32 results extend
into the low 64 of r2 while preserving its high 64. Ordinary invalid object IDs
return -1 as a completed service. Unsupported operations remain distinct from
guessed kernel results.

| Selector | Service | Effect |
| --- | --- | --- |
| 0x3c | SetupThread | Associate the bootstrap fiber with root ID1; explicit/automatic stack and bounded host-selected argc/argv |
| 0x20/0x21 | CreateThread/DeleteThread | Allocate a dormant object / delete a dormant noncurrent object |
| 0x22/0x23 | StartThread/ExitThread | Initialize/restart a fiber / terminate its current call chain and leave its object dormant |
| 0x24 | ExitDeleteThread | Terminate the current call chain and delete its record after the final transfer to the dispatcher |
| 0x25 | TerminateThread | Unwind another started thread, remove its wait/ready membership and retain a dormant object |
| 0x29 / -0x2a | ChangeThreadPriority/iChangeThreadPriority | Return old priority and requeue a ready thread; the interrupt form never immediately schedules |
| 0x2b/0x2f | RotateThreadReadyQueue/GetThreadId | Rotate one priority / return current identity |
| 0x2d / -0x2e | ReleaseWaitThread/iReleaseWaitThread | Finish a sleep/semaphore wait with -1; retain any suspension |
| 0x30 / -0x31 | ReferThreadStatus/iReferThreadStatus | Snapshot a thread's metadata, status and wait information without scheduling |
| 0x32/0x33/0x35 | SleepThread/WakeupThread/CancelWakeupThread | Block or consume a posted wake / wake or accumulate a wake / clear and return count |
| 0x37 / -0x38 | SuspendThread/raw _iSuspendThread | Remove ready membership or add suspension to an existing wait, without immediate rescheduling |
| 0x39 / -0x3a | ResumeThread/iResumeThread | Remove suspension; only an otherwise ready thread is enqueued |
| 0x40/0x41 | CreateSema/DeleteSema | Create bounded FIFO semaphore / wake deleted semaphore's waiters with -1 |
| 0x42/0x44/0x45 | SignalSema/WaitSema/PollSema | Wake oldest waiter or increment / decrement or block / nonblocking decrement |
| 0x47 / -0x48 | ReferSemaStatus/iReferSemaStatus | Snapshot all six SDK semaphore fields without consuming a signal |
| 0x04 | KExit | Stop the instance and drain suspended host frames |

Thread descriptors use the SDK's36-byte structure, including function at 4,
stack base 8, size 12, GP16 and initial priority 20. Semaphore descriptors use 24
bytes with maximum at 4 and initial count 8. Input count/status/wait/current-priority
fields are observations, not initial state. Thread and semaphore attr/option
words are retained as opaque metadata; they do not select a new scheduling
policy. Priorities0..127 are accepted, including the SDK's priority 0 helper.
The profile retains at most 256 thread/semaphore IDs. Root SetupThread
reserves 0x2a0 bytes at the explicit guest stack top and registers its supplied
return trampoline; child startup sets a0, GP, aligned SP/FP and that guest RA.
It does not allocate a BIOS kernel table or synthesize a bootstrap syscall.
Automatic root stacks are supported under the [bootstrap contract](aot-runtime-abi.md#crt0-hle-bootstrap-services).
General kernel patches, additional interrupt variants and broader
kernel services remain separate work.

### Priority changes

ChangeThreadPriority and iChangeThreadPriority share validation and queue effects.
Both accept priorities 0..127 and return the previous current priority; absent
targets and invalid priorities return completed -1 without queue changes.
Initial priority remains unchanged. A ready, nonsuspended target moves to the
tail of its selected priority queue, including when the priority is unchanged.
Changing a dormant, waiting or suspended target does not make it runnable,
finish its wait or change semaphore membership.

Only the normal selector0x29 immediately considers scheduling. The SDK's distinct
interrupt selector-0x2a returns without selection even outside a callback; a later
normal scheduling boundary observes the changed queues. Callbacks admit only
the interrupt form, and selection follows complete handler restoration.
TH_SELF refers to the running user thread. During idle callbacks it has no user
target and returns-1; explicit IDs may still update retained waiting/suspended
threads without waking them. This is the selected HLE identity convention, not
a claim about every original kernel revision.

The service uses existing generic signature 8. It adds no dedicated import,
container revision or CPU layout. EeThreadPass follows-0x2a as a nonterminal
service without inventing an immediate guest-memory writer. The thread fixture
checks a ready child outranking its caller without running until an ordinary
boundary. The real SDK fixture checks runnable, waiting and suspended callback
targets through installed SDK wrappers. See
sources and evidence.

### Suspension and resumption

Suspension is independent of sleep/semaphore waiting. RUN/READY becomes SUSPEND8;
WAIT becomes WAITSUSPEND12 without changing its wait queue or completion result.
Suspend rejects missing, dormant, already suspended or cancelled targets with
completed -1. Resume requires an outstanding suspension on a live target.
The target ID is explicit: zero is not TH_SELF for these services.

WakeupThread, SignalSema, DeleteSema and ReleaseWaitThread may finish the wait
while retaining suspension. The thread then reports SUSPEND, remains off every
ready queue and cannot return from its retained wait until resumed. Conversely,
resuming WAITSUSPEND produces WAIT; it does not manufacture a wake or consume a
semaphore count. Priority changes do not enqueue suspended threads. Termination
detaches any remaining wait and unwinds normally; restart clears suspension.

The original normal and raw interrupt SuspendThread entries do not immediately
reschedule. In particular raw self-suspension can return to guest code while the
thread is absent from the ready queue. At a later supported scheduling boundary
its provider parks until resumed. The SDK's public iSuspendThread is guest C code:
for self-suspension it posts a request to its priority 0 helper, which calls normal
SuspendThread and then WaitSema. ReEmotion executes that code rather than
intercepting its name or manufacturing an immediate switch. This compatibility
quirk is supported by local read-only kernel inspection; it differs from the
inspected Play! implementation. See sources.

Resume rejects the currently executing user thread, including a raw
self-suspended caller still running due to the quirk. During idle callbacks
there is no running user thread, so the retained owner can be resumed by ID.
Normal ResumeThread may schedule; raw iResumeThread changes readiness only, even
outside callbacks. Only the explicit interrupt variants are allowed inside
callbacks, with selection deferred until restoration. If every thread is
suspended, the existing idle event path can deliver a real timer resume. A never
entered suspended fiber may own idle processing through its host bootstrap, but
must not enter guest code before resumption. No live stack is reclaimed during
suspension. These services use generic signature 8; container 3.25 and exports
are unchanged.

### Forced wait release

ReleaseWaitThread (`0x2d`) and iReleaseWaitThread (`-0x2e`) use generic
signature 8. A sleeping or semaphore-blocked target finishes its wait; a semaphore
waiter is detached before readiness or suspension-only state is published. The caller receives the target
ID. Missing, dormant, ready or running targets return completed -1 without
posting a wake. TH_SELF/zero is not an alias for this service. WAITSUSPEND loses
only its wait: it becomes SUSPEND and still needs ResumeThread.

The original SleepThread or WaitSema call resumes on its retained host stack
and returns completed -1. No guest restart or terminal unwind occurs. This
does not decrement/increment a semaphore count or erase separately posted
wakeups: those remain available for subsequent SleepThread calls. Successful
normal wake/signal behavior is unchanged. Low64 result writes preserve the
upper 64 of v0, other registers and captured delayed control.

The normal selector may schedule immediately when CPU dispatch is enabled;
the interrupt selector only publishes readiness, even outside a callback.
Inside callbacks only the interrupt selector is admitted, and selection remains
deferred until callback restoration. An idle callback may explicitly release
the blocked provider that owns its retained host stack. A later KExit still
drains this stack normally; effects are not retried through generic fallback.

The selected forced-wait result and preserved wake-count behavior are supported
by read-only analysis of a locally supplied EE kernel. Play!'s inspected EE
implementation supports sleep release only and does not establish semaphore
or forced-error behavior. This is a bounded HLE contract, not a claim about all
BIOS revisions. See the source index.

### Terminating another thread

Normal TerminateThread (`0x25`) returns the target ID on success and completed
-1 for self, absent, unstarted or already dormant targets. It uses generic
signature 8 and preserves all caller registers except v0.low 64. The target
retains its object, guest stack contents and metadata; current priority resets
to its initial value, and wait/wakeup state clears. It may then be restarted
with a fresh lifecycle generation or deleted normally.

Remove the target from its ready or semaphore queue before unwinding. The
dispatcher resumes its retained provider solely to return terminal failure;
no guest continuation runs. A not-yet-completed wait produces no result and
does not consume a signal. An already completed scheduling service keeps its
effects and retirement. A started fiber that never entered guest execution
skips the guest entry entirely. The dispatcher releases its host stack only
after the final transfer, then resumes the TerminateThread caller before any
other guest selection. This cleanup also works with IE/EIE disabled; it is not
a guest scheduling opportunity or instance-wide KExit.

The interrupt selector is `-0x26`, not the negation of `0x25`, and remains
Unsupported. Normal TerminateThread is rejected inside callbacks. No new
direct export, entry ABI or container revision is added.

### Status queries

Thread queries accept `TH_SELF=0` and return the status bits, not the object ID:
RUN1 for the current running thread, READY2 for another ready thread, WAIT4
for sleep/semaphore waits, SUSPEND8, WAITSUSPEND12 and DORMANT16 for an unstarted
or ended thread.
The optional 48-byte output contains status, function, stack base/size, GP,
initial/current priority, attributes, option, wait type, wait ID and wakeup count.
Sleep uses wait type 1/ID0; semaphore waits use type 2/the semaphore ID. Other
states clear both wait fields. Root function metadata is its packaged startup
entry; SetupThread supplies its stack/GP. A null output requests only status.
In-range absent/deleted IDs return 0 without writing; out-of-range IDs return-1.

Semaphore queries require a writable 24-byte output and return the semaphore ID,
or-1 for a missing object. Fields are count, maximum, initial count, actual queued
waiters, attributes and option. Counts are observations; querying neither consumes
a count nor wakes a waiter. Both records use explicit little-endian B32 fields.
Validate the complete aligned RAM/scratchpad output, aliases, mapping permissions
and original-code protection before writing anything. A rejected output returns
GuestFault without a partial record or v0 result. Missing objects do not dereference
the output. Semaphore output has no optional/status-only interpretation.

The interrupt variants use the SDK's distinct negative selectors, not negated
ordinary selectors. Only those variants are admitted during callbacks. During
idle callbacks TH_SELF resolves to no user record and returns 0; an explicit
blocked thread ID still reports WAIT. A ready thread is not RUN while the idle
callback is active. Queries do not change priority queues or resume a fiber.
They currently use generic signature 8; no direct import or container revision
is added. See the [ABI contract](aot-runtime-abi.md#thread-and-semaphore-status-queries).

## Switching and ownership

A supported syscall publishes the invocation-local context through the existing
C handoff before entering HLE. A wait queues only the thread identity and owned
completion state. Its live provider call and reply storage remain on that
thread's retained host stack; no wait record borrows a reply pointer.

`EeThreads` selects another ready fiber on its dispatcher stack and updates the
current HLE identity before activating it. The 80-byte private assembly record
preserves RSP, continuation, RBX, RBP, R12–R15, MXCSR and the x87 control word.
Caller-clobbered registers/SIMD values follow SysV function-call rules. Host TLS
and signal masks belong to the common host thread. Active CET shadow stacks
are rejected; the AArch64 switch/loader execution port remains pending.

Wakeup resumes inside the original syscall. It writes one completion result,
returns to the original AOT caller and reloads that thread's own context.
Captured delay control and syscall retirement use the existing handoff/quota
rules. No native entry is resolved on an ordinary switch, no guest instruction
is replayed and no context is copied into another thread. Shared COP0, mapping,
Machine cost, devices and VU state remain instance-owned. Native handoff guards
reject changed mapping identity/stage rather than continuing stale code.

ExitThread returns a terminal completed action through its native/interpreter
chain before making the object dormant. Its stack is released only after those
frames have returned. Restart creates a fresh fiber/context with a new lifecycle
generation. KExit or failure resumes blocked providers solely to return terminal
failure and unwind; guest continuation does not run. The package, devices,
backings, callback and scheduler outlive every retained frame. Destruction occurs
only after the single-use `run()` returns.

ExitDeleteThread uses generic signature 8 and returns Completed + Terminated,
without a v0 result or the instance-wide KExit flag. No subsequent guest
instruction executes. After the guest and provider frames unwind, the thread
performs its final fiber transfer. Only then does the dispatcher release its
host stack and delete its record. Before deleting a child CPU, it detaches the
HLE owner's borrowed origin pointer. The externally owned root CPU remains alive
even when its thread record deletes itself. Ready children continue normally;
absence of ready threads or supported wake sources follows the deadlock policy.

A deleted ID becomes reusable only after this reclamation. Starting its next
occupant allocates a new lifecycle generation, so a stale identity cannot name
the new invocation. Interrupt callbacks reject self-deletion before effects,
and guest-installed returning overrides of this terminal service are rejected.
No additional direct export, native ABI or container revision is introduced.

## LLVM entry discovery and package facts

Lowering emits owned `reemotion.thread.facts` metadata: PC, original opcode,
operand count and typed register/immediate values, alongside initialization bytes
and region metadata. The mandatory New PM `EeThreadPass` performs bounded
constant/memory provenance analysis on those LLVM facts before native region
construction. It does not receive a PS2 IR Module or execute devices/HLE.

The current profile tracks the CreateThread selector through modeled register
operations, follows direct calls/returns, conditional paths and captured slots,
and reads immutable initialized descriptors or tracked field stores. Unknown
writes and scheduling services discard relevant memory facts; conflicting
constants join to unknown. Bounds are100,000 analysis steps and 32 call levels.
Status queries invalidate their complete output range, or all memory facts when
the output address is unknown. Single-stage mapping facts also invalidate every
packaged alias of those bytes; ambiguous/multiple stages discard all memory facts.
A known null thread-status output preserves them.
Later CreateThread discovery cannot read a stale descriptor overwritten by a query.
Unknown/unavailable HLE services stop that analysis path rather than being treated as no-op returns. An encountered CreateThread whose function cannot be proved executable fails
compilation with its guest PC. This is a restricted static proof, not complete
interprocedural pointer analysis or discovery of arbitrary runtime-created
function pointers.

A separate local scan recognizes fresh stack-field construction before a direct
CreateThread syscall or the exact four-instruction SDK wrapper. It tracks stack
offsets symbolically, including the call slot, rather than inventing a guest SP
or assuming that an unresolved caller preserved memory. Calls, unknown writes
and overlapping unknown bytes invalidate these facts. Only a complete constant
function word naming executable guest code contributes a candidate startup root;
a materialized code address alone does not. This scan can recover registrations
beyond the whole-path analysis boundary. It does not prove their reachability,
relax a failed whole-path descriptor proof or permit arbitrary startup PCs.
Runtime still validates actual descriptors and requires the selected root.

Pass output `reemotion.thread.entries` distinguishes thread roots and the root
return trampoline. Lowering builds guest CFG for those roots and a small
stage-qualified startup switch in the existing signature 17 function. Internal
JR returns still share one full-B64 table per stage. Only module entry and
proved thread roots can start a fresh invocation; suspended threads use their
retained continuations. PackageMetadataPass consumes the surviving entries and
encodes PC/stage records in guest initialization layout 3. The linker/loader
accept only container 3.25 and validate records against executable instruction
dependencies. No PS2 IR, host continuation or process pointer is serialized.

## Evidence

`hello-reemotion-threads` is a standalone PS2DEV fixture. It prints independent
actual/expected values for priority/FIFO order, semaphore blocking, explicit
rotation, sleep/wake counts, restart, natural return, nested locals,128-bit GPR,
HI/LO and COP1 register/condition preservation, then PASS/FAIL before KExit.
It also checks full query metadata and RUN/READY/WAIT/DORMANT transitions,
queued semaphore waiters, posted wakeups and deleted-object results. Real SDK
wrappers query the root and blocked helper, then use both interrupt variants
inside Timer2 callbacks while all user threads are blocked.
The thread fixture also starts two self-deleting workers on a reused ID and
checks that neither resumes after ExitDeleteThread. A separate real-SDK worker
uses the installed wrapper and priority 0 preemption. Runtime tests check native
frame destruction before reclamation, fresh generations and root self-deletion
while a child remains ready. TerminateThread checks cover sleeping, semaphore
and ready targets, including a fiber cancelled before its first guest entry.
Serial checks report actual/expected results and no post-wait guest execution;
Runtime tests additionally check terminal provider unwinding, register effects,
queue cleanup and restart. This does not prove SDL first-frame reachability.
Forced-release checks cover sleeping/semaphore workers through both selectors,
the actual SDK wrappers, immediate versus deferred scheduling, retained locals,
posted wakes and untouched semaphore counts. Timer2 callbacks additionally
release both kinds of idle wait; unit tests preserve captured delay state and
exercise generic and specialized blocked-call transport. The release service
itself remains generic and adds no Runtime export or container revision.
Suspension checks cover ready and both waiting states, both completion/resume
orders, preserved posted wakes, semaphore deletion/forced release and raw self
suspension. Termination tests include suspended and never-entered targets.
The real SDK fixture uses iSuspendThread in a Timer2 callback, executes the
helper's queued request and resumes the idle root in a second alarm callback.
Independent serial values verify both callbacks and retained root locals;
native must not fall back. This is selected HLE evidence, not physical hardware
or complete kernel scheduling coverage.
Play! serial comparison is retained under its build fixture's
`play-validation-complete/`. That harness stops before KExit; ReEmotion execution
checks KExit and cleanup separately.

The unique `tests/run_tests.py --jobs 8` builds the fixture and none/ssa/O2/O3
packages, runs auto/interpreter, checks that native executes no EE
interpreter instructions and retains serial outputs. Doctest also covers nested
host-frame/FP-control preservation, semaphore deletion, deadlock, terminal drain,
missing native startup entries, metadata discovery and package table validation.
AArch64 has thread-module LLVM/object checks only. These tests establish this
cooperative syscall-boundary profile, not interrupt-driven PS2 scheduling or
SDL/SIF/IOP/GS readiness.

## Direct syscall calls and local CPU ownership

The syscall specialization Pass replaces proved calls to the implemented services
with ordinary-inline C adapters and dedicated Runtime imports. Each export receives
scalar identity, explicit low 32 arguments and a borrowed reply, never a CPU pointer.
The generic adapter and direct exports use the same queue/semaphore service core.
See [the direct ABI](aot-runtime-abi.md#direct-hle-service-specialization).

A running invocation's local context is authoritative. During a direct blocking
call it stays on that fiber's retained stack without copying 832 bytes to/from the
stable shared record. The scheduler uses stable identity, queues and explicit
arguments rather than stale shared GPRs. It may update processor CU observations
when activating a fiber; the local C adapter refreshes enabled bits from COP0 on
return. Registers, nested locals and the captured delay continuation survive.

Completed replies supply only the declared result. A terminal drain returns through
suspended calls without resuming guest work; normal native exits publish final CPU
state before the callback returns. Host stacks, package mappings and backings stay
alive until every frame has returned. Prior committed quota is charged before a
possible switch, and syscall cost is charged once from final completion.


## SDK bootstrap storage

SetupThread supports the SDK automatic-stack sentinel as well as explicit stacks.
Automatic guest stacks use RAM below the final 4 KiB and reject installed-image
overlap before registration. SetupHeap/EndOfHeap maintain a per-thread limit;
restarting a child clears its old limit. This is guest allocator metadata, not a
host allocation or a host stack. Root and child native fibers reserve guarded 8 MiB
host stacks lazily, allowing unoptimized whole-module native frames larger than
1 MiB. Dispatcher storage remains separate. See the [bootstrap service contract](aot-runtime-abi.md#crt0-hle-bootstrap-services).

## SDK descriptor and bootstrap discovery coverage

The installed-CRT0 fixture now creates a metadata-filled semaphore, verifies its
initial/empty counts, and starts a priority 0 child. It changes the root from 0 to 1,
checks the child's result after natural return, deletes the dormant child and
restores root priority 0. Independent serial values are checked in native/auto/raw
execution for all optimization modes. Native application execution forbids EE
fallback; restricted kernel helpers have their separate execution contract.

EeThreadPass follows the implemented scalar startup services and models the
successful automatic SetupThread stack below RAM's final 4 KiB. It records stores
in that validated stack even though the stack is not an installed image region.
Low-B64 LQ/SQ facts support descriptor copies; unknown upper bytes and arbitrary
writers invalidate affected facts. GetOsdConfigParam invalidates its output bytes.
SetupThread invalidates the full possible 324-byte argument output, including
packaged aliases; host arguments cannot be proven empty from initial zero-fill.
An unknown writer clears saved-frame facts, rather than keeping a stale function
pointer. The single-stage mapping proof permits the serial TX byte effect without
inventing RAM writes; other MMIO, including DMA starts, remains conservative.

Installed hooks remain an analysis boundary on paths that invoke them; no saved
stack or descriptor facts survive unmodeled writes. Alternative known paths can
still discover an executable thread root conservatively. The current SDL package
contains the SDK helper root. With internal indirect-candidate support and the
restricted SIF services, native execution arms SIF0 and waits for the absent
IOP peer's CMDINIT flag. The runner cancels that wait through the clock provider;
this does not establish IOP execution, RPC or SDL presentation.

## Real SDK kernel startup

`hello-reemotion-sdk-startup` links the installed CRT0 and actual libkernel
`_InitSys`, including InitAlarm, timer setup, InitThread, InitExecPS2 and
InitTLBFunctions. Only libc device initialization is isolated because it depends
on SIF/IOP. Independent serial checks confirm entry to main, empty/nonempty arguments,
root identity/priority and interrupt enable. Runtime statistics confirm one SDK
helper start and one semaphore wait; native and auto must not use EE fallback.
GetTimerSystemTime supplies a strong reference to the SDK's otherwise optional
timer initializer. The fixture checks Timer2 enable and forward virtual-counter
progress and monotonic time across multiple Timer2 overflows, using the SDK's
compiled handler and newlib's scalar memset as the SDL link does. It also drives
the SDK Timer2 alarm list through three user callbacks and checks rescheduling,
cancellation, callback ID/argument, schedule, actual-time bounds and interrupt
masking. Handler2's address reaches the SDK application callback as `last_pc`;
it must lie in executable guest text during runnable execution and be zero
during HLE idle, including the alarm that resumes the suspended root. This is
the published continuation value, not a pointer to the retained CPU. These are
guest SDK calls, not new kernel SetAlarm services. Additional
SetTimerAlarm callbacks perform iSignalSema and iWakeupThread while both the root
and SDK helper are blocked. The retained root stack survives both waits. This
does not validate the kernel archive's additional MMI memset variant.
Canonical IR and package raw execution agree on output, registers, costs and
switches. All four optimization modes execute the packaged native path.

Explicit KExit unwinds the blocked helper and releases storage after its frames
return. The fixture does not validate TerminateLibrary's TLB-reset cleanup,
general interrupt/Alarm delivery, arbitrary installed hooks, libc drivers or SDL
presentation.

It additionally masks interrupts and calls the actual kernel SetAlarm,
iSetAlarm, ReleaseAlarm and iReleaseAlarm wrappers. Generic handoff explicitly
supplies caller SP/GP to the private raw executor, allowing the uploaded code's
non-leaf stack frames. The fixture cancels both requests before restoring
interrupts and checks missing IDs and comparator disable. It then exercises the
uploaded Timer3 dispatcher, two runnable callbacks with interrupt-form
rescheduling and an idle WaitSema wakeup. Application callbacks retain the real
uploaded return trampoline. Auto prefers native roots and permits interpreter fallback. Private
EPC/Status/ERET handling does not broaden application instruction support.
Missing required hooks reject before acknowledgment; later failures retain
completed effects and terminate without retry. Scheduling waits until the entire
kernel handler returns. See [the helper contract](aot-runtime-abi.md#guest-installed-scalar-kernel-helpers).
