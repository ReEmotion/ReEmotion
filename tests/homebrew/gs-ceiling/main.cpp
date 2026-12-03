#include <dma_registers.h>
#include <gif_tags.h>
#include <gs_gp.h>
#include <gs_privileged.h>

extern "C" void serial_puts(const char *);
extern "C" void serial_hex32(const u32 *);
extern "C" void gs_ready();
extern "C" void gs_complete();

constexpr unsigned Width = 640, Height = 448, Frames = 60;
constexpr unsigned DepthBase = 0x120000, TextureBase = 0x240000;
constexpr unsigned TextureBytes = 64 * 64 * 4, Capacity = 2048;
struct alignas(16) Qword {
  u64 value, reg;
};
extern "C" {
alignas(64) Qword gs_packet[Capacity];
// mode, layers, packet qwords, frames, completed, VBlank ticks, error, size.
volatile u32 gs_control[8];
// Raw Count deltas per frame: DMA submission/completion, FINISH, VSync.
volatile u32 gs_ticks[Frames][3];
}

static volatile u32 &reg32(unsigned address) {
  return *reinterpret_cast<volatile u32 *>(address);
}
static u32 count() {
  u32 result;
  asm volatile("mfc0 %0, $9" : "=r"(result) : : "memory");
  return result;
}
static bool waitClear(volatile u32 &reg, u32 mask) {
  const u32 begin = count();
  while (reg & mask)
    if (u32(count() - begin) > 300000000u)
      return false;
  return true;
}
static bool waitCsr(u32 mask) {
  const u32 begin = count();
  while (!(u32(*GS_REG_CSR) & mask))
    if (u32(count() - begin) > 300000000u)
      return false;
  return true;
}
static bool vsync() {
  *GS_REG_CSR = 8;
  return waitCsr(8);
}

class Packet {
  volatile Qword *data;

public:
  unsigned size = 1;
  Packet()
      : data(reinterpret_cast<volatile Qword *>(
            reinterpret_cast<unsigned>(gs_packet) | 0x20000000u)) {}
  void emit(u64 value, unsigned reg) {
    if (size >= Capacity) {
      gs_control[6] = 1;
      return;
    }
    data[size].value = value;
    data[size++].reg = reg;
  }
  void tag() {
    data[0].value = GIF_SET_TAG(size - 1, 1, 0, 0, GIF_FLG_PACKED, 1);
    data[0].reg = GIF_REG_AD;
  }
  bool send() const {
    if (!waitClear(reg32(0x1000a000), 0x100))
      return false;
    asm volatile("sync.l" : : : "memory");
    reg32(0x1000a010) = reinterpret_cast<unsigned>(gs_packet) & 0x1fffffffu;
    reg32(0x1000a020) = size;
    reg32(0x1000a000) = 0x101;
    return waitClear(reg32(0x1000a000), 0x100);
  }
  bool upload(unsigned layer, unsigned mode) {
    const unsigned base = TextureBase + layer * TextureBytes;
    emit(GS_SET_BITBLTBUF(0, 0, 0, base / 256, 1, 0), GS_REG_BITBLTBUF);
    emit(GS_SET_TRXPOS(0, 0, 0, 0, 0), GS_REG_TRXPOS);
    emit(GS_SET_TRXREG(64, 64), GS_REG_TRXREG);
    emit(0, GS_REG_TRXDIR);
    // A+D setup followed by an IMAGE tag in one normal DMA transfer.
    data[0].value = GIF_SET_TAG(size - 1, 0, 0, 0, GIF_FLG_PACKED, 1);
    data[0].reg = GIF_REG_AD;
    data[size].value = GIF_SET_TAG(1024, 1, 0, 0, GIF_FLG_IMAGE, 0);
    data[size++].reg = 0;
    auto *pixels = reinterpret_cast<volatile u32 *>(data + size);
    for (unsigned y = 0; y < 64; ++y)
      for (unsigned x = 0; x < 64; ++x) {
        const unsigned sx = (x + layer * 3) & 63;
        const unsigned sy = (y + layer * 5) & 63;
        const unsigned extra = mode >= 2 ? layer : 0;
        const u32 alpha =
            mode >= 2 ? (((layer & 1) ? 64 : 192) ^ (((x ^ y) & 1) * 128)) : 64;
        pixels[y * 64 + x] = ((sx * 13 + sy * 7 + extra * 13) & 255) |
                             (((sx * 3 + sy * 17 + extra * 29) & 255) << 8) |
                             ((((sx ^ sy) * 11 + extra * 47) & 255) << 16) |
                             (alpha << 24);
      }
    size += 1024;
    return send();
  }
};

static void sprite(Packet &p, u32 rgba, u32 z, bool textured) {
  p.emit(rgba, GS_REG_RGBAQ);
  if (textured)
    p.emit(GS_SET_UV(8, 8), GS_REG_UV);
  p.emit(GS_SET_XYZ(0, 0, z), GS_REG_XYZ2);
  if (textured)
    p.emit(GS_SET_UV(Width * 16 + 8, Height * 16 + 8), GS_REG_UV);
  p.emit(GS_SET_XYZ(Width * 16, Height * 16, z), GS_REG_XYZ2);
}

static Packet frame(unsigned mode, unsigned layers) {
  Packet p;
  p.emit(1, GS_REG_PRMODECONT);
  p.emit(GS_SET_FRAME(0, Width / 64, 0, 0), GS_REG_FRAME_1);
  p.emit(GS_SET_ZBUF(DepthBase / 8192, 0, 0), GS_REG_ZBUF_1);
  p.emit(GS_SET_SCISSOR(0, Width - 1, 0, Height - 1), GS_REG_SCISSOR_1);
  p.emit(GS_SET_XYOFFSET(0, 0), GS_REG_XYOFFSET_1);
  p.emit(1, GS_REG_COLCLAMP);
  p.emit(0, GS_REG_DTHE);
  p.emit(0, GS_REG_PABE);
  p.emit(0, GS_REG_FBA_1);
  p.emit(GS_SET_TEST(0, 0, 0, 0, 0, 0, 1, 1), GS_REG_TEST_1);
  p.emit(GS_SET_PRIM(GS_PRIM_SPRITE, 0, 0, 0, 0, 0, 1, 0, 0), GS_REG_PRIM);
  sprite(p, 0x80613511, 0, false);
  p.emit(GS_SET_TEST(0, 0, 0, 0, 0, 0, 1, 2), GS_REG_TEST_1);
  p.emit(GS_SET_ALPHA(0, 1, 0, 1, 0), GS_REG_ALPHA_1);
  p.emit(GS_SET_TEX1(1, 0, 0, 0, 0, 0, 0), GS_REG_TEX1_1);
  p.emit(0, GS_REG_CLAMP_1);
  p.emit(0, GS_REG_TEXFLUSH);
  if (mode == 3)
    p.emit(GS_SET_FRAME(0, Width / 64, 0, 0x0055f00f), GS_REG_FRAME_1);
  p.emit(GS_SET_PRIM(GS_PRIM_SPRITE, 0, mode != 0, 0, 1, 0, 1, 0, 0),
         GS_REG_PRIM);
  for (unsigned layer = 0; layer < layers; ++layer) {
    if (mode != 0)
      p.emit(GS_SET_TEX0((TextureBase + layer * TextureBytes) / 256, 1, 0, 6, 6,
                         1, 1, 0, 0, 0, 0, 0),
             GS_REG_TEX0_1);
    if (mode == 3)
      p.emit(GS_SET_TEST(0, 0, 0, 0, 1, layer & 1, 1, 2), GS_REG_TEST_1);
    const u32 rgba = ((layer * 13) & 255) | (((layer * 29) & 255) << 8) |
                     (((layer * 47) & 255) << 16) | 0x40000000;
    sprite(p, rgba, 0x80000000, mode != 0);
  }
  // A lower-Z magenta sprite must not alter any color or depth pixel.
  p.emit(GS_SET_FRAME(0, Width / 64, 0, 0), GS_REG_FRAME_1);
  p.emit(GS_SET_TEST(0, 0, 0, 0, 0, 0, 1, 2), GS_REG_TEST_1);
  p.emit(GS_SET_PRIM(GS_PRIM_SPRITE, 0, 0, 0, 0, 0, 1, 0, 0), GS_REG_PRIM);
  sprite(p, 0x80ff00ff, 0x40000000, false);
  p.emit(0, GS_REG_FINISH);
  p.tag();
  return p;
}

static void field(const char *name, u32 value) {
  serial_puts(name);
  serial_hex32(&value);
}
static void summary(const char *name, unsigned column) {
  u64 total = 0;
  u32 low = ~u32(0), high = 0;
  for (unsigned i = 0; i < Frames; ++i) {
    const u32 value = gs_ticks[i][column];
    total += value;
    low = value < low ? value : low;
    high = value > high ? value : high;
  }
  serial_puts(name);
  field(" min=", low);
  field(" avg=", u32(total / Frames));
  field(" max=", high);
  serial_puts("\r\n");
}

extern "C" int serial_main() {
  for (unsigned i = 0; i < 8; ++i)
    gs_control[i] = 0;
  *DMA_REG_CTRL = *DMA_REG_CTRL | 1;
  register u32 selector asm("$3") = 2;
  register u32 interlace asm("$4") = 1;
  register u32 mode asm("$5") = 2;
  register u32 ffmd asm("$6") = 1;
  asm volatile("syscall 0"
               : "+r"(selector), "+r"(interlace), "+r"(mode), "+r"(ffmd)
               :
               : "$2", "memory");
  *GS_REG_DISPFB1 = GS_SET_DISPFB(0, Width / 64, 0, 0, 0);
  *GS_REG_DISPLAY1 = GS_SET_DISPLAY(636, 50, 3, 0, Width * 4 - 1, Height - 1);
  *GS_REG_PMODE = GS_SET_PMODE(1, 0, 1, 0, 1, 128);
  *GS_REG_BGCOLOR = 0;
  serial_puts(
      "GS ceiling 640x448; all numeric fields are hexadecimal Count ticks\r\n");
  if (!vsync())
    return 1;
  const u32 calibration = count();
  for (unsigned i = 0; i < 4; ++i)
    if (!vsync())
      return 2;
  gs_control[5] = u32(count() - calibration) / 4;
  for (unsigned kind = 0; kind < 4; ++kind) {
    const unsigned layers = kind == 0 ? 140 : 70;
    gs_control[0] = kind;
    gs_control[1] = layers;
    gs_control[3] = Frames;
    gs_control[4] = 0;
    gs_control[7] = (Width << 16) | Height;
    if (kind != 0)
      for (unsigned layer = 0; layer < layers; ++layer) {
        Packet upload;
        if (!upload.upload(layer, kind))
          return 3;
      }
    Packet p = frame(kind, layers);
    gs_control[2] = p.size;
    if (gs_control[6])
      return 4;
    for (unsigned i = 0; i < 4; ++i) {
      *GS_REG_CSR = 2;
      if (!p.send() || !waitCsr(2))
        return 5;
    }
    gs_ready();
    for (unsigned i = 0; i < Frames; ++i) {
      *GS_REG_CSR = 2;
      const u32 begin = count();
      if (!p.send())
        return 6;
      const u32 dma = count();
      if (!waitCsr(2))
        return 7;
      const u32 finish = count();
      if (!vsync())
        return 8;
      gs_ticks[i][0] = dma - begin;
      gs_ticks[i][1] = finish - dma;
      gs_ticks[i][2] = count() - finish;
      gs_control[4] = i + 1;
    }
    gs_complete();
    field("CASE mode=", kind);
    field(" layers=", layers);
    field(" frames=", Frames);
    field(" pixels_per_frame=", Width * Height * layers);
    field(" packet_qwords=", p.size);
    field(" ticks_per_vblank=", gs_control[5]);
    serial_puts("\r\n");
    summary("DMA", 0);
    summary("FINISH", 1);
    summary("VSYNC", 2);
    for (unsigned i = 0; i < Frames; ++i) {
      field("SAMPLE index=", i);
      field(" dma=", gs_ticks[i][0]);
      field(" finish=", gs_ticks[i][1]);
      field(" vsync=", gs_ticks[i][2]);
      serial_puts("\r\n");
    }
  }
  serial_puts("GS ceiling COMPLETE\r\n");
  return 0;
}
