# GxHash C++ header

`gxhash.hpp` is copied without changes from the supplied
`gxhash-cpp-20261028.tar.gz` C++17 port. It implements the one-shot GxHash 4.0.0
algorithm from [ogxd/gxhash](https://github.com/ogxd/gxhash), revision
`5e00a497289d1c2f0ae07e5f956654c77f1cfc09`. The supplied
`LICENSE-gxhash` retains Olivier Giniaux's MIT copyright and permission notice;
include it in source and binary redistributions. The archive and original file
SHA256 values are recorded in `upstream-sha256.json`.

Only this header and its license are vendored. The archive's xxHash benchmark,
Rust toolchain, binaries, scripts and results are not project dependencies.

The project includes the header in one private translation unit, with
`GXHASH_STRICT_BOUNDS=1` and seed0. This keeps all loads within the supplied
span, including short objects and protected-page boundaries. Only that source
enables x86 AES/SSE2 or ARMv8 crypto/NEON instructions. Runtime admission checks AES-NI or Linux AArch64 `HWCAP_AES` before guest
entry. Hosts without AES are unsupported, including interpreter execution;
there is no CRC32C or software AES fallback.

`support::memory_hash` returns both halves of a process-local128-bit GxHash
result. The EE code cache records source length and expected hash once, then
compares current length/hash on selection without a full byte comparison.
Existing serialized checksums and native C ABI fields keep CRC32C;
GxHash results are not written into packages or IR. This is a hashing integration,
not evidence of a measured speedup or a new cache/invalidation policy.
