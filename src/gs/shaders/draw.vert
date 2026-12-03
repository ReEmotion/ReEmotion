#version 450
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in uint color;
layout(location = 3) in uint depth;
layout(location = 4) in vec3 stq;
layout(location = 5) in float fog;
layout(location = 0) out vec2 texcoord;
layout(location = 1) out vec4 rgba;
layout(location = 2) noperspective out vec3 textureSTQ;
layout(location = 3) noperspective out float depthDelta;
layout(location = 4) noperspective out float fogValue;
layout(push_constant) uniform Params { uvec4 p[8]; }
pc;
void main() {
  vec2 samplePosition = position + ((pc.p[5].w & 2u) != 0u ? vec2(0.5) : vec2(0));
  gl_Position = vec4(samplePosition * 2.0 / vec2(pc.p[0].xy) - 1.0, 0, 1);
  texcoord = uv;
  textureSTQ = stq;
  fogValue = fog;
  // Keep the integer base out of floating interpolation, including flat B32 Z.
  depthDelta = float(depth - pc.p[7].x);
  rgba =
      vec4(color & 255, (color >> 8) & 255, (color >> 16) & 255, color >> 24);
}
