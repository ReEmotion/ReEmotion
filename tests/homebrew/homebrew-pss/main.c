/* Controlled reproduction of the observed game topology, not copied SDK/game
 * code: decode/display -> send audio -> retry demux until Timer0 deadline ->
 * VBlank. A rejected packet retains its source position and is parsed again.
 * Real installed PS2SDK libmpeg and freesd perform IPU and IOP/SPU2 work.
 */
#define NEWLIB_PORT_AWARE
#include "media_config.h"
#include <kernel.h>
#include <libmpeg.h>
#include <loadfile.h>
#include <sifrpc.h>
#include <stdint.h>
#include <string.h>
#include <timer.h>

extern unsigned char pss_begin[], pss_end[];
extern void serial_puts(const char *);
extern void serial_hex32(const uint32_t *);
extern void __locks_init(void), __locks_deinit(void);
/* Keep the real SDK allocator locks; embedded inputs need no fileio/RTC setup.
 */
void _libcglue_init(void) { __locks_init(); }
void _libcglue_deinit(void) { __locks_deinit(); }
void _libcglue_args_parse(int argc, char **argv) {
  (void)argc;
  (void)argv;
}

#define REG(a) (*(volatile uint32_t *)(a))
#define GSREG(a) (*(volatile uint64_t *)(a))
#define VIDEO_CAPACITY (256u * 1024u)
#define AUDIO_CAPACITY 49152u
#define ALIGN __attribute__((aligned(64)))

typedef struct {
  unsigned char *bytes;
  uint32_t capacity, read, used;
} Ring;
typedef struct {
  uint64_t low, high;
} Qword;
typedef struct {
  uint32_t kind, count, picture, audio_used, video_used;
} Point;
/* Stable debugger-facing diagnostics. No callback or host clock affects these.
 * kind1/2 decode,3/4 GS,5/6 audio,7/8 retries,9/10 VBlank,11/12 total.
 */
volatile struct {
  uint32_t version, result, pictures, fill_calls, source_refills;
  uint32_t parsed_packets, audio_full, video_full, accepted_audio,
      accepted_video;
  uint32_t audio_sent, audio_fnv, audio_high, video_high, dma4_bytes;
  uint32_t input_position, input_limit, decode_empty, trace_dropped;
  uint32_t stage_ticks[5];
  uint32_t iop_full, iop_consumed, iop_checksum;
} pss_stats;
volatile Point pss_points[4096];
volatile uint32_t pss_point_count;
static unsigned char video_bytes[VIDEO_CAPACITY] ALIGN;
static unsigned char audio_bytes[AUDIO_CAPACITY] ALIGN;
/* libmpeg may suspend DMA4 for CSC and later restore its saved MADR/QWC.
 * Keep every supplied source prefix immutable until MPEG_Destroy, like the
 * installed SDK sample's whole elementary input. This is diagnostic storage,
 * separate from the bounded producer ring and the hardware128-byte FIFO.
 */
static unsigned char dma_sources[MEDIA_VIDEO_BYTES + 16] ALIGN;
static unsigned char sound_input[8192] ALIGN;
static unsigned char picture[MEDIA_WIDTH * MEDIA_HEIGHT * 4] ALIGN;
static Qword
    display_chain[(MEDIA_WIDTH / 16) * (MEDIA_HEIGHT / 16) * 8 + 3] ALIGN;
static Ring video = {video_bytes, VIDEO_CAPACITY, 0, 0};
static Ring audio = {audio_bytes, AUDIO_CAPACITY, 0, 0};
static uint32_t source_at, source_limit;
static int source_end, failed;
static MPEGSequenceInfo *sequence;
static s64 current_pts;
static SifRpcClientData_t sound_client ALIGN;
static unsigned char sound_request[8196] ALIGN;
static uint32_t sound_response[8] ALIGN;

static int sound_rpc(unsigned method, unsigned bytes) {
  *(uint32_t *)sound_request = bytes;
  const int status =
      sceSifCallRpc(&sound_client, method, 0, sound_request, bytes + 4,
                    sound_response, sizeof(sound_response), NULL, NULL);
  return status ? -1 : (int)sound_response[0];
}

static uint32_t count(void) { return (uint32_t)GetTimerSystemTime(); }
#define MARKER(name) extern void pss_##name(void)
MARKER(decode_begin);
MARKER(decode_end);
MARKER(display_begin);
MARKER(display_end);
MARKER(audio_begin);
MARKER(audio_end);
MARKER(retry_begin);
MARKER(retry_end);
MARKER(vblank_begin);
MARKER(vblank_end);
MARKER(movie_begin);
MARKER(movie_end);
static uint32_t point(uint32_t kind) {
  const uint32_t now = count(), i = pss_point_count;
  switch (kind) {
  case 1:
    pss_decode_begin();
    break;
  case 2:
    pss_decode_end();
    break;
  case 3:
    pss_display_begin();
    break;
  case 4:
    pss_display_end();
    break;
  case 5:
    pss_audio_begin();
    break;
  case 6:
    pss_audio_end();
    break;
  case 7:
    pss_retry_begin();
    break;
  case 8:
    pss_retry_end();
    break;
  case 9:
    pss_vblank_begin();
    break;
  case 10:
    pss_vblank_end();
    break;
  case 11:
    pss_movie_begin();
    break;
  case 12:
    pss_movie_end();
    break;
  }
  if (i < sizeof(pss_points) / sizeof(pss_points[0])) {
    pss_points[i] =
        (Point){kind, now, pss_stats.pictures, audio.used, video.used};
    pss_point_count = i + 1;
  } else
    ++pss_stats.trace_dropped;
  return now;
}
static void finish_stage(unsigned stage, uint32_t start, uint32_t kind) {
  pss_stats.stage_ticks[stage] += point(kind) - start;
}
static void error(const char *name, int status) {
  serial_puts("PSS error ");
  serial_puts(name);
  serial_puts(" status=");
  uint32_t n = status;
  serial_hex32(&n);
  serial_puts("\r\n");
  failed = 1;
}
static void check(const char *name, uint32_t actual, uint32_t expected) {
  serial_puts("PSS ");
  serial_puts(name);
  serial_puts(" actual=");
  serial_hex32(&actual);
  serial_puts(" expected=");
  serial_hex32(&expected);
  serial_puts(actual == expected ? " PASS\r\n" : " FAIL\r\n");
  if (actual != expected)
    failed = 1;
}
static void metric(const char *name, uint32_t n) {
  serial_puts("PSS metric ");
  serial_puts(name);
  serial_puts("=");
  serial_hex32(&n);
  serial_puts("\r\n");
}
static void ring_write(Ring *ring, const unsigned char *p, uint32_t size) {
  uint32_t at = (ring->read + ring->used) % ring->capacity;
  uint32_t first = ring->capacity - at;
  if (first > size)
    first = size;
  memcpy(ring->bytes + at, p, first);
  memcpy(ring->bytes, p + first, size - first);
  ring->used += size;
}
static void ring_peek(Ring *ring, unsigned char *out, uint32_t size) {
  uint32_t first = ring->capacity - ring->read;
  if (first > size)
    first = size;
  memcpy(out, ring->bytes + ring->read, first);
  memcpy(out + first, ring->bytes, size - first);
}
static void ring_consume(Ring *ring, uint32_t size) {
  ring->read = (ring->read + size) % ring->capacity;
  ring->used -= size;
}
static uint32_t be16(const unsigned char *p) { return p[0] * 256u + p[1]; }
static uint32_t start_code(const unsigned char *p) {
  return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}
static int available(uint32_t size) {
  const uint32_t total = (uint32_t)(pss_end - pss_begin);
  if (size > total - source_at) {
    error("truncated controlled PES", size);
    return 0;
  }
  while (source_limit - source_at < size) {
    uint32_t n = total - source_limit;
    if (n > 16384)
      n = 16384; /* Eight sectors per source publication. */
    source_limit += n;
    ++pss_stats.source_refills;
  }
  return 1;
}
__attribute__((noinline)) static int fill_buffer(void) {
  const uint32_t original = source_at;
  ++pss_stats.fill_calls;
  while (!source_end && !failed) {
    if (!available(4))
      break;
    const unsigned char *p = pss_begin + source_at;
    uint32_t code = start_code(p), bytes;
    if (code == 0x000001b9) {
      source_at += 4;
      source_end = 1;
      break;
    }
    if (code == 0x000001ba) {
      if (!available(14))
        break;
      bytes = 14 + (p[13] & 7);
      if (!available(bytes))
        break;
      source_at += bytes;
      continue;
    }
    if ((code != 0x000001bd && code != 0x000001e0) || !available(9)) {
      error("unexpected controlled PES", code);
      break;
    }
    bytes = 6 + be16(p + 4);
    if (!available(bytes))
      break;
    uint32_t header = 9 + p[8];
    if (header > bytes || (p[6] & 0xc0) != 0x80) {
      error("invalid PES header", bytes);
      break;
    }
    ++pss_stats.parsed_packets;
    const unsigned char *payload = p + header;
    uint32_t length = bytes - header;
    Ring *ring = &video;
    if (code == 0x000001bd) {
      if (length < 4 || start_code(payload) != 0xffa00000u ||
          (length - 4) % 1024) {
        error("controlled PCM header", length);
        break;
      }
      payload += 4;
      length -= 4;
      ring = &audio;
    }
    if (length > ring->capacity - ring->used) {
      if (ring == &audio)
        ++pss_stats.audio_full;
      else
        ++pss_stats.video_full;
      break; /* No source advancement on rejection; next call reparses. */
    }
    ring_write(ring, payload, length);
    if (ring == &audio) {
      pss_stats.accepted_audio += length;
      if (audio.used > pss_stats.audio_high)
        pss_stats.audio_high = audio.used;
    } else {
      pss_stats.accepted_video += length;
      if (video.used > pss_stats.video_high)
        pss_stats.video_high = video.used;
    }
    source_at += bytes; /* Commit only an accepted packet prefix. */
  }
  pss_stats.input_position = source_at;
  pss_stats.input_limit = source_limit;
  return source_at - original;
}

static void send_audio(void) {
  uint32_t bytes = audio.used;
  if (bytes > sizeof(sound_input))
    bytes = sizeof(sound_input);
  bytes &= ~1023u;
  if (!bytes || failed)
    return;
  /* Keep the source ring occupied until the real RPC/DMA accepted it. */
  unsigned char planar[1024] __attribute__((aligned(16)));
  for (uint32_t at = 0; at < bytes; at += 1024) {
    Ring part = audio;
    part.read = (audio.read + at) % audio.capacity;
    ring_peek(&part, planar, 1024);
    for (unsigned i = 0; i < 256; ++i) {
      sound_input[at + i * 4] = planar[i * 2];
      sound_input[at + i * 4 + 1] = planar[i * 2 + 1];
      sound_input[at + i * 4 + 2] = planar[512 + i * 2];
      sound_input[at + i * 4 + 3] = planar[513 + i * 2];
    }
  }
  ring_peek(&audio, sound_request + 4, bytes);
  int status = sound_rpc(2, bytes);
  if (!status) {
    ++pss_stats.iop_full;
    return;
  }
  if (status < 0 || status > (int)bytes || (status & 1023)) {
    error("PCM queue RPC", status);
    return;
  }
  bytes = status;
  for (uint32_t i = 0; i < bytes; ++i)
    pss_stats.audio_fnv = (pss_stats.audio_fnv ^ sound_input[i]) * 16777619u;
  ring_consume(&audio, bytes);
  pss_stats.audio_sent += bytes;
}

static int input_callback(void *argument) {
  (void)argument;
  while (video.used < 16 && !source_end && !failed) {
    if (!fill_buffer()) {
      /* A decoder requesting video behind a rejected audio packet is
       * observable starvation, not permission to fake data/advance EOF. */
      ++pss_stats.decode_empty;
      error("video starved behind blocked PES", audio.used);
      return 0;
    }
  }
  uint32_t bytes = video.used;
  if (bytes > 4096)
    bytes = 4096;
  if (!source_end)
    bytes &= ~15u;
  if (!bytes || failed)
    return 0;
  if (pss_stats.dma4_bytes + bytes > MEDIA_VIDEO_BYTES) {
    error("DMA source extent", bytes);
    return 0;
  }
  unsigned char *dma_input = dma_sources + pss_stats.dma4_bytes;
  while (REG(0x1000b400) & 0x100) {
  }
  ring_peek(&video, dma_input, bytes);
  memset(dma_input + bytes, 0, (-bytes) & 15);
  SyncDCache(dma_input, dma_input + ((bytes + 15) & ~15u));
  REG(0x1000b410) = (uintptr_t)dma_input & 0x1fffffff;
  REG(0x1000b420) = (bytes + 15) >> 4;
  REG(0x1000b400) = 0x101;
  ring_consume(&video, bytes);
  pss_stats.dma4_bytes += bytes;
  return 1;
}
static void *initialize_picture(void *arg, MPEGSequenceInfo *info) {
  (void)arg;
  sequence = info;
  if (info->m_Width != MEDIA_WIDTH || info->m_Height != MEDIA_HEIGHT) {
    error("sequence dimensions", info->m_Width);
    return NULL;
  }
  return picture;
}
static void setup_display(void) {
  GSREG(0x12001000) = 0x200;
  /* Select a real NTSC clock instead of inheriting the BIOS/fastboot default.
   * In particular, PCSX2's uninitialized mode uses a different HSync period;
   * Timer0's 500-HSync refill deadline must mean the same thing on each host.
   * Preserve the diagnostic's noninterlaced/frame scanout configuration.
   */
  SetGsCrt(0, 2, 0);
  GSREG(0x12000070) = (uint64_t)(MEDIA_WIDTH / 64) << 9;
  GSREG(0x12000080) = ((uint64_t)(MEDIA_WIDTH - 1) << 32) |
                      ((uint64_t)(MEDIA_HEIGHT - 1) << 44);
  GSREG(0x12000000) = 1;
  uint32_t at = 0, macroblock = 0;
  for (unsigned y = 0; y < MEDIA_HEIGHT; y += 16)
    for (unsigned x = 0; x < MEDIA_WIDTH; x += 16, ++macroblock) {
      display_chain[at++] = (Qword){(1u << 28) | 6u, 0}; /* CNT */
      display_chain[at++] = (Qword){4ull | (1ull << 60), 14};
      display_chain[at++] = (Qword){(uint64_t)(MEDIA_WIDTH / 64) << 48, 0x50};
      display_chain[at++] =
          (Qword){((uint64_t)x << 32) | ((uint64_t)y << 48), 0x51};
      display_chain[at++] = (Qword){16ull | (16ull << 32), 0x52};
      display_chain[at++] = (Qword){0, 0x53};
      display_chain[at++] = (Qword){64ull | (1ull << 15) | (2ull << 58), 0};
      display_chain[at++] = (Qword){
          (3ull << 28) | 64 |
              ((uint64_t)(((uintptr_t)picture + macroblock * 1024) & 0x1fffffff)
               << 32),
          0}; /* REF */
    }
  display_chain[at++] = (Qword){(7ull << 28) | 2, 0}; /* END */
  display_chain[at++] = (Qword){1ull | (1ull << 15) | (1ull << 60), 14};
  display_chain[at++] = (Qword){0, 0x61};
  SyncDCache(display_chain, display_chain + at);
}
static void display(void) {
  while (REG(0x1000a000) & 0x100) {
  }
  GSREG(0x12001000) = 2;
  REG(0x1000a030) = (uintptr_t)display_chain & 0x1fffffff;
  REG(0x1000a020) = 0;
  REG(0x1000a000) = 0x105;
  while (!(GSREG(0x12001000) & 2)) {
  }
}
static int load_module(const char *name) {
  const int id = SifLoadModule(name, 0, NULL);
  if (id < 0) {
    error(name, id);
    return 0;
  }
  return 1;
}
__attribute__((noinline)) void pss_complete(void) {
  __asm__ volatile("" ::: "memory");
}

int main(void) {
  pss_stats.version = 1;
  pss_stats.audio_fnv = 2166136261u;
  serial_puts("PSS synthetic MPEG2 + IOP/SPU2 begin\r\n");
  sceSifInitRpc(0);
  /* File loading works on old BIOS LOADFILE without patching its unsupported
   * LoadModuleBuffer RPC. The two supplied SDK modules live beside this ELF
   * (or in Runtime's explicit host data directory).
   */
  if (!load_module("host:pss-libsd.irx") || !load_module("host:pss-pcm.irx"))
    goto done;
  while (!sound_client.server)
    if (sceSifBindRpc(&sound_client, 0x52505353, 0) < 0) {
      error("PCM bind", -1);
      goto done;
    }
  int status = sound_rpc(1, 0);
  if (status) {
    error("PCM initialize", status);
    goto done;
  }
  InitTimer(0);
  REG(0x1000e000) |= 1;
  setup_display();
  SyncDCache(picture, picture + sizeof(picture));
  REG(0x10000010) = 0x83; /* Timer0: enabled, external HSync clock. */
  serial_puts("PSS initializing real SDK MPEG\r\n");
  MPEG_Initialize(input_callback, NULL, initialize_picture, NULL, &current_pts);
  /* This SDK defers sequence parsing/InitCB until the first Picture call. */
  if (failed)
    goto destroy;
  point(11);
  while (pss_stats.pictures < MEDIA_PICTURES && !failed) {
    REG(0x10000000) = 0;
    uint32_t start = point(1);
    s64 pts;
    int decoded = MPEG_Picture(picture, &pts);
    finish_stage(0, start, 2);
    if (!decoded)
      break;
    if (!sequence || failed) {
      error("missing MPEG sequence", 0);
      break;
    }
    ++pss_stats.pictures;
    start = point(3);
    display();
    finish_stage(1, start, 4);
    start = point(5);
    send_audio();
    finish_stage(2, start, 6);
    start = point(7);
    while (REG(0x10000000) < 500 && !source_end && !failed)
      fill_buffer();
    finish_stage(3, start, 8);
    start = point(9);
    GSREG(0x12001000) = 8;
    while (!(GSREG(0x12001000) & 8)) {
    }
    finish_stage(4, start, 10);
  }
  /* Publish the remaining audio through the same real blocking RPC path. */
  while (!source_end && !failed) {
    send_audio();
    if (!fill_buffer() && !source_end && !audio.used)
      error("undrained video suffix", video.used);
  }
  while (audio.used && !failed)
    send_audio();
  while (!failed) {
    if (sound_rpc(3, 0)) {
      error("PCM drain status", -1);
      break;
    }
    if (sound_response[3] == MEDIA_AUDIO_BYTES)
      break;
  }
  pss_stats.iop_consumed = sound_response[3];
  pss_stats.iop_checksum = sound_response[4];
  /* Let the IOP/SPU2 stream consume its final accepted blocks before quit. */
  for (unsigned field = 0; field < 60 && !failed; ++field) {
    GSREG(0x12001000) = 8;
    while (!(GSREG(0x12001000) & 8)) {
    }
  }
  point(12);
  check("pictures", pss_stats.pictures, MEDIA_PICTURES);
  check("audio accepted", pss_stats.accepted_audio, MEDIA_AUDIO_BYTES);
  check("audio sent", pss_stats.audio_sent, MEDIA_AUDIO_BYTES);
  check("audio checksum", pss_stats.audio_fnv, MEDIA_AUDIO_FNV);
  check("IOP consumed", pss_stats.iop_consumed, MEDIA_AUDIO_BYTES);
  check("IOP checksum", pss_stats.iop_checksum, MEDIA_PLANAR_FNV);
  check("source consumed", source_at, pss_end - pss_begin);
  check("video starvation", pss_stats.decode_empty, 0);
  check("trace drops", pss_stats.trace_dropped, 0);
destroy:
  MPEG_Destroy();
  if (sound_rpc(4, 0))
    error("PCM stop", -1);
done:
  metric("fill calls", pss_stats.fill_calls);
  metric("audio full", pss_stats.audio_full);
  metric("video full", pss_stats.video_full);
  metric("source refills", pss_stats.source_refills);
  metric("IOP full", pss_stats.iop_full);
  metric("decode ticks", pss_stats.stage_ticks[0]);
  metric("GS ticks", pss_stats.stage_ticks[1]);
  metric("audio ticks", pss_stats.stage_ticks[2]);
  metric("retry ticks", pss_stats.stage_ticks[3]);
  metric("VBlank ticks", pss_stats.stage_ticks[4]);
  pss_stats.result = failed ? 2 : 1;
  serial_puts(failed ? "PSS suite FAIL\r\n" : "PSS suite PASS\r\n");
  pss_complete();
  KExit(failed);
  return failed;
}
