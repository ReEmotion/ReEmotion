# Game Startup & Four-Core Execution Target

This roadmap separates implemented foundations from remaining game-compatibility blockers, deferred memory reductions, and the four-core execution architecture. Commercial binaries, disc contents, generated packages, and screenshots stay outside tracked fixtures.

## Implemented Foundations

| Area | Current Capability | Boundary |
| --- | --- | --- |
| **EE Execution** | `auto` selects matching AOT or interprets current memory; `interpreter` bypasses native entries. | Unknown targets remain interpreter boundaries; no runtime code-root invention. |
| **Dynamic EE Code** | Mandatory flat `ee/<memory-hash>.ee` capture, original ELF identity in metadata, content-relative AOT at later output locations, and checked cleanup. | Capture follows retired execution; does not infer complete programs from data writes. |
| **HLE Startup** | Direct application entry, SDK services, guest-visible RAM syscall table, and retained guest threads/callbacks. | Not full PS2 BIOS or architectural exception emulation. |
| **Media & Storage** | Vendored BSD ISO9660 reader (`--iso`), read-only `cdrom0:` FileIO/FileXio/LOADFILE, cycle-driven 16-sector read-ahead CDVD reads, controlled HLE IOPRP reset, and two raw 8 MiB PCSX2-compatible memory cards (`Mcd001.ps2`, `Mcd002.ps2`). | Original IOP kernel boot, full physical CDVD/TOC, and wider peripheral coverage remain incomplete. |
| **IOP / SIF** | Real IRX relocation/entry, supported imports/exports, queued RPC, and reset/rebind lifecycle. | Wider hardware and proprietary service coverage remain incomplete. |
| **VIF / VU** | Streaming VIF uploads/UNPACK, reverse VIF1/DMA1, independent interpreted VIF1/VU1 worker, and connected GIF Path 1/2/3 arbitration. | Delayed `XGKICK` and VU cycle timing remain incomplete. |
| **Graphics (GS)** | Hardware-only Vulkan renderer with eight accepted functional stages, two fence-owned command slots, primitive batching, CT32 reuse, and Bob deinterlacing. | No software renderer; accepted functional tests do not establish broad game compatibility. |
| **Multimedia & Input** | EE-owned IPU/MPEG decoding (DMA3/4), SPU2 synthesis/SDL PCM output (normal DMA4/7), SIO2/DualShock 2 keyboard input with tap retention, and coordinated pause/resume. | Complete SPU2 effects, hardware timing precision, and sustained commercial movie efficiency target remain open. |
| **Host Communication** | Bounded SPSC/MPSC rings, `LatestSnapshot`, private ETL containers, and support coroutine/Channels; SDL polls one GS task and the EE worker drives Runtime startup via `run_until_complete`. | VIF1/VU1 uses its own dual SPSC Transport/condition loop; no `select`, CPU pinning, or device migration into coroutines. |

See [ee-code-capture.md](../ee-code-capture.md), [optical-media.md](../optical-media.md), [iop-offline.md](../iop-offline.md), [ee-vif.md](../ee-vif.md), [multimedia.md](../multimedia.md), and [gs-vulkan.md](../gs-vulkan.md) for detailed contracts and limits.

## Reached Milestones & Observed Behavior

1. **IOPRP Reset & Startup Modules**: Controlled HLE IOPRP reset (`IOPRP254.IMG`) loads and executes all twelve startup IRX modules and binds required PAD/MC/MIDI/sound/stream RPCs in both `auto` and `interpreter` engines.
2. **Graphics, Input & Interactive Story Progression**: On hardware Vulkan (preferring Mailbox/Immediate swapchain modes with FIFO fallback), `auto` reaches the memory-card-check prompt (visually verified against Play! hardware Vulkan), interactive title-menu navigation, and rendered story dialogue scenes via ordinary SDL2 keyboard/SIO2 input.
3. **Memory Cards**: Two raw 8 MiB card images (`Mcd001.ps2`, `Mcd002.ps2`) are created on demand inside `--data-dir` without overwriting existing files, passing real guest MCMAN/MCSERV format, write, reopen, and read validation.
4. **Video Playback & SPU2 Audio**: With EE-owned IPU/DMA3/4 and IRQ-enabled ordinary SPU2 DMA, the assessed title passes initialization, decodes MPEG macroblocks, and displays the opening attract movie (~181 pictures over ~6 s wall / ~6 s guest, ~3.91–3.93 s owner CPU, ratio ~0.65). Controlled PSS homebrew runs paced in real time (~7.0 s virtual / ~7.0 s wall, ~3.2 s owner CPU, ratio ~0.46) with exact image and PCM parity.

> These milestones establish reached startup, interaction, card operations, and opening-movie playback on Linux `x86_64` — not full-game completion, broad commercial compatibility, on-device RK3566 validation, or achieved PCSX2 efficiency parity. Optimization work is currently paused at the accepted baseline; see [profiling.md](../profiling.md) for profiling contracts and baseline metrics.

## Opt-In Bounded Game Probe

The GS test executable includes an opt-in `GS bounded game startup` probe for manual validation against user-supplied packages and ISOs (kept outside tracked fixtures):

- `REEMOTION_TEST_GAME_PACKAGE` — Path to the compiled container 3.29 host package.
- `REEMOTION_TEST_GAME_ISO` — Path to the disc image.
- `REEMOTION_TEST_GAME_ENGINE=auto|interpreter|both` and `REEMOTION_TEST_GAME_SECONDS=1..3600` — Select engine and cooperative time bound (default 20 s).
- `REEMOTION_TEST_GAME_FIRST_IMAGE=1` — Stops after the first nonuniform presented readback plus two additional presentations.
- `REEMOTION_TEST_GAME_KEYS='120:Z+,150:Z-,...'` — Schedules up to 64 ordered SDL key press/release events (`Z` Cross, `X` Circle, `Return` Start) at explicit presentation counts, exporting readbacks every 30 presentations.
- `REEMOTION_TEST_GAME_AUDIO=<file.wav>` — Records generated stereo PCM (single-engine mode only).

## Remaining Blockers & Open Work

- **Broader Game Compatibility**: General dynamic TLB, architectural exception routing, general kernel Alarms, wider proprietary IRX/peripheral services, delayed `XGKICK`, and VU/GIF cycle timing.
- **Complete Audio & Video Fidelity**: Full SPU2 effects/voices/timing precision and closing the remaining commercial movie CPU-efficiency gap toward the 0.5 owner-CPU/guest-second target.
- **Target Platform Coverage**: On-device AArch64 / RK3566 runtime validation (current AArch64 checks cover compilation and object structure, not RK3566 execution or performance).
- **Deferred Transport Memory Reduction**: Shrinking the three 32 MiB host payload buffers (EE-to-VIF1 input, VIF1/VU1 GIF output, and EE-to-GS input — 96 MiB total) is deferred. A future design should replace whole-packet `XGKICK` capture with bounded streaming, retained tag/source cursors, and backpressure while preserving wrapped VU1 DataMem reads, path arbitration, reset/cancel, and committed-prefix failure semantics.

## Four-Core Execution Direction

| Role | Target Responsibility | Current Implementation |
| --- | --- | --- |
| **Main thread** | Vulkan drawing/presentation and SDL events | Implemented |
| **EE worker** | EE plus cooperative IOP/SIF | Implemented as one execution owner (also currently owns IPU/DMA3/4 and SPU2) |
| **VU1 worker** | VIF1/VU1 work with exclusive parser and 16 KiB memories | Implemented via dual bounded SPSC command/reply Transport |
| **Fourth role** | Reserved for future offload | Reserved, not created (no separate multimedia worker thread) |

Role allocation is a software-ownership architecture, not CPU pinning; driver and SDL audio threads are additional to these roles. Keep IOP/SIF confined to the EE execution owner.

### Rules Before Migrating Any Device to Another Worker

- Define owned command/payload storage and explicit completion replies; never share borrowed EE CPU pointers or mutable guest RAM across workers.
- Define full-queue backpressure, separate stop/wakeup paths, and endpoint lifetimes so the SDL main thread stays responsive and shutdown never leaves reserved ring slots unpublished.
- Preserve virtual-time ordering, reset generations, and terminal failure semantics without replaying accepted DMAs, VU starts, stores, or provider effects.
- Preserve VIF1 uploads during active VU1 work, direct EE VU-bank access, `TOP`/`ITOP` snapshots, and GIF path priority/arbitration independent of producer reservation order.
- Extend both the `tests/run_tests.py --jobs 8` regression suite and the targeted `--tsan` route for any new cross-thread communication path.
