# Development Guide

<a id="development-guide"></a>

ReEmotion is written in C++20 and built with CMake and Clang, with C++ exceptions and RTTI disabled (`-fno-exceptions -fno-rtti`). Python 3 (standard library only) drives automated tests and development utilities.

Development follows an incremental, contract-driven approach: build small runnable increments, verify them against literal state/output checks, and document explicit implementation boundaries.

## Documentation Hygiene Policy

Keep all repository documentation free of calendar dates and personal environment details — including user-specific paths, private contact details, personal remote-desktop details, and private network endpoints. Use repository-relative paths or environment variables (`$PS2DEV`, `$PS2SDK`, `$RK3566_SYSROOT`) in examples. Technical versions, pinned public upstream commit hashes, and generic loopback examples are appropriate.

## Requirements

<a id="requirements"></a>

- **Clang / `clang++`** with C++20 support and the GNU-style driver (including Apple Clang). GCC, MSVC, and `clang-cl` are rejected during host configuration.
- **LLVM 21.x**: development libraries, CMake package, `clang`, `opt`, `llvm-readelf`, and `llvm-objdump` with both `X86` and `AArch64` targets (required by the offline compiler; set `LLVM_DIR` if not discovered via `llvm-config-21` / `llvm-config`).
- **`xxd`**: required by CMake for binary-to-C array generation even when tests are disabled (`-DREEMOTION_XXD=/path/to/xxd` overrides discovery).
- **CMake 3.20+** and a supported build tool (Make or Ninja).
- **Vulkan shader tools**: `glslangValidator` and `spirv-val` (`-DREEMOTION_GLSLANG=...` / `-DREEMOTION_SPIRV_VAL=...`).
- **Host graphics & CPU**:
  - Host CPU with hardware AES support (required by vendored GxHash128 EE source verification; serialized checksums remain CRC32C).
  - Vulkan loader and a hardware graphics driver supporting rasterization-order color attachment access or fragment shader pixel interlock, plus integer storage images (no automatic software ICD selection). SDL loads Vulkan entrypoints dynamically.
  - Linux X11 and Xext development packages for the static host SDL2 build.
- **Pinned `FetchContent` dependencies** (each supports `-DFETCHCONTENT_SOURCE_DIR_<NAME>=...` for offline builds):
  - `SDL2` `2.32.10` (built statically; separate from the PS2DEV guest SDL port)
  - `Vulkan-Headers` `v1.3.290`
  - `spdlog` `1.17.0` (static, bundled `fmt`, built with `-fno-exceptions -fno-rtti`)
  - `google/crc32c` `1.1.2`
  - `ETL` `20.49.0` (private bounded host containers)
  - `doctest` `v2.4.12` (fetched only when `REEMOTION_BUILD_TESTS=ON`)
- **Automated tests (optional)**:
  - **Python 3** (standard library only).
  - **PS2DEV / PS2SDK**: export `PS2DEV` and `PS2SDK` with EE/IOP toolchains, `mipsel-none-elf-as`, `mipsel-none-elf-ld`, `ps2-irxgen`, and `$PS2DEV/share/ps2dev.cmake` present. When rebuilding PS2SDK from source, build serially (`make -j1 release`) to avoid parallel LTO object truncation.

## Configure and Build

From the repository root:

```sh
# Debug build (includes doctest test executables by default)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel

# Release build without tests
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DREEMOTION_BUILD_TESTS=OFF
cmake --build build-release --parallel
```

A fresh configuration automatically prefers `clang-21` / `clang` and `clang++-21` / `clang++`. To select a specific toolchain, pass `-DCMAKE_C_COMPILER=...` and `-DCMAKE_CXX_COMPILER=...`. When switching an existing build directory from another compiler, run `cmake --fresh`.

| CMake Option | Default | Effect |
| --- | --- | --- |
| `REEMOTION_BUILD_TESTS` | `ON` | Build C++ doctest test executables |
| `REEMOTION_ENABLE_PROFILING` | `OFF` | Compile binary timestamp traces (`REPROF04`), GS attribution, and owner profiling hooks |
| `REEMOTION_ENABLE_SANITIZERS` | `OFF` | Enable `-fsanitize=address,undefined -fno-omit-frame-pointer` on host targets |
| `REEMOTION_ENABLE_TSAN` | `OFF` | Enable `-fsanitize=thread -fno-omit-frame-pointer` on host targets and static SDL2 (mutually exclusive with ASan/UBSan) |

## Directory Layout

```text
ReEmotion/
├── CMakeLists.txt
├── cmake/                # Compiler policy, LLVM discovery, FetchContent dependencies
├── include/reemotion/    # Project headers, organized by component
├── src/
│   ├── driver/           # Reusable CLI workflow libraries
│   ├── support/          # File I/O, logging, coroutine scheduler, profiling, crash diagnostics
│   ├── ps2/              # Guest state definitions and EE/VU/IRX decoders
│   ├── runtime/          # Machine execution, HLE kernel, devices, IOP, IPU, SPU2
│   ├── host/             # SDL2 window, keyboard input, execution-thread lifecycle
│   ├── gs/               # GIF decoding, transport, Vulkan rendering, and GLSL shaders
│   ├── interpreter/      # EE, IOP, and VU interpreters
│   ├── ir/               # Canonical PS2/IOP IR, verification, and wire serialization
│   ├── aot/              # Offline LLVM lowering, passes, stub bitcode templates, host linker
│   │   ├── passes/       # Custom PS2-specific LLVM optimization and semantic passes
│   │   └── stub/         # C bitcode templates and shared validation helpers
│   ├── loader/           # Host ELF package validation, mapping, and relocation
│   └── platform/         # Host memory mapping and architecture-specific fibers
├── tools/                # Thin CLI entry points (aot, run, disasm, elf-info, stub-prepare)
├── tests/                # run_tests.py, C++ doctest suites, PS2 homebrew fixtures
├── third_party/          # Vendored libraries and retained license notices
└── doc/                  # Active specs, pending roadmaps, assets, and archive
```

Keep executable entry points in `tools/<name>/main.cpp` (offline stages share `tools/aot/`): executables parse `argv`, report usage, and invoke reusable libraries under `include/reemotion/driver/` with structured options and explicit streams.

| Executable | Workflow Library | Core Dependency |
| --- | --- | --- |
| `reemotion-elf-info` | `reemotion_elf_info_driver` | `reemotion_elf` |
| `reemotion-disasm` | `reemotion_disasm_driver` | `reemotion_elf`, `reemotion_ee_decode` |
| `reemotion-aot ir` / `reemotion-ir` | `reemotion_ir_driver` | `reemotion_ir` |
| `reemotion-aot lower` / `reemotion-lower` | `reemotion_lower_driver` | `reemotion_llvm_lowering` |
| `reemotion-aot link` / `reemotion-link` | `reemotion_link_driver` | `reemotion_host_linker` |
| `reemotion-run` | `reemotion_run_driver` | `reemotion_serial_runtime` |
| `reemotion-stub-prepare` | `reemotion_stub_preparation` | `reemotion_stub_template` |

## Unified Offline Executable

<a id="unified-offline-executable"></a>

`reemotion-aot` is the unified offline compiler executable:

```sh
reemotion-aot ir input.elf --emit-binary module.ps2ir --no-data
reemotion-aot lower module.ps2ir --opt O3 --emit objects --output module.objects
reemotion-aot link module.objects --output module.host.elf
```

`reemotion-ir`, `reemotion-lower`, and `reemotion-link` are relative symlinks to `reemotion-aot` dispatching on `argv[0]`. Keep alias paths intact when invoking subprocesses. `reemotion-run` remains completely separate and links no LLVM libraries.

## Offline PS2 IR Lifting & Analysis

<a id="offline-ps2-ir-lifting"></a>

`reemotion_ir` (`include/reemotion/ir/ps2_ir.hpp`) provides `lift_instruction`, `lift_image`, `lift_elf`, `verify_module`, `format_module`, `serialize_module`, `parse_module`, and `read_module` with no LLVM dependency.

- Default output is deterministic text; `--format json` emits JSON; `--emit-binary` emits verified little-endian wire 3.0/3.1 (`--no-data` omits initialized byte rows in text inspection only).
- `reemotion-aot ir --load-ir module.ps2ir` inspects a previously emitted binary module without requiring the source ELF.
- Exit codes: `0` success, `1` input/lifting/verification/write failure, `2` usage error.

### Offline Analysis

<a id="offline-analysis"></a>

- Lifting, CRC32C calculation, local verification, VU0 discovery, raw LLVM construction, and mandatory semantic passes execute serially.
- After region partitioning, `lower --threads N` controls bounded parallel pre-link optimization and ThinLTO backend workers (`0` selects available physical cores; `1` is serial). Combined ThinLTO index analysis remains serial. See [partitioned compiler concurrency](llvm-aot-backend.md#partitioned-compiler-concurrency).
- VU0 upload discovery uses bounded analysis budgets (default 524,288 steps) and exact byte deduplication. Offline VU1 discovery has been removed; VU1 executes current runtime uploads via its interpreter.

## Offline Container Choices

<a id="offline-container-choices"></a>

The private `reemotion_compiler_adt` target exposes LLVM headers and ADT containers strictly to offline compiler components. Public headers, shared IR, interpreters, Runtime, and C stubs retain standard/project types so `reemotion-run` stays free of LLVM dependencies.

- Use `DenseMap` / `DenseSet` for lookup-only compiler facts (widen 32-bit guest keys to 64 bits because LLVM reserves empty/tombstone sentinels; reserve known capacities and never hold references across insertions).
- Use `MapVector` for insertion-ordered grouping and `SmallVector` (inline capacities 8/16) for short LLVM argument/call lists.
- Keep ordered standard containers (`std::map` / `std::set`) wherever ordering controls budgets, diagnostics, linker GOT/import layouts, or relocation checks.

## LLVM Context Template Generation

CMake compiles `src/aot/stub/ee_context_stub.c` and package memory helpers with Clang 21 (`-DREEMOTION_BITCODE_CLANG=...` overrides), normalizes them via `reemotion-stub-prepare` into a target-unbound `portable64-le-v1` template, and embeds the bitcode via `xxd`. Lowering loads these embedded bytes into an independent `llvm::Module`, installs the chosen target triple/DataLayout (`x86_64` or `aarch64`), validates struct sizes/offsets against `include/reemotion/runtime/abi_constants.h`, and links them before optimization.

### Stub and Lowering Responsibilities

<a id="stub-and-lowering-responsibilities"></a>

All auxiliary methods executed by generated native code must live in C stub sources under `src/aot/stub/` (entry validation, context cloning/publication, memory mapping and access checks, quota consumption, Runtime request/reply handling, and numeric helpers). Lowering calls these template helpers rather than hand-building their logic with `llvm::IRBuilder`.

- Lowering owns guest instruction semantics, operand selection, guest control-flow construction, opcode/cost metadata, and helper call placement.
- Mandatory semantic passes (`EeQuotaPass`, `IopQuotaPass`, `EeSyscallSpecializationPass`, `EeCodeGuardPass`) run before generic optimization; `EeMemoryPass` and `EeQuotaFastPathPass` run at `O2`/`O3`; `EeVectorCallPass` runs post-optimization.
- Use `reemotion-aot lower --emit aot-llvm` or `--emit stub-llvm` to inspect guest IR and stub IR separately before object emission.

## Shared ABI Constants & Error Handling

- `include/reemotion/runtime/abi_constants.h` owns all published C/C++ ABI layout IDs, struct sizes, alignments, and synchronous Runtime status codes. Always allocate with `sizeof` and derive offsets with `offsetof`.
- All host targets inherit `reemotion_options` (`-std=c++20 -fno-exceptions -fno-rtti`). Do not use `throw`/`catch`, `dynamic_cast`, `typeid`, or throwing container accessors.
- `include/reemotion/support/result.hpp` defines `[[nodiscard]] Result<T, E = Error>` (tagged-variant storage, zero heap overhead, explicit error propagation via `return failure(std::move(result).take_error())`). Recoverable I/O and validation errors return `Result`; wrong-alternative access aborts with a diagnostic.

## Fixed-Capacity Host Communication

<a id="fixed-capacity-host-communication"></a>

- **`support::SpscRingBuffer<T, Capacity>`**: Nonblocking, inline-storage single-producer/single-consumer FIFO (power-of-two capacity ≥ 2, acquire/release synchronization, 64-byte endpoint isolation, zero hot-path allocation). Used by the ordered GS and VIF1/VU1 transports.
- **`support::MpscRingBuffer<T, Capacity>`**: Multi-producer/single-consumer fixed FIFO using CAS slot reservation and per-slot sequence publication. Because a paused producer can temporarily block consumption at an unpublished head, `try_pop == false` does not imply all senders are idle.
- **`support::LatestSnapshot<T>`**: Lock-free, allocation-free three-buffer mailbox for single-publisher/single-reader state transfer (used by SDL to publish keyboard/pad snapshots to the EE/IOP worker without overwriting a reader's front buffer). Never send stop/cancel requests through a coalescing snapshot.
- **ETL fixed containers (`reemotion_fixed_containers`)**: Private `etl::deque` and fixed `std::array`/`std::optional` tables bound thread/semaphore waiter storage without per-waiter heap allocations.
- **Support Coroutine Scheduler (`runtime-tasks.md`)**: Provides thread-safe `post`, one-round `poll`, `run_until_complete`, monotonic sleep, and bounded SPSC/MPSC Channels. SDL polls one main-thread GS coroutine per loop iteration; the EE worker drives Runtime startup and funding/idle waits on its own scheduler.
- **Thread Ownership**: Main thread owns SDL/Vulkan GS; EE/IOP worker owns EE, cooperative IOP/SIF, IPU/DMA3/4, and SPU2; VIF1/VU1 worker owns VIF1 and VU1; the fourth core role is reserved. No automatic CPU affinity pinning is applied.

## Logging & Crash Diagnostics

- **Host logging (`reemotion_logging`)**: Static `spdlog` 1.17.0 (async bounded queue, no exceptions/RTTI). CLI tools accept `--log-level <level>` and `--log-dir <directory>` (default logs under `build/logs/` when run via the test runner).
- **Fatal-signal diagnostics (`crash-diagnostics.md`)**: Pre-opened per-session crash reports with guarded alternate stacks and async-signal-safe output (no `spdlog`, `malloc`, or dynamic unwinding in signal handlers). Initialize alternate stacks on any new application-owned execution thread before starting work.

## Source Formatting & Comment Coverage

Use `clang-format` 21.x with the repository `.clang-format` (`BasedOnStyle: LLVM`) on project-owned C/C++ sources only:

```sh
# Format owned sources
rg --files include src tools tests -g '*.h' -g '*.hpp' -g '*.c' -g '*.cpp' \
  -g '*.cc' -g '*.cxx' -g '*.inc' | xargs -r clang-format -i --style=file

# Check formatting without modifying files
rg --files include src tools tests -g '*.h' -g '*.hpp' -g '*.c' -g '*.cpp' \
  -g '*.cc' -g '*.cxx' -g '*.inc' | xargs -r clang-format --dry-run --Werror --style=file
```

To report core C/C++ comment density under `include/` and `src/` (excluding `driver/`, `tools/`, and `tests/`):

```sh
python3 tools/comment_coverage.py --files
```

## Automated Tests

<a id="automated-tests"></a>

`tests/run_tests.py` is the single build-and-test entry point (CMake builds targets and exports manifests; it does not register CTest). The runner disables core dumps for expected negative-abort tests, builds host targets and standalone PS2DEV homebrew fixtures, and executes doctest and Python `unittest` groups in parallel across available CPUs (writing per-group logs and `parallel.json` under `build/test-results/`).

```sh
# Full test suite (Debug)
python3 tests/run_tests.py --build-dir build --config Debug --jobs 8

# Frontend only (ELF, decoder, IR — excludes LLVM lowering/native execution)
python3 tests/run_tests.py --suite frontend --jobs 8

# Filtered unit subset or serial execution
python3 tests/run_tests.py --config Debug --jobs 8 --suite unit -k GsModuleTests
python3 tests/run_tests.py --config Debug --jobs 8 --suite unit --disable-parallel

# Targeted ThreadSanitizer concurrency checks (host/SDL & parallel compiler; no PS2DEV needed)
python3 tests/run_tests.py --tsan --jobs 8
```

- `--jobs` controls CMake build parallelism; test worker concurrency defaults to available CPUs (respecting affinity and cgroup v2 quotas) unless `--disable-parallel` is passed.
- Ordinary fixture AOT compilation uses `--opt O3 --threads 1`; parallel-compiler tests explicitly reserve multi-core slots.

### Arithmetic Homebrew Fixtures

<a id="arithmetic-homebrew-fixtures"></a>

Organize integration homebrews by subsystem, with one executable per suite (`tests/homebrew/homebrew-vu0/`, `tests/homebrew/homebrew-cop1/`, `tests/homebrew/homebrew-gs/`, `tests/homebrew/homebrew-iop/`, `tests/homebrew/homebrew-pss/`). Each suite prints independently specified expected vs. actual raw values over serial and exits with an accumulated failure count via `KExit`. Both `auto` (native AOT) and `interpreter` engines are validated against the same independent contract.

### Kernel Helper and INTC Startup Coverage

<a id="kernel-helper-and-intc-startup-coverage"></a>

The CRT0 startup fixture validates INTC/DMAC handler registration and removal, mask changes, kernel `Copy` upload, `GetEntryAddress`, COP0 defaults, user/kernel segment eligibility (`cop0.md`), and restricted scalar kernel helper execution on uploaded bytes (`aot-runtime-abi.md`).

### SDK CMD and RPC Fixture

<a id="sdk-cmd-and-rpc-fixture"></a>

`tests/homebrew/hello-reemotion-sif-rpc` links SDK CRT0, kernel, and SIF CMD/RPC code against an explicit synchronous test peer (`SerialOptions.sif_peer` / `SerialOptions.sif1`) to verify `SET_SREG`, `RPCINIT`, `RPC_BIND`, `RPC_CALL`, deterministic clock cancellation, and full GPR/cost parity across canonical IR, interpreter, and native `auto` execution. Product CLI runs bind the real IOP peer by default (`--iop disabled` opts out).

## AArch64 / RK3566 Cross-Compilation Notes

A minimal AArch64 userspace sysroot (glibc headers/startup objects, AArch64 SDL2, Vulkan, and Mali/Mesa EGL/GLES headers) can be pointed to via an environment variable such as `$RK3566_SYSROOT` and a CMake Clang toolchain file. ReEmotion host C/C++ compilation always requires Clang even when cross-compiling against a GCC-built glibc sysroot. Current AArch64 compilation checks verify object generation and cross-target builds; on-device RK3566 Runtime and Vulkan execution remain separate validation work.
