# LZ4 binary profiling blocks

Unmodified `lib/lz4.c`, `lib/lz4.h` and the BSD-2-Clause `lib/LICENSE`
from LZ4 1.10.0, revision `ebb370ca83af193212df4dcbadcc5d87bc0de2f0`.
Only the portable block codec is built; no CLI, frame library or GPL code.
`upstream-sha256.json` records the original file hashes. The profiler compresses
bounded linked blocks with a 64KiB rolling dictionary with caller-owned storage. Python reads the blocks
using the official Python binding or the system liblz4 safe decompressor.
The first decoded block seeds history; subsequent decoded bytes update it.
All dictionary bytes are therefore retained in the file, with no external dictionary.
