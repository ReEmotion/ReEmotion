# Runtime BIOS HLE

Selected strategy: **Runtime BIOS HLE**. 

## Ownership and scope

The offline pipeline is executable/source input -> canonical PS2 IR ->
partitioned LLVM/native objects -> ReEmotion linker -> custom host ELF ->
ReEmotion loader. Runtime binds declared exports and implements supported PS2
BIOS/kernel services. No BIOS ROM is required by this startup profile. Play!
and PCSX2 are external behavior references, not Runtime dependencies; a vendored
BSD Play! ISO9660 utility subset supplies [read-only media](optical-media.md).

| Component | Responsibility |
| --- | --- |
| AOT and small IR interpreter | Guest computation/control flow, precise service-boundary state, native/IR continuation and instruction retirement |
| Runtime HLE kernel | Supported syscall selection, guest arguments/results, kernel objects, threads, waits, handlers and callbacks |
| Runtime hardware | Memory mapping, serial/device behavior, DMA, event state and declared CPU capabilities |
| Loader | Validate/map the custom host package, bind typed imports, then initialize the chosen application environment |

HLE must reproduce guest-visible service contracts, including errors and memory
effects. It cannot fabricate success for missing services. Guest library routines
remain guest code; familiar SDK names do not authorize host substitution. Namco
arcade extensions are excluded. Restricted IOP/IRX/RPC follows the
[IOP contract](iop-offline.md); hardware Vulkan graphics follows the
[GS contract](gs-vulkan.md). The [startup roadmap](pending/game-startup.md)
records remaining IOPRP, service, graphics-input and multimedia work.

EE syscall 0x7c has a restricted DECI2 console profile. kPuts validates a bounded
NUL-terminated guest string; TTYP0x210 owns up to 32 session-local handles and
supports console open/close/send/poll. Handles are not reused after close.
Packet headers, E-to-H routing, complete mapped ranges and protected working
state are checked before output. Unknown routes return a real no-route error;
general debugger callbacks, receive and extended DECI2 operations are unsupported.

Actual console bytes feed the existing bounded debug sink and retained serial
output. The Play!-style console working-state profile clears only accepted
send/poll status; it is not a physical debugger implementation. A failed sink
retains its accepted prefix and is terminal, without replay. Guest syscall-table
overrides still run before this HLE fallback. See the pinned reference index.

## SYSCALL and parameter transport

Canonical SYSCALL remains opcode 0x0100006a with one unsigned code20 operand and cost_key4. The source word and guest semantics remain intact. **code20 is not the service selector**: the EE service adapter obtains the selector from saved r3/v1 and arguments from the service-defined GPR/guest-memory fields. Results go to the declared guest registers/buffers, separate from the host control result.

The selected HLE profile implements the trap through a loader-bound export.
Constant selectors may use dedicated exports only while respecting guest
handler overrides. Import signature 8 remains
`ReEmotionHleMachine*, EeContextV1*, code20:u32, ServiceReplyV1* -> u32 Action`,
named `reemotion_ee_syscall_v2`, export ABI2.0 and reply layout 1. Current
container 3.29 uses Machine layout 5/80; fixed EE entries use signature 17 and
relative captured entries use signature 26. Draft stateful-service signature 1
is unimplemented and distinct from these native entries and context-free MMIO
signatures 5/6. The [import ABI](aot-runtime-abi.md) owns exact layouts and codes.

```text
materialize local guest context and exact syscall/delay state
    -> ordinary host call to bound HLE export
    -> final progress/action and guest results
    -> reload compatible context and continue, or explicit exit/dispatch
```

Completed effects retire exactly once. NotStarted does not advance past the request; Pending retains persistent operation ownership. Normal continuation advances only after completion, including captured branch continuation for a syscall in a delay slot. Guest context/control changes cannot resume stale native semantics. The complete protocol is in the [bridge](aot-runtime-abi.md).

HLE is an execution profile, not a global redefinition of the EE hardware SYSCALL exception. Hardware faults, unsupported instructions and host failures stay distinct. General guest exception-vector execution and handler compatibility need explicit support; reverting to HLE does not implement all CPU exception behavior.

## Threads and callbacks

Runtime owns EE thread IDs, lifecycle, priorities, ready/wait queues and supported callback/handler registrations. Maintain one EE execution stream. The selected design again retains one independent host stack per guest thread and uses a lightweight System V assembly fiber switch, preserving a blocked Runtime/AOT call chain until that thread resumes. The [832-byte context and 80-byte fiber layout](ee-context.md) remain selected; actual fiber switching is implemented under the [restricted EE thread contract](ee-threads.md).

Guest SP is separate from host RSP. Resume requires the same valid context, control/dependency generations and compatible native continuation. Changed PC/code or terminated contexts require dispatch/cleanup rather than resuming a parked stale frame. Callback frames/gates are explicit, not ordinary guest return addresses accidentally cast to host pointers; see [exceptions and callbacks](exceptions-and-callbacks.md).

The [EE clock design](ee-clock.md) implements weighted block/control-flow accounting and frame pacing, superseding the earlier no-checkpoint decision. No host-timer/signal preemption is required. MMIO retains its context-free contract and cannot schedule threads or invoke callbacks.

## First implementation target and status

The current serial fixture requests KExit with r3/v1=4, a0=main's result and code20=0. Its HLE contract must capture the guest result, complete termination once and exit the current execution instance without returning into the defensive idle loop. This need not terminate the embedding host process. Signature 7 transports Completed + Terminated(5), publishes completed state and returns 5 to the execution caller. Signature 4 retains its existing nonterminal outcomes.

The user selected returning to the execution owner for cleanup: after the AOT call chain has returned, stop further guest work, release live execution references and unmap the host package before final application exit. KExit must not call munmap while its native caller is still on the stack. Exact resource lifetime and implementation limits are in [termination and unloading](host-elf.md#termination-and-unloading).


Syscall lowering, typed import binding, terminal transport, KExit, serial MMIO
and direct startup/cleanup are implemented. Do not cast the 64-byte MemoryView
into a stateful machine or hide CPU access in MMIO. Explicit SDK
SetupThread/SetupHeap, supported thread switching, restricted callbacks and the
RAM-backed guest syscall table are implemented. This does not establish full
SDK compatibility or game startup. Never synthesize calls the guest did not make.

Implemented components include decoder/IR, the supported EE lowering profile including SYSCALL, custom linking, native package loading/binding and syscall ABI execution against explicit mocks. The unified Debug runner passes for the fresh KExit-bearing serial fixture and retains its current LLVM/object/package artifacts. The fresh headless serial package now runs through the own loader with real KExit/MMIO providers, emits the expected CRLF message once and releases its instance mappings. Mock tests remain transport evidence; the real serial run validates this narrow startup/exit/device profile. Selected thread/semaphore services now have native-first execution coverage; broader kernel services and devices remain unimplemented.

Opcode IDs and context layout 1 are preserved. Ordinary offline IR uses wire 3.0;
capture/ELF identity/relative metadata selects wire 3.1. Current container 3.29
retains MMIO5/6 and syscall 8, fixed EE17 and relative EE26. Earlier containers
must be rebuilt. Runtime executes current bytes on a native miss, always collects
reached interpreted EE code for later offline AOT and has no LLVM/JIT dependency.
