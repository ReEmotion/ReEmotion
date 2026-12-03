#pragma once

#include <box2d/box2d.h>
#include <cstdint>

constexpr unsigned MaxBodies = 256, Frames = 60, Warmup = 120;
constexpr unsigned BodyCounts[] = {64, 128, 256};
constexpr float HalfSize = 0.45f;
struct BodyState {
  float x, y, c, s, vx, vy, w;
};
static_assert(sizeof(BodyState) == 28);

// Owns one single-worker world. Destroy it before creating the next scene.
class Scene {
  b2WorldId world{};
  b2BodyId bodies[MaxBodies]{};
  unsigned count = 0, stepIndex = 0;

public:
  void create(unsigned bodyCount);
  void step();
  void snapshot(BodyState *output) const;
  b2Counters counters() const;
  void destroy();
};

// Independent free-fall/contact checks; returns a diagnostic failure code.
unsigned physicsSmoke(float *observed);
bool validState(const BodyState *states, unsigned count);
std::uint32_t stateHash(const BodyState *states, unsigned count);
