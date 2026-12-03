# EE image discovery and current-code execution

The offline compiler can collect a startup EE image and independent overlay
images. Runtime selects precompiled code against current guest bytes.
Captured content is canonicalized at zero and binds an actual guest base at entry. A miss
executes those bytes in the interpreter; restoring a known version makes its
AOT entry eligible again. This uses container 3.29, Machine layout 5 and the
existing EE signature 17. Runtime has no LLVM dependency or JIT.

## Offline inputs and executable evidence

`aot::EeProgram` owns named images and discovery diagnostics. Image zero is the
startup image. Later images describe possible future contents, including
different versions at the same guest address. Only the startup image contributes
installation regions, zero-fill and the initial mapping plan to the package.
Overlay source bytes describe expected instructions, not permission to copy
them into RAM before the guest loader does so.

The frontend accepts the following inputs:

- An EE ELF with `--discover-code`, optionally followed by repeated `--overlay`.
  ELF entry and defined function symbols in executable sections supply roots.
  Defined, aligned global/weak `STT_NOTYPE` labels in executable sections are
  also roots: legacy SDK assembly often omits `STT_FUNC`. These are native code
  candidates, not inferred C calling conventions. Local untyped labels, objects,
  undefined/absolute symbols and labels outside initialized executable sections
  do not gain this admission. The existing discovery/root budgets still apply.
- Raw overlay bytes with `--overlay-base` and explicit `--overlay-entry` roots.
  These options belong to the nearest preceding `--overlay`.
- `--iso` for ISO9660: read `SYSTEM.CNF`/`BOOT2`, then collect recognized MWo3
  files. ISO traversal uses bounded extents and directory records; it does not
  read the whole disc into memory or classify arbitrary assets as code.
- A standalone program collection through `--load-ir`. The collection contains
  owned, independently verified PS2 IR modules and needs none of its input files
  during lowering or execution.

MWo3 handling retains the complete loaded file, its declared load address, BSS
length and constructor table. The field at offset 12 is not treated as an entry.
Local nonzero constructor pointers and explicit user roots are executable
evidence. With neither, the file remains a data-only image and the report states
that executable roots were not proved. A loader-function name or decodable
payload alone does not prove executable content. The adapter recognizes the
format; it does not symbolically emulate arbitrary game loaders or infer their
compressed/encrypted output.

Some overlay link scripts reserve several zero-file-size PT_LOAD alternatives
at the same address. The program adapter coalesces only matching-base
reservations with the same physical address, flags and alignment. Initialized
overlaps and malformed alignment remain errors. The ordinary PS2 ELF reader
retains its strict overlap rule. Normalization never changes installed bytes.

## Bounded code discovery

Discovery follows successors from established roots. It tracks GPR constants,
joins conflicting values to unknown and resolves provable indirect targets.
Conditions and indirect destinations are captured before link-register updates
and delay-slot effects. Conditional paths, likely annulment and return
continuations retain their own facts; a call continuation does not inherit
unproved callee-preserved constants. Unknown instruction effects invalidate
facts. Initialized data loads do not establish constants without an immutability
proof.

Unknown targets and unsupported instructions are diagnostic boundaries, not
permission to scan the remaining file as instructions. Known independent roots
continue to be explored. A monotonic worklist reaches a fixed point without
unrolling loops. The default per-image budget is 1,048,576 analysis steps; limits
include 4096 images,65,536 roots and 65,536 diagnostic boundaries, and a 256 MiB
owned collection. Code ranges do not merge across region boundaries.

The `REEPROG1` offline collection uses explicit little-endian fields, bounded
record lengths, unique image/module/source identities and verified module wire
records. It is an offline format only. Neither it nor decoded PS2 IR records
appear in the product host ELF. Text inspection supports `--no-data`.

## Lowering, Passes and packaging

Every image lowers in an independent LLVM context, then joins the startup
module before mandatory semantic Passes and bounded partitioning. The startup
mapping plan is shared; an overlay cannot introduce a separate TLB initialization
sequence. Per-image mapping constants and entry tables remain distinct even when
guest addresses overlap. Overlay installation metadata is not merged into the
startup guest image. EE images, IOP modules and VU domains retain separate
bounded compilation groups.

Lowering emits `reemotion.ee.package` facts for actual CFG leaders, their image
identity, mapping stage, source bytes and native wrapper name. It also emits
block-entry markers carrying complete expected instruction words and source PC.
`EeCodeGuardPass` runs before quota insertion and generic optimization. Each
actual guest CFG entry/backedge validates once; native region grouping does not
change that boundary. Pure arithmetic and NOP instructions have no source guard.

A running guest block may finish using its original AOT code after a store or
provider changes that block. The next block admission checks its complete bytes,
including the branch delay slot (conservatively including annulled likely slots).
The protected path observes dirty/manual state. With the certified page proof
below, a block wholly on still protected pages can also pass during global
manual mode. Other manual admissions compare every word, including across
mapping/page boundaries: writable pages may change again without another
fault/epoch. A mismatch publishes the unexecuted
block's entry state and returns Dispatch without replaying previous effects or
charging previous work twice. Retained calls may finish their current block;
actual native reentry validates again. Fetch/access/COP0 checks remain separate.

Private immutable expected-word arrays and shared comparison helpers require no
new import, public C ABI or container version. Volatile dirty observation must
remain on loop backedges after optimization/partitioning.

After optimization, the single metadata owner materializes pointer-free
`.reemotion.ee.blocks` descriptors. The self-linker resolves native symbols and
writes the [EE directory](host-elf.md#ee-code-directory). It needs neither the
input ELF nor a system linker. The loader validates the complete directory
before publishing borrowed source spans and callable pointers.

## Runtime ownership and source selection

`HostPackage` owns sealed native code and expected bytes. `EeCodeCache` borrows
them for one execution owner. Fixed candidates are indexed by PC and mapping
stage; captured relative candidates match source content and compiler-published
leader offsets at the actual base, as described below.
Fixed candidates take precedence even when relative content also matches;
relative fallback retains sorted catalogue order. A proposed separate relative
index did not improve startup in paired measurements and was removed. Neither
lookup caches a guest-memory match or weakens validation on later calls.
The package's algorithm-tagged CRC32C remains an integrity check at admission.
The cache separately records each admitted source length and its process-local
GxHash128/seed0 through `support::memory_hash`. Selection checks the PC, mapping
stage, exact admitted source length and both 64-bit hash halves against current
RAM/scratchpad. It performs no subsequent full source-byte comparison and does
not reread expected bytes. The accepted runtime identity is length plus 128-bit
hash; image names and unrelated RAM/device data are excluded.

The vendored [MIT header](../third_party/gxhash/README.md) is compiled privately
with strict object bounds. Runtime requires host AES support and checks it in
baseline code before guest entry, including interpreter mode. Only the isolated
implementation enables AES/SSE2 or ARM crypto/NEON. Unsupported hosts return an
explicit error; there is no weaker hash fallback or automatic AOT disablement.
These fingerprints are not serialized; package, IR and public C ABI formats
retain their existing checksums and layouts. Offline discovery/deduplication
continues to compare full source bytes.

Candidate RAM/scratchpad pages are initially write-protected. The thread-local
fault record recognizes only writes to tracked pages. Its handler changes page
protection and sets preallocated signal flags; it does not allocate, log, decode,
hash, call services or execute guest work. Unrelated faults follow the prior
handler. Ordinary owner code observes dirtiness and advances the epoch. Written
pages normally remain writable: entry selection rehashes current source, while
the native block guards described above check complete blocks. The bounded
complete-coverage rearm below is the sole exception; it does not require
unbounded protection faults on mixed code/data pages.
Identical-byte stores are legal. Kernel-mediated writes must prepare tracked
pages before invoking a host syscall, or stage results in owned storage and
copy on the owner.

## Bounded complete instruction protection

The Runtime supplies `EeCodeCoverage` only from the complete instruction
dependencies of the original installed guest image. Fixed native directory
records describe entry prefixes through a branch; they are not full instruction
coverage. Rehashing those prefixes alone cannot justify clearing manual mode.
The Runtime freezes GxHash128 values for its already coalesced dependency ranges
immediately after copying sealed package initialization bytes, before any later
Runtime initialization or guest execution. Cache admission copies the range/hash
values and detects any intervening change. It never substitutes the current
bytes for the frozen identity or compares expected source bytes after admission.

Rearming is limited to one fixed image, a single immutable mapping stage and
its original backing/mapping identity. Every stage-zero entry prefix must fit
the complete coverage. Alternate images, relative catalogues and multi-stage
plans retain the original policy. Every invocation using coverage must pass
through checked `EeCodeCache::execute`; unverified binding invocations force
manual checking and are counted until their actual return, including while
another guest fiber runs. No verified callback may clear checks underneath a
retained unverified call. A binding change cannot silently inherit the proof.

At a checked native entry, all complete instruction ranges must match their
frozen 128-bit hashes before written pages can be protected again. Only after
all protection operations succeed may manual mode clear; partial failure leaves
manual checks enabled. A changed instruction outside the entry prefix refuses
rearming. The next write still faults before it commits, so every instruction's
existing dirty/manual guard remains effective. Guest instructions, original
prefix accounting and delay/control state are unchanged.

There are at most four attempts per cache lifetime and at most one attempt per
observed write epoch. Once exhausted, ordinary writable-page/manual checking
continues. This prevents repeated data stores on a mixed page from creating an
unbounded fault loop. The signal handler still only unprotects/marks pages;
all hashing and rearming run on the execution owner. No guest ABI/container or
Runtime LLVM/JIT change is made.

The protected guard path inlines one dirty/manual observation per guest block.
The full comparison remains shared and out of line. Existing complete-coverage,
attempt-bound, binding and rearm tests remain required. The former per-instruction
source-check requirement is superseded by the user-selected block semantics;
this is a functional granularity choice, not an instruction-cache timing claim.

### Preserve clean pages during manual checking

A mixed code/data page can exhaust the four-attempt rearm budget through
ordinary data writes, leaving global manual mode enabled while unrelated code
pages remain protected. Such pages need not repeatedly compare their words.

For a fixed single-stage image, the compiler records a block's physical bank
and offset only when the entire block has one readable, unambiguous mapping.
Aliases and scratchpad are supported; split ranges, unknown mappings and
relative images retain full comparison. These are private source-guard facts,
not a specialization of ordinary guest data accesses.

Runtime advertises the optional page capability only after all initial complete
instruction hashes match and RAM/scratchpad host ranges are disjoint. An alias
could leave one bank's record protected after a fault unprotects the same bytes
through the other bank; such bindings retain full comparison. This eligibility
check runs once at cache creation. The proof reuses the preallocated signal page table:
state 1 means still protected, state 2 means written/writable. The generated guard
checks the original memory view, mapping pointer/identity/stage and both backing
pointers before trusting it, then reads every physical page touched by the
block. A written/untracked page, missing capability, pending dirty observation
or changed binding takes the shared full-comparison path. Later writes to an
already writable page still compare on every block entry. No validity is cached
by epoch; a currently executing block retains the existing completion rule.

The code-state layout and imports remain unchanged. Its private `reserved` word
advertises tag `0x50414731`; its dirty pointer still addresses an ordinary
volatile 32-bit dirty word at offset zero of the owner-private page descriptor.
Older packages ignore the capability and retain complete manual checks. A new
package on an older Runtime sees no capability and takes the same fallback.
The descriptor borrows the cache's stable page tables and expires with the
cache after native frames have finished. No new bitmap, worker, guest ABI,
container field, rearm allowance or device timing is introduced. Rebuild AOT
packages to obtain the faster generated guard.

For O2/O3, the compiler shares a constant predicate for each enclosing4KiB
physical range (up to 4096 per module). The private non-inline clone accepts
Machine only, folding bank, start and length while retaining every capability,
binding, page-bound and volatile-flag check. Its enclosing range can only make
admission more conservative for any host page size; it does not change the
exact original block-word comparison. Multiple blocks in one range reuse the
predicate. None/SSA and excess/unproved ranges keep the ordinary C guard.
There is no new epoch cache, readonly/noalias promise or Runtime state. See
[controlled measurements](profiling.md).

A compiler-proven byte-reservoir helper may compare its complete 152-byte idiom
once for an observer-free segment, then prove all writes disjoint from that
source. It exits at any actual callback and revalidates on the next admission;
no manual result is cached by epoch or reused across observers. This removes
redundant comparisons only where the original source cannot change. Unproved
cases keep their original block guards. See [LLVM lowering](llvm-aot-backend.md).

`auto` prefers a matching entry. Dispatch resumes from the published PC and
delay tuple with the same Machine, memory, costs and device state. Once a
captured indirect destination is normalized, selection happens before its first
instruction is fetched. The interpreter reads current bytes and can return at
a known native leader. It never restarts ELF entry. `interpreter` bypasses native
EE, IOP and VU entries. There is no strict native mode or requirement that a
valid thread/callback root have precompiled code.

EE, IOP and SIF remain on the execution owner. Guest code uploads and native
calls are serialized there. Renderer messages own copied GIF payloads and never
borrow tracking state. Stop/join and fiber teardown precede removal of tracking
or package mappings. A future non-LLVM JIT can provide candidates at the same
selection boundary; it is not implemented here.

## Verification scope

The grouped `homebrew-ee` ELF has a separate overlay entry. It installs version 1
and version 2 at the same address, installs uncompiled version 3 at both 0x80000
and 0x90000, then restores version 1. Each call prints actual and independently
written expected results. Runtime tests compare terminal EE state, cost and
output between auto and interpreter. The original package records three real
overlay native entries in auto; after capturing and compiling version 3 once,
the rebuilt package records five. Both placements use one relative body. Before
that compilation, each uncompiled call interprets current bytes and returns to
compiled code.

Additional tests cover distinct GxHash128 identities despite equal package CRC32C,
page faults, aliases, scratchpad writes,
same-value stores, changed next instructions, captured slots, source lifetime,
invalid stages, corrupt ranges/permissions/fingerprints, collection round trips
and bounded synthetic ISO inputs. Real ISO assessment is discovery evidence,
not a claim that its game boots. Dynamic TLB, instruction-cache timing, arbitrary
loader inference and JIT remain outside this contract.

The existing Runtime target also checks upstream GxHash4 literal vectors at 64
alignments, including both halves of a full 128-bit vector, lane-size boundaries,
zero-length inputs, protected pages and changes inside/outside source spans.
Cached expected bytes are changed in a test-only backing to prove that selection
uses the admitted length/hash without rereading those bytes. Host AES detection
is asserted against CPU capabilities. This is functional integration evidence, not a speedup claim or
an RK3566 hardware run.


## Runtime execution evidence

Mandatory [EE code capture](ee-code-capture.md) records reached interpreted blocks
for a later offline build. Capture files retain source bytes and reached entries;
Output-relative automatic AOT import (or manual `--code-capture`) treats each
snapshot as a separate overlay without inferring a
whole loaded-program extent or merging observations from different times. The
ordinary guest upload still supplies all runtime bytes. The grouped regression
proves that an uncompiled dynamic version can be captured, imported and selected
natively by the next package while retaining identical guest state and cost.

The game identity is the complete original PS2 ELF GxHash128. Final ELF
publication removes only unchanged capture files fully covered by its native
catalogue; foreign and uncompiled evidence remains.

## Relative captured overlays

Captured content uses one native body and full-source length/GxHash128 identity.
Its EE directory kind 1 selects signature 26 with an immutable 16-byte binding:
actual base, source extent, entry offset and mapping stage. The loader validates
relative entry offsets inside their complete expected source; Runtime verifies
actual executable RAM/scratchpad placement and content before entry. Fixed
startup/explicit overlays retain kind 0/signature 17 and their ordinary PC keys.

Relative branches, links, traps, HLE, quota and source guards use actual PCs.
J/JAL derive the target high region from actual PC+4 while keeping encoded low
bits; absolute data operands are unchanged. Each retained call owns its binding,
and outlining preserves the loaded base in the existing frame. There is no
shared mutable base or executable-code patching. Captured provenance disables
unproved absolute callback/link facts, leaving Runtime validation in place.

One game owns one package directory; source files are flat
`ee/<memory-GxHash128>.ee`, with original ELF identity in metadata. One content
file can describe multiple observed positions. After final publication, relative
AOT coverage can consume those positions together. See [capture and binding](ee-code-capture.md).
