/* Diagnostic-only native IOP server. No EE callback RPC, resampling or timers:
 * only real SPU2 block-DMA interrupts release automatic-DMA source halves.
 */
#include <intrman.h>
#include <irx.h>
#include <libsd.h>
#include <loadcore.h>
#include <sifcmd.h>
#include <sysclib.h>
#include <thbase.h>
#include <thsemap.h>

IRX_ID("reemotion_psspcm", 1, 0);
#define CAPACITY 24576u
#define SERVICE 0x52505353u
static unsigned char ring[CAPACITY] __attribute__((aligned(16)));
static unsigned char dma[4096] __attribute__((aligned(16)));
static unsigned char request[8224] __attribute__((aligned(16)));
static unsigned response[8];
static unsigned read_at, used, accepted, consumed, checksum = 2166136261u;
static unsigned interrupts, empty_halves, active;
static int signal_id;
static SifRpcDataQueue_t queue;
static SifRpcServerData_t server;

static int completed(void *unused) {
  (void)unused;
  ++interrupts;
  iSignalSema(signal_id);
  return 1;
}
static void playback(void *unused) {
  (void)unused;
  for (;;) {
    WaitSema(signal_id);
    int prior;
    CpuSuspendIntr(&prior);
    unsigned half = 1u - ((unsigned)sceSdBlockTransStatus(1, 0) >> 24);
    if (half > 1 || !active) {
      CpuResumeIntr(prior);
      continue;
    }
    unsigned char *destination = dma + half * 2048;
    unsigned size = used < 2048 ? used : 2048;
    if (!size)
      ++empty_halves;
    for (unsigned i = 0; i < size; ++i) {
      unsigned char value = ring[read_at];
      read_at = (read_at + 1) % CAPACITY;
      destination[i] = value;
      checksum = (checksum ^ value) * 16777619u;
    }
    memset(destination + size, 0, 2048 - size);
    used -= size;
    consumed += size;
    CpuResumeIntr(prior);
  }
}
static void *rpc(int method, void *data, int size) {
  unsigned *words = data;
  int prior;
  unsigned result = 0;
  if (method == 1 && !active) {
    result = sceSdInit(0);
    if (!result) {
      sceSdSetParam(1 | SD_PARAM_MVOLL, 0x3fff);
      sceSdSetParam(1 | SD_PARAM_MVOLR, 0x3fff);
      sceSdSetParam(1 | SD_PARAM_AVOLL, 0x3fff);
      sceSdSetParam(1 | SD_PARAM_AVOLR, 0x3fff);
      sceSdSetParam(1 | SD_PARAM_BVOLL, 0x3fff);
      sceSdSetParam(1 | SD_PARAM_BVOLR, 0x3fff);
      sceSdSetParam(1 | SD_PARAM_MMIX, 0xffc);
      sceSdSetTransCallback(1, completed);
      active = 1;
      result = sceSdBlockTrans(1, SD_TRANS_LOOP, dma, sizeof(dma), 0);
      if ((int)result >= 0)
        result = 0;
    }
  } else if (method == 2 && size >= 4 && active) {
    unsigned n = words[0];
    if (n && n <= 8192 && !(n % 1024) && n + 4 == (unsigned)size) {
      CpuSuspendIntr(&prior);
      unsigned free = (CAPACITY - used) & ~1023u;
      if (n > free)
        n = free;
      if (n) {
        unsigned at = (read_at + used) % CAPACITY;
        for (unsigned i = 0; i < n; ++i) {
          ring[at] = ((unsigned char *)data)[i + 4];
          at = (at + 1) % CAPACITY;
        }
        used += n;
        accepted += n;
        result = n;
      }
      CpuResumeIntr(prior);
    } else
      result = (unsigned)-1;
  } else if (method == 4 && active) {
    sceSdBlockTrans(1, SD_TRANS_STOP, NULL, 0, 0);
    active = 0;
  } else if (method != 3)
    result = (unsigned)-1;
  CpuSuspendIntr(&prior);
  response[0] = result;
  response[1] = used;
  response[2] = accepted;
  response[3] = consumed;
  response[4] = checksum;
  response[5] = interrupts;
  response[6] = empty_halves;
  response[7] = active;
  CpuResumeIntr(prior);
  return response;
}
static void serve(void *unused) {
  (void)unused;
  sceSifInitRpc(0);
  sceSifSetRpcQueue(&queue, GetThreadId());
  sceSifRegisterRpc(&server, SERVICE, rpc, request, NULL, NULL, &queue);
  sceSifRpcLoop(&queue);
}
static int start(void (*function)(void *), int priority) {
  iop_thread_t t = {0};
  t.attr = TH_C;
  t.thread = function;
  t.priority = priority;
  t.stacksize = 4096;
  int id = CreateThread(&t);
  return id < 0 ? id : StartThread(id, NULL);
}
int _start(int argc, char **argv) {
  (void)argc;
  (void)argv;
  iop_sema_t sem = {0};
  sem.initial = 0;
  sem.max = 1;
  signal_id = CreateSema(&sem);
  if (signal_id < 0 || start(playback, 39) < 0 || start(serve, 40) < 0)
    return MODULE_NO_RESIDENT_END;
  return MODULE_RESIDENT_END;
}
