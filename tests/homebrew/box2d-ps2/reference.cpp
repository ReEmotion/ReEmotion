#include "scene.hpp"

#include <cstdio>

int main() {
  float observed[4];
  unsigned error = physicsSmoke(observed);
  std::printf(
      "SMOKE error=%u fall_y=%.9g fall_vy=%.9g rest_y=%.9g rest_vy=%.9g\n",
      error, observed[0], observed[1], observed[2], observed[3]);
  if (error)
    return 1;
  for (unsigned count : BodyCounts) {
    Scene scene;
    BodyState state[MaxBodies];
    scene.create(count);
    for (unsigned i = 0; i < Warmup + Frames; ++i)
      scene.step();
    scene.snapshot(state);
    b2Counters counters = scene.counters();
    if (!validState(state, count) || counters.contactCount <= 0)
      return 2;
    std::printf("CASE bodies=%u hash=%08x contacts=%d bytes=%d\n", count,
                stateHash(state, count), counters.contactCount,
                counters.byteCount);
    for (unsigned i = 0; i < count; ++i) {
      const auto &s = state[i];
      std::printf("BODY %u %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n", i, s.x, s.y,
                  s.c, s.s, s.vx, s.vy, s.w);
    }
    scene.destroy();
    if (b2GetByteCount() != 0)
      return 3;
  }
  std::puts("Box2D reference COMPLETE");
}
