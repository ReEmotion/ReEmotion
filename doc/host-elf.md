# Custom host ELF and offline linking

Container revision: **3.29**, with fixed/relative EE catalogues, original ELF
identity, IOP IRX and optional domain-tagged VU metadata. The executable loader
supports Linux x86_64/System V AMD64 PIC; AArch64 object structure is checked
separately from Runtime execution. Native loading/binding, retained EE fibers,
current-memory fallback and relative captured-code invocation are implemented.
The [implementation index](README.md) owns device coverage; this container
contract does not imply full PS2 compatibility or RK3566 execution.

## Container compatibility policy

Revision 3.29 requires Machine layout 5/80 bytes and a 248-byte manifest.
Offsets0..223 retain their existing meaning; the appended EE catalogue fields
are specified below. CPU and MemoryView layouts, typed imports and VU/IOP
records remain unchanged. The writer/loader accept only 3.29; older packages
must be rebuilt and cannot enter native or interpreter execution.

The container protocol does not guarantee backward or forward compatibility. Protocol changes may require packages to be rebuilt. If the loader encounters an unsupported container version or incompatible protocol requirements, it must report an error and stop loading. It must not attempt automatic migration, reinterpretation, or fallback execution.

Major and minor version numbers identify protocol revisions; they do not promise compatibility. A different minor version is not implicitly supported. The linker and loader may change the protocol without retaining older readers or writers. Rebuild affected packages with tooling that produces a protocol explicitly supported by the loader.

On rejection, diagnostics must identify the encountered container version or incompatible contract and the versions or requirements supported by the loader. No native entry or interpreter may execute from a rejected container. Interpreter fallback applies only after the container and its execution requirements have been accepted.

The writer and loader accept only container 3.29 with the contracts below. Earlier revisions are rejected, including minor-version differences. Rebuild old packages; the loader reports the encountered version and its supported 3.29 protocol before publishing an entry.

## Container choice and responsibilities

Only ReEmotion's multi-object linker produces these packages, and only its loader consumes the execution contract. ELF provides an inspectable envelope, not a requirement for compatibility with the system dynamic loader. The offline pipeline is independent PS2 IR -> lowering -> mandatory syscall/quota Passes -> bounded partitioning -> serial ThinLTO imports/optimization -> package metadata Pass -> ordered ELF64 ET_REL objects -> `reemotion-link` -> custom ELF64 ET_DYN. LLD, GNU ld, dlopen and the system dynamic linker are not involved.

Container 3.29 packages complete static mapping plans in guest initialization layout 3 and optional offline IOP modules. The 248-byte manifest preserves previous field offsets; the VU directory retains its40-byte stride and now stores a processor domain. Fields56/64 locate the guest description and fields 208/216/220 locate the IOP directory. Signature 17 requires Machine layout 5/80 and memory-view layout 3/64; EE context layout 1/832, VU state layout 7/1056 and block signature 9 remain unchanged. Runtime owns COP0 layout 2/832 and the mapping-stage cursor. Neither CPU state nor process pointers are serialized. Serialized EE/IOP PS2 IR remains absent. Only3.29 is accepted; rebuild earlier objects and packages.

PS2 IR wire 3.0/3.1 remains an independent offline input and test format. It is never installed as a runtime package payload. The [ABI document](aot-runtime-abi.md) owns service behavior; the guest description below owns startup bytes and execution configuration.

| Component | Implemented responsibility / future boundary |
| --- | --- |
| LLVM offline code generator | Emit ordered PIC ET_REL objects with code, guest initialization description, ABI marker and package-local support |
| ReEmotion offline linker | Assign segment addresses, resolve object relocations and emit import thunks/slots plus the explicit container manifest |
| ReEmotion loader | Map validated segments, apply local GOT base fixups, bind the typed export registry and establish guest backings/bootstrap state |
| Runtime providers | HLE kernel/syscalls, serial debug MMIO, threads/callbacks, IOP/SIF, ISO9660/CDVD, SIO2/cards, IPU, SPU2, and Vulkan GS implemented within their documented profiles; ordinary MMIO stays context-free |

A completed package is an offline artifact, not a Linux executable or evidence of guest execution. The two remaining load-time address writes are local GOT base fixups and Runtime import slot binding; instruction displacements are already resolved offline.

## Object input and offline relocations

The public `link_objects(span<span<byte>>) -> Result<vector<byte>, LinkError>` accepts ordered objects, with `link_single_object` retained for one input. Each input must be a little-endian x86_64 ELF64 ET_REL version 1; the combined input bytes may not exceed 256 MiB. It explicitly decodes bytes and validates headers, section/payload bounds, nonoverlapping file extents, section alignment, names, symbols and RELA targets. Extended numbering, TLS, COMDAT/groups, compressed/link-order sections, weak/common symbols, executable writable storage and unknown Runtime imports are rejected. Symbol counts are capped at 2^20; RELA counts are bounded by the 256 MiB input budget divided by the 24-byte record width; aggregate copied names are capped at 256 MiB. No symbols or code are inferred from the original PS2 ELF.

The complete input set must contain exactly one owner of each of these read-only, allocated PROGBITS sections:

- `.reemotion.guest`: one validated guest initialization description, aligned at least 8. Its module ID determines the required `reemotion_lowered_m<ID>` defined FUNC symbol; its guest entry must agree with the manifest. No opcode, operand or PS2 IR block records are included. `.reemotion.ir` is not emitted or accepted.
- `.reemotion.abi`: a fixed 32-byte marker. Magic `REMOBJ` plus two NULs is at 0; native signature 17 u32 at 8; memory-view layout 3 u32 at 12; semantic-profile ID u32 at 16; numeric registry revision 1 u32 at 20; Machine layout 5 u32 at 24; reserved-zero u32 at 28. The linker validates every field, including the Machine layout, and rejects shorter older markers. The startup entry uses signature 17/Machine 5; relative overlay entries use signature 26/Machine 5 with a borrowed binding. This compilation declaration is not a security signature or proof of semantic equivalence.

Defined symbols used by relocations must belong to loadable storage. Allocated PROGBITS/NOBITS sections retain their alignment and order within permission classes. Merge/string sections are copied without deduplication. Host NOBITS is materialized as zero bytes; this is separate from guest BSS. Host unwind metadata is disabled in object emission; there is no unwinding across generated frames. Debug/comment sections are not an execution dependency. Reserved `.reemotion.*` input names other than guest initialization, ABI, `.reemotion.ee.blocks`, the VU descriptor and source sections and `.reemotion.iop.modules` are rejected.

| x86_64 input relocation | Offline treatment |
| --- | --- |
| PC32, PLT32 | Write checked signed 32 `S + A - P`; local symbols resolve directly, imports resolve to a package jump thunk |
| GOTPCREL, GOTPCRELX, REX_GOTPCRELX | Write checked signed 32 `slot_va + A - P`; leave instruction encoding unchanged, without relaxation |
| Others | Reject, including absolute 64 relocations |

P is the relocated four-byte field, not the end of the instruction; explicit RELA A supplies the usual -4. Duplicate/overlapping relocation writes are rejected. One eight-byte slot exists per referenced GOT symbol and per declared import. Each Runtime import has one six-byte thunk `FF 25 disp32`: `jmp qword ptr [rip + slot]`. CALL-to-thunk retains the native return address; the thunk adds no second CALL frame. No resolver executes on the call path. Local GOT symbols use the explicit base-fixup table below, rather than storing compiler-process addresses.

## ELF subset and segment protections

The output is ELF64 LSB version 1, ET_DYN, EM_X86_64, with canonical 64-byte header,56-byte program headers and 64-byte inspection section headers. All package VAs equal file offsets in this writer, and are relative to one load bias. Header bytes and immutable payload occupy the first R-- segment, native code/thunks the following R-X segment, and host mutable data plus page-isolated slots the RW- segment. Segments have disjoint 4 KiB page extents and equal file/memory lengths. Each PT_LOAD p_align is at least 4 KiB and also covers the strongest input-section alignment in that segment. The loader chooses its load bias aligned to the maximum PT_LOAD p_align; page size remains 4 KiB. A reserved RW page is retained for import-free packages.

There are exactly five program headers: three PT_LOAD, one PT_NOTE inside R--, and a non-executable PT_GNU_STACK. There is no PT_INTERP, PT_DYNAMIC, dynamic symbol table, DT_NEEDED, ELF dynamic relocation table, constructor, TLS or dependency on section names during loading. Inspection `.symtab`, `.strtab` and `.shstrtab` live outside load segments. Undefined Runtime import names in `.symtab` are inspection information, not a system-linker input.

The loader binds slots and seals their isolated pages read-only before entry. Mutable host data does not share a slot page. ELF `e_entry` identifies a callable signature 17 function, **not Linux _start**. Mapping this file does not install guest RAM or perform guest zero-fill.

## Note locator

The note name is `ReEmotion` plus NUL (namesz 10), type 0x52454d01, descsz 32, with four-byte note padding. The entire note occupies 56 bytes. Descriptor fields are explicitly little-endian:

| Offset | Field |
| --- | --- |
| 0 | byte[8] `REMPKG` plus two NULs |
| 8 | u16 major 3 |
| 10 | u16 minor 29 |
| 12 | u32 descriptor_bytes32 |
| 16 | u64 manifest_va |
| 24 | u64 manifest_bytes248 |

The loader discovers this note from program headers, validates its version, and checks manifest/payload extents inside file-backed segments before execution. Section headers can be omitted by a future supported writer without changing discovery. Current output retains them for inspection.

Host profile 2 explicitly requires AVX2 and OS-enabled AVX register state. The
loader checks both through its host feature query before mapping native code.
Profile 1/SSE2 packages are rejected as incompatible requirements even when their
container version is 3.29; rebuild them with the current compiler/linker. Forced
interpreter execution does not bypass container/host-profile rejection. The manifest
layout and guest numeric profiles are unchanged; the host profile identifies
the instruction-set requirement rather than a new guest arithmetic policy.

## Metadata root and directory

Revision 3.29 uses a single 248-byte manifest. All reserved fields are zero. Its ranges are package-relative VAs; no C++ object is serialized.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | byte[8] | `REMLINK` plus NUL |
| 8,10 | u16,u16 | major 3, minor 29, matching the note |
| 12 | u32 | manifest_bytes248 |
| 16 | u32 | host profile 2: Linux x86_64/AVX2 with OS-enabled AVX state,4 KiB pages |
| 20 | u32 | native signature 17 (Machine layout 5) |
| 24 | u32 | EE context layout 1 |
| 28 | u32 | transitional memory-view layout 3 |
| 32,36 | u32,u32 | module_id, guest_entry_pc |
| 40,48 | u64,u64 | native_entry_va, native_entry_bytes |
| 56,64 | u64,u64 | guest_init_va, guest_init_bytes |
| 72 | u64 | imports_va |
| 80,84 | u32,u32 | import_count, import_stride64 |
| 88,96 | u64,u64 | slots_va, slots_bytes |
| 104,112 | u64,u64 | names_va, names_bytes |
| 120 | u32 | flags 1: transitional lowering, single native entry |
| 124 | u32 | numeric registry revision 1 |
| 128 | u64 | local_GOT_fixups_va |
| 136,140 | u32,u32 | fixup_count, fixup_stride16 |
| 144,148 | u32,u32 | semantic_profile_id, timing_profile_id |
| 152 | u64 | guest required_features |
| 160 | u64 | VU directory VA |
| 168,172 | u32,u32 | VU record count (maximum 65536), stride 40 |
| 176,184 | u64,u64 | VU source VA, source byte count |
| 192,196,200,204 | u32 each | VU state layout 7, directory layout 2, numeric profile 1, reserved 0 |
| 208 | u64 | IOP directory VA |
| 216,220 | u32,u32 | IOP record count (maximum 64), stride 40 |
| 224 | u64 | EE code directory VA |
| 232,236 | u32,u32 | EE record count (maximum 2^20), stride 48 |
| 240 | u64 | reserved-zero |

Guest-description identity, profiles, entry and required features must agree with the manifest and ABI marker. Numeric registry revision 1 resolves semantic IDs1..3 to the named [COP1 policies](ps2-ir.md#configurable-cop1-precision); timing ID1 retains the functional profile. Unknown or inconsistent bindings are rejected. The native extent is R-X; the manifest, guest description, imports, names and fixups are R--. Slots occupy an aligned RW range and are sealed after binding. The manifest has no GP/SP fields: the [startup contract](ee-startup.md) selects zero defaults and guest startup initializes them.

## EE code directory

PackageMetadataPass emits optional read-only `.reemotion.ee.blocks` records.
Each record has eight u32 fields: total length, image ID, guest PC, mapping
stage, source length, fingerprint/binding format (1 fixed,0x10001 relative), fingerprint and native
symbol-name length including NUL. The NUL-terminated name and complete source
bytes follow. No relocation or process pointer occurs in a descriptor. The
linker resolves a defined nonempty executable FUNC symbol and validates source
alignment, range, mapping stage and checksum.

The linked `.reemotion.ee.directory` uses 48-byte records:

| Offset | Type | Field |
| --- | --- | --- |
| 0,4,8 | u32 each | image ID, guest PC, mapping stage |
| 12,16,20 | u32 each | low 16 fingerprint 1/high 16 binding kind 0 or 1, CRC32C, source byte length |
| 24 | u64 | read-only expected source VA |
| 32,40 | u64,u64 | R-X native wrapper VA and byte length |

The loader checks complete ranges, exact permissions, source CRC, four-byte
instruction alignment, stage references and unique image/PC/stage keys before
mapping publication. Different image IDs may use the same PC. Source and code
borrow the sealed HostPackage mapping and survive moving its owner. The guest
initialization description contains only startup installs; overlay expectations
are not copied into guest memory by loading. Runtime EE selection uses admitted source lengths and GxHash128; package CRC
checks remain integrity validation. See [EE overlays](ee-overlays.md) for discovery,
page tracking, retained-frame guards and interpreter/native reselection.

For binding kind 0, PC/source retain fixed addresses and signature 17. Kind1 uses
PC as an entry offset into the complete source payload at canonical zero and
signature 26: `(Machine*, EeContext*, const EeBinding*) -> u32`. EeBinding holds
four u32s (base, source bytes, entry offset, stage),16 bytes/alignment 4. The loader
checks offset alignment/range, stage and exact R--/R-X extents before publication.
Runtime hashes actual executable source at each candidate base and supplies an
immutable owner-stack binding. Actual placement is checked when binding; relative
canonical PCs do not require a static installation at zero. CPU/Machine/MemoryView
layouts and ordinary fixed-entry behavior are unchanged. Earlier containers are
rejected. See [relative EE execution](ee-code-capture.md#relative-guest-execution).

## IOP directory

An optional read-only `.reemotion.iop.modules` object section holds one or more
descriptions emitted by PackageMetadataPass. Each starts with total byte length,
image byte length, native symbol-name byte length and image CRC32C (four u32s),
followed by the NUL-terminated native name and image. The linker validates the
image and defined executable FUNC symbol and rejects duplicate module IDs.
No absolute-address relocation is used to describe the native function.

The linker emits a read-only `.reemotion.iop.directory` with at most 64 records.
Each40-byte record contains module ID u32 at 0, module-relative entry u32 at 4,
initialization image VA/length u64 at 8/16 and native VA/length u64 at 24/32.
Code is R-X; directory and initialization bytes are R--. No IOP modules means
count zero with stride 40. The loader validates every range, identity and entry
before publishing `HostPackage::iop_modules()` borrowed spans and typed native
entries. Package loading does not itself install or start an IOP module; the
Runtime subsequently selects a matching source when LOADFILE requests it.

Image layout 2 has a 20-byte header: magic0x49504f49, layout 2, module ID,
module-relative entry and original IRX byte count (all u32). The exact IRX bytes
follow, preserving allocated data, zero-fill descriptions, relocation records
and guest import/export tables. The loader validates the bounded IRX and entry;
layout 1 is rejected. No decoded opcode, operand, PS2 IR block or process pointer
is serialized. The native symbol is `reemotion_iop_m<ID>_native_v1`, using IOP
Machine layout 1/64 and CPU layout 1/192, independent of EE signature 17. Runtime
selects native only after full source matching and verifies installed executable
bytes before each invocation. See the [IOP contract](iop-offline.md).

## Guest initialization description

The independent `runtime/guest_image.hpp` codec is shared by the package metadata Pass, linker and loader without a PS2 IR dependency. It explicitly encodes little-endian fixed-width fields, never C++ objects or pointers. Limits are256 MiB of description bytes,65535 regions and 2^20 dependencies. The header is 144 bytes, region stride 40 and dependency stride 16. Region/dependency tables, payload mapping description and native thread entry table are contiguous in that order; reserved fields are zero.

| Header offset | Type | Meaning |
| --- | --- | --- |
| 0 | byte[8] | `REMGINIT` |
| 8,12 | u32,u32 | layout 3, header_bytes144 |
| 16,20 | u32,u32 | module ID, guest entry PC |
| 24,28 | u32,u32 | semantic profile, timing profile |
| 32 | u64 | required features 1: current startup installation only |
| 40 | u64 | region table offset 144 |
| 48,52 | u32,u32 | region count, stride 40 |
| 56 | u64 | dependency table offset |
| 64,68 | u32,u32 | dependency count, stride 16 |
| 72,80 | u64,u64 | payload offset, byte length |
| 88,96 | u64,u64 | mapping offset, mapping byte length |
| 104,108,112 | u32 each | mapping profile 1, stage count, transition count |
| 116,120 | u32,u64 | original ELF ID present 0/1; hash offset, zero when absent |
| 128 | u64 | native thread entry table offset |
| 136,140 | u32,u32 | native thread entry count, stride 8 |

When field 116 is 1, a 16-byte original PS2 ELF GxHash128 trailer (u64 low/high)
follows the native thread entry table exactly; field 120 locates it. The hash
covers the entire original file, not just installed bytes. Its extent and flag
are validated before publication. This optional layout 3 metadata preserves the
existing container 3.29 and execution C ABI. See [EE capture](ee-code-capture.md).

Each stage starts with range count u32 and reserved-zero u32. Its ranges are28-byte records: guest start, length, bank-relative offset, backing ID, R/W/X flags, cache mode and owner index, each u32. Backing IDs1..5 mean RAM, scratchpad, MMIO, VU0 MicroMem and DataMem. Owner UINT32_MAX denotes a default-profile range;0..47 denotes an indexed TLB entry. Records contain no pointers. After all stage tables,32-byte transition records encode guest PC, opcode ID, Index, PageMask, EntryHi, EntryLo0, EntryLo1 and next stage, each u32. A transition is TLBWI or an approved MTC0 EntryHi ASID change. Stage count equals transition count plus one, with at most 256 transitions. [Static mapping](static-tlb.md) defines derivation, permissions and ASID/Global behavior.

Every package includes its initial mapping, even without TLB instructions. Loader parsing requires these tables and validates range extents, backing bounds, cache modes, permissions, overlap, transition derivation and original initialization instruction encodings. Installation regions must agree with the initial mapping, including alias overlap checks. Every native dependency must retain its executable backing in every stage. Missing or inconsistent tables fail before mapping publication; the loader never constructs a replacement default or accepts an incompatible package for fallback.

Each region records guest start u32 at 0, physical address u32 at 4, memory length u32 at 8, initialized length u32 at 12, payload offset u64 at 16, ELF-style R/W/X flags u32 at 24, alignment u32 at 28 and reserved-zero u64 at 32. Zero-fill is the memory length minus initialized length. Payload offsets refer to this description's owned initialization image. Only startup installation is supported; guest-copy installation and other feature requirements are rejected.

Each dependency records guest start u32 at 0, length u32 at 4, CRC32C u32 at 8 and reserved-zero u32 at 12. Dependencies describe the original bytes used by native translation, including slots and optimized-away instructions. They contain no decoded semantics. The codec checks ranges, alignment, nonoverlapping guest regions, payload partitioning, initialized executable entry, dependency coverage and CRC32C. Runtime additionally checks fixed-mapping/backing overlap and arms byte-granular native code protection after installing bytes and zero-fill once.

`HostPackage::guest_image()` exposes configuration, region/dependency records and a read-only byte span borrowed from the package mapping. The span remains valid only while the package is alive. No runtime operation reads the original ELF, standalone IR or LLVM metadata.

## Raw-instruction fallback

Accepted packages run with `auto` or `interpreter`. Auto prefers available native code and continues a published native Dispatch using the same Machine, EE context, accepted costs and device effects. Interpreter forces EE, IOP and VU interpretation. There is no strict native execution mode. Execution must not restart ELF entry after fallback.

Each EE interpreter step checks four-byte alignment, full B64 indirect targets, fixed mapping and executable guest-region permission before fetching current RAM/scratchpad bytes. It never fetches through an MMIO provider or caches unverified decoded instructions. Decoding feeds the shared instruction execution core; no complete runtime PS2 IR Module is constructed. Unsupported encodings stop explicitly. Captured delayed control is resumed without recomputing a condition or replaying a completed slot. Cost is published at completed control transfers, syscalls and exits; failure charges only committed work. KExit returns through the normal host-stack teardown before package mappings are released.

## VU0 block directory

This catalogue now covers both VU0 and VU1; the historical heading is retained
for existing links. Container 3.26 is rejected. Layout 2 interprets record offset 12
as the processor domain and manifest offset 196 as directory layout 2.

The directory and complete expected block bytes are R-- file-backed data; native
ranges are nonempty R-X. Empty catalogues retain stride 40 and state 7/directory2/profile 1
with count 0. Addresses are package-relative VAs, never serialized process pointers.

| Record offset | Type | Meaning |
| --- | --- | --- |
| 0,4,8,12 | u32 each | micro-PC, source bytes, CRC32C, domain (0=VU0,1=VU1) |
| 16 | u64 | Expected source VA within the declared source area |
| 24,32 | u64 each | Native entry VA, native extent |

Source lengths are nonzero multiples of 8, wholly inside the selected MicroMem
(VU0:4096 bytes; VU1:16384 bytes)
starting at the aligned micro-PC. Dependencies include branch/E delay pairs.
Different contents or domains at the same PC are separate candidates; exact
within-domain duplicates are
rejected. Loader checks ranges, permissions, contracts and CRC32C, then creates
borrowed `VuNativeBlock` records whose code/source lifetime belongs to HostPackage.
A registry lookup filters domain/placement/profile/length/hash and compares every
source byte against current MicroMem. VU0 execution can select signature 9. VU1
metadata/signature 25 remains validated for format compatibility, but VU1
execution ignores native candidates and interprets current uploaded bytes.
Original microcode remains guest data; package loading does not upload it or
start either unit.

The object `.reemotion.vu.blocks` section contains concatenated, relocation-free
records: eight little-endian u32 fields (record bytes, micro-PC, source bytes, CRC32C,
state 7, signature 9(VU0) or 25(VU1), profile 1, NUL-terminated symbol-name bytes), followed by that
name and the source bytes without padding. The linker resolves each name to a
defined FUNC in executable storage and constructs the final directory. No absolute
pointer relocation is required. `.reemotion.vu0` and `.reemotion.vu1` byte symbols remain inspectable.
These descriptor/source section names are explicitly accepted by the linker.
The [VU specification](vu-execution.md) owns block execution and fallback semantics.

## Profiles and imports

`include/reemotion/runtime/memory_abi.h` and `hle_abi.h` are the shared C-compatible declarations. `runtime/imports.hpp` defines the single contract inventory used by the linker and the typed Runtime registry. Only actually referenced imports are packaged; missing implementations cannot be faked. Matching a name alone is insufficient.

The memory-view layout namespace assigns ID3 to the 64-byte `ReEmotionMemoryViewV1`: RAM pointer at 0, scratchpad pointer at 8, protected-ranges pointer at 16, protected_count u32 at 24, reserved-zero u32 at 28, VU0 MicroMem pointer at 32 and DataMem pointer at 40, mapping-state pointer at 48 and reserved-zero u64 at 56. The first 48 bytes retain their offsets. Older layouts are rejected. Mapping state references immutable package-owned tables and a Runtime-owned stage cursor; it contains no CPU context. Its lifetime/alias/protection rules are in the [backend](llvm-aot-backend.md#fixed-memory-c-helpers-and-transitional-mmio-providers).

| Signature | Export / host signature |
| --- | --- |
| 5 | `reemotion_mmio_read_v1(view*, address:u64, width:u32, out:B128*) -> u32 status` |
| 6 | `reemotion_mmio_write_v1(view*, address:u64, width:u32, bits_lo:u64, bits_hi:u64) -> u32 status` |
| 8 | `reemotion_ee_syscall_v2(hle_machine*, context*, code20:u32, reply*) -> u32 action` |
| 10 | `reemotion_vu0_start_v1(view*, micro_pc:u32, reply*) -> u32 status` |
| 11 | `reemotion_vu0_control_read_v1(view*, register:u32, interlock:u32, out:u32*) -> u32 status` |
| 12 | `reemotion_vu0_control_write_v1(view*, register:u32, interlock:u32, value:u32) -> u32 status` |
| 13 | `reemotion_vu0_vector_read_v1(view*, register:u32, interlock:u32, out:B128*) -> u32 status` |
| 14 | `reemotion_vu0_vector_write_v1(view*, register:u32, interlock:u32, bits_lo:u64, bits_hi:u64) -> u32 status` |
| 15 | `reemotion_vu0_macro_v1(view*, opcode:u32, destination:u32, source:u32, target:u32, mask:u32) -> u32 status` |

Write explicitly passes low/high u64 halves in both C and LLVM declarations, preserving signature 6’s existing x86_64 machine-level argument order. No aggregate ABI coercion is required; AArch64 package support remains pending. Neither MMIO export accepts or indirectly accesses CPU context, retains output pointers, invokes guest callbacks or switches guest threads. Status 0 completes once; status 1Dispatch/2GuestFault/3Unsupported/4HostFailure, and unknown-to-HostFailure handling, preserve the pre-effect guarantee. These are not the ServiceReply/Action imports 1/2. The provider contract ID is 0x4d4d494f00000002, ABI revision 0x00010000.

MMIO5/6 keep their v1 symbols and scalar signatures, but now require view layout 3
and input_bytes64. VU0 imports 10–15 use the C declarations in `runtime/vu0_abi.h`,
ABI0x00010000, view layout 3, context_layout0 and provider_contract0x5655300000000002.
Their input_bytes are64 and output_bytes are16/4/0/16/0/0 respectively. The loader accepts
an optional explicitly typed `Vu0Exports` set. Every referenced export must be
available and match its complete descriptor before code is published; a package
with only independent VU blocks requires no VU service exports. These services
cannot observe EE context. [VU execution](vu-execution.md#synchronous-ee-upload-and-vu0-services)
owns start/control completion and terminal partial-failure rules.

Signature 8 requires EE context layout 1 and ServiceReply layout 1 (64 bytes/alignment 16), export ABI0x00020000 and provider contract0x484c455359530002. Its opaque machine has no fixed serialized size and is independent of MemoryViewV1. The [syscall ABI](aot-runtime-abi.md#implemented-syscall-parameter-transport) defines progress/action validation. Signature 17 entries obtain the opaque HLE instance from Machine. Existing signature IDs1–6 retain their meanings. container 3.29 requires exact contracts; incompatible loaders reject before entry.

Signature 29 is `reemotion_ee_intc_wait_v1(MachineV1*) -> u32`, ABI0x00010000,
provider contract0x494e544357540001, input Machine bytes 80/output0. It is an
optional import for compiler-proven INTC polling blocks; a missing binding
rejects such a package. Host HleExports/default_hle_exports provide the binding.
Existing container 3.29 import descriptors carry it without a layout change;
older loaders do not accept this new import. A completed call may advance
Machine cost as real idle time and updates its next deadline. Failure preserves
accepted effects/time and terminates the chain. It borrows no CPU state and
retains no caller pointers. See [EE clock](ee-clock.md) for proof and quantum.

Signature 30 is `reemotion_ee_poll_wait_v1(MachineV1*, u64 max_cost,
u64* accepted) -> u32`, ABI0x00010000, provider0x504f4c4c57540001,
input Machine 80 bytes and output8bytes. It is optional until an AOT package
contains a proved bounded polling edge. The output borrows owner-stack storage
only for this call and publishes accepted idle cost on failure too. Missing
exports reject loading before execution. It adds no serialized CPU state,
container revision or guest-visible syscall; see [EE clock](ee-clock.md).


Signature 18 is `reemotion_ee_clock_v2(MachineV1*) -> u32`, ABI0x00020000,
provider contract0x4545434c4b000005, input_bytes80/output_bytes0, view/context
requirements 0/0. Its signature requires Machine layout 5. The registry supports
explicit binding; weighted EE lowering imports it for exhausted quotas.
Runtime owns the Machine clock through native execution and IR fallback. Timer
and device scheduling remain separate from the implemented frame pacing.
Container 3.29 encodes version as little-endian u16 major 3/minor29 (u32 0x001d0003).

Each import is 64 bytes:

| Offset | Type | Field |
| --- | --- | --- |
| 0 | u32 | NUL-terminated name offset relative to names_va |
| 4,8 | u32,u32 | signature_id, ABI revision |
| 12,16 | u32,u32 | MMIO/VU: view_layout3/context_layout0; generic HLE: view_layout0/context_layout1; direct HLE: both 0 |
| 20 | u32 | flags 1 required |
| 24,32 | u64,u64 | binding_slot_va, thunk_va |
| 40 | u64 | provider_contract_id |
| 48 | u32 | input_bytes:48 for MMIO/VU view,0 for opaque HLE machine |
| 52 | u32 | output_bytes:16 for MMIO read/VU start,4 for VU control read,0 for writes,64 for HLE reply |
| 56 | u64 | reserved 0 |

Slots start zero. The loader matches the explicit Runtime export registry's name/version/signature/layout/contract, fills each slot with the provider address, and pins providers while code/retained frames can reference them. No dynamic symbol search is required. `memcpy`, `memmove` and `memset` are hidden package definitions from the same LLVM Module, never Runtime imports. Their freestanding byte loops deliberately disable optimization to prevent recursive libc legalization; further helper optimization needs separate evidence.

## Dependencies and recovery records

Local GOT fixups contain 16-byte `(slot_va:u64, target_va:u64)` records. The loader validates unique writable slot targets and loadable package target addresses, then writes `load_bias + target_va`. No fixup modifies executable code. Import slots and local slots share the page-isolated binding range, with each slot owned once.

Native code, expected source bytes and startup installation data are packaged without PS2 IR. Container 3.29 supports current-byte EE source selection and checked interpreter fallback. Dynamic TLB, JIT and general pending-operation recovery remain deferred; [EE overlays](ee-overlays.md) owns code replacement and retained-frame guards.

## Native entry and explicit exit contract

Implemented signature 17 is `ReEmotionMachineV1*, EeContextV1* -> u32 reason`
for fixed EE entries. Relative entries use signature 26 with the borrowed binding
specified above. Machine layout 5 is 80 bytes/alignment 16; it owns references
to MemoryView layout 3 and the opaque HLE instance plus fp8 quota
state, optional COP0 bank and borrowed code-state pointer, as specified in the
[Machine ABI](aot-runtime-abi.md#shared-machine-layout-5).
The loader exposes the typed startup `entry()` and separately typed catalogue
entries. Startup accepts the normal module PC; catalogue entries use their
validated leader. Native calls clone context once and publish at explicit exits. Each
returns 1Dispatch,2GuestFault,3Unsupported,4HostFailure or 5Terminated after a
valid Completed HLE response. Retired entry signatures 4/7 have no compatibility path.
The native entry validates Machine presence, memory pointer, reserved-zero and
a nonzero next quota boundary. Runtime initializes the clock binding before entry.

MMIO success continues without shared-context publication. SYSCALL publishes exact state, calls signature 8, reloads service results and commits completion once. Resume continues the current host chain only with unchanged identity/control and no outstanding event. Pending exits with a persistent token; pending re-entry is currently Unsupported. Completed+Terminated returns to the caller after retirement, without invoking host process exit or executing subsequent guest instructions. The serial Runtime implements KExit and both debug serial-device providers. Retained fibers and restricted callbacks have their own implemented contracts; the formal ExecutionExit record remains a draft.

Previously assigned signature 3 remains the **unimplemented formal** `MachineState*, EeContext*, ExecutionExit* -> u32 reason`; it is not interchangeable with signature 17. Its future ExecutionExit remains 32 bytes/alignment 16: struct_bytes u32 at 0=32, version u32 at 4=0x00010000, reason u32 at 8, detail u32 at 12, invocation_id u64 at 16, reserved u64 at 24. Formal reasons0NormalReturn,1Dispatch,2GuestFault,3Unsupported,4HostFailure,5Terminated,6InvocationReturn remain design targets. container 3.29 implements the separate signature 17/8 syscall transport, not this formal ABI. Selected thread/semaphore services and retained native continuations are implemented under the [EE thread profile](ee-threads.md); general pending completion and broader kernel services remain separate work.

### Termination and unloading

The selected KExit path is Runtime completion -> native Terminated return -> execution-owner teardown. AOT returns into loader/host-owned code without executing the next guest instruction. Runtime must not unmap the package while servicing KExit: the import return address and remaining native epilogue still reside in that mapping.

The execution owner records the guest exit status from Runtime-owned state, marks the execution instance terminal and prevents further entries. It then releases outstanding execution references: callbacks, asynchronous device work and, when implemented, retained fibers must no longer execute package code or access its guest/context storage. Suspended native frames must be disposed of before unloading. Only then can the owner release the package mapping, guest backings, context and execution stacks, and finally its provider references. Shared resources remain alive until their last execution owner releases them.

`HostPackage` already owns its host mapping; destroying its last owning storage calls `munmap`. The serial execution owner now coordinates synchronous startup/termination and destroys all instance owners after native return. The caller must satisfy the no-live-code-reference precondition before destruction. The application may subsequently exit its host process with the recorded guest status; an embedding host may continue. KExit and synchronous serial teardown are implemented. Worker/fiber shutdown remains future integration work when those capabilities exist.

## Lookup and loading procedure

The implemented loader validates ELF/note/manifest, bounded payloads, guest initialization description and ABI requirements; reserves the span at a bias satisfying every PT_LOAD alignment; initializes independent segments; applies local GOT fixups; binds explicit Runtime exports; and seals segments/slots before exposing a typed native entry. It never calls a system dynamic loader, opens a source PS2 ELF/BIOS or invokes a compiler. Guest backing/startup construction belongs to the application execution profile and remains a separate caller responsibility.

This envelope publishes one native host function. Its startup switch admits the module entry and Pass-discovered thread roots; ordinary thread resumption uses retained stacks. EE arbitrary-PC native recovery remains separate. VU blocks use the catalogue above. Formal callbacks/exceptions and arbitrary-PC recovery are not supplied by this format revision.

## Verification and measurements

Doctest validates synthetic ELF64 objects, local calls/PC32, imported thunks, all supported GOT forms, internal GOT fixups, bad sections/symbols/guest descriptions, relocation overlap and signed displacement overflow. LLVM tests generate objects in none/ssa/O2/O3 and link them. The unique Python runner rebuilds PS2DEV serial fixtures, retains serial.O3.o/serial.host.elf, checks independent initialization descriptions and absence of serialized PS2 IR, ELF permissions and imports, invokes LLVM inspection tools, and checks atomic CLI failure/alias behavior. Offline package checks alone do not establish guest execution. Separate serial Runtime tests execute the fresh serial package with real providers and validate termination/cleanup. Generic loader tests validate loading, binding and synthetic native entries; syscall tests execute generated packages against an explicit mock in none/ssa/O2/O3, checking parameter transport, register updates, delay capture, pending non-replay and terminal return; no full boot, system-loader compatibility, performance benchmark or sanitizer validation is claimed.

## HLE integration boundary

Current writer/loader support only container 3.29, EE native signatures 17/26 and optional VU block signatures 9/25. Other versions/contracts are rejected before entry.

Signature 15 is `reemotion_vu0_macro_v1(view*, opcode:u32, destination:u32,
source:u32, target:u32, mask:u32) -> u32`. It uses export ABI0x10000,
provider contract0x5655300000000002, memory layout 3/input64 and output_bytes0.
Kinds1/2/3/4 identify VSUB/VIADD/VSQI/VISWR; kinds 5..11 identify
VADD/VMUL/VMAX/VMINI/VISUB/VIAND/VIOR; kinds 12..18 identify
VMADD/VMSUB/VADDA/VSUBA/VMULA/VMADDA/VMSUBA. ACC writers pass destination 0
with explicit VF source/target and mask. The meaning and range of each
operand are defined by the [macro contract](vu-execution.md#synchronous-ee-macro-execution).
Only actual references require its explicitly typed export. No instruction word,
EE context pointer, micro entry or return buffer is passed. Bits7:0 select
the base kind; bits 10:8 select vector 0, broadcast x/y/z/w=1/2/3/4, I5 or Q6.
Scalar-I/Q forms require target 0; MAX/MINI accept I but have no Q form. Only upper
arithmetic/selection kinds 1,5–8,12–18 permit broadcast. Unknown high bits or
integer/store broadcast combinations reject without effects. Container 3.29
requires this contract; previous containers must be rebuilt.

Kinds19–22 identify DIV/SQRT/RSQRT/WAITQ. Their operands encode independent
source components rather than a write mask; selector bits must be zero. The
serialized provider accepts legal pending Q and publishes completed Q/D/I
before returning. Container 3.12 and all other revisions are rejected before
native entry or IR fallback; state layout and signature 15 shape are unchanged.

Kinds23–30 add ABS, scaled FTOI/ITOF, MOVE/MR32, OPMULA/OPMSUB and NOP.
Their selector bits are zero. Conversion target holds scale 0/4/12/15;
other unary targets are zero. Outer masks are fixed 14 and OPMULA destination
is zero. NOP requires all zero operands. Revision 3.15 requires these meanings
and rejects 3.14; wire 3.0, manifest 208, state 7, view 3 and all signature shapes
are unchanged.

Kinds31–42 add IADDI, MFIR/MTIR, LQI/LQD/SQD/ILWR, RGET/RNEXT/RINIT/RXOR and
CLIP through the unchanged signature 15. The macro table specifies each
operand's meaning; conversion selectors do not apply to these kinds.
ILW/ILWR retain the single-component execution restriction; undefined masks
are rejected before effects.
Rebuild objects and packages; loaders must not run a rejected 3.14 package.

HLE stateful signature 1 and formal native signature 3 remain draft contracts in the [active ABI](aot-runtime-abi.md). The linker/loader permit MMIO5/6, HLE syscall 8 and VU0 services 10–15 with exact contract validation. An explicit typed HLE provider is required when that import exists. MemoryViewV1 must not be cast into a stateful machine. The generic loader retains mapping, base fixups, eager explicit MMIO binding, final permissions and native-entry mechanics tests.

Native thread startup records contain guest PC u32 and mapping stage u32, never a host pointer. Up to 65535 unique records are permitted; PCs are four-byte aligned and must have initialized executable instruction dependencies in the indicated stage. The table follows the mapping payload and terminates the description. PackageMetadataPass writes the discovered roots; loader reads and validates them without rerunning discovery. Runtime native StartThread requires a matching record.

## Direct HLE imports in container 3.29

This revision adds dedicated HLE export contracts using signatures 19/20/21/22
for zero/one/two/five guest arguments. It preserves the 248-byte manifest, guest
layout 3 and existing Machine/context layouts. Each export name has its own thunk
and slot even when it shares an arity signature. The contract is ABI0x10000,
provider0x484c455350000001, input 0/output64, view/context layout 0. Typed `HleExports`
provides the generic syscall plus optional direct members. Only actual imports
are required; missing or incompatible exports fail before publishing the entry.
Writer/loader accept 3.29 only, including rejection of 3.22. No migration or fallback
from a rejected package is allowed. See [direct services](aot-runtime-abi.md#direct-hle-service-specialization).

## Multiple object inputs

The compiler emits an ordered object set. The self linker normalizes allocated
sections with checked alignment, preserves object-scoped local symbols,
resolves cross-object global definitions, deduplicates undefined Runtime names,
and remaps every relocation before applying the ordinary container layout.
Duplicate global definitions and duplicate guest/ABI metadata owners fail.
VU/IOP descriptors concatenate in input order; directories still resolve native
symbols by name. Unknown imports and unsupported relocations remain errors.
No LLD, GNU ld, host symbol lookup or new load-time protocol is introduced.
The final container remains 3.29 with the existing 248-byte manifest and entries.
