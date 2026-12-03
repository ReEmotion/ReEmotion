# Fixed IOP dispatch fences

The product SIF peer now batches active IOP execution between fixed owner event
fences, following PCSX2's EE event test and Play!'s quota-driven IOP turn.
A successful turn publishes an absolute fence at the earlier of IOP time+1024
cycles, a real device/kernel deadline, and pending CDVD completion. Repeated EE
observations do not slide it forward. Until that fence, active CPU credit stays
owed: the IOP tick/retirement counters do not advance and no idle cost is
invented. At the fence, `advance_time` pays the target-minus-current delta once,
under the existing 8192-cycle cap and exact instruction-prefix/debt policy.

SIF packets, pending outgoing data/module starts, reset, VBlank phase changes,
accepted EE communication-register writes, shared-drive changes and due events
prevent deferral. Accepted same-value EE writes increment an owner-local,
saturating notification counter; rejected writes and IOP writes do not. The
counter is not guest MMIO or a new cross-thread mailbox. Boundaries and pending
credit are owner-local and reset with the peer. No new worker, host synchronization,
queue, guest ABI or container format is added.

The peer also reuses its published deadline/work result while its owned IOP
state and shared-drive snapshot remain valid. Read-only INTC observation can
reuse the same fixed fence with active credit still owed. This supersedes the
older requirement that every successful passive IOP observation must advance
idle ticks immediately; it does not claim the active CPU is idle. Equality,
new input and other invalidators still take ordinary ordered synchronization.
CPU callbacks and actual device effects remain on the EE/IOP execution owner.

This changes cooperative cross-CPU observation density, not guest cycle rates,
HLE charges or sound arithmetic. It is not PCSX2's signed whole-block overrun
policy or a claim of cycle-exact inter-CPU timing. See
[controlled measurements](profiling.md).

Empty IOP alarm tables now use owner-maintained occupancy to skip 64 empty
slot checks. Live alarm order/deadlines/repeat/cancel/reset are unchanged. See
[current segmentation and measured gain](profiling.md)
for the 75-case regression and modest 1.19% paired OFF result; this is not parity.

Current [EE/IOP tick budgeting](profiling.md) extends
memory-service costs to memmove/bcopy/bzero. The EE-facing event deadline omits
internal CPU debt completion; local scheduling retains it and all cycle charges,
real device deadlines and the existing 1024-cycle handoff quantum.

[IOP counters defer arithmetic](profiling.md)
until a register observation/configuration change or the exact earliest IRQ.
Observed time and absolute deadlines retain divider/HSync phase, masked IRQ
latching and target/overflow flags, without removing guest instructions or cost.

Selected IOP HLE paths now use the [BIOS functional cycle profile](profiling.md),
including measured nonblocking kernel paths and source-counted memcpy/memset.
This supersedes historical whole-service 1-cycle statements only for those paths.
Guest providers keep their dispatch charge plus actual body execution, without
double charging. Owner CPU debt may now exceed40cycles for an atomic HLE service;
EE target/device deadlines/reset still bound its payment. Unmodeled services,
blocking/wakeup work and precise intra-service timing remain documented limits.

The optional [EE/IOP BIOS probe](../tests/homebrew/homebrew-iop/)
measures original service paths using real BIOS code in pinned PCSX2. See the
[cycle observations](profiling.md)
before changing HLE admission costs; guest provider bodies are already charged,
and blocked wall time must not become CPU cost.

# IOP compilation, execution and RPC

IOP is an independent 32-bit R3000A domain with 2 MiB RAM. EE, IOP and SIF
advance on one host execution thread, retaining separate registers, virtual
time and scheduling state. SIF acceptance captures owned transfers; a later
owner poll executes IOP work and queues replies. There is no independent IOP
thread, recursive EE callback, BIOS dependency or runtime LLVM/JIT dependency.
The EE/IOP owner owns SPU2 state, sound RAM, render, DMAC, deadlines, RAM and
guest interrupt handlers. IPU/MPEG and DMA3/4 also execute on the EE owner;
the product no longer creates a multimedia worker. The current
[PCSX2 clock/picture-count cross-check](profiling.md)
finds matching nominal EE/IOP8:1 and 768 IOP-cycle audio sample rates, without
claiming cycle-exact cross-device synchronization.

Optional [read-only ISO media](optical-media.md) now supplies `cdrom0:` file
access and the bounded CDVD read/search profile. Without a mounted image,
services report no disc. The controlled IOPRP2540 reset profile now reads the
requested image, validates ROMDIR/EXTINFO and content version, selects explicit
HLE system providers and starts other valid IRX components sequentially. It
does not execute the original kernel or establish complete service compatibility.
The IOP startup increment records these
gaps and planned host ownership changes; IOP/SIF remain on the EE owner.

## IRX installation and lifetime

IOMAN AddDrv/DelDrv now execute guest init/deinit through retained owner return
gates. Failed initialization does not register a device, duplicates do not call
init twice, and unload refuses a module with a registered driver. File-operation
dispatch to those registered drivers remains follow-up work.

`parse_irx` accepts bounded little-endian ELF32 MIPS IRX types `0xff80` and
`0xff81`. It validates allocated PROGBITS/NOBITS, alignment, overlap, module
identity, executable entry and relocation locations. Supported image fixups
are R_MIPS_32, R_MIPS_26 and paired R_MIPS_HI16/R_MIPS_LO16; standalone LO16
is additionally accepted for `0xff81`. Other relocation kinds fail explicitly.
This is not unrestricted support for every SCE relocation format.

`install_irx` relocates a private image before committing RAM. Import/export
tables retain library names, versions and ordinals. Gates select a compatible
registered guest library first, otherwise an implemented kernel library.
Unknown imports stop execution; a module name never permits skipping code.

Package loading does not start modules. LOADFILE or the independent runtime
API allocates storage and starts the actual entry with argc/argv. Entry results
remain observable. A removable resident returning 2 can be stopped by another
entry invocation with argc=-1. Stop must return NON_RESIDENT_END and leave no
active module threads or RPC servers. Unload refuses started modules and
export libraries with loaded clients. Reset revokes registrations before
clearing modules, queues and RAM. Frames return before storage is reclaimed.

## CPU and native contract

`ReEmotionIopCpuV1` is 192 bytes/alignment 8: 32 B32 GPRs, PC, HI/LO, selected
COP0 state, pending load, captured branch and retired count.
`ReEmotionIopMachineV1` is 64 bytes/alignment 8: checked memory callbacks,
installation base/extent and execution budget. The owning C header asserts
every offset. These records do not reuse the 832-byte EE CPU.

```text
reemotion_iop_m<ID>_native_v1(machine*, cpu*) -> u32
```

Statuses are 0 budget exhausted, 1 owner dispatch, 2 guest exception,
3 unsupported and 4 host failure. A failed access does not commit the current
instruction; earlier work remains committed. Exceptions publish Cause/EPC/Status
and stop rather than claiming a BIOS handler executed.

Interpretation and native code share the C semantic core. It covers integer
arithmetic/logical/shift/comparison, HI/LO multiply/divide, branches/jumps,
byte/half/word/merge accesses and selected COP0 moves/RFE. Sources are captured
before pending-load completion; a current write wins on overlap. Branch inputs
and indirect targets are captured before the slot. Nested control transfers
and unmodeled instructions remain Unsupported. Merged stores are RAM-only,
avoiding a device read followed by a rejected device write.

Optimized AOT expands both C execution layers at generated instruction sites,
then folds the known instruction word. Seed normalization removes O0's implicit
`noinline`; `alwaysinline` overcomes ordinary ThinLTO import budgets. Generated
IOP functions retain the seed's `strictfp` attribute, which avoids the attribute
conflict that previously blocked inlining even for integer code. Relocations
are also available to ordinary folding. The interpreter and its generic decode
remain unchanged. Native-retirement accounting alone is not evidence that the
decoder was eliminated; inspect the compiled calls/IR. See
[the controlled measurement](profiling.md).

Native selection requires full original IRX equality, never a name or CRC alone.
Native constant fixups use the installation base. Each invocation verifies
installed executable bytes. Potential source writes and MMIO stores return to
the owner before another constant instruction executes. At O2/O3, ordinary RAM
stores may continue only when their complete physical range is outside the
module's complete executable-source envelope. This conservative envelope covers
all original executable words, embedded data and intervening gaps; writable
storage beyond it cannot change an admitted instruction. The predicate captures
pre-load-delay operands and uses actual LO16 relocation and alias normalization.
Unsupported fixups, invalid ranges and failed accesses retain the old status
path. Other modules are checked at their next owner admission. None/SSA and
normal deadlines/budgets remain unchanged. See [the controlled evidence](profiling.md).
Modified code and uncompiled modules execute current RAM
words through the same core, without runtime PS2 IR or compiler access.

## Scheduling and devices

The owner selects runnable IOP threads by priority. Implemented kernel subsets
include allocation, coherent cache operations, library registration, thread
start/exit/sleep/wake/priority/delay, FIFO semaphores, event flags, interrupt
enable/suspend and selected sysclib memory/string operations. Unimplemented
ordinals fail explicitly. This is not the complete IOP kernel.

Functional IOP time runs at 36,864,000 cycles/second: one cycle corresponds to
eight nominal EE ticks, or 64 weighted EE fp8 units. The owner target remains
floor(EE cost/64), relative to reset origin;8192 is a maximum cycle budget per
synchronization, not a grant to advance beyond the EE target. Retirement counts
instructions independently. The shared native/interpreter cost helper charges
ordinary instructions 1 cycle, MULT/MULTU8, DIV/DIVU41, following pinned PCSX2's
one base cycle plus 7/40 recompiler penalties. This is an explicit functional
model, not pipeline overlap or hardware-cycle accuracy. HLE imports retain
their one-cycle policy. No arbitrary RPC delay is added.

When credit is insufficient for a multiply/divide, only that instruction may
commit; the owner charges the allowed prefix and retains at most 40 outstanding
cycles. Its internal HI/LO result cannot be observed by another guest CPU
instruction or callback until the remainder elapses. Devices continue at their
actual deadlines inside this interval. Zero budget pays no remainder; a later
small budget cannot overrun its EE target or replay the instruction. Debt is
active work for idle/deadline queries, and reset clears it. This private state
does not use ABI reserved fields. Native device accesses use the call's starting
tick plus consumed cycle credit; they do not timestamp every access at call entry.

Rebuild native IOP artifacts after this cost-policy change. Old artifacts charge
one unit and are outside the new execution contract; detectable partial-credit
mismatches terminate with a rebuild diagnostic. C ABI layouts, reserved-zero
fields and container format are unchanged. See [cycle evidence and output
differences](profiling.md), and the earlier
[scheduling context](profiling.md).


### PCSX2 instruction-cycle audit

The comparison is PS2 mode at pinned PCSX2
`3c8df07e8e367caef8386fd949d6ca44bf2f7ad0`, specifically its **IOP recompiler**,
which is the engine used by the reference performance observation. It is a
source audit, not a new emulator execution or hardware timing measurement.

| Successfully executed instruction | PCSX2 recompiler cycles | Current shared ReEmotion cycles |
| --- | ---: | ---: |
| NOP, integer ALU/immediates/shifts, HI/LO moves | 1 | 1 |
| Branch/jump itself | 1 | 1 |
| Delay slot | Its own instruction cost | Its own instruction cost |
| Loads/stores, including LWL/LWR/SWL/SWR | 1 | 1 |
| Supported MFC0/MTC0/RFE | 1 | 1 |
| MULT/MULTU | 8 | 8 |
| DIV/DIVU, including zero-divisor/INT_MIN divided by minus 1 results | 41 | 41 |

`psxRecompileNextInstruction` adds a base cycle for each compiled instruction.
The only assigned instruction penalties are MULT/MULTU7 and DIV/DIVU40;
the load/store penalty constants are zero and explicitly unused. A branch's
slot is compiled through the same instruction routine, so it adds its own base
and applicable penalty, not a universal branch surcharge. Constant folding or
a zero multiplier/divisor does not remove the unconditional macro penalty.
PS2 mode converts IOP cycles to EE cycles by multiplying 8. Our EE fp8 conversion
adds the existing 8 fp8 units per EE tick, yielding 64 per IOP cycle. No additional
load-use, cache, memory-wait or MFHI/MFLO interlock penalty is found in that
recompiler cycle path. Do not insert hypothetical hardware latencies to this model.

This does **not** mean every IOP path or execution boundary matches:

- PCSX2's interpreter increments one cycle in `execI`, including MULT/DIV; it
  does not share its recompiler's penalties. ReEmotion intentionally uses the
  recompiler cost model in both engines for consistent virtual timing.
- ReEmotion currently returns a terminal guest-exception result for SYSCALL,
  BREAK and supported fault paths before debiting that instruction. PCSX2
  counts the instruction and continues through its exception/BIOS path. Normal
  successful instruction agreement does not cover this difference. PCSX2's
  ADD/ADDI/SUB overflow behavior also differs from our explicit trap path.
- Our admitted HLE imports charge 1 cycle for a whole accepted service. PCSX2
  normally executes the BIOS/kernel guest instruction sequence; there is no
  evidence that the complete service also costs 1 cycle. This remains a kernel
  time-model difference, not another opcode penalty to guess.
- PCSX2 normally settles cycles/events on compiled-block/branch boundaries and
  may return an overspent EE quota. Our bounded remainder pays short credit
  without moving past the allowed EE target. Identical opcode costs do not
  imply identical event observation or thread scheduling granularity.
- PCSX2 has an IOP `WaitLoop` fast-forward branch path. Our current IOP idle
  proof requires no runnable guest thread; it does not recognize active IOP
  spin loops. This is a potential execution-strategy difference; no performance
  contribution is established by source inspection alone.
- PCSX2 also exposes COP2/GTE and other PS1 functionality outside our admitted
  IOP profile. Unsupported ReEmotion instructions terminate and cannot be
  advertised as timing-matched execution.

Primary code locations: PCSX2 `x86/iR3000A.h:10`, `x86/iR3000Atables.cpp:829`,
`x86/iR3000A.cpp:1187,1212,1283,1525`, `R3000AInterpreter.cpp:233`, and our
`ps2/iop_cycles.h`, `stub/iop_execution.h` and owner import/exception paths.
See the pinned source links in the
reference index.


RAM/KSEG aliases are separate from devices. A restricted interrupt register
bank and SIF communication registers have explicit MMIO routes. Other hardware
requires an `IopMmio` binding; it is never treated as RAM. Custom IRX loads and
stores can reach that provider. This does not supply a complete IOMAN driver
framework, optical controller, sound processor or card protocol.

### Bounded contiguous return batches

RPC/SIF output now unions aligned destination intervals, captures at most 64 KiB
at a time and overlays actual writes in their original order. This replaces a
map node, RAM capture and DMA tag for every 16 bytes. Edge bytes retain the
captured RAM values; later overlapping writes win. Captured chunks are encoded
as real SIF0 CNT tags and remain queued until actual acceptance, before RPC_END
and command completion. No direct guest RAM publication or fabricated DMA
completion is introduced. Memory stays bounded by the existing complete input
extents plus a64KiB capture chunk. Every input extent is validated before any
chain mutation. The exhaustive batch regression includes disjoint and overlapping
outputs, source aliases, unaligned edge retention and invalid-range rejection.

## RPC subscriptions and transport

`RpcService<ID>` has an undefined primary template. Explicit specializations
describe compile-time capabilities; `RpcServiceList` activates them in the
startup registry. Bindings hold ID and monotonic generation. First active
registration wins; an inactive duplicate cannot remove it. Reset/replacement
invalidates old bindings. Recursive dispatch and mutation during calls fail.

Guest `sceSifRegisterRpc` uses the same registry. Owned requests execute the
actual callback on an IOP thread; returned bytes are captured before a later
SIF0 reply. Missing BIND services return a null server. Packet contents alone
never identify an otherwise unregistered service.

The explicit HLE startup profile activates LOADFILE `0x80000006`, heap
`0x80000003`, FileIO1000 `0x80000001`, PS2SDK FileXio `0x0b0b0b00` and restricted
CDVD/PAD/card controls. LOADFILE completes after real module entry execution.
Its method 255 returns four ASCII version bytes, as compared by the SDK:
`2540` after the validated IOPRP2540 reset, or `....` for the default HLE profile
without a selected image. It does not return the integer IRX version 0x100.
Other IDs become available through guest registration. Validated IOPRP2540
selects the extended FileIO2200+ request/completion protocol on 0x80000001;
FileIO2100 and PS2SDK FileXio remain distinct protocols. See [media](optical-media.md).

`host:`/`host0:` resolve below the existing LaunchConfig data directory.
Component-relative `openat`/no-follow checks reject traversal and symlinks.
Files, short reads/writes, seek, stat and directories report guest errors.
HostFileSystem alone does not create the root. Product IOP startup now creates
the storage root and two missing raw card images, with real guest MCMAN formatting
and file operations through SIO2; see [memory cards](memory-cards.md). No NVRAM
is synthesized. An explicit guest create/mkdir may create ordinary host files beneath that root. Missing devices
remain unavailable. Without mounted media CDVD reports no disc; with media it
uses the bounded read/search profile in the [ISO contract](optical-media.md).
RTC supplies host-derived JST BCD through the shared RPC/CDVD24/51 implementation.
Standalone IOP devices have no card until bound; product cards are present only
after image checks/locking succeed. PAD attachment still requires an input source.

### SDK restart and startup services

IOP reset consumes the old SIFINIT/CMDINIT acknowledgment before publishing new
readiness. An accepted reset must not reassert flags that the submitting SDK is
still clearing. RPC/CMD reinitialization supports CHANGE_SADDR and retains owned
packets until the next owner poll. Queued replies shorten the next EE event
boundary, including when guest code subsequently polls only RAM.

`sceSifGetOtherData` copies actual IOP RAM through queued SIF0 writes and returns
an OTHERDATA completion, preserving request identities. Its DMA source is masked
to exposed IOP RAM; a transfer crossing that RAM end is rejected. Unaligned EE
destinations preserve neighboring bytes. This does not expose arbitrary IOP MMIO
or manufacture BIOS module lists or SBV patch locations.

Allocated IRX sections accept ELF merge/string and MIPS GP-relative annotations.
An empty IRX filename can obtain its identity from the initialized IopModuleID.
Loadcore publishes records for actual installed modules and registered guest
libraries in HLE-owned RAM. Library queries return the export array, and calls
observe its current guest function entries. Boot-mode queries report no records
for this startup profile. Thread status queries encode the SDK record from the
actual thread. Checked sysclib string/comparison operations and O32 integer/string
`stdio` formatting support module startup; IOP console text goes to the logger,
without changing the EE serial stream.

The restricted SIO2 profile executes PIO and normal DMA11/12 transactions for
absent peripherals, retaining padding and actual IRQ17/subinterrupt 44/45.
It does not attach a controller/card or implement wider serial modes. Ordinary
attributes 0 IOP-to-EE sifman DMA captures owned bytes and completes IDs only on
actual SIF0 acceptance. SSBUS and DMA priority/enable retain actual values. SPU2
control includes real PIO sound-RAM writes, checked transfer cursors and pending
key commands on the EE/IOP owner. Normal DMA4/7 transfers copied
prefixes with real data and guest completion handlers 36/40; sample rendering,
sound-address IRQ and automatic DMA remain unsupported. See [ownership and
DMA limits](multimedia.md).
Six ungated timers support bounded allocation, compare/overflow, dividers and
system/pixel/HLINE clocks. The default HLINE profile is NTSC; direct PAL clock
changes are supported, with automatic EE video-mode propagation still pending.

The execution owner dispatches registered timer IRQ and VBlank callbacks using
one private retained frame/stack, never a new host thread or recursive CPU call.
Callbacks run actual current guest bytes/native candidates under admitted
quotas; interrupted thread state stays separate. The EE SIF peer publishes
VBlank start from virtual frame progress; the direct API also admits end events.
No full interrupt vector, raster blank interval or peripheral IRQ model is
claimed. Unsupported blocking imports inside callbacks fail before effects.
This functional profile retains VBlank/IRQ registrations until explicit release;
their return values do not implicitly unregister them, following the selected Play!
callback path rather than claiming hardware return-policy accuracy.
Reset drops retained frames and stale queued generations before RAM teardown.

IOP clock conversion and Alarm35–38 are implemented for reached peripheral
timeouts. Up to 64 generation-bound alarms use owner deadlines and the same
quota-bounded callback frame. Return0 ends one; a positive tick count rearms it.
Cancel matches callback/argument and revokes queued/self-rearm work. Reset drops
alarms, and active alarms retain module ownership. This is functional scheduling,
not physical Timer0 interrupt timing. See [multimedia/peripherals](multimedia.md).

IOMAN calls actual init/deinit and open/close/read/write/lseek operations. It owns
at most 64 descriptors and SDK16-byte file records, checks buffers and restores
caller GP after guest driver return. A failed open releases its provisional
record, a failed close retains the descriptor, and live files prevent driver
removal. Built-in host/ISO operations share the existing filesystem and reset
lifetime. Wider IOMAN/IOMANX operations remain unsupported. `PT_LOAD.p_memsz`
reserves unsectioned zero-initialized BSS, including retail IRX files whose
section table has stripped its size.

Only explicit HLE fallback subscriptions yield to the first actual guest
provider. Replacing one allocates a fresh generation and invalidates its old
bindings; it does not revive after the guest unregisters. Ordinary subscriptions
retain first-active-wins. This prevents default absent-device PAD/card handlers
from masking loaded guest modules.

CDVD initialization is independent of inserted media; ordinary IOP reads/seek
have owned pending commands and owner-delivered callbacks, while streaming
retains bounded checked rings. See [optical media](optical-media.md). Security
and KELF registration retain actual guest addresses; card authentication and
DEV9 probing report unavailable devices. Other unsupported accesses fail
explicitly.

Power-button RPC `0x09090900` is an explicitly activated HLE capability. Method2
records automatic-shutdown mode and returns its protocol acknowledgment. It
does not synthesize button events or claim a failed guest IRX became resident.
Host shutdown and guest poweroff method 1 are not implemented.

With an explicitly selected existing `host:` root and guest executable argument,
the original SDL Hello reaches `gsKit_init_screen` using native EE execution.
With an explicitly bound GS port it now reaches restricted SDL Hello presentation; without that binding the GS CSR access remains unsupported. See [GS](gs-vulkan.md). This remains restricted startup/presentation evidence, not complete IOP hardware or native coverage
of all embedded IRX; modules without packaged native candidates execute raw.
No launch argument or filesystem root is synthesized to bypass guest polling.

## Offline representation and packaging

The offline module owns raw IRX, initialization regions and instruction words.
The original mnemonic IDs remain; other words use raw records checked by the
execution core. Offline serialization is a test/inspection format, not an EE
PS2 IR wire 3.0/3.1 extension.

```sh
build/reemotion-aot lower build/serial.ps2ir --iop-irx build/server.irx \
  --iop-irx build/driver.irx --emit objects --opt O3 --output build/ee-iop.objects
build/reemotion-aot link build/ee-iop.objects --output build/ee-iop.host.elf
```

Repeated `--iop-irx` adds modules to one offline compilation request. Partitioned
object emission keeps EE, each IRX and VU domains in separate bounded groups.
PackageMetadataPass retains raw IRX and native symbol names; the custom linker
resolves native ranges. Current container 3.29 retains IOP image layout 2 and
rejects other container revisions. No serialized PS2 IR or process pointer is packaged.
The [container contract](host-elf.md#iop-directory) owns encoding. The package
must outlive all borrowed native entries and executing frames.

ISO EE analysis and mounting `--iso` at Runtime do not add native IOP entries.
Pass every selected disc IRX explicitly through repeated `--iop-irx` options.
The resulting catalogue supplies code candidates; guest LOADFILE still reads
the actual disc bytes, relocates them, starts the entry and lets guest threads
register their services. HLE kernel imports and selected RPC providers coexist
with those native guest callbacks. Auto retains checked interpreter fallback;
interpreter bypasses every native candidate.

### Export records embedded in executable sections

IRX export records are validated data even when placed inside `.text`.
`sync_loadcore` replaces their initial magic word with a live library-chain
link; guest hooks can update their version and function pointers. Comparing
these records with their installation snapshot previously disabled native code
after ordinary registration. A controlled twelve-module/PADMAN observation
identified this exact rejection, not missing module discovery.

Runtime now subtracts only parsed export-record extents (header, bounded target
array and terminator) from its executable source comparison. All remaining
executable bytes retain byte validation before native execution. Dispatch reads
live export targets;
names/version checks remain checked guest-memory operations. Neither initial
owner fetch nor newly generated native dispatch admits record addresses as
instructions. Rebuild packages to exclude these data cases from native dispatch;
the container and C ABI do not change. Actual code modification still falls
back, and restoring its original bytes permits native execution again.

The existing runner compiles an additional library fixture into a package,
without a new executable or test entry. It checks native continuation after
registration/version changes, live target replacement, literal add/sub results,
code invalidation/restoration and rejection of a target inside metadata. The
commercial-ISO subsystem check now requires zero interpreted IOP instructions
when all twelve matching native candidates are supplied; interpreter must retire
the same instruction count with zero native execution. HLE gates are separate
owner services, not interpreted guest instructions. This is bounded subsystem
coverage, not a guarantee for arbitrary future IOP code or a full game run.

Auto diagnostic logs report the first rejection per module/reason:
`no-matching-native`, `executable-bytes-changed` (first changed offset), or
`native-dispatch-miss`. Forced interpreter is intentional and does not emit
these warnings. Diagnostics do not change engine selection or disable guards.

### Single-instruction admission

When the issued native credit is exactly one cycle, Runtime validates
only the complete original four-byte word at the current physical PC, provided
it lies wholly inside a retained executable range. Each instruction costs at
least one cycle; neither a branch nor its pending
slot can execute a second word in that invocation. The next invocation checks
the next actual PC again. This is not a cached identity: a retained borrowed
RAM span can change or restore the next word between calls.

Larger credits, including a partial multiply/divide's full issued credit,
retain the complete executable-range comparison, and potential
source/MMIO stores still return to the owner before another constant
instruction executes. Export
records remain data, and native candidate admission still compares the complete
original IRX. No executable interval, instruction cost, callback or active
execution is skipped. The existing library fixture tests literal JR/ADDU words,
a changed SUBU delay slot, one native branch plus interpreted slot, restoration
to two native words, equal interpreter retirement and the literal results 2/12.

### Quiescent owner intervals

`try_advance_idle` exposes the checked accounting prefix to the same owner,
returning false without moving time if a proof is missing or an edge is reached.
The SIF peer may use it before general processing only with empty input/output
and module-completion queues, no reset, unchanged start/end VBlank counts and
valid drive state. Pad sampling precedes this check. Ordinary advancement still
handles all refused operations, budgets, due events and newly accepted work.


Startup profiling identified millions of one-tick polls with no runnable IOP
thread. After successful ordinary advancement, Runtime may retain a quiescent
interval only when no thread/request/callback is runnable and no eligible IRQ
or alarm is pending. It records the next real work deadline and, independently,
the earliest counter edge even for masked counters. `advance_time` may account
for idle ticks strictly before that boundary; the ordinary path handles the
boundary itself. Counters are materialized before guest observation/work, and
the existing per-call budget cap still applies. Repeated-time calls do not
invent execution or completion. Ordinary `advance` remains the reference path.

Load/start/stop/unload, RPC admission, VBlank notification, borrowed memory,
HSYNC changes, SIF DMA completion and reset invalidate the interval. EE CDVD
services mutate the shared drive outside IopRuntime; every cached query/advance
also checks its deadline/busy state. Pending/new drive work cannot disappear
behind a cached idle decision. There is no separate IOP thread, new timer,
guest-cycle model, batching of active instructions or skipped VBlank wait.

The default tests compare real guest `GetSystemTime` after cached and reference
idle advancement, test new module work/reset and shared EE drive read/seek edges,
and retain automatic VBlank and kernel Alarm/timer/DMA coverage. The original
mounted-ISO PADMAN test retains literal press/release values and equal guest
instruction counts. See [profiling](profiling.md) for measured evidence.

### Delay minimum within one owner iteration

A trial reused the ready-selection scan's future delay minimum within the
same iteration, before guest/import effects, while querying other deadlines
live. Corrected20ms window observations did not establish a repeatable startup
benefit, so that implementation was removed and the original deadline scans
restored. The independent scheduling regression below remains. See profiling.md
for both measurement rounds; do not restore the trial on the basis of its
earlier100ms measurements alone.

The existing kernel IRX has an explicit `deadline-probe` argument. A higher
priority child delays 10 microseconds while its parent executes a busy loop;
the child must wake and publish literal 0xddd10001 before the parent completes.
The existing IOP test compares single-word and 10,000-word budgets in auto and
interpreter, requires equal retirement, positive loop work and actual native
kernel execution without fallback in auto. The normal SDK fixture remains a
separate mode. The preparation stage supplies a matching kernel native package
using the existing compiler and test entry; no new executable or runner is added.

Do not infer quota-independent timing for the whole combined SDK fixture from
this isolated result. An earlier probe appended the delay test to all SDK DMA,
timer and driver work: auto with a 10,000-word budget retired 4,275 instructions,
while auto with one-word budgets and both interpreter cases retired 4,279.
Restoring the original full `next_deadline()` query reproduces the same
difference. The cause is unproved; it is not acceptance of the new deadline
reuse or a reason to change expected values. The complete reproducer source,
test snippet and observations remain in ignored `startup-performance` as
`deadlines-combined-sdk-*` and `deadlines-baseline-sdk.log`. Investigate that
broader native/device timing interaction before claiming whole-SDK budget
equivalence.

## Validation and limits

The unique runner builds `tests/homebrew/homebrew-iop` with PS2DEV. Its EE
application uses SDK startup, LOADFILE, custom RPC and FileIO, prints actual
and independent expected values, then KExit. Native-first/auto/interpreter
compare outputs; a package without IOP native code runs the same module raw.
Tests also cover relocation atomicity, duplicate registrations, stale bindings,
load delay, modified code, stop/unload and confined host files.

The existing mounted-ISO startup test accepts `REEMOTION_TEST_GAME_IOP_AOT`
with a package containing the twelve original modules. It retains that package
through execution, checks twelve native entries, requires actual native IOP
retirement in auto and zero native retirement in interpreter, and verifies
the same literal init/context results. The observed auto subsystem counts are
1528 native and 53841 interpreted instructions; interpreter retires 55369 with
zero native instructions. This is mixed execution, not full native coverage.
The [game observation](pending/game-startup.md#opt-in-bounded-game-probe)
records the separate actual-game path, its passed SPU DMA boundary and the next
CDVD readiness protocol gap.

Both targets retain LLVM/object structural checks; product execution remains
x86_64. Broader imports, broader guest IOMAN/IOMANX operations, full IOP devices, hardware
timing and graphics remain incomplete. Restricted original SDL presentation is
validated by the separate [GS regression](gs-vulkan.md); it does not establish
arbitrary IOP hardware or graphics compatibility. See
[remaining work](pending/iop-execution.md).

## Offline compilation partitions

Each IRX has an independent ThinLTO compilation domain and keeps its existing
public native wrapper. Up to sixteen related bounded functions share one summary
unit; different IRX domains are never combined into the same unit. Large module CFGs are divided into bounded private
regions with retained-frame tail transfers. IOP32 state, relocation bases,
load/branch delays, import gates and budget/status contracts are unchanged.
Private region declarations and their transfers use LLVM `preserve_nonecc`;
the public C wrapper makes a non-tail call and owns the captured frame until
all private transfers return. Memory/device callbacks keep the C convention.
The private signature passes CPU, Machine and retained frame pointers directly,
followed by the entry key; transfers forward those same pointers. The public
native entry remains Machine/CPU with its existing C ABI. No alias promise is
added to these caller-owned objects.
This removes the ordinary C callee-save requirement between private regions,
without asserting fixed host registers or changing per-instruction semantics.
A committed MMIO or potentially executable-source store returns to the owner
before another constant word executes. Proven RAM stores outside this module's
complete source envelope continue within native code. No compiler partition adds a worker,
merges processor state or changes cooperative scheduling. EE, IOP and VU objects
are laid out by the same self linker into the unchanged container protocol.

## Continuous native CFG and compile-time cycle costs

Native entry validates the Machine/CPU binding and load/branch invariants once.
Straight-line instructions and known branch/delay-slot destinations link directly;
the PC switch admits an external entry or an unresolved indirect destination.
Forward destinations are predeclared, but each PC entry is then placed beside
its execution blocks. Otherwise region partitioning can outline an internal
transfer between every entry and its own instruction body. This layout rule
does not remove any quota or owner boundary.
This applies to ordinary lowering, including `--opt none`. Existing private
region partitioning is retained; AOT does not return to the owner after each
ordinary instruction. Successful RAM callbacks must preserve the binding and
CPU state; they still perform the existing memory checks and device effects.
No LLVM `noalias`/`readonly` promise or public layout change is introduced.

Lowering emits `reemotion_marker_iop_quota_v1` with original PC, instruction
word and cycle-policy metadata. Mandatory LLVM `IopQuotaPass`, before region
partitioning/optimization in both serial and ThinLTO pipelines, computes literal
costs: ordinary 1, MULT/MULTU8, DIV/DIVU41 IOP cycles. It replaces markers with
the private semantic body and explicit constant cost; the final package Pass
rejects leftover markers. Normal native instructions do not call the run-time
cycle decoder. Whole-word/SPECIAL relocations that can change the cost family
retain checked dynamic execution and return to the owner after that instruction.

Quota checks remain exact instruction-prefix checks, including remaining credit
and retirement overflow. Insufficient credit has no current-instruction effects;
load delays and captured branch targets survive a quota return. This is not
PCSX2's signed whole-block overshoot/balance-carry policy. The cycle constants
follow pinned PCSX2 recompiler policy, not measured R3000 or BIOS cycle accuracy.
MMIO loads/stores, HLE imports, exceptions and potential source writes remain
owner boundaries; ordinary RAM loads/stores continue. A failed callback does not
commit or replay the current instruction. See [profiling](profiling.md)
for controlled homebrew measurements and the remaining performance gap.


## IOP owner queues and kernel time

Quota exhaustion is not a reason to rescan all guest threads. Runtime now keeps
three non-owning intrusive lists on stable thread-map nodes: ready threads ordered
by priority/ready-order, delayed threads ordered by deadline/ID, and CDVD waiters
ordered by ID. Ordinary execution takes the ready head directly. A same-priority
wake joins behind existing peers, while a higher-priority wake becomes the next
selection; callbacks still use their separate retained frame and take precedence.
This preserves the former selection behavior rather than adding a time slice.

All start/wake/block/priority/finish/delete/unload paths maintain membership through
one owner-only state transition. A thread has at most one membership; reset clears
all heads before freeing records. Delayed wakeups inspect only the earliest due
records. Multiple records due at the same owner observation retain the previous
ID-order ready admission. CDVD completion visits only actual CDVD waiters. An idle
owner and next-deadline query use the earliest delayed entry rather than scanning
all threads. Timer, drive, DMA, interrupt, alarm, budget and VBlank processing
remain in their existing order. RPC-server admission remains ordinary owner work.

Each Thread adds two links and a membership flag; queue transitions allocate no
nodes. A temporary pointer vector exists only when delays actually expire; its
population is bounded by live guest threads/allocated stacks, not elapsed guest
time. Ready selection does not poll every dormant/waiting record, and no new
host worker, lock, timer or Runtime ABI is introduced.

**Host optimization and guest kernel time are distinct.** Unmeasured import paths
retain one-cycle admission; selected paths now use the
[BIOS functional charge profile](profiling.md),
paid through owner CPU debt. Guest instructions charge the shared
functional cycle policy above, separately from retirement. Removing host list
scans does not remove or add those
charges. This functional HLE model does not reproduce the BIOS's complete internal
scheduler/context-switch instruction costs. A more accurate kernel cost model
needs independent evidence and explicit quota/event-boundary behavior; do not
invent a cycle constant, charge host list traversal length, or charge HLE again
when actual guest provider code is executed. The queue rewrite alone makes no
BIOS timing-accuracy claim.

Local Play!16e9087 uses LinkThread/UnlinkThread and a current-thread ID, checks
m_rescheduleNeeded after HLE handling, and GetNextReadyThread walks the priority
chain until the first eligible activation. Its DelayThread remains linked with an
activation deadline; VBlank wake still scans thread records. Our separate delay
queue preserves our existing boundary/order semantics rather than copying its
activation equality test or asserting identical BIOS timing. See
reference sources (`Play!/Source/iop/IopBios.cpp`) and
CPU quota dispatch (`Play!/Source/iop/Iop_SubSystem.cpp`).

The focused existing Debug --jobs 8 IOP route passes 48 cases/57566 assertions,
including native/interpreter deadline and ownership regressions. Two new cases
cover FIFO without ID reselection, repeated tiny observations, high-priority wake,
priority relink, blocking, due-delay ordering, stale-node removal and CDVD drain.
Cortex-A55 compilation passes; no RK3566 run is claimed. There is no host-thread
synchronization change, so repeated TSAN was not run under the user's preference.
See [profiling](profiling.md) for source-tied evidence.
