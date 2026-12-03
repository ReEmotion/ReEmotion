# VIF1/VU1 worker execution

> [Game pause/resume](runtime-pausing.md) coordinates owner parking without changing device time or clearing accepted work: EE/IOP/SPU2 stop at the Runtime handoff, VIF1/VU1 acknowledges its preserved slice boundary, SDL stays active, accepted GS work drains, and queued audio is retained for resume.

## Ownership and address domains

Each Runtime session creates one independent VIF1/VU1 host thread. It exclusively
owns `EeVif(1)`, `Vu1`, 16 KiB MicroMem, 16 KiB DataMem and
`ReEmotionVuStateV7`. EE owns DMAC capture/registers, INTC, EeClock and IOP/SIF.
VU0 retains its existing EE-owner execution and separate 4 KiB memories.
`SerialMemory` retains a checked `Vif1Port`, never a writable VU1 span or state
pointer. No guest RAM, CPU, Machine or package pointer crosses to the worker.
The worker sends copied Path1/2 output requests to the EE-owned
[GIF arbiter](gif-paths.md), which remains the sole GS Transport producer.
The worker uses a Transport consumption loop and condition variable, not the
support coroutine scheduler. There is no Runtime LLVM/JIT or synchronous fallback
when thread creation fails.

The physical windows remain `0x11008000..0x1100bfff` for MicroMem and
`0x1100c000..0x1100ffff` for DataMem, with their packaged aliases. Checked
1/2/4/8/16-byte aligned accesses must fit one bank. Reads and writes are ordered
Port requests; outputs change only after a successful reply. CPU/MemoryView,
guest C ABI and container 3.29 are unchanged.

The shared pair decoder and C semantic core use an explicit VU domain. VU1 data
addresses wrap across 1024 quadwords; VU0's qword-bit 10 register-window rejection
does not apply. MicroMem execution wrap and nested delayed control remain
unsupported. An E delay pair accepts legal arithmetic/register work; VU memory,
external synchronization and further control reject before effects. Arithmetic,
VI history, Q and delayed flags retain the existing functional profile, without
claiming a hardware pipeline.

## Commands, replies and backpressure

Two fixed SPSC queues each hold 1024 trivial command/reply values. A 32 MiB
input payload ring is allocated at session creation and never grows. Submission
copies bytes before publishing sequence, reset generation, EE cost and payload
range. Payload capacity returns only when EE consumes progress replies; a source
buffer may then change without affecting accepted input. Empty/full/synchronous
waits use a condition variable with a protected notification generation and
check-before-wait protocol. One full reply queue retains one pending reply;
ordinary execution cannot replay its effects or overwrite readback data.

VIF parsing and VU execution are serial within the worker. After MSCAL/MSCNT,
later uploads cannot modify an active invocation. EE can continue concurrently.
TOP/ITOP are captured in worker-owned invocation inputs; MSCNT resumes retained
PC/registers against current uploaded bytes. FLUSHE passes only after earlier
execution. GIF-dependent FLUSH/FLUSHA/MSCALF require a real GIF-wait provider;
Runtime binds that capability to the actual GIF input drain; missing bindings
in isolated core use never fabricate completion.

STAT/VPU_STAT use the latest consumed observation. Accurate memory/register
queries and synchronization are FIFO barriers; a stalled interface exposes its
committed register shadow so reading MARK cannot wait behind its own STC.
Input progress, VU completion, IRQ and query replies remain distinct. In
particular, copying a DMA stream is not completion. EE stages one bounded 4 KiB
input chunk at a time and advances MADR/QWC/CHCR/D_STAT from actual parser
consumption, retaining sub-qword and TTE progress. D_CTRL/D_PCR gate subsequent
chunks without rolling back accepted work. Explicit DMA stop preserves the
consumed prefix and discards only the suffix, without raising completion.
Reverse VIF1/DMA1 GS readback remains EE-owner work.

## Execution, reset and shutdown

Each interpreter slice retires at most 256 instruction pairs before checking
stop/reset. Slice boundaries retain branch targets, E delay state, Q, flags,
working values and retirement. They are not starts or diagnostic limits.
`vu_pair_limit` remains a separate per-invocation diagnostic budget. A first-pair
Unsupported rejection restores start controls; failure after work retains its
committed prefix and terminates without replay. Single-threaded `Vu1::start`
remains a core/test convenience, not the Runtime's execution path.

Stop/reset have a separate control path independent of command/reply capacity.
VIF FBRST.RST clears partial/queued input, error/IRQ/interface control state,
preserving configuration (including ROW/COL) and VU memory/working state. VU
FBRST.RS1 (CCR28 bit 9) stops execution and resets execution controls, preserving
VU memory/working registers and unrelated VIF configuration. RS0 and combined
RS0/RS1 are checked; other force-break/D/T controls remain unsupported. VPU_STAT
bit 8 observes worker VU1 busy. Reset acknowledgment releases discarded payload;
old-generation replies cannot modify new EE state. Reset does not manufacture
DMA completion. See the dual-emulator comparison
for the selected reset profile and emulator differences.

EeClock consumes VIF1/VU1 feedback after EE devices, before GS and IOP/SIF.
Commands carry submission cost for causal ordering. Pending handoffs request a
boundary at current cost+2048 fp8 units; this is a feedback cadence, not a VU
cycle model. Host waits do not charge guest time. Busy/completion observation
is functionally asynchronous, with no cycle-determinism claim.

Normal exit, failure and cancellation stop admission, wake waits, stop unfinished
execution and join the worker before capture evidence, final statistics and
package/backing teardown. Final errors discovered during join remain terminal.
Completed effects and retirement counts survive cancellation. Thread creation
failure is explicit; no extra IOP/SIF thread or CPU affinity policy is added.

## Runtime program sources

Both `auto` and `interpreter` execute current uploaded VU1 bytes. VU1 snapshot
CFG discovery, upload collection and native selection remain removed. Existing
container 3.29 domain metadata/signature 25 is validated but ignored by VU1
execution; `--include-vu` discovers VU0 only. VU0/EE/IOP engine selection is
unchanged. Discovery/AOT optimization requires a separate future design.

## Validation and remaining work

Existing host/concurrency tests exercise the real worker: independent thread
identity, EE progress while VU1 runs, copied sources, FIFO and 32 MiB ring wrap,
full command/payload/reply queues, pending-reply no-replay, IRQ/MARK/STC,
TTE/chains, paused DMA consumption, explicit-stop prefixes, reset generations,
reset scopes, cancellation and partial/diagnostic failures. Core VU tests cover
branch and E slots across 256-pair slices. Private test access controls queue
pressure without production test hooks.

The existing grouped homebrew uploads its real DVP program at micro-PC0x2000
and data at qword0x300. Fifteen literal actual/expected VU1 reports check vector
sums, TOP/ITOP and the VF4 value computed in the first E slot and stored after
MSCNT. Both engines complete two interpreted invocations,24 pairs and zero
VU1 native entries with identical serial bytes; auto actually executes native
EE. Existing VIF0 and reverse VIF1/DMA1 regressions remain required.

Acceptance uses the unique Debug `--jobs 8` runner, isolated `--tsan`, the
original SDL Hello complete-image regression and AArch64 Cortex-A55 compilation.
Cross-compilation is not RK3566 board execution. Hardware Vulkan here exercised
pixel interlock, not rasterization-order attachments. The opt-in existing GS
probe runs the mounted game in both engines. The worker-only increment recorded
unsupported MSKPATH3; the later GIF increment passes it and records a SIF bind
wait with uniform black scanout, not game boot; see [startup](pending/game-startup.md).

The later [GIF path increment](gif-paths.md) implements interpreted XGKICK,
DIRECT/DIRECTHL, MSKPATH3 and functional multiple-path arbitration. EFU/P, broader
controls, internal VIF/VU overlap, delayed XGKICK transfer, cycle timing and
hardware precision are separate work. No MPEG/IPU, software rendering or
performance optimization is included.

### Acceptance evidence

| Route | Result |
| --- | --- |
| Debug host/concurrency | 74 cases,41747 assertions passed |
| Debug Runtime | 178 cases,42318 assertions passed |
| Debug device/VIF/VU/IOP offline | 58 cases,71723 assertions passed; two opt-in cases skipped |
| Isolated TSAN | 74 host cases/41737 assertions and 3 compiler cases/65 assertions passed |
| GS group 0 auto/interpreter | Each355 cases/1100 assertions passed; full VRAM and serial bytes equal across engines |
| Original SDL Hello | Three complete image comparisons passed (existing case/13 assertions) |
| AArch64 Cortex-A55 | Seven changed worker/core/device/Runtime/test translation units compiled; no board run |

Generated commands, raw reports, source revisions and hashes are retained under
`build/analysis/vif1-worker/`. The TSAN build does not provide native fixture
paths, accounting for its ten fewer host assertions. These results do not
replace the explicit timing/control boundaries above. Historical worker-only
counts are retained here; the later GIF acceptance lives in [GIF paths](gif-paths.md).
