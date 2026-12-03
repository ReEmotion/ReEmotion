# EE DMA and virtual events

This component supplies checked DMA and virtual events. Most DMA is synchronous;
forward VIF1 DMA observes asynchronous worker consumption.
[GIF Path3 DMA](gif-paths.md) retains captured suffixes while masked, paused or
blocked by another path, completing only from actual consumption. GIF MMIO and
Path1/2/3 arbitration belong to this EE owner, not the Vulkan renderer. Restricted graphics
is provided by the separate GS backend; DMA latency is not modeled.
CPU-facing interrupt delivery belongs to the execution owner,
never to this device provider. `EeDevices` owns
single-execution-owner register state and borrows the same RAM/scratchpad view
used by native and interpreted EE execution. The view and GIF receiver outlive it.

IPU/DMA3/4 also execute on this EE owner. Starting a channel arms observation
service after the initiating store retires; actual 128-byte FIFO acceptance and
output determine partial MADR/QWC/STADR/RAM commits before IRQ publication.
Starvation, output backpressure and DMAC gates retain active work without a
media host thread, future-time force commit or synthetic retry tick. See
[IPU ownership](multimedia.md#ee-owned-ipudma-current) for source lifetime,
supported chain tags, independent reset and command-versus-DMA completion.

DMA0/1 and VIF FIFO/register integration are described in the
[VIF contract](ee-vif.md). The command processor shares VU0 backing and uses a
device-only execution capability; it never borrows the EE context. VIF1/VU1
state is instead worker-owned behind a checked Port. EE retains source capture,
DMAC registers and INTC. Copied input acceptance, actual parser progress and VU
completion are distinct; pauses gate later chunks and explicit stop preserves
consumed prefixes without signaling completion. EeClock consumes replies after
EE devices and before GS/IOP/SIF. Idle waits can advance a registered DMAC1 or
VIF1 interrupt; host waiting does not advance guest time.

## SIF register bank

The product integration runs EE, IOP and SIF on one host execution
thread. Owner-confined communication state needs no cross-thread locks or
atomics. Guest waits must permit the owner to advance the other processor;
queued responses cannot reenter a send before its effects commit. Separate
guest clocks and schedulers remain separate. See the
[IOP execution model](iop-offline.md).

EeDevices owns the shared four-word physical SIF bank used by B32 MMIO and
generic HLE SetReg/GetReg. Only`0x1000f200/210/220/230` are admitted; holes,
control registers and other widths remain Unsupported. Initial words are zero,
including IOP-ready flags. Sender flag writes set bits, receiver flag writes
clear bits; communication addresses are assignments by their owning side.
`sif_registers()` borrows this bank for a future serialized peer, without a CPU
pointer or implicit IOP execution. EE software SYSREG storage is separate.
See [the register-service ABI](aot-runtime-abi.md#sif-communication-register-services).
SIF0 and SIF1 accept the restricted serialized receive/send profiles below.
The product peer implements queued command/RPC and restricted IOP execution.
Transport alone supplies none of those services. Restricted guest delivery
is described in the [interrupt profile](exceptions-and-callbacks.md#implemented-synchronous-interrupt-profile).

### Serialized peer lifecycle and input

`SerialOptions.sif_peer` optionally borrows a complete `SifPeer` binding through
execution and disconnect. `connect`, `poll` and `disconnect` are all required;
an incomplete binding rejects before entry. Each attempted connection receives
exactly one disconnect, including a failed attempt. Disconnect occurs after
guest/provider frames have returned, while the device and its backings still
exist. The canonical IR execution API accepts the same optional final argument.
The CLI binds IopSifPeer by default; `--iop disabled` and default library calls
leave it unbound. Only a connected provider that completed its own HLE startup
publishes readiness flags.

Each connect/poll callback receives a temporary `SifPeerPort`: read the shared
physical register bank, write it in the IOP direction, or submit a checked SIF0
destination chain. A checked `capture_ee` returns an owned copy of a bounded
physical EE RAM source for FileIO data transfer. It exposes no CPU, Machine or
raw RAM pointer. Neither port references nor borrowed spans may escape a callback. An
outgoing `Sif1Receiver` remains a separate explicit binding; its acceptance
callback must queue any reply in its own storage rather than reenter DMA or EE.

Polling is a registered `EeClockTask` on the single execution owner, after the
EE device time task. Quota/clock updates, MMIO synchronization and fully committed
logical SIF sends use this same registry before publishing the interrupt hint.
Task callbacks run before host pacing waits, without recursive transport entry.
It can commit incoming bytes and channel completion but cannot deliver guest
callbacks itself. The scheduler subsequently acknowledges eligible DMAC causes
and invokes the guest handler through its existing CPU handoff. This also lets
an idle semaphore wait observe an already queued reply during clock update.
There is no background thread or polling of ordinary guest loads. An optional
next-event callback exposes queued peer work to the idle owner; it does not
create an asynchronous wait. IopSifPeer advances its own IOP scheduler there.

Zero means successful connect/poll. Any nonzero value is terminal, including an
unknown status. Input failure is latched; neither polling nor committed effects
are replayed while unwinding. Failure after accepted SIF sending preserves its
Completed reply/transaction and terminates, never retries the outgoing request.
A receiver rejection still leaves that individual
DMA batch untouched under the receive contract. Disconnect is cleanup only and
cannot resume EE. Default-unbound execution never creates CMDINIT, RPCINIT or a
reply. A fixed test peer exercises real SDK command/RPC guest code; it is not a
product service implementation or evidence of IOP execution.

### SIF0 destination-chain reception

Starting channel 5 with CHCR `0x104` or `0x184` arms destination-chain reception.
QWC must be zero; resumed partial payloads, normal mode, TTE, address-stack bits
and other low-half controls are unsupported. The channel remains busy when no
peer has supplied input. Arming does not clear pending D_STAT completion, write
RAM, set IOP-ready flags or invoke a guest handler. DMA enable and D_PCR's
channel-enable gate apply at both arming and reception.

Clearing CHCR.STR stops reception at the serialized complete-batch boundary.
The HLE `sceSifStopDma` service performs that change through the checked MMIO
provider. It neither undoes committed bytes nor acknowledges an interrupt.
Further peer input is rejected without effects until the channel is rearmed;
the owner retains any rejected input. No asynchronous cancellation is implied.

`EeDevices::receive_sif0` accepts a serialized peer's complete little-endian
tag/payload batch. Each tag occupies 16 bytes and its QWC counts following 16-byte
payload units. Destination IDs0/1 continue; ID7 ends the chain. IRQ with TIE also
ends it after the tagged payload. The high half of CHCR records the last tag;
MADR advances past its destination payload and QWC becomes zero. A batch without
an ending tag is accepted but keeps STR set for the next batch. A terminal tag
must be the last tag in that batch; subsequent traffic stays with the caller.
No partial-tag/payload FIFO, latency or stall-control behavior is claimed.

Destinations use physical DMA addresses: main RAM or the high-bit-selected
scratchpad. Both require quadword alignment and complete backing bounds; CPU
aliases and wrapping scratchpad writes are not inferred. Priority-controlled
tags and unsupported tag IDs reject. All tags, lengths and destinations are
checked, then payloads are captured before any write, including aliased input.
Rejected batches have no memory/channel/completion effects. A protected EE code
destination aborts under the existing original-code policy, even for identical
bytes. No caller buffer is retained after return.

On successful terminal reception, data commits before STR clears and channel 5's
D_STAT pending bit is set. Masking and acknowledgment use the existing DMAC
rules. This is a host-owned, single-owner input boundary for a future IOP/service
provider, not an implemented IOP, RPC completion or guest callback dispatcher.

### SIF1 synchronous send

`Sif1Receiver` is an explicitly borrowed host peer, bound before execution.
Its logical `accept_dma` callback receives the complete SDK descriptor batch:
destination, original byte length, attributes and captured quadword-padded
source bytes. Supported attribute bits are INT_I/2, INT_O/4 and ERT/0x40;
they are preserved for the peer, not interpreted as an implicit RPC or callback.
Sources use checked RAM/scratchpad DMA offsets. CPU aliases and approved static
mapping stages are translated by the HLE adapter before device submission.
Destination addresses remain raw peer addresses; this layer does not silently
mask them or install IOP memory.

`submit_sif1` admits 1–32 descriptors with positive lengths of at most 65535
quadwords each. Sources require 16-byte alignment and full padded backing bounds;
destinations require 4-byte alignment. Capture every source before calling the
peer, including overlapping descriptors. DMA enable and channel 6's PCR gate
apply. Missing providers, busy channels, invalid records and unsupported
attributes reject without peer, channel, completion or transaction effects.
Successful acceptance advances MADR past the last padded source, clears QWC/STR
and sets D_STAT bit 6 before returning a fresh positive opaque transaction ID.
IDs are not reused; exhaustion fails before acceptance. TADR is not synthesized
from an invented BIOS-private tag-table address.

The separate `accept_fifo` callback receives raw channel 6 normal/source-chain
output. REFE/CNT/NEXT/REF/END, TTE and IRQ+TIE are supported. TTE appends only
the upper 8 tag bytes before each payload. Address-stack CALL/RET, REFS stalls,
priority-controlled tags, interleave and resumed chain QWC reject. Chains are
bounded to 65536 tags and total captured output to 32 MiB. Validate/capture the
entire chain before acceptance; only then publish final channel state and
completion. Raw FIFO transactions do not acquire HLE IDs.

Both callbacks accept synchronously with status 0 or reject before effects with
Unsupported/3 or HostFailure/4; every other status becomes HostFailure. They
must not retain spans, reenter DMA, observe EE context or invoke guest callbacks.
Binding owners outlive all provider/native frames. Logical SDK batches preserve
the descriptor contract without claiming a byte-for-byte reproduction of the
BIOS's internal source-tag table. No partial FIFO, queued completion, timing
delay, IOP boot flags or reset/module/RPC response is manufactured.

## Synchronous DMA

Besides the SIF profiles above, channels are GIF/D2, fromSPR/D8 and toSPR/D9. Their transfers finish
inside the CHCR start write. Normal mode supports all three channels; source
chain mode supports GIF. Channels outside these profiles reject a start. Interleave,
scratchpad chain, tag transfer, tag-controlled priority and REFS stall control
are unsupported. Nonzero initial chain QWC/resumed chains are also unsupported.

Channel CHCR/MADR/QWC/TADR/ASR0/ASR1/SADR registers, D_CTRL enable/arbitration, D_STAT,
D_PCR and INTC_STAT/INTC_MASK are explicit state. D_STAT acknowledges low-half
pending bits by writing one and toggles high-half mask bits. Defined status bits
are0–9 and 13–15; defined mask bits are16–25 and 29–30. Reserved bits stay zero,
and bus-error 15 has no mask. Interrupt queries include channel/stall/MFIFO
masked pending state and unmaskable bus errors, without delivering callbacks.
The [HLE DMAC controls](aot-runtime-abi.md#dmac-handler-registration-and-control)
write only changed mask bits and preserve completion status. INTC_STAT is
write-one-to-clear; INTC_MASK toggles written mask bits. Only aligned four-byte
device accesses are accepted by this profile; unsupported accesses leave state
and output values unchanged. Release/arbitration cadence is retained without
adding simulated latency. gsKit initialization can clear SQWC/RBSR/RBOR;
nonzero interleave/MFIFO settings reject. Other D_CTRL modes and device registers
are pending.

GIF chains accept REFE, CNT, NEXT, REF, CALL, RET and END. The two-level return
stack is reflected in ASP/ASR. Address bit 31 selects scratchpad storage; RAM
addresses are physical, not EE virtual aliases. Tags are not GIF payload.
Malformed alignment, ranges, stack state, unbounded chains or transfer sizes are
rejected before device effects. Normal scratchpad transfers wrap SADR within its
independent 16 KiB backing. Destination code protection is checked before mutation.

The GIF receiver accepts a complete ordered byte span or rejects it without
effects. The core buffers and validates the entire packet before that call.
Completion clears STR and QWC and sets the channel's D_STAT bit only after data
acceptance/copy. A rejected start preserves the previous channel state. No
partially accepted transfer is replayed. This receiver is a transport boundary,
not itself a GS renderer. The explicit [GS port](gs-vulkan.md) decodes accepted
GIF bytes and supplies fence-completed FINISH/SIGNAL replies separately from
DMAC acceptance. Simulated DMA timing and concurrent guest DMA remain deferred.

## BC0 and coherent CACHE

BC0F/BC0T sample D_STAT and the D_PCR condition-selection field before executing
their delay slot. D_PCR bits 0..9 select the condition channels; bits 16..25 are
the separate priority-enable fields. The predicate is
`((D_STAT | ~D_PCR) & 0x3ff) == 0x3ff`; it is not permanently true.
Native and interpreted execution share the C semantic predicate and preserve
captured control and committed-prefix quota rules on failure.

The selected coherent-memory profile implements the CACHE operations present
in SDL Hello: DXLTG/0x10 overwrites TagLo with zero, representing no resident
dirty cache line; DXWBIN/0x14 and DHWBIN/0x18 require no memory writeback or
invalidation because ordinary backing is already coherent. These successful
operations still retire and consume their original instruction cost. Other
operations are Unsupported. This does not emulate real cache residency, hit
diagnostics, lock state, timing or instruction-cache self-modification.

## Virtual time and event state

Accepted EE cost uses fp8 units at 294912000 estimated EE ticks per second.
`advance(absolute_cost)` rejects backwards time and updates a monotonic bus-time
counter at 147456000 ticks per second (`cost / 16`). SDK GetTimerSystemTime combines Timer counter values with its guest overflow
handler; that guest callback path is not implemented here.

Rational NTSC/PAL refresh boundaries generate VBlank-start pending state in
INTC bit 2. Pending state survives masking until acknowledgment. The next event
deadline feeds EeClock's existing quota boundary selection; every published cost
delta advances devices, while CLOCK_MONOTONIC absolute waits continue to pace
host execution. The serial Runtime registers this event core with the selected
refresh ratio through `EeClock::register_task`. CPU work accepted within a native region is observed at its next
published boundary, not from host wall time or per-instruction callbacks.

The core provides pending/mask/acknowledgment queries, not guest handler calls.
The execution owner uses these queries through the explicit CPU interrupt import;
it never obtains CPU state from the device backing or an MMIO callback.
VBlank-end/HBlank timing, interrupt-driven semaphore wakeups and precise
interrupt entry are pending. HLE now owns [INTC handler registration/control](aot-runtime-abi.md#intc-handler-registration-and-control),
and the explicit quota CPU handoff can invoke proven handlers. Timer compare/overflow pending state is implemented
as described below.
DMA completion updates DMAC pending state after data effects and can be queried
independently of INTC VBlank state.

## Validation boundary

Host tests cover channel data and completion order, rejected starts, GIF chain
payloads, scratchpad wrapping, BC0 predicates and delayed branch execution,
coherent CACHE effects and virtual-time masks/acknowledgment. Fresh SDL Hello
is lifted, lowered, emitted as an object and linked without guest execution.
Restricted IOP/RPC and [GS presentation](gs-vulkan.md) now supply the original SDL Hello path; broader hardware remains unsupported.
Sources are indexed in technical references.

## Ungated EE timers

`EeTimers` owns four 16-bit counters at physical`0x10000000`, `0x10000800`,
`0x10001000` and`0x10001800`. COUNT/MODE/COMP occupy offsets 0/16/32; HOLD is
readable/writable only on timers 0/1 at offset 48. Exact aligned B32 accesses are
required. COUNT/COMP/HOLD retain low 16 bits and read high 16 as zero. SBUS-triggered
HOLD capture remains unavailable.

Supported MODE clocks are BUSCLK, BUSCLK/16, BUSCLK/256 and external H-SYNC.
One BUSCLK tick uses 16 fp8 cost units. Fractional prescaler phase is retained
between virtual-time advances; COUNT writes and clock changes reset this local
BUSCLK phase. Stopped timers do not accumulate elapsed time. Enabled gating and
reserved MODE bits reject before effects. Zero-return resets COUNT at COMP, including COMP0's
wrap boundary, and bounded arithmetic folds multiple periods without iterative
catch-up or integer overflow.

Counter state is materialized at COUNT reads, relevant register writes and an
unlatched interrupt deadline. Ordinary device advancement updates accepted time
and checks four cached deadlines, without repeatedly recalculating all counts.
COUNT reads project a copy; they cannot consume an IRQ, move another timer's
deadline or change stopped-interval accounting. HOLD writes leave COUNT and its
deadline untouched. MODE/COUNT/COMP writes settle elapsed time under the old
configuration before changing it. Masked deadline queries do not freeze timers.
This follows the counter-on-observation/event approach in PCSX2, while retaining
ReEmotion's existing exact rational H-SYNC and flag rules.

External H-SYNC uses one common absolute edge timeline. With frequency `N/D`
Hz and accepted fp8 cost `c`, its edge index is
`floor(c * N / (2359296000 * D))`. An enabled interval counts the difference
between its endpoint indices. COUNT writes, clock-source changes and stop/start
do not rephase the external source; disabled intervals are never caught up.
The next compare/overflow deadline uses ceil division of the absolute edge
index, avoiding drift from rounding individual horizontal periods. Intermediate
arithmetic uses 128 bits, and an unrepresentable future deadline returns no event.
All four counters observe the same source, including Timer3/INTC12.
One owner-local cached edge index is valid until the next exact horizontal
boundary; a rate change settles the old external counts before invalidating it.
Internal power-of-two prescalers use shifts and masks. Neither optimization
changes the accepted virtual time, compare/overflow boundary or guest budget.

`EeHsyncClock` is an explicit startup binding, independent of host pacing and
absent GS registers. The default functional profile uses NTSC15750000/1001 Hz
(`60000/1001 * 525/2`); callers can select PAL15625/1. This is a declared HLE
timing profile, not a claim of exact GS raster behavior. Ratios must be positive
and permit at most one edge per fp8 unit. Runtime rejects an invalid startup
binding before installing guest backings. No HBlank pulse width, gate edge,
GS mode change or VBlank-end behavior is implemented by this clock.

Enabled compare/overflow events latch MODE EQUF/OVFF and assert INTC bits 9–12.
MODE flag writes are write-one-to-clear; acknowledging INTC alone does not rearm
a latched event. The next unlatched enabled event participates in the earliest
quota boundary alongside VBlank. This follows the hardware register contract and
PCSX2 comparison, rather than adopting Play!'s different flag-latching policy.

The serial MMIO provider synchronizes timers from accepted EE cost before an
access through the registered Clock path. It borrows Clock and the cost and
next-boundary scalars until all execution frames return; it cannot observe CPU
state. Successful register writes can bring
the boundary forward. Time is observed at published guest-region boundaries, so
this weighted functional profile is not cycle-exact instruction timing. It never
executes a guest interrupt handler or switches EE threads inside MMIO.

Tests cover prescalers, common external phase, stopped intervals, rational
NTSC/PAL rates, rejected modes, flag rearming, multiple wraps and overflow-safe
deadlines. Canonical IR, raw and O3 native execution compare Timer3 reads and
final costs. The interrupt fixture checks Timer3 callbacks and actual COUNT;
the scheduler test wakes a retained idle thread at the same external deadline.
Restricted Timer2 SDK TimerAlarm execution is covered separately. H-SYNC is a
prerequisite for kernel SetAlarm's Timer3 path. The separate real-SDK fixture
checks its uploaded allocation/cancellation hooks while callbacks are masked,
then executes the scoped Timer3/user/resume chain with application callbacks,
rescheduling and idle wakeup. That adapter belongs to the HLE execution owner,
not MMIO; see [kernel helpers](aot-runtime-abi.md#guest-installed-scalar-kernel-helpers).
