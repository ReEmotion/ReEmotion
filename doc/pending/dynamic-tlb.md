# Dynamic EE TLB support

Status: general dynamic support remains deferred. The implemented
[static mapping profile](../static-tlb.md) packages complete defaults and
approved startup TLBWI/ASID transitions. This document covers later arbitrary
mapping mutation, replacement and architectural exception handling.

## Selected initial scope

Runtime establishes the address views declared by the execution profile before entering guest code. Native execution and the IR interpreter share those rules, RAM/scratchpad backing and MMIO routing. Guest code need not program the TLB to use those predefined views. Ordinary supported memory accesses retain the direct host load/store path.

The implemented address table, backing permissions and coherent-cache limits
are specified in [static mapping](../static-tlb.md). They do not authorize a
universal address mask or treating unmapped/device addresses as RAM.

Changes outside approved package transitions, TLBR/TLBP/TLBWR and arbitrary
mode changes remain Unsupported without current-instruction effects. Falling
back to interpretation does not add a missing Runtime capability. Supported
access faults remain distinct from unsupported operations.

The [serial Hello](../homebrew.md#ee-serial-hello-reemotion) initializes GP/SP and performs serial MMIO without TLB configuration. Its environment must supply the RAM and MMIO views before entry. That fixture does not validate dynamic TLB behavior or general SDK startup compatibility.

## Work required before support resumes

| Area | Required contract |
| --- | --- |
| CPU translation | Supported segments/modes, TLB entry state, paired-page sizes, address-space identifiers, permissions and scratchpad mapping rules |
| CPU operations | Hardware-defined register and TLB operations, their privilege checks, read/write effects and precise fault outcomes |
| Guest BIOS translation use | Execute BIOS mapping routines as guest code; implement the required CPU operations without host service substitution |
| Mapping lifetime | Publish accepted updates once; invalidate dependent address caches and native assumptions before further use |
| Execution recovery | Preserve the existing completed-effect and native/IR recovery contracts when a mapping change affects a continuation or target |
| Packaging | Explicitly version any new observable profile or serialized state requirements; do not serialize process pointers |

Tests must exercise mapping updates, aliases sharing backing, access permissions, page boundaries, scratchpad routing and native/IR agreement after translation changes. They must also verify fault versus support-gap outcomes and ensure an accepted update is not replayed during recovery.

Deferring dynamic TLB support does not remove instruction-storage validity
checks. [EE overlays](../ee-overlays.md) track writes, invalidate stale native
sources and interpret current memory without replaying completed effects.
[Execution capture](../ee-code-capture.md) retains reached code for later offline
AOT; it does not compile at runtime or authorize arbitrary mapping changes.
Ordinary data remains writable within its declared mapping.

## References

- [EE Core User's Manual, version 6.0](https://docs.alexrp.com/mips/ee.pdf), chapter 5: hardware address translation and TLB contracts.
- [PS2SDK TLB functions](https://ps2dev.github.io/ps2sdk/tlbfunc_8c_source.html): SDK mapping-service usage, to be checked against the selected kernel profile.
- [Runtime service catalogue](../runtime-services.md): service responsibilities and explicit capability gaps.

