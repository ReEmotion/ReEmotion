# EE execution capture and content-addressed AOT

Runtime always collects reached interpreted EE code for later offline AOT. One
game owns one package directory. Normal collection uses exactly:

```text
<package-directory>/ee/<memory-GxHash128>.ee
```

The filename hashes source bytes only. Guest PC, mapping stage and game identity
are metadata inside the file. Equal content at another address uses the same
file; different content uses another file. There are no per-game hash folders,
run folders or empty session files. A fully native run creates no capture file.
There is no enable/disable switch or Runtime compiler.

## Game identity and ownership

The game ID remains GxHash4/128, seed 0, over the entire original PS2 ELF file,
including bytes outside PT_LOAD. It survives IR, object and host package creation;
Runtime never reopens the source ELF. Host ELF addresses and initialized RAM are
not game IDs. The single-game package-directory convention supplies the namespace;
the original ELF hash inside metadata validates offline imports.

`LaunchConfig::runtime_directory()` is the host package's parent; collection is
its `ee` child. It is separate from guest arguments, cwd and persistent-data/host:
roots. Configuration creates nothing. Library callers can specify a directory
and smaller bounds; byte-package calls without LaunchConfig default to cwd/ee.
Synthetic inputs can lack an original ELF ID and cannot use game-specific
automatic import. Each source file retains observations of entry PC, backing
placement, mapping/profile, ELF ID and completed-entry evidence. Repeated runs
merge matching observations. Counts retain the largest observed per-run count;
they are execution evidence, not accumulated profiling counters.

The collector belongs to the EE/IOP/SIF execution owner. It snapshots before
instruction effects and confirms an entry only after its first instruction
commits. Branches include a supported non-control delay slot. Syscalls, ERET,
unsupported decoding, mapping discontinuities,4 KiB page boundaries and the block
limit end a snapshot. Writes alone do not establish code; transfer sizes never
establish a whole executable program's extent. Separate snapshots are not merged
into an assumed simultaneous memory image. Native and VU execution are not
collected by this increment.

Normal completion, controlled failure and cooperative cancellation publish
accepted evidence after retained frames finish. A directory advisory lock
serializes cooperating publishers and linker cleanup; it creates no lock file.
Each write publishes by sibling temporary and atomic rename. Publication failure
is explicit and never replays guest effects. Forced process termination does not
guarantee persistence. Signal handlers never hash, allocate or perform I/O.

## File format and bounds

The content-addressed format is `REEFILE1`, version 1, explicitly little-endian.
It stores one source payload and at most 4096 distinct origin records. Hosts need
AES for GxHash4/128 with seed 0 and strict bounds. Per execution bounds remain 255
observations,4096 bytes per snapshot and 1,044,480 copied source bytes. Exceeding a
bound preserves earlier evidence and reports truncation in the result and saved
origin metadata. With no committed entry, no source file is emitted.

| Header offset | Encoding |
| --- | --- |
| 0 | Eight bytes `REEFILE1` |
| 8,12 | u32 version 1, header size 48 |
| 16 | u64 complete file extent |
| 24,32 | u64 source GxHash128 low/high |
| 40,44 | u32 source length, origin count |
| 48 | Source bytes, followed immediately by 64-byte origins |

| Origin offset | Encoding |
| --- | --- |
| 0 | u64 mapping identity |
| 8,12 | u32 semantic profile 1..3, timing profile 1 |
| 16,20 | u32 startup entry, flags: bit 0 ELF ID present, bit 1 truncated |
| 24,32 | u64 original ELF GxHash128 low/high, zero if absent |
| 40,44,48,52 | u32 observed PC, mapping stage, backing bank, backing offset |
| 56 | u64 completed entry evidence count, nonzero |

The codec checks exact extents, hashes, alignment, backing bounds, profiles,
reserved bits and duplicate origins. Automatic scans validate the filename
against the payload hash and inspect only regular `.ee` files directly in `ee`.
Unrelated files are ignored. A legacy `REECAP01` capture remains an explicitly
supplied offline input; old directory trees are not automatically scanned,
migrated or removed. Captures contain source evidence, never product PS2 IR.

## Relative guest execution

Captured source becomes an independent overlay at canonical guest base zero.
Equal content is imported once, regardless of observed addresses. Lowering uses
base-relative CFG offsets and actual guest PCs for execution. It does not rewrite
guest immediate constants or assume arbitrary uploaded bytes are PIC.

Container 3.29 distinguishes fixed signature 17 entries from relative signature 26
entries in the EE directory. Relative entries use:

```c
uint32_t entry(Machine *, EeContext *, const EeBinding *);
/* EeBinding: four u32s,16 bytes/alignment4 */
/* base, source_bytes, entry_offset, mapping_stage */
```

Runtime hashes actual source at a candidate base, checks the complete executable
mapping/backing extent and protects its pages before selecting a native entry.
The same sealed host function can execute at different guest bases. Entry offsets
must be compiler-published CFG leaders. Bounds, stage, entry and source length
are checked before executing. Each call owns its immutable binding on the owner
stack; generated regions retain the loaded base in their existing frame. No
mutable global base or writable/executable host-code patching is involved.

Branches, branch links, faults, HLE publication, quota continuations and source
guards use actual PCs. Indirect returns preserve full B64 validation. J/JAL keep
the encoded low 26 target bits and derive their high region from actual PC+4;
absolute operands retain their architectural meaning. Materialized absolute
addresses are not reclassified as relative roots. A source mismatch publishes
actual PC/captured delay control and charges only completed work, without replay.

Captured modules retain Runtime validation of unknown callback/thread parameters.
Snapshots with no supported entry atom are retained without native publication:
for example ERET, an unknown instruction or a control transfer captured without
its delay slot. Automatic import reports the original PC and boundary reason,
continues compiling other sources and leaves this evidence for later work.
Explicit non-capture inputs still reject an unusable selected entry. Existing
overlay tests cover retained bytes alongside independently compilable images.
Isolated TLBWI/MTC0 EntryHi fragments remain uncompiled evidence with an explicit
boundary: they cannot invent the missing initialization prefix or a new mapping
plan. Startup alone installs bytes. CPU, Machine and MemoryView layouts remain
unchanged; the new binding has its own signature and layout. Old containers are
rejected and must be rebuilt.

## Automatic import and cleanup

Use ordinary output locations beneath the game's package directory:

```sh
reemotion-aot ir game.elf --discover-code --emit-binary game/startup.ps2ir \
  --output game/startup.ir
reemotion-aot lower game/startup.ps2ir --opt O3 --emit objects \
  --threads 1 --output game/aot-objects
reemotion-aot link game/aot-objects --output game/game.host.elf
```

Lowering scans `ee` beside the output, and inside an object-output directory.
It filters origins by original ELF ID, startup entry, mapping and profiles, then
checks every observed bank/offset against that mapping. Each distinct source
becomes one relative overlay. Limits are4096 source files/images and 256 MiB of
source bytes. `ir --code-capture <file.ee>` manually imports a file stored elsewhere.

Lowering never deletes evidence. After final ELF publication and load validation,
linking inspects matching source files beside its input/output and inside an
input object directory. Only observations covered by the final native catalogue
are consumed. A relative entry at offset zero covers matching content at any
admitted observed base; fixed entries cover their original PCs. Unprocessed
observations survive, and a file is deleted only when none remain. Cleanup uses
the directory lock and verifies the file has not changed since inspection.
Compilation or publication failure preserves captures. Newly observed matching
content is already covered by relative AOT; genuinely uncompiled content remains.

## Verification

The grouped homebrew-ee overlay entry executes two known versions, an uncompiled
third version at 0x80000 and 0x90000, and restoration. It prints literal actual and
expected results. Initial auto execution enters three fixed native overlays;
after capturing and compiling the third content once, the two additional calls
run natively, for five overlay entries. Terminal CPU state, literal output and
accepted costs match forced interpretation.

The existing Runtime target also compiles one relative body and executes it at
multiple RAM/alias/scratchpad bases and multiple entry offsets. It compares full
CPU state/cost against raw interpretation, checks literal branch/link/delay-slot
results and absolute JAL behavior, malformed bindings, changed code at one base,
other-base validity and restoration. A600-instruction source verifies binding
retention through partitioned native regions; a failed JAL slot verifies actual
PC/delay control and completed-prefix cost. Existing CLI tests cover flat filenames,
repeat collection, one-file/multiple-address import, final cleanup, failed-link
retention and late uncompiled content. Both-target O3 objects are inspected.

Use the unique Debug --jobs 8 runner and existing executables. No Python entry,
CTest, optimization matrix, product thread, emulator run, JIT dependency or
RK3566 hardware execution is introduced.
