# ReEmotion

ReEmotion is an independent ahead-of-time (AOT) recompiler designed to **natively run PlayStation 2 games**, with low-power **AArch64 devices** (such as **RK3566** handhelds and SBCs) in mind.

Rather than relying on on-the-fly JIT compilation on a constrained device, ReEmotion compiles PS2 games and homebrew **ahead of time** using an offline **LLVM** compiler into native host executables, with **no LLVM dependency** when running. It also includes a built-in high-level OS layer (no PS2 BIOS dump required), a hardware Vulkan graphics backend, and an interpreter fallback that automatically records newly discovered dynamic code for later recompilation.

## How It Works

![How ReEmotion Works: Offline AOT Compilation and Lightweight Runtime](doc/assets/aot-pipeline.svg)

1. **Offline AOT Compiler (`reemotion-aot`)**:
   - **`ir`** — Reads a PS2 executable (or ISO disc image, overlays, and IOP modules) and lifts PS2 instructions into a portable intermediate representation (`*.ps2ir`).
   - **`lower`** — Uses LLVM to optimize and compile the code into native `x86_64` or `aarch64` machine code.
   - **`link`** — Bundles the compiled code into a single runnable host package (`*.host.elf`).
2. **Lightweight Runtime (`reemotion-run`)**:
   - Has **no LLVM dependency** and runs the compiled host package directly.
   - Before entering pre-compiled native code, it checks that the live PS2 memory still matches what was compiled. If a game loads new or modified code at runtime, it seamlessly falls back to the built-in interpreter.
3. **Dynamic Code Capture**:
   - Any uncompiled PS2 code reached by the interpreter is automatically saved beside the package, so the next offline AOT build can pick it up and compile it natively too.

### Custom LLVM Optimization Passes

On top of standard LLVM `-O2`/`-O3` optimizations, ReEmotion runs a suite of PS2-specific LLVM passes in [`src/aot/passes/`](src/aot/passes/) tailored for ahead-of-time native execution performance:

| Optimization Pass | What It Does |
| --- | --- |
| **Memory Access Specialization** | Proves constant and bounded memory addresses against the PS2 memory map, replacing dynamic address-translation helpers with direct native loads and stores. |
| **Code-Page Guard Specialization** | Specializes self-modifying/overlay code checks per page range so hot code avoids redundant validation overhead. |
| **Indirect Branch & Return Prediction** | Discovers likely indirect jump targets and function return sites ahead of time, keeping control flow inside native code instead of falling back to a generic dispatcher. |
| **Thread Entry Discovery** | Traces startup code to discover guest thread entry points ahead of time so spawned PS2 threads run compiled native code immediately. |
| **Syscall Specialization** | Resolves constant PS2 syscall IDs via dataflow analysis and replaces generic syscall dispatch with direct calls to specialized HLE handlers. |
| **Integer Instruction Specialization** | Specializes EE integer multiply/divide and `HI`/`LO` register sequences into cleaner inline LLVM IR. |
| **Passive Wait-Loop Acceleration** | Detects provably passive hardware polling loops (VBlank, interrupt, and IPU busy-waits) and advances device events directly instead of spinning the host CPU. |
| **Bitstream Refill Recognition** | Recognizes hot bitstream-refill loops used in media decoding and lowers them to a fast native helper while preserving cycle accounting. |
| **Compile-Time Cycle Budgeting** | Pre-computes block-level EE/IOP cycle costs at compile time and splits budget checks into an inlineable fast path and a cold boundary path. |
| **Vector-Register Call Preservation** | Generates vector-preserving wrappers for cold guard calls inside hot loops on `x86_64` and `aarch64`, avoiding unnecessary SIMD register spills. |

## Runtime Architecture

![Multi-Thread Architecture Designed for Quad-Core SoCs](doc/assets/runtime-architecture.svg)

ReEmotion splits PS2 execution across dedicated threads designed to fit comfortably on a quad-core processor:

- **Core 1 — Display & Input (Main Thread)**: Runs the SDL2 window, keyboard-to-DualShock 2 input, PS2 graphics command decoding, and hardware Vulkan rendering with deinterlacing.
- **Core 2 — Main CPU & System**: Runs the PlayStation 2 Emotion Engine (EE), the built-in HLE OS (no BIOS file needed), the I/O Processor (IOP), ISO9660 disc loading, memory cards, MPEG video decoding, and SPU2 audio output via SDL2.
- **Core 3 — Vector Unit (VU1)**: Runs the VIF1 geometry stream parser and VU1 vector processor in parallel on its own thread.
- **Core 4 — Reserved**: Kept open for future expansion (video and audio currently run on Core 2).

## Current Status

ReEmotion is under active development. It already runs homebrew and reaches interactive menus, dialogue scenes, and video cutscenes in tested titles, but it is **not yet ready to run the full commercial PS2 library**.

| Component | What Works Today | Still in Progress |
| --- | --- | --- |
| **Main CPU (EE)** | Offline AOT compilation, interpreter fallback, overlays, and automatic capture of uncompiled dynamic code | Full dynamic memory mapping (TLB), full hardware exceptions, JIT for dynamically generated code |
| **OS & BIOS (HLE)** | Direct game/homebrew startup with built-in OS services, threads, timers, and callbacks — no PS2 BIOS required | Broader OS/kernel edge cases and additional system services |
| **I/O Processor (IOP)** | Offline AOT + R3000A interpreter, real PS2 IRX driver loading, EE/IOP RPC communication | Original IOP kernel boot, broader proprietary driver/hardware coverage |
| **Vector Units (VU0 / VU1)** | VU0 interpreter + AOT compilation; independent VU1 worker thread with geometry streaming | Cycle-accurate VU/graphics timing, lightweight VU JIT |
| **Graphics (GS / Vulkan)** | Hardware Vulkan renderer with textures, palettes, depth buffers, and deinterlacing | Software renderer, hardware-exact edge cases, wide game compatibility |
| **Discs & Memory Cards** | Read-only ISO9660 disc images (`--iso`), two 8 MiB PCSX2-compatible memory cards (`Mcd001.ps2`, `Mcd002.ps2`) | Full physical disc / TOC support, additional peripherals |
| **Input, Video & Audio** | DualShock 2 keyboard input, MPEG video playback, SPU2 audio via SDL2, pause/resume | Complete SPU2 effects/features, hardware timing precision, full-speed video target |
| **Platforms** | Tested and validated on Linux `x86_64`; `aarch64` AOT code generation | On-device RK3566 runtime testing and performance tuning |

## Requirements

- **Compiler**: Clang / `clang++` with C++20 support (GCC, MSVC, and `clang-cl` are not supported for host builds).
- **LLVM**: LLVM development libraries and tools (`clang`, `opt`, `llvm-readelf`, `llvm-objdump`) with `X86` and `AArch64` targets enabled (needed only for the offline compiler).
- **Build Tools**: CMake 3.20+, Make or Ninja, `xxd`, `glslangValidator`, and `spirv-val`.
- **Graphics & Host OS**:
  - A hardware Vulkan driver (no software renderer fallback) and Linux X11/Xext development headers.
  - A host CPU with hardware AES support.
- **Other Libraries**: SDL2, Vulkan-Headers, spdlog, crc32c, ETL, and doctest are automatically fetched by CMake (see [`cmake/ReEmotionDependencies.cmake`](cmake/ReEmotionDependencies.cmake) and component CMake files for pinned versions).
- **Optional (for running tests)**: Python 3 and a PS2DEV / PS2SDK toolchain (`PS2DEV` and `PS2SDK` set in your environment).

## Building

From the repository root:

```sh
# Standard Debug build (includes unit test executables)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel

# Optimized Release build without tests
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DREEMOTION_BUILD_TESTS=OFF
cmake --build build-release --parallel
```

Common CMake options:

| Option | Default | Description |
| --- | --- | --- |
| `REEMOTION_BUILD_TESTS` | `ON` | Build C++ test executables |
| `REEMOTION_ENABLE_PROFILING` | `OFF` | Enable performance profiling and timestamp traces |
| `REEMOTION_ENABLE_SANITIZERS` | `OFF` | Enable AddressSanitizer and UndefinedBehaviorSanitizer |
| `REEMOTION_ENABLE_TSAN` | `OFF` | Enable ThreadSanitizer (mutually exclusive with ASan/UBSan) |

## Quick Start: Compile & Run

### 1. Compile a PS2 Executable Offline

```sh
# Lift the PS2 ELF (or pass --iso for a disc image) into portable IR
./build/reemotion-aot ir game.elf --emit-binary game.ps2ir --no-data

# Compile to native host code (use --target aarch64 for ARM64)
./build/reemotion-aot lower game.ps2ir --opt O3 --target x86_64 --emit objects --output game.objects

# Link into a single runnable package
./build/reemotion-aot link game.objects --output game.host.elf
```

### 2. Run It

```sh
# Launch in a Vulkan/SDL2 window with an ISO disc and save-data folder
./build/reemotion-run game.host.elf --window --iso disc.iso --data-dir ./data
```

Useful `reemotion-run` options:
- `--window` — Open an interactive display window (can also be run without a package to test the window).
- `--engine auto|interpreter` — Run pre-compiled native code with interpreter fallback (`auto`, default), or force the interpreter (`interpreter`).
- `--iso <disc.iso>` — Mount a PS2 ISO disc image.
- `--data-dir <dir>` — Directory for host files and memory cards (`Mcd001.ps2`, `Mcd002.ps2`; defaults to `data`).
- `--no-audio` — Mute / disable host audio output.
- `-- <args...>` — Forward command-line arguments to the PS2 program.

Two small inspection utilities are also built alongside the compiler and runtime: `reemotion-elf-info` (inspect PS2 ELF headers) and `reemotion-disasm` (disassemble PS2 instructions).

## Running Tests

All automated tests run through a single Python script, `tests/run_tests.py`, which builds host binaries, compiles the included PS2 homebrew test fixtures, and runs the test suite in parallel:

```sh
# Run the full test suite
python3 tests/run_tests.py --build-dir build --config Debug --jobs 8

# Run a specific test group by name
python3 tests/run_tests.py --config Debug --jobs 8 --suite unit -k GsModuleTests

# Run host/compiler thread-safety checks under ThreadSanitizer (no PS2DEV required)
python3 tests/run_tests.py --tsan --jobs 8
```

## Repository Overview

```text
ReEmotion/
├── CMakeLists.txt
├── cmake/                # Build configuration and third-party dependency setup
├── include/reemotion/    # Public headers
├── src/
│   ├── aot/              # Offline LLVM compiler and package linker
│   ├── driver/           # Shared logic behind CLI tools
│   ├── gs/               # Graphics Synthesizer decoder, Vulkan renderer & shaders
│   ├── host/             # SDL2 window, keyboard input & thread lifecycle
│   ├── interpreter/      # EE, IOP, and VU interpreters
│   ├── ir/               # Portable intermediate representation (IR)
│   ├── loader/           # Compiled package loader
│   ├── platform/         # Architecture-specific low-level helpers
│   ├── ps2/              # PS2 CPU/VU state definitions & decoders
│   ├── runtime/          # HLE OS, devices, IOP, disc, memory cards, video & audio
│   └── support/          # Logging, file I/O, profiling, crash diagnostics
├── tools/                # Command-line executables (reemotion-aot, reemotion-run, etc.)
├── tests/                # Test runner, C++ unit tests & PS2 homebrew fixtures
└── third_party/          # Vendored libraries & license notices
```

## License

ReEmotion is licensed under the [MIT License](LICENSE).

Vendored third-party libraries (LZ4, GxHash, and BSD-licensed Play! ISO9660/SPU2/IPU subsets) retain their respective licenses; see [third_party/README.md](third_party/README.md) for details.
