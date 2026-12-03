# PS2 homebrew validation

## Current GS integration

The original `tests/homebrew/hello-reemotion/` SDL program now runs through
native EE, serialized IOP/SIF and the restricted Vulkan GS backend. It presents
centered text and emits a first-frame message through EE serial MMIO. The
unified runner compares three complete 640x448 frames to independent literal
font rows; local window verification also checks normal close and exit zero.
The grouped `tests/homebrew/homebrew-gs/` fixture additionally checks FIFO
submission, FINISH, virtual VBlank and a solid-color framebuffer. See
[GS scope and evidence](gs-vulkan.md) for current limits and dependencies.
The historical Play! and earlier implementation-boundary reports below remain
reference evidence for their original fixtures, not current capability limits.

## EE serial Hello ReEmotion

`tests/homebrew/hello-reemotion-serial/` is the initial headless EE self-test. It writes exactly `Hello ReEmotion!\r\n` through the EE serial transmitter, then returns zero to its assembly startup, which invokes KExit syscall 0x04 with that return value. It links no graphics, SDL, libc, kernel-library, SIF or IOP-module code. Its final KExit requires the selected Runtime HLE service contract.

### Build

From the ReEmotion project root, with the installed PS2DEV environment on `PATH`:

```sh
cmake -S tests/homebrew/hello-reemotion-serial \
    -B build-homebrew/hello-reemotion-serial \
    -DCMAKE_TOOLCHAIN_FILE="$PS2DEV/share/ps2dev.cmake" \
    -DCMAKE_BUILD_TYPE=Release
cmake --build build-homebrew/hello-reemotion-serial --parallel
```

The output is `build-homebrew/hello-reemotion-serial/hello-reemotion-serial.elf`, with a linker map alongside it. This is a standalone C++20/assembly CMake project. It uses the PS2DEV linker script and `-nostdlib`, providing its own `__start` instead of the SDK CRT. The host ReEmotion CMake build does not include it.

### Startup and MMIO contract

The entry initializes guest GP from `_gp`, establishes a 16-byte-aligned 16 KiB guest stack, and calls `serial_main`. There are no startup arguments, heap, constructors, initialization syscalls or guest thread creation. After `serial_main` returns, startup copies v0 to a0, sets v1/r3=4 and issues `syscall 0` at `serial_exit`. This invokes the PS2SDK KExit kernel ABI directly, without linking SDK cleanup/library code. The only writable static storage is the stack; this startup does not perform general BSS initialization or constructor processing. It is deliberately specific to this test.

The selected [ReEmotion startup contract](ee-startup.md) installs packaged guest data/zero-fill and provides the initial context/fiber before executing this guest entry. These loader/Runtime responsibilities are separate from the program's own GP/SP setup; ReEmotion implementation is pending.

Neither the startup source nor the current linked ELF configures the TLB or accesses COP0. The initial ReEmotion revision will provide fixed RAM and MMIO views before entry; [dynamic TLB support](pending/dynamic-tlb.md) is deferred.

| Register | Guest address | Access | Required behavior |
| --- | --- | --- | --- |
| SIO_ISR | `0x1000f130` | Volatile B32 read | Poll until `(status & 0xf000) != 0x8000` |
| SIO_TXFIFO | `0x1000f180` | Volatile B8 write | Accept one byte in guest order |

The polling rule and access widths follow PS2SDK's [EE serial implementation](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/src/sio.c) and [register definitions](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/sio.h). The sample uses direct MMIO and supplies CRLF explicitly; it does not call `sio_puts` or `printf`. It assumes an available transmitter, as with the SDK transmit routine, and does not configure baud rate or external serial equipment.

For ReEmotion, these accesses must reach the serial device through the memory/Runtime interface; LLVM must preserve their order and individual byte effects. A debug sink can accept bytes immediately under a declared test device profile. Unrelated unimplemented MMIO registers must still report missing support. Hardware FIFO timing and physical serial output are separate validation tasks.

### Success and completion protocol

Success requires all 18 output bytes exactly once, execution reaching the ELF symbol `serial_done`, guest `v0=0`, and guest SP restored to `serial_stack_end`. The symbol marks completion of the software writes, not proof that a hardware FIFO has drained. Resolve its address from each build; it is not a fixed ABI address.

The `serial_done` symbol marks return from `serial_main`, before exit argument setup. The Play! harness stops there to inspect v0/SP; it does not validate KExit lifecycle completion. Normal guest execution proceeds to `serial_exit` and requests KExit; the selected HLE contract terminates the current guest execution instance rather than returning normally. A defensive `serial_exit_returned` loop is reachable only if that syscall unexpectedly returns.

For ReEmotion, KExit is a [Runtime HLE](hle-bios.md) request. It obtains main's result from a0 and terminates the guest execution instance once, using an explicit native terminal contract that remains unimplemented. Pre-exit output/SP evidence is distinct from product completion. Decoder/IR support exists, while HLE lowering/provider and end-to-end completion validation remain pending. No periodic checkpoint or hidden MMIO CPU access is introduced; harness timeouts are external test failures.


### Automated Play! validation

From the workspace root, obtain the reference debugger client:

```sh
git -C Play- show origin/feature/remote-debugger-mcp:tools/remote_debugger/playdebug.py \
    > /tmp/playdebug.py
```

From the ReEmotion project root, in a working graphical session:

```sh
python3 tools/validate_serial_homebrew.py \
    --elf build-homebrew/hello-reemotion-serial/hello-reemotion-serial.elf \
    --client /tmp/playdebug.py \
    --output-dir build-homebrew/hello-reemotion-serial/play-validation
```

The Python 3.9+ script uses the standard library, PS2DEV binutils, the installed `Play` executable, and an unused loopback debugger port (default `28021`). For SSH execution, inherit the desktop's `DISPLAY` and `XAUTHORITY` values; the script uses Qt's `xcb` platform. Play! still opens its reference UI, although the guest has no graphical output.

The script launches its own Play! process with isolated portable settings, verifies the guest name, ELF entry, and loaded bytes, then installs a completion breakpoint and resumes. Connecting the debugger pauses the entire reference VM; one client session is retained. It checks the newly appended serial output, completion PC, return register and stack, and writes `report.json`, `serial.txt`, `disassembly.txt`, and `runtime.log` in the specified directory. Output and register evidence are retained even when completion checks fail. `--expected-output` selects a fixture's expected text and accepts LF or CRLF; without it, the serial Hello output is expected. It terminates only its own reference process. Mutations are not retried on timeout.

### Recorded reference result

Historical evidence for the earlier idle-loop fixture, before KExit was added (not validation of the current exit behavior): validated using PS2DEV GCC 15.2.0, Release, and installed Play! `0.77-12-g83700b2c` with its remote debugger and OpenGL reference backend:

- ELF32 little-endian R5900 executable: 1,644 bytes on disk; 16 KiB stack in BSS.
- Entry `__start=0x00100048`; completion `serial_done=0x00100060`.
- No unresolved symbols, linked libraries or syscall instructions.
- Exact output `Hello ReEmotion!\r\n`; stopped at the completion breakpoint with `v0=0` and SP `0x00104180`.

These addresses and sizes describe this build only. Play!'s EE subsystem forwards TXFIFO writes to its debug stdout through its internal Ioman implementation. The checked reference source does not model the full SIO_ISR status behavior; this validates the program's output/completion path, not UART timing or busy-FIFO behavior. No physical PS2 run or ReEmotion AOT/loader/Runtime execution is claimed.

The original graphical Hello remains the first full EE semantic-design inventory in [PS2 IR](ps2-ir.md); this smaller executable adds an implementation test rather than replacing that coverage target.

## COP1 and VU0 serial self-tests

Both standalone fixtures reuse the serial assembly startup and `common/serial_io.S`. They print actual raw 32 results and independent expected values through SIO before checking equality. A failed comparison increments the exit status and prints FAIL; there is no guest assertion that can suppress the calculated value. The result is then passed to KExit. No graphics, SDK CRT, libc, SIF or IOP dependency is linked.

### EE COP1

`tests/homebrew/hello-reemotion-cop1/` exercises all 34 COP1 opcode classes: arithmetic, accumulator operations, comparisons/conversions, raw register/control/memory transfers and normal/likely branches. The hand-written EE probes keep other instructions within the existing native subset. Raw exponent 255 transfers and arithmetic saturation are checked separately. Inputs use exactly representable values so all three selected numerical profiles have the same expected report; profile-specific rounding differences remain covered by numerical unit vectors. The homebrew does not check a fixed FCR0 identity because actual chip revisions differ. CFC1 remains covered through FCR31; component unit tests separately verify ReEmotion's selected synthetic FCR0 value.

Each line has this form:

```text
ADD.S actual=0x40400000 expected=0x40400000
BC1FL actual=0x00000002 expected=0x00000002
COP1 PASS
```

Line endings on the serial device are CRLF. The independent `expected.txt` fixture uses LF for source control. Execution requires explicitly enabled COP1 access; materialized FPR storage alone is insufficient. `reemotion-run --cop1 enabled` and the serial execution API's explicit access binding establish that test prerequisite. Without it, access remains unknown and fails before COP1 effects. This fixture does not configure COP0 or initialize a BIOS.

### Consolidated VU0 suite

`tests/homebrew/homebrew-vu0/` is the single VU0 PS2DEV/DVP project. It builds
`homebrew-vu0.elf` with eleven groups: arithmetic, smoke, control, memory, upper,
Q, flags, random, transfers, CCR and macro. Group subdirectories contain sources,
literal cases and expected output, with no independent CMake project or ELF.
The shared entry runs every group, snapshots actual results to EE RAM before
another upload, then prints each raw actual/expected report and a final suite
PASS/FAIL. One KExit returns the accumulated failures.

Current generated artifacts and complete serial reports live under
`build/homebrew/homebrew-vu0/`. Regular artifacts use O3; other optimization levels are optional developer views.
Isolated MicroMem binaries remain available for
host decoder/interpreter/native tests. The older Play! reports cited below retain
their historical paths and coverage; they are not evidence of a new Play! run
of the consolidated executable. See [test ownership](development.md#arithmetic-homebrew-fixtures).

### VU0 microprogram

`tests/homebrew/homebrew-vu0/smoke/` builds `vector_add.vsm` with PS2DEV's `dvp-as -32` and extracts `.vutext` with `dvp-objcopy`. The 96-byte program consists of paired upper/lower instructions with explicit load/arithmetic latency spacing, an E-bit termination and the following pair. Its raw bytes are embedded as aligned read-only EE data through the shared `micro_blob.S.in` template; they are not an EE executable section.

EE code resets VU0 through FBRST, uploads the bytes to MicroMem0 at 0x11000000, writes `(1,2,3,4)` and `(5,6,7,8)` into DataMem0 at 0x11004000, and starts `VCALLMS 0`. An interlocked VPU-STAT read and busy check precede reading the four output lanes. Each lane is printed as `VU0.x actual=0x... expected=0x...`; expected results are `(6,8,10,12)` with raw bits 40c00000/41000000/41200000/41400000. Direct entry requires CU2 enabled by the execution environment. VU1, VIF, DMA and GS are excluded.

ReEmotion validates literal paired encodings, embedding and independent
interpreter execution of this smoke MicroMem. Canonical VCALLMS decoding/lifting
and bounded upload/xref discovery are separate frontend support. The offline
compiler emits experimental v4 blocks; see the
[offline contract](llvm-aot-backend.md#offline-vu0-upload-discovery-and-kernels).
The complete EE homebrew now executes reset/upload/start/readback through the restricted synchronous path described in [VU execution](vu-execution.md#synchronous-ee-upload-and-vu0-services).

### VU0 arithmetic extension

`tests/homebrew/homebrew-vu0/arithmetic/` is a group in the shared PS2DEV/DVP project,
shared serial startup and paired micro instructions. Its470 active pairs use 3760
bytes through E and its NOP slot, with no extra alignment pair. It covers vector arithmetic, x/y/z/w
broadcasts, scalar-I/LOI, masks, source/destination aliasing,
ADD/SUB/MUL/MADD/MSUB and their ACC forms, raw
MOVE/MR32/MFIR/MTIR,16-bit integer boundaries, VI00/VF00 constants and VI-based
negative/wrapping DataMem addresses. Earlier cases retain three NOP pairs between dependent VF/ACC results.
Compact cases additionally exercise automatic VF source waits, consecutive ACC
forwarding, dependent rotation, paired read/store and write-only mask replacement. Paired cases cover independent results, old-source capture, simultaneous stores,
whole-VF write arbitration and arithmetic with an integer transfer. I cases
check old/new values within and after LOI pairs. Outputs occupy qwords 16–107,
with additional store/load scratch at 250.

The 92-case independent `cases.hpp` table and LF `expected.txt` specify 368 raw 32
results. Each serial line prints case/lane actual and expected values before
comparison; then PASS/FAIL is printed and main returns the failure count. These
expectations are literal test data, not interpreter-generated values. Exactly
representable floating values and integers allow ordinary Play! comparison;
experimental special-encoding/flag policy is tested locally.

The interpreter directly consumes fresh `.bin` bytes without discovery. Native
O3 tests instead consume offline-discovered/guarded candidates from standalone
PS2 IR. They compare complete VU state and DataMem and test byte mismatch followed
by interpreter execution. Full EE upload/reset/start executes through the synchronous Runtime.

The prior 36-case fixture, before the paired extension, was checked with
Play!0.77-12-g83700b2c and passed 144/144 arithmetic
comparisons, printed `VU0 arithmetic PASS`, returned v0=0 and restored SP.
The old smoke was rerun and passed 4/4. Evidence is retained in each fixture's
`build/homebrew/<fixture>/play-validation-v1/{report.json,serial.txt,runtime.log}`.
Both owned processes were closed. The reference harness stops at serial_done
before KExit; this validates computation/upload/wait/serial observation, not the
reference kernel's exit lifecycle or physical PS2 conformance.

### VU0 control-flow extension

`tests/homebrew/homebrew-vu0/control/` is a group in the shared PS2DEV/DVP
project. Its446 pairs occupy 3568 bytes, covering B/BAL, all six integer conditional
branches with taken and untaken cases, backward loops, JR/JALR, link/return and
JALR source/link aliasing. Branch slots update VI values; one JR slot overwrites
the source VI after its target has been captured. NOP padding satisfies the
selected VI/VF dependency profile for the original cases. Three added cases
exercise an adjacent conditional old-value read, a five-write chain bounded to
four history steps, and a VF source wait that resolves the delayed observation.
The original called routines follow the original main region; a branch now
continues to the added checks and their final E pair.

Twenty independent cases write marker and delay-slot counters into DataMem
qwords 16–55. `cases.hpp`/`expected.txt` specify 160 literal raw 32 outputs. EE prints
every actual and expected lane before checking, then PASS/FAIL and the failure
count. Interpretation consumes fresh MicroMem directly; isolated native tests
combine its discovered blocks with the serial EE module in one object, use our
linker/loader, and compare full VU state, DataMem and retirement counts. Mixed
native/interpreter execution tests include changed source bytes, missing blocks,
captured-slot continuation and multiple contents at one entry. Separate integration tests execute the complete EE homebrew in ReEmotion.

The prior 17-case fixture was checked with Play!0.77-12-g83700b2c and matched 136/136 values,
printed `VU0 control PASS`, returned v0=0 and restored SP. Evidence is retained in
`build/homebrew/hello-reemotion-vu0-control/play-validation/{report.json,serial.txt,runtime.log}`.
The three newer VI-observation cases have local interpreter/native/EE regression
evidence only; no new Play! run was performed. The owned process was closed;
the harness stopped at serial_done before KExit.
This is reference control/computation/upload/serial evidence, not full hardware
pipeline or exit-lifecycle validation.

### VU0 integer and updating memory

`tests/homebrew/homebrew-vu0/memory/` provides a 2016-byte,
252-pair microprogram. It covers ILW/ILWR/ISW/ISWR, LQI/SQI/LQD/SQD and ISUBIU,
including raw low 16 loads, zero-extended stores, component masks, VI/VF constants,
upper-priority loads and pre-pair store sources. Literal expected results live in
`cases.hpp` and `expected.txt`; EE prints all 31 cases/124 actual and expected raw
lanes before PASS/FAIL and KExit. DataMem inputs occupy qwords 0–2, outputs 16–46
and scratch 250/251/255.

The edge cases use base 256 pre-decrementing to 255 and base 255 incrementing to 256;
these test DataMem boundary selection, not VI16 overflow. Synthetic tests use
empty masks to check VI16 overflow without accessing the unsupported VU1 window.
DVP cannot express an empty component mask with its mnemonic syntax, so the two
empty-mask pairs use literal independently specified lower/upper `.word` values.

The unified runner compares complete EE auto/IR serial output and isolated
native/interpreter state, DataMem and retirement through our linker and loader.
It keeps generated IR, objects, containers and serial output in the normal fixture
build directory. There is no new Play! or physical PS2 evidence for this fixture;
the historical reports below retain their original scope.

### VU0 upper selection and conversion

`tests/homebrew/homebrew-vu0/upper/` builds a 1344-byte,168-pair microprogram
with 28 cases/112 literal raw 32 results. Inputs occupy qwords 0–5 and outputs 16–43.
It covers ABS, MAX/MINI vector/broadcast/I forms, FTOI0/4/12/15, ITOF0/4/12/15,
OPMULA/OPMSUB, source/destination aliasing and masked destination preservation.
Raw selection and ABS cases include exponent 255 payloads, signed zeros and tiny
raw values; they exercise bit-preserving selection rather than host NaN behavior.
Exceptional arithmetic conversion is tested separately under the local numeric
profile. The serial report prints every actual/expected lane before PASS/FAIL
and KExit, using the existing startup and SIO helpers.

The unified runner rebuilds and packages the complete EE module, retaining
`ee-vu.{auto,native,interpreter}.serial.txt` and all LLVM/object modes. Independent package
tests compare complete state, DataMem and retirement, including a conversion in
a captured branch slot with a lower store of the old VF value. Historical Play!
reports do not cover this fixture; no new reference or physical PS2 run is claimed.

### VU0 Q and FDIV

`tests/homebrew/homebrew-vu0/q/` builds 149 active pairs/1192 bytes, plus
eight trailing alignment bytes in its1200-byte blob. Its20 cases
print 80 independently specified raw 32 actual/expected values plus PASS/FAIL and
KExit. Inputs occupy qwords 0–2 and results 16–35. Ordinary exactly representable
values cover all ten Q FMAC forms, selected DIV/SQRT/RSQRT components, immediate
old Q, paired WAITQ and next-producer publication, natural 7/13-step visibility,
component masks and simultaneous old VF capture. Special arithmetic/flag cases
remain local numeric-profile tests, distinct from hardware identity.

The unique runner rebuilds and packages the full EE module and runs auto/IR
plus all four LLVM/object modes and isolated native/interpreter state comparisons.
Generated artifacts and actual serial reports stay under the normal fixture build
directory. Q pending state persists across block/budget/engine boundaries;
StateV7/layout 7/container 3.11 are required. No new Play! run is claimed.

### VU0 flag observation

`tests/homebrew/homebrew-vu0/flags/` is a group in the shared PS2DEV/DVP project.
It uploads its raw MicroMem bytes, synchronously starts VU0 and prints 21 cases/
84 actual and literal expected raw 32 values through the EE serial path before
PASS/FAIL and KExit. It covers CLIP, all FC*/FM*/FS* operations, early/late flag
reads, accumulated clip history, paired setter priority and flag-check branch
bypass. `cases.hpp` and `expected.txt` define observations independently of the
execution core. The runner retains `ee-vu.{auto,native,interpreter}.serial.txt`, all-mode
LLVM/object files and the current container under the fixture's build directory.
This fixture has no new Play! or physical hardware execution evidence.

### VU0 random register

The `tests/homebrew/homebrew-vu0/transfers/` group validates the EE/VU
register interface separately: nine cases print 36 literal raw serial values.
LQC2/QMFC2/QMTC2/SQC2 move all 128 bits, test both interlocks, constants, aliases
and EE slots, then a short ADD microprogram consumes EE-preloaded VF1/VF2.
The runner retains the shared complete IR, all-mode objects, current container and serial
results under `build/homebrew/homebrew-vu0/`. See
[the owning transfer contract](vu-execution.md#ee-raw-quadword-transfers).
These local results are not new Play! or hardware evidence.

The random fixture remains as follows.

`tests/homebrew/homebrew-vu0/random/` uploads a standalone R instruction
program, explicitly sets a zero seed and prints 18 cases/72 actual and independently specified expected raw 32
values. RINIT/RXOR ignore sign/exponent; RGET/RNEXT cover both feedback taps,
zero seed, masked copies, VF00/empty-mask writes and whole-VF upper priority.
Paired upper writes also check that seeds use the old VF image. Inputs occupy
qword 0; outputs occupy 16–33. Each VF result has explicit NOP padding before
readback. A raw pair encodes empty-mask RNEXT without an assembler alias.

The unified runner retains full EE IR, all-mode LLVM/objects, the current
container and `ee-vu.{auto,native,interpreter}.serial.txt`. StateV7/layout 7/container 3.11
include raw 23 R and require older packages to be rebuilt. The reference source
comparison precedes implementation; no new Play! or hardware run is claimed.

### Play! reference execution

The earlier independent VU0 smoke and COP1 ELFs were run using installed Play! `0.77-12-g83700b2c`. The harness verified each loaded ELF and its file-backed bytes before resuming once, then stopped at `serial_done` before KExit. Both restored guest SP. Evidence is retained under each fixture's `build/homebrew/<fixture>/play-validation/` directory.

- VU0: all four actual lanes matched `(6,8,10,12)`, followed by `VU0 PASS`; v0=0. This validates this sample's reset, runtime upload, VCALLMS, completion wait and serial readback in Play!, not physical PS2 fidelity or a ReEmotion VU executor.
- COP1 initial run:32 of 33 reported comparisons matched. FCR0 alone returned `0x00002e30` rather than ReEmotion's selected synthetic `0x00002e00`; the guest printed `COP1 FAIL` and returned v0=1. This original evidence remains in `play-validation/`. At the user's request, the fixed FCR0 check was removed and the fixture rebuilt. All32 remaining comparisons then matched, including arithmetic saturation, accumulator results, FCSR checks, raw transfers and likely-branch annulment; the guest printed `COP1 PASS`, returned v0=0 and restored SP. Updated evidence is in `build/homebrew/hello-reemotion-cop1/play-validation-no-fcr0/`. No arithmetic expectations or ReEmotion identity implementation were changed.

For a separately requested manual run of the consolidated suite:

```sh
python3 tools/validate_serial_homebrew.py \
    --elf build/homebrew/homebrew-vu0/homebrew-vu0.elf \
    --client /tmp/playdebug.py \
    --expected-output tests/homebrew/homebrew-vu0/expected.txt \
    --output-dir build/homebrew/homebrew-vu0/play-validation
```

These are explicitly requested manual reference runs. The normal test runner does not launch Play!, and these breakpoints do not validate the reference kernel's KExit lifecycle.

### Build and test ownership

`python3 tests/run_tests.py` remains the only normal test entry. It builds serial, COP1 and the single eleven-group VU0 suite under `build/homebrew/`, lifts the COP1 module independently, and runs existing doctest executables plus CLI checks. Missing PS2DEV/DVP tools, failed builds or empty/relocatable microprogram bytes fail preparation. Host CMake only builds test executables.

COP1 tests run native and canonical IR with real serial/KExit providers in compatible/fast/accurate, compare complete output and final registers/control state, and test unknown/disabled access. A deliberately modified 1.0 input produces a wrong printed result before FAIL in both engines. CLI tests retain actual serial bytes in `build/homebrew/hello-reemotion-cop1/cop1.<profile>.<engine>.serial.txt`. These checks do not prove hardware floating-point fidelity.

```sh
python3 tests/run_tests.py
./build/reemotion-run build/homebrew/hello-reemotion-cop1/cop1.compatible.host.elf \
    --cop1 enabled --engine auto
./build/reemotion-run build/homebrew/hello-reemotion-cop1/cop1.compatible.host.elf \
    --cop1 enabled --engine interpreter
```

The standalone VU0 build requires `dvp-as` and `dvp-objcopy` from `$PS2DEV/dvp/bin`; its CMake project locates them explicitly. Do not add the PS2 projects to the host build or treat unsupported VU work as successful output.

## Graphical Hello ReEmotion

`tests/homebrew/hello-reemotion/` contains a standalone C++20 PS2 program. It uses SDL2 to display white `Hello ReEmotion!` text centered on a black background.

The program uses SDL2_test's embedded 8x8 bitmap font, scaled to 16x16 pixels on a 640x448 canvas. No external font or image files are required. SDL2main supplies the PS2 startup and driver initialization.

### Build

Set up the installed PS2DEV environment, including `PS2DEV`, `PS2SDK`, and the EE compiler on `PATH`. The SDL2, SDL2main, and SDL2_test static libraries must be installed in `$PS2SDK/ports`.

Run from the ReEmotion project root:

```sh
cmake -S tests/homebrew/hello-reemotion \
    -B build-homebrew/hello-reemotion \
    -DCMAKE_TOOLCHAIN_FILE="$PS2DEV/share/ps2dev.cmake" \
    -DCMAKE_PREFIX_PATH="$PS2SDK/ports" \
    -DCMAKE_BUILD_TYPE=Release
cmake --build build-homebrew/hello-reemotion --parallel
```

The output is `build-homebrew/hello-reemotion/hello-reemotion.elf`, with a linker map alongside it.

This project has its own CMake configuration and build directory. Configure it directly with the PS2DEV toolchain. The host ReEmotion CMake project does not add it as a subdirectory or link PS2 libraries.

### Validate with Play!

From the project root:

```sh
QT_QPA_PLATFORM=xcb Play \
    --remote-debug 127.0.0.1:28011 \
    --elf "$PWD/build-homebrew/hello-reemotion/hello-reemotion.elf"
```

Verify that the intended ELF is loaded and that the screen displays centered white text on black. The program also prints `hello-reemotion: first frame presented: Hello ReEmotion!` after presenting its first frame.

Remote debugger connections pause the VM during the handshake. Resume explicitly before waiting for rendering, and pause again before capturing the completed screen. Keep one client connection open for the validation session.

SDL2's [PS2 port notes](https://github.com/libsdl-org/SDL/blob/SDL2/docs/README-ps2.md) describe its startup and video behavior. Play! is used as an external validation tool.

## VU0 CCR fixture

`tests/homebrew/homebrew-vu0/ccr/` uses the shared PS2DEV/DVP build and
prints 16 scalar values plus 12 vector components through EE serial MMIO. It
checks VI widths, STATUS/MAC/CLIP, raw R/I/Q, CMSAR0 and a VCALLMSR branch
slot starting at byte 16. The microprogram returns VI and R values through
DataMem, and EE reads stopped TPC19. `cases.hpp` and `expected.txt` contain
independent literals. The unified runner builds/packages it and compares
auto/interpreter output. This is the tenth complete restricted EE/VU fixture;
no separate Python entry or new Play! validation is required.

## VU0 macro fixture

`tests/homebrew/homebrew-vu0/macro/` exercises the existing EE macro
classes VSUB/VIADD/VSQI/VISWR, VADD/VMUL/VMAX/VMINI/VISUB/VIAND/VIOR,
VMADD/VMSUB/VADDA/VSUBA/VMULA/VMADDA/VMSUBA and a
small E-terminated microprogram. All48 arithmetic/selection x/y/z/w broadcasts
are included, with distinct scalar lanes and independently specified results.
All22 I/Q consumers use I=2 and Q=4 to distinguish shared scalar reads.
VDIV/VSQRT/VRSQRT produce selected Q values, WAITQ observes completion and
VMULQ verifies subsequent consumption; raw Q/STATUS are printed before consumers.
ABS, all FTOI/ITOF scales, MOVE/MR32, OPMULA/OPMSUB and VNOP additionally
exercise raw patterns, overlapping rotation, preserved w and outer flags.
Integer immediate, raw VI/VF transfer, updating memory, random and CLIP cases
add 16-bit/address boundaries, discarded random writes and flag history.
It prints 480 vector components and 40 scalar
values through EE serial MMIO, then KExit.
Independent expectations check masks, aliasing sources, constant registers,
integer wrap, store increment/wrapping, flags, masked ACC chains, an EE slot and unchanged TPC
after a macro following micro completion. The single runner performs the
PS2DEV build, IR/lowering/linking, all-engine output comparison and all-mode
LLVM/object checks. Its artifacts live under the normal host build fixture
directory. No new Play! or hardware evidence is claimed.

## GS ceiling reference fixture

`tests/homebrew/gs-ceiling/` is a standalone PS2DEV experiment, separate from
the normal regression runner and from ReEmotion's pending GS implementation.
It renders at 640x448 with 140 untextured or 70 textured fullscreen sprites per
frame. Four cases cover alpha blending, texture sampling, GS integer blending,
and framebuffer masks with destination-alpha testing. These layer counts
approximate the GS nominal pixel ceilings at 60 Hz; they are not typical game
workloads. Textures are uploaded before measurement and fit in GS local memory.

From the product root, with the installed PS2DEV environment:

```sh
cmake -S tests/homebrew/gs-ceiling -B build/homebrew/gs-ceiling \
    -DCMAKE_TOOLCHAIN_FILE="$PS2DEV/share/ps2dev.cmake" \
    -DCMAKE_BUILD_TYPE=Release
cmake --build build/homebrew/gs-ceiling --parallel 8
QT_QPA_PLATFORM=xcb python3 tools/validate_gs_homebrew.py \
    --elf build/homebrew/gs-ceiling/gs-ceiling.elf \
    --client "$PLAY_DEBUG_CLIENT" \
    --output-dir build/homebrew/gs-ceiling/play-vulkan-reference
```

`PLAY_DEBUG_CLIENT` names the remote-debugger Python client used by the existing
serial reference tooling. The harness requires a graphical session and a Play!
build with that debugger. Choose a fresh output directory for each run. It owns
and terminates its Play! process, selects Vulkan and keeps frame limiting enabled.
It verifies loaded ELF bytes, all 640x448 RGBA and Z pixels against independent
calculations, return value and restored stack at the pre-KExit checkpoint.

EE code records 60 samples per case using COP0 Count: DMA submission/completion,
subsequent FINISH polling, and subsequent VSync waiting. It calibrates Count
against VBlank, then prints min/average/max and all 240 samples directly to serial.
Debugger pauses and GS readback occur outside the measured guest intervals.
Host elapsed time includes whole-VM execution and pacing, not just GPU rendering.

The retained `build/homebrew/gs-ceiling/play-vulkan-texel-centers/` run passed
all four color/depth comparisons with zero mismatches and emitted 240 samples.
However, every sample reported 3 DMA ticks and 2 FINISH ticks regardless of case.
The inspected Play! revision sets FINISH during command handling and adjusts
Count on reads; these observations cannot measure physical GS throughput or
validate the paper ceilings. Physical PS2 execution has not been validated.

Rendering correctness also does not establish gameplay timing equivalence.
Games can retain deliberate slowdown through their own logic, or slow their
updates when emulated EE/VU work misses a refresh. The inspected PCSX2 revision
models GIF packet timing and FINISH path conditions, but those mechanisms do not
account for raster cost per shaded pixel. Neither reference establishes the
original GS overload slowdown curve. Matching a final framebuffer alone cannot
establish matching update cadence, input response or difficulty. Compare those
against hardware with fixed input and scene progression; host GPU saturation
is not a substitute for guest device timing. See the
source index.

## Box2D EE/GS reference fixture

[`tests/homebrew/box2d-ps2/`](../tests/homebrew/box2d-ps2/) ports the
pinned Box2D3.1.1 library to PS2DEV, using scalar C17, one worker, standard SDK
allocation/atomics and an EE Count timer. The standalone ELF combines real
collision/solver work with 640x448 GS drawing. It compares 64/128/256-body worlds
with and without rendering at identical fixed steps, prints 360 raw timing and
state samples to serial, and verifies allocation cleanup.

The manual Play! Vulkan run passed the free-fall/contact smoke checks, all six
cases, paired per-frame state hashes/final states and GS framebuffer coverage
checks. The optional Clang host build supplies a separate physics comparison;
small cross-ISA floating-point differences are retained in its report. Default
frame limiting remains enabled. This fixture is outside the normal runner and
does not establish physical PS2, RK3566 or ReEmotion execution/performance.
Build, library installation, validation commands and limits are in the fixture
README; evidence is under `build/homebrew/box2d-ps2/play-vulkan-validated/`.

The separate native RK3566 benchmark
shares this fixture's scalar physics source, compiles it directly with
Clang-O3 for Cortex-A55, and combines it with 640x448 offscreen Vulkan drawing.
The 256-body target run measured 1.152 ms mean physics-only and 2.445 ms mean
combined frame cost, with 2.669 ms combined P95. This is an optimistic native
baseline for the AOT direction, without translated EE or GS command-processing
overhead. It runs without an emulator and does not change the reference
fixture's validation scope.
