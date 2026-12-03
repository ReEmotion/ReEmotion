# Read-only ISO media

`support::IsoImage` wraps the vendored BSD Play! ISO9660 utility. Runtime and the
offline BOOT2/MWo3 importer use this same parser. There is no libcdio/libiso9660
dependency and no requirement to build or install the Play! emulator. Source
revisions, original hashes, local adaptations and retained license notices are
in [the subset manifest](../third_party/play_iso9660/README.md).

## Mount and ownership

`SerialOptions::iso_path` selects an optional read-only image for product IOP
services. `LaunchConfig` resolves it once with the other host paths. Opening or
initial parsing errors fail startup; a missing image is never created. Later
file/sector errors report failure through the normal checked interfaces. `--iso` mounts
media alongside an already compiled host package:

```sh
build/reemotion-run game.host.elf --iso ./game.iso --window \
  --cop1 enabled --cop2 enabled --engine auto
```

This option does not compile an ISO, boot a BIOS or choose guest arguments.
`--iop disabled` and external SIF peers cannot silently consume this binding.
An empty binding retains the existing explicit no-disc behavior. Persistent
host data, NVRAM and card paths continue to use the existing data root.

One execution owner owns the media, FileIO descriptors, CDVD state and IOP/SIF
work. Shared ownership supplies lifetime only, without new locks, workers or
guest-state access from the renderer. EE RPC and IOP cdvdman imports share a
`CdvdDrive`; reset clears initialization/error state while retaining the image.
File handles close during reset/disconnect. Accepted outgoing SIF data owns its
bytes and does not borrow an image buffer or guest CPU.

## Files and sectors

The initial profile accepts regular, 2048-byte-sector ISO9660 primary volumes
with a primary descriptor in the bounded sector 16..255 search. It uses the ISO primary names, not
Joliet/Rock Ridge aliases. It validates physical/declared volume bounds, endian
copies, path records and directory records. Extended attributes, interleaving,
multi-extent files and other volume sequences reject explicitly. This is not a
BIN/CUE, raw 2352, CHD, UDF or physical-drive backend. The mounted profile presents
a single-layer PS2 DVD; it does not infer a second layer from an ISO's length.

File lookup accepts `cdrom0:`/`cdrom:`, slash/backslash separators and ASCII
case folding. Explicit versions match exactly; a versionless file may select
`;1`. Dot components, traversal, embedded NUL and extra device separators reject.
Prefix matches are not file matches. `find` returns the real LSN, byte size and
entry name. `list` skips ISO dot/parent records and handles sector padding.

FileIO, FileXio, heap file loading and LOADFILE share the existing descriptor
interface for read-only `cdrom0:` opens, reads, seeks, stat and close. Writes and
mutations return read-only errors. EOF and failed reads preserve descriptor
position correctly. ISO directory descriptors (`dopen`/`dread`) remain unsupported;
the support-library enumeration API is available to the offline importer.
Host filesystem confinement and errors remain independent of mounted media.

The default FileIO1000 profile remains unchanged. A validated IOPRP2540 reset
selects the extended FileIO2200+ wire protocol and reports its actual `2540`
generation. Initialization registers two checked EE completion buffers. Open,
close, read, write, seek/seek64 and supported path/metadata operations use the
12-byte request header and a separate completion record. Reads retain the
existing 1 MiB descriptor-read limit; unsupported operations reject explicitly.
No protocol is selected merely from a game's filename.

Actual file work precedes queued data/result publication. RPC_END acknowledges
the request; a subsequent SIF command 0x80000011 invokes the SDK's real EE
handler, which copies results/metadata and signals its guest semaphore. The
host never writes the final result pointer or signals that semaphore directly.
Reset revokes registered buffers and pending notifications. This functional
completion ordering does not emulate Play!'s additional delayed-read policy.

Each data read is at most 1 MiB. Metadata work has a read budget, at most 4096 path
records, at most 65536 directory records and at most 16 MiB per directory/path table.
The offline importer additionally retains its aggregate 16 MiB directory,
4096-directory,65536-entry,256-image and source-byte limits. Only startup image 0
initializes memory; finding an MWo3 file still does not prove a code root.

## CDVD functional profile

EE services support initialization, disc type/error/status, readiness, media
mode selection, single-layer information, the three known search record layouts,
2048-byte sector reads to EE RAM and reads to IOP RAM. File-search results include
LSN, size and primary filename; timestamp fields currently remain zero.

EE reads capture bounded media bytes on the execution owner and queue the data
and result through the existing SIF0 completion path. Queuing is not publication
to EE RAM. SIF completion/callback ordering uses the existing transport; failure
does not replay a completed prefix. Destination ranges, counts and data patterns
are checked before effects. Failed sector reads do not write the destination.

NDiskReady (0x80000595/method14) has no mode argument and observes the actual
initialized/mounted/idle drive, returning 2 or 6. It cannot complete a pending
command. Ordinary EE read requests may span more than one 1 MiB image read,
bounded by the complete checked EE/IOP destination, source extent and existing
encoded SIF0 batch capacity (currently less than 16 MiB payload). Capture
all chunks before publication. The 24-byte SDK EE-read descriptor permits no
scalar receive buffer: queue the aligned body, a 144-byte record of 64-byte
cache-line edges and optional byte progress before RPC_END. The real SDK end
callback copies those edges. These reads do not load the entire disc.

IOP cdvdman imports support initialization, readiness/type/error/status, search,
seek/standby/stop, media mode and bounded 2048-byte reads. Ordinary IOP read/seek
accept one owned pending command. Read acceptance captures media bytes; virtual
completion writes IOP RAM once, releases CdSync waiters and queues the current
registered CdCallback with reason 1/read or 4/seek. Busy commands reject another
read/seek without replacing accepted work. Polling CdSync returns busy; blocking
CdSync yields its guest thread without blocking the host owner. Reset discards
pending bytes, waiters and callbacks before backing teardown.

The current functional profile is `cdvd-dvd4x-v1`. All deadlines are absolute
36.864 MHz IOP ticks; converting to EE cost uses the existing clock bridge.
Ordinary reads reserve one completion at seek plus sector/DMA cost. Their
already bounded captured bytes remain private until completion; reads to IOP
RAM now also wait before writing. This is HLE service completion, not a physical
CDVD register/DMA implementation with per-sector ordinary-read visibility.

The optical model follows the event separation in PCSX2 revision
`3c8df07e8e367caef8386fd949d6ca44bf2f7ad0`:

- DVD4x sector readiness: `ceil(36864000 / (675 * 4)) = 13654` ticks;
- CDVD DMA: `512 * 12 = 6144` ticks per 2048-byte sector;
- noncontiguous functional seek: `36864000 * 30 / 1000 = 1105920` ticks;
- optical read-ahead: at most 16 ready sectors,32 KiB total fixed staging.

Ready sectors and IOP-ring DMA are separate events and can overlap. DMA never
publishes data before its deadline. A full IOP ring stops DMA, then read-ahead
stops at 16 ready sectors. There is no periodic retry event while blocked. Freed
space starts new DMA at the current event time, without accumulated past credit.
Immutable ISO bytes may be host-prefetched into the same fixed staging, but
that does not make them guest-visible early. No new host thread, queue or lock
is introduced. Source inspection is a behavioral reference, not GPL code
extraction or PS2 timing evidence. The profile does not reproduce PCSX2's full
CAV/rotation,333ms spinup,100ms long seeks or optional fastCDVD speedhack.

## Functional streaming and HLE service cycles

The shared drive binds a checked IOP-RAM ring of at most 512 sectors/1 MiB with
an integral bank partition. This guest allocation is separate from the optical
16-sector cache. CDVDSTM marks banks readable only after all their DMA sectors
arrive; an already readable bank can be consumed partially. A final partial
end-of-disc prefix remains available with the existing functional EOF/error
policy. IOP imports 56–61/67/68/77 cover init/read/seek/start/stat/stop/pause/resume.
STMNBLK consumes currently readable bytes. STMBLK retains a continuation on its
stable guest-thread record and yields until actual events supply data; it never
refills synchronously or blocks the host owner. Pause retains the remaining DMA
cycles, and read-ahead may fill its bounded cache. Stop/reset revoke pending
work through generations; reset also drops the borrowed ring.

EE service0x80000595/method9 uses the same drive. Stream reads capture only a
currently readable prefix and complete through SIF0 after their modeled service
cycles; destination RAM is not written on acceptance. Results encode accepted
sectors in low 16 and error in high 16. Empty active reads return count 0/error 0; this is distinct
from the explicit end-of-disc error 0x30. The original handler's0x111 branch
applies when the EE stream is not active, not every empty read. The SDK's
blocking wrapper may repeat these nonblocking RPCs. SIF suspension retains owned replies without replay.

The HLE startup/seek admission policy currently primes the configured IOP ring
through actual sector/DMA events before returning success. This is an explicit
functional bootstrap policy, not a claim that the original IOP Start handler
waits for the entire ring. It does not enlarge the 16-sector hardware cache or
invent data. Priming remains interruptible by stop/reset and has no host sleep.
Original-kernel scheduling and exact startup admission remain follow-up work.

Service estimates come from executing the original reset-image CDVDFSV2.5
instruction paths with the project's R3000A executor. The controlled image SHA256
is `bba46bc27c14472e8e0b06397f5b909c6e32c92d17022dfc4ff0a767b5e272d4`.
Imported implementations use the existing one-tick HLE admission floor; their
full kernel bodies and scheduling waits are excluded. The outer RPC wrapper is
included. At one IOP tick per instruction, consistent with PCSX2's interpreter:

| Controlled path | Retired software instructions | Ticks including HLE import gates |
| --- | ---: | ---: |
| Start, no outstanding device wait |270|281|
| Eight sectors, ready bank, immediate SIF completion |206|213|
| Empty bank |186|191|
| Eight sectors crossing a bank |320|333|

SIF0 uses PCSX2's word-count estimate: one tick/word, halved above 1000 words.
The original polling loop overlaps 13 ticks before its first status observation
and observes every 5 ticks thereafter. For each transfer chunk the model adds
`ceil(max(SIF_ticks - 13, 0) / 5) * 5` to the software floor. Finishing a bank
adds 47 ticks; continuing in another adds 73. Controlled literal totals are713
for one sector,2248 for eight (about 61us),4345 for sixteen and 2358 for eight
crossing a bank at sector 14. DMA polling and DMA latency are not added twice.
There is no fixed 16.666ms RPC delay or wall-clock sleep. These are functional
HLE estimates, not complete firmware execution or hardware cycle accuracy.

The original retail handlers and the PS2SDK implementation establish bank
publication and partial/empty reads. Reference sources:
[PCSX2 CDVD](https://github.com/PCSX2/pcsx2/blob/3c8df07e8e367caef8386fd949d6ca44bf2f7ad0/pcsx2/CDVD/CDVD.cpp),
[PCSX2 SIF0](https://github.com/PCSX2/pcsx2/blob/3c8df07e8e367caef8386fd949d6ca44bf2f7ad0/pcsx2/Sif0.cpp),
[PCSX2 IOP interpreter](https://github.com/PCSX2/pcsx2/blob/3c8df07e8e367caef8386fd949d6ca44bf2f7ad0/pcsx2/R3000AInterpreter.cpp),
[PS2SDK CDVDSTM](https://github.com/ps2dev/ps2sdk/blob/master/iop/cdvd/cdvdstm/src/cdvdstm.c).
PS2SDK source hashes and the original IRX/disassembly/counting inputs are retained
under ignored `build/analysis/cdvd-events`; proprietary bytes are not vendored.

The unique Debug `--jobs 8` selected IOP runner passes. Focused CDVD/stream
checks pass 17 cases/10416 assertions, including profiling reset accounting and
paused-startup wake/deadline behavior. Five Cortex-A55 C++ compilation checks
pass; they are not RK3566 execution. No host synchronization/lifetime changes
were made, so the user-selected conditional TSAN route is not repeated.

Existing ISO tests cover exact deadlines, complete sector bytes across cache and
ring wraps, bank publication, pause/resume, full-buffer backpressure, EOF,
accepted I/O failure, blocking IOP continuations, delayed EE/SIF publication,
reset/disconnect and shared-drive idle-certificate invalidation. Readiness or
stream events do not invent ordinary CdCallback completions. The existing real
cdvd IRX checks both engines. Only real device deadlines constrain idle advance;
a full/paused ring with no runnable work does not create a timer heartbeat.

TOC, tray mechanics, raw sector patterns, chained reads,
CDVD hardware/DMA registers and wider cdvdman callback reasons remain unsupported.
The [controlled IOPRP reset profile](iop-offline.md) reads the named image
and distinguishes HLE system providers from actually executed guest components;
it does not boot the original kernel. Unknown service methods remain capability errors,
not invented successful transfers.

## Acceptance

The existing IOP doctest target covers an independently encoded ISO with exact
versions, a nested directory, sector padding, unaligned queued destinations,
EOF/seek/read-only behavior, malformed metadata and invalid LSNs. A real IRX in
the grouped IOP fixture calls cdvdman against those bytes under auto selection
and forced interpretation; no native catalogue is supplied to that focused case.
The existing grouped IOP regression retains its separate real native coverage.

Manual local-media acceptance uses the same test target and explicit environment
bindings to read a selected ISO, compare literal BOOT2 metadata and export the
entire boot executable through FileIO. Compare that output with an independent
extraction. This readback is not evidence that the game reaches main or a frame.
Use the existing Debug `tests/run_tests.py --jobs 8` entry; no new executable,
Python runner, CTest registration or test concurrency is introduced.
