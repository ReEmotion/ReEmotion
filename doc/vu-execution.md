# VU execution: AOT, interpreter and future JIT

The current integration fixture is the single `tests/homebrew/homebrew-vu0/`
program, containing eleven groups under one startup/KExit. Raw microprograms and
literal per-group cases remain separate inputs to isolated host tests. Full EE
and per-engine serial artifacts share `build/homebrew/homebrew-vu0/`. Historical
per-fixture Play! paths and results below retain their original evidence scope;
no new Play! validation is implied by consolidation. See [suite organization](development.md#arithmetic-homebrew-fixtures).

Decision updated: prefer validated offline VU code where available;
execute programs missed by static discovery with a ReEmotion-owned interpreter.
A future VU JIT will follow Play!'s block discovery and content-cache approach.
LLVM remains the offline AOT backend and must not be used for runtime JIT.
The alternative JIT library and native emitter are not selected yet.

## Ownership and current scope

Offline discovery produces guarded candidates, not proof that all uploads or
execution paths are known. Its existing experimental kernel contract and
implementation limits remain in the [LLVM backend](llvm-aot-backend.md#offline-vu0-upload-discovery-and-kernels).
Runtime owns MicroMem/DataMem, upload visibility, activation and execution-engine
selection. Original guest instruction bytes remain in MicroMem; translated host
code lives in separate executable storage.

Shared pair decoding, a standalone VU0 interpreter and offline native kernels are
implemented for the restricted padded profile below. They can execute independently or through the synchronous EE Runtime. EE start decoding/lifting and bounded upload discovery remain
separate frontend capabilities. Independent VU0 block selection and loader catalogue binding are implemented. EE-to-VU upload/start invocation covers the smoke, arithmetic, control, memory, upper, Q, flags, random-register and raw-transfer homebrew fixtures. [VU1](vu1-execution.md) has separate synchronous interpretation, snapshot
block discovery and domain-tagged AOT/catalogue selection through explicit
snapshot roots. Automatic VIF discovery, overlap, full pipelines and JIT remain
pending.
Container 3.27 carries optional domain-tagged VU0/VU1 blocks; EE opcode IDs and PS2 IR wire 3.0 remain unchanged.

## Implemented restricted VU0 profile

`ps2/vu_decode.hpp` accepts raw lower/upper words or a little-endian byte span
and a byte micro-PC. A pair is eight bytes: lower first, upper second. It retains
both raw words, register indices, mask, broadcast/lane selection, immediates and
I/E/M/D/T control bits. Failures distinguish insufficient bytes, unaligned PC,
violations of fixed fields and uncovered encodings. An uncovered instruction is
not automatically a hardware illegal-instruction diagnosis. With I set, the
lower raw 32 word is LOI data, regardless of its apparent instruction encoding.
Decoded M/D/T are rejected at execution.
The decoder's host-only operation tags are not EE opcode IDs or wire records.

| Half | Operations | Functional rule |
| --- | --- | --- |
| Upper | NOP; ADD, SUB, MUL | Vector, x/y/z/w broadcast and scalar-I/Q forms |
| Upper | MADD, MSUB | ACC plus/minus product to VF; vector, broadcast and scalar-I/Q forms |
| Upper | ADDA, SUBA, MULA, MADDA, MSUBA | Add, subtract, multiply or ACC plus/minus product to ACC; vector, broadcast and scalar-I/Q forms |
| Upper | ABS | Clear the raw sign bit, with masked VF destination |
| Upper | MAX, MINI | Raw ordered selection; vector, x/y/z/w broadcast and scalar-I forms |
| Upper | FTOI0/4/12/15, ITOF0/4/12/15 | Signed32 fixed-point conversion with the named fractional width |
| Upper | OPMULA, OPMSUB | Fixed xyz cyclic product to ACC / ACC minus cyclic product to VF |
| Upper | CLIPw.xyz | Shift four-entry clip history and compare raw xyz with abs(ft.w) |
| Lower under I | LOI | Store raw 32 immediate after upper operand capture |
| Lower | DIV, SQRT, RSQRT | Delayed scalar Q result and D/I publication; component-selected VF sources |
| Lower | WAITQ | Wait for FDIV publication before either half captures inputs |
| Lower | FCAND, FCEQ, FCOR, FCGET, FCSET | Published24-bit clip tests; low 12 extraction; delayed setter |
| Lower | FMAND, FMEQ, FMOR | Published16-bit MAC and a VI source to a VI result |
| Lower | FSAND, FSEQ, FSOR, FSSET | Published12-bit status tests; delayed replacement of sticky bits |
| Lower | RINIT, RXOR | Replace/XOR R with one VF component's raw 23 mantissa |
| Lower | RGET, RNEXT | Broadcast the current/next R with fixed positive exponent 127 |
| Lower | NOP, MOVE, MR32 | Raw lane copy; MR32 reads source `(lane+1)&3` |
| Lower | LQ, SQ | Selected raw 32 lanes; qword index `(VIbase + signed imm11) & 255` |
| Lower | ILW, ILWR | Selected raw 32 lane's low 16 to VI; signed imm11 / zero displacement |
| Lower | ISW, ISWR | Zero-extended VI16 to selected raw 32 lanes; signed imm11 / zero displacement |
| Lower | LQI, SQI, LQD, SQD | Selected raw 32 lanes; VI16 base update after / before access |
| Lower | MFIR, MTIR | Sign-extend VI16 to raw 32 lanes; raw selected VF lane's low 16 to VI |
| Lower | IADD, ISUB, IAND, IOR | VI operands, low 16 result |
| Lower | IADDI, IADDIU, ISUBIU | Signed imm5 / unsigned imm15 sum; unsigned imm15 subtraction; low 16 result |
| Lower | B, BAL, IBEQ, IBNE, IBLTZ, IBGTZ, IBLEZ, IBGEZ | Captured direct/conditional transfer after one delay pair |
| Lower | JR, JALR | Captured VI16 instruction index multiplied by 8; optional link |

Capture every source lane before any destination write, including aliasing MR32,
masked arithmetic and ACC chains. Unselected components retain their previous
bits. VF00 always reads raw `(0,0,0,0x3f800000)`, VI00 reads zero, and writes to
either are discarded. Successful pairs normalize their stored constant fields.
Integer arithmetic wraps at 16 bits without C signed-overflow dependence.

I is a raw 32 working register. A scalar-I arithmetic instruction captures its
old value before this pair's LOI replaces it; the next pair sees the new value.
LOI has no VF/VI dependency, flag effect or availability delay. Arithmetic-only
normalization never changes the stored I bits. Scalar-I encodings require a zero
target field; vector and broadcast forms retain an explicit target VF. Reset and
E completion preserve I. The control/slot validation rules still apply to I pairs:
an I pair may be a branch slot or an E delay pair. E slots also accept ordinary
upper arithmetic and lower register/integer/flag operations. They reject branch
instructions, VU memory loads/stores (even with empty masks), XTOP/XITOP,
unsupported external synchronization and another E before either half commits.
The shared C predicate gates execution, block construction and VU0 discovery.
PairLimit can stop after E and resume its slot exactly once; a completed state
does not execute it again.
Pinned manual and emulator comparisons are in the
source index.

The interpreter requires distinct 4096-byte MicroMem and DataMem buffers and an
independent state. Memory instructions use qword addresses. Compute signed
displacement before selecting DataMem; supported addresses wrap to 256 qwords.
Effective qword bit 10 selects the unimplemented VU1 register window and returns
Unsupported before either half has effects. This check applies to a nonempty
component mask, including a load whose VF write is discarded. It is not EE
memory translation or MMIO.

ILW/ILWR require exactly one component: zero or multiple components decode but
execution rejects them before effects. ISW/ISWR permit any mask and write zero
in each selected raw 32 lane's high 16. Updating memory operations use the old VI
base for LQI/SQI and a pre-decremented base for LQD/SQD; updates wrap at 16 bits.
VI00 always supplies zero and discards the update. Empty masks perform no memory
access but still update a nonconstant VI base. VF00 or an upper-priority VF write
discards only the lower VF result, preserving the VI address update. Static
discovery propagates known base updates and ISUBIU; integer loads invalidate the
loaded VI constant because discovery does not execute DataMem reads.
Pinned manual and emulator differences are in the
source index.
MicroMem supports non-wrapping control flow, including loops. Direct targets are
`PC+8+sign_extend(imm11)*8`; link VI values are `(PC+16)/8`, narrowed to 16 bits.
Indirect targets use the original VI value multiplied by 8, captured before link
updates or slot writes. Conditional equality compares raw 16 bits; sign conditions
interpret signed 16. Both conditional outcomes retire one slot. Only the selected
runtime destination must lie within the supported view; unavailable wrap is Unsupported.
A supported upper operation may share a control pair. A branch slot permits a supported non-control pair;
nested control or an E combination is Unsupported. E retires its pair and exactly
one NOP/NOP pair before Completed. No wrap, P, unsupported controls or missing end
path is interpreted as completion.

### Q result and FDIV observation

Published Q and pending FDIV output are distinct. An ordinary scalar-Q upper
operation captures the published value without waiting, including immediately
after DIV/SQRT/RSQRT. Both halves first wait for selected VF/VI sources; a new
FDIV producer or WAITQ additionally waits for pending Q. Such a wait publishes
the prior result before upper input capture, so a Q-consuming upper paired with
WAITQ or a second producer sees the completed prior Q. A new producer still
captures pre-pair VF operands, even if upper overwrites that VF.

The approximate functional timeline uses latency 7 for DIV/SQRT and 13 for RSQRT.
At the producer's committed boundary, q_ready is 6 or 12: the issue step has already
elapsed. Each accepted pair or internal source/resource wait ages it. Zero
publishes the result and current D/I, ORs D/I into sticky bits 10/11, and clears
pending result/flags. An upper in the last pre-publication pair still uses old Q;
six/twelve intervening NOP pairs permit the next upper to use new Q. Internal
waits add no retirement, host sleep or EE elapsed-cycle publication. Idle WAITQ
preserves Q, including arbitrary raw stored bits.

Publication preserves all FMAC status and MAC flags. DIV sets I for normalized
0/0, D for nonzero/0, and returns signed maximum finite magnitude for either.
SQRT computes sqrt(abs(normalized ft)), sets I for negative nonzero input and
clears D. RSQRT rounds sqrt(abs(ft)) to binary32 before dividing normalized fs;
negative nonzero ft sets I. Nonzero/zero returns signed saturation+D; zero/zero
returns signed zero+D+I. Exceptional division sign uses original fs/ft sign bits.
Arithmetic input/output normalization uses the declared host-saturating profile;
no NaN, hardware-extended range, reciprocal-root approximation or bit-exact
hardware claim is implied. Overflow/underflow of FDIV do not set FMAC O/U.

All pending fields survive blocks, PairLimit and native/IR switching. q_ready
must be0..12; q_flags permits only 0x30, and idle pending storage must be zero.
Validate the complete pair/state before aging or publication: an unsupported
pair cannot finish pending Q. The accepted E delay pair drains remaining Q before
Completed. Explicit reset cancels pending computation and flags, preserving
published working Q/I. Storage starts deterministically at zero in the Runtime;
this is a startup policy, not a claim about hardware reset's indeterminate Q.
Lower decoding keeps fsf in component and ftf in immediate, with no lane-write
mask/destination; SQRT has fixed-zero fs/fsf and WAITQ has all fixed fields zero.
Scalar-Q upper encodings have fixed-zero ft. Sources and emulator divergences
are recorded in the Q source index.
MAC/status/clip observation uses the delayed flag path below. Full physical
pipelines, P and the remaining special-register interfaces remain separate work.

### Native SIMD arithmetic

Offline native blocks use explicit four-lane float arithmetic for ADD/SUB/MUL,
ACC variants, MADD/MSUB and outer products. Broadcast and I/Q forms supply
the same four input lanes after operand capture. The private C stub uses fixed
vectors without passing or returning them through a C helper interface;
the shared template remains unbound until the chosen TargetMachine is installed.
Packaged x86_64 output uses host profile 2 (AVX2); the loader checks that profile
and CPU/OS support before native mapping.

Numeric profile 1 is unchanged. Binary32 results and four-lane binary64 range
diagnostics preserve normalization, current/sticky flags and separate product/ACC
rounding. No fast-math, FMA or reassociation is enabled. Unselected lanes receive
zero operands before arithmetic and do not affect flags or destination storage.
The interpreter and Runtime macro evaluator retain scalar arithmetic, while
pair validation, operand capture and commit remain shared. Vector IR does not
change delayed flags/readiness or prove higher throughput.

### Delayed flag observation

FMAC, CLIP, FCSET and FSSET publish after four logical issue steps. An accepted
writer stores three remaining steps at its commit boundary. Readers capture the
pre-tick published image; they do not stall waiting for flags. Three intervening
pairs expose the new flags to the next pair. Internal VF/VI/FDIV waits advance
the same queue before either half captures inputs. Rejected work never ages it.
The accepted E delay pair drains pending flags/Q in chronological step order.
This functional timeline does not publish EE cycles or implement full pipelines.

Each queued row contains MAC, status payload, clip, kind and remaining steps.
Kind bit 0 replaces MAC and current Z/S/U/O and ORs sticky arithmetic deltas;
bit 1 replaces sticky status bits 11:6; bit 2 replaces clip. FSSET keeps current
flags and suppresses the paired FMAC sticky contribution, while paired FMAC
still produces MAC and current Z/S/U/O. Pending FDIV changes D/I independently:
flag events never restore an old whole-status snapshot. When both publish at
the same step, FMAC/setter publication precedes FDIV, whose D/I becomes sticky.

CLIP compares raw sign/magnitude, including extended exponent 255 encodings;
exponent-zero magnitudes behave as zero. Strict comparisons with abs(ft.w)
set bits 0/1 for +x/-x,2/3 for +y/-y,4/5 for +z/-z. Results shift the latest
issued clip history six bits and retain 24 bits, even when earlier judgments
are still pending. FCSET replaces this working history and overrides a paired
CLIP. Neither changes MAC/status. Both setters use latency 4; Play!'s immediate
FCSET pipeline reset is deliberately not adopted.

FCAND/FCEQ/FCOR write VI01: any selected clip bit / exact equality / OR equal
to 0xffffff. FCGET writes published clip's low 12. FMAND/FMEQ/FMOR combine the
published MAC's low 16 with VI. FSAND/FSEQ/FSOR use status low 12 and imm12.
All these checks have latency 1 and immediate conditional-branch VI bypass;
unlike arithmetic, the following conditional branch observes their new result.
VI00 writes discard only the result. Fixed fields are validated in decode;
FSSET's low 6 fixed bits are zero and its upper 6 immediate bits replace sticky
flags. Static analysis invalidates flag-check destinations instead of retaining
a stale VI constant.

StateV7 retains published/working clip and a bounded
compact queue. Active rows have strictly increasing remaining steps 1..3,
valid payload masks and nonzero kind; count is 0..3 and unused rows/reserved are
zero. Queue publication, source waits, PairLimit, branches and native/IR changes
share these fields. Explicit reset clears clip and all pending flag storage
while preserving working VF/VI/ACC/I/Q and uploaded bytes. Source evidence and
emulator differences are in the flag index.

### R register and deterministic random sequence

R is a 23-bit mantissa, initialized to zero by the Runtime instance. RINIT
replaces it with `raw_vf_component & 0x7fffff`; RXOR XORs those same bits into
the old R. Sign and exponent never participate, and arithmetic input saturation
does not apply. Both halves capture pre-pair inputs, including RINIT/RXOR paired
with an upper write to their source. Selected VF source readiness is honored.
R writes have latency 1 and forward to the next pair without a pending result.

RGET broadcasts `0x3f800000 | R` to each selected VF component. RNEXT first
advances `R = ((R << 1) ^ ((R >> 4) & 1) ^ ((R >> 22) & 1)) & 0x7fffff`, then
broadcasts the new value. This is the polynomial x^23+x^5+1; a zero seed remains
zero, yielding 1.0. It must not use host random generators. Unselected components
retain their bits and accepted VF destinations use normal latency 4 readiness.
VF00, empty masks and whole-VF upper-priority cancellation discard only the VF
result: RNEXT still advances R once. R instructions generate no MAC/status/clip
event, but accepted issue steps can publish earlier queued events.

R persists across blocks, budgets, native/IR changes, explicit reset and E
completion. Invalid stored bits above 22 or nonzero random_reserved reject entry
before effects. This deterministic initialization is a product startup rule,
not hardware reset evidence. The source comparison
records the legacy PCSX2 interpreter's VF00 early-return discrepancy; Play! and
microVU agree with the selected update-before-discard rule.

### State and conservative readiness

`runtime/vu_state.h` defines C-compatible `ReEmotionVuStateV7`, size 1056 and
alignment 16. It is independent of the 832-byte EE context and is never serialized
as an additional PS2 IR record.

| Offset | Field | Representation |
| --- | --- | --- |
| 0 / 4 | micro_pc / end_pending | u32 byte PC; 0 normal, 1 E slot, 2 completed |
| 8 | vf | 32 by 4 raw u32 |
| 520 | acc | Four raw u32, host single-precision arithmetic |
| 536 | vi | Sixteen u16 |
| 568 / 572 | mac / status | u32 each |
| 576 | vf_ready | 32 by 4 remaining-pair u8 counters |
| 704 / 708 | acc_ready / vi_ready | Four / sixteen u8 counters; VI load counters 0..3 |
| 724 / 728 / 732 | branch_pending / branch_target / branch_pc | u32 captured control; inactive fields zero |
| 736 | vi_branch_ready | Sixteen u8 counters,0 or 1 |
| 752 | reserved | Sixteen zero bytes |
| 768 | vi_history | Four by sixteen u16 pre-issue snapshots, newest before cursor |
| 896 / 900 | vi_history_count / vi_history_cursor | u32, valid count 0..4 and next ring slot 0..3 |
| 904 | history_reserved | Two zero u32 |
| 912 | scalar_i | Raw u32 arithmetic immediate register |
| 916 | scalar_reserved | Three zero u32 |
| 928 / 932 | scalar_q / q_pending | Published raw 32 Q / pending raw 32 FDIV result |
| 936 / 940 | q_ready / q_flags | u32 remaining steps 0..12 / pending current D/I bits 4/5 |
| 944 / 948 | clip / clip_working | Published / latest-issued 24-bit clip history in u32 |
| 952 | flag_pending | Four by five u32: MAC/status/clip/kind/remaining |
| 1032 / 1036 | flag_count / flag_reserved | u32 active count 0..3 / zero |
| 1040 / 1044 | scalar_r / random_reserved | u32 raw 23 mantissa / three zero u32 |

A committed pair ages availability by one; an arithmetic, load or VF transfer
write sets selected nonconstant VF destination counters to 3. Before a supported
pair captures operands, compute the maximum remaining availability among its
selected VF source lanes and pending VI load sources. Advance all availability
by that amount, then capture both halves and commit once. This is an internal
functional scheduling step: no host sleep, extra retired pair, diagnostic-budget
charge or EE timer publication occurs. Unselected lanes and write-only destinations
do not cause waits. ACC uses the existing forwarded functional result, so
consecutive ACC-producing/consuming instructions need no padding or ACC availability wait. Readiness
persists across blocks and PairLimit; E completion drains it for observation.

An ILW/ILWR result commits its raw low 16 value and sets nonconstant VI load
availability to 3. A dependent arithmetic, address, store, MFIR or control read
advances availability before capturing that value, including across blocks and
engine changes. Write-only VI destinations do not wait on the previous value.
This load availability is distinct from the adjacent arithmetic-write branch
observation rule below; loads do not set its old-value trigger. The state layout
uses the existing VI counters; Q adds its own independent pending fields.

VI arithmetic and MTIR write the current functional value immediately. Ordinary
integer arithmetic, MFIR and JR/JALR read this forwarded value. A conditional
branch directly after such a write, without a source stall, instead observes
that VI at the start of the preceding four logical issue steps. When fewer than
four steps exist since entry/reset, use the oldest available snapshot. A source
wait resolves the adjacent-write condition; a NOP or unrelated committed pair
also removes that condition. Both equality operands use the rule independently.
BAL/JALR link writes use immediate branch-value bypass and do not set the trigger.
Flag-check VI writes also bypass the trigger, as required by manual section 3.4.8.

The ring records the working VI image before each committed pair and each
internal source-wait step, with VI00 normalized to zero. History and trigger
state persist across native/IR transitions and PairLimit, including a stop just
before a branch. Once captured, the target survives the slot without re-reading
VI. Validate state and projected target before recording history; rejection has
no effects. E completion and explicit reset clear history and triggers while
preserving working VI. Count0 requires cursor 0, partially filled rings require
cursor=count, all history VI00 fields and reserved words are zero, and an active
trigger requires a nonempty history.

This bounded observation policy is experimental reverse-engineering evidence:
Play!'s branch analysis uses a four-instruction saved value and a special-loop
exception; PCSX2 microVU searches a four-step window, while its optional
interpreter backup can retain an older consecutive-write chain. The hardware
manual requires spacing but does not fully specify the unsafe adjacent case.
ReEmotion keeps explicit history across blocks and adopts no game-specific
exception or unbounded chain. This is not physical-cycle or full pipeline
conformance. Pinned comparisons and limits are in the
source index.
VI00/VF00 produce constant inputs without waits.

Both halves capture sources before writing either result. When both write the
same nonconstant VF register, the upper write cancels the entire lower VF result,
even with disjoint component masks. Lower stores and VI writes still commit
alongside upper arithmetic. Validate state/control/targets before aging anything;
an unsupported or malformed pair leaves state, availability, flags and DataMem
unchanged. This implementation is not a complete pipeline or delayed flag model.

### Numeric and flag contract

`vu0-host-nearest-saturating-experimental-v1` uses masked round-to-nearest-even
binary32 host arithmetic, without reassociation or FMA. Arithmetic inputs with
exponent zero become signed zero; exponent 255 becomes signed maximum host finite
bits 7f7fffff/ff7fffff. Results apply the same saturation/flush rule. Raw transfers
and LQ/SQ/LOI do not normalize. Multiply-add/subtract rounds, normalizes and saturates its
binary32 product before adding it to or subtracting it from normalized ACC and rounding again; ACC is not an
extended host accumulator. This intentionally differs from full EE/VU hardware
special-value behavior and extended range.

ABS clears only bit 31. MAX/MINI compare raw sign/magnitude encodings and copy
the selected operand unchanged, including exponent 255 and subnormal payloads.
Negative encodings reverse magnitude order; negative zero orders below positive
zero. Equal raw keys select the second operand. Broadcast and scalar-I inputs
follow the same raw rule; same-pair LOI still replaces I after capture.

FTOI normalizes its floating input under this profile, scales by 2^n and truncates
toward zero. Values at or above 2^31 saturate to 0x7fffffff; values at or below
-2^31 saturate to 0x80000000. Bounds are checked before host integer conversion.
ITOF interprets all source bits as signed 32, rounds the integer-to-binary32
conversion to nearest-even, then scales by 2^-n. n is 0,4,12 or 15; the decoder
stores it in the operation's signed immediate field. There is no second VF
source for ABS or conversion, even though encoded ft names the destination.
These instructions preserve MAC/status and use the normal masked VF readiness
and whole-register paired-write rules. No exceptional host NaN conversion or
unchecked overflowing integer cast is used.

OPMULA writes ACCxyz from `fs.y*ft.z`, `fs.z*ft.x`, `fs.x*ft.y`; OPMSUB subtracts
those products from ACCxyz into the destination VF. The xyz mask is fixed;
other masks are reserved encodings. ACCw/destination w retain their old bits.
All cyclic operands are captured before writes, including source/destination
overlap. Dependencies use the rotated xyz lanes and never inspect source w.
Products and subtraction follow the existing separately rounded/saturated FMAC
policy, with normal MAC/status effects and inactive w MAC bits cleared. This
approximation does not claim the hardware multiplier's last-bit behavior.
Pinned comparisons are in the
source index.

For each selected final arithmetic lane, set Z if the normalized magnitude is
zero, S if nonzero and negative, U if the nonzero double-width intermediate
magnitude is below the smallest normal binary32, and O if it exceeds maximum
finite binary32. The double-width calculation supplies these experimental U/O
tests only, not the stored result. A flushed negative zero sets Z but not S.
MAC Z/S/U/O occupy bits 0–3/4–7/8–11/12–15, with x at each group's bit 3 and w at
bit 0. Inactive lane flags clear on an arithmetic instruction. Status bits 0–3
aggregate final MAC flags; bits 4–5 (I/D), unrelated bits and existing sticky
flags remain unchanged. OR generated Z/S/U/O into sticky bits 6–9. For MADD/MADDA
and MSUB/MSUBA, intermediate product flags contribute only to sticky status; final sum/difference
flags supply current MAC/status when their queued event publishes. NOP issues
no flag write; lower operations except the specified setters and FDIV issue no
flag write either. Accepted pairs may still publish earlier pending flags.
The grouping, lane order and product/current distinction follow the manual;
the selected saturation and intermediate test policy is approximate and does not
claim exact hardware overflow special-case flags. COP1 FCSR is not reused.

The interpreter and Runtime use the shared host FP scope: MXCSR on x86_64,
FPCR/FPSR on AArch64. It establishes nearest rounding, masked host exceptions
and disabled flush controls, then restores caller controls/status on every exit.
Native blocks check the selected target's environment before effects; an
incompatible environment returns 2. They restore incoming controls/status on
success and state rejection. AArch64 lowering/object generation is validated;
the package linker/loader port and ARM execution evidence remain pending.

### Interpreter and offline entry

`execute_block` interprets current bytes until a branch plus slot, E plus slot,
or another supplied leader. `execute` composes block execution until a terminal
outcome. Outcomes are Next, Completed, Unsupported, Failure or PairLimit, with
stopping byte PC and committed-pair count. Invalid state is Failure; supported
encoding gaps, unmodeled pipeline features and unavailable control
modes are Unsupported. Rejected
pairs have no effects. PairLimit preserves captured branch/E state and counters;
resumption never re-evaluates a completed branch. No original ELF or LLVM is needed.

`ps2/vu_block.hpp` describes contiguous source bytes, CRC32C, decoded pairs,
terminator and known successors. A leader at a slot address can independently
form a normal block, while branch blocks retain the slot dependency. Static
worklist analysis joins VI constants conservatively, follows both conditional
edges, and discovers called routines after E without scanning unknown bytes.
Unknown indirect edges remain diagnostics; runtime interpretation needs no static
proof of the complete CFG.

Offline v5 entries have signature 9:

```text
reemotion_vu0_m<ID>_b<N>_v7(micro*, data*, state*, pair_limit:u64, reply*) -> u32
```

Return codes 0..5 mean Completed, ByteMismatch, Unsupported, Next, PairLimit and
Failure. Reply is 16 bytes/alignment 8: retired u64 at 0, stop_pc u32 at 8, reserved 0
u32 at 12. Bytes and normal entry PC/control/state/profile assumptions are checked
before execution; nonzero legal readiness counters are allowed. A later rejected
pair returns the count already committed. Full source mismatch commits nothing.
Buffers and state are distinct and stable; state is 16-byte aligned, size 1056.
The selected host's nearest/masked/no-flush binding is checked and caller FP
controls/status restored; neither backend emits the other architecture's controls.
Zero pair_limit selects an unbounded body without per-pair budget tests; finite
budgets can stop before a slot. Pending-slot re-entry uses interpretation.

`runtime/vu_executor.hpp::execute_vu0` selects from borrowed package blocks at
normal PCs, with CRC32C followed by full byte comparison, and interprets misses.
Next returns to the caller's selection loop rather than directly linking native
blocks. Uploads/execution are serialized; each selection checks current dependency
bytes. DataMem and unrelated MicroMem are excluded. State persists across engine
changes. `HostPackage::vu_blocks` and `find_vu_block` expose the container 3.25
catalogue; records must not survive package destruction. Original micro bytes
are never replaced with host code. Synchronous EE reset/upload/start uses the services below.

### Evidence and limits

The Debug runner checks literal decoder encodings/operands, fresh DVP bytes,
all 92 arithmetic cases (368 raw outputs), masks/aliasing/ACC/flags/special values,
hazard atomicity, E slots and PairLimit continuation. It verifies LLVM text and
objects in none/ssa/O2/O3 and directly executes the offline O3 object, comparing
all VF/VI/ACC/flags/PC/readiness and 4096 DataMem bytes against interpretation.
Mismatch/state/FP guards have no effects; changed supported bytes then execute
through the interpreter. It also interprets the old vector-add smoke fixture.

The control-flow fixture has 20 cases/160 raw outputs for all ten branch classes,
conditional outcomes, looping, capture-before-link and slot effects. Combined EE/VU
objects use our linker and loader, and full-state/data/count comparisons validate
catalogue execution and native/interpreter transitions. Tests check all four LLVM
optimization modes, same-entry contents, CRC plus exact-byte filtering, ordinary
slot leaders, pending-slot continuation, modified dependencies and invalid directory
ranges/permissions/contracts. These are standalone VU execution and container
loading checks; complete EE integration tests run all eleven groups in the unified suite.
Additional VI tests cover all six conditional classes, both equality operands,
one-to-six consecutive writes, partial histories, source-stall resolution and
invalid-history rejection without effects. A deliberately split native write/branch
sequence checks full state before and after capture, then resumes the slot through
interpretation and returns to native in all four optimization modes. The latest
ordinary Debug unified run for conditional VI passed 37 Python checks; retained
output is in `build/vu-vi-history-tests.log`. The I/FMAC increment adds literal
normal/broadcast/scalar/ACC encodings, same-pair old I, raw special-value storage,
masked ACC writes, separate-rounding cancellation and no-effect reserved/control
rejection. Package tests compare native/IR I and ACC state across normal blocks,
captured slots, budget stops and changed LOI bytes in none/ssa/O2/O3. Its unified
run output is retained in `build/vu-i-fmac-tests.log`.

The I/FMAC Debug unified run passed 37 Python checks, including 26 shared VU
decoder/interpreter doctest cases and 59 native-infrastructure cases. Complete
EE auto/IR execution compares the smoke, arithmetic and control outputs
and KExit cleanup; none/ssa/O2/O3 pass LLVM verification and object inspection.

Manual Play! validation passed arithmetic 144/144, vector-add 4/4 and
control-flow 136/136 raw comparisons, serial PASS, v0=0 and restored guest SP.
Arithmetic/smoke reports are under `build/homebrew/<fixture>/play-validation-v1/`;
control reports are in `build/homebrew/hello-reemotion-vu0-control/play-validation/`.
Owned processes were closed. Stops are at serial_done before KExit, so this is
not a reference exit-lifecycle test. Special floating encodings remain local
profile tests rather than Play! bit-identity criteria. No JIT implementation,
physical hardware conformance or performance benchmark is claimed.

The flags increment's ordinary Debug unified run passed 37 Python checks,
including 47 shared VU decoder/interpreter cases and 70 native-infrastructure
cases. The new 21-case fixture matched all 84 literal raw serial observations
through EE auto/IR and finished KExit0. none/ssa/O2/O3 passed LLVM/object
verification and independent packaged VU comparisons. Synthetic tests check
queued publication, same-step setter/FDIV ordering, captured slots, PairLimit,
native/IR/native continuation, rejected-pair immutability and reset. Retained
output is `build/vu-flags-tests.log`; generated source/IR/object/package and
serial artifacts are in `build/homebrew/hello-reemotion-vu0-flags/`. These are
local execution results, not additional Play! or physical-hardware evidence.

The R increment's normal Debug unified run passed 37 Python checks, including
50 shared VU decoder/interpreter cases and 72 native-infrastructure cases.
The 18-case random fixture matched all 72 literal raw serial results through EE
auto/IR and completed KExit0. Its active 111 pairs occupy 888 bytes, with
eight trailing alignment bytes in the 896-byte blob. none/ssa/O2/O3 passed
LLVM/object verification and packaged VU state/DataMem/retirement comparison.
Synthetic tests cover raw mantissa capture, feedback taps, discarded writes,
source waits, invalid R state, native/IR/native transitions, changed source bytes
and captured-slot budget continuation. Container 3.5/layout 6 rejection is checked
before execution. Retained evidence is `build/vu-random-tests.log` and
`build/homebrew/hello-reemotion-vu0-random/`. No new Play! or hardware execution
is claimed; both emulator implementations were inspected before changing code.

## Synchronous EE upload and VU0 services

Each serial instance owns independent zero-initialized 4 KiB MicroMem,4 KiB
DataMem and 1056-byte StateV7. VF00/VI00 are normalized at creation. Loading a
catalogue does not upload bytes: the EE program copies its packaged guest data
through ordinary stores, then starts the actual uploaded program.

The 48-byte view layout 3 preserves offsets 0–28 and adds MicroMem/DataMem pointers
at 32/40. EE addresses 11000000–11000fff and 11004000–11004fff, and their KSEG0/KSEG1
aliases 91000000/b1000000 and 91004000/b1004000, share these backings. Holes, crossing
an extent and undeclared mirrors are rejected. Widths1/2/4/8/16 use normal checks
and host loads/stores. AOT and IR see the same bytes; no signal/MMIO upload path
exists. MicroMem writes are allowed. Every block lookup checks CRC32C and complete
current bytes, without a stale active binding. Protected EE writes still abort.

| EE instruction | Bound device operation | Supported scope |
| --- | --- | --- |
| CTC2 | signature 12 control_write | VI, selected special registers and CCR28 reset 0/2 |
| CFC2 | signature 11 control_read | VI, selected special registers and actual VPU_STAT busy |
| VCALLMS | signature 10 start | imm15 times 8 byte entry; synchronous completion |
| VCALLMSR | signatures 11 then 10 | Read CMSAR0, validate 0..511, start byte index*8 |
| QMFC2/QMTC2 | signatures 13/14 VF read/write | Full128 raw bits; interlock 0/1 |
| LQC2/SQC2 | fixed-memory helpers plus 14/13 | Aligned16-byte load/store; no rounding down |
| SYNC_L | Serial ordering | No additional host fence or scheduler |

Control methods validate register, interlock 0/1 and value before effects. Reset
clears micro-PC/end/branch control, MAC/status/clip, pending Q/flags and all
readiness/reserved counters. It preserves VF/VI/ACC/I/published Q, MicroMem and
DataMem, except normalization of VF00/VI00.
Other FBRST bits and reserved/VU1 registers are Unsupported. VPU_STAT is zero after successful
synchronous completion. CFC2 sign-extends its32-bit output into low 64, preserves
high 64 and performs the access even for r0.

Context feature bits 10/11 bind/enable COP2 independently of materialized EE banks.
Unbound is Unsupported; disabled requests precise CoprocessorUnusable(detail 2 in
IR). Neither executes device effects. The caller chooses `--cop2 enabled|disabled`;
default remains unbound. No exception vector is synthesized.

Start sets the byte entry and fresh execution-control tuple while preserving VU
registers, flags and readiness. It calls `execute_vu0` with the current package
catalogue. On completion its16-byte reply reports total retired pairs and stop PC,
then EE continues its current call chain. A start rejected before any retirement
restores prior state and leaves data unchanged. Unsupported after a committed
prefix, diagnostic budget exhaustion or failure is terminal for the instance:
preserve the prefix, latch failure and return HostFailure; never resume EE/replay.
Control failures leave state/output unchanged. Providers observe only VU/device
state, never EE context, callbacks, thread switching or retained output pointers.

Package, buffers and state outlive all native frames. Execution/upload is serialized.
`--engine interpreter` forces EE, IOP and VU interpretation; auto prefers native
entries and permits interpreter fallback. The default VU pair limit is 0/unlimited. A finite
SerialOptions diagnostic limit terminates the call on exhaustion and does not
insert EE checkpoints. SerialResult reports successful starts, retired pairs and
native/interpreted block counts. The execution owner returns after KExit, releasing
all banks and package mappings before publishing serial output.

The Debug runner executes vector-add 4/4, arithmetic 368/368, control 160/160,
memory 124/124 and upper 112/112 raw
outputs in auto/interpreter, with literal expected output and KExit0. Auto-mode regressions
assert actual native VU block calls; forced interpreter asserts zero native blocks. A package
without a directory still runs its complete EE path through VU interpretation.
A changed supported branch-slot upload retains old native candidates yet prints
actual 2 instead of expected 1, FAIL and KExit4, proving current-byte fallback.
Unit tests also cover permission gates, transport/sign extension/high-half/r0,
ordinary/EE delay-slot calls, captured control, repeated start, reset preservation,
byte widths/aliases, missing exports/contracts and terminal partial failures.
This is restricted synchronous integration, not asynchronous/full PS2 compatibility.
Existing Play! computation evidence above is reused; no new Play! run is required.

The memory fixture covers integer loads/stores, all four updating memory forms,
ISUBIU, masks, constant registers and paired source/write priority. Synthetic
tests cover rejected integer-load masks and VU1-window accesses without current
pair effects, VI16 wrap, cross-block load availability and captured-slot
continuation. Package comparisons include full state, DataMem and retirement in
none/ssa/O2/O3; native/IR execution uses the same shared semantic core. This is
local execution evidence; no Play! or physical PS2 run covers the memory fixture.

The upper fixture uses literal raw results for ABS, every MAX/MINI form, all
eight fixed-point conversions and cyclic outer products. Synthetic tests cover
special encodings, saturation before conversion, nearest rounding of large
signed integers, masks, flag preservation and paired old-source behavior. Native
package tests compare all state/DataMem in each optimization mode and continue
a captured conversion/store slot through interpretation. No new Play! or physical
PS2 validation covers this fixture.

## Execution selection

```text
VU start or execution at a new target
  -> use a valid bound native entry if its assumptions match
  -> otherwise match an available offline candidate to visible micro bytes
  -> otherwise execute with the VU interpreter

Future extension at the final step:
  -> find a compatible cached JIT block
  -> on a miss, discover and compile a block with the selected non-LLVM backend
  -> execute it; retain interpreter fallback for unsupported compilation
```

A failed native byte guard performs no effects before fallback. Static discovery
failure alone is not an execution failure: the interpreter starts from the actual
micro-PC and follows actual control flow. It does not require the original PS2
ELF, a known upload length or a scan of the entire MicroMem for a program end.
The interpreter also remains available after JIT integration; if neither engine
supports an operation, execution stops explicitly rather than pretending success.

## Shared execution boundary

Interpreter, AOT and future JIT must share the selected VU semantics and explicit
state: VF/VI/ACC and special registers, flags, current micro-PC, captured branch
and end-delay control, and any pending results required by the supported profile.
The restricted implementation uses the state above; future pipeline/branch
extensions need explicit compatible contracts. Numeric register values
are execution inputs, not individual cache identities.

Engine exits distinguish completion, transfer to another block/engine,
Unsupported and failure. A transfer materializes the exact continuation and
required state; it never repeats a completed pair or memory/device effect.
Discovery and compilation cannot execute guest effects. Native compilation
assumptions must be checked before entry; incompatible state uses a compatible
entry or the interpreter.

Synchronous EE/VU execution does not eliminate intra-VU delayed-result behavior.
The implemented Q timeline preserves old/result publication boundaries. Future
P and delayed flag support must likewise preserve guest-visible ordering.
The initial restricted profile need not copy PCSX2's
pipeline-specialized block variants; future specialization is optional and must
declare any added assumptions. Canonical pair/schema rules belong to
[PS2 IR](ps2-ir.md#vu0-and-vu1-microprograms).

## Future block JIT and cache

Use Play!'s simple execution-driven model: discover a bounded block from the
current micro-PC, ending at control transfer, E termination or another supported
boundary. Include applicable branch/end delay pairs. Compile new runtime targets
on demand; knowing the complete program's size or CFG is unnecessary. A branch
to an unknown target remains an explicit transfer until its block is resolved.

Cache matching covers every instruction byte on which the block depends,
including delay pairs. Unrelated and uncompiled MicroMem bytes do not participate.
Use CRC32C and length to filter candidates, then compare full dependency bytes.
Compatibility also includes VU unit, entry/placement assumptions, numeric and
execution profile, host target and any declared compilation specialization.
Do not assume identical bytes at different micro-PCs imply interchangeable host
code unless placement independence is established.

Keep active bindings separate from historical content-cache entries. A validated
binding can execute directly while writes and profile/state changes are excluded;
do not require a full-memory hash on every invocation. Future direct block links
must obey the same validity and lifetime rules as entry lookup.

## Uploads, invalidation and native storage

All supported MicroMem writers must invalidate affected active bindings and stale
direct links before changed bytes can execute. For initial VU0 integration,
clearing all active VU0 bindings on any MicroMem write is acceptable. Retain
historical compiled entries for content matching after subsequent uploads.
DataMem writes alone do not invalidate instruction dependencies. Uploads and
execution are serialized in the initial synchronous profile.

VU instruction uploads are supported architectural behavior and have their own
validity path. They do not relax the current fatal policy for writes to protected
EE executable bytes, or enable runtime EE lifting/code generation.

The selected host-code representation remains a special marker, alignment padding
and contiguous native code, with entry at a fixed offset. No entry pointer or
code-version counter is required in this header. The marker identifies host
storage; Runtime's binding and dependency checks establish whether it can execute
the current guest bytes. No marker or host instructions overwrite guest MicroMem.
Cache-owned lookup/dependency records are separate from this minimal header;
packaging and executable-code lifetime still require an integration contract.

## Reference and validation boundary

The pinned [Play! VU executor](https://github.com/jpd002/Play-/blob/83700b2c31e593bc94e845b4b31b797be84dda59/Source/ee/VuExecutor.cpp)
grounds the selected block-discovery/cache structure. ReEmotion keeps its own
semantics, CRC32C plus exact-byte matching and explicit state contracts. Source
details and the PCSX2 comparison are indexed in
architecture references.

Future integration tests must exercise missed static discovery, changed and
reuploaded micro bytes, irrelevant residual bytes, new branch targets, delay
continuations, and interpreter/native agreement at observation boundaries.
The existing offline structural tests do not establish VU execution or JIT
performance. No JIT performance result or measured LLVM latency is claimed here.

## Remaining implementation work

The active expansion covers paired issue and dependency handling, the remaining
VU0 arithmetic/memory/immediate and scalar instructions, special registers and
flag observation, EE COP2 macro/control interfaces, VIF/DMA uploads,
VU1 and asynchronous EE/VU execution. Runtime compilation is excluded from this
work; the future JIT architecture above remains a design only.

The [VIF command processor](ee-vif.md) now supplies checked FIFO/DMA MPG,
UNPACK and synchronous VU0 start/wait, with IRQ continuation. VIF stream upload
discovery remains pending. [VU1 execution](vu1-execution.md) now supplies an
independent synchronous interpreter and VIF1 startup, with separate snapshot
discovery and native catalogue execution; automatic VIF discovery, timing and GIF integration remain pending.

Paired execution is implemented for the existing opcode set, including arithmetic
with a lower branch and whole-register upper/lower VF arbitration. Selected VF
source dependencies now advance internal availability, and ACC chains use
functional forwarding. Conditional VI old-value history is implemented under
the policy above. I/LOI and all ADD/SUB/MUL/MADD/MSUB families, including
their ACC, broadcast and scalar-Q forms, are implemented. Integer loads/stores, all four
pre-decrement/post-increment memory forms and ISUBIU are also implemented, as
are ABS, MAX/MINI, fixed-point conversions and OPMULA/OPMSUB.
Q producers/waits, delayed D/I, CLIP and MAC/status/clip observation are
implemented, including flag reads/setters and their branch bypass. RINIT/RXOR
and RGET/RNEXT are implemented. P, remaining special-register interfaces and the
other interface/device extensions remain implementation work.
EE QMFC2/QMTC2/LQC2/SQC2 raw quadword transfers are implemented under the
synchronous profile. Selected CCR access and VCALLMSR are implemented as specified
below. VSUB/VIADD/VSQI/VISWR macro execution is implemented as specified below.
The implemented EE macro families, including integer/memory/random/clipping,
are enumerated below. Remaining FBRST controls, VU1 interfaces and other device
interfaces still need their own contracts and execution support.
Result-equivalent native optimization does not require a hardware cycle schedule,
but must preserve these observable dependencies.

## EE raw quadword transfers

QMFC2/QMTC2 preserve all 128 bits, including NaN-like, denormal and signed-zero
patterns. They do not use the arithmetic profile. VF00 is always `(0,0,0,1)`;
GPR0 reads zero and discards destination writes without suppressing access.
Interlock0/1 remain encoded and validated; their equivalent synchronous behavior
does not implement asynchronous interlocks.

LQC2/SQC2 use checked 16-byte accesses through the shared fixed memory helpers.
Unlike LQ/SQ they fault on misalignment instead of rounding down. Valid RAM,
scratchpad and VU backing accesses stay directly accessible after checks;
MMIO remains an explicit provider call. VF00 loads still perform memory access.
Context-free signatures 13/14 carry VF number, interlock and explicit raw output
or scalar halves, with no EE context publication on success. A failed VF write
after a completed LQC2 read is terminal and cannot replay the read. Exact EE PC
and captured branch state are published at failure; the instruction is unretired.

Upload analysis models these effects conservatively. QMTC2 and checked LQC2 do
not overwrite GPR constants. QMFC2 makes its destination unknown. SQC2 overwrites
tracked bytes with unknown VF content, except the architectural VF00 value; an
unknown destination ends that analysis path. No stale MicroMem bytes survive an
unknown VF store. The new transfer fixture passes preloaded VF1/VF2 into an ADD
microprogram, and reads VF5 back after VCALLMS. Its9 cases/36 raw serial values
also exercise both interlocks, aliases, special raw bits and EE branch slots.
Sources and emulator disagreements are recorded in the
reference index.

Local Debug validation passed the unified 37 Python checks and their
doctest suites. All nine complete EE fixtures passed auto/IR serial/KExit
checks; the transfer fixture matched 36 literal values and used package-native VU
blocks in auto, with zero native blocks in forced IR. none/ssa/O2/O3
passed LLVM verification/object checks. Synthetic comparisons cover raw halves,
COP2 gates, alignment, precise slots, provider failures, missing exports and
container 3.6 rejection. See `build/ee-vu-transfer-tests.log` and
`build/homebrew/hello-reemotion-vu0-transfers/ee-vu.{auto,native,ir}.serial.txt`.
This does not establish asynchronous overlap or new Play!/hardware evidence.

## VU0 CCR and register-start contract

CCR access uses the stopped, drained synchronous VU0 owner. While busy, only
VPU_STAT can be read; other accesses fail without effects. This is not an
implementation of asynchronous COP2 interlocks or live pipeline writes.

| CCR | Read | Write |
| --- | --- | --- |
| 0–15 | VI low 16, zero-extended; VI00 is zero | Low16; VI00 discards writes |
| 16 STATUS | Low12 | Replace sticky bits 6–11; preserve current bits 0–5 |
| 17 MAC | Low16 | Discard |
| 18 CLIP | Low24 | Replace low 24 |
| 20 R | Raw23-bit mantissa | Replace low 23; no implicit exponent |
| 21 I | Raw32 bits | Replace raw 32 |
| 22 Q | Raw32 bits | Replace raw 32 and clear pending Q production |
| 26 TPC | Stopped byte micro-PC divided by 8, low 16 | Discard |
| 27 CMSAR0 | Low16 instruction index | Replace low 16 |
| 28 FBRST | Zero in this profile | Accept0 or reset 2; preserve CMSAR0 |
| 29 VPU_STAT | Actual VU0 busy bit | Discard |

Reserved registers 19/23–25/30 and VU1 CMSAR1/register 31 are Unsupported.
FBRST force-break, D/T enables and VU1 commands remain Unsupported. Both
interlock encodings are preserved and accepted under synchronous ownership.
CMSAR0 is per-device state, initially zero under deterministic startup, independent
of EE GPRs and the VU microstate layout. Reset clears execution/flags/readiness,
preserves VF/VI/ACC, MicroMem, DataMem and CMSAR0, and normalizes constants.

VCALLMSR first requires both control-read and start services. It reads CCR27 with
interlock 0 through signature 11, validates the complete returned index in 0–511,
and invokes signature 10 at index*8. An out-of-range index is not masked into
MicroMem. Read failure prevents start; successful completion retires EE once.
Failure publishes the exact calling PC and previously captured EE branch state;
it cannot replay a committed VU prefix. Success keeps the local EE call chain
without CPU context handoff. Existing signatures, container 3.25 and layouts remain
unchanged.

Upload analysis records starts in ordinary instructions and executed branch
slots through the same snapshot path. A false likely branch skips its slot.
Explicit CMSAR0 constants survive reset; unknown startup values remain unknown.
The CCR fixture starts at byte 16, executes 17 pairs and reads stopped TPC19.
It prints 16 scalar values and 12 vector components against independent literals.
Manual widths and emulator discrepancies are recorded in the
source index.

Local ordinary Debug validation passed the unified 37 Python checks
and all associated doctest suites. All ten complete EE fixtures passed
auto/interpreter serial and KExit checks. The CCR fixture matched 28 literal raw
values and used package-native VU blocks in auto, with zero native VU
blocks in forced IR. none/ssa/O2/O3 passed LLVM verifier/object checks.
Provider and synthetic tests cover read-only writes, complete index validation,
missing read/start services, precise slots and failure without replay. Reports
are retained at `build/vu-ccr-tests.log` and
`build/homebrew/hello-reemotion-vu0-ccr/ee-vu.{auto,native,ir}.serial.txt`.
This is local synchronous evidence, not a new Play! or hardware validation.

## Synchronous EE macro execution

Ninety-two canonical macro classes execute through context-free
`reemotion_vu0_macro_v1`, signature 15. It borrows the per-instance VU0 state and
DataMem, with no EE context, MicroMem entry, callback, retained pointer or thread
switch. Uploads, micro execution and macro operations must be serialized by the
owner. Busy/failed devices reject access. State with a pending branch/E slot
or unpublished flags is Unsupported before effects. Pending Q is accepted only
by DIV/SQRT/RSQRT/WAITQ; other macro kinds require it drained. Both a
normal stopped state and an E-completed state are accepted; exact TPC and
completion controls remain unchanged.

| Kind | Canonical operation | Parameters and effects |
| --- | --- | --- |
| 1 | VSUB | VF destination/source/target0–31, mask 0–15; capture source lanes before masked subtraction; preserve unselected lanes; publish MAC/status |
| 2 | VIADD | VI destination/source/target0–15, mask 0; wrap 16-bit addition; discard VI00 write |
| 3 | VSQI | Stored VF destination 0–31, VI base source 0–15, target 0, mask 0–15; store selected raw lanes then increment base modulo 16, even with an empty mask |
| 4 | VISWR | Stored VI destination 0–15, VI base source 0–15, target 0, mask 0–15; zero-extend low 16 into every selected DataMem word |
| 5 | VADD | VF destination/source/target0–31, mask 0–15; capture sources, add selected lanes and publish MAC/status |
| 6 | VMUL | Same operands as VADD; multiply selected lanes and publish MAC/status |
| 7 | VMAX | Same operands as VADD; raw-bit ordered maximum, preserve MAC/status |
| 8 | VMINI | Same operands as VADD; raw-bit ordered minimum, preserve MAC/status |
| 9 | VISUB | VI destination/source/target0–15, mask 0; wrap 16-bit subtraction |
| 10 | VIAND | Same operands as VISUB; bitwise 16 AND |
| 11 | VIOR | Same operands as VISUB; bitwise 16 OR |
| 12 | VMADD | VF destination/source/target0–31, mask 0–15; ACC plus separately rounded product into VF; preserve ACC |
| 13 | VMSUB | Same operands as VMADD; ACC minus product into VF; preserve ACC |
| 14 | VADDA | Destination0 (implicit ACC), VF source/target0–31, mask 0–15; sum into selected ACC lanes |
| 15 | VSUBA | Same operands as VADDA; difference into selected ACC lanes |
| 16 | VMULA | Same operands as VADDA; product into selected ACC lanes |
| 17 | VMADDA | Same operands as VADDA; ACC plus separately rounded product into ACC |
| 18 | VMSUBA | Same operands as VADDA; ACC minus separately rounded product into ACC |
| 19 | VDIV | destination=fs component 0–3, source=VFfs0–31, target=VFft0–31, mask=ft component 0–3; divide selected sources into Q |
| 20 | VSQRT | destination/source0, target=VFft0–31, mask=ft component 0–3; square root of absolute selected source into Q |
| 21 | VRSQRT | Same operands as VDIV; selected fs divided by square root of absolute selected ft into Q |
| 22 | VWAITQ | All operands 0; publish an existing pending Q result; idle wait preserves raw Q |
| 23 | VABS | VF destination/source, target 0, mask 0–15; clear raw sign bits |
| 24 | VFTOI0/4/12/15 | VF destination/source, target=scale 0/4/12/15, mask 0–15 |
| 25 | VITOF0/4/12/15 | Same parameters as FTOI; signed raw 32 to scaled binary32 |
| 26 | VMOVE | VF destination/source, target 0, mask 0–15; raw selected copy |
| 27 | VMR32 | Same parameters as MOVE; selected x/y/z/w read captured y/z/w/x |
| 28 | VOPMULA | Destination0, VF source/target, fixed mask 14; cyclic product into ACC.xyz |
| 29 | VOPMSUB | VF destination/source/target, fixed mask 14; ACC.xyz minus cyclic product into VF.xyz |
| 30 | VNOP | All operands 0; preserve visible registers and flags |
| 31 | VIADDI | VI destination/source0–15, target=encoded signed imm5, mask 0 |
| 32 | VMFIR | VF destination, VI source 0–15, target 0, mask 0–15; signed raw 16 to raw 32 |
| 33 | VMTIR | VI destination 0–15, VF source, target 0, mask=component 0–3; raw low 16 |
| 34 | VLQI | VF destination, VI source address 0–15, target 0, mask 0–15; post-increment |
| 35 | VLQD | Same as VLQI; pre-decrement |
| 36 | VSQD | Stored VF destination, VI source address 0–15, target 0, mask 0–15; pre-decrement |
| 37 | VILWR | VI destination/address 0–15, target 0, one selected lane; raw low 16 load |
| 38 | VRGET | VF destination, source/target0, mask 0–15; broadcast 1.R |
| 39 | VRNEXT | Same as VRGET; advance 23-bit R even when writeback is discarded |
| 40 | VRINIT | destination/target0, VF source, mask=component 0–3; replace R mantissa |
| 41 | VRXOR | Same as VRINIT; XOR R with source mantissa |
| 42 | VCLIP | destination 0, VF source/target, fixed mask 14; xyz relative to abs(ft.w) |

VF00/VI00 reads synthesize constants. The DataMem address follows the existing
VU0 wrapping rule; the unimplemented VU1 register window is rejected before
any store or increment. All parameters and state are checked before effects;
failure leaves state and DataMem unchanged. The shared micro semantic core
evaluates arithmetic/raw stores, but its micro-PC advance is not exposed.
Macro completion publishes flags and clears dependency/conditional-VI history
before the next synchronous observation. No1056-byte state clone is required.
The numerical profile remains the selected experimental VU host profile.
MAX/MINI select an original raw 32 operand through the shared micro comparator,
including signed zeros and exponent 255 encodings; they do not normalize values
through host floating arithmetic or change flags. Integer macros preserve
MAC/status and discard only VI00 writeback. ACC writers preserve unselected ACC
lanes; VMADD/VMSUB preserve all ACC bits and capture sources before overlapping
VF writeback. These seven operations publish arithmetic MAC/status through the
shared micro evaluator, including sticky product flags and final current flags.
Multiply and ACC add/subtract round separately; no FMA contraction is used.
All x/y/z/w broadcasts of these twelve upper arithmetic/selection operations
are implemented. Signature 15 encodes the base kind in bits 7:0 and broadcast
selector in bits 10:8: zero means ordinary vector,1/2/3/4 mean ft.x/y/z/w,
5 means I and 6 means published Q.
Only the upper kinds 1,5–8,12–18 accept a nonzero selector. Other bits or
integer/store combinations are rejected before effects. No raw instruction
word is passed, and no new signature or state layout is introduced.

Broadcast captures ft's selected raw 32 before any write, even when fd aliases
ft and the write mask includes the broadcast lane. The source selection is
independent of destination mask, and VF00.w still synthesizes 1. ACC writers
retain destination 0. MAX/MINI broadcasts preserve raw selection and flags;
other forms use the shared approximate FMAC policy, including ADD with VF00
zero (which still normalizes arithmetic inputs). Comparison limits are indexed under
EE broadcast macros.

All22 scalar-I/Q consumers are implemented: ADD/SUB/MUL/MADD/MSUB and their
five ACC forms accept I or Q; MAX/MINI accept I only. Signature 15 requires
target 0 for either scalar selector. Q with MAX/MINI, nonzero scalar targets,
selectors above 6 or selectors on integer/store kinds reject before effects.
I/Q are captured from the per-device shared registers, never a VF lane or a
caller-supplied floating value. Arithmetic applies the existing selected
normalization; MAXi/MINIi retain raw selection and flags. Unselected VF/ACC,
I/Q, TPC and completion controls remain unchanged. Pending Q still rejects
at the consumer entry guard. Sources and numeric differences are indexed under
EE I/Q scalar macros.

The hardware macro pipeline does not automatically protect ACC dependencies.
The functional serialized profile exposes completed ACC effects immediately;
the homebrew explicitly pads ACC producers and consumers. This establishes
functional results, not hardware hazard timing. The manual and both pinned
emulator implementations are indexed under
accumulator macros.

This serialized publication models functional macro dependencies; it does not
reproduce the hardware macro pipeline, concurrent micro interlocks or an EE
cycle clock. Other macro classes need additional frontend/execution work.
Lowering passes normalized canonical operands, without
runtime instruction decoding or CPU-state handoff. Its failures preserve exact
EE PC and captured branch control, including delay-slot calls and COP2 gates.

Static upload analysis preserves EE constants and MicroMem across these macros.
Macro stores conservatively invalidate all tracked VU0 DataMem bytes because
the current analysis does not propagate VI addresses/VF contents. Later EE
reads cannot resurrect overwritten startup data. This does not prove the
macro call was reached or that an unsupported device window can execute.
Sources and emulator limits are indexed under
macro evidence.

### EE Q publication

VDIV/VSQRT/VRSQRT reuse the shared experimental micro arithmetic, including
input normalization, separately rounded square root/division and defined
zero/negative-source D/I behavior. They capture selected source components after
source/resource interlocks, preserve VF/VI/ACC/DataMem/I/R/MAC and TPC/end
controls, and publish Q/current D/I/sticky D/I before returning to EE. A prior
pending Q is published first, retaining its sticky flags. VWAITQ publishes a
legal pending result; with no pending result it preserves even arbitrary raw Q.
Each call retires one EE instruction; internal availability steps are neither
additional EE instructions nor a host sleep or timing implementation.

Kinds19–22 require selector 0, components 0–3 and the fixed-zero operands above.
Invalid operands, busy/failed devices, pending branch/E slots or unpublished
FMAC flags reject before aging or effects. No instruction word or EE CPU state
is passed to Runtime. Success continues the existing native call chain, while
failures publish precise EE PC/delay control without retirement or replay.

Both pinned emulators publish their EE macro Q eagerly; this selected
synchronous profile follows that functional behavior. Micro DIV/SQRT/RSQRT
still queue Q with 6/12 remaining steps, and micro upper Q consumers can observe
the old value until publication. This does not implement hardware macro latency
or asynchronous interlocks. The comparison is indexed under
EE Q producers.

Local Q-macro validation passed all 37 unified Python checks and their
doctest suites in 304.945s. The existing macro fixture matched 409 independently
specified raw results plus PASS in auto/IR. none/ssa/O2/O3 passed verifier,
object and typed-call/slot checks. Pending-Q, special values, source readiness,
VF00, D/I preservation and pre-effect rejection were checked locally.
The report is `build/vu-q-macro-tests.log`; engine output remains under
`build/homebrew/hello-reemotion-vu0-macro/ee-vu.{auto,native,ir}.serial.txt`.
This is functional synchronous evidence, without new Play!/hardware or EE clock
validation.

### EE unary, transfer and outer-product macros

The 14 additional EE classes reuse the shared micro semantic core. ABS clears
the raw sign bit; MOVE/MR32 preserve all other bits, including exponent 255
and subnormal patterns. Selected lanes are captured before overlapping
destination writes; MR32 rotates source components, not the destination mask.
Unselected destination lanes and VF00 remain unchanged.

FTOI normalizes arithmetic inputs under the selected profile, scales by 2^N,
truncates toward zero and clamps to signed 32 before a host integer cast.
ITOF treats input bits as signed 32, rounds to nearest binary32 and scales by
2^-N. N is 0,4,12 or 15. Unary/conversion/raw transfer operations preserve
MAC/status. These are the experimental profile's defined conversions rather
than hardware bit-identity claims.

OPMULA writes fs.y*ft.z, fs.z*ft.x, fs.x*ft.y into ACC.xyz. OPMSUB subtracts
those products from existing ACC.xyz into VF.xyz and preserves ACC. Both
preserve w and publish the shared FMAC MAC/status behavior. Product and ACC
subtraction round separately; no FMA is introduced. VNOP has no register or
flag effect. All kinds 23–30 require selector 0 and validate parameters/state
before aging dependencies or effects. Pending Q and unpublished FMAC flags
remain unsupported for these calls. TPC/end controls are preserved.

The source comparison is indexed under
unary/transfer/outer macro evidence.
The extended fixture prints 467 independent raw results plus PASS, including
all conversion scales, raw transfers, masked overlapping rotation, outer ACC
and flags, and VNOP in an EE delay slot. Native/IR transport and provider
tests retain the existing no-context, no-replay protocol.

Local validation passed all 37 unified Python checks and their doctest
suites in 318.235s (`build/vu-unary-macro-tests.log`). Decoder18/IR39/Runtime58
and native-infrastructure 72 test cases passed; all LLVM modes verified and
generated objects. The fixture's467 raw results plus PASS matched in
auto/IR. Container 3.14 loaded successfully and prior revisions were
rejected. This records local synchronous execution, not a new Play!/hardware
comparison, asynchronous timing or EE clock implementation.

### EE integer, memory, random and clipping macros

Kinds31–42 require selector 0 and reuse their micro semantics. IADDI decodes
signed imm5, adds to VI and wraps to 16 bits. MFIR sign-extends raw VI16 into
selected VF32 lanes; MTIR takes raw low 16 of its selected source component.
Neither performs float conversion or changes arithmetic flags.

LQI captures the old VI address and increments after reading; LQD/SQD
decrement before access. Address updates wrap 16 bits and never change VI00,
including empty masks and discarded VF00 writeback. DataMem wraps within 4 KiB
under the existing window checks. Nonempty accesses to the unavailable VU1
register window reject before reads, writes, updates or dependency aging.
ILWR captures the address before an aliased destination write. Like micro
ILW/ILWR, it requires exactly one selected lane. Empty or multiple-component
masks remain decodable but return Unsupported before effects: their hardware
behavior is undefined, and the two emulator implementations differ.

RINIT/RXOR use raw low 23 mantissa bits. RGET emits 0x3f800000|R to selected
lanes. RNEXT first advances the deterministic 23-bit polynomial, including
empty masks and VF00 destinations, then performs selected writeback. CLIP
reads fs.xyz and abs(ft.w), shifts its24-bit history by 6 and appends the six
comparison bits; it publishes only CLIP and preserves MAC/status and VF.
Source availability includes ft.w. All calls retain stopped TPC/end state,
pre-effect errors and the existing context-free/non-replay protocol.

Static upload analysis invalidates tracked DataMem for SQD as for SQI/ISWR;
loads and register-only macros preserve MicroMem and EE constants. Sources and
their limits are indexed under
integer/memory/random/clipping macros.

The current macro fixture prints 480 vector components and 40 scalar results
plus PASS, all independently specified. It includes every new class, signed
immediate extremes, source/destination aliasing, updating addresses, raw VI
transfers, discarded RNEXT writeback and two CLIP histories. Artifacts stay in
the existing macro fixture directory; the report is
`build/vu-misc-macro-tests.log`. Other devices, asynchronous execution and EE
clock implementation remain separate work.

Local validation: the unified normal Debug unit run passed all 37
checks in 323.714 seconds. All520 raw results and PASS matched in auto/IR.
The run covered none/ssa/O2/O3 verification and object emission, container 3.15
loading, signature 15 transport, real providers and existing fallback regressions.
This is ReEmotion execution evidence, not a new Play! or hardware result.
