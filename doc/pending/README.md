# Pending Decisions & Open Work

This directory tracks genuinely open architectural and compatibility work, separated from active shipped contracts in `doc/`.

## Active Roadmaps & Deferred Scopes

- [Game Startup & Four-Core Target](game-startup.md): Current implemented foundations, reached gameplay/playback milestones, remaining startup/compatibility blockers, deferred Transport buffer reduction, and four-core execution direction.
- [Dynamic EE TLB Support](dynamic-tlb.md): Deferred guest-controlled dynamic TLB mutation, replacement (`TLBR`/`TLBP`/`TLBWR`), and architectural exception handling beyond [static mapping plans](../static-tlb.md).
- [Dynamic Guest Code](dynamic-code.md): Remaining dynamic-code work (instruction-cache visibility, broader formats, VU observation, and future lightweight JIT for dynamically generated code) beyond [EE overlays](../ee-overlays.md) and [EE code capture](../ee-code-capture.md).
- [Remaining IOP Integration](iop-execution.md): Broader IOP kernel imports, full priority/FIFO policies, wider IOMAN/IOMANX operations, additional physical peripherals, and original IOP kernel boot beyond [iop-offline.md](../iop-offline.md).

## Additional Deferred Items

- **Optional EE BOOST Mode**: An optional EE overclock / execution-to-device-time ratio override remains deferred without changing nominal timing contracts.
- **Further GS Optimization**: Initial optimization rounds (profiling attribution, state cache, primitive batching, two command-resource slots, bounded retirement, and narrow CT32 reuse) are complete. Broader hardware-exact GS precision, further render-target reuse, and on-device RK3566 GS validation remain open.
- **Sustained Movie Performance & Complete SPU2**: IPU/MPEG decoding and SPU2 synthesis/SDL PCM currently execute on the EE/IOP owner (the fourth core role is reserved, not created). Full SPU2 effects/features, hardware timing precision, and closing the remaining commercial movie CPU efficiency gap remain open.

## Current Subsystem Ownership Summary

- **Main thread**: SDL2 window/events, GIF decoding, GS state, and hardware Vulkan rendering ([gs-vulkan.md](../gs-vulkan.md)).
- **EE/IOP execution worker**: EE CPU, HLE kernel ([hle-bios.md](../hle-bios.md)), cooperative IOP/SIF ([iop-offline.md](../iop-offline.md)), read-only ISO9660/CDVD ([optical-media.md](../optical-media.md)), SIO2/memory cards ([memory-cards.md](../memory-cards.md)), and EE-owned IPU/MPEG + SPU2 ([multimedia.md](../multimedia.md)).
- **VIF1/VU1 worker**: Independent VIF1 parser and interpreted VU1 execution ([vu1-execution.md](../vu1-execution.md)).
- **Fourth core role**: Reserved; no separate multimedia worker thread is currently spawned.
