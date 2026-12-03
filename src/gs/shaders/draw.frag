#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef REEMOTION_GS_INTERLOCK
#extension GL_ARB_fragment_shader_interlock : require
layout(pixel_interlock_ordered) in;
layout(rgba8ui, set = 0, binding = 0) coherent uniform uimage2D destination;
layout(r32ui, set = 0, binding = 2) coherent uniform uimage2D depthDestination;
#else
layout(input_attachment_index = 0, set = 0,
       binding = 0) uniform usubpassInput destination;
layout(input_attachment_index = 1, set = 0,
       binding = 2) uniform usubpassInput depthDestination;
#endif
layout(constant_id = 0) const bool alphaControls = false;
layout(constant_id = 1) const bool pipelineEffects = false;
layout(constant_id = 2) const bool textureMips = false;
layout(std430, set = 0, binding = 4) readonly buffer DrawState { uvec4 state[]; };
layout(set = 0, binding = 1) uniform usampler2D textureImage[7];
layout(std430, set = 0, binding = 3) readonly buffer Palette { uint clut[]; };
layout(location = 0) in vec2 texcoord;
layout(location = 1) in vec4 rgba;
layout(location = 2) noperspective in vec3 textureSTQ;
layout(location = 3) noperspective in float depthDelta;
layout(location = 4) noperspective in float fogValue;
#ifndef REEMOTION_GS_INTERLOCK
layout(location = 0) out uvec4 result;
layout(location = 1) out uint depthResult;
#endif
layout(push_constant) uniform Params { uvec4 p[8]; }
pc;
#include "pixel.glsl"
#include "source.glsl"
void main() {
  uvec4 s, extra;
  uint sourceZ;
  bool pass, aa;
  if (!gs_source(ivec2(gl_FragCoord.xy), rgba, texcoord, textureSTQ,
                 depthDelta, fogValue, s, sourceZ, pass, aa, extra)) discard;
  uint test = pc.p[2].x;
  // Destination read/modify/write is ordered for fragments covering this pixel.
#ifdef REEMOTION_GS_INTERLOCK
  beginInvocationInterlockARB();
  uvec4 d = imageLoad(destination, ivec2(gl_FragCoord.xy));
  uint oldZ = 0;
  if ((test & (1u << 16)) != 0 && ((test >> 17) & 3) != 0 &&
      (((test >> 17) & 3) > 1 || pc.p[7].w != 0))
    oldZ = imageLoad(depthDestination, ivec2(gl_FragCoord.xy)).r;
  uvec4 result;
  uint depthResult;
#else
  uvec4 d = subpassLoad(destination);
  uint oldZ = subpassLoad(depthDestination).r;
#endif
  bool writeColor, writeDepth;
  gs_destination(s, sourceZ, pass, aa, extra, ivec2(gl_FragCoord.xy), d, oldZ,
                 result, depthResult, writeColor, writeDepth);
#ifdef REEMOTION_GS_INTERLOCK
  if (writeColor)
    imageStore(destination, ivec2(gl_FragCoord.xy), result);
  if (writeDepth)
    imageStore(depthDestination, ivec2(gl_FragCoord.xy), uvec4(depthResult));
  endInvocationInterlockARB();
#endif
}
