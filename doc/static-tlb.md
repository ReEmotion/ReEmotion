# Static EE mapping plans

Every compiled EE module supplies a complete mapping plan, including modules
without TLB instructions. Profile 1 preserves the existing HLE startup address
rules; it is not a BIOS reset image or a universal physical-address mask.
Runtime installs the accepted package's tables and never invents missing rules.

## Mapping model

`runtime/static_mapping.hpp` owns pointer-free `StaticMappingPlan` facts.
Each stage contains virtual ranges, backing IDs, bank-relative offsets,
R/W/X permissions, cache attributes and an owner index. Banks1..5 mean RAM,
scratchpad, MMIO, VU0 MicroMem and DataMem. Cache modes 2,3,7 are retained as
descriptive attributes in the current coherent-memory profile; cache residency
and SYNC.P translation visibility delays are not modeled.

The default table contains 32 MiB RAM at 0,20000000,30000000,80000000,a 0000000;
independent 16 KiB scratchpad at 70000000; MMIO windows 10000000..1000ffff and
12000000..12001fff; and VU0 MicroMem/DataMem at 11000000..11000fff and
11004000..11004fff. MMIO and VU windows also have KSEG0/KSEG1 aliases.
Undeclared holes and crossing accesses fail. KSEG0/KSEG1 are direct segments;
static TLB entries cannot replace them. The remaining supported aliases are an
HLE startup convention, not a BIOS TLB image. CPU segment eligibility is checked
before these tables using the [COP0 mode contract](cop0.md#cpu-segment-eligibility).
Native and interpretive EE accesses apply it; context-free DMA and HLE kernel
memory operations do not inherit the application's user mode.

The indexed bank has 48 entries. PageMask accepts 0,6000,1e000,7e000,1fe000,
7fe000,1ffe000 for 4 KiB,16 KiB,64 KiB,256 KiB,1 MiB,4 MiB,16 MiB pages.
Each non-scratchpad entry describes an even and odd page. VPN/PFN alignment
follows the mask. V grants read/fetch permission; D grants writes; device banks
never become executable. Physical pages must fit a declared backing window.
Invalid pages deny access without contacting devices. Multiple active indexed
entries matching one virtual address are rejected instead of choosing an
invented hardware result.

ASID is EntryHi's low 8 bits. Both EntryLo G bits must be set for Global;
otherwise only entries matching the active ASID participate. A static ASID
change forms its own stage, reconstructed from the indexed write history.
Entries for other ASIDs remain in COP0 but do not participate in that table.
The S bit exists only in EntryLo0: scratchpad mappings require PageMask0,
16 KiB virtual alignment and matching paired V/D bits. PFN/cache fields do
not redirect scratchpad storage. Indexed rewrites replace their previous
mapping; they do not leave stale virtual ranges behind.

## Bounded initialization analysis

`ir::analyze_static_tlb` uses the independently owned PS2 IR module. It tracks
GPR/COP0 constants, immutable initialization-table loads, direct calls/returns
and concrete finite loops, capturing branch inputs before delay slots. A store
marks its backing bytes dirty so later reads cannot recover stale constants
from the original image. Device reads/effects cannot prove configuration.
Unmodeled effects, unknown initialization values/branches, ambiguous indirect
targets and conflicting mapping paths produce an English diagnostic with PC.
This is conservative constant analysis, not an exhaustive symbolic executor.
Even two paths yielding identical maps may be rejected if their controlling
condition cannot be resolved. Defaults are100000 analyzed instructions,
32 nested calls and 256 indexed writes; the package also caps all mapping
transitions at 256. Exceeding a bound fails compilation.

Each approved write records the exact configuration and next stage. A later
unknown execution path is checked conservatively for reachable TLB writes and
ASID changes, including back edges into initialization; it cannot silently
hide reconfiguration. Unresolved computed jumps prevent that proof. All native
source dependencies must retain their bank, offset and executable permission
at every transition. Changing native instruction backing is rejected.
TLBR, TLBP and TLBWR remain Unsupported; there is no random replacement,
dynamic mapping allocation or exception-vector execution.

Runtime TLBWI validates the recorded initialization step and selects its
precompiled mapping stage; it does not construct a new translation table.
Multiple writes in the approved initialization sequence are one configuration.
An unapproved second configuration or mismatched step stops execution before
current-instruction effects. The execution owner logs the PC, stage and COP0
configuration, returns an error and releases resources after native frames
return. It never retries that write through interpreter fallback.

## Per-access memory proof Pass

Optimized SSA/O2/O3 paths run `run_ee_memory_specialization_pass` before semantic-marker
expansion and native-region partitioning, in both text and ThinLTO/object flows.
It consumes each owned ordinary-access marker and that call's constant mapping
stage, independently validating the table's extent, permissions and backing.
Constants, integer masks/arithmetic, conservative GPR known bits through the
actual CFG and LLVM dominating range conditions can prove a complete access.
External resume entries participate in joins. Unknown calls, ambiguous aliases
and unsupported values discard facts; bounded 32-round nonconvergence retains
the dynamic path. No run-time observation is promoted into a static invariant.

A proven RAM/scratchpad/VU0 backing becomes an instance-relative LLVM load/store
with alignment 1. Known effective addresses become constants. A proven MMIO
mapping calls the existing reemotion_mmio_read_v1/write_v1 with the translated
physical address and masked active bits; it remains an observable device call.
There is no new import or baked host pointer. Unproved, denied or crossing
accesses retain the existing specialized dynamic helper. Live COP0 eligibility,
unproved alignment, backing/protection-record validity, failure publication,
quota, source checks and page-fault code invalidation remain. Private GPR-effect
metadata is used for proof, never as an LLVM readonly/noalias promise.

--opt none retains the original helper path. Merge operations still use their
existing implementation. The analysis does not version arbitrary caller input
pointers, infer immutable guest-RAM contents, or support unknown runtime TLB
reconfiguration. An unproved site is not proof that no stronger analysis could
classify it. Compiler logs distinguish static site counts from dynamic frequency.
The assessed game has 28392 sites:1917 ordinary,280 MMIO and 26195 unproved.
See [profiling](profiling.md) for compile cost, exact-output regression and the
absence of a demonstrated game speed gain in this increment.

## Translation and package ownership

Lowering creates `reemotion_mapping_m<ID>_s<N>` readonly LLVM constants and
`reemotion.mapping` metadata containing independent copies of all plan facts.
Its CFG key includes mapping stage and guest PC: initialization loops revisit
the same PC with different stage-specific paths. Ordinary memory helper calls
receive that path's constant array and count explicitly. C seed helpers check
alignment, complete extent, permissions and backing before direct loads/stores
or context-free MMIO calls with translated physical addresses. They do not
scan the 48-entry COP0 bank or call Runtime for ordinary RAM/scratchpad access.
For optimized ordinary loads/stores, lowering now specializes the C helper chain
per stage with a generated constant decision tree. This explicitly consumes
validated range/offset/bank/permission facts instead of relying on LLVM to inline
the generic dynamic table loop. Known inputs can fold to constant results; unknown
addresses still require checked runtime comparisons. The specializer independently
checks disjoint complete ranges before changing lookup order, preserving the
generic first-match path for unsuitable inspection inputs. Alignment, complete
B64/B32 extension eligibility, COP0 checks, extent/permission checks, failure
publication and MMIO synchronization remain. No noalias/readonly assertion is
added to guest state. Unoptimized and merge/source-check helper paths retain
their existing generic implementation. Neither constant-address inference nor
complete elimination of all runtime translation is a correctness requirement.

The shared COP0 effect validates the expected PC, configuration and current
stage before committing TLBWI or an ASID change. Failure leaves that instruction's
bank and stage untouched; previous MTC0 writes remain committed. Lowering only
advances its compile-time stage on the approved instruction's success path.
Quota accounting remains in the mandatory project Pass and includes only
committed prefixes, including delay slots. Native entry checks plan identity
and initial stage; syscall/clock handoffs must preserve the mapping binding.
MMIO/VU providers cannot observe CPU state or modify mapping state.

`PackageMetadataPass` reads only LLVM metadata after merged optimization and
encodes guest initialization layout 2 in `.reemotion.guest`. It does not rerun
PS2 IR analysis or depend on mapping constants surviving optimization.
The [container 3.25 contract](host-elf.md#guest-initialization-description)
defines fixed-width little-endian encoding. The linker and loader share its
validation. `HostPackage::guest_image()` owns parsed plan vectors; payload spans
borrow the package mapping. `MappingBinding` owns C table adapters and borrows
the plan, so both must outlive execution. Each instance owns its stage cursor,
COP0 bank and physical backings. Native, canonical IR and raw interpretation
use the same configuration-commit and address-translation helpers.

## Validation boundaries

The serial TLB homebrew initializes four entries from a constant-table loop,
checks even/odd RAM pages, scratchpad and translated serial MMIO, and prints
independent actual/expected values. The unified runner builds fresh fixtures,
retains all-mode LLVM/object/container outputs and compares native, canonical
IR and raw-fetch execution. Doctest covers default aliases/holes, page sizes,
V/D/S rules, ASID/Global, analysis limits, unknown paths and rejected commits.
These checks are host evidence for the restricted profile. They do not establish
full BIOS, dynamic TLB, cache timing, exception delivery or commercial-game
compatibility. Both LLVM targets have structural/object coverage; the custom
linker and executable package remain x86_64-only.
