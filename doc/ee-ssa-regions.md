# EE bounded SSA regions

## Adopted implementation

The EE compiler now preserves eligible bounded loop SSA through partitioning,
passes a bounded set of cross-region values with their original scalar/vector
types, and gives specialized single-entry loop regions their own local working
Context. Internal transfers continue to use `preserve_nonecc`; public native
entries and Runtime imports retain their existing C ABI. No `tailcc` conversion
or inline-threshold change is introduced.

This adopts the internal call/SSA research as a bounded
compiler increment. It does not turn every guest block into a native function,
force every GPR into a host register, or guarantee register residency through
Runtime calls. Ordinary LLVM optimization still decides inlining, SROA and
physical register allocation. The previous research results describe their own
synthetic graphs, not the performance of this implementation.

The later [live-vector helper Pass](ee-vector-call-pass.md) addresses selected
loop spills across private guard calls after optimization. It does not alter
region transport, local-Context eligibility or the recovery limitation below.

## Partitioning and value transport

Existing branch/slot atoms remain indivisible. EE grouping retains bounded SCCs
and source-backed loop intervals up to the existing 2048-weight limit. A recognized
bounded loop is now isolated from unrelated cold prefix/suffix packing. Ordinary
regions keep their 512-weight bound. Oversized loops retain the bounded fallback;
there is no unbounded whole-program native function.

A PHI whose incoming blocks and users stay in one region remains in SSA. PHIs
with an incoming edge or use in another region retain frame recovery, because
native entry dispatch adds new predecessors. This preserves alternate entries,
repeated switch edges and captured branch/slot values. The change does not simply
delete PHI demotion without rebuilding entry semantics.

For EE only, up to four additional cross-region instruction values use typed
parameters. Eligible values are integers up to 64 bits or fixed vectors up to 128 bits;
PHIs, pointers, scalable vectors, wider values and overflow candidates retain the
existing storage path. Values are selected deterministically in IR order, not
from a game identifier or timing profile. Their original types are retained;
a vector is not converted to a raw i128 parameter just to fill a generic slot.
The existing two GPR slots remain available on nonlocalized paths.

The subsequent follow-up experiment
finds a remaining recovery gap when a loop reenters the defining region while
bypassing the defining block: the region-level liveness cutoff can zero a live
payload. A block-aware repair passes the constructed oracle case, but is not yet
adopted. Existing guest-kernel checks select no such typed payload and do not
cover this shape. Extend the regression and fix recovery before broadening
payload selection; the earlier acceptance results are not exhaustive proof.

The private EE transfer signature is therefore:

```text
i32(Context*, Machine*, Frame*, i32 entry,
    i128 gpr0, i128 gpr1, [up to four typed SSA values])
```

An owner's regions have matching signatures for required `musttail`, which
prevents cyclic stack growth. The public owner still uses a non-tail call and
keeps its captured frame alive. This uniform layout is for these cyclic CFG
transfers; ordinary internal calls do not acquire a universal same-signature
requirement. No new returning numeric helper boundaries are manufactured.

For each transported value, backward region liveness stops at its defining
region. Intervening regions forward live-through values; a dead destination
receives a zero placeholder rather than an unnecessarily live payload. SSAUpdater
repairs the defining region's values against its dispatch entry and merges paths
where necessary. Incoming placeholders cannot replace a value on a path that
originally required a dominating definition. Unselected cross-region values still
use retained-frame storage. This is typed SSA transport, not complete lane-level
GPR promotion across every helper.

## Local loop Context and publication

The external native owner continues to clone the Runtime Context on admission.
Eligible single-entry loop specializations additionally own a 64-byte-aligned
working Context within their own function. A copy initializes it on entry;
normal LLVM optimization can promote visible fields and loop recurrences. All
existing semantic helper calls are redirected to that local working record.
There is no new assumption that a CPU-observing callback cannot read or modify it.

A completed region copies its working record back to the retained owner before
return. Before a musttail transfer, it copies back and forwards the retained
owner address, **never the address of its disappearing local stack allocation**.
Existing explicit CPU publication, syscall reload, precise failure positions,
source guards, quota acceptance and interrupt handling remain in the C seed.
The extra local copy is not a new guest-visible state or Runtime handoff.

Localization is limited by static shape. The region must be cyclic, have a bounded
single-entry specialization and not be the initial Context-admission region.
Direct writes beyond the GPR bank, such as multi-bank accumulator/FP outputs,
keep the previous representation: their additional live outputs caused spill
regressions in the first implementation experiment. Shared recovery dispatchers
also keep the retained owner record. Nonlocalized candidate regions skip the old
static two-GPR cache to avoid undoing loop-local state ownership decisions.
The allocation/copies may survive partially in machine code, so memory traffic,
frame growth and code size are measured rather than inferred from SSA alone.

Private Context scope annotations recognize the localized allocation and extended
parameter list. They preserve existing context-free provider facts without adding
blanket parameter `readonly`, `noalias` or immutable-Context promises. IOP region
signatures, execution policy, guest ABI, Machine/Context layout and container
format remain unchanged. This compiler increment changes no product thread,
Transport ownership, EeClock policy or SPU2/IPU behavior.

## Validation

The existing compiler test target adds structural coverage for retained internal
PHIs, separately recovered entry PHIs, localized Context lifetime, multi-bank
fallback, typed scalar/vector transfers, matching musttail calls and dead payload
edges. Existing large/repeated-switch, tail-frame and native source-write checks
remain active.

A new generated-EE regression uses a cold 530-increment prefix and 20-iteration
scalar or SIMD loop, mixed word writes, branch-slot updates and a final precise
memory fault. Its observer variant calls ordinary SYSCALL and then consumes the
provider's register result. Native and interpreter compare all 832 Context bytes,
accepted cost, clock-provider calls and syscall calls for success-to-fault and
provider failures. Independent literal checks cover sign extension, high 64,
r0, completed loop count and executed slots. The normal generated artifacts use
O3, including existing profiling and cross-target coverage; no new test entry,
executable or CTest target is added.

Performance/size evidence and final verification results are recorded below.
Ignored `build/analysis/ee-ssa-adoption` retains intermediate experiments, rejected
all-context results, final objects/IR/assembly, raw timings, complete states and
build/runner logs. No retail playback or RK3566 hardware speedup is inferred from
these controlled arithmetic kernels.

## Accepted generated-code evidence

The final unique Debug `--jobs 8` runner's compiler route passes 183 cases and
78,474 assertions. Focused final partition/native cases pass 14/409. The Release
compiler rebuilds with profiling OFF; its scalar O3 object is byte-identical to
the Debug compiler's object. Generated profiling behavior is an explicit AOT
option, independent of the host compiler's Debug configuration.

Three alternating rounds of seven native-entry calls each, pinned to one
available CPU, compare the original production arithmetic packages against
newly compiled O3 packages. Each kernel still executes 16,781,312 iterations.
Loading, mapping and state comparisons are outside thread-CPU timing. The
harness uses maximum quota and does not actually call the Runtime clock provider.
The observer/failure coverage belongs to the separate native/interpreter tests.

| Controlled kernel | Baseline CPU ms | Adopted CPU ms | Executable object bytes before → after |
| --- | ---: | ---: | ---: |
| Low64 scalar | 37.896 | 33.676 | 8,314 → 10,403 |
| Packed lanes | 48.790 | 48.692 | 8,394 → 10,211 |
| PHMADH | 95.974 | 95.966 | 8,705 → 8,243 |

The scalar median improves 11.14%; packed and PHMADH are effectively unchanged
in this run. All full 832-byte Context/status/cost results match; independent
scalar/packed recurrence checks pass. PHMADH is variant equivalence, not a new
independent hardware result. No confidence interval or retail speedup is claimed.
The table reports executable object-section totals, not total ELF size or RSS.
Scalar/packed text grows about 25%/22%, while PHMADH stays on the multi-bank
fallback. Localization adds a bounded region-local frame; zero stack traffic,
zero-copy entry and unchanged peak memory are not claimed.

The first broad-localization candidate regressed PHMADH and grew more code;
it is rejected. Isolating loops from cold packing and restricting multi-bank
localization bounds the retained change. Final assembly still shows SIMD spills
around surviving ordinary calls, so the earlier synthetic 39% packed win is not
presented as a product improvement. No inline-threshold or Runtime policy change
is used to hide those costs.

The actual compiler emits three fresh Cortex-A55 objects for scalar, packed and
PHMADH, with their final disassembly retained. Compilation is not RK3566 execution.
An additional attempt to cross-compile the compiler source itself is blocked by
the installed x86-only LLVM multilib configuration headers; it is not reported as
a successful AArch64 compiler build. Public/runtime layouts and execution threads
are unchanged, so no isolated TSAN repeat is required for this compiler-only
increment. Existing packages require recompilation to receive this codegen.
