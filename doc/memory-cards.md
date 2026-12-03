# File-backed PS2 memory cards

Product IOP startup opens two independent images directly in the configured
`--data-dir`: `Mcd001.ps2` and `Mcd002.ps2`. It creates the directory and missing
images, preserving existing files. No extra `memcards/` directory is inferred.
Like PCSX2's raw 8 MiB files, each image has 16384 pages of 512 data bytes plus 16
spare bytes:8650752 bytes total. New cards contain erased0xff bytes and are
**unformatted**. Formatting and the card filesystem belong to guest MCMAN;
Runtime does not invent directories, superblocks, successful saves or card RPCs.

Files are opened read/write without truncation, checked for regular-file type
and exact size, and held with a nonblocking exclusive `flock`. A final symlink,
invalid size, conflicting owner or I/O error fails explicitly. Do not run two
instances against the same card directory. Missing images use exclusive create;
failed initialization removes only the file just created. Constant-size scratch
buffers and positional file I/O avoid caching either complete image in RAM.
NAND writes clear bits using old & new; command 82 erases 16 complete raw pages.
Command81 syncs accepted writes. Reset clears protocol cursors/termination state
while retaining files and contents. It is not an eject/reformat operation.

The EE/IOP owner handles card transactions through the existing SIO2 PIO and
DMA11/12 paths. Supported PS2 commands are11/12/21/22/23/26/27/28/42/43/81/82/
bf/f3/f7. Page addresses, data checksums and ranges are checked before effects;
response sizes, termination bytes, data/checksum and cursor progression come
from real operations. Legacy PS1 probes return nonresponse; PS1 card images and
MagicGate cryptographic commands remain unsupported. `secrman/6` supplies the
explicit virtual-card HLE policy for attached connectors 2/3, slot 0, as Play!'s
AuthCard provider does. It does not authenticate dongles, KELF or physical cards.
The default absent-card RPC provider is still only a fallback; original guest
MCSERV registers and processes actual game requests.

For a SIO2 DMA batch, a copy of protocol state validates every command without
file writes, then commands commit once in original order. Readbacks are produced
from the committed stream. A real host I/O failure is terminal with earlier
effects retained; it must never trigger replay. No independent IOP worker or
new host thread is introduced. File descriptors remain owner-confined; shared
backing ownership only makes validation copies safe, not cross-thread APIs.

References inspected: pinned PCSX2 `3c8df07` MemoryCardFile/MemoryCardProtocol for
raw geometry, NAND/erase and wire replies; pinned Play! `16e9087` SIO2/Secrman for
HLE behavior. Play!'s SIO2 card handlers contain placeholders and are not an
oracle for persistence. No GPL implementation is incorporated. The installed
PS2SDK (`$PS2SDK`) supplies headers, IRX modules, and libraries; it lacks the full
implementation source tree. Its `secrman.h`, `libmc-common.h` and `libmc.h` define
the imports and data layouts. Supplementary inspected upstream
[MCMAN SIO2 source](https://github.com/ps2dev/ps2sdk/blob/master/iop/memorycard/mcman/src/mcsio2.c)
confirms the connector 2/3 convention and probe sequence.

Validation extends existing IOP tests. Synthetic tests cover both images,
reopen persistence, NAND bit-clearing, erase, checksum rejection, symlinks,
invalid-size preservation, exclusive ownership, SIO2 PIO and rejection of an
invalid later DMA command before any file write. AuthCard connector/slot/dongle
tests retain literal results. Original game SIO2MAN/MCMAN/MCSERV execute through
the interpreter in an opt-in case selected by existing
`REEMOTION_TEST_GAME_MODULES`. That test formats a temporary raw card, checks its
guest-generated superblock, creates/writes/closes a file, destroys Runtime,
reopens the image in a fresh Runtime, then compares actual guest read/DMA data
with literal `ReEmotion!\n`. It uses the local libmc descriptor/alignment ABI;
it does not substitute host file writes for guest effects.

The final focused Debug run passes 11 cases/1512 assertions including that real
guest round trip. The game trace independently reaches AuthCard, card-spec and
raw page reads and recognizes the unformatted card. A bounded run reaches title
and story interaction; it is not whole-game save compatibility or proof that
the interactive user has formatted/saved. Evidence is ignored under
`build/analysis/ipu-card/`. AArch64 compilation is separate from RK3566 execution;
no new board, sustained performance, power-loss atomicity or MagicGate claim.

The unique Debug runner (`--jobs 8 --suite unit -k SdlPreparationTests`) passes
all four selected runner tests, including 54 IOP cases/57890 assertions and 67
device/offline cases/75431 assertions plus SDL startup/absent-peer checks.
Three IPU cases separately pass 218 assertions. Ten changed Runtime units compile
for Cortex-A55; no RK3566 board run is claimed. No host communication or
cross-thread lifetime behavior changed, so isolated TSAN is not repeated.
An old test still expected PCM ADMA mode 1 to reject despite the earlier audio
implementation; it now checks accepted mode 1 and rejection/preservation for
invalid mode 2. This changes the stale test expectation, not the sound engine.
