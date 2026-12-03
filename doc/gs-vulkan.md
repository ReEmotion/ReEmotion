# Restricted GS and Vulkan presentation

> Retained optimization rounds cover state caching, primitive batching, GS profiling attribution, two fence-owned command slots, bounded retirement, resource dependencies, and CT32 target/scanout reuse. `FINISH`/`SIGNAL`, readback, and pause drain retain their completion guarantees.

## Host wait for a pending FINISH observation

After the EE explicitly clears CSR.FINISH, submits later GIF data, and reads
low CSR while FINISH is still clear, Transport now waits for the already
accepted GIF sequence's actual ordered backend replies. The SDL/main owner
must continue pumping. The existing condition-variable slow wait and cancel/
failure notifications are reused; no new thread, queue, payload allocation,
GPU algorithm or Vulkan extension is introduced.

Only Core/backend events set FINISH. A batch without FINISH still returns a
clear bit; errors/cancellation return failure without changing the output.
Waiting does not advance guest virtual time or invent DMA/IRQ completion.
Reset revokes eligibility via the existing clear/reset sequence ordering.
Unarmed reads, upper CSR reads and other shadows remain asynchronous. This is
a performance-first host synchronization policy, not a claim that physical
PS2 CSR reads block. Play! and PCSX2 process FINISH as GIF command events;
our retained backend-fence completion rule remains stricter and unchanged.

See [measured source-phase and OFF evidence](profiling.md)
for why this removes EE host spinning, cancellation tests, exact hashes and
remaining audio/timing limits. The performance target remains unachieved.

## Scope and ownership

The first backend targets the original `hello-reemotion` SDL2 program and a
small grouped `homebrew-gs` protocol fixture on Linux x86_64. This is a functional
GS profile with integer depth buffers, STQ, mipmaps and indexed/CLUT texturing, not complete
PS2 graphics compatibility. The later [GIF path increment](gif-paths.md) connects
VU1-to-GIF Path1 and VIF Path2 on the EE arbiter; guest pad/input binding and
hardware-accurate GIF/VU timing remain separate work.
RK3566 and AArch64 GS execution remain unvalidated.

Stage-specific evidence paragraphs retain their historical counts and limits.
The Stage 8 implementation/acceptance section below describes the current
canonical raster and boundary work. The separate [profiling contract](profiling.md)
owns the project-wide collection switch; only GS is instrumented initially.

The main thread owns SDL events, GIF decoding, GS draw state, local-memory
caches, Vulkan commands and presentation. SDL retains the ordinary host event
loop and polls one persistent GS coroutine once per iteration; GS sleeps0ns
between batches, so it cannot process another batch during that same poll.
Each visit stops after 256 commands or one presentation, returning to SDL before
another display wait even when several fields are queued.
Those exits request another main-owner wake: a coalesced producer hint can
cover the entire queued backlog. Empty visits do not self-wake. Application
resets its private SDL hint latch before checking work; SDL event draining
does not reset it. The bounded headless probe uses the same hint and retains
its idle timeout, without a fixed sleep after every GS batch. See
[the homebrew timing correction](profiling.md).
SDL retains its16ms bounded event wait and event draining, rather than becoming
a second coroutine or invoking Scheduler::run(). One execution worker owns EE, IOP,
SIF and the GS privileged-register shadow together. The borrowed `gs::Port`
passes checked device parameters and complete source bytes; it never exposes EE
CPU state. The renderer never borrows guest RAM or calls back into EE.
The independent [VIF1/VU1 worker](vu1-execution.md) owns VIF1 and VU1 state,
using a separate EE-facing Transport. EE remains the sole producer of the GS
Transport. The later [GIF arbiter](gif-paths.md) now merges copied XGKICK/Path1,
DIRECT/Path2 and retained Path3 input on that EE owner. Core keeps a separate
GIF decoder context per path when IMT interrupts IMAGE; rendering stays main-thread-only.

Window swapchains query their supported present modes and prefer Mailbox,
then Immediate, with mandatory FIFO as the fallback. EeClock already paces
guest time; a fixed FIFO behind remote X11 compositors caused long acquire waits
and stale visible input. Pinned Play!'s Vulkan presenter also uses Mailbox.
Use at least three requested images for Mailbox, bounded by surface min/max
image counts. This changes host presentation only: guest VBlank events, GS
commands and real device effects are still processed. Command resources now rotate
through two fence-owned slots independently of guest VBlank. RK3566 follows the queried capabilities;
neither Mailbox support nor board performance is assumed.

`Application::enable_graphics()` creates the Vulkan window/backend before the
worker starts. Closing the window requests cooperative stop and cancels the
transport, including blocked backpressure waits. The worker unwinds providers,
native frames and retained guest fibers before joining. Only then may the
application destroy Vulkan resources, the window and SDL. Headless runs do not
implicitly supply a GS provider; library callers can bind an offscreen backend.

## Ordered transport and completion

`gs::Transport` uses two fixed SPSC rings, each with 1024 records, and a 32 MiB
owned byte ring. These are one execution-thread producer and one main-thread
consumer. Upload data is copied before publication. Consumer replies release
payload only after parsing/upload acceptance. Execution-owner capacity waits
use the bounded condition-variable slow path; cancellation wakes it. The main
owner never waits for reply space: it retains one completed reply, returns to
SDL, and publishes that reply before processing further commands on a later
visit. Execution effects, released payload offsets, events and FIFO readback
metadata stay with the retained reply and are never regenerated by replay.
The first backend failure is retained and reported even if its reply is blocked;
later pumps do not execute subsequent commands. Internal capacity/display submissions
can remain in flight; explicit observations and the registered pause marker wait
for their ordered GPU prefix. Ordinary replies confirm recording. Returning reply
space sends the main-owner wake hint as command
submission does. The hot queue operations
remain the shared lock-free SPSC implementation. SDL wake events are hints;
stop and completion state remain authoritative.

The SDL-owner coroutine adoption passed the existing Debug --jobs 8 host runner
(60 cases) and isolated TSAN route. The original SDL-native regression now drives
this same private GS task through explicit polls and still checks three
consecutive complete offscreen Vulkan images against independent literal glyphs.
The SDL shell/serial-package tests use the dummy video driver; they do not prove
visible swapchain rendering. Application, Transport and GS task tests additionally
compiled for AArch64 Cortex-A55; no RK3566 board run or CPU-utilization measurement
is implied.

Three boundaries are distinct:

1. DMA/FIFO acceptance copies the entire accepted stream, then lets existing
   DMAC completion advance. It does not claim GPU completion or presentation.
2. GIF FINISH/SIGNAL submit earlier GPU work and wait for its fence before a
   completion reply is published. CSR events are W1C. Sequence-aware replies
   cannot resurrect an event cleared/reset after the corresponding command.
3. Virtual VBlank submits ordered scanout work. Swapchain FIFO presentation is a
   host operation; its wall-clock refresh never sets guest virtual time.

SIGNAL/LABEL update masked SIGLBLID fields. GS CSR, IMR, FIELD and VBlank state
live on the execution owner. Unmasked GS causes feed INTC0; existing VBlank
handlers use INTC2. `EeClock` registers GS after EE device advancement and before
IOP/SIF polling. Repeated absolute time does not create a second VBlank. No GS
worker, recursive guest callback or separate device clock loop is introduced.

## GIF, drawing and local memory

The parser supports PACKED, REGLIST and IMAGE streams split across accepted DMA
requests. It retains NLOOP/NREG/register position and host-to-local transfer
cursor across packets. IMAGE and HWREG share bounded partial-pixel storage;
TRXDIR captures BITBLTBUF/TRXPOS/TRXREG for the next transfer. Unsupported transfers or drawing
state stop the run with an error; accepted earlier effects are not replayed.

Supported primitives are points, independent lines, line strips, triangle lists,
triangle strips, fans and sprites, with XYOFFSET,
SCISSOR, UV/STQ, RGBAQ, flat/Gouraud color, alpha tests, FBMASK, COLCLAMP and ordinary
GS alpha blending. PRMODECONT selects PRIM versus PRMODE attributes. Host-to-local
uploads and sampled textures support PSMCT32/24/16 using the GS page/block/column
address organization. CT24 preserves its unused byte; CT16 expands and quantizes
five-bit RGB and its one-bit alpha, with TEXA/AEM applied during sampling.

## Primitive coverage and AA1

Points consume one vertex, independent lines two, and line strips retain the
latest vertex after each segment. ADC suppresses emission but still advances
the strip. Flat color belongs to the submitted drawing vertex, independent of
edge sorting; Gouraud color, UV, S/T/Q, fog and Z retain separate interpolation.
Sprite Z/Q/fog continue to use the second vertex. AA1 has no coverage-alpha
effect on points or sprites.

The functional coverage reference is the pinned PCSX2 software rasterizer.
Points round XY with `floor(XY + 0.5)`. Triangle/sprite positions shift by half
a Vulkan pixel so fragments sample GS integer XY; half-open edges and scissor
remain part of coverage. Lines use the software reference's diamond-exit
endpoint rule and integer DDA, including reversed directions, nearest-minor
ties, fractional prestep and zero-length rejection. A fixed six-vertex thin
quad supplies candidate fragments. The GPU rejects uncovered pixels before
texture sampling or the ordered destination region; the CPU never enumerates
line pixels. Immutable bounded arena records carry endpoints and DDA controls
through the existing descriptor binding. Quotient/remainder decomposition
avoids 32-bit overflow without shaderInt64, and uses explicit truncating
remainders rather than signed GLSL modulo.

AA lines produce the two minor-axis coverage samples, including defined zero
coverage, with the reference's 16-bit coverage reduced by nine bits. Triangle
interiors run first, followed by three ordered edge draws with the reference's
edge-side, top-left, clipping and endpoint bounds. Edge clipping uses paired
32-bit extended multiplication to retain the sign of the fixed-coordinate
cross product; no 64-bit shader arithmetic or optional Vulkan line extension
is required. The reference describes its AA bounds as an approximation, so
these rules are functional emulator agreement, not physical GS AA accuracy.

Coverage replaces post-texture alpha when ABE is clear or the source alpha is
128. AA1 still runs the programmed blending equation with ABE clear; PABE,
alpha tests, DATE, FBA, masks, fog and dither keep their established order.
AA edge samples test depth but never write it. Triangle interiors retain their
ordinary Z writes. Constant unsigned B32 Z keeps its integer base. Varying Z
uses affine float deltas and clamps extrapolated endpoints; GS DDA depth bit
accuracy remains a separate precision task. Lines validate STQ at their actual
prestep extrema as well as the submitted vertices and reject nonpositive Q or
coordinates outside the supported range.

STQ division applies a single-precision fused residual refinement. This retains
exact texel boundaries in the existing varying-Q cases after correcting the GS
sample position; it does not require float64 or change their literal oracle.
The grouped fixture adds 36 primitive cases (233 total), with independent
coverage grids, separate color/Z comparisons, both drawing contexts, PACKED,
REGLIST, one-quadword chunks and original inputs retained. Stage 5 acceptance
also requires the normal runner, both emulator observations, both shader paths,
original SDL images, Cortex-A55 compilation and measured Release counters.

All 233 cases pass ReEmotion auto/interpreter. Auto records a real native EE
entry without interpreter fallback; interpreter records none. The original 197
GIF streams remain byte-identical. PCSX2 software exactly matches 232, including
all 36 new cases; the previously documented T4 FIFO pointer defect remains the
single reference gap. Play! exactly matches 109, with 124 reviewed differences.
Its Vulkan point/line tie rules differ from the selected software GS DDA, and
the vertex shader's float conversion changes full-B32 `0xfedcba98` to
`0xfedcbb00`. `Prim_Line` leaves flat lines smoothly colored and emits a fixed
zero fog attribute. Its Vulkan path has no AA1 coverage/edge-Z mask; those
observations remain explicit failures against the literal oracle, with exact
whole-image fingerprints recorded separately. No expected GS pixel is changed
to accept them.

PCSX2 software draw images use each draw's bounding dimensions. A deferred
point/line batch may be the final 6x6 image after an earlier complete export.
The controlled adapter records the last actual 64x64-or-larger image from its
four identical input frames, together with any skipped partial tail. It never
pads a small image with assumed VRAM. Original failed selection and unreviewed
reference results remain in the evidence tree.

Core/synchronization validation passes 40 tests and 886598 assertions, including
all six triangle vertex orders and quarter-pixel AA coverage. All six SPIR-V
modules validate for Vulkan 1.1; their capabilities require neither Int64 nor
Float64. The attachment and pixel-interlock paths retain the same equations.
Actual execution is the RADV pixel-interlock path, with original SDL complete
images passing. Six Cortex-A55 objects compile against the retained sysroot;
RK3566 and ordered-attachment execution are still unclaimed.

Five equal-input Release samples measure 1024 warm direct draws at 4.827 ms
(retained Stage 4 binary 4.965 ms), point draws at 4.693 ms, line draws at
4.948 ms and AA triangles at 13.996 ms. Each primitive batch has zero texture
decodes, uploads or host readback and one final submission/fence wait. Points
and lines need one descriptor update; AA triangles need two for the ordinary
Z view and edge-only dummy-Z view. AA triangles deliberately include the three
extra GPU edge draws. These local RADV measurements do not establish RK3566
throughput. The later functional audit tightened candidate quads; further
point-list changes remain deferred under the current functionality-first scope.

## Mipmaps and texture LOD

TEX1 admits MMAG point/linear and MMIN modes 0..5, signed 1:7:4 K, L, MXL and
LCM. Reserved minification modes 6/7 reject before rendering. MXL 7 clamps to the
sixth mip level like the selected software reference. With MXL 0, MMAG controls
sampling and MMIN is ignored. Otherwise LOD is K/16 for LCM 1 or FST, and
`-log2(Q)*(1<<L)+K/16` for supported STQ. Magnification uses MMAG; minification
uses MMIN. Nearest mip selection rounds half upwards; trilinear selection
clamps both levels at MXL. The selected scanline reference reduces fractional
LOD to fifteen weight bits for color interpolation. GPU log 2 and affine Q are
functional calculations, not physical GS LOD/DDA precision claims.

MIPTBP1/2 capture the six explicit TBP/TBW pairs independently in each context.
Each level reduces TW/TH with a one-pixel minimum, including seven distinct
one-pixel levels. Texture TBW0 reads repeated physical page rows; transfers and
the checked nonzero-pitch C++ pixel-address helper retain their existing rules.
Clamp/repeat bounds shift by the chosen level. TEXA/AEM, CLUT lookup and TFX
reuse the existing texture-color path. Bilinear sampling retains affine float
interpolation and byte truncation; trilinear mixing uses bounded integer
weights. Physical fixed-point filter precision remains separate hardware-accuracy work.

MTBA is a TEX0 write side effect, not a TEX1 or TEX2 side effect. It generates
only levels 1..3 in MIPTBP1, using square texture width and physical storage
bits, independent of TBW, TH and MXL, with a one-block minimum spacing. The
supported width/format gates follow the fixed software reference; depth
formats never trigger it. MIPTBP2 stays explicit. The grouped inputs use
independent literal block tables to verify automatic addressing, late enable,
TEX2 preservation and non-square textures.

Seven fixed sampled-image descriptors use explicit constant-index shader
branches. No descriptor indexing extension, runtime array or dynamically
indexed sampled-image feature is required. The retained Mali-G52 limits are
128 samplers and 256 sampled images per stage; the device query checks the
required seven once before creation. Mip-only specialization variants 6/7 join
the original four startup-created pipelines; ordinary/fog/line/AA pipelines
can eliminate mip selection code. Push constants stay 128 bytes. Immutable
16-byte LOD records append to the existing arena records without per-draw
descriptor changes or CPU pixel work.

Mip images reuse the 64-entry/64 MiB actual-allocation texture cache and the
existing GPU decode, dirty/alias resolution and compact/wide indexed formats.
All already-selected images of one draw are protected while later levels are
admitted or the byte budget is trimmed. Capacity eviction remains an explicit
queue completion boundary. Uploads invalidate only overlapping footprints;
render-to-mip aliases synchronize through canonical GPU VRAM. The grouped
fixture adds 61 controlled cases, for 294 total, and the existing manual entry
adds cold/warm mip and GPU alias workloads.

Texture dimensions and transfer dimensions are independent. Manual section
4.1.5 requires upload widths aligned to two pixels for 32-bit formats, eight
for 24-bit, four for 16-bit and eight for indexed formats. The small mip inputs
pad only their uploads and retain the declared one-pixel texture levels and
literal results. An initial unaligned high-index upload caused the pinned
reference to divide by zero. Its input and backtrace remain recorded as a
test-input correction, rather than an accepted reference gap.

The pinned software reference also has a distinct constant trilinear-weight
defect. `GSRendererSW::GetScanlineGlobalData` builds `lod.f` with
`GSVector4i(lod & 0xffff).xxxxl().xxzz()`. At LOD 0.5 its packed halfwords are
`8000,8000,8000,8000,8000,0,8000,0`; the scanline path halves these weights.
Thus B/A at pixels 2/3 of each four-pixel group retain the first level instead
of mixing. In the two controlled filtering cases, both levels have alpha 128,
so only blue exposes this defect: MMIN 3 observes `80ff7f00` rather than
`807f7f00`, and MMIN 5 observes `80bf8f2f` rather than `805f8f2f`, at `x & 2`.
Other pixels and depth match. The full exported surfaces retain these failures;
strict separate fingerprints describe the reference error without changing
the GS literals or reproducing the error in the Vulkan shader.

All 294 cases pass literal color/depth checks in auto and interpreter; auto
records a real native entry and interpreter bypasses native execution. The
unique Debug `--jobs 8` runner passes. PCSX2 exactly matches 291 cases, with
the two trilinear defects above and the existing T4 FIFO defect recorded
separately. Play! exactly matches 109, with 185 reviewed complete-image
differences. Its static K truncation, combined min/mag filter gate, dynamic
negative LOD bias, discarded sprite/point Q, automatic mip progression and
float color expansion remain visible. In the non-square MTBA case its wrong
base reads explicitly uploaded preceding CT16 data; the observed `7f1e7f1e`
fingerprint and raw source word are retained. Previous 233 GIF streams are
byte-identical. Forty-two GS tests pass core/synchronization validation;
original SDL images, six Cortex-A55 objects and six Vulkan 1.1 SPIR-V modules
pass their existing checks. Actual execution uses RADV pixel interlock;
ordered attachments and RK3566 remain structural/profile evidence.

Five equal-input Release samples record median 1024-draw warm direct batches
of 4.896 ms for the preceding stage and 5.010 ms for this stage. Warm mip
batches take 5.622 ms with no decoding, one descriptor update, one final
submission/wait and no CPU readback. One cold mip draw takes 0.939 ms with
seven decodes and two descriptor updates. The 1024 render-to-mip alias batch
takes 67.809 ms, with 2048 decodes and four descriptor updates, still one final
submission/wait and no readback. That earlier eager chain decoding and coarse dirty
surface tracking precede the later selective fixed-LOD decoding and rectangle
coherence implementation. These timings describe the historical build. These
local measurements do not establish physical GS or RK3566 throughput.

## Destination alpha and per-pixel alpha control

DATE/DATM compare the stored destination alpha high bit for CT32 and CT16.
Both color and Z writes are rejected on failure. The CT24 rule deliberately
follows the pinned PCSX2 software renderer: enabling DATE rejects the draw,
rather than the manual v6.0 section 3.7.3 all-pass description. This reference
choice is explicit and independently tested for both DATM values.

PABE is global, while FBA is context-local. PABE gates ABE using the source
alpha high bit after texture color processing; it cannot independently enable
blending. FBA ORs the stored alpha high bit after alpha testing and blending,
before FBMASK/format conversion. RGB_ONLY preserves destination alpha despite
FBA, and rejected color writes cannot alter alpha. CT24 preserves its unused
byte. DATE observes earlier FBA writes inside the existing ordered destination
region, including overlapping fragments in the same draw. Both Vulkan variants
share these integer equations with no extra device feature or push-constant
space requirement. Two pipeline variants are created up front with a Vulkan
specialization constant: ordinary draws exclude the new alpha-control code,
while DATE/FBA or effective PABE select the control variant. No pipeline is
compiled on the draw path.

Stage 1 adds 32 literal grouped cases for these controls, including both
contexts, masks, alpha/depth failures, texture alpha and sequential feedback.
All 120 cases match PCSX2 software and ReEmotion auto/interpreter. Play! matches
60 exactly; its 60 reviewed full-image differences include the prior 55 plus
CT24 DATE, three missing-PABE observations and one float-texture blending
observation. The CT24 helper has no supported format branch in Play!, so its
observed DATM-zero pass is retained as a fixed-driver result, not a defined GS
rule. An additional host case checks two overlapping triangles in one draw:
FBA from the first triangle must cause the second DATE test to reject color/Z.

Five equal-input Release samples on the current RADV Renoir host measure 1024
warm direct draws at 4.621 ms (retained baseline 4.477 ms), and 1024 PABE/FBA
control draws at 4.642 ms. Each measured control batch has zero readback and
texture decodes, one descriptor update and one final submission/fence wait.
The small timing increase remains recorded for later performance consolidation;
no speedup or RK3566 performance claim follows. Both shader paths pass SPIR-V validation. The actual interlock path,
including both specialization modes, passes core/synchronization validation;
ordered attachments remain structurally checked. Cortex-A55 object compilation
also passes.

## Fog, dithering and scan masks

FOG accepts A+D, REGLIST and PACKED input; XYZF/XYZF3 also update the fog latch.
Vertices retain an independent fog coefficient across packet boundaries. Sprites
use their second vertex's coefficient, while triangle fog interpolates even
when color shading is flat. Fog follows texture processing and preserves alpha.
The integer coefficient keeps seven fractional bits and uses the pinned
software reference's `fog + ((source-fog)*coefficient >> 15)` formulation with
input F scaled by 128. Its exact F=0 endpoint differs from interpreting the
manual's separately weighted 255-complement terms; the software reference is
intentional here.

DTHE applies signed low-three-bit DIMX cells at framebuffer window coordinates,
following blending and preceding COLCLAMP and CT16 quantization. Reserved high
nibble bits do not contribute. The selected PCSX2 software renderer's
`IsSolidRect`/`DrawRect` path omits dithering for plain untextured sprites.
The model retains that plain-sprite shortcut and tests it separately from
triangles that exercise actual matrix, clamp and wrap behavior. The initial
three failed sprite-reference observations remain preserved; additional
triangle cases verify the matrix instead of masking the discrepancy by changing
only the input. Shortcut differences are recorded in the reference policy
below; physical shortcut equivalence remains unclaimed.

SCANMSK 2/3 reject even/odd framebuffer rows before pixel processing, suppressing
both color and Z. Reserved mode 1 is explicitly rejected. Both contexts use the
same global mask. Fog, DIMX and the mask are copied into immutable 16-byte
records in the existing bounded upload arena; graphics descriptors reference
the stable buffer and push constants carry the record index. Four startup
specialization variants combine ordinary/alpha controls with optional pipeline
effects, preserving the 128-byte push-constant limit and requiring no new
Vulkan feature. One host regression enqueues 32 different fog/matrix records
and alternates FBA without a descriptor update per draw or intermediate wait.

Stage 2 adds 29 cases, bringing the grouped suite to 149. ReEmotion auto and
interpreter and the primary software reference match every case. Play! matches
82 exactly; 67 exact differences remain visible, including four additional fog
and three triangle-dither observations. Its normalized fog mix and absent
Vulkan DIMX processing are documented reference differences, not tolerances.
Five-sample Release medians on RADV Renoir are 4.985 ms for 1024 warm direct
draws (retained Stage 1 binary 4.524 ms) and 4.593 ms for 1024 fog draws. Each
measured fog batch has one descriptor update, one final submission/wait and
zero readback/texture decodes. The measured direct-path increase is retained as
an explicit performance-consolidation item; these samples do not establish
RK3566 throughput.

## Integer depth and STQ

Vertices retain the complete unsigned B32 Z, including XYZF's separate 24-bit Z
field. PSMZ32/24/16/16S use their own page/block/column layouts. GPU depth views
are `R32_UINT` color/storage images, rather than normalized Vulkan depth
attachments. NEVER, ALWAYS, GEQUAL and GREATER compare unsigned integers;
ZMSK and the functional ZTE=0 path suppress depth writes. Narrow formats store
their defined bits; Z24 preserves the unused high byte in canonical VRAM.

The shader keeps color, alpha and depth write decisions separate. Alpha-test
KEEP suppresses all three, FB_ONLY suppresses Z, ZB_ONLY suppresses color, and
RGB_ONLY preserves destination alpha only for CT32, following the manual's
FB_ONLY rule for other color formats. A failed depth comparison suppresses all
remaining writes. FRAME masks affect color independently of ZMSK.

Depth interpolation subtracts a per-primitive unsigned integer base before
floating interpolation and adds it back afterward. Flat depth therefore retains
all 32 bits, including adjacent values above the signed boundary. Varying depth
is a functional affine calculation; this does not claim the GS DDA's precise
gradient, rounding or overflow behavior for arbitrary large ranges. Sprites use
the second vertex's Z and Q; triangle, strip and fan vertices retain their own
attributes.

PACKED STQ updates temporary Q; PACKED RGBA captures it. New GIFtags reset that
temporary to one, while partial packets retain it across input chunks. A+D and
REGLIST use explicit ST/RGBAQ values. STQ vertices keep screen positions
unchanged, interpolate S/T/Q, then calculate texture-size times S/Q and T/Q in
the fragment shader. Existing wrap/clamp and nearest/bilinear sampling apply.
UV selection bypasses perspective division. Supported STQ inputs have finite
S/T, positive normal finite Q, and projected coordinates within the current
supported range. Zero, negative, subnormal and nonfinite Q fail explicitly;
they are not replaced with a fabricated divisor.

Eight color views, eight depth views and sixteen paired framebuffers bound
storage. Both rendering paths order the color/depth read-modify-write together.
The attachment path uses two integer color/input attachments; the interlock
path accesses an rgba8ui color image and r32ui depth image inside the same
critical section. Configuration checks both formats and requires two color
attachments for the attachment path. Image-view destruction invalidates paired
framebuffers after earlier work finishes. The canonical path routes overlapping
active color/depth extents through canonical-memory compute rasterization.
Across draws, uploads, format changes, eviction and
observation materialize dirty aliases before reusing bytes.

`VulkanRenderer::read_local_memory` is a checked main-thread observation which
finishes work and resolves dirty views. Guest FIFO readback uses a separate
bounded compute-packing path, not this observation API. Neither changes a Runtime
C import/container or exposes guest CPU state. GS reset
materializes completed drawing before discarding cached views.

Canonical local memory is 4 MiB. GPU color targets use `R8G8B8A8_UINT`; the
fragment shader implements the GS `(A-B)*C/128+D` equation with integer selectors,
clamp/wrap and write masks, instead of substituting Vulkan fixed-function blend
factors. A private `RenderConfig::query` first enumerates device extensions,
queries feature bits and checks the combined integer image usage. Its immutable
result selects one hardware rendering path before logical-device creation:

| Path | Required capabilities | Destination access |
| --- | --- | --- |
| `ordered-attachment` (preferred) | `VK_EXT_rasterization_order_attachment_access`, two color attachments and rgba8ui/r32ui input/color usage | Color and integer Z input/output in the same ordinary subpass |
| `pixel-interlock` | `VK_EXT_fragment_shader_interlock`, pixel interlock, fragment stores, extended formats and rgba8ui/r32ui storage usage | Coherent color and integer Z load/store in an attachment-free draw pass |

Device extension/feature enabling, descriptors, image usage, shader selection,
render-pass and pipeline creation all follow that configuration. Draws do not
repeat feature queries. Both shader variants share source and integer GS logic;
the interlock critical section contains only destination read/modify/write,
after texture sampling and alpha rejection. Ordered pixel interlock serializes
overlapping fragments in primitive order, including within one draw. Scanout
continues to use a conventional UNORM color attachment. Rasterization uses one
sample; this does not introduce MSAA, bindless descriptors, descriptor indexing
or dynamic rendering. Unsupported devices fail before rendering; CPU Vulkan
devices are excluded rather than selected as an automatic fallback.

Framebuffer/texture caches are bounded. Reuse is keyed by local-memory identity
and dimensions; overlapping views resolve dirty data before invalidation or
reload. A larger valid target satisfies a smaller scanout request, so an inclusive
scissor cannot select an obsolete smaller cache. Consecutive draws to the same
target stay within one render pass when no transfer or alias barrier intervenes.
Presentation decodes and merges canonical GPU VRAM. Alias materialization stays on the GPU;
only an explicit host observation or guest FIFO readback copies data to
host-visible memory. Wrapped memory views retain page/nibble invalidation;
the canonical path handles active raster aliases with an ordered canonical
compute stream, independently of either graphics destination path.

The scanout stage merges both enabled DISPFB/DISPLAY circuits with BGCOLOR and
produces opaque UNORM presentation pixels. RGB uses the selected source or
constant alpha over 255, rounded to the nearest byte; source alpha is doubled
and clamped before blending. AMOD preserves the selected original circuit
alpha for feedback. CT24 supplies alpha 128, CT16/16S expands RGB by shifting
three bits and supplies alpha 0/128, and RC1 alone accepts packed PS-GPU 24.

The host image uses the finest enabled MAGH/MAGV grid and the union of the
relative display windows. Pixel centers sample VCK/scanline positions before
source magnification; DBX/DBY, pitches and wrapped storage remain GPU address
calculations. Disabled circuits and outside regions supply BGCOLOR with zero
alpha. With both circuits disabled the functional mode canvas is 640 by
224 NTSC or 256 PAL lines, doubled for interlace. Field reads use alternating
source lines; frame reads use consecutive source lines for each field. A
deterministic weave retains the last completed opposite field in the output
image. Mode/geometry changes and reset discard that history. This is a host
reconstruction policy, not physical CRT phase or deinterlacer precision.

### Window deinterlacing

`Application::enable_graphics()` selects `ScanoutReconstruction::bob` for the
interactive window. The former unconditional weave combined different moments
on alternating lines: rapid menu movement or a scene cut could leave the old
cursor/scene in half of the displayed rows for one field. This is temporal
combing, reproduced in a lossless60Hz X11 recording of the actual game.

Bob retains the current field's lines and spatially interpolates the missing
lines from their nearest current-field neighbors, with rounded integer channel
averages and edge clamping. It reconstructs after display-circuit merging, so
offset display windows and BGCOLOR remain part of each sampled line. The
existing Vulkan compute merge writes the complete output; no CPU pixel loop,
GPU readback, history image, extra descriptor, new extension, queue or thread
is added. Progressive scanout is unchanged. Field/frame addressing and
EXTWRITE feedback keep their original field semantics and bytes.

`VulkanRenderer::create` exposes the reconstruction as its third C++ argument;
the default remains `weave` for explicit raw-field diagnostics and existing
offscreen image comparisons. Readback returns whichever reconstruction that
renderer selected. The window explicitly chooses Bob; tests can select the
same path without creating a surface. There is no implicit policy based on
surface presence. This does not modify guest GS registers, GIF input, DMA,
VBlank timing or AOT code.

This spatial Bob policy eliminates the previous-field comb but sacrifices
vertical detail on reconstructed lines and can shimmer between fields. It is
not PCSX2's automatic motion-adaptive deinterlacer and does not claim identical
image quality. The independent GPU tests use literal rows for alternating
fields, unchanged-geometry scene cuts, frame mode, odd heights, progressive
output and reset; merged-window edges and raw feedback are also checked.
Raw weave's existing literal/history tests remain in place.

The unique Debug `--jobs 8` scanout route passes 8 cases/497 assertions. The
Release/profiling-OFF interactive original-game load menu was recorded before
and after at 60 Hz (7s/420 frames each), with 20 rapid Up/Down presses. Old footage
shows the alternating previous/current selection; the new footage shows cursor
movement without observed temporal comb. Initial selected files differ, so
this is a local reproduction/fix observation, not identical full trajectories
or a universal image-quality benchmark. Ignored `build/analysis/scanout-combing`
retains videos, frame sheets, key records, logs and a fixed color-ROI row
diagnostic. The latter only identifies local high-frequency alternating rows.
Actual Vulkan execution is RADV pixel-interlock; Cortex-A55 compilation of the
backend/Application is not ordered-attachment or RK3566 runtime evidence.

Feedback samples its own SX/SY and SMPH/SMPV positions directly in VCK/scanline
units. It never samples the scaled host image. A lazily allocated fixed 32 MiB
device buffer holds all 4096 by 2048 possible feedback samples before any raw
memory writes, including original output alpha. This buffer reuses the CLUT
binding only in separate immutable compute descriptor sets; the retained
palette is unchanged. Four storage bindings and 128-byte push constants
suffice, without storage images, descriptor indexing or 64-bit shader types.
Ordered GPU chunks handle destinations which repeat physical pages. Dirty
sources/destinations resolve before snapshotting and affected cache aliases
invalidate after writes. EXTBUF selects OUT1/OUT2 and channel conversions;
EMODA Y/half-Y and EMODC Y/YCbCr use bounded integer arithmetic with the manual
and selected reference's stated coefficients and component ordering. EXTWINT
is published only after completed presentation work. Stop, FLUSH, W1C and reset
retain their ordering through the existing transport. The controlled grouped
ELF and cross-emulator acceptance is recorded below.

The grouped display fixture publishes bounded segments of the original GIF
stream and fifteen privileged registers per step. Each step identifies the
number of real fields to advance. Initial interlaced phase normalization occurs
with feedback disabled; its actual guard fields are published separately. The
reference adapter replays these segments once in order, rather than repeating
the complete upload and draw stream every field. The old non-display cases
retain their existing controlled replay schedule.

The fixture explicitly writes the low SYNCV.VFP bit for interlaced cases; the
other analog timing fields remain outside the virtual raster contract. The
pinned replay path ignores the VSync packet's field byte and copies CSR.FIELD
from the privileged-register image, so the adapter updates that actual image
before each field. MTGS passes the inverse bit to GSvsync. Explicit WeaveBFF
aligns the reference host output row with this programme's published current
CSR parity; record and verify the real GSvsync arguments alongside FIFO data.
The initial missing-VFP/constant-CSR observations are superseded adapter
evidence and cannot establish an emulator field-history discrepancy.

For display cases, PCSX2 final snapshots run without the runner's `-dump`
option, which suppresses those snapshots. Separately labelled diagnostic GIF
packets perform actual post-input local-to-host transfers for the complete
64 by 64 root color/depth surfaces and extra feedback destinations. These
packets only change transfer controls and add no draw or field. The original
guest GIF, schedule and diagnostic input remain separate artifacts. The fixed
version 9 state layout contains an eight-byte obsolete GIFReg; nonzero initial
VRAM and real FIFO observations validate its offset, since zero initialization
alone cannot expose a misplaced field.

Reference images retain their host presentation policy: PCSX2 exports the
fixed virtual CRT canvas, while ReEmotion exports the enabled display bounding
rectangle. Compare every pixel in each declared extent, including the
background outside the bounding rectangle on the fixed canvas. A correct
merged image does not establish a feedback write into local memory. Initial
software and hardware reference probes leave the canonical feedback
destination unchanged. Review complete color, depth, FIFO and display profiles
against the pinned source before accepting a reference gap; retain the
independent GS literals and the mismatches in either case.

Play! continues to execute the complete guest ELF with hardware Vulkan GS
rasterization. Its existing debugger `GetScreenshot` synchronizes GS memory
then calls CPU `ComposeScreenshot`; identify that image as a debugger
composition observation, not a captured hardware merge attachment. Disabled
read circuits and PSGPU24 have no image in that reader. Preserve the actual
remote `NO_IMAGE` error for these controlled cases, alongside full raw memory
and guest FIFO observations. Do not synthesize a replacement reference image.

An incomplete manual capture can resume through the same tool entry. Require
identical ELF and emulator binary/revision identities, archive the previous
report/tool/runtime, execute the entire ELF again in Play!, and verify the
original GIF bytes before reusing any completed PCSX2 observation prefix.
Archive an incomplete case before replay. A completed capture instead uses
the existing comparison route; neither route can accept mismatches without
their complete, separately reviewed observation profiles.

The selected software reference leaves feedback absent from canonical local
memory. Accept that gap only when complete root color/depth, real guest FIFO
and extra target reads match the exact unchanged-memory profile. Its complete
merged display must match either the literal image or the separately predicted
host bilinear/FRAME-phase and retained-history profile. A missing write never
excuses an unrelated depth, transfer or image difference.

The labelled hardware reference has additional exact observations. Target
upload applies `RTA_CORRECTION` using `128.25/255`; alpha 64 becomes 127 in the
target, then the display shader doubles it again. Six controlled complete
images expose weight 254/255 instead of the software reference's 128/255.
Its post-feedback blend rounds red 25.5 to 26 rather than the selected integer
reference's 25. The first wrapped FIFO read fails to materialize the dirty
low-address target and returns zero; an explicit root read then makes that
target available to the following complete wrapped diagnostic. Check that
entire ordered sequence. The controlled PSGPU24 upload yields no usable
hardware display target, while the software final image and complete physical
CT16 source read remain available. The independent GS literals remain the
comparison target for all of these observations.

Play!'s debugger composition uses alpha over 128, omits BGCOLOR and field
history, and divides each circuit's display coordinates before combining
them. The zero-alpha top layer still forces opaque output alpha over uncovered
black. Complete image profiles describe these differences. Its recurring
local-read path queues a GPU copy but skips submission/wait before copying
the staging data: the render-alias case returns 96 previous canary words, and
the upload-alias case returns 96 words from the preceding blend. Preserve and
check those exact byte sequences separately from the fresh synchronized RAM.
The same upload-alias case exposes its rounded CT24 transfer length: 24 bytes
become 32, so two zero-padding pixels incorrectly overwrite the next row.
Check both overwritten pixels and every other root color/depth pixel. PAL
observations also retain the actual CRT mode; a debugger image cannot establish
the reference's field frequency after a direct SMODE1 write.

The window path letterboxes the result into a transfer-capable UNORM swapchain.
Resize/out-of-date rebuilds the swapchain; minimized drawable sizes defer host
presentation. FINISH waits on submissions, not `vkDeviceWaitIdle` per frame.
Device idle is reserved for swapchain teardown/recreation and final destruction.

## Indexed textures and retained CLUT

## Bounded transfers and guest FIFO readback

IMAGE and HWREG feed one byte/pixel cursor, including split 24-bit pixels and
odd final T4 nibbles. TRXDIR captures the rectangle and formats. Other state
writes publish complete pending pixels before their effects; a new direction
or reset discards only an incomplete pixel tail. Upload scratch is bounded at
64 KiB, independent of the declared rectangle or 4 MiB VRAM size. Large uploads
wrap physical addresses in order; each chunk uses parallel compute when its
own addresses are injective, otherwise bounded serial GPU work. Dispatches
stay below the portable workgroup-count limit. Input padding never becomes
additional pixels, and CT24/high-index/sub-byte writes preserve other lanes.

TRXDIR2 copies between all supported equal-bpp storage layouts without texture
or palette conversion. Independent regions run parallel compute. Overlapping
physical pages or repeated destination pages use ordered GPU chunks of at most
1024 pixels, with no ordinary-copy host readback or fence. X coordinates wrap
at 2048 for this pinned software policy. Footprint tracking shares logical-page
identity across both sides of that wrap, so two individually injective pieces
cannot race on one repeated page. DIR handling includes PCSX2's empirical
same-page backward-copy shortcut; it deliberately does not substitute a blanket
source snapshot. Absolute Z-bank XOR includes non-page-aligned TBP/SBP/DBP.
A color-format physical-cell upload independently checks all four Z formats.

TRXDIR1 starts guest download. BUSDIR accepts 0/1; reversal blocks general GIF
input while privileged registers remain accessible. Compute packs raw 4/8/16/24/32
pixel bits into a bounded linear buffer. A 64 KiB FIFO prefetch serves small
reads from owned host staging; queries publish actual available padded bytes
without GPU work or cursor consumption. Transfer padding is rounded to 16 bytes
and returned as zero, a functional emulator choice rather than a physical GS
claim. Incomplete or oversized requests fail instead of manufacturing further
data. New TRXDIR/reset invalidates prefetched bytes. The canonical VRAM stays
on the GPU; this FIFO response is not a CPU VRAM mirror.

The existing two SPSC endpoints carry synchronous FIFO requests and completion
replies. A consumer-owned fixed response buffer is published before the reply;
the execution owner copies it before publishing another request. VIF1 STAT FDR
selects reverse access, and FQC reflects remaining data up to sixteen quadwords.
CPU FIFO reads and normal reverse DMA1 use checked owned scratch. DMA validates
RAM/scratchpad bounds and existing protected-memory policy before requesting
bytes, updates MADR/QWC after committed chunks, and publishes completion/IRQ
only after the whole transfer. A later failure retains earlier writes and
progress. Cancellation releases a blocked response wait. No additional queue,
production thread, guest-debug MMIO or public execution C ABI is introduced.
GIF DMA2 reverse access and VU1/GIF-path work are not supplied by this channel.

Stage4 adds 28 grouped cases (197 total): same-bpp conversions, all four overlap
directions, HWREG/IMAGE composition and 13 real guest DMA downloads. Every
384-byte download is compared independently, including literal guest word
reports and final PASS/FAIL. Auto/interpreter compare all 197 color/Z images.
PCSX2 GS dump ReadFIFO2 requests are instrumented at the unmodified reference's
`GSInitAndReadFIFO` return; the adapter checks the reference ELF's host ABI and
records actual returned bytes, rather than treating the dump event as output.
GDB is a manual-validation dependency only. Original169 GIF streams stay
byte-identical.

The fixed software reference exactly matches 196 cases. Its PSMT4 ReadImageX
lambda does not increment `pb`: only the first output byte is defined, with
383 bytes of uninitialized data in each controlled request. Keep the direct
failure, all bytes and mismatch positions; do not change the `0x22` literal
stream or count this as an exact match. A separately labelled T4-to-T4HL local
copy followed by T4HL readback verifies all 384 bytes in four requests through
the same software reference. The companion's different input is saved explicitly.
This is a primary-reference gap, not a relaxed tolerance or a source patch.

Play! has 97 exact matches and 100 reviewed differences. Its missing read handlers
for CT16S, Z16 and three T4 layouts preserve the complete `0xdeadbeef` guest
sentinel, with five read FAIL reports and guest exit 1 retained. The tool checks
that exact serial observation separately from ReEmotion's literal PASS/exit 0.
Missing local-copy format branches, snapshot/ignored-direction behavior, partial
24-bit HWREG composition and float texture conversion also have strict full-image
profiles. Saved PCSX2 color/Z/FIFO bytes are rechecked against current literals
when comparing existing evidence; result flags alone are not acceptance.

Core/synchronization validation includes 35 GS tests and 806405 assertions,
including uploads larger than VRAM, phase changes at 64 KiB, repeated pages at
X wrap, padding, dirty color/depth readback and one-prefetch small reads. The
existing TSAN route covers FIFO response publication, ring reuse and cancellation.
Cortex-A55 compilation includes both GS and the VIF/DMA device implementation.
The actual GPU path remains RADV pixel interlock; attachment shaders/configuration
are structurally checked and RK3566 execution remains unclaimed.

Five equal-input Release samples give 4.611 ms per 1024 warm direct draws
(retained Stage3 binary 4.970 ms),7.168 ms per 1024 local format copies and
3.229 ms for 32 FIFO transfers, each read in 24 small pieces. Copies have one
descriptor update, one final submission/wait and zero CPU readback/texture
decodes. FIFO prefetch has 32 explicit submissions/waits and 12288 bytes read,
rather than one wait per small piece. These are measured RADV workloads,
not physical GS or RK3566 performance estimates.

## Storage format roles and wrapped memory

Stage 3 adds 20 literal cases to the existing single ELF (169 total). All
match PCSX2 software, including raw Z24 high-byte canaries in ReEmotion and
Play! observations; PCSX2's exported Z24/CT24 images omit that unused byte.
The previous 149 GIF inputs are preserved. The complete Play! run has 89 exact
matches and 80 strictly recorded differences. New observations include its
missing Z16 branches in host upload/framebuffer dispatch, float texture channel
conversion, missing Z24 TEXA expansion, AEM clearing alpha-one black, and
unmasked addresses beyond 4 MiB returning zero on the tested driver. Each
reviewed profile checks all 4096 color/depth pixels against explicit alternate
values; the nonuniform Z16 framebuffer profile also fixes the observed halfword
pattern. These fingerprints are evidence for this fixed run, not GS expectations
or portable driver tolerances.

Core/synchronization validation passes 25 GS tests with 436221 assertions,
including wide-pitch wrapped render targets and dirty-Z-to-texture reuse with
no intermediate CPU readback. Both shader paths pass Vulkan 1.1 SPIR-V validation;
the executed GPU path is RADV pixel interlock. Cortex-A55 objects compile, but
neither this check nor the retained Mali profile establishes board execution.
Five Release samples give 4.662 ms per 1024 warm direct draws (retained Stage 2
binary 4.578 ms), with one descriptor update, one final submission/wait and zero
texture decodes/readback. Those historical results precede the final functional audit described below.

Color rendering accepts CT32/24/16/16S and the corresponding Z32/24/16/16S
storage permutations. A color view of Z memory remains RGBA8_UINT; an actual
Z attachment remains R32_UINT, with separate role keys and bounded cache slots.
DATE, FBA, FBMASK and packing use the color component width while the actual
PSM controls physical swizzling. Texture decoding accepts these eight direct
formats and all five indexed formats. Z24 and Z16/S textures apply TEXA/AEM
like their color counterparts, after reading the depth storage permutation.
Depth attachments accept only the four Z formats; indexed framebuffer formats
are rejected. Display format handling is separate from rendering storage.

Physical pitch remains independent of a raster view's dimensions. Pitches up
to 4032 pixels retain their real page stride while image width stays bounded
at 2048. Cache footprints cover wrapped physical pages and nibble lanes;
read-only texture views can repeat physical pages. The canonical path also
admits repeated active raster pages and simultaneous color/depth storage aliases
through bounded canonical-memory compute batches. Its final integrated acceptance remains separate from the historical Stage 7
evidence and does not establish physical GS scheduling.

PSMT8, PSMT4, PSMT8H, PSMT4HL and PSMT4HH use explicit bit locations.
The packed formats have independent page/block/column permutations; high formats
share CT32 words while preserving the other byte or nibble lanes. Odd-pixel
T4 transfers consume only the requested nibbles. Host transfers also support
PSMCT16S. Addresses wrap modulo 4 MiB, including unaligned texture/CLUT
bases. Narrow indexed TBW uses the actual integer page stride: TBW 64 has
zero pages per row for T8/T4, so later rows can replace earlier pixels.
Upload footprints detect repeated logical pages, retaining parallel compute
for independent writes and bounded, ordered GPU chunks for overlapping writes.
Neither path reads VRAM back to the CPU. A conflicting upload first resolves
dirty color/depth aliases, then invalidates every overlapping cached view.

TEX0 and TEX2 writes execute CLD at register acceptance, independently of drawing.
CLD 0 retains the palette, 1 loads unconditionally without changing comparison
registers, 2/3 load and set CBP0/1, and 4/5 load and update only on a changed CBP.
Both drawing contexts share the retained palette and comparison registers.
Reserved CLD 6/7 fail. TEXFLUSH orders preceding work without inventing a CLUT
reload. CSM1 accepts CPSM32/16/16S; the bounded CSM2 profile accepts CPSM16,
CSA zero and explicit CBW/COU/COV. Unloaded palette entries fail before sampling.

Nonzero CSA follows the pinned PCSX2 empirical model, rather than claiming
physical GS precision. For 32-bit indexed-eight sampling, the bank is
`min((index & 240) + (CSA & 15) * 16, 240)`, followed by the low four index bits.
The corresponding load writes absolute banks from CSA through bank 15. For
16/16S entries, loading and sampling use a continuous `CSA*16 + index` window.
A fixed 2 KiB GPU palette accommodates these extended empirical windows without
wrapping into unloaded entries. The first 1 KiB retains the split low/high
halfword organization for 32-bit entries. A separate known-halfword mask prevents
zero-filled allocation from becoming fabricated palette state. This extension
is simulator compatibility evidence; the manual's physical CLUT is 1 KiB.

Index images contain integer indices, not expanded colors. Each nearest lookup
fetches the retained palette entry, expands 16-bit RGB and applies TEXA/AEM.
Bilinear filtering interpolates the resulting four colors. TCC, TFX, alpha/depth
tests and STQ share the existing drawing equations. Palette changes do not
force index-image decoding or descriptor replacement.

## GPU VRAM and bounded resource reuse

A device-local 4 MiB storage buffer owns canonical VRAM. Compute kernels perform
host-to-local bit writes, swizzled color/depth/index decoding, render-image to
raw-memory alias materialization and CLUT loading. A 16 MiB coherent upload
arena carries copied payloads, while a 16 MiB device-local scratch buffer feeds
buffer-to-image copies. No host VRAM shadow supplies rendering data.

All kernels and raster passes use the same graphics/compute queue. Explicit
barriers order upload, decode, CLUT, raster and scanout accesses. Consecutive
compatible draws stay in one render pass. Exclusive 32-bit destination words
use masked stores; packed fields sharing a word use integer atomics. The fixed
compute local size is 64; there are no subgroup-width assumptions, 64-bit
atomics, descriptor indexing, runtime descriptor arrays or update-after-bind.

Caches track 512 physical 8 KiB pages and eight nibble lanes. Writes invalidate
only intersecting pages and lanes: CT24 leaves high-index texture data valid,
and palette data changes do not invalidate unrelated index images. Dirty image
aliases resolve with compute before conflicting reads or writes. The eight
color, eight depth and 64 texture slots use bounded reuse and least-recent-use
eviction. Each surface/texture cache additionally has a 64 MiB budget measured
from actual Vulkan image allocations. Active color/depth views are protected
while trimming. Paired framebuffers and 128 cached graphics descriptor sets and 32 compute descriptor sets
are bounded; view destruction first completes outstanding uses.

There is no fence wait per palette load, texture decode or alias conversion.
Submissions drain for FINISH/SIGNAL, explicit host observation, arena/cache
capacity, presentation synchronization or teardown. Read-only renderer counters
report uploads, decodes, CLUT loads, descriptor updates, submissions, waits and
readback bytes. They add no guest MMIO or execution C ABI.

## RK3566 capability boundary

The retained ARM Mali-G52 g29p1 probe reports Vulkan 1.3, ordered color attachment
access, eight color attachments, 35 storage-buffer bindings per stage, a 2 GiB
storage-buffer range and 384 compute invocations/workgroup. Its queue supports
graphics, compute and transfer. The renderer checks its smaller requirements
before logical-device creation and prefers the tile-local ordered-attachment
path. Fragment interlock and extended storage-image formats are not required
for that path. All shaders target Vulkan 1.1 SPIR-V.

The retained probe does not establish R8_UINT's combined sampled/transfer usage.
Configuration queries that usage and chooses compact R8_UINT indices when it
is available; otherwise it uses R32_UINT indices entirely on the GPU. Recorded
RK3566 capability tests cover both choices without enabling descriptor indexing.
Actual compact and wide index drawing is checked on the current AMD hardware.
The RK3566 profile test is structural evidence, not a product execution result;
ordered attachments on RK3566 still require an actual board run. The independent
board benchmark and feature probes do not substitute for that acceptance.

## Canonical raster, boundaries and acceptance

Independent image views keep the ordered-attachment or pixel-interlock fast
path. Geometry extending beyond FBW, repeated physical pages and simultaneous
color/depth aliases use a separate compute pipeline on canonical VRAM. One
invocation owns at most 1024 candidate pixels per batch, with device barriers
between batches and primitives. Shared source/pixel helpers retain the same
texture, fog, alpha/depth, blend and mask equations. The selected software
reference commits Z before color; canonical loads happen before either commit.
No CPU pixel renderer or ordinary per-draw host wait/readback is introduced.
This ordered functional stream is not a claim of physical GS pixel scheduling.

The canonical path computes fixed-coordinate edge determinants as two B32 words
with extended multiplication before converting to float interpolation weights.
A determinant of one survives cancellation of products larger than signed B32.
Constant attributes and unsigned depth retain relative integer/float bases.
Float affine interpolation and filtering still do not claim physical GS DDA
rounding. Line Z prestep saturates using unsigned integer limits before any
conversion: values beyond B32 become zero or UINT_MAX, while the integer base
never passes through a float. Focused literals cover both overshoot directions,
four Z formats and both raster routes. Nearby Q exponents use a common exact
binary scale when necessary;
its signed exponent restores the original dynamic LOD. Wider exponent spans
use per-vertex mantissas/exponents and projected ratios in immutable draw state.
The shader derives complete barycentric determinants and rescales contributing
positive Q terms before interpolation, preserving small-Q vertices and large-Q
interior contributions without Float64 or Int64. Lines use their checked actual
prestep endpoints. Ordinary inputs retain fixed-function interpolation. Tiny
coordinates retain a normal
nonzero representative of their sign near zero, avoiding denormal flush-to-zero
changing nearest repeat. This is a functional precision choice, not a hardware
subtexel-accuracy claim.

Declared TW/TH remain separate from decoded allocation extents. REGION_CLAMP
admits its maximum coordinate plus one; REGION_REPEAT admits mask-or-fix plus
one, independently per axis and mip level. Logical normalization, repeat and
LOD continue to use TW/TH. All seven immutable views are allocated/pinned while
only the fixed LOD's sampled level(s) are decoded; varying Q conservatively
materializes every admitted level. Unselected allocations remain data-invalid
until selected. Inverted region bounds, invalid UV/STQ, unsupported line
presteps and texture dimensions fail before current draw effects. Legacy memory
dispatches split at the Vulkan 1.1 minimum workgroup-count limit.

Cached surfaces aggregate dirty bounding rectangles and their physical pages.
GPU writeback covers that rectangle instead of the whole allocated image;
texture invalidation names pages potentially changed by each draw. Unchanged
holes in an aggregate rectangle remain resolve dependencies, so a later upload
cannot be overwritten by a stale bounding flush. Cache budgets and partial
color/depth/lane masks are unchanged.

CSR FLUSH/reset commits accepted complete upload pixels before discarding only
an incomplete pixel tail and unfinished parser state. Reset materializes pending
GPU work, drops cached views/field history, clears private register shadows and
filters late SIGNAL/FIFO observations by sequence. The independent GIF control
register remains separate. Reset clears the EE owner's SMODE1 latch; CMOD zero
retains the continuing functional raster clock, retired fields, timer counts,
phase and pending EE flags until an explicit known video mode changes it.
This avoids reinterpreting or replaying already retired time.

The grouped fixture adds raw alias and texture-boundary inputs, with full color
and observed-depth comparisons. Shared-Z inputs explicitly copy their actual Z
storage into the existing observation bank; repeated-page inputs also compare
the final physical page beyond the ordinary root oracle. PCSX2 uses separate,
labelled post-input FIFO diagnostics for canonical pages, without inferring
unobserved bytes from zeros. The final integrated acceptance below includes current native/SDL execution
and the combined reference report. ReEmotion implements only hardware Vulkan rendering: canonical aliases
execute in compute shaders, with no CPU pixel renderer or software-ICD fallback.
PCSX2's selected software GS is an offline validation reference only.

The maximum 2048-by-2048 scanout test executes two GPU dispatches, checking all
output pixels as well as both sides of the 65535-by-64 boundary. This is actual
execution evidence for scanout splitting. The additional legacy-dispatch split
is defensive structure; legal current texture dimensions do not exercise two
legacy chunks. Core/synchronization checks cover normal and canonical paths,
while the retained transport TSAN route checks reset/reply ownership separately.

### Executed functional acceptance

The unique Debug `--jobs 8` runner completes all five selected integration tests.
Its current GS target passes 67 tests and 1,594,437 assertions. Auto and
interpreter each pass all 417 literal cases; auto reports one actual native
entry with no interpreter fallback, and interpreter reports zero native entries.
The 417 complete 4 MiB snapshots per engine, guest FIFO bytes, display buffers
and metadata are identical across 616 paired artifacts. Test-binary, package
and ELF hashes are recorded before execution and checked afterward.

Original SDL three-image regression passes with collection enabled and disabled.
Ordinary host ownership/transport tests pass all 19 cases; the existing TSAN
route passes those 19 cases and three compiler concurrency cases with fatal
diagnostics. Default-OFF collection passes 66 GS tests and 1,591,023 assertions
under Vulkan core/synchronization validation, including the maximum scanout and
new line-depth saturation cases. The two focused ON collection/depth tests pass
139 assertions. OFF preprocessing and an `-O0` compile confirm absent counter
storage and recording expressions.

All seven shader modules validate for Vulkan 1.1, including ordered input
attachments, ordered pixel interlock and the local-size-64 canonical compute
path. Nine current Cortex-A55 objects compile. Actual hardware execution is
RADV Renoir pixel interlock/compute; ordered attachments and the recorded RK3566
capability profile are structural evidence, not board execution. Runtime has no
LLVM dependency, and CPU Vulkan devices remain rejected.

The combined same-input reference report accepts 343 PCSX2 literal matches and
74 documented differences, plus 118 Play! literal matches and 299 documented
differences. The ordering, precision and capture-only distinctions below retain
actual failing reference values and serial/exit observations; they do not change
any independent literal. The earlier 356 GIF streams are byte-identical.

Retained five-sample Release records precede the final line-correctness and
collection-gating changes. They are historical data, not current-binary timing
claims. Further optimization and timing experiments are deferred under the
current instruction to complete functionality and collect data only. Physical
GS scheduling/DDA/filter precision, RK3566 execution, VU1/GIF arbitration and a
game-compatibility campaign remain outside this functional acceptance.

### Optional profiling collection

The [project profiling contract](profiling.md) owns the project-wide
`REEMOTION_ENABLE_PROFILING` CMake option and same-named numeric C++ macro,
default `OFF`. GS is the first supported module. Its existing seven counters
remain owner-confined and expose a nonblocking snapshot; disabled collection
removes both their storage and recording statements even without optimization.
A project enabled-state query distinguishes disabled collection from zero work.
This adds collection only, with no rendering optimization or additional timing
experiment.

### Stage 8 reference ordering and capture precision

All 417 controlled inputs have been replayed with the software renderer's actual
constructor argument verified as zero. The original 356 GIF byte streams remain
identical. Primary PCSX2 matches 343 literals and has 74 reviewed differences;
Play! matches 118 and has 299 reviewed differences. These include the earlier
recorded observations; independent color/depth literals are unchanged.

Five new PCSX2 differences are its solid-rectangle shortcut: the four depth
formats with ALWAYS and the CT32 alpha-mask case. `GSDrawScanline::DrawRect`
explicitly calls overlapping color/Z results undefined, and writes the entire
Z rectangle before the entire color rectangle. The complete shared region then
contains color in both interpretations. The canonical renderer instead retains
an explicit row-major pixel stream with Z before color per pixel. Ordinary
GEQUAL/GREATER scanlines match these controlled stream literals at verified
zero extra workers. This is a functional scheduling policy, not physical GS
ordering evidence.

Four further PCSX2 differences are REGION_CLAMP below MIN, both selected mip
clamps and the first context of the two-context case. `GSRendererSW` limits the
bounds to the size from `GetFixedTEX0Size`, including the shifted mip extent.
Its observations are respectively `0x80000303`, `0x80100101`, `0x80100101`, and
`0x80000303`/`0x80000606`, with Z 20 throughout. Manual region addressing ignores
the nominal size; the independent literals preserve that rule. Every pixel is
checked against the separate, closed reference profile.

The new Play! region observations retain its known floating texture-byte
conversion (including alpha 128 becoming 127), and its wrapped source returns
zero. Shared-Z cases also expose missing depth-format arms in the local-copy
shader; the explicit Z-to-Z observation copy leaves the old bank unchanged.
The missing Z16 upload arm exposes alternating `0x000a`/`0xab00` halfwords in
that bank. These remain complete color/depth comparisons, not screenshot-only
acceptance.

Three Play! spatial alias observations require a narrower review: repeated-page
blending in CT32/CT24 and shared Z16 GREATER. Pixel interlock orders screen
locations, which need not be distinct physical words. The saved captures contain
uneven updates, including 32 unchanged color pixels in the Z16 case. The tool
checks the exact full observed color/depth fingerprint and marks these as
`capture_only_difference_review`; it accepts no arbitrary mixture or tolerance.
A different capture requires a fresh review. These saved observations establish
neither deterministic reference behavior nor physical GS accuracy.

## HLE and compile-time discovery

Generic syscall transport supplies SetGsCrt's NTSC/PAL clock and interlace/field
selection and GsGetIMR/GsPutIMR, including explicit interrupt IMR aliases. The
functional NTSC/PAL `_GetGsDxDyOffset` service validates all four guest outputs before
writing zero board corrections. It is not a ROM calibration table or support for
other CRT modes. No new import signature, Machine layout or container revision
is required. Guest gsKit continues to write privileged display registers.

The Stage 7 implementation currently carries CSR field parity through each
ordered presentation command and captures SMODE1 and feedback controls in the
main-thread scanout record. Accepted CMOD 2/3 writes select virtual NTSC
60000/1001 or PAL 50/1 fields/s and H-SYNC 15750000/1001 or 15625/1 Hz.
Completed fields, timer counts, interrupt flags and BUSCLK prescaler remainders
survive. A changed frequency begins a new common raster phase at the current
cost; repeated mode/high-half writes retain that phase and rejected port writes
cannot change it. Other CMOD values retain the configured functional clock.
This is an explicit functional phase policy, independent of host pacing and
physical CRT timing. Dual merge, field reconstruction and feedback GPU work
are implemented and pass the controlled Stage 7 acceptance.

Indirect-target analysis keeps address-building hints through a branch/return
slot and models unrelated 64-bit shift destination clobbers. These are guarded
full-B64 dispatch candidates, never constant-register proofs. Callback-root
analysis also recognizes bounded registration forwarders that save a fresh
argument across a completely proven register-only SDK leaf. Stack facts are
byte based; overlapping/unknown writes invalidate the callback proof. Targets
still require executable guest bytes and Runtime registration validation.

## Development and evidence

Stage 7 extends the grouped ELF to 356 cases, including 62 display/feedback
cases. Both engines finish with literal serial PASS, identical complete 4 MiB
memory snapshots, identical guest FIFOs and identical output buffers. Auto
records one native entry and no fallback; interpreter records no native entry.
The previous 294 published GIF streams remain byte-identical. The unique Debug
runner passes 48 tests with 1,299,613 assertions, while separate Vulkan core
and synchronization validation passes 47 tests with 1,296,689 assertions.
Original three-image SDL regression, the existing transport TSAN route, both
shader structures and eight Cortex-A55 compilation objects remain valid.

Primary PCSX2 matches 291/356 literals, with 65 exact reviewed gaps. Its
software display matches 58/62 complete fixed-canvas images; four host
filtering/history profiles account for the remaining image differences.
The explicitly labelled hardware secondary has 51 literal display matches,
ten complete reviewed image profiles and one missing PSGPU24 target. Every
secondary memory/FIFO/image observation must also match its literal or its
complete reviewed profile. Play! has 109/356 exact matches and 247 reviewed
differences. Its debugger composition matches 38/62 literal images, 21 complete
profiles and three actual NO_IMAGE errors. The full ELF reaches its reference
exit with the actual expected failing serial reports intact. Capture records
the channel offset before guest entry, reads a bounded complete interval and
archives old portable channels when resuming, preserving source identity and
earlier failed capture attempts.

Five equal-input Release samples cover 18 workloads. The median for 1024 warm
direct draws is 5.059 ms versus 5.046 ms for the retained Stage 6 binary; both
retain one descriptor update, one final submission/wait and zero readback.
Thirty-two dual merges take 3.471 ms, and 32 sampled feedback fields take
3.959 ms. They perform 32 field completions, 32/64 descriptor updates from the
per-submission pools, and no texture decode or CPU readback in the measured
interval. Current execution is RADV pixel interlock. Ordered attachments and
the retained RK3566 profile have structural evidence; board execution remains
unvalidated. Those Stage 7 results precede the canonical raster and complete
boundary/reset acceptance described above.

The grouped GS suite includes independent literal color/Z expectations for
depth comparison, unsigned flat B32 Z, narrow formats and Z24 canaries,
alpha-failure combinations, masks, sprite/XYZF rules, STQ input encodings,
tag Q reset, varying-Q triangles, UV switching, both contexts and strip/fan
control. Cases publish a bounded owned GIF stream and stop after FINISH for
manual reference observation. A draw strip outside the 64x64 oracle makes
eliminated test draws observable through PCSX2's existing per-draw exports;
all engines receive the identical strip. Host tests separately cover uploads,
invalid coordinates, simultaneous color/depth overlap rejection and checked
read bounds. Grouped ELF cases exercise depth uploads after drawing, color/depth
alias transitions, Z16-to-Z32 reinterpretation and eviction of ten depth views,
without an intermediate FINISH or observation flushing their dirty state.
Varying-Q triangles, strips and fans share the same independent band oracle;
context-one STQ uses different frame, TEST, ZMSK and texture-size registers from
context zero.

Guest serial reports establish FINISH progress and the final guest result.
Main-thread VRAM observations print independent actual/expected color and Z
samples plus separate PASS/FAIL results, and compare every oracle pixel. The
serial FINISH result and screenshot existence alone cannot accept a case.
Invalid inputs are host boundary tests: rejection terminates a GS stream, so
embedding them inside the successful grouped ELF would break its existing exit
contract. Auto/interpreter execution records preserve actual native-entry
counts, fallback state, checked case count and guest exit status; reference
checkpoints retain EE registers as well as GS register/RAM snapshots.

Build PCSX2's existing runner at the pinned revision with its development
dependencies (including SDL3) available through the selected dependency prefix.
No Qt UI or window server is required. Keep the Vulkan backend enabled so the
surfaceless output device can initialize; the requested GS renderer remains
software. The runner needs the source resource tree beside the executable:

```sh
cmake -S "$PCSX2_SOURCE" -B "$PCSX2_BUILD" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PCSX2_DEPS" \
  -DENABLE_QT_UI=OFF -DENABLE_GSRUNNER=ON -DENABLE_TESTS=OFF \
  -DUSE_VULKAN=ON -DWAYLAND_API=OFF -DUSE_BACKTRACE=OFF
cmake --build "$PCSX2_BUILD" --target pcsx2-gsrunner --parallel 8
cmake -E copy_directory "$PCSX2_SOURCE/bin/resources" "$PCSX2_BUILD/bin/resources"
python3 tools/validate_gs_homebrew.py --pcsx2-self-test \
  --pcsx2-gsrunner "$PCSX2_GSRUNNER" --output-dir "$SELF_TEST_OUTPUT"
```

The pinned runner's `-swthreads` option writes `SWExtraThreads`, while the
configuration loader reads `extrathreads`. The adapter supplies the runner's
existing `-ini` override with `EmuCore/GS` / `extrathreads = 0` and uses debugger
constructor probes to record the actual argument as zero. No PCSX2 source
modification is needed. Earlier Stage 1–7 and initial Stage 8 command-line-only
captures used extra workers; retain them as historical evidence, and replay the
primary software inputs with the corrected configuration before Stage 8
acceptance. The corrected red/initial-memory/display bootstrap passes.

Run the bootstrap before product changes, then use the existing manual reference
tool outside ordinary regression discovery:

```sh
python3 tools/validate_gs_homebrew.py --suite-depth-stq --headless \
  --elf build/homebrew/homebrew-gs/homebrew-gs.elf \
  --client "$PLAY_DEBUG_CLIENT" --play "$PLAY_BINARY" \
  --pcsx2-gsrunner "$PCSX2_GSRUNNER" --output-dir "$REFERENCE_OUTPUT"
python3 tools/validate_gs_homebrew.py --compare-existing \
  --reemotion-artifacts build/homebrew/homebrew-gs \
  --output-dir "$REFERENCE_OUTPUT"
```

Play! runs the actual EE ELF on hardware Vulkan, preserving breakpoints, raw GS
RAM, screenshots and literal serial reports. PCSX2 uses the inspected GSState
version 9 encoding and its existing surfaceless runner, explicitly selecting
software GS with no extra raster workers. Its Vulkan device carries output;
this is not a software ICD fallback in ReEmotion or Play!. The adapter handles
only these initialized test inputs and pins the PCSX2 source revision. It
does not convert arbitrary Play! states or alter PCSX2 source. RGB and separate
alpha PNG exports reconstruct raw color/Z words; ReadPixel24 cannot observe
unused high bytes, which remain checked through raw RAM in Play!/ReEmotion.
The comparison records ELF hashes, full inputs, mismatches and engine-specific
artifacts. Agreement is reference execution evidence, not physical GS proof.

### Executed depth/STQ reference comparison

The 41-case grouped ELF was executed through both ReEmotion engines and Play!,
and its published GIF bytes were replayed through PCSX2. ReEmotion auto used
actual native EE entries; interpreter bypassed them. Each engine's 64x64 color
and depth observations matched the independent literals. PCSX2 matched all 41
cases, subject to the exported unused-byte limitations above. Play! matched 29
cases exactly and had the following twelve retained discrepancies. These are
reference failures against the original literals, not replacement expectations.

| Play! cases | Exact observation and source explanation |
| --- | --- |
| `z_unsigned_b32` | GREATER rejected `0x80000001` against `0x80000000`, preserving old color/Z. The Vulkan vertex path converts uint Z to float divided by 2^32, collapsing adjacent B32 values. |
| `alpha_rgb_only_ct16` | Raw color `0xa191`, expected `0x2191`; Z stayed 10. Play! disables alpha writes for RGB_ONLY without the manual's non-RGBA32 FB_ONLY exception. |
| `stq_ad`, `stq_packed_q`, `stq_tag_q_reset`, `stq_reglist`, `uv_after_stq`, `stq_context_one` | Raw color `0x7ffe0000`, expected `0x80ff0000`; Z was 20. The observed one-step loss in nonzero color/alpha channels is consistent with the float texture normalization and truncating integer conversion path on this driver. |
| `stq_triangle_q`, `stq_triangle_strip_q`, `stq_triangle_fan_q` | The same color conversion plus red/green/blue/yellow runs of 17/16/15/16 pixels, versus literal 16/16/16/16. Play!'s vertex shader adds a half-pixel position offset, and nearest sampling converts the projected floating coordinate to integer. |
| `stq_sprite_q` | First column `0x7ffe0000`, remaining columns `0x7f00fe00`; expected all `0x80ff0000`, Z 20. Play! divides the two sprite endpoints by different Q values; the functional contract and PCSX2 use the second Q throughout. |

The manual tool retains `play.passed=false`, mismatch counts and first differing
coordinates for these cases. It recognizes only the exact reviewed full-image
fingerprints; any other result fails acceptance. The top-level report explicitly
distinguishes acceptance with documented reference differences from agreement
of all references. It never introduces a numeric tolerance or changes literals.

The inspected Play! source is `a988affa` plus headless support commit
`16e908706f5f172eb6deb936276fcb43b3d52e09`; PCSX2 is
`3c8df07e8e367caef8386fd949d6ca44bf2f7ad0`. The report records the actual ELF
and reference binary hashes, and the comparison-tool hash. A full literal-red
PCSX2 replay self-test completed before product implementation. Actual Vulkan
execution used AMD Radeon Graphics / RADV Renoir and the ordered pixel-interlock
path. Both shader variants pass compilation/SPIR-V validation and configuration
structure tests; rasterization-order attachments were not executed on hardware.
GS DDA precision, Q mantissa truncation and broader hardware accuracy remain
separate work. The original SDL Hello retains its complete image regression.

### Executed indexed/CLUT comparison

The expanded grouped ELF has 88 cases: the original 41 GIF streams are byte
identical, and 47 cases cover indexed layouts, retained CLUT controls, CSA,
CSM1/2, TEX2/TEXFLUSH, both contexts, dirty palette aliases, color filtering,
TCC/TFX, TEXA/AEM and high-byte/nibble canaries. Every color and Z pixel is
checked independently. The pinned PCSX2 software replay matches all 88 cases.
Play! matches 33 exactly and retains 55 documented full-image discrepancies,
including the twelve depth/STQ observations above. Reference reports distinguish
literal agreement from acceptance with reviewed simulator differences.

| Additional Play! behavior | Source evidence and retained result |
| --- | --- |
| 32-bit palette colors and direct canary reinterpretation | `CDrawUtils::GetClutColor` uses normalized float colors; desktop drawing converts them back with truncating `ToInt(color*255)`. The reviewed driver loses one in nonzero channels. Exact literal tables, rather than a tolerance, recognize all grid pixels. |
| 16/16S palette colors | `CMemoryUtils::PSM16ToVec4` divides five-bit RGB by 31. The functional manual/PCSX2 model shifts left three. Source expansion and float conversion explain the separate exact 16-bit grid tables. |
| Indexed-eight nonzero CSA | `CClutLoad::CreateLoadPipeline` and `GetClutColor` use the eight-bit index without CSA for load and lookup. Both clamp tests read the unshifted index-16 color, while the continuous-window tests overwrite the earlier retained bank. |
| Partial retained bank | Vulkan `SyncCLUT` selects cached regions by palette key and only reuses the last full indexed-eight fill in a special no-load path. The partial-bank case returns `0x7ffb5802` instead of the retained green bank. This records the actual fixed-sequence cache observation; it is not a new GS rule. |
| Draw then reload palette | `CheckSpriteCachedClutInvalidation` handles an 8x16 sprite extent. The controlled 64x64 update retains red across the output instead of reloading blue on its right half. |
| AEM, black RGB and alpha bit one | `CDrawUtils::ExpandAlpha` suppresses black for either alpha bit. Manual section 3.4.6, printed page 54, retains TA1 when the bit is one; PCSX2 agrees. |

The initial new AEM literal incorrectly expected zero for the alpha-one texel.
Inspection of the manual's two-column alpha table corrected the implementation
and that new literal to `0x80000000`; a separate alpha-zero black case still
requires zero. The initial failed reference report is retained alongside the
completed rerun. Original depth/STQ literals were unchanged. The accepted tool
keeps every Play! mismatch marked as a literal failure and accepts only the
reviewed exact color/depth image, never an error range.

The existing manual entry accepts `--suite-clut` as an alias of
`--suite-depth-stq`. It saves actual GIF input, explicit initial state, reference
binary/source revisions, tool source/hash, screenshots, raw color/depth exports,
coordinates of differences and final guest exit. Configuration, shader caches
and logs stay beneath the selected output directory. The pinned PCSX2 source
is unchanged. No new Python entry, CTest, production thread or executable is
introduced.

The recorded RK3566 profile and both shader paths pass structure checks. The
four GS implementation units also compile to Cortex-A55/AArch64 objects using
the retained board sysroot. This is compilation evidence, not a linked or
executed board product. Actual product Vulkan execution in this increment is
AMD RADV Renoir through pixel interlock; compact and wide index caches run on
that hardware. Ordered attachments remain unexecuted in this product profile.

### Manual Release measurements

The sole manual entry also accepts `--benchmark --gs-tests` and optional
`--baseline-gs-tests`. It runs the existing skipped-by-default GS doctest,
measures five equal-input samples per workload and records each child's peak
RSS with `wait4`. Setup and final literal pixel validation are outside the
enqueue-to-final-fence timer. The baseline binary and source snapshot were
retained before the GPU implementation; no baseline CLUT implementation is
invented. These are local AMD RADV Renoir results, separate from the Debug
runner, without validation layers or competing test execution.

| Workload | Iterations | Median batch time | Median process peak RSS |
| --- | ---: | ---: | ---: |
| Retained direct-texture baseline, measured before implementation | 1024 | 4.961 ms | 51,784 KiB |
| Same retained binary, repeated after implementation | 1024 | 5.206 ms | 51,784 KiB |
| Current warm direct texture | 1024 | 4.870 ms | 47,920 KiB |
| Current cold indexed draw, including cache population | 1 | 0.504 ms | 47,812 KiB |
| Current warm indexed texture | 1024 | 4.822 ms | 47,856 KiB |
| Alternating red/green palette load and indexed draw | 1024 | 17.098 ms | 47,792 KiB |
| Render palette, load palette and indexed draw through GPU aliases | 1024 | 37.694 ms | 47,812 KiB |

Every measured current batch performs one final submission/wait and zero host
readback bytes. Cold population decodes its index image once; the three warm
indexed workloads decode it zero times. Palette and alias batches perform 1024
CLUT loads but only two/four descriptor updates respectively. Warm direct draws
reduce descriptor updates from the retained baseline's 1024 to one. These
counters are checked before observation and provide the mechanism evidence;
the small direct-texture timing change is a local sample, not a general speedup
claim. Process RSS does not measure device allocations. Neither these timings
nor the Cortex-A55 object check establishes RK3566 throughput.

```sh
python3 tools/validate_gs_homebrew.py --benchmark \
  --gs-tests "$RELEASE_GS_TESTS" --baseline-gs-tests "$BASELINE_GS_TESTS" \
  --output-dir "$BENCHMARK_OUTPUT"
```

The unique Debug `--jobs 8` runner completes the 88-case O3 package in both
engines and the original SDL startup/three-image regression. Auto records one
native EE entry with no fallback; interpreter records zero native entries.
The longer grouped input uses a 240-second per-engine observation bound.
Ordinary fake-backend transport tests and the unique TSAN route pass, including
1100 ordered CLUT loads across ring wrap. Both shader variants pass Vulkan 1.1
SPIR-V validation. Actual pixel-interlock execution, compact/wide index drawing
and a 1024-alias stress batch pass core/synchronization validation; no physical
ordered-attachment execution is implied.

Vulkan-Headers v1.3.290 is SHA256-pinned through FetchContent with a local-source
override. The window path uses SDL's Vulkan loader; offscreen verification opens
the public loader with SDL_LoadObject. Runtime does not link LLVM or a Vulkan
SDK library. A hardware Vulkan driver exposing graphics and one of the two
queried rendering paths is required. CMake compiles shaders with glslang, validates
SPIR-V with spirv-val and embeds them through xxd. Build failures are explicit.

Use the sole `tests/run_tests.py --jobs 8` entry. It builds the grouped GS
homebrew, creates its O3 native package and runs the protocol/pixel tests. The
larger original SDL module retains the existing `none` compilation exception;
this is native execution coverage without a new optimization-level matrix.
The runner prepares a fresh SDL ELF/package and runs three consecutive full
640x448 image comparisons against literal public-domain SDL font rows. The
expected text is centered at (192,216), scaled twice, with 1288 white pixels.
The homebrew sends its first-frame message through EE serial MMIO independently
of IOP TTY configuration. Cancellation preserves already committed serial bytes.
Offscreen tests and product window runs use normal Vulkan loader selection,
honoring explicit caller ICD selection. The runner never selects a software ICD.
They fail rather than skip unsupported hardware. Startup logs identify the
physical device and selected rendering path. Configuration tests cover extension
advertisement without feature support, image usage, path preference and missing
swapchain support. Pixel tests include two overlapping primitives within one
draw, channel write masks and alpha-test failure.
Generated packages, serial output, doctest reports and `hello.actual.ppm` remain
under the host build's homebrew directories.

Automated host checks now use separate core, drawing, texture, transfer, scanout
and raster executables. The runner defaults to a process pool sized to available
CPUs; `--disable-parallel` runs the same tests and preparation serially. Vulkan
and SDL stay on each process main thread. Independent homebrew IR/lower/link
pipelines also run concurrently, with one compiler backend worker per object
pipeline and distinct output paths.

The complete guest ELF remains the manual Play!/PCSX2 input. Automated execution
additionally builds one grouped variant selected through explicit SetupThread
launch arguments: ordered non-display cases and eight independent display groups. Each display scenario preserves all of its field,
history, feedback and FIFO steps; each process retains startup and the final
red-frame control. Existing literal expectations select the matching cases.
Coverage accounts for every original primary case once per engine, with red
controls recorded separately, and compares complete per-group raw VRAM/FIFO/image
bytes between auto and interpreter. Fresh groups have fresh initial VRAM and
history; unused bytes are not claimed identical to preceding cases in the full
manual run. Guest clock progression and VBlank polling instructions are unchanged.
See [the runner contract](development.md#automated-tests) for selection and output paths.

Local real-window verification also observes three rendered images through the
window system, then sends a normal window-close request and checks exit status
zero. This exercises the swapchain and cooperative teardown in addition to the
offscreen pixel comparison. Local hardware checks cover both AMDVLK and Mesa
RADV on an RX 6800 XT through pixel interlock, including the full SDL offscreen
image comparison under Vulkan validation. Real-window verification uses Mesa
RADV. This is not RK3566 backend execution or performance evidence; its prior
feature probes establish the ordered-attachment capability only. A typical launch
after fixture preparation is:

```sh
build/reemotion-run build/homebrew/hello-reemotion/hello.host.elf \
  --window --engine auto --cop1 enabled --cop2 enabled \
  --data-dir build/homebrew/homebrew-iop/data -- host:hello-reemotion.elf
```

If multiple hardware ICDs are installed, `VK_DRIVER_FILES` may explicitly select
one for development; it is not required for rendering-path selection. Mesa RADV
and AMDVLK are distinct Vulkan drivers even when they target the same GPU.
The renderer depends on reported capabilities rather than the driver brand. Both
coprocessor bindings are needed by the linked SDK startup, including code outside
the application's draw loop.

The existing `--tsan` route includes fake-backend GS transport tests for owned
bytes, wrap, backpressure, cancellation and late completion. It does not execute
a Vulkan driver under TSAN. Vulkan pixel tests and real-window verification are
separate evidence. Neither a window nor these fixtures establishes general game,
VU1, PAL calibration or arbitrary GS-state compatibility.
