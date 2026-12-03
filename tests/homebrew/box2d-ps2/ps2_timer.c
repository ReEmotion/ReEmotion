// b2Hash follows Box2D timer.c, Copyright Erin Catto, MIT license.
#include <box2d/base.h>

static uint32_t previous;
static uint64_t epoch;

uint64_t b2GetTicks(void) {
  uint32_t now;
  __asm__ volatile("mfc0 %0, $9" : "=r"(now) : : "memory");
  // Single EE owner; sample at least once per 32-bit Count wrap.
  if (now < previous)
    epoch += UINT64_C(1) << 32;
  previous = now;
  return epoch | now;
}

float b2GetMilliseconds(uint64_t ticks) {
  return (float)(b2GetTicks() - ticks) * (1000.0f / 294912000.0f);
}

float b2GetMillisecondsAndReset(uint64_t *ticks) {
  uint64_t now = b2GetTicks();
  float result = (float)(now - *ticks) * (1000.0f / 294912000.0f);
  *ticks = now;
  return result;
}

void b2Yield(void) {
  // Worlds use the default synchronous task callbacks and one worker.
}

uint32_t b2Hash(uint32_t hash, const uint8_t *data, int count) {
  for (int i = 0; i < count; ++i)
    hash = (hash << 5) + hash + data[i];
  return hash;
}
