# Play! IPU extraction

Play! revision16e908706f5f172eb6deb936276fcb43b3d52e09 and Framework
revision587f278917acc0026bf5fc34b39f995fc26bd015 supply the BSD-2-Clause
VLC/run-level/inverse-scan data in tables.hpp. Original notices are retained
in LICENSE.Play.txt and LICENSE.Framework.txt. sources.json lists source files.
No PCSX2 implementation or MSSG IEEE1180.cpp is incorporated.

Runtime ee_ipu.cpp adapts Play!'s CBDECCommand, ReadDct, ReadDcDiff, CIDECCommand
and DequantiseBlock into stable indexed states. It uses the same VLC sign/escape
protocol and luma/chroma predictor division; transactional symbols and explicit
starvation/error states replace exceptions, polymorphic subcommands and singleton
allocation. Tables are immutable. One cached bit window replaces per-bit virtual
reads. Quantization intermediates remain wide until saturation.

The project independently implements a fixed integer separable inverse cosine
transform, bounded input/output FIFOs, integer CSC, thresholds/SGN, dithering and
PACK/VQ. Intra RAW16 output clamps to0..255. Play!'s floating CSC, dynamically
growing FIFO and temporary memory streams are not extracted. PCSX2 is a semantic
reference and a separately executed oracle. Its GPL code is not copied.

This is functional MPEG-1/2 IPU emulation, not an IEEE1180/GS hardware precision
certification. Play!'s per-coefficient oddification is retained; full hardware
mismatch-control, integer IDCT rounding, malformed streams and VQ equal-distance
choice retain explicit precision limits. Small DC fixtures alone do not certify
arbitrary MPEG streams or whole-game compatibility. The worker processes at most
one newly decoded macroblock per exchange and cannot borrow guest memory.
