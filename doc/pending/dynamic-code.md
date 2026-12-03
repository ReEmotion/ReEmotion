# Remaining dynamic-code work

Current EE overlay discovery, page tracking, native source validation and
current-byte interpreter fallback are implemented in [EE overlays](../ee-overlays.md).
That contract supersedes the earlier fatal code-write policy. Product packages
contain expected native source bytes and startup initialization, never PS2 IR.

Remaining work includes instruction-cache visibility/timing, broader executable
formats and observation across additional processors. Runtime JIT and arbitrary
compressed/encrypted loader inference are outside the selected implementation;
they are not prerequisites for reached current-memory interpretation or later AOT.
An unresolved static target is a valid interpreter boundary, not proof that no
code exists. Runtime does not reopen the source ELF or construct canonical IR.
General [dynamic TLB](dynamic-tlb.md) remains a separate deferred scope.

## Execution-driven capture for later AOT

EE capture and content-relative AOT binding are implemented in the
[execution capture contract](../ee-code-capture.md). Mandatory collection records
reached raw-memory blocks under the host package's flat `ee/` directory, then
existing offline tools automatically import each snapshot at the output
location, keyed by source GxHash128 and validated by original ELF metadata.
Container 3.29 binds a captured native body to actual guest base, extent, leader
offset and mapping stage; identical source at multiple addresses needs one body.
Encoded absolute operands retain their meaning. Successfully packaged origins
are consumed only after final ELF publication and catalogue validation; a file
is deleted only when no pending origins remain. Runtime continues interpretation
during capture; later packages can select matching AOT without a live compiler.

Remaining capture work includes broader collection/import budgets, VU0/VU1
observation and inspection/selection of large collections. VU1 remains interpreted;
this does not restore its removed offline discovery APIs. Arbitrary complete
program extents, coherence across separate snapshots and unexecuted paths are
not inferred from writes or transfer sizes.

## Emulator comparison

The inspected Play! revision is `16e908706f5f172eb6deb936276fcb43b3d52e09`.
Its generic/EE/VU executor and VIF upload files are unchanged from the public
upstream revision `83700b2c31e593bc94e845b4b31b797be84dda59` linked below.
PCSX2 is pinned to `3c8df07e8e367caef8386fd949d6ca44bf2f7ad0`.

| Path | When code is discovered/compiled | What a later write does |
| --- | --- | --- |
| [Play! EE dispatch](https://github.com/jpd002/Play-/blob/83700b2c31e593bc94e845b4b31b797be84dda59/Source/GenericMipsExecutor.h) and [EE cache](https://github.com/jpd002/Play-/blob/83700b2c31e593bc94e845b4b31b797be84dda59/Source/ee/EeExecutor.cpp) | An empty execution entry partitions current instructions from PC, stopping at control or a bounded span. `BlockFactory` snapshots that block, looks up length plus XXH3-128 and compiles on a miss. | Protected-page writes clear overlapping active blocks and stale links. Historical content-cache entries can be reused later. The inspected EE implementation excludes its low kernel area from this page-protection policy. |
| [PCSX2 EE recompiler](https://github.com/PCSX2/pcsx2/blob/3c8df07e8e367caef8386fd949d6ca44bf2f7ad0/pcsx2/x86/ix86-32/iR5900.cpp) and [vtlb protection](https://github.com/PCSX2/pcsx2/blob/3c8df07e8e367caef8386fd949d6ca44bf2f7ad0/pcsx2/vtlb.cpp) | Uncompiled entries point to `JITCompile`, which invokes `recRecompile` at current PC. Control, page boundaries and existing blocks bound the new block. | Writes to protected code pages clear blocks and switch to manual protection. Manual block entry compares current instruction words against compiled values and discards mismatches; selected pages can later be reprotected. |
| [Play! VU executor](https://github.com/jpd002/Play-/blob/83700b2c31e593bc94e845b4b31b797be84dda59/Source/ee/VuExecutor.cpp) and [VIF upload](https://github.com/jpd002/Play-/blob/83700b2c31e593bc94e845b4b31b797be84dda59/Source/ee/Vif.cpp) | A reached micro-PC partitions pairs through branch/E and its slot, then selects a content-cached block or compiles. | Changed MPG bytes invalidate overlapping active VU blocks before copying; an identical upload skips that invalidation path. |
| [PCSX2 microVU](https://github.com/PCSX2/pcsx2/blob/3c8df07e8e367caef8386fd949d6ca44bf2f7ad0/pcsx2/x86/microVU.cpp) and [block compilation](https://github.com/PCSX2/pcsx2/blob/3c8df07e8e367caef8386fd949d6ca44bf2f7ad0/pcsx2/x86/microVU_Compile.inl) | Start/indirect-jump paths search program versions and block variants, compiling missing blocks. With the inspected comparison configuration, program matching compares previously compiled source ranges; block variants also depend on compatible incoming pipeline state. | `mVUclear` invalidates quick references while retaining historical programs. The next execution searches current bytes again. |

These paths motivate recording code at execution demand. Their live JIT caches
are not a ready-made portable capture/import format for ReEmotion AOT, and their
pipeline specializations are not assumptions that our offline compiler can
inherit from instruction bytes alone. This comparison is source inspection,
not a new emulator or hardware execution result.
