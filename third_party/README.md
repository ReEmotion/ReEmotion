# Vendored third-party notices

Keep the following notices with redistributed source and binaries:

| Component | License and retained notices | Integration |
| --- | --- | --- |
| LZ4 1.10.0 block codec | [BSD-2-Clause](lz4/LICENSE) | [Bounded binary profiling blocks](lz4/README.md) |
| Play! SPU2 subset | [BSD-2-Clause Play!](play_spu2/LICENSE.Play.txt) and [Framework](play_spu2/LICENSE.Framework.txt) | [Extraction and limits](play_spu2/README.md) |
| GxHash 4.0.0 C++ port | [MIT](gxhash/LICENSE-gxhash), copyright Olivier Giniaux | [Private memory hashing header](gxhash/README.md) |
| Play! ISO9660 subset | [BSD-2-Clause Play!](play_iso9660/LICENSE.Play.txt) and [BSD-2-Clause Framework](play_iso9660/LICENSE.Framework.txt) | [Read-only ISO reader](play_iso9660/README.md) |

Build-fetched dependencies retain their own upstream notices. Their versions
and source hashes are pinned in `cmake/ReEmotionDependencies.cmake` and the
owning component build files. No xxHash benchmark code from the supplied
GxHash archive is included.

## Play! IPU

`play_ipu` retains BSD Play!/Framework VLC and inverse-scan data; Runtime adapts
the fixed-revision decode state machines. Integer IDCT and color conversion are
project implementations. No GPL PCSX2 code or MSSG IEEE1180.cpp is included.
See [provenance and limitations](play_ipu/README.md) and both retained notices.
