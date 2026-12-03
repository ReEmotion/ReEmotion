#include "scene.hpp"

#include <array>
#include <bit>
#include <cmath>

static b2WorldId makeWorld() {
  b2WorldDef def = b2DefaultWorldDef();
  def.gravity = {0.0f, -10.0f};
  def.enableSleep = false;
  def.workerCount = 1;
  return b2CreateWorld(&def);
}

static void shape(b2BodyId body, float hx, float hy, b2Vec2 center) {
  b2ShapeDef def = b2DefaultShapeDef();
  def.density = 1.0f;
  def.material.friction = 0.5f;
  b2Polygon polygon = b2MakeOffsetBox(hx, hy, center, b2Rot_identity);
  b2CreatePolygonShape(body, &def, &polygon);
}

void Scene::create(unsigned bodyCount) {
  world = makeWorld();
  count = bodyCount;
  stepIndex = 0;
  b2BodyDef ground = b2DefaultBodyDef();
  b2BodyId bounds = b2CreateBody(world, &ground);
  shape(bounds, 11.0f, 0.5f, {0.0f, -0.5f});
  shape(bounds, 0.5f, 12.0f, {-10.5f, 11.5f});
  shape(bounds, 0.5f, 12.0f, {10.5f, 11.5f});
  for (unsigned i = 0; i < count; ++i) {
    b2BodyDef def = b2DefaultBodyDef();
    def.type = b2_dynamicBody;
    def.position = {-7.8f + float(i % 16) * 1.04f,
                    0.6f + float(i / 16) * 1.04f};
    def.rotation = b2MakeRot(float(int(i % 5) - 2) * 0.015f);
    def.enableSleep = false;
    bodies[i] = b2CreateBody(world, &def);
    shape(bodies[i], HalfSize, HalfSize, {0.0f, 0.0f});
  }
}

void Scene::step() {
  if (stepIndex % 30 == 0) {
    const unsigned index = (stepIndex / 30 * 17) % count;
    b2Body_ApplyLinearImpulseToCenter(
        bodies[index], {(stepIndex & 32) ? -1.5f : 1.5f, 3.0f}, true);
  }
  b2World_Step(world, 1.0f / 60.0f, 4);
  ++stepIndex;
}

void Scene::snapshot(BodyState *output) const {
  for (unsigned i = 0; i < count; ++i) {
    b2Transform t = b2Body_GetTransform(bodies[i]);
    b2Vec2 v = b2Body_GetLinearVelocity(bodies[i]);
    output[i] = {t.p.x,
                 t.p.y,
                 t.q.c,
                 t.q.s,
                 v.x,
                 v.y,
                 b2Body_GetAngularVelocity(bodies[i])};
  }
}

b2Counters Scene::counters() const { return b2World_GetCounters(world); }
void Scene::destroy() { b2DestroyWorld(world); }

unsigned physicsSmoke(float *observed) {
  b2WorldId world = makeWorld();
  b2BodyDef ground = b2DefaultBodyDef();
  shape(b2CreateBody(world, &ground), 20.0f, 0.5f, {0.0f, -0.5f});
  b2BodyDef def = b2DefaultBodyDef();
  def.type = b2_dynamicBody;
  def.position = {0.0f, 10.0f};
  b2BodyId body = b2CreateBody(world, &def);
  shape(body, 0.5f, 0.5f, {0.0f, 0.0f});
  for (unsigned i = 0; i < 60; ++i)
    b2World_Step(world, 1.0f / 60.0f, 4);
  observed[0] = b2Body_GetPosition(body).y;
  observed[1] = b2Body_GetLinearVelocity(body).y;
  for (unsigned i = 0; i < 180; ++i)
    b2World_Step(world, 1.0f / 60.0f, 4);
  observed[2] = b2Body_GetPosition(body).y;
  observed[3] = b2Body_GetLinearVelocity(body).y;
  const bool contact = b2World_GetCounters(world).contactCount > 0;
  b2DestroyWorld(world);
  if (!(observed[0] > 4.95f && observed[0] < 5.03f && observed[1] < -9.95f &&
        observed[1] > -10.05f))
    return 1;
  if (!(observed[2] > 0.45f && observed[2] < 0.55f &&
        std::fabs(observed[3]) < 0.05f && contact))
    return 2;
  return 0;
}

bool validState(const BodyState *states, unsigned count) {
  for (unsigned i = 0; i < count; ++i) {
    const auto &s = states[i];
    if (!(std::isfinite(s.x) && std::isfinite(s.y) && std::isfinite(s.c) &&
          std::isfinite(s.s) && std::isfinite(s.vx) && std::isfinite(s.vy) &&
          std::isfinite(s.w) && std::fabs(s.x) < 11.0f && s.y > -0.1f &&
          s.y < 24.0f && std::fabs(s.c * s.c + s.s * s.s - 1.0f) < 0.01f))
      return false;
  }
  return true;
}

std::uint32_t stateHash(const BodyState *states, unsigned count) {
  std::uint32_t hash = 2166136261u;
  for (unsigned i = 0; i < count; ++i) {
    const auto words = std::bit_cast<std::array<std::uint32_t, 7>>(states[i]);
    for (std::uint32_t word : words)
      for (unsigned byte = 0; byte < 4; ++byte)
        hash = (hash ^ ((word >> (byte * 8)) & 255)) * 16777619u;
  }
  return hash;
}
