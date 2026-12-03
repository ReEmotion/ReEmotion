# COP0 register execution

This increment implements MFC0, MTC0, EI and DI in native and both canonical-IR
and raw-instruction interpretation. It is a functional HLE startup profile,
not BIOS reset or complete system-control emulation. The decoder and standalone
PS2 IR retain 266 classes; execution supports 264 classes with operand/profile
restrictions, including approved static TLBWI. BC0F/T and selected coherent
CACHE operations now execute; ERET and MTSA remain execution gaps.

## State ownership and startup

`runtime/cop0_state.h` defines `ReEmotionCop0StateV1`, layout 2/832 bytes/alignment 16, with
layout ID at 0, Status at 4, Wired at 8, internal Random seed at 12, TagLo at 16 and
three reserved-zero words at 20. Index, PageMask, EntryHi, EntryLo0/1 occupy 32,36,40,44,48;
three more reserved words are at 52, and 48 indexed four-word TLB records start at 64.
One execution owner retains the bank throughout
native frames and interpretive continuation. No process-global bank, MMIO CPU
pointer or per-block bank clone is introduced.

Machine layout 4 is 64 bytes/alignment 16, preserving offsets 0..48 and using the
u64 at 56 for device-owned masked INTC/DMAC pending lines. The borrowed COP0
pointer remains at 48. A null COP0 pointer
permits existing arithmetic execution but COP0 operations return Unsupported.
Malformed layout, reserved fields or out-of-profile state return HostFailure
before effects. The full named bank layout is checked when binding the C seed
for x86_64 and AArch64. EE context 832 is unchanged; MemoryView layout 3 is 64 bytes.

Container 3.25 is the only accepted protocol. Older packages are rejected before
entry; rebuild them. Signature 17 uses Machine layout 4. Exhausted-clock signature 18
retains its scalar signature and export ABI2.0, with input_bytes64 and provider
contract0x4545434c4b000005. Guest bank pointers are not serialized in packages. Every object declares Machine
layout 4 in a fixed 32-byte ABI marker; the linker rejects older layouts/markers
before it can label an incompatible object with the new container version.

The headless HLE Runtime initializes kernel mode, Wired0, Random seed 47 and
TagLo0. Status starts at 0x10020c01: CU0, EDI, IE and the INTC/DMAC masks are
set; EXL, ERL and EIE remain zero. CU1/CU2 follow explicit COP access options.
CU0 permits SDK kmode operations after SetT2 returns to user mode; EDI permits
user EI/DI. Guest code still controls EIE. This is an explicit HLE direct-entry
policy, not the hardware reset state or a synthesized BIOS kernel.

## Register descriptors

| Register | Read | Write and limitations |
| --- | --- | --- |
| 0 Index | Masked B32 | Mask low 6; TLBWI rejects indices 48..63 before commit. |
| 2 EntryLo0 | Masked B32 | Keep0x83ffffff, including S31. |
| 3 EntryLo1 | Masked B32 | Keep0x03ffffff; no S bit. |
| 5 PageMask | Masked B32 | Keep0x01ffe000; validate one of seven page sizes at TLBWI. |
| 10 EntryHi | Masked B32 | Keep0xffffe0ff. An ASID change requires an approved static transition. |
| 6 Wired | Low6 bits | Mask low 6; reject values 48..63 before mutation; reset internal Random seed to 47. No TLB mapping is changed. |
| 12 Status | Masked B32 | Keep mask 0xf0c79c1f; update guest CU1/CU2 enabled fields while retaining owner capability/binding bits. Accept kernel/supervisor/user transitions; reject reserved KSU and ERL changes before mutation. |
| 28 TagLo | Raw B32 | Store raw low 32. No cache tag residency is inferred from the stored value. |

MFC0 sign-extends B32 to low 64 and preserves the destination's high 64. Its r0
form still checks usability and the descriptor, then discards writeback. MTC0
consumes low 32 of the source; r0 supplies zero. Unsupported register numbers,
including Count, Compare, PRId and Random, are rejected rather than read from
an arbitrary array. The internal Random seed is not a simulated cycle counter.

COP0 usability requires effective kernel mode (KSU0 or EXL/ERL) or CU0. An
unusable MFC0/MTC0 requests GuestFault/CoprocessorUnusable with coprocessor 0,
without changing either bank or retiring the instruction. Exception-vector
installation and delivery remain separate work.
The native exit publishes PC/delay state and reason 2; it does not yet encode
a Cause register or a separate architectural exception-detail record.

## CPU segment eligibility

The shared C seed `ee_access.h` applies mode permissions before backing translation:

| Effective mode | Eligible virtual segments |
| --- | --- |
| Kernel (KSU0 or EXL/ERL) | All admitted B32 addresses |
| Supervisor (KSU1, EXL/ERL clear) | 0..7fffffff and c0000000..dfffffff |
| User (KSU2, EXL/ERL clear) | 0..7fffffff |

Addresses must be zero/sign extensions of B32, and the whole access must remain
in its eligible segment without 32-bit overflow. Mapping, alignment, R/W/X and
physical code protection checks still follow. Segment eligibility does not map
an otherwise absent address. ERL changes remain Unsupported because its alternate
kuseg translation is not implemented; reserved KSU writes also reject atomically.

Native memory adapters take Machine solely for CPU permission, then use the
existing context-free backing/MMIO helpers. Canonical and raw interpretation use
the same predicate. DMA and HLE kernel-memory operations retain their own
privileged view; MemoryView and device providers gain no CPU pointer or callback.
Native entry and high instruction/control targets check fetch eligibility. Low
known PCs are eligible in every admitted mode and need no per-instruction call.

A committed MTC0 can make the next high PC inaccessible. The next instruction
faults without undoing MTC0; a completed branch slot is never replayed. Indirect
fetch checks keep the full captured B64 target, including on failure. Fault exits
publish the exact instruction/slot state and charge only the committed prefix.
General exception-vector entry and ERET remain separate work.

The CRT0 fixture reproduces SetT2's kernel-mode KSEG1 timer store and user-mode
return, then verifies kernel re-entry and user EI/DI through serial raw values.
This establishes the mode sequence, not full SDK initialization or interrupt
callback delivery. See [startup coverage](development.md#kernel-helper-and-intc-startup-coverage).

EI/DI use their own permission predicate: EDI, EXL, ERL or KSU0. When permitted
they set/clear EIE bit 16 and preserve IE bit 0 and every unrelated field. Otherwise
they retire as NOPs; they do not raise COP0 unusable. Changing interrupt eligibility
does not deliver host signals, synthesize pending interrupts or implement timers.

## Compilation and recovery

The ordinary-inline helper `reemotion_stub_cop0_v1` delegates to target-neutral
`cop0_semantics.h`. Lowering emits the helper call, success continuation and precise
failure exit; it does not reproduce register masks or privilege policy in IRBuilder.
Interpreter execution uses the same semantic core. Required quota passes charge
only committed original guest instructions, including any prefix before a rejected
COP0 operation. Delayed branch state is preserved on failure.

After a successful Status write, enabled context bits are the guest's current CU
state. Initial Environment COP1/COP2 options do not override those changed bits
when a COP0 bank is attached. Owner binding/materialization remains required;
a guest cannot create an unavailable coprocessor provider by setting CU.
Native Dispatch and raw interpretation retain the same Machine/bank/costs.

## Static TLB initialization

The [static mapping contract](static-tlb.md) defines default tables, bounded
initialization analysis, ASID/Global, V/D/S rules and per-stage native paths.
TLBWI validates the packaged expected PC and all configuration registers, then
atomically publishes its indexed bank record and prevalidated stage. Rejected
writes do not retire or partially change the bank/stage. TLBR/TLBP/TLBWR remain
Unsupported. Runtime does not simulate arbitrary later remapping.

## Evidence and next boundaries

Doctest uses independently written instruction words and expected register results
for sign extension, high-half preservation, r0, Wired masking, invalid descriptors,
EI/DI permission cases and no-effect rejection. Native none/ssa/O2/O3 compares
full EE context, COP0 state and accepted costs with canonical IR and raw fetching;
slot tests preserve captured control and committed prefixes. Existing serial,
COP1 and VU regressions exercise the new Machine/container contracts. This is
host execution evidence, not a physical PS2 or graphical SDL execution result.

BC0 now observes actual DMAC channel completion/selection state. CACHE supports
DXLTG, DXWBIN and DHWBIN in the coherent-memory profile described in
[EE devices](ee-devices.md#bc0-and-coherent-cache); other operations and real
cache hit/residency diagnostics remain unsupported. ERET needs EPC/ErrorEPC, atomic
mode/PC transition and fetch/permission handling. Dynamic TLB remains
[deferred](pending/dynamic-tlb.md). Sources and emulator comparisons are indexed
in technical references.

The uploaded kernel Alarm adapter has a private, scoped EPC/Status/ERET path
for its verified SDK dispatcher. It neither extends this public bank nor changes
the general application instruction coverage above. See
[kernel helpers](aot-runtime-abi.md#guest-installed-scalar-kernel-helpers).
