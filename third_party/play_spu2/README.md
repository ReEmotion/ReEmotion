# Play! SPU2 extraction

Source: Play! commit 16e908706f5f172eb6deb936276fcb43b3d52e09,
Source/iop/Iop_SpuBase, Iop_Spu2 and Iop_Spu2_Core, plus Framework
Types.h, BasicUnion.h and Convertible.h. BSD-2-Clause notices are retained
in LICENSE.Play.txt and LICENSE.Framework.txt.

Local adaptations remove archive/save-state and logging dependencies. The
unbounded decoded-sample multimap is disabled: decoding remains real and only
one scratch cache item is retained. Reserved predictors use the upstream
sixteen-entry table rather than an assertion. RAM wrap removes the upstream
assertion at the final aligned ADPCM block. This is a functional reference
core, not a claim of complete SPU2 accuracy: interpolation is linear and the
upstream register dispatcher omits noise/pitch modulation and some mixing
controls. Those omissions must not be described as implemented audio features.

No PCSX2 code is included. Its source is an independent semantic reference.
