// Integer pixel tests, blending and masks, independent of destination storage.
// Callers own source shading/alpha KEEP rejection and synchronization.
void gs_destination(uvec4 s, uint sourceZ, bool pass, bool aa, uvec4 extra,
                    ivec2 pixel, uvec4 d, uint oldZ, out uvec4 result,
                    out uint depthResult, out bool writeColor, out bool writeDepth) {
  uint test = pc.p[2].x;
  uint afail = (test >> 12) & 3;
  writeColor = pass || afail != 2;
  writeDepth = pc.p[7].w != 0 && (pass || afail == 2);
  uint ztest = (test >> 17) & 3;
  bool depthPass = (test & (1u << 16)) == 0 || ztest == 1 ||
                   (ztest == 2 && sourceZ >= oldZ) ||
                   (ztest == 3 && sourceZ > oldZ);
  // The pinned PCSX2 SW reference rejects DATE on CT24 (manual v6.0 differs).
  bool destinationPass = true;
  if (alphaControls)
    destinationPass = (test & (1u << 14)) == 0u ||
                      (pc.p[1].w != 1u && ((d.a >> 7u) & 1u) == ((test >> 15u) & 1u));
  writeColor = writeColor && destinationPass && depthPass;
  writeDepth = writeDepth && destinationPass && depthPass;
  depthResult = writeDepth ? sourceZ : oldZ;
  ivec3 rgb = ivec3(s.rgb);
  if (pc.p[1].w == 1)
    d.a = 128;
  if (((pc.p[0].w & 1u) != 0u || aa) &&
      (!alphaControls || (pc.p[0].w & 2u) == 0u || (s.a & 128u) != 0u)) {
    ivec3 a = pc.p[3].x == 0   ? ivec3(s.rgb)
              : pc.p[3].x == 1 ? ivec3(d.rgb)
                               : ivec3(0);
    ivec3 b = pc.p[3].y == 0   ? ivec3(s.rgb)
              : pc.p[3].y == 1 ? ivec3(d.rgb)
                               : ivec3(0);
    int c = int(pc.p[3].z == 0 ? s.a : pc.p[3].z == 1 ? d.a : pc.p[2].z);
    ivec3 v = pc.p[3].w == 0   ? ivec3(s.rgb)
              : pc.p[3].w == 1 ? ivec3(d.rgb)
                               : ivec3(0);
    rgb = ((a - b) * c >> 7) + v;
  }
  if (pipelineEffects && (pc.p[0].w & 16u) != 0u && pc.p[1].w == 2u) {
    uint cell = ((uint(pixel.y) & 3u) * 4u + (uint(pixel.x) & 3u)) * 4u;
    uint word = cell < 32u ? extra.x : extra.y;
    int amount = int((word >> (cell & 31u)) & 7u);
    rgb += ivec3(amount >= 4 ? amount - 8 : amount);
  }
  if (pc.p[2].w != 0)
    rgb = clamp(rgb, ivec3(0), ivec3(255));
  result = uvec4(uvec3(rgb) & 255, s.a);
  if (alphaControls && (pc.p[0].w & 4u) != 0u)
    result.a |= 128u;
  uint mask = pc.p[1].z;
  uvec4 m =
      uvec4(mask & 255, (mask >> 8) & 255, (mask >> 16) & 255, mask >> 24);
  if (pc.p[1].w == 1)
    m.a = 255;
  if (!pass && afail == 3 && pc.p[1].w == 0)
    m.a = 255;
  result = (result & ~m) | (d & m);
  if (pc.p[1].w == 2) {
    result.rgb &= 248;
    result.a &= 128;
  }
  if (!writeColor)
    result = d;
}
