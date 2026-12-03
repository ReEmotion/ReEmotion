# Minimal EE startup contract

Design profile name: `ee-test-startup-v1`.

This describes direct application startup for the headless serial Hello under [Runtime BIOS HLE](hle-bios.md). No BIOS ROM reset/kernel boot is required. Generic package loading and HLE parameter transport exist; the headless serial profile now implements KExit, debug serial devices and synchronous execution/cleanup. Broader kernel/device profiles remain pending.

## Responsibilities and order

The execution pipeline remains PS2 ELF -> lifting -> PS2 IR -> host lowering -> custom host ELF -> Runtime loader. Only the offline compiler parses the original PS2 ELF. It packages guest initialization bytes, zero-fill ranges and the guest entry in the independent guest initialization description, together with the normal native entry and declared profile/import requirements. container 3.25 does not encode initial GP/SP fields; the selected serial startup profile supplies zero defaults.

| Owner | Startup responsibility |
| --- | --- |
| Offline compiler | Describe the owned guest image and entry; emit standalone offline IR and one supported native entry |
| Offline linker | Lay out host segments, resolve object relocations and emit the container 3.25 manifest/import requirements |
| Host-package loader | Validate the package and dependencies, map native segments, bind imports, install initialized guest bytes and zero-fill the declared tails |
| Runtime | Create MachineState, a stable EE context and bootstrap execution identity, plus an independent host execution stack |
| Entry selection | Resolve the recorded guest entry to a valid native candidate, otherwise checked raw-instruction interpretation |
| Guest startup code | Execute its own register/stack initialization and any explicit kernel calls as translated/interpreted code |

Validation and import binding finish before guest execution or device side effects. The guest initialization image is installed once per fresh execution instance. Normal import returns, thread resumption and fallback do not reinstall it or restart the entry.

Container discovery, native-entry signatures and import requirements are defined in [host ELF](host-elf.md). Guest regions, initialized bytes and zero-fill lengths are owned by the [guest initialization description](host-elf.md#guest-initialization-description). Bootstrap defaults belong to this startup profile, rather than nonexistent container 3.25 GP/SP fields. The guest PC is an execution address in guest space; ELF `e_entry` is a native candidate in the mapped host package. Runtime never calls a guest integer address as a host pointer.

## Deterministic bootstrap state

The selected profile initializes a fresh [EE context](ee-context.md) as follows. These are test-profile defaults, not hardware reset assertions.

| State | Initial value or rule |
| --- | --- |
| PC | The guest-description entry, identical to the container 3.25 manifest guest entry |
| Control tuple | Normal instruction mode; control flags, branch PC, after-delay PC and captured target are zero |
| GPRs | Zero raw B128 values, including r28/GP and r29/SP for the selected serial profile |
| Future nonzero GP/SP defaults | Require an explicitly versioned bootstrap contract/encoding; expand admitted B32 values into low 64 by sign extension, with upper 64 zero |
| GPR0 | Zero throughout execution |
| HI/LO slots and SA | Zero |
| Allocated FPR/ACC/FCSR fields | Zero raw bits; allocation/initialization does not advertise arithmetic support |
| Identity and generations | Stable nonzero Runtime context identity and fresh lifecycle/control generations; no outstanding origin operations |
| Service/accounting state | service_sequence, pending_operation and published_cost are zero |
| Reserved fields | Zero |
| Capabilities and unit binding | Advertise only implemented banks/units; bind supported MachineState records and their generations |

The accompanying CPU/address profile supplies its supported execution mode, address rules and required unit/control defaults. The initial revision uses fixed EE address mappings: Runtime establishes the profile's RAM/scratchpad/alias/MMIO views before guest entry, without requiring guest TLB configuration. [Dynamic TLB support is deferred](pending/dynamic-tlb.md). Exact address ranges, permissions and cache/fetch visibility still need specification; this decision does not settle the floating-point profile. Missing required unit/profile support fails validation explicitly; zero-filled storage is not a substitute for support.

The profile name is a design identifier. Its registry ID and exact parameter encoding must be assigned and verified during integration through the existing semantic-profile requirements. No new ELF table, numeric opcode, context field or wire revision is introduced by this document. Different observable defaults require a separately versioned startup contract supported by compiler, native execution and interpreter.

## Bootstrap execution and kernel threads

Runtime creates a stable EE context and bootstrap host fiber. HLE owns kernel objects; an explicit guest SetupThread call may associate the bootstrap execution with a root thread. The loader does not synthesize SetupThread/SetupHeap calls or infer them from entry symbols. The serial fixture needs only the declared direct-entry environment and KExit contract.

Guest SP is guest memory, separate from host RSP. Serial startup uses a guarded bootstrap fiber and a separate scheduler stack. Explicit thread syscalls activate per-thread retained stacks under the [EE thread profile](ee-threads.md). Preserve initialization once and completed effects across calls/resumption. [Context layout 1](ee-context.md) is unchanged.

## Serial test application

For the current serial ELF, the selected startup profile supplies initial GP/SP as zero: its `__start` sets GP and the guest stack before calling `serial_main`. Guest code continues to own those changes. The compiler/loader need no symbol-based replacement for the startup function.

This fixture contains no TLB configuration or COP0 access; its only kernel request is KExit syscall 0x04 after `serial_main` returns. Its RAM and serial MMIO address views must already be available from the startup environment.

The test performs ordered SIO_ISR reads and TXFIFO writes, returns zero to `serial_done`, then passes v0 in a0 and requests KExit through v1/r3=4 and `syscall 0`. Runtime HLE handles KExit and terminates the current guest execution instance once. Signature 7/8 implement terminal-exit transport through Completed + Terminated(5); the serial Runtime implements KExit, direct-entry startup and cleanup after native return. The Play! pre-exit check does not validate ReEmotion HLE completion. See first-run prerequisites. No periodic budget checks or host-timer/signal preemption are added.

## Acceptance and remaining kernel work

Implementation acceptance requires:

- Identical initial guest bytes, declared zero-fill and bootstrap state for native and IR execution, including a test of zero-fill over previously nonzero memory.
- Native candidate resolution and an IR-only startup test from the same guest entry and initial image.
- Verification that the selected zero GP/SP bootstrap defaults are applied, guest startup can overwrite them, and host stack state remains independent.
- Serial output exactly once, correct completion PC/return value, restored guest SP and no initialization replay across a Runtime call or fallback.
- Rejection of inconsistent startup image/module/entry descriptions and unsupported profiles before execution.

SetupThread automatic stacks, explicit launch arguments and SetupHeap/EndOfHeap
have HLE coverage. The real SDK startup fixture reaches main through installed
CRT0 and libkernel `_InitSys`, with empty and nonempty arguments. The loader
does not provide an alternate start record; SetupThread writes the guest buffer
using the [bootstrap service contract](aot-runtime-abi.md#crt0-hle-bootstrap-services).
SDK exit/restart contracts remain separate work. No original BIOS boot is a
prerequisite. The graphical Hello remains an IOP/GS-dependent fixture. Play!'s
SetupThread is external reference evidence; it is not reused as product implementation.

The current serial execution owner materializes all layout 1 register banks with deterministic zero initialization (`state_features=7`: GPR/control, accumulator/SA storage and FPR/ACC/FCSR). The Runtime separately binds COP0 using the [HLE mode policy](cop0.md#cpu-segment-eligibility);
these storage bits do not bind COP2 access or enable undefined SA operations. Native and canonical IR use the same installed/protected backings and HLE/MMIO providers. Forced IR omits the native host stack; native Dispatch resumes the captured IR state without reinstalling guest bytes. Startup still accepts a custom host execution package; the separate explicit canonical-IR execution API is described in the [interpreter contract](ps2-ir.md#canonical-ee-interpreter).

COP1 access is an explicit caller-owned test startup binding, separately selected from the numerical descriptor. `SerialOptions.cop1`, `execute_serial_ir`'s access argument and CLI `--cop1 enabled|disabled` set the existing context feature bits 8/9 before native or IR entry. The default remains unknown, with both bits clear. Disabled sets bound alone; enabled sets bound and enabled. This does not infer CU1 from packaged instructions, emulate a guest COP0 write or change context/package layouts. The [COP1 serial homebrew](homebrew.md#ee-cop1) requires enabled access; the basic serial Hello does not.

COP2 is separately selected through `SerialOptions.cop2`, `execute_serial_ir`'s
final access argument and `--cop2 enabled|disabled`, using bits 10/11 with default
unbound. Each instance owns zeroed 4 KiB VU0 MicroMem/DataMem and 1056-byte StateV7;
the package catalogue does not upload instructions. The eight restricted VU0
fixtures require enabled COP2 and perform their own reset/upload/start. See
[VU execution](vu-execution.md#synchronous-ee-upload-and-vu0-services).


## Explicit CRT0 bootstrap coverage

Guest SetupThread now supports the SDK automatic stack sentinel, and explicit
SetupHeap/EndOfHeap, FlushCache and GetMemorySize are implemented. The loader
still does not synthesize these calls. See the [owning service contract](aot-runtime-abi.md#crt0-hle-bootstrap-services).
The fresh installed-CRT0 fixture isolates subsequent `_InitSys` and libc drivers.
The unmodified SDL package has passed these services, restricted InitAlarm helper
installation and AddIntcHandler2. Its previous stop at SetT2's MTC0 Status write
motivated the shared CPU segment guards and explicit HLE CU0/EDI startup policy.
The CRT0 fixture now checks that mode sequence and user EI/DI with independent
serial results. INTC registration and masks exist, but timer/Alarm/VBlank callback
delivery, actual `_InitSys`, SIF/IOP and graphics remain outside that isolated
fixture's execution evidence. SDK semaphore and thread creation now admit opaque metadata
and priority 0. The separate real-SDK fixture retains libkernel `_InitSys`, enters
main with its helper blocked and unwinds through explicit KExit. The rebuilt
original SDL native arms SIF0 and polls the absent peer's CMDINIT flag without
EE fallback after internal indirect-candidate discovery. The runner cancels
that waiting path through the exhausted-frame clock provider. SIF1 submission
and raw DMA now have explicit synchronous provider boundaries; the default
execution owner still has no bound peer. IOP/RPC,
general SDK callback discovery, libc device services and graphics remain incomplete. See the
[helper/INTC contracts](aot-runtime-abi.md#guest-installed-scalar-kernel-helpers).

The real SDK fixture links the optional timer initializer through GetTimerSystemTime
and checks enabled Timer2, forward virtual progress and monotonic time across
multiple overflow callbacks. Its priority 0 helper starts
once, waits once on its semaphore and retains its native host stack until KExit
drains it. Native and auto execute without EE fallback; canonical and raw
interpretation provide independent state/cost comparisons. General installed-hook
effect analysis and TerminateLibrary's TLB reset remain pending. SDK
SetTimerAlarm has separate restricted execution evidence: its real
Timer2 handler calls AlarmHandler and the application callback, reschedules twice
and releases on zero return. A cancelled alarm remains uncalled after its
deadline. Additional alarms wake WaitSema and SleepThread while every EE thread
is blocked, using explicit idle-time progression and retaining the native call
stack. Handler2 forwards the published guest continuation to TimerAlarm's
`last_pc`; callbacks check executable-text membership during runnable execution
and zero during HLE idle, which has no running guest instruction.
See [real SDK evidence](ee-threads.md#real-sdk-kernel-startup).

The external timer startup clock is explicitly bound through
`SerialOptions::hsync`, defaulting to NTSC15750000/1001 Hz; PAL uses 15625/1.
This selection is separate from host refresh pacing and does not synthesize GS
register state. Native, raw and canonical execution share the same source and
Timer3 callback/idle-wakeup contract. It supplies kernel Alarm's horizontal
clock prerequisite. The real SDK fixture also allocates and cancels kernel
alarms through the uploaded hooks while interrupts are masked, borrowing explicit
caller SP/GP. A scoped private executor also runs its uploaded Timer3/user-mode
dispatcher and resume hook. Native application callbacks preserve their actual
trampoline return address; rescheduling and idle semaphore wakeup are covered.
General exception/ERET execution remains unsupported. See
[kernel helper boundaries](aot-runtime-abi.md#guest-installed-scalar-kernel-helpers)
and [EE timers](ee-devices.md#ungated-ee-timers).

The same real-SDK fixture also executes public iSuspendThread's queued
self-suspension workaround from a Timer2 callback. The priority 0 helper suspends
the root and blocks again; a second alarm resumes the root from idle. Both
retained stacks survive and native execution requires no fallback. This uses
generic syscall transport and does not supply SIF/IOP or GS services. See
[suspension](ee-threads.md#suspension-and-resumption).

The isolated CRT0 fixture additionally checks DMAC handler registration and real
mask transitions. These services preserve pending completion state and never
complete SIF packet processing. Restricted explicit callback execution now has
its own Timer0/DMA fixture, but does not establish all SDK handler roots. See
[DMAC services](aot-runtime-abi.md#dmac-handler-registration-and-control).
