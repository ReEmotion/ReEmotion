# Play! ISO9660 reader subset

This directory contains the ISO9660 utility from
[Play!](https://github.com/jpd002/Play-) and the required Stream/Types helpers
from [Play! Framework](https://github.com/jpd002/Play--Framework).
Both retain their BSD two-clause licenses in `LICENSE.Play.txt` and
`LICENSE.Framework.txt`. Keep both notices with redistributed source and binaries.
No GPL library or Play! emulator/runtime target is linked.

Inspected source revisions:

- Play!: `16e908706f5f172eb6deb936276fcb43b3d52e09`
- Framework: `587f278917acc0026bf5fc34b39f995fc26bd015`

`upstream-sha256.json` records the original file bytes before adaptation. The
vendored subset builds independently of either external checkout, with no GUI,
JIT, graphics, audio or networking dependency. `StdStream.h`, included but unused
by the upstream ISO implementation, is omitted.

Line endings and trailing whitespace are normalized; original bytes remain
identified by the upstream hashes. Other local changes are limited to the reader
boundary:

- Exact file-name matching, preserving explicit ISO versions.
- Directory sector padding, bounded directory enumeration and an enumeration
  API shared by the offline importer and runtime reader.
- Declared path-table bounds, a directory-record limit, correct root lookup
  and bounded sector16..255 volume descriptor discovery. Header decoding stays
  inside the vendored reader; the adapter only supplies checked blocks.
- Directory record length/name/extent endian checks and explicit rejection of
  extended attributes, interleaving, multi-extent files and other volumes.
- Checked directory extents and wide block-offset arithmetic.

The upstream reader uses exceptions. Only this private target and its
`support::IsoImage` adapter compile with exceptions; parser exceptions become
ordinary `Result` errors at that boundary. Runtime callers retain their normal
no-exceptions/no-RTTI build. All media reads come through the adapter's checked,
read-only block provider, with bounded metadata work and no whole-image loading.
