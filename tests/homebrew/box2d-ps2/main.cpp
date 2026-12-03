#include "scene.hpp"

#include <dma_registers.h>
#include <gif_tags.h>
#include <gs_gp.h>
#include <gs_privileged.h>
#include <kernel.h>

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void serial_puts(const char *);
extern "C" void serial_hex32(const u32 *);
extern "C" void box_ready();
extern "C" void box_complete();
extern "C" void box_done();

constexpr unsigned Width = 640, Height = 448, BufferStride = 0x120000;
constexpr unsigned Capacity = 2048;
constexpr u32 Background = 0x801c1814;
struct alignas(16) Qword {
  u64 value, reg;
};
extern "C" {
alignas(64) Qword box_packet[Capacity];
// Case, bodies, render, frames, completed, VBlank ticks, error, state hash,
// contacts, allocated bytes, displayed framebuffer base, packet qwords.
volatile u32 box_control[12];
// Step, snapshot/packet build, DMA, FINISH, VSync wait, contacts, state hash.
volatile u32 box_samples[Frames][7];
BodyState box_states[MaxBodies];
}
static BodyState baseline[MaxBodies];

static void field(const char *label, u32 value) {
  serial_puts(label);
  serial_hex32(&value);
}
static u32 count() {
  u32 value;
  asm volatile("mfc0 %0, $9" : "=r"(value) : : "memory");
  return value;
}
static volatile u32 &reg32(unsigned address) {
  return *reinterpret_cast<volatile u32 *>(address);
}
static bool waitDma() {
  const u32 start = count();
  while (reg32(0x1000a000) & 0x100)
    if (u32(count() - start) > 300000000u)
      return false;
  return true;
}
static bool waitCsr(u32 bit) {
  const u32 start = count();
  while (!(u32(*GS_REG_CSR) & bit))
    if (u32(count() - start) > 300000000u)
      return false;
  return true;
}
static bool vsync() {
  *GS_REG_CSR = 8;
  return waitCsr(8);
}
static int fail(unsigned error) {
  box_control[6] = error;
  field("Box2D FAIL error=", error);
  serial_puts("\r\n");
  box_done();
  return int(error);
}
static int assertion(const char *condition, const char *, int line) {
  serial_puts("Box2D ASSERT ");
  serial_puts(condition);
  field(" line=", unsigned(line));
  serial_puts("\r\n");
  fail(0x100);
  std::abort();
}

class Packet {
  volatile Qword *data = reinterpret_cast<volatile Qword *>(
      reinterpret_cast<unsigned>(box_packet) | 0x20000000u);

public:
  unsigned size = 1;
  void emit(u64 value, unsigned reg) {
    if (size >= Capacity) {
      box_control[6] = 0x101;
      return;
    }
    data[size].value = value;
    data[size++].reg = reg;
  }
  void vertex(float x, float y) {
    const int px = int((320.0f + x * 22.0f) * 16.0f);
    const int py = int((412.0f - y * 22.0f) * 16.0f);
    emit(GS_SET_XYZ(px, py, 0), GS_REG_XYZ2);
  }
  void rectangle(float x0, float y0, float x1, float y1, u32 color) {
    emit(GS_SET_PRIM(GS_PRIM_TRIANGLE_STRIP, 0, 0, 0, 0, 0, 0, 0, 0),
         GS_REG_PRIM);
    emit(color, GS_REG_RGBAQ);
    vertex(x0, y0);
    vertex(x1, y0);
    vertex(x0, y1);
    vertex(x1, y1);
  }
  void frame(unsigned base, const BodyState *states, unsigned bodyCount) {
    emit(1, GS_REG_PRMODECONT);
    emit(GS_SET_FRAME(base / 8192, Width / 64, 0, 0), GS_REG_FRAME_1);
    emit(GS_SET_ZBUF(0x240000 / 8192, 0, 1), GS_REG_ZBUF_1);
    emit(GS_SET_SCISSOR(0, Width - 1, 0, Height - 1), GS_REG_SCISSOR_1);
    emit(GS_SET_XYOFFSET(0, 0), GS_REG_XYOFFSET_1);
    emit(GS_SET_TEST(0, 0, 0, 0, 0, 0, 1, 1), GS_REG_TEST_1);
    emit(1, GS_REG_COLCLAMP);
    emit(0, GS_REG_DTHE);
    emit(GS_SET_PRIM(GS_PRIM_SPRITE, 0, 0, 0, 0, 0, 0, 0, 0), GS_REG_PRIM);
    emit(Background, GS_REG_RGBAQ);
    emit(GS_SET_XYZ(0, 0, 0), GS_REG_XYZ2);
    emit(GS_SET_XYZ(Width * 16, Height * 16, 0), GS_REG_XYZ2);
    rectangle(-11.0f, -0.5f, 11.0f, 0.0f, 0x80a08050);
    rectangle(-11.0f, 0.0f, -10.0f, 18.0f, 0x80a08050);
    rectangle(10.0f, 0.0f, 11.0f, 18.0f, 0x80a08050);
    for (unsigned i = 0; i < bodyCount; ++i) {
      const auto &s = states[i];
      emit(GS_SET_PRIM(GS_PRIM_TRIANGLE_STRIP, 0, 0, 0, 0, 0, 0, 0, 0),
           GS_REG_PRIM);
      const u32 colors[] = {0x8058b8ec, 0x80a0d860, 0x80d89470, 0x807478e0};
      emit(colors[(i + i / 16) % 4], GS_REG_RGBAQ);
      for (unsigned v = 0; v < 4; ++v) {
        const float x = (v & 1) ? HalfSize : -HalfSize;
        const float y = (v & 2) ? HalfSize : -HalfSize;
        vertex(s.x + s.c * x - s.s * y, s.y + s.s * x + s.c * y);
      }
    }
    emit(0, GS_REG_FINISH);
    data[0].value = GIF_SET_TAG(size - 1, 1, 0, 0, GIF_FLG_PACKED, 1);
    data[0].reg = GIF_REG_AD;
  }
  bool send() const {
    if (!waitDma())
      return false;
    asm volatile("sync.l" : : : "memory");
    reg32(0x1000a010) = reinterpret_cast<unsigned>(box_packet) & 0x1fffffffu;
    reg32(0x1000a020) = size;
    reg32(0x1000a000) = 0x101;
    return waitDma();
  }
};

static void summary(const char *label, unsigned column) {
  u64 sum = 0;
  u32 low = ~u32(0), high = 0;
  for (unsigned i = 0; i < Frames; ++i) {
    const u32 v = box_samples[i][column];
    sum += v;
    low = v < low ? v : low;
    high = v > high ? v : high;
  }
  serial_puts(label);
  field(" min=", low);
  field(" avg=", u32(sum / Frames));
  field(" max=", high);
  serial_puts("\r\n");
}

int main() {
  b2SetAssertFcn(assertion);
  serial_puts("Box2D 3.1.1 PS2; scalar, one worker, dt=1/60, substeps=4\r\n"
              "All numeric fields below are hexadecimal; floats are raw32\r\n");
  float observed[4];
  const unsigned smokeError = physicsSmoke(observed);
  serial_puts("SMOKE");
  for (float value : observed)
    field(" raw=", std::bit_cast<u32>(value));
  field(" error=", smokeError);
  serial_puts("\r\n");
  if (smokeError || b2GetByteCount() != 0)
    return fail(1);

  *DMA_REG_CTRL = *DMA_REG_CTRL | 1;
  SetGsCrt(1, 2, 1);
  *GS_REG_IMR = 0x7f00;
  *GS_REG_CSR = 0x1f;
  *GS_REG_DISPFB1 = GS_SET_DISPFB(0, Width / 64, 0, 0, 0);
  *GS_REG_DISPLAY1 = GS_SET_DISPLAY(636, 50, 3, 0, Width * 4 - 1, Height - 1);
  *GS_REG_PMODE = GS_SET_PMODE(1, 0, 1, 0, 1, 128);
  *GS_REG_BGCOLOR = 0;
  Packet initial;
  initial.frame(0, box_states, 0);
  *GS_REG_CSR = 2;
  if (!initial.send() || !waitCsr(2) || !vsync())
    return fail(2);
  const u32 calibration = count();
  for (unsigned i = 0; i < 4; ++i)
    if (!vsync())
      return fail(3);
  box_control[5] = u32(count() - calibration) / 4;

  for (unsigned group = 0; group < 3; ++group) {
    const unsigned bodyCount = BodyCounts[group];
    for (unsigned render = 0; render < 2; ++render) {
      Scene scene;
      scene.create(bodyCount);
      for (unsigned i = 0; i < Warmup; ++i)
        scene.step();
      box_control[0] = group * 2 + render;
      box_control[1] = bodyCount;
      box_control[2] = render;
      box_control[3] = Frames;
      box_control[4] = 0;
      box_control[6] = 0;
      box_control[11] = 0;
      box_ready();
      for (unsigned i = 0; i < Frames; ++i) {
        const u32 begin = count();
        scene.step();
        const u32 stepped = count();
        scene.snapshot(box_states);
        if (!validState(box_states, bodyCount))
          return fail(4);
        const u32 hash = stateHash(box_states, bodyCount);
        const b2Counters counters = scene.counters();
        const unsigned base = (i & 1) * BufferStride;
        Packet packet;
        if (render)
          packet.frame(base, box_states, bodyCount);
        const u32 built = count();
        if (box_control[6])
          return fail(5);
        u32 dma = built, finish = built;
        if (render) {
          *GS_REG_CSR = 2;
          if (!packet.send())
            return fail(6);
          dma = count();
          if (!waitCsr(2))
            return fail(7);
          finish = count();
        }
        if (!vsync())
          return fail(8);
        const u32 waited = count();
        if (render) {
          *GS_REG_DISPFB1 = GS_SET_DISPFB(base / 8192, Width / 64, 0, 0, 0);
          box_control[10] = base;
          box_control[11] = packet.size;
        }
        box_samples[i][0] = stepped - begin;
        box_samples[i][1] = built - stepped;
        box_samples[i][2] = dma - built;
        box_samples[i][3] = finish - dma;
        box_samples[i][4] = waited - finish;
        box_samples[i][5] = unsigned(counters.contactCount);
        box_samples[i][6] = hash;
        box_control[4] = i + 1;
        box_control[7] = hash;
        box_control[8] = unsigned(counters.contactCount);
        box_control[9] = unsigned(counters.byteCount);
      }
      if (!render)
        std::memcpy(baseline, box_states, bodyCount * sizeof(BodyState));
      else if (std::memcmp(baseline, box_states,
                           bodyCount * sizeof(BodyState)) != 0)
        return fail(9);
      if (!box_control[8])
        return fail(10);
      box_complete();
      field("CASE index=", box_control[0]);
      field(" bodies=", bodyCount);
      field(" render=", render);
      field(" frames=", Frames);
      field(" hash=", box_control[7]);
      field(" contacts=", box_control[8]);
      field(" bytes=", box_control[9]);
      field(" ticks_per_vblank=", box_control[5]);
      serial_puts("\r\n");
      const char *labels[] = {"STEP", "BUILD", "DMA", "FINISH", "VSYNC"};
      for (unsigned column = 0; column < 5; ++column)
        summary(labels[column], column);
      for (unsigned i = 0; i < Frames; ++i) {
        field("SAMPLE frame=", i);
        const char *names[] = {" step=", " build=",    " dma=", " finish=",
                               " wait=", " contacts=", " hash="};
        for (unsigned c = 0; c < 7; ++c)
          field(names[c], box_samples[i][c]);
        serial_puts("\r\n");
      }
      scene.destroy();
      if (b2GetByteCount() != 0)
        return fail(11);
    }
  }
  serial_puts("Box2D PS2 COMPLETE\r\n");
  box_done();
  return 0;
}
