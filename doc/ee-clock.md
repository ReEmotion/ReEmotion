# Independent clock source and coroutine waits

`runtime::ClockSource` owns the monotonic nanosecond time base independently of
EE accounting. `create`, checked `now`, absolute `wait_until`, permanent
cross-thread `cancel`, and the borrowed `binding` adapter support production
and deterministic hosts. The Linux timerfd/eventfd backend has moved out of
EeClock. `EeClockHost`/`EeClockWaitResult` remain C++ compatibility names for the
generic backend types. Source observations never retire guest work or publish
device effects; IOP still receives its target from the accepted EE timeline,
with the existing ratio, dispatch fences and debt accounting. A source may be
supplied through `SerialOptions::clock_source`; it conflicts with `clock_host`.
Source ownership/read/wait stay on one execution owner; only cancellation is
cross-thread. Pause/resume is not supplied by permanent cancellation.

Product execution uses `execute_serial_package_task` on the EE owner's
Scheduler. Funding waits return an absolute source deadline from the retained
executor; the Runtime task calculates the remaining duration and awaits
`Scheduler::sleep`. No-ready-guest waits return a `guest_idle` boundary and
await `sleep(0ns)` before the existing event/idle advancement continues. Thus
other Runtime tasks can run during either kind of wait. Due-time checks and
cooperative stop are rechecked after waking; no guest cost or accepted effect
is replayed. The existing minimum refill batch, overshoot repayment, device
deadlines and real IOP progression remain in effect.

Initial funding takes place on the first retained executor entry, before peer
connection and guest execution. Each non-interrupt execution return settles its
final committed prefix before leaving that retained owner, so a final funding
wait also reaches the Runtime coroutine. Final owner synchronization still
occurs. Peer connection cannot assert device state before fresh Machine binding.

The synchronous package/IR APIs drive the same Runtime tasks with a local
Scheduler and `run_until_complete`. Explicit injected `clock_host` backends
retain their deterministic time advancement: Runtime defers a round before
invoking the supplied wait callback. Default production funding waits use
coroutine sleep instead of the blocking Linux source wait. Standalone synchronous
EeClock diagnostics can still use that blocking backend.

Package/module/body scopes are finite Runtime tasks. Two fixed one-shot Channel
completions retain parent resources through child cleanup, including stop before
a child starts. Business results stay in caller-owned slots; Scheduler reports
only infrastructure errors. Task frames have 64-byte allocation alignment for
Runtime CPU/context values. No extra product thread, per-device queue, AOT
import, Machine field or container revision is added.

# Agreed Runtime coroutine boundary

Runtime coroutines schedule host-side Runtime tasks. The windowed EE worker
posts its startup coroutine to a worker-local Scheduler and drives it with
`run_until_complete()`; the startup callback and its additional Runtime tasks
use the borrowed `ExecutionContext::scheduler`. AOT execution retains its
ordinary call path. This is settled scope. The source and two Runtime wait paths
above are implemented without replacing instruction-cost policy; see the
[startup lifecycle](runtime-tasks.md#ee-worker-runtime-startup).

# Fixed-point tick values

`support/fixed_point.hpp` provides the header-only C++20 unsigned binary
`support::FixedPoint<Rep, FractionBits>`. It stores one integer; its value is
`raw / 2^FractionBits`. `runtime::EeClockTicks` aliases
`FixedPoint<std::uint64_t, 3>`: eight raw units per estimated EE tick, with
roughly248years of representable virtual time at 294,912,000 EE ticks/second.
The `fp8` name denotes scale8, not eight fractional bits or floating point.

```cpp
const auto instruction = EeClockTicks::from_raw(9); // 1.125 estimated ticks
const auto whole = EeClockTicks::from_integer(2);  // checked: optional value
const auto next = instruction.checked_add(EeClockTicks::from_raw(7));
// next->raw() == 16; next->integer() == 2
```

Factories/conversions, same-format comparisons and checked add/subtract and
whole-integer multiply/divide are `constexpr noexcept`, with no allocation.
Checked operations return an empty `std::optional` on overflow, unsigned
underflow or division by zero; operands remain unchanged. `integer()` floors,
`ceil_integer()` rounds upward and `fraction_raw()` retains the subunit count.
Division truncates only below the raw subunit. There are no implicit numeric
or cross-format conversions, floating-point operations or silently wrapping
arithmetic operators. Fixed-point-by-fixed-point multiplication is not provided.

EeClock uses checked raw addition when accepting committed cost. Timing units,
quota/refill policy and device ordering are unchanged. The native C stub still
adds/compares `Machine.ee_cost_fp8` and `ee_next_boundary_fp8` directly, calling
Runtime only at a required boundary; whether a helper inlines is an LLVM codegen
decision. C ABI fields, sizes/offsets and container layout remain raw integers,
so existing AOT packages need no rebuild for this helper.

# IOP execution at published event fences

The product IOP peer now retains active CPU credit until a fixed published
fence; [the IOP contract](iop-offline.md#fixed-iop-dispatch-fences) lists all
invalidators and catchup rules. A successful read-only INTC observation may
leave this bounded credit owed instead of advancing idle IOP ticks. Earlier
idle-only/passive exact-immediate-accounting statements below are superseded
for this product path. Deadline equality still synchronizes, and the subsequent
IOP target-minus-current charge pays the whole delta once. Guest virtual time,
nominal EE/IOP ratio and instruction-prefix debt remain separate from host
execution-credit refill.

# Host-time EE execution credit

A Clock permits one binding attempt after validating the fresh Machine. This
also rejects a different fresh Machine while accepted virtual cost is still
zero, and forbids rebinding after initial funding has failed. Invalid Machine
input rejected before binding starts does not consume that attempt. Rejecting
a duplicate does not change the existing owner's time, credit or boundary.

A bound, paced weighted EE Machine now receives execution credit in batches
from `CLOCK_MONOTONIC` elapsed time. The timestamp is the **last successful
refill**, not the instant at which credit runs out. Native execution and Runtime
work since that refill both contribute. Only a successful grant updates the
timestamp; insufficient observations leave it unchanged.

The fixed conversion is 294,912,000 estimated EE ticks/second, eight fp8 units
per tick. `minimum_execution_ticks` defaults to 294,912 ticks (1ms). At exhaustion,
Runtime services already eligible consumers at the same absolute EE cost, then
computes elapsed credit. It waits cancelably until enough credit exists to pay
any committed overshoot and leave at least one minimum batch, grants the whole
elapsed amount, carries the fractional remainder, and records the new timestamp.
Credit remaining means no host-clock read. Maintenance accepts zero new EE cost;
it does not resume guest callbacks or advance virtual time by host elapsed time.

The initial grant occurs during binding and must not invoke consumers: the
product SIF peer connects after binding. Subsequent device deadlines and rational
refresh edges remain independent execution fences, even with credit available.
Native/interpreter helpers still charge committed guest work through the existing
Machine ABI; no package rebuild, layout or container change is required.

`pace=false` remains free-run. Unbound/policy 1 diagnostic clocks retain the
legacy rational-frame host pacer. Bound weighted execution uses credit pacing
instead of an additional frame wait; refresh counters remain virtual accounting.
Legacy frame lateness/slack samples are therefore not evidence of new fuel
headroom. See [measurements and binary fields](profiling.md).

# EE kernel tick accounting and IOP event boundaries

Runtime CPU interrupt polls use the product's published device boundary and
owner controller snapshot, with live COP0 eligibility. They do not route an
internal query through three guest MMIO observations. Due boundaries synchronize;
writes refresh deadlines/hints, and custom providers keep their register API.
See [contracts and measurements](profiling.md).

EE built-ins and installed kernel hooks now charge the owner quota through
[the functional HLE tick profile](profiling.md).
Kernel CPU cost advances devices and the EE-to-IOP target independently of
application retirement and idle waiting. Typed and generic entries charge once;
actual hook instructions do not also receive a replacement built-in body cost.

# IOP cycle-credit synchronization

The IOP target is floor(EE cumulative fp8 cost/64), relative to its reset
origin:8 nominal EE ticks per IOP cycle. The 8192-cycle catch-up cap never
authorizes future IOP time. Native/interpreter retirement is a separate
quantity: ordinary instructions cost 1 cycle, MULT/MULTU8 and DIV/DIVU41 in
the declared functional profile. A partially charged long instruction retains
up to 40 cycles on the owner (atomic HLE debt can be larger), cannot dispatch another CPU instruction/callback,
and continues timer/DMA/drive progress at event boundaries. Zero-credit calls
do not pay that remainder. The local next deadline includes its completion;
the EE-facing next event deadline includes only real device/kernel events,
retaining the existing 1024-IOP-cycle handoff quantum. Idle certificates cannot
hide CPU debt. No host thread or clock ratio changes are made.
See [the IOP contract](iop-offline.md#scheduling-and-devices) and
[measured evidence](profiling.md).

# Local IPU I/O and bounded global synchronization

Product IPU register/FIFO accesses and DMA3/4 register writes service the
EE-owned IPU/DMA directly, following Play!'s `IOPortWriteHandler`/`ExecuteIpu`
ordering. They no longer execute IOP, GS and the complete clock registry on
every access. The complete registry is synchronized at the earlier of its
published event deadline and 65536 fp8 units (1024 IOP ticks) after the previous
local-path synchronization. An access exactly at that boundary takes the
ordinary path. DMA3/4 register reads and toSPR DMA9 register accesses use the
same local boundary. Timer0 COUNT B32 reads materialize the primary device at
the exact accepted EE cost, while the other consumers catch up at their next
ordinary synchronization. This can temporarily put `EeDevices::time_fp8()`
ahead of the global clock's counter; later catchup consumes the delta once.
INTC, SIF, timer writes and other MMIO remain ordinary observations.
Active VIF/GIF/SIF IPU drains also require ordinary synchronization.

The primary timer bank now settles only the observed COUNT, a configuration
write or a due interrupt; passive advances inspect cached absolute deadlines.
It still accepts every device-time delta and delivers IRQs at the same boundary.
See [timer materialization](ee-devices.md#ungated-ee-timers) and
[paired homebrew evidence](profiling.md).

This is bounded cooperative device scheduling, not passive proof that an active
IOP has no work. Machine retains every accepted EE cost unit; the later ordinary
clock synchronization accounts the whole delta once. Local IPU service does not
advance virtual time itself. Settled owner-only IPU register reads use the
side-effect-free state directly, as Play! does. Pending service and PIO output
reads retain device advancement. IPU has no
autonomous tick-based latency in the current functional profile. IRQ hints are
refreshed immediately after local effects; no guest PSS code is modified.

Activation occurs only after the product registry is completely installed and
the clock is bound/sealed. Standalone provider fixtures retain ordinary behavior
unless explicitly testing this path. The historical passive IPU_CTRL observation
below remains available for those providers; it is not the product I/O path.

# IPU read-only observation increment

B32 IPU_CTRL now shares the complete registry/horizon admission machinery with
INTC_STAT, using separate counters and the worker-confirmed owner snapshot.
Pending IPU exchanges, runnable decode/DMA work and all existing consumer/event
predicates require ordinary ordered advancement. BUSY waiting for input/output
alone cannot autonomously mutate the snapshot; publication requires an owner
command. MMIO writes and fresh deadlines revoke the certificate. No polling
instruction is skipped by passive observation, no CPU masks are cached, and no
IPU cycle estimate is introduced. The separate AOT wait-loop Pass below may
accelerate a proved BUSY wait. Earlier INTC-only passive-read statements are
superseded only for this exact IPU_CTRL case.

# Current performance-first polling policy

The user authorizes emulator-style EE idle-loop acceleration. This supersedes
older requirements below to execute every spin instruction. The AOT compiler
recognizes a single block containing `LW r,[base+offset]; ANDI r,r,mask; NOP*;
BEQ r,zero,entry; NOP`, with a nonzero mask, unchanged base and no other effects.
No fixed game PC is used. After one real iteration and its committed quota,
only a taken wait edge with actual address 0x1000f000 may call the waiting import.
An already-eligible CPU interrupt prevents the skip. Other addresses, widths,
branch senses, register changes and nonempty slots retain ordinary execution.
Block source validation still runs before each resumed polling iteration.

The GS VBlank form uses `LD r,[base+offset]; ANDI r,r,8; NOP*; BEQ r,zero,head;
NOP`, checking actual address 0x12001000. Its literal first iteration and slot
execute before the event-wait import. No base overwrite, changing slot/body or
foreign mask-only entry is admitted. The register retains the already observed
value until the next literal read. GS VBlank is published from the real EE
raster field; FINISH depends on host work and is not admitted by this proof.
Pure waiting still advances real IOP, DMA and other device work through the
same bounded owner clock; ordinary interpreter execution remains literal.

The synchronous signature 29 `reemotion_ee_intc_wait_v1(Machine*) -> u32` uses
EeClock::idle to advance real consumers to the earlier of their next event,
refresh edge or 64*1024 weighted units. The quantum is at most 1024 IOP ticks,
below its8192 budget, including when a quiet peer advertises no deadline. No
large skipped interval may be deferred into a capped later IOP advance. The
existing scheduler idle API accepts an optional max_cost_units; zero rejects
before effects, while ordinary scheduler callers keep the unbounded default.
IOP/SIF guest work, DMA, timers, drive, VIF/GS feedback and both VBlank phases
still run. No ready state, RPC result, interrupt or image is fabricated.

Skipped EE time increases `idle_cost_units`, not EE retired instruction counts.
Owner-local profiling exposes `clock.idle_advances` and `clock.idle_cost_units`;
OFF removes their storage/collection. The earlier complete iteration remains
committed, and cancellation publishes accepted cost without replay. Sleep and
work are measured separately; clock pacing remains enabled for acceptance.
The technique follows Play!'s idle-loop exit and PCSX2's INTC/wait-loop event
advance, with a compiler proof rather than Play!'s5000-read PC heuristic.
Source comparison is not a new reference-emulator or hardware timing result.

## AOT bounded IPU waits

EeWaitLoopPass runs over the module's owned decoded instruction facts before
native CFG construction. It now owns the earlier INTC pattern proof as well.
The lowerer consumes only the admitted backedges and emits guarded helpers;
there is no Runtime discovery, per-PC heuristic or game-specific selector.
AOT packages must be rebuilt to gain the new proof.

The additional pattern is a signed SLTI/BNE timeout test, an increment-by-one
delay slot, a literal timeout/callback path, and a body containing only constant
construction, one B32 IPU_CTRL read and its mask/comparison. A short body
may instead use invariant incoming address/mask/expected registers; their
actual address, BUSY/ECD mask and comparison value are checked at admission. BUSY must be set and
ECD clear. A final DADDU copies the counter into the tested temporary. A second bounded
form admits a single B64 IPU_CMD read followed by BLTZ on its bit 63 BUSY flag;
its actual address is checked separately, and its observed register retains
the pre-event value until the next literal read. No FIFO reads are admitted. Stores,
additional reads, non-invariant incoming dependencies, unsupported slots/strides and
changes to other live state reject the proof. All skipped source words,
including the other CFG block, are checked before admission. A final CFG leader
check rejects foreign entries after the literal read. Untaken wait edges bypass
the extra source admission and waiting helper entirely. Ordinary source,
access, COP0, quota and interrupt checks remain in the resumed native path.

After one actual iteration, the synchronous optional signature 30 import
reemotion_ee_poll_wait_v1(Machine*, max_cost, accepted*) advances real consumers
through EeClock::idle. It is bounded by the next event, the existing 65536-unit
handoff cap, and the counter distance to the callback boundary multiplied by the
original iteration cost. Whole skipped iterations increment both low 64 counters;
the upper 64 lanes are preserved. A partial interval is idle time and does not
invent a retired instruction or counter update. An already eligible CPU IRQ,
wrong address, untaken edge, noncanonical/negative counter, mismatched copy or
reached timeout rejects the shortcut. The callback/timeout path always executes
normally; completed publication and accepted cost survive terminal errors.

Auto uses this compiler proof; interpreter remains literal. This is a functional
performance policy, not cycle-exact equivalence of every intermediate software
poll count. The policy is narrower than recognizing arbitrary timeout or RAM
loops. Host import 30 extends the optional host binding registry; Machine/context,
guest ABI and container layouts are unchanged. Profiling classifies the import
as a clock boundary, and ordinary clock idle metrics include its accepted time.

# EE clock accounting and frame pacing

Status: Runtime frame pacing, weighted native block accounting and shared interpreter
accounting are implemented. Container 3.25 retains Machine/context signature 17
and exhausted-quota import 18. Virtual bus time, VBlank-start pending state and
ungated BUSCLK/H-SYNC timer registers and restricted explicit guest interrupt delivery
are implemented. VU execution-time conversion remains unimplemented. Runtime
compilation/JIT is outside scope.

Optional [EE BOOST mode](pending/README.md#additional-deferred-items) is deferred;
current accounting and device clocks retain nominal timing.

## Execution model

The implementation accumulates weighted original guest instruction cost in
`Machine.ee_cost_fp8`. Native code adds the cost at committed block/control-flow
boundaries through an inline helper; the interpreter publishes completed
instructions through the same Machine accounting. Three fractional bits are
used: eight cost units represent one estimated EE tick. Below the next time
boundary, and without an eligible pending interrupt, execution needs no Runtime
call, host-time query or CPU-context copy.

When execution reaches a quota boundary, the helper publishes the committed
guest continuation and calls the clock Runtime. The clock accepts only the new
cost delta and advances registered tasks at that absolute cost. Device
providers use the same Clock synchronization before time-sensitive MMIO effects.
The clock chooses the next fence from the earliest refresh edge, device event
and authorized execution-credit boundary. Bound paced production execution
refills at credit exhaustion as described above; a device-only boundary does
not require a refill while credit remains. Unbound diagnostic clocks retain
the legacy refresh-deadline wait. Once synchronized, the helper resumes the
same native call chain or the interpreter continues from its retained state.
`cost_key` is an instruction category, not a cycle count.

Machine layout 4 retains a device-owned pending-line hint across CPU masking.
At a normal committed quota boundary, the C helper may invoke the separate CPU
interrupt import after IE/EIE or IM enables an existing pending cause. It does
not call the clock early, alter accepted cost, or deliver from MMIO. See the
[interrupt contract](exceptions-and-callbacks.md#implemented-synchronous-interrupt-profile).

The implemented helper is specified by the
[Machine ABI](aot-runtime-abi.md#shared-machine-layout-5). Accepted cost is never
rolled back on provider failure. Overshoot stays in the cumulative counter;
success must move the next boundary strictly past that counter. This helper's
fp8 model selects eight cost units per tick in the Runtime core. The independent
policy 1 diagnostic baseline remains available with one unit per tick.

### Weighted policy 2

The shared `ps2/ee_cost.hpp` defines `ee-weighted-fp8-policy2` using
PCSX2-inspired estimates, not hardware cycle measurements:

| Family | Eighth-tick units |
| --- | ---: |
| Ordinary integer, NOP, jump, system and COP2 | 9 |
| Conditional branch, including COP1 | 11 |
| Load/store and current packed MMI | 14 |
| Integer multiply / divide, both pipelines | 16 / 112 |
| Ordinary COP1 arithmetic, transfers and conversions | 7 |
| COP1 multiply and multiply/add families | 32 |
| COP1 divide / square root / reciprocal square root | 48 / 48 / 64 |

Fractions survive block boundaries rather than truncating each block to whole
ticks. This profile does not model dual issue, cache/configuration changes,
PCSX2 speedhack scaling or VU latency. Optimized-away guest instructions retain
their original cost. Failure paths charge only the completed prefix.
SYSCALL flushes its preceding prefix; Completed charges once, including KExit
or provider-changed control. NotStarted/Pending do not charge the syscall.
Native-to-interpreter continuation keeps the same Machine without replaying old cost.

This supersedes the earlier prohibition on periodic block/backedge accounting.
Direct native entry and imported calls remain selected. Host signals, arbitrary
host-PC interruption and repeated ELF entry are unnecessary. Accounting alone
cannot invoke CPU callbacks through context-free MMIO; interrupts and scheduling
retain explicit state/continuation contracts.

## Clock domains

One pacing interval is one selected vertical-refresh interval, approximately
1/60 second for NTSC or 1/50 second for PAL, not one second. Preserve configured
rational rates, including fractional modes. In interlaced modes distinguish
fields from complete frames; use the configured vertical-refresh rate.

Keep retired instruction count separate from virtual EE ticks. Both reference
emulators use a nominal 294,912,000 Hz EE clock. Instruction count is not physical
cycle count: issue width, latency, dependencies, caches and device stalls affect
throughput. Implement a versioned count-to-tick policy; existing IR cost_key
values are categories, not cycles. Committed guest work defines virtual time. Host elapsed time limits the amount
of authorized EE execution in paced mode; measured CPU throughput does not
change the nominal guest clock rate.

A one-tick-per-instruction baseline at exactly 60 Hz would permit 4,915,200
instructions per interval; exactly 50 Hz gives 5,898,240. These are approximation
examples, not hardware IPC claims. A refined cost model can keep the reporting
interface. Carry fractional tick/deadline remainders to avoid drift.

## Counting and commit boundaries

Optimized native code uses the [EE quota fast/slow Pass](llvm-aot-backend.md#ee-quota-fastslow-pass)
to isolate the C clock-provider boundary from the small charge/comparison helper.
This changes offline code layout and register allocation opportunities, not
refill timestamps, cost weights, observation points or device advancement. The
slow helper still validates provider success, boundary funding and bindings;
accepted cost survives terminal failures and overflow does not mutate cost.

- Count original guest instructions, including NOPs eliminated by LLVM, rather
  than generated host instructions or LLVM basic blocks.
- Each executed block/control-flow path consumes its precomputed weighted cost once.
  Loops repeatedly charge their path; merges exclude untaken predecessors.
- Capture branches/indirect targets under existing delayed-control rules.
  Executed slots count once; annulled likely slots do not count. Destination
  entry must not recharge its predecessor's branch or slot.
- Preserve committed prefixes at hardware/service observations, faults,
  dispatch and terminal exits. Exclude failed uncommitted instructions.
  Pending completion preserves exactly-once retirement/service ownership.
- Native-to-interpreter continuation preserves accounting watermarks. Sleeping alone
  must not publish an incomplete CPU context or invoke guest callbacks.
- Preserve call ordering relative to device observations. Do not mark clock
  calls pure, readonly or speculatable, or optimize loop reporting away.

## Runtime pacing and hardware time

Each execution instance owns virtual ticks and host execution credit. Under
credit, continue immediately. At exhaustion, refill from the last successful
grant timestamp, waiting for the minimum batch only when necessary. Carry
overshoot rather than dropping charged work. Bound production credit grants
the entire effective elapsed amount, including host descheduling. Explicit
game pauses are removed by Runtime's time projection; this path does not use
the legacy frame-pacer lateness rebase. Guest virtual time advances only through committed
work or explicit device-event idle accounting.

Use absolute monotonic-clock deadlines and ordinary blocking waits, without a
periodic timer thread or signal takeover. Pause/stop/teardown must release a
wait without returning into unloaded code; clock ownership covers native/IR
execution and all in-flight calls.

Timer counters, compare/overflow pending events and VBlank advance from virtual time.
Wall-time pacing does not implement these devices. Time-sensitive MMIO
needs committed-prefix accounting before observation. Sub-frame event deadlines
remain separate from frame pacing; frame-end-only event processing is too coarse
for short timers. VU latency/synchronous execution needs a declared conversion
without double-charging work already represented by EE accounting.

### Registered time consumers

`EeClock::register_task(EeClockTask)` installs named, borrowed time consumers.
The private registry uses `etl::vector` with capacity 16; duplicate names, missing
advance callbacks and capacity overflow return checked errors. Register at
startup before binding Machine or accepting any time. Registration is sealed at
that boundary; there is no concurrent registration, removal or execution-time
registry allocation. Names, callback code and opaque owners outlive the clock.

Each task supplies `advance(owner, absolute_cost)` and optionally
`next(owner, absolute_cost)`. Cost uses the clock's configured units (production
fp8). `next` only queries state; it cannot advance work or create effects.
A zero next deadline means no timed work. The next quota is the minimum
of all nonzero task deadlines and the next refresh boundary. Deadlines must be
strictly future after synchronization; tasks process all work due through the
accepted time, including overshoot. A task without next runs at existing
synchronization points without adding an artificial polling deadline.

Tasks run in registration order before host pacing waits. Production registers
EE timers/VBlank/device time first, then VIF1/VU1 reply consumption, GS feedback,
and IOP/SIF cooperative processing and pending-line publication. IOP retains its
own CPU, scheduler and clock ratio; registration does not merge its state with
EE. Callbacks execute on the EE/IOP/SIF owner. VIF1/VU1 itself executes on its
independent worker, communicating only through its checked Transport; it cannot
call Clock or inspect the EE CPU.
Callbacks cannot recursively advance Clock, execute EE code, deliver EE
interrupt callbacks or borrow EE CPU state. Each callback performs bounded
cooperative work; it must not block waiting for work that only this owner can
execute. CPU interrupt delivery remains a separate published-state handoff
after synchronization.

`charge(delta)`, `synchronize(absolute_cost, optional_boundary)`, Machine `update` and scheduler
`idle` share this path. MMIO synchronizes before its effect, then successful
register writes refresh Machine's deadline from the task registry. A logical
SIF send commits acceptance/channel state before synchronizing, never from the
transport acceptance callback. Repeating an absolute cost charges no new time
but still advances tasks: a newly accepted transfer may have queued work at the
same instant. This does not authorize replaying a committed transfer. Startup
connection deadlines are published before EE entry; KExit flushes the final
under-budget prefix through the same registry.

The optional boundary output reuses only the freshly validated task deadlines
and updated refresh boundary from that synchronization. It is unchanged on
failure. MMIO reads can use it immediately without a second registry scan;
writes still query again after changing device state. Ordinary `next_boundary`
always reads the current registry. No advancement or event is omitted.

#### Read-only INTC observations

Only a physical B32 `INTC_STAT` read may call `synchronize_intc`. Every
registered consumer must provide `observe_intc`; missing capabilities retain
ordinary synchronization. A completed ordinary advance establishes an exclusive
observation horizon at the earlier refresh/device deadline. Equality, a fresh
deadline query after owner mutations, and any declined proof restore the
ordinary path. Each observation still accepts the complete committed EE cost,
checks cancellation and preserves the Machine's real next boundary. It does
not remove guest instructions, VSync loops, periods or host pacing.

The Runtime has a dedicated B32 INTC endpoint: after checked synchronization it
loads the owner snapshot directly, instead of calling the general register
reader. A sealed ordinary advance validates the 128-bit rational/task minimum
once and stores a representable exclusive 64-bit observation horizon. Fresh
queries still revoke it; UINT64_MAX remains a valid exclusive edge, and wider
horizons stay on ordinary synchronization. Rational phases are unchanged.

`set_intc_observer` optionally installs a same-order composite for the entire
registered consumer list. Installation compares names, owners, advance/deadline/
observation callbacks and requires every consumer's passive capability. Earlier
unknown consumers prevent installation; any later successful registration revokes
it. The ordinary registry and its named duration samples remain unchanged.
The Runtime composite executes the same EE -> VIF -> GS -> IOP/SIF predicates;
there is no decimation of input or worker/IRQ checks.

An optional successful observation generation invalidates the controller-masked
interrupt hint on every ordinary advance, including zero delta and work after
the IOP/SIF consumer. Reuse is allowed only at the same generation after all
proofs succeed. Saturation disables hint reuse rather than wrapping. CPU masks
are still checked at their original instruction/quota boundaries. Failed or
cancelled synchronization publishes neither generation nor register output.

The source reference is PCSX2 pinned `3c8df07`, `HwRead.cpp` and
`x86/ix86-32/recVTLB.cpp`: its INTC handler returns status directly, and known
B32 reads can load it directly with the INTC hack disabled. Play! pinned
`16e9087`, `Source/ee/Ee_SubSystem.cpp` and `Source/PS2VM.cpp`, additionally has
idle-loop detection/time advancement. This increment independently implements a
checked dedicated read/observation path; it does not adopt cycle fast-forwarding
or omit guest spin instructions. Source comparison is not a new emulator run.

The EE device proof is invalidated by writes/advancement and certifies an
unchanged INTC status before its timer/raster edge. Only timer values and
non-INTC observations are deferred; their next ordinary synchronization
materializes all elapsed time. VIF requires no retained DMA, pending command,
busy execution or level IRQ. GS requires no retained GIF input, an explicitly
capable Port and acknowledgment of every command sequence, including commands
without payload; queued or unconsumed replies are not quiescence. Failure,
cancellation and level IRQ also refuse the GS proof.

IOP/SIF retains pad sampling, checks queues/reset/module work and both VBlank
phase counts, then uses exact passive IOP accounting within its proven idle
interval. This exact operation refuses a budget-limited partial advance before
changing time. Active guest work, callbacks, DMA, shared-drive changes and any
masked/unmasked counter edge restore ordinary processing. IOP time is accounted
at every accepted observation, rather than accumulated into a later capped
advance. Earlier successful passive accounting is idempotent if a later
consumer declines. The clock accepts the prefix before these callbacks, so a
cancelled fallback cannot lose already accepted time. No callback executes
guest work or publishes transport effects on this path.

All other MMIO reads/writes, SIF sends, quota updates and idle advancement keep
the complete ordered consumer path. These are owner-local C++ capabilities;
Machine, guest C ABI and container formats are unchanged.

A failed task, recursive advancement or a deadline left due is terminal. Clock
retains accepted cost and all prior effects, stops later execution and never
retries already advanced tasks. Diagnostics identify the failing task. All
tasks are advanced before validating their new deadlines because later queued
work may alter an earlier device's event state. Host waiting occurs only after
successful advancement and deadline validation; an event-only boundary does
not sleep to a future frame.

Production now binds the [EE device core](ee-devices.md) to advance bus-time
state and rational NTSC/PAL VBlank-start pending state at published costs.
Registered advancement observes every published delta, including deltas below
the next event.
Masks and acknowledgment are explicit; no guest interrupt callback is invoked.
The external H-SYNC counter source uses the explicit rational raster binding in
[EE timers](ee-devices.md#ungated-ee-timers), independent of host refresh pacing.
Its next unlatched enabled compare/overflow participates in event selection;
there is no Runtime call or iteration for every horizontal edge. Idle progression
can reach Timer3 and then deliver through the scheduler's existing CPU handoff.
HBlank pulse/gate edges, VBlank-end and architectural interrupt entry remain
unimplemented; restricted explicit callbacks use the profile above.
Most DMA completes synchronously without a time budget. Forward VIF1 DMA is
asynchronous: the worker's actual consumed prefix drives completion. GIF DMA2
also retains progress while input arbitration blocks it; registered GS feedback
advances it, and registered DMAC2 callbacks participate in idle wake checks. Pending
VIF1/VU1 feedback requests a handoff boundary at current cost+2048 fp8 units,
not a VU cycle estimate. Submission carries accepted EE cost; host waits never
charge guest time. Slice size 256 and diagnostic PairLimit do not enter EE time
accounting, and host-scheduled completion does not claim cycle determinism.

## Implementation and validation

The independent `reemotion_ee_clock` library exposes `runtime::EeClock` through
`include/reemotion/runtime/ee_clock.hpp`. It has no LLVM or CPU-context dependency.
One execution owner serializes task registration, `charge`, `synchronize`,
`bind`, `update`, `idle` and `stats`; only
`request_stop()` is concurrently callable. The owner joins all execution before
destroying the clock or unmapping native code. Stop alone does not permit unload.

Policy 1 is `ee-instruction-ticks-v1`: each newly retired original EE instruction
adds one virtual tick at the nominal 294,912,000 Hz. This is an explicit throughput
approximation, not a hardware IPC statement or interpretation of IR `cost_key`.
The clock separately exposes retired count for the diagnostic baseline, virtual
ticks, completed intervals, cost units, waits and rebases. Production uses eight
units per tick and reports floor(cost/8) virtual ticks; it does not invent a
retired-instruction count from weighted costs. IR Outcome retains its real count.
SerialResult includes final synchronized clock stats, including under-budget tails.

The EE scheduler may call idle only when no thread is ready and a registered,
unmasked future device event can invoke a supported wake callback. It first
accepts outstanding guest work through update, then advances to the next clock
boundary through the same event/pacing path. A device-only boundary advances
virtual time immediately; only crossing a refresh boundary may wait for host
time. Total cost_units includes this elapsed idle time; idle_cost_units reports
its subset, and no instructions are invented. Cancellation after acceptance
preserves both counters and the Machine
cost. The waiting provider terminates without replaying work. Idle progression
neither runs a synthetic guest thread nor authorizes a device provider to observe
CPU state. The scheduler invokes eligible handlers explicitly on a retained stack.

Options specify rational refresh numerator/denominator (default 60/1), host pacing
(default enabled) and lateness threshold (default four intervals). PAL50/1 and
fractional 60000/1001 are supported. Disabling waits retains virtual accounting;
it does not pause guest execution or freeze virtual time. All ratios must be
positive and represent at least one cost unit and one nanosecond per interval;
the lateness limit must be positive. Production uses eight cost units per
estimated EE tick, while the diagnostic clock uses one.

The cumulative tick threshold for interval n is
`floor(n * 294912000 * units_per_tick * refresh_denominator / refresh_numerator)`.
Production units_per_tick is 8. At60 Hz its first boundary is 39,321,600; at 50 Hz
it is 47,185,920. Counters never reset; overshoot belongs to the next interval.
Absolute wall
deadlines use their own nanosecond fraction. Large deltas locate the last crossed
interval arithmetically and wait once to its deadline; excess ticks remain in the
next budget. Lateness rebase retains rational phase and all virtual counters.
Below refresh, Clock bookkeeping does not query host time, allocate registry
storage or acquire a mutex; registered consumers retain their own work costs.

### Pause boundary

[Game pause/resume](runtime-pausing.md) is implemented through a single-session
ExecutionControl. Existing committed clock and passive-observation checkpoints
retain the current execution call and hand control back to Runtime. Funding
and guest-idle waits also observe pause. VU1 and accepted GS work acknowledge
before `ExecutionControl::paused()` confirms the pause; EE/IOP and devices then remain frozen.

The raw ClockSource continues to advance. Runtime's ExecutionClock subtracts
accumulated pause duration and holds its effective time fixed while paused,
preserving EeClock anchors, execution credit, fractional remainders and guest
cost. Resume recomputes the retained wait from this effective time instead of
replaying a deadline or granting credit for paused wall time. The Scheduler's
own monotonic clock remains active for host/UI tasks.

`request_stop()` and source `cancel()` remain terminal and separate from pause.
`pace=false` remains free-run, not pause. Pause latency is cooperative at existing
checkpoints, not arbitrary host-instruction preemption. See the pause contract
for notification ownership, audio preservation, state acknowledgement and scope.

The Linux host binding uses `clock_gettime(CLOCK_MONOTONIC)` with nanosecond
timestamps and an absolute timerfd deadline on the same clock. A separate
eventfd releases the blocking poll on stop. EINTR preserves the deadline; no
signals, timer thread or busy spin are used. Nanosecond representation does not
promise nanosecond scheduler wakeup accuracy. An optional borrowed
`EeClockHost` supplies monotonic nanosecond `now`, `wait_until` and concurrent
`cancel` callbacks for deterministic verification. Its callbacks/opaque owner
must outlive the clock and all requests; an early successful wait or backwards
timestamp is a host-time error. Timestamps/deadlines fit signed 64 nanoseconds.
`wait_until` returns `EeClockWaitResult::ready`, `cancelled` or `failed`.
Cancellation reports `EeClockErrorKind::stopped`; a host waiting failure reports
`host_time`, including timerfd programming, poll/descriptor and read failures.
Both remain terminal and preserve committed costs. The same distinction applies
to execution-credit waits and the diagnostic frame pacer. This is only a host
C++ callback contract change; guest imports and package layouts are unchanged.

The binding/wait follow-up passes the existing unique Debug `--jobs 8` Runtime
route (230 cases/176865 assertions), including native/interpreter cancellation,
and final focused Clock tests (48 cases/3052 assertions). New cases cover both
paced/unpaced duplicate binding at zero cost, invalid admission followed by a
valid binding, failed initial funding/rebinding, and host failures during
initial credit, subsequent credit and diagnostic frame waits. Release run/GS
tools rebuild with profiling OFF; one Cortex-A55 clock compilation is not
RK3566 execution. No synchronization protocol or lifetime change requires
repeating TSAN. Evidence: ignored `build/analysis/clock-binding-wait-errors`.

Stop or counter overflow before acceptance leaves counters unchanged. Wait
cancellation, invalid host time or deadline overflow after acceptance retains
the committed delta and permanently stops the clock. The caller must terminate,
not retry or replay that prefix. Counter overflow before acceptance may be
reported without poisoning earlier valid accounting.

Core tests belong to the existing Runtime doctest executable and single runner.
They cover literal NTSC/PAL budgets, fractional tick/deadline carries, overshoot,
bulk charging, rational lateness thresholds, rebases, disabled waits, cancellation,
concurrent wait release, overflow and invalid host callbacks/time. Registry tests
cover task order before pacing, combined deadlines, untimed tasks, repeated
absolute synchronization, startup/capacity validation, retained failure effects
and recursive-entry rejection. They do not
prove hardware timing accuracy. Current execution regressions use the repository's
Debug `-j8` runner and O3 for ordinary generated artifacts/native execution;
focused lowering and mandatory Pass checks remain scoped to their semantic
boundaries. Earlier all-mode results below are historical evidence, not a
current acceptance matrix.

Historical core validation: the ordinary Debug unified unit run passed all 37
checks in 322.196 seconds. The Runtime suite passed 78 cases, including 14 clock
cases. That run produced `build/ee-clock-core-tests.log`. Existing serial, COP1
and VU execution regressions in that earlier increment were unpaced.

Historical Machine/helper validation: the ordinary Debug unified full run
passed all 46 runner checks in 323.328 seconds; the lowering suite passed 76 cases
and the Runtime suite retained all 14 independent clock-core cases. The run
covered Machine/template layout and alignment, unified entry, direct quota
boundaries/overflow/non-replay, conditional O3 helper calls, four-mode LLVM/object
verification, container 3.25 and serial/COP1/VU/native-to-IR regressions. That run
produced `build/machine-stub-tests.log` and regenerated serial LLVM/object/package
artifacts. This verifies the helper contract, not production guest pacing.

Historical integration evidence: one unified Debug runner passed all 47 checks,
including 83 lowering cases and 82 Runtime cases. That run produced
`build/ee-pacing-tests.log`. Inject clocks to test budget crossing, overshoot,
fractional rates, lateness and interruptible waits deterministically. Guest tests
cover loops, untaken/likely branches, slots, failures, KExit and native/IR handoff
for exact count ownership. Wall-time tolerances alone are insufficient evidence.

The regenerated `build/homebrew/hello-reemotion-serial/serial.O3.ll` uses constant
block costs. LLVM currently retains the ordinary-inline quota helper as an
internal call; only its exhausted path calls the external Runtime clock.
This is a compiler inlining choice, not evidence of measured throughput.

Sources and comparison limits are indexed under
EE virtual clock and frame pacing.

## Quota Pass ownership

Lowering now emits original opcode/cost-category metadata at operand-bearing commit markers instead of computing weights or building quota control flow. `EeQuotaPass` computes policy 2 costs before any generic optimization, including `none`, and inserts ordinary-inline C quota calls. C helpers retain overflow checks, dynamic syscall cost selection and failure state publication. All markers disappear before exported LLVM/object output.

Raw-instruction package interpretation and standalone IR interpretation share the instruction executor and weighted policy. Completed control transfers/slots, syscalls and exits publish accepted work; failed instructions charge only their completed prefix. Native Dispatch retains the same Machine and clock, without resetting costs or replaying device work. The container stores execution configuration and original bytes, never serialized IR. This changes compiler ownership, not pacing units or the event-provider boundary.

Ungated BUSCLK Timer compare/overflow deadlines now participate in the device
provider. MMIO observes accepted fp8 cost and shortens the next boundary after
successful register writes. Pending state does not execute guest callbacks or
schedule threads. See [EE timers](ee-devices.md#ungated-ee-timers).

## EE-owned IPU event profile

The IPU consumer remains in the ordered EE clock registry, ahead of GS and IOP
feedback. It advances the directly borrowed IPU state on EE; there is no worker
receipt or future candidate to publish. MMIO and ordinary clock observations
move actual FIFO prefixes until real input/output/control backpressure. Channel
and RAM effects precede IRQ publication. Input/source reads remain on EE.

The consumer has no synthetic next deadline: no `cost + 1` retry and no invented
per-macroblock latency. A blocked channel cannot progress without its missing
input/output/control event. A runnable command is processed at the current
observation; this does not charge guest instructions or move the accepted clock.
The current profile is functional, not cycle precise. It replaces the rejected
cross-thread fixed-latency experiment, whose virtual delays shifted PCM onset.
See [multimedia](multimedia.md#ee-owned-ipudma-current).
