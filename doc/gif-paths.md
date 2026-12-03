# GIF paths and worker graphics output

## Ownership and ordering

`GifPaths` belongs to `EeDevices` on the EE/IOP/SIF owner. It arbitrates Path1,
Path2 and Path3 before the existing GS Transport. EE remains that Transport's
only producer; Vulkan/Core execution stays on the main thread. The VIF1/VU1
worker sends copied output requests through its existing reply SPSC and waits
for an explicit consumption acknowledgment. It never calls an EE callback or
accesses guest RAM, CPU, Machine, GS state or Vulkan.

The worker has one preallocated 32 MiB output buffer in addition to its32 MiB
input ring. A single outstanding output request owns those bytes until EE has
consumed them. SPSC release/acquire publishes bytes; an acknowledgment sequence
and condition notification return ownership. An EE-local `GifInputPort` services
requests even while a synchronous VIF query waits. It can advance retained
Path3 DMA, avoiding a FLUSHA/query deadlock that would otherwise require an EE
clock callback from the worker. No extra thread, MPSC conversion, guest ABI,
container change, Runtime LLVM/JIT or Scheduler-on-EE is introduced.

Stop/reset remain independent of full queues. Reset revokes a pending request
by generation, clears its queued request flags and preserves already accepted
GS effects. A worker cannot reuse output storage while EE is consuming it.
Unfinished output is canceled at shutdown before worker join and backing
teardown. Failure after partial consumption is terminal; no prefix is replayed.

## Arbitration and MMIO

A path keeps the output until its packet's EOP payload finishes, including
multiple GIFtags before EOP and fragmented headers/payloads. At an idle boundary,
queued Path1 precedes Path2, which precedes Path3. A higher-priority request
cannot split another path's PACKED/REGLIST packet. IMT permits Path1 or ordinary
DIRECT to interrupt Path3 IMAGE at an admitted qword boundary. EOP then restores
that suspended Path3 parser. DIRECTHL waits for Path3's packet end, including
when IMT is enabled. This is functional arbitration, without cycle-accurate
transfer quanta or latency claims.

MSKPATH3 and GIF_MODE.M3R block the next Path3 packet, not the remainder of an
already active packet. The unconsumed suffix remains owned by its sender.
GIF_CTRL.PSE and reversed BUSDIR stop admission; unpause/unmask/resumption
continue the retained cursor. GIF_STAT reflects M3R/M3P/IMT/PSE, interrupted
Path3, queued requests, active path/output, direction and the actual CPU FIFO
occupancy. Requests are not inferred from renderer completion or host pacing.

CPU GIF FIFO storage is bounded to 16 qwords. Forward DMA2 uses the existing
checked 32 MiB source capture and retained source-chain segments. Consumption
updates MADR/QWC/TADR and completion; masking or another active path can leave
STR set without completing DMA. D_CTRL/D_PCR gate further advancement. Explicit
stop drops only the suffix and never manufactures D_STAT completion. A failed
accepted stream requires explicit stop/reset; source validation still rejects
before device effects. Existing scratchpad, VIF0 and reverse VIF1/DMA1 paths
retain their separate ownership.

GIF_CTRL reset clears GIF stream/configuration state and the CPU FIFO, retaining
the GS-owned BUSDIR direction. The GS
parser reset command clears per-path decoder contexts without resetting GS
render registers. GS CSR reset retains independent GIF mask/mode/pause controls
while clearing stream decoder state. FINISH/SIGNAL GPU-fence completion and
presentation remain distinct from all of these input acceptance boundaries.

## VIF and interpreted VU1

VIF1 implements MSKPATH3, DIRECT and DIRECTHL. DIRECT's zero immediate denotes
65536 qwords. Commands and qwords can span CPU FIFO writes, DMA chunks and tags.
Full output admission preserves the pending command/payload, exposes VGW and
resumes once acknowledged, without replaying its header, IRQ or memory effects.
FLUSH/MSCALF wait for Path1/2 input to drain; FLUSHA also observes Path3. FLUSHE
observes earlier VU completion through the existing worker busy gate. These are
GIF input waits, not fabricated GPU fences. Unsupported VIF0 variants still
reject.

VU1 interprets XGKICK from the current uploaded MicroMem. Its VI source selects
`(VI & 0x3ff) * 16` in DataMem. The worker follows GIFtag payload lengths through
EOP, wrapping DataMem at 16 KiB and checking the 32 MiB output bound before
publication. A missing EOP cannot produce unbounded reads or output allocation.
The captured packet remains immutable when subsequent VU stores change DataMem.

A checked XGKICK pair stages its upper result and readiness/branch state. If
output waits, neither half retires; successful admission commits the pair once.
VU0, reserved fixed fields, unavailable capability and XGKICK in an E delay
slot reject before pair effects. Stop/reset checks also interrupt a bounded
packet scan. The ordinary shared C/AOT pair evaluator rejects this external
operation; offline block/discovery paths do not claim XGKICK native execution.
StateV7, all existing op IDs and container metadata remain unchanged; the
host-only decoded opcode appends to the enum. VU1 still ignores native entries.

This profile captures the whole packet at issue and holds VU execution until
input admission. Play! defers kicks and PCSX2 models progressive transfer;
ReEmotion does not claim their delayed XGKICK pipeline or concurrent VIF/VU
uploads. EFU/P, D/T, force-break/stop, hardware timing and GS precision remain
separate work. No software renderer or performance optimization is added.

## Validation

Existing host/concurrency tests cover packet priority, EOP masking, IMT versus
DIRECTHL, wait 12/all, pause/direction, stream/config reset separation, rejected
inputs, copied masked DMA2, source overwrite, wrapped XGKICK, following stores,
output cancellation and stale-generation recovery. The short-DMA wake test now
uses a real IRQ stall to establish its pending state independently of host
scheduling speed. Complete source-chain bytes and completion IRQ expectations
are unchanged.

VIF tests exercise every split point, pending output, the zero immediate and
IRQ after the complete DIRECT payload. VU tests check XGKICK domain/fixed fields,
transactional upper effects, readiness and E-slot rejection. GS Core tests
interrupt and resume a real IMAGE decoder with another path, preserving upload
ranges. The existing Vulkan integration executable checks literal pixel
`0x80443322` independently through both DIRECT and XGKICK, not merely queue
receipt. The grouped homebrew still checks native EE in auto, two VU starts,
24 pairs, zero native VU1 calls and all 15 literal VU1 reports.

Acceptance uses the unique Debug `--jobs 8` runner, isolated TSAN, existing GS
and original SDL full-image regressions, plus Cortex-A55 translation-unit
compilation. Actual Vulkan evidence uses pixel interlock on RADV RENOIR;
ordered attachments and RK3566 board execution are not claimed. Commands,
reports and hashes live under `build/analysis/gif-paths/` outside tracked source.
The [game-startup observation](pending/game-startup.md) separates progress past
MSKPATH3 from the later SIF wait and an actual rendered game frame. Emulator
source comparisons and their differences are indexed in
references.

### Acceptance results

| Route | Evidence |
| --- | --- |
| Debug host/concurrency | 84 cases/41942 assertions passed |
| Debug Runtime | 178 cases/42318 assertions passed |
| Debug VIF/VU/device/IOP offline | 61 cases/72739 assertions passed; two opt-in cases skipped |
| Isolated TSAN | 84 host cases/41932 assertions and 3 compiler cases/65 assertions passed; no native fixture paths |
| GS Core | 18 cases/33405 assertions passed |
| Hardware Vulkan and original SDL | Both GIF routes' literal pixels and three complete SDL frames passed (2 cases/52 assertions) |
| Grouped GS auto/interpreter | Each355 cases/1100 assertions passed; all 355 full VRAM snapshots and serial bytes match across engines |
| AArch64 Cortex-A55 | All16 selected runtime/core/device/test translation units compiled; no RK3566 board run |

The existing Debug build retains profiling collection enabled; the option's
product default remains OFF. Source comparisons do not substitute for reference
emulator execution. Game probe cancellation at the declared bound and its black
scanout are observations, never a success criterion for game boot. The final
source/hash/command manifest and snapshot-preserving sparse conversion records
are retained alongside these reports.
