# EE-owned multimedia devices

> [Game pause/resume](runtime-pausing.md) coordinates owner parking without changing device time or clearing accepted work: EE/IOP/SPU2 stop at the Runtime handoff, VIF1/VU1 acknowledges its preserved slice boundary, SDL stays active, accepted GS work drains, and queued audio is retained for resume.

## Playback status

Ordinary SPU2 DMA accepts IRQ enable (`0xc0e0` write / `0xc0f0` read) while keeping direction, prefix, completion, and ADMA rules. Three Release/profiling-OFF opening-movie runs reach 181 pictures (~6 s wall / ~6 s guest, ~3.91–3.93 s EE/IOP owner CPU, ratio ~0.65) with all 62 saved images matching reference output. Controlled PSS homebrew runs paced in real time (~7.0 s virtual / ~7.0 s wall, ~3.2 s EE/IOP owner CPU, ratio ~0.46) with exact image and PCM parity. See [profiling.md](profiling.md) for profiling contracts and baseline metrics. Optimization remains paused at this accepted baseline.

## Batched IPU raw macroblock input

Byte-aligned CSC/PACK input now copies the available FIFO prefix into the
existing macroblock workspace in at most two contiguous spans. Availability is
checked for the whole prefix and the identical bit count is consumed once.
Non-byte-aligned input retains the original bit reader. The 128 byte FIFO, input
ownership, output backpressure, macroblock boundaries and IRQ behavior remain.
The workspace is not additional guest FIFO credit; DMA cannot pre-capture an
unaccepted source suffix.

Pinned PCSX2 reads CSC/PACK input eight bytes at a time; Play! still uses an
8 bit state-machine read. This independent portable implementation reuses the
existing ring and workspace, without a GPL extraction, new storage, thread or
queue. MPEG VLC/IDCT, EE/IOP codegen, service costs and SPU2 are unchanged.
Binary kind 43 adds bit 33 for the byte-aligned raw path, retaining bit 32 for
shared-chroma conversion and low 32 for the command. These hooks compile out
when profiling is OFF. See [controlled evidence and limits](profiling.md).

## IPU FIFO copies and shared-chroma CSC

IPU input, output and pending-output ring movement now uses at most two
contiguous copies, split at the existing128byte ring boundary. Accepted prefixes,
FIFO capacity, `step()` order and DMA/IRQ timing are unchanged. Device arrays
remain private; no guest pointer bypass, new queue, worker or persistent buffer
is added.

For RGBA32 CSC and unsigned IDEC with both transparency thresholds zero, the
integer converter shares each 4:2:0 chroma contribution across its four luma
pixels. Every separate coefficient shift, final rounding/saturation and alpha 128
is retained. PACK, RGBA16, nonzero thresholds and signed IDEC use the existing
general converter; RGBA32 ignores DTE as before. This is portable C++20 and
compiler optimization, without an x86-only dependency or copied GPL decoder.
Play! and PCSX2 source behavior was inspected; see
[measurements, revisions and limits](profiling.md).

Optional binary point kind 43 retains the command in identity low 32; bit 32 now
indicates the shared-chroma path. The existing macroblock site is unchanged.
OFF compiles out the probe. No device time model, guest ABI, container, EE/IOP
codegen or sound arithmetic changes. The EE-owner execution-credit timestamp
continues to update only after a successful grant, as
[specified separately](ee-clock.md#host-time-ee-execution-credit).

## Controlled PSS homebrew

The standalone [PSS diagnostic](../tests/homebrew/homebrew-pss/) uses
synthetic FFmpeg MPEG2 I/P/B video and two PCM tones, real SDK libmpeg/IPU
DMA3/4, GIF display, and a native IOP PCM/RPC module with freesd/SPU2 automatic
DMA. EE software rings and the IOP ring retain actual backpressure and accepted
prefixes. Repeated rejection reparses the same packet. It preserves the observed
decode/display -> audio send -> Timer0-bounded PSS retries -> VBlank ordering;
it is an independent controlled reconstruction, not copied game code or a
whole-game performance surrogate. Source input is embedded, with no CDVD timing.

Use updated official PS2SDK `d41ea62946e53d9a0c8788bb9eb8c8faf488b559`.
The former installed archive had swapped DMA3/DMA4 QWC in its CSC continuation
above 1023 macroblocks; the 1200-macroblock 640x480 fixture exposed it. The updated
unmodified SDK fixes the transfer direction; the temporary fixture adapter was
removed. A real terminal guard picture releases the SDK's one-picture output
delay, so181 input pictures yield 180 content pictures. Input hashes and the
guard are declared in the generation manifest, not adjusted reference results.

The same installed-SDK input is checked through the existing manual serial
validation entry and existing GS bounded diagnostic. Nine literal checks cover
picture count, full PCM accepted/sent/consumed bytes and checksums, complete
source consumption, starvation and trace capacity. Reference completion is
observed at a guest breakpoint; Runtime also requires actual KExit0. Native-rate
WAV tone/channel checks are signal evidence, not full SPU2 arithmetic acceptance
or an exact Play!/Runtime PCM comparison. Host-owned Vulkan readbacks and raw
recordings are retained under ignored `build/analysis/ps2sdk-update`.

SDK doubleword IPU_CMD stores now issue the low 32-bit command, ignoring the
read-only busy half, as in the inspected pinned PCSX2 handler. CTRL and other
unsupported store widths retain their previous admission. This fixes an actual
homebrew initialization gap; it does not establish the cause of the original
game's performance. Host ownership, device timing, guest ABI and containers do
not change. Optional AOT point markers separate decode, display, audio, retry
and VBlank intervals. Guest timer counts are not host CPU duration measurements.

The selected Debug host/concurrency route passes 145 cases/134556 assertions,
including 32/64-bit CMD agreement and rejected widths. No host synchronization
or lifetime mechanism changed, so TSAN was not repeated. This diagnostic is
functional host evidence, not RK3566 execution or complete SPU2 acceptance.

## EE-owned IPU/DMA (current)

IPU decode, conversion, FIFOs and EE DMA3/4 now run directly on the EE execution
owner, as in the inspected Play!/PCSX2 event paths. Product execution creates no
multimedia worker, Tx/Rx rings or shared media session. Main-thread GS/SDL and
the independent VIF1/VU1 worker are unchanged; the fourth product role is reserved
and not created. The sound reference worker is a test-only CMake dependency,
separate from the product SPU2 core.

Hardware asynchronous DMA does not require a separate host thread. Starting a
channel admits work; the EE device service moves only accepted input or actual
output at MMIO/clock observation boundaries. Input-full, output-empty, DMAC
pause and STADR drain stalls retain channel state and return control to guest.
The device layer arms service without inventing a future tick. The product
MMIO handler now services IPU/DMA immediately after the validated local access,
as Play!'s IPU handlers do. Other consumers run at their published event boundary
or within a 65536-fp8 cooperative quantum; see [EE clock](ee-clock.md).
PIO output completion also refreshes the EE IRQ hint.
Settled owner-only IPU register reads take a const snapshot; pending work and
PIO output keep their service semantics. DMA3/4 reads, toSPR DMA9 accesses
and Timer0 COUNT share the same bounded owner synchronization. The timer still
materializes its exact virtual count; it does not return a frozen slice value.
Ready work is drained to real backpressure; there is no per 128-byte host hop,
condition wait, speculative state, force commit or `cost + 1` heartbeat.

This functional observation model does not invent a per-macroblock virtual delay
or infer time from host decode duration. Current EeClock time is retained and
RAM/progress commit before IRQ publication. The rejected fixed 64-tick candidate
model shifted the game audio start despite an identical sample sequence; that
model and its checkpoints/protocol have been removed. SPU2's arithmetic, IOP
sample clock and PCM are not shifted or compensated. Hardware cycle precision
remains outside this profile.

Hardware FIFOs remain128bytes. Every DMA4 read is bounded by the current input
credit; no future suffix or chain is captured. Once the current source packet
fills the FIFO, even the next chain tag remains unread until credit opens.
DMA3 drains actual FIFO output directly into validated EE-owned RAM, retaining
code-write invalidation, partial MADR/QWC/STADR progress and real completion IRQs.
Command completion is distinct from DMA completion: DMA4 may finish while IPU
is output-blocked, and the command can finish with its last 128 bytes still in the
output FIFO. Source-chain REFE/CNT/NEXT/REF/REFS/END, TIE and control gating are
covered. DMA4 has no CALL/RET address stack; those tags, TTE and PCE remain
explicitly unsupported. See the [EE manual](https://studylib.net/doc/25813272/emotion-engine-user-s-manual)
and pinned PCSX2 `Hw.cpp`/`IPUdma.cpp`; Play!'s generic channel parser has a wider
stack model. Do not describe that as DMA4 hardware support.

The private IPU Port and all product multimedia-session parameters are removed.
`EeDevices` borrows its run's EE-owned `EeIpu`; it retains the standard-layout
MemoryView prefix. `IopHardware` initializes sound directly, without creating an
IPU worker to mark initialization. `finish_audio()` is terminal after peer
shutdown. Stop is checked at bounded IPU steps; prior accepted effects remain.
No guest ABI, package format, PSS routine or additional thread is changed.

The controlled existing homebrew adds thirteen literal device observations to
its seven arithmetic cases. Both Runtime engines and both reference emulators
run the same ELF. Reports retain independent arithmetic differences rather than
changing expected values. Profiling keeps core command/macroblock work and adds
accepted/produced DMA byte counters. Legacy transport counters are zero for
product execution; they do not imply that no IPU work occurred.

## EE-owned SPU2 (current)

SPU2 synthesis, registers, sound RAM, IRQ and IOP DMA4/7 run on the EE/IOP owner.
Product execution creates neither an IPU nor a sound worker. The existing
bounded AudioBuffer carries EE-generated PCM to SDL or a
single diagnostic consumer. Voice state advances only with IOP virtual ticks,
independently of the host audio callback. IOP reset clears sound and partial
PCM locally, invalidates old PCM blocks and leaves IPU reset independent.

Terminal `finish_audio()` releases the producer's reference to host PCM without
revoking already published blocks. Later IOP destruction/reset must not erase
that accepted tail. Live guest reset still invalidates old generations. The
host consumer may finish draining after owner retirement; no resampling,
padding or reference-file trimming is used. See the
[homebrew teardown evidence](profiling.md).

SPU2 control writes retain paused-DMA wakeups; finished hardware rejects sound
access. Owner-local profiling includes render/generated/output/drop counters
and publishes once at reset/finish/destruction. Optional worker sound remains
only for existing standalone comparison fixtures. No snapshot/COW or async
sound protocol is needed for product execution.

The prior audio async experiment remains removed. IPU also runs on EE now;
its ownership and completion policy are described above.

Earlier SPU2-only migration regression, before the current IPU move:31 focused
tests/102877 assertions; Debug --jobs 8 IOP
runner passes its selected group. With1854 game presentations,62 complete images
and the entire 1,484,800-frame PCM capture match baseline bytes, with 0 output
drops. One isolated TSAN route passes 139 host cases/188967 assertions and 3
compiler cases/65 assertions. Cortex-A55 compilation is not board evidence.
Raw regression: build/analysis/spu-owner-final-audit. Historical descriptions
below describe earlier worker ownership and are superseded by this section.
The current IPU move removes the rejected worker's56-frame audio lateness.
Compared with the pre-IPU-move baseline, movie PCM now starts one 48 kHz frame
earlier; the preceding prefix is identical and all 321762 subsequent overlapping
movie frames match. The original unmodified recordings differ, so this is not
a full raw-PCM equality pass. No padding, sample shift or SPU2 arithmetic change
was applied. Current evidence and speed limits are in [profiling](profiling.md).

The EE/IOP owner now owns SPU2 register/PIO state, the shared 2 MiB sound RAM,
voice-memory DMA and the sound tick. An initial Play! BSD sound-core integration
generates48kHz stereo S16 PCM on that owner and provides bounded SDL output.
The historical `reemotion-media` role is now unallocated. This is not yet the complete
SPU2 implementation requested by the user; see the current increment below.
Functional IPU/MPEG decoding is implemented below; precision and sustained
performance limits remain explicit.

## Earlier performance analysis

Binary coverage now shows that output-ring backpressure drives repeated PSS
header parsing:103279 video callbacks accept 903 packets;185788 audio callbacks
accept 341. The timer-bounded playPss/backgroundCallback loops keep calling
fillBuff even when its committed prefix is zero. This supersedes the earlier
interpretation that all bit-reader RAM work is productive computation.

The uninstrumented AOT pair measures a nominal 6.5s movie window in 35.24s wall,
with EE27.34 CPU seconds versus media 4.86 and main/GS1.09 (roles overlap).
Real EE image reconstruction and command/reply handoffs also remain. Detailed
AOT collection itself adds about 30% EE user CPU in this single pair; use the
uninstrumented baseline to assess speed. See [no-progress retries and measured
collection overhead](profiling.md).
No execution, audio or synchronization policy changes are implemented here.

## Earlier IPU ownership handoff and fewer worker round trips

## Functional IPU decoding (EE-owned)

> Note: Earlier revisions experimented with an off-thread multimedia worker and `MultimediaTransport`; in the current product runtime, IPU decoding, FIFOs, DMA3/4, and SPU2 all execute directly on the EE/IOP owner thread (as documented in [EE-owned IPU/DMA](#ee-owned-ipudma-current) above), and no separate multimedia worker thread is created.

`EeIpu` owns IPU parsing, quantization tables, DC predictors, macroblock decoding/conversion, and both fixed 128-byte hardware FIFOs on the EE execution owner. IOP sound reset does not reset IPU; IPU soft reset retains matrices/CLUT and clears the documented command, FIFO/control/threshold state.

All ten commands have functional implementations: BCLR, IDEC, BDEC, VDEC, FDEC, SETIQ, SETVQ, CSC, PACK, and SETTH. See `third_party/play_ipu/README.md` for the fixed
BSD extraction, independently implemented integer IDCT and precision limits.
No GPL implementation, MSSG IEEE1180.cpp, external video player or whole-frame
host cache is incorporated. MPEG audio is not implemented by this video core;
the separate complete-SPU2 scope remains open.

Play!'s exception-driven nested commands become resumable indexed states. A
complete VLC/run/level is consumed transactionally; starvation is distinct from
ECD, and real aligned start codes drive SCD. Frames/fields, DC precision, MPEG1/2
escape levels, scan selection, quantization, RAW16 residuals and intra clamping
have controlled tests. IDCT retains the project's rounded integer cosine basis
and DC shortcut. Its one-dimensional even/odd factorization uses 22 rather than
64 multiplications with no intermediate rounding. Arbitrary signed 16 inputs
fit the 32-bit first pass (absolute basis-column sum43284); the column pass
widens inputs before addition and uses signed 64 arithmetic. Final rounding and
saturation are unchanged. A private header supports direct comparison against
the original full matrix, including basis/extreme/random/aligned-sign blocks.
This is project arithmetic, with no imported GPL/MSSG transform.
It does not certify hardware-exact mismatch control, rounding or malformed
bitstream behavior. CSC uses integer limited-range coefficients and ordered
rounding, SGN/thresholds; RGBA16 includes dithering, and PACK implements RGBA16
and RGB-distance 4-bit VQ with the lowest index winning a tie.

The eight-entry SPSC command/reply queues retain 4 KiB maximum payloads. IPU
exchanges accept copied input and an output allowance together, drain those
owned spans until actual starvation/backpressure, and return actual consumed/
produced prefixes. A128-turn bound checks stop and limits each worker job; the
4 KiB message limit bounds batching without capturing future DMA input. Macroblock
completion alone does not require an EE/worker roundtrip. DMA capture and virtual
clock boundaries are unchanged; this is not the rejected deferred-capture trial.
A synchronous sound request dispatches and retains an earlier IPU reply rather
than replaying or overwriting it. Reset is an ordered drain barrier: the single
outstanding IPU exchange must be settled before a new reset; monotonic checked
sequences prevent old replies from matching later work. No new thread or guest
ABI/container revision is required. Fixed transport/IPU/EE drain scratch has a
compile-time256KiB cap; existing sound RAM is accounted separately.

DMA4 supports normal/source-chain input, bounded tag traversal, CALL/RET, IRQ/TIE,
actual FIFO progress and deferred globally gated starts. DMA3 copies only actual
output through checked EE backing and its ordinary write protection/invalidation.
CPND, D_CTRL and D_PCR govern new work; queued input is not itself completion.
From-IPU STADR updates can release bounded REFS drains to VIF1/GIF/SIF1 without
capturing the blocked suffix. Non-IPU stall sources, MFIFO/interleave and TTE on
these new paths remain unsupported. The reached SDK movie path additionally
needs toSPR source-chain staging; ordered wrapped scratchpad writes are tested.

There is no per-bit virtual dispatch, per-pixel validation/allocation, dynamic
FIFO growth or host-time polling. A cached bit window feeds constant VLC tables.
Range/width/sequence checks occur at admission or actual transfer boundaries;
bitstream bounds, run overflow and FIFO limits remain necessary checks. Worker
notifications use atomic generations and registered condition-variable waits;
SC registration/notification ordering closes the AArch64 lost-wakeup case.

Precise IPU registers read the owner snapshot confirmed by an ordered reply.
Only B32 IPU_CTRL additionally uses the existing complete registry/horizon proof
for passive clock accounting, with separate profiling counters. Pending IPU jobs,
DMA progress, any other unquiet consumer or an event boundary restore ordinary
advancement. Passive observation itself skips no instructions. Separately,
EeWaitLoopPass admits bounded, side-effect-free IPU BUSY polling backedges,
repairs whole-iteration counters and leaves timeout callbacks literal. See
[EE clock](ee-clock.md) for the proof, source checks and event bounds. No IPU
cycle estimate or host-time completion rule is introduced.

Optional profiling retains owner-local command/macroblock/byte counts, inclusive
step/conversion durations, input/output-starvation observations, sampled command
queue occupancy and synchronous condition-wait time. OFF removes collection and
host-clock reads. Starvation counts are observations, not hardware stall cycles;
conversion duration is included in step duration and must not be added again.

The controlled IPU group uses the existing homebrew-gs target, configured with
REEMOTION_IPU_FIXTURE=ON, and the existing manual serial validation entry:

```sh
python3 tools/validate_serial_homebrew.py --ipu --headless \
  --elf "$IPU_ELF" --play "$PLAY_BINARY" --client "$PLAY_CLIENT" \
  --output-dir build/analysis/ipu-mpeg/play
python3 tools/validate_serial_homebrew.py --ipu --pcsx2 "$PCSX2_BINARY" \
  --bios "$PS2_BIOS" --elf "$IPU_ELF" \
  --output-dir build/analysis/ipu-mpeg/pcsx2
```

The full-system PCSX2 run requires an existing display session and uses hardware
Vulkan. Its GS-only runner cannot exercise IPU. Play! uses headless hardware
Vulkan. Both run the same ELF and retain raw output/serial logs. Literal expected
values are not changed to match an emulator. PCSX2 agrees on the original six
cases; a seventh signed non-DC inverse-cosine basis exposes a one-unit rounding
difference in one column. Play! returns 16/235 for neutral Y16/Y235 CSC and 128
for neutral Y128 IDEC, where the literal integer results are0/255/130. Its
non-DC output agrees byte-for-byte with the independent expected row. BDEC DC, VDEC and FDEC agree. This is
controlled coefficient/conversion evidence, not certification of arbitrary
IDCT coefficients or a hardware run. Commercial-input evidence stays ignored
under build/analysis/ipu-mpeg. See profiling.md for performance and memory limits.


## Earlier IPU initialization-only increment

The observed failure at EE0x10a670 is the SDK's `sceIpuInit`, called by
`sceMpegInit`: it writes 0x40000000 to IPU_CTRL0x10002010, requesting reset.
It then issues BCLR, uploads128bytes of quantization tables, loads a32byte VQ
table, sets thresholds, and resets/clears input again. It is not itself video
decoding. Previously the first register write returned unsupported and ended
execution. Failure diagnostics now include both actual write values as well
as address/width/status, avoiding ambiguous future register failures.

The owner-local `EeIpu` now implements control/status/BP/TOP reads, reset, a
fixed 128-byte PIO input FIFO and BCLR/FDEC/SETIQ/SETVQ/SETTH. Table commands retain
BUSY and partial cursor until real bytes arrive; unknown commands fail before
effects. Loaded tables and thresholds are retained device state, not ignored
writes. Full FIFO rejects before overwriting any input. No input/output DMA,
IDEC/BDEC/VDEC/CSC/PACK, decoded frames or decoder worker is claimed. FDEC skips
the explicit FB bits and waits for 32 actual input bits, then latches a peek
without consuming those32bits. Data/BUSY, TOP and BP are checked separately.
These small initialization operations remain serialized on the EE owner; the
future decoder must define its multimedia-worker protocol before migration.

Play!16e9087 and PCSX2 3c8df07 agree on the reset bit and core table commands.
They differ on reserved CTRL fields and reset interrupts: this increment uses
PCSX2's reserved-bit mask/IDP3 normalization and real soft-reset completion IRQ
on INTC8, whereas Play!'s reset path does not raise it. Table input follows
Play!'s MSB bitstream convention; numeric VQ interpretation and decode precision
require decoder/reference work later. No GPL implementation is copied. Tests
check literal uploaded table values, command wait/completion, threshold reset,
bounded FIFO, bit offset/TOP, IRQ acknowledgment and rejection of unavailable
decode/invalid-width operations. Three focused cases pass 218 assertions.

The longer actual auto game trace reaches the title attract sequence and
passes the original `sceIpuInit` instruction path: reset, BCLR, both SETIQs,
SETVQ, SETTH and reset/BCLR again. It then reaches FDEC0x40000000, which prompted
the real bit-extraction implementation above. The earlier failure was genuine
missing initialization, not a host audio/display transport problem. Later decoding remains open.
After FDEC support, the actual attract trace proceeds to EE0x1269a8 and stops on
DMA4/to-IPU CHCR0x1000b400=0x101. This is the next real unsupported boundary;
no DMA completion, video output or parser result is fabricated. The original
IPU_CTRL initialization failure is no longer reached.

Card-format validation also reached missing IOP `sysclib/20` (`strcat`) and
`cdvdman/51` (`sceCdRC`). Checked concatenation now validates the complete output
before effects; CDVD24/51 and the existing RTC RPC share the actual host-derived
JST BCD clock. See [memory cards](memory-cards.md) for file storage and guest
format/write/reopen/read evidence. Complete SPU2 audio remains a separate open
task; no audio feature is inferred from these changes.

## Initial audio generation increment

The extracted fixed-revision Play! voice core, ADSR, linear pitch interpolation,
volume sweeps, reverb and input-block reader are integrated with the existing
2 MiB RAM. Its unbounded sample cache is disabled, retaining a single scratch
item. Source, BSD licenses, changes and upstream limitations are recorded in
`third_party/play_spu2/README.md`. No PCSX2 implementation is incorporated.

Actual IOP time drives768ticks/sample; advancement retains fractional samples
and renders at most 256 frames per worker command, with sample-sized deadlines
when sound IRQ is enabled. Sound deadlines are separate from DMA deadlines and
participate in IOP scheduling/idle decisions. MMIO synchronizes prior samples
before effects. Ordinary DMA keeps checked copied prefixes; initial block PCM
DMA accepts at most its actual free buffer space and resumes after consumption.
Sound IRQ feedback is returned to the IOP owner as INTC9; IRQINFO uses Play!'s
read-clear policy. This still needs independent dual-emulator validation.

Windowed packages enable SDL audio by default; `--no-audio` suppresses the host
sink. Headless callers can supply `SerialOptions::audio`. SDL failures warn and
continue; the virtual device continues without output. The callback only drains
one SPSC PCM buffer, never touches guest state and never waits for emulation.
Thirty-two 256-frame blocks bound storage (~171ms); full buffers drop new host
PCM, underruns fill zero, and reset generations discard stale blocks. Worker
commands accumulate partial samples before publishing full blocks. SDL closes
and joins its callback before buffer destruction. No new product worker is added.

Owner-local `audio.render_calls`, `audio.generated_frames`, `audio.output_blocks`
and `audio.dropped_blocks` snapshots publish after joining the worker, controlled
by REEMOTION_ENABLE_PROFILING. Callback underrun/high-water/duration collection
is not implemented yet. Runtime and algorithm code have no SDL dependency.

Verified so far: literal bounded-buffer/reset tests; actual nonzero ADPCM output
and equal split/whole rendering; stereo equality; block PCM backpressure; existing
ordinary DMA regressions; SDL dummy device lifecycle; existing host concurrency
checks. A bounded 8-second game observation passes 15 assertions with a complete
nonuniform image. This proves neither audible game output nor complete SPU2.
The final Debug host suite passes 104 cases/64570 assertions, SPU DMA passes
2 cases/8285 assertions, and the isolated TSAN suite passes 103 host and 3 compiler
cases plus 5 explicit SDL-dummy/audio cases. Eight translation units compile for
Cortex-A55 (including the extracted core); this is not RK3566 execution.
Evidence is retained under `build/analysis/audio/`; commercial inputs are ignored.

**Still required to complete the approved plan:** noise and pitch modulation,
complete VMIX/MMIX/master/effect-volume routing, hardware-quality interpolation
and per-feature independent vectors, complete cross-core sound-address IRQ/PIO/
DMA behavior, accurate automatic-DMA half-buffer/IRQ timing, callback profiling,
Play!/PCSX2 homebrew PCM/IRQ comparisons, real music/effect/voice captures and
listening, and sustained Release performance/memory acceptance. The extraction
contains several upstream shortcuts and may not substitute silent register
acceptance for these features. MPEG/IPU and compressed digital audio remain
outside this audio increment. Do not mark the full audio plan complete.

## Recorded PCM and spectrum comparison

The existing host tests export controlled inputs with
`REEMOTION_TEST_AUDIO_EXPORT=<directory>` and the filter
`--test-case='SPU controlled*'`. Three inputs cover asymmetric stereo ADPCM,
pitch changes/key-off envelope, and both cores. Each exports the complete
`REAUD001` ordered register/DMA/render/read trace, a48kHz S16LE stereo WAV,
and ENVX/NAX/ENDX/DMA observations. NAX previously read the stale register
mirror; the adapter now exposes the actual sample-reader address, with a
literal first-block regression. This work does not add noise, PMON, mixing
routing or the other missing SPU2 features.

The existing manual entry point replays those exact traces through the original
pinned Play! library (not ReEmotion's extracted library):

```sh
python tools/validate_serial_homebrew.py \
  --audio-fixtures build/analysis/audio/spectrum/fixtures \
  --play-source ../Play- --play-build ../Play-/build-remote \
  --output-dir build/analysis/audio/spectrum/reference
```

This manual mode needs NumPy/matplotlib in its Python environment; they are not
Runtime or default-test dependencies. The adapter is compiled only for this
manual run, without a new CMake/CTest target. Reports retain trace, library and
tool hashes, build command, raw recordings, status, frequency CSV, Welch PSD
plots and a time spectrogram. All three 49152-frame recordings are exactly equal
to Play!, with zero differing samples and identical status observations after
the NAX fix. Shared BSD algorithm ancestry means this is an independent
integration/reference build, **not an independent arithmetic oracle** or proof
of physical SPU2 precision. PCSX2 PCM/IRQ comparison remains pending.

The existing bounded game probe accepts
`REEMOTION_TEST_GAME_AUDIO=<wav>` with one selected engine. Its main-thread
diagnostic is the sole PCM consumer; no SDL audio sink is attached. Streaming
WAV writes use bounded scratch storage. `AudioBuffer::read_available` returns
only published samples and preserves the single-consumer contract; ordinary
`read` still supplies callback underrun silence. This is generated audio, not
a recording of the SDL callback, remote audio transmission, or physical speakers. Reset
may revoke queued old blocks; the final incomplete 256-frame producer block is
not exported. Whole-game lossless capture has not been certified.

```sh
python tools/validate_serial_homebrew.py \
  --audio-actual build/analysis/audio/spectrum/game.reemotion.wav \
  --audio-reference build/analysis/audio/spectrum/game.play.wav \
  --output-dir build/analysis/audio/spectrum/game-comparison
```

The manual 20-second same-ISO observation captures 954624 ReEmotion frames at 48 kHz
and 903510 Play! frames at its native 44.1 kHz. The script applies the same standard
DS2 masks at 120/126,180/186,300/306,420/426 and 600/606 frame counts, using real
pad interfaces rather than guest-memory patches. Their menu effect arrives in
different seconds (ReEmotion2, Play!3); same frame inputs do not guarantee equal
game progression. The retained full-file left/right PSD cosine is 0.998388 each;
dominant bins are937.5/936.694 Hz and RMS is-40.581/-40.704dBFS. No gain adjustment,
time alignment or PCM resampling is performed. Different sample rates preclude
direct sample comparison; only the **frequency grid** is interpolated for PSD
cosine. Spectral similarity is diagnostic, not an acceptance threshold. A first
reference run used Play!'s byte-swapped interface masks incorrectly and stayed
at the card prompt; it is retained under `rejected-wrong-pad-mapping` and excluded
from this comparison. The corrected run reaches the title. These captures
establish a short real effect, not complete BGM/voice playback or audible
speaker acceptance.

Also retain `effect.reemotion.wav`, `effect.play.wav`, `clips.json` and
`effect-comparison/`: each clip contains the first through last nonzero frame
plus 100ms on either side, without gain adjustment or resampling. The clipped
durations are0.352271/0.352290s and their PSD cosine is 0.965422 per channel.
The different full-file/clip estimates expose sensitivity to finite Welch
windows on this short transient. Keep both observations; do not select only
the higher number or treat cosine as correctness. `clips.json` preserves source
hashes and exact crop frame ranges. These short WAVs are convenient for listening
but no human or speaker listening result is claimed here.

Evidence: `build/analysis/audio/spectrum/`. Debug host 106 cases/65848 assertions
and isolated TSAN106 host/3 compiler cases pass (SDL dummy audio enabled).
Three changed translation units compile for Cortex-A55; this is not RK3566
execution. Analyzer checks include exact equality, different stereo frequencies,
half-amplitude mismatch, silence and differing native rates. Full audio scope,
sustained performance/memory and independent hardware/reference vectors remain
open. No new product worker, guest ABI, container or execution optimization.
Play! capture adapters are committed as 73cbd1ae; its existing no-option
headless integration passes protocol, literal pixels, capture/replay and clean
SIGTERM teardown. The unrelated pre-existing libchdr working tree is untouched.

## Ownership and protocol

EE, IOP, SIF, IPU, and SPU2 execute on the single EE/IOP execution owner. IOP DMAC registers, guest RAM, instruction selection, deadlines, interrupt dispatch, guest RPC callbacks, SPU2 controls/sound RAM/transfer cursors, and IPU state/FIFOs all remain confined to that owner; no separate multimedia worker thread is created in product sessions. The `MultimediaTransport` SPSC worker harness is retained only as a test-only comparison fixture.

## DMA and interrupts

DMA4/Core0 and DMA7/Core1 expose MADR, BCR and CHCR. BCR supports the SDK's word
and separate low/high halfword accesses. Initial scope is incrementing block
mode with CHCR0x01000201 (IOP to SPU) or 0x01000200 (SPU to IOP). Admission checks
nonzero block/count, alignment, the complete <=2 MiB IOP range and arithmetic
before setting busy. Zero-count, decrementing, linked and other modes reject.

Starting a channel latches work. Owner advancement transfers at most 4096 bytes
per channel event through copied messages. Only accepted bytes change MADR,
remaining blocks and IOP readback. Already consumed prefixes survive source
overwrite, channel pause and explicit stop. Stop discards only the suffix and
does not signal completion. DPCR and dmacman enable/disable gate later chunks.
Stopped SPU transfer mode retains work without inventing completion; a control
write permits another checked attempt. Sound RAM wraps at 2 MiB; the cores have
independent cursors into the same storage.

Functional deadlines use one IOP tick per admitted 32-bit word, at most 1024
ticks per chunk. They are owner time events, not physical DMA timing. Empty IOP
scheduling still visits those deadlines. Host thread scheduling does not supply
guest time. Transfer failure after acceptance is terminal with previous effects
retained; a guest cannot retry that prefix.

Only the final accepted bytes clear CHCR busy and set the DICR/DICR2 completion
flag. Flag writes are W1C, while masks/master control delivery. The HLE kernel
accepts DMA subinterrupt 36/Core0 and 40/Core1, following the reference emulator
kernel convention. They retain separate bits from the 32 physical INTC lines;
real guest handlers run on the existing retained callback frame. HLE dispatch
acknowledges the DMA flag before invoking the handler. This does not claim that
the hardware INTC itself has 41 physical interrupt lines.

An RPC callback may block on a semaphore while a DMA handler wakes it. Its
retained RPC server identity is separate from its temporary wait-object ID;
return queues one reply to the original server. The previous conflation caused
a host map lookup failure on the game's first reached blocking sound RPC.

Complete automatic-DMA timing and normal DMA with enabled sound-address IRQ
remain unsupported. Initial sample/ENDX/reverb execution and bounded SDL callback
output are described above; register acceptance alone is not proof of their
complete behavior. IPU/MPEG work should share this host role after its own
command/reset/virtual-time protocol is defined; it is not decoded here.

## Validation and next boundary

### SIO2 initialization dependencies

Original SIO2MAN/PADMAN now reach the serial bus through real MMIO. SIO2 stays
on the EE/IOP owner; it is unrelated to sound RAM and is not a second multimedia
worker. Sixteen SEND3 records bound transmitted/received bytes. Initially all
peripherals are absent: configured transactions return high wire bytes 0xff and
actual missing-port status. A windowed caller now explicitly attaches its
keyboard-backed first DS2; headless callers can supply a borrowed owner sampler.
The existing SDL atomic snapshot remains the only product input publication.
Its sixteen cumulative press counts preserve keyboard taps when SDL drains
press and release together. DS2 owns the pending bits: an accepted command 42
reply with both button bytes delivers them; short prefixes do not consume them.
The product sampler supplies the actual EE VBlank count, retaining a delivered
tap through two guest fields so repeated PADMAN queries cannot erase it before
EE observes the DMA buffer. Standalone device tests without a frame source
consume on the first complete reply. Focus/reset generation changes revoke
pending taps immediately. Counts coalesce; this is not an ordered input log,
a second mailbox, host-clock delay, or direct write to guest pad buffers.
There is no fabricated PAD RPC or card data: the original guest PADMAN negotiates
and polls the serial device and publishes its own results. Port status 0xf follows the pinned PCSX2 idle profile; Play!'s
unimplemented status read differs. This is functional peripheral behavior,
not verified physical serial timing.

PIO and normal block DMA11/input and 12/output share the same transaction state.
Requested bytes are independent of padded DMA blocks; output preserves bytes
outside each actual response. RX waits for real TX-produced responses and
retains backpressure. DPCR gates progress. Actual completion asserts DMA
subinterrupt 44/45; CTRL START asserts physical SIO2 IRQ17 only after configured
input has been processed. I_STAT is W1C. Reset drops queued transactions and
pending completion state without replay. Bus/IOP reset clears DS2 negotiation
without disconnecting its physical binding; detach/reattach also resets modes.
Cards, multitap and broader SIO2 modes remain subsequent work.

The owner-confined DS2 implements commands 40/41/42/43/44/45/46/47/4c/4d/4f:
digital/analog/pressure polling, configuration, mode/lock, model/actuator/mode
queries, actuator alignment and response masks. Logical pressed bits follow SDK
PAD_* positions; wire buttons are active-low, low byte first. Stick values are
explicit input bytes and digital keyboard pressures are0/255. Pressure ordering
is right/left/up/down as in PCSX2; Play!'s corresponding left/right comments
differ. The initial ACK/header follows both SIO2 implementations (ff, ID,5a).
Negotiation follows inspected Play!16e9087 and PCSX2 3c8df07 sources, not a claim
of bit-exact hardware. Unknown commands or malformed required parameters fail
explicitly. A DMA chunk stages its entire serial/protocol state before commit,
so a malformed later transaction cannot cause accepted prefix effects to replay.
Actuator mappings/requests are retained; host vibration is not claimed.

Original PADMAN also requires owner scheduling, beyond a correct wire reply.
The EE raster now schedules a VBlank end after each start, preserving the
existing start clock and using Play!'s functional one-tenth-period blanking
model. PCSX2 likewise delivers distinct start/end events; its scanline model
does not establish physical precision for ours. Frequency changes retain
already counted phases and rebase an outstanding blank interval. SIF forwards
the phases in order, with no duplicate callbacks at repeated absolute times;
reset snapshots both counters. Callback instructions still consume actual IOP
time after the notification. No new EE VBlank-end INTC behavior is claimed.

The IOP ready order is FIFO within each priority, including starts, wakes,
RPC dispatch and delay/CDVD completion. A newly woken equal-priority thread does
not preempt the running one; priority changes relink it at the new priority as
in Play!'s `LinkThread`/`ChangeThreadPriority`. This fixes an observed PADMAN
deadlock after discovery. `sysmem14/Kprintf` uses the same checked O32 formatter
as the existing stdio path, including nonblocking guest callback use; it is not
an ignored diagnostic. The kernel homebrew's event handoff reproduces the old
thread-ID error (final 21, parent observed 2) and requires literal 12 for both.

Default tests independently cover raster deadline boundaries and real SDK
VBlank callbacks delivered through ordinary SIF owner progression, without a
commercial image or manual `notify_vblank`. Opt-in mounted-ISO tests execute
the original PADMAN, require stable/completed state and compare actual SIF DMA
button words: Cross=bfff, released=ffff, Start=fff7, Cross again=bfff in auto and
interpreter. Protocol PIO/DMA literals remain separate checks. These functional
tests and AArch64 compilation do not establish RK3566 hardware execution.

The SDK dmacman28/32 prepare/start entrypoints use that same checked controller.
Preparation reads the O32 fifth direction argument and publishes MADR/BCR/CHCR,
without copying bytes or signaling completion. Start preserves that direction;
the SDK's receive-side CHCR bit 30 is retained. Play!'s simplified transfer helper
forces a transmit direction, whereas the inspected SDK preserves both. Full
range/capacity checks precede preparation; unsupported channels/modes reject.

IOP thbase clock conversion uses the 36.864 MHz owner clock and integer
truncation, without advancing time. Up to 64 Alarm records retain checked owner,
callback/argument, deadline and generation. Due work enters the existing callback
queue; actual guest handlers execute under its instruction quota and GP/stack
ownership. Zero return ends an alarm; a positive tick interval rearms it.
Cancel matches callback plus argument, removes queued work, and prevents a
running self-cancelled handler from rearming. Reset revokes records/frames;
live alarms prevent unloading their owner. Blocking callback imports remain
unsupported. This uses the existing interrupt-enabled callback profile, rather
than Play!'s priority 1 synthetic alarm thread or physical Timer0 timing.

IOP-to-EE `sifman`7 now captures checked ordinary-data descriptors into owned
batches. `sifman`8 reports busy only for an accepted unfinished ID, otherwise-1.
SIF0 CNT data tags preserve neighboring bytes and keep the EE channel armed;
there is no RPC_END or invented EE command interrupt for attributes 0. Complete
the ID only after actual EE acceptance; disabled SIF0 waits. Reset revokes
pending batches without recycling IDs. Interrupt/callback/scratchpad attributes
remain unsupported. This path carries real PADMAN status blocks and introduces
no worker or guest ABI change.

Existing host/concurrency tests cover worker identity, owner rejection, complete
copied DMA bytes, sound-RAM wrap, reset, wakeups and cancellation while awaiting
a reply. Existing IOP tests check multi-chunk prefixes, DPCR pause, masked/W1C
completion, both cores, invalid admission, stopped mode and explicit stop.
The grouped SDK kernel IRX uses real MMIO, both guest DMA handlers and literal
readback/callback values. The RPC fixture also blocks on a real semaphore and
resumes via another guest thread. Its embedded IRX object now has an explicit
build dependency on the IRX bytes, keeping the EE payload and AOT catalogue equal.

The rebuilt original game passes the previous LIBSD DMA failure. Subsequent
work fixes the reached CDVD readiness/read descriptor, ordinary IOP-to-EE DMA,
SIO2 and [extended FileIO](optical-media.md) protocol. Auto now passes the SDK's
file-version gate and selects 640x480. With DECI2 and actual peripheral timeout
callbacks it now displays the first memory-card-check UI in auto. The probe
observes a full field pair and cancels at presentation 71 with no IOP error or
pending RPC,339 native EE entries and 38 guest RPCs. The screenshot's content
matches a separate Play! headless hardware Vulkan observation. This establishes
that reached UI frame; it does not establish interactive title/card progression,
MPEG playback, synthesized sound or an interpreter first frame. Exact hashes,
counts and the separate interpreter bound are in the startup roadmap. Commercial
inputs/screenshots and generated evidence remain ignored.

Run the existing unique Debug `--jobs 8` and isolated `--tsan` routes. Keep
original SDL full-image regression and native/raw IOP assertions. The existing
three 32 MiB VIF/GIF/GS payload buffers are unchanged; their streaming/memory
reduction is [explicitly deferred](pending/game-startup.md#remaining-blockers--open-work).
