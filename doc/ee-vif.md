# EE vector interfaces

## Execution ownership and storage

`EeVif` is a streaming command processor. VIF0 remains on the EE/IOP/SIF
execution owner and borrows the existing 4 KiB VU0 memories. VIF1, its partial
command state and separate 16 KiB VU1 memories belong exclusively to the
independent VIF1/VU1 worker. EE keeps DMAC capture, registers and INTC, using a
checked `Vif1Port` rather than borrowed VU1 spans. Two1024-entry SPSC queues and
a fixed 32 MiB copied-input ring carry requests/replies. See
[VU1 worker execution](vu1-execution.md) for ordering, backpressure and shutdown.

The memory-view ABI, package protocol and native imports are unchanged. VIF
registers and FIFOs use the existing physical MMIO route and its packaged
aliases. The loader does not pre-upload a microprogram.

## DMAC enable and global suspension

B32 DMAC_ENABLER0x1000f520 and ENABLEW0x1000f590 read the same owner-local
latch; only ENABLEW is writable. Bit16/CPND suspends DMA bus progress together
with existing D_CTRL/PCR gates. A CHCR start while CPND is set retains the
channel registers in a fixed ten-channel deferred set; clearing STR cancels
that deferred work without effects or a completion interrupt. Clearing CPND
starts eligible retained channels once, using their then-current source bytes.
Other latch bits are preserved, without inventing additional hardware behavior.

VIF/GIF DMA cannot submit later input while suspended. An already accepted
VIF1 worker chunk still reports its actual consumed prefix; suspension neither
rolls it back nor authorizes another chunk. CPU FIFO writes remain independent.
SIF0 readiness and acceptance, and logical SIF1 submission, obey the same gate.
Actual copies alone update addresses/QWC and completion flags.

This follows pinned Play! `DMAC.cpp`/`Dmac_Channel.cpp` and PCSX2 `Dmac.cpp`:
both retain the latch and use bit 16 to stop transfers; PCSX2 restarts queued DMA
when that bit clears. Their reset values differ (Play!0, PCSX2 hardware reset
0x1201); this HLE device keeps Play!'s zero initialization. This is functional
suspension, not DMA arbitration or bus-cycle timing accuracy. The reached game
read at EE0x108c18 previously terminated with unsupported MMIO.

## Commands and memory writes

The implementation supports NOP, STCYCL, ITOP, STMOD, MARK, STMASK,
STROW, STCOL, MPG, and UNPACK in scalar, V2, V3 and V4 32/16/8-bit forms plus V4-5.
VIF1 additionally keeps BASE, OFFSET, TOP/TOPS, ITOP/ITOPS and double-buffer
state. NUM zero denotes 256 transfers. MPG wraps at the selected MicroMem
capacity; UNPACK wraps at the selected DataMem capacity. The source stream
aligns to a word after an UNPACK payload, not a quadword.

Supported UNPACK writes perform sign/zero extension, scalar broadcast, observed
V2 pair replication, masks, row/column replacement and offset/difference modes.
Skip cycles preserve skipped memory. Filling cycles consume no source and count
toward NUM, including CL zero and encoded WL zero (256). Their DATA value is
deterministically zero before mask/mode processing; ROW, COL and protected
selectors still apply. This follows Play!'s functional fill implementation,
without claiming hardware-prefetch data accuracy. Masked lanes remain untouched,
and only input-selected lanes update ROW in difference mode. V4-5 bypasses addition
decompression. PCSX2's mode 3 row-replacement behavior is also modeled; it is
outside the manual's three documented addition modes.

The manual leaves V3 W indeterminate. When another source vector follows, its X
is peeked as the current W, matching PCSX2's lookahead. That source component is
retained for the next vector rather than consumed twice. Final W is zero; the
parser never reads past the declared source payload or changes results with DMA
fragmentation. Programs requiring a defined W should mask it or supply V4.

Commands and payloads can span FIFO writes, DMA requests and DMA tags. Up to
one element is buffered in a fixed 16-byte array. An incomplete element has no
memory effect, while already completed elements remain visible. Interface reset
discards partial input without resetting VU registers or clearing its memories.

VU0 MSCAL/MSCALF and MSCNT use the existing synchronous VU0 selector. This
retains full-byte native validation and interpretation on a miss. FLUSHE observes
the selected synchronous completion convention. VIF1 FLUSH/FLUSHA and MSCALF
require an explicit GIF-wait capability, now bound by Runtime to the EE-owned
GIF arbiter; absence in isolated use is an error, never fabricated completion. VIF1 interprets current uploaded MicroMem on its worker, serializing
VIF input with active VU execution while EE continues. Absent providers in
isolated device use still fail explicitly.

Offline VU0 upload discovery does not yet reconstruct these DMA/VIF command
streams. The new VIF startup case therefore uses native EE with interpreted VU0
on a catalogue miss. It does not establish ahead-of-time discovery of a VIF
upload. Offline VU1 snapshot discovery and VIF1 upload collection have been
removed. VU1 uses actual runtime uploads regardless of their guest source. See
[VU1 program sources](vu1-execution.md#runtime-program-sources).

MSKPATH3 and DIRECT/DIRECTHL now use the worker output acknowledgment path;
FLUSH/FLUSHA/MSCALF use actual GIF input drain. Direct zero immediate denotes
65536 qwords; output waits retain decoding state and expose VGW. See
[GIF paths](gif-paths.md). Force-break/force-stop remain unsupported.
Restricted reverse VIF1 reads remain implemented as described below.
Unsupported input latches a terminal stream failure;
it is not silently consumed as NOP.

## Interrupts and retained input

An unmasked I bit raises STAT.INT and the corresponding INTC pending line after
the command and its payload commit. Ordinary commands also set STAT.VIS and
stall subsequent input. MARK raises INT without creating a stall and can pass
an existing stall without clearing it. ERR.MII suppresses the command interrupt.
FBRST.STC clears INT/VIS and resumes retained input exactly once; INTC pending
acknowledgment is separate. Reset clears partial/queued input and terminal
failure, preserving configuration (including ROW/COL), committed memory and VU
working state. VU FBRST.RS1 is a separate execution-control reset; reset-generation
acknowledgments prevent stale replies from modifying new state.

CPU FIFO writes retain at most 128 bytes on VIF0 and 256 bytes on VIF1. A write
exceeding remaining capacity is rejected before effects. STAT.FQC reports queued
quadwords rounded upward. Partial command/element storage remains separate.
DMA uses a consumed-byte reply and retains its own validated suffix rather than
copying an arbitrary transfer into this small FIFO. A CPU FIFO write cannot
overtake an active retained DMA stream.

## DMA and failure boundaries

VIF1 STAT.FDR selects the restricted reverse path. CPU FIFO reads consume
renderer-provided local-to-host quadword data through the checked GS readback
provider. Reverse DMA1 supports normal transfers into validated RAM/scratchpad
with bounded staging; source-chain/TTE modes reject. Each copied prefix updates
MADR/QWC before another read, and completion publishes D_STAT only after the
whole accepted transfer finishes. Missing providers or invalid modes/ranges
fail explicitly. This is not general reverse VIF command processing. See
[GS guest transfers](gs-vulkan.md) for BUSDIR, HWREG and GPU completion.

DMA0 and DMA1 accept forward normal/source-chain transfers through the same
validated RAM/scratchpad capture as GIF DMA. TTE contributes exactly the upper
eight bytes of each source tag before its payload. REFE, CNT, NEXT, REF, CALL,
RET, END and the existing TIE termination rule retain source-chain ordering.
REFS/stall routing, MFIFO, interleave and initial in-progress QWC remain outside
this functional profile.

All source ranges and tag traversal are checked before delivering the captured
stream. The owned capture is bounded by the existing 32 MiB DMA limit. When IRQ
stalls the stream, retain the byte cursor and decoded tag/return-stack state.
MADR/QWC reflect accepted whole quadwords; a sub-quadword cursor remains private.
TTE consumes tag bytes without charging payload QWC. Source RAM changes after
capture cannot replace the retained suffix. D_CTRL and D_PCR gate resumption;
an explicit channel stop first observes the worker's consumed prefix, discards
only unconsumed input and does not publish completion. Forward DMA1 submits one
4 KiB chunk at a time; queue acceptance is not parser consumption. Already
accepted progress remains visible while D_CTRL/D_PCR pause later submissions. Completion clears STR/QWC and publishes D_STAT only after all
captured input is accepted. A command can execute VU work or commit memory
before a later command fails;
such a stream latches HostFailure and must terminate without replay. Reset does
not undo previously committed effects. This differs from a rejected source
range, which has no VIF effects or DMA completion.

## Evidence and remaining chain

Focused doctests cover every packet split of a wrapping MPG and V3 lookahead,
byte-at-a-time UNPACK, literal format results, padding, masks, difference
accumulation, skip/fill cycles, NUM256, separate VIF1 state, reset, failure
latching, start/wait capabilities, FIFO bounds and IRQ continuation. DMA checks
include normal/chain/TTE completion, paused CALL/RET state, source mutation,
controller gating, explicit stop and terminal committed-prefix progress.
The grouped `homebrew-ee` adds serial actual/expected reports for real EE
FIFO/DMA uploads, VU0 startup
and independent VIF1 registers, protected V3 lanes, fill masks and IRQ/STC DMA
continuation. It is run native-first, auto and interpreter by the existing
runner. The added VU1 case checks a high MicroMem entry, vector results and
TOP/ITOP across MSCNT and legal E delay arithmetic. A package test requires
actual native EE entries in auto, two interpreted VU1 invocations and 24 retired
pairs in both engines, comparing the complete literal reports. VU1 native
candidates are never invoked. This does not establish GIF multi-path support.

VU1 interpretation and the independent VIF1/VU1 worker are implemented; discovery
and AOT optimization are deferred.
Next functional work includes VU1 timing and GIF path arbitration. Remaining VIF
control modes must be connected alongside those paths.
See the source index.
