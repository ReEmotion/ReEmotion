# ReEmotion Documentation

This directory holds the active design contracts, ABI specifications, developer guides, and open roadmaps for ReEmotion.

- Current product packages use **container 3.29** only. Offline IR modules use **PS2 IR wire 3.0** (or **3.1** when carrying source identity, capture, or relative-binding metadata).
- Runtime contains no executable IR and has no LLVM dependency.
- All specifications below separate implemented functionality from remaining work and hardware/compatibility boundaries.

## Core Guides & Overview

- [Development Guide](development.md): Clang/CMake build requirements, directory layout, unified `reemotion-aot` CLI, host communication primitives, sanitizers, formatting, logging, and the `tests/run_tests.py` test runner.
- [Game-Startup Roadmap & Four-Core Target](pending/game-startup.md): Current capabilities, reached gameplay/playback milestones, open blockers, and multi-owner execution direction.
- [Pending Work Index](pending/README.md): Remaining deferred scopes (dynamic TLB, broader dynamic code, broader IOP devices, and optional EE BOOST mode).
- [Homebrew & Reference Evidence](homebrew.md): Serial, graphical, arithmetic, and external reference fixtures.
- [Vendored Third-Party Notices](../third_party/README.md): Retained licenses and integration boundaries for LZ4, GxHash, and Play! ISO9660/SPU2/IPU subsets.

## Offline AOT, IR & Packaging

- [PS2 IR](ps2-ir.md): Canonical EE/VU IR semantics, stable opcode IDs, wire format, and frontend validation.
- [LLVM AOT Backend](llvm-aot-backend.md): Restricted EE lowering, private region ABI, custom LLVM Passes (memory, syscall, wait-loop, quota fast/slow, bounded SSA, vector call preservation), VU0 blocks, and partitioned EE/IOP object generation.
- [Bounded EE SSA Regions](ee-ssa-regions.md): Adopted loop-local SSA regions, bounded typed payloads, and localized working contexts.
- [EE Vector-Call Pass](ee-vector-call-pass.md): Bounded private vector-preserving guard wrappers for hot SIMD loops on `x86_64` and `aarch64`.
- [Host ELF & Offline Linking](host-elf.md): Container 3.29 format, custom multi-object linker, fixed/relative EE catalogues, and checked native loading/binding.
- [AOT–Runtime Import ABI](aot-runtime-abi.md): Loader-bound host imports, typed signatures, and context-free MMIO contracts.
- [Static EE Mapping Plans](static-tlb.md): Default address views, bounded TLB initialization, compile-time address proofs, and loader ownership.
- [EE Code Capture](ee-code-capture.md): Flat `ee/<memory-hash>.ee` snapshots, original ELF identity, relative AOT binding, automatic import, and post-publication cleanup.
- [EE Overlays](ee-overlays.md): Evidence-driven multi-image discovery, current-byte GxHash128 AOT selection, CFG-block source validation, and interpreter recovery.

## Emotion Engine, Kernel & Scheduling

- [Runtime BIOS HLE](hle-bios.md): Direct-entry HLE kernel strategy, syscall handoff, and implementation limits.
- [Runtime Services Catalogue](runtime-services.md): Implemented HLE guest arguments/results and hardware coverage.
- [EE Startup](ee-startup.md): Direct application image/register startup without an original PS2 BIOS requirement.
- [EE Context & Fibers](ee-context.md): 832-byte EE context layout and 80-byte retained fiber switch contract.
- [EE Threads](ee-threads.md): Priority FIFO scheduling, native startup discovery, retained stacks, and semaphore/wakeup contracts.
- [EE Clock & Pacing](ee-clock.md): Monotonic `ClockSource`, coroutine sleep waits, weighted block quotas, fixed-point tick helpers, virtual event boundaries, and checked INTC/IPU observations.
- [COP0 Execution](cop0.md): COP0 register bank ownership, permissions, and native/interpretive recovery.
- [Exceptions & Callbacks](exceptions-and-callbacks.md): HLE handler/callback adapters and precise state completion.
- [EE Devices](ee-devices.md): Synchronous GIF/scratchpad DMA, BC0/CACHE, virtual VBlank, and ungated BUSCLK/H-SYNC timer state.
- [Support Coroutine Scheduler & Tasks](runtime-tasks.md): Thread-safe task posting, `run_until_complete`, monotonic sleep, and bounded SPSC/MPSC Channels.
- [Runtime Pausing](runtime-pausing.md): Coordinated owner freeze/resume preserving clock credit, queued PCM, and SDL responsiveness.
- [Crash Diagnostics](crash-diagnostics.md): Pre-opened per-session fatal-signal reports with guarded alternate stacks and async-signal-safe output.

## IOP, Vector Units, Graphics & Multimedia

- [IOP Offline Compilation & RPC](iop-offline.md): R3000A offline IRX compilation, native-first execution with interpreter fallback, fixed dispatch fences, and HLE/guest SIF RPC.
- [VIF Command Streams](ee-vif.md): Streaming VIF0/VIF1 state, consumption-based DMA, UNPACK, and worker-owned VU1 handoff.
- [VU Execution (VU0 & Shared Foundation)](vu-execution.md): Shared pair decoding, restricted VU0 interpreter/native block execution, and delayed flag/numeric contracts.
- [VU1 Execution](vu1-execution.md): Independent VIF1/VU1 worker, bounded dual SPSC Transport, and current-upload interpreter execution.
- [GIF Paths](gif-paths.md): EE-owned Path 1/2/3 arbitration, `MSKPATH3`, `DIRECT`/`DIRECTHL`, interpreted `XGKICK`, and consumption-based DMA2.
- [GS Vulkan Backend](gs-vulkan.md): Hardware-only Vulkan renderer, integer depth/STQ, indexed CLUT, GPU VRAM, two fence-owned command slots, `FINISH` host wait, and current-field Bob deinterlacing.
- [Optical Media (ISO9660 & CDVD)](optical-media.md): Vendored BSD ISO9660 parser, read-only `cdrom0:` FileIO/FileXio/LOADFILE, controlled IOPRP reset, and cycle-driven 16-sector read-ahead CDVD reads.
- [Memory Cards](memory-cards.md): Two raw 8 MiB PCSX2-compatible images (`Mcd001.ps2`, `Mcd002.ps2`), SIO2 transactions, and guest MCMAN format/write/reopen/read validation.
- [Multimedia & Peripherals](multimedia.md): EE-owned SPU2 synthesis/SDL PCM output, normal DMA4/7, EE-owned IPU/MPEG decoding with DMA3/4, and SIO2/DualShock 2 input.
- [Module Profiling & Timestamp Traces](profiling.md): `REEMOTION_ENABLE_PROFILING`, AOT `--profiling` flags, `REPROF04` LZ4 binary traces, access coverage, GS attribution, and Python reader.

## Implementation Boundary

| Stage | Current Status |
| --- | --- |
| **ELF / Decoder / IR** | Owned input and 384 EE frontend classes; independent IOP IRX/IR; frontend coverage is distinct from execution. |
| **LLVM / Object / Linker** | 383 restricted EE classes; fixed and content-relative EE AOT, module-relative IOP definitions, and VU0 block AOT; container 3.29. |
| **Generic Loader** | ELF/manifest/VU-directory validation, mapping, local fixups, explicit MMIO/HLE binding, and permissions implemented. |
| **HLE / Serial Runtime** | Direct-entry startup, guest-visible RAM syscall table, KExit/debug MMIO, and synchronous cleanup implemented. |
| **Interpretation** | 383 restricted EE classes, VU0/VU1 blocks, and restricted R3000A IOP execution; native/raw selection implemented. |
| **Threads / Callbacks** | Priority FIFO EE fibers and restricted INTC/DMAC callbacks (including timer-driven idle wakeup) implemented; architectural exception vectors and general kernel Alarms remain pending. |
| **Dynamic EE Code** | Current-byte fallback, mandatory `ee/<memory-hash>.ee` collection, automatic output-relative AOT import, and post-publication cleanup implemented. |
| **Media / IOP Services** | Read-only ISO9660 files, bounded CDVD reads, two raw 8 MiB memory cards, and controlled HLE IOPRP reset implemented; original-kernel boot and wider device/service coverage remain pending. |
| **VIF / VU1** | Streaming uploads/UNPACK, independent VIF1/VU1 worker with interpreted VU1, and functional GIF paths implemented; delayed `XGKICK`, VU cycle timing, and broader control remain pending. |
| **Graphics (GS)** | Hardware-only Vulkan backend (eight accepted functional stages + Round 1/2 optimizations); reaches interactive menus, story dialogue, and attract video in assessed titles; wider game compatibility and physical precision remain open. |
| **Host Communication** | Bounded SPSC/MPSC rings, `LatestSnapshot`, private ETL containers, and support coroutine/Channels implemented; VIF1/VU1 uses dual SPSC Transport; IPU and SPU2 stay on the EE/IOP owner without a separate media worker. |
| **Multimedia** | Initial SPU2 synthesis/SDL PCM output, normal DMA4/7, EE-owned IPU/MPEG, and FIFO-driven DMA3/4 implemented; complete SPU2 features, hardware precision, and sustained movie speed target remain open. |
