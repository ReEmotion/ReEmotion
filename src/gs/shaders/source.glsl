// Source shading and GS coverage shared by image and canonical-memory raster.
int floorQuotient(int a, int b) {
  int q = a / b;
  return q - (a - q * b < 0 ? 1 : 0);
}
vec4 unpackColor(uint c) {
  return vec4(c & 255u, (c >> 8u) & 255u, (c >> 16u) & 255u, c >> 24u);
}
uvec2 edgeCross(ivec2 delta, ivec2 p) {
  int ah, al, bh, bl;
  imulExtended(delta.x, p.y, ah, al);
  imulExtended(delta.y, p.x, bh, bl);
  uint low = uint(al) - uint(bl);
  int high = ah - bh - (uint(al) < uint(bl) ? 1 : 0);
  return uvec2(low, uint(high));
}
float edgeFloat(uvec2 value) {
  bool negative = int(value.y) < 0;
  if (negative) {
    value.x = ~value.x + 1u;
    value.y = ~value.y + uint(value.x == 0u);
  }
  float magnitude = float(value.y) * 4294967296.0 + float(value.x);
  return negative ? -magnitude : magnitude;
}
bool insideEdge(ivec4 edge, ivec2 pixel, bool positive, bool inclusive) {
  uvec2 value = edgeCross(edge.zw - edge.xy, pixel * 16 - edge.xy);
  if (all(equal(value, uvec2(0)))) return inclusive;
  return positive ? int(value.y) >= 0 : int(value.y) < 0;
}
// GS integer diamond-exit line stepping. Quotient/remainder decomposition
// avoids overflowing 32-bit products; neither int64 nor per-pixel loops.
bool lineSample(uint base, uint flags, ivec2 pixel, out float fraction, out uint coverage) {
  ivec4 range = ivec4(state[base + 7u]);
  ivec4 step = ivec4(state[base + 8u]);
  bool stepX = (flags & 32u) != 0u;
  int major = (stepX ? pixel.x : pixel.y);
  int minor = (stepX ? pixel.y : pixel.x);
  int n = range.w * (major - range.x);
  if (n < 0 || range.w * (range.y - major) < 0) return false;
  int scale = 32 * step.z;
  int initial = 2 * step.z * (step.y - 16 * range.z) +
                2 * step.w * range.w * (16 * range.x - step.x);
  int product = step.w * n;
  int quotient = product / step.z;
  int residue = initial + 32 * (product - quotient * step.z);
  int carry = floorQuotient(residue + scale / 2, scale);
  int nearest = range.z + quotient + carry;
  int decision = residue - scale * carry;
  int offset = minor - nearest;
  fraction = float(16 * major - step.x) / float(range.w * step.z);
  coverage = 128u;
  if ((flags & 2u) == 0u) return offset == 0;
  if ((flags & 4u) != 0u) {
    float d = float(decision) / float(scale);
    bool side = (flags & 16u) != 0u, topLeft = (flags & 8u) != 0u;
    int expectedOffset;
    int cov;
    if (d > 0.0) {
      cov = int(65535.0 * (side ? 1.0 - d : d));
      expectedOffset = side ? 0 : 1;
    } else if (d < 0.0) {
      cov = int(65535.0 * (side ? -d : 1.0 + d));
      expectedOffset = side ? -1 : 0;
    } else {
      cov = topLeft ? 0 : 65535;
      expectedOffset = topLeft ? (side ? -1 : 1) : 0;
    }
    if (offset != expectedOffset) return false;
    ivec4 bounds = ivec4(state[base + 11u]);
    if (any(lessThan(pixel, bounds.xy)) || any(greaterThan(pixel, bounds.zw))) return false;
    if (!insideEdge(ivec4(state[base + 9u]), pixel, (flags & 256u) != 0u, (flags & 64u) != 0u) ||
        !insideEdge(ivec4(state[base + 10u]), pixel, (flags & 256u) != 0u, (flags & 128u) != 0u)) return false;
    coverage = uint(clamp(cov, 0, 65535)) >> 9u;
    return true;
  }
  uint neighbor = uint(clamp(int(65535.0 * abs(float(decision) / float(scale))), 0, 65535));
  if (offset == 0) coverage = (65535u - neighbor) >> 9u;
  else if (offset == (decision >= 0 ? 1 : -1)) coverage = neighbor >> 9u;
  else return false;
  return true;
}
int coord(int a, int size, uint mode, uint lo, uint hi) {
  if (mode == 0)
    return a & (size - 1);
  if (mode == 1)
    return clamp(a, 0, size - 1);
  if (mode == 2)
    return clamp(a, int(lo), int(hi));
  return (a & int(lo)) | int(hi);
}
uvec4 fetchLevel(ivec2 q, uint level) {
  // Constant sampler indices require no descriptor-indexing or dynamically
  // indexed sampled-image feature on Vulkan 1.1 devices such as RK3566.
  switch (level) {
  case 1u: return texelFetch(textureImage[1], q, 0);
  case 2u: return texelFetch(textureImage[2], q, 0);
  case 3u: return texelFetch(textureImage[3], q, 0);
  case 4u: return texelFetch(textureImage[4], q, 0);
  case 5u: return texelFetch(textureImage[5], q, 0);
  case 6u: return texelFetch(textureImage[6], q, 0);
  default: return texelFetch(textureImage[0], q, 0);
  }
}
ivec2 logicalTextureSize() {
  return ivec2(1u << ((pc.p[6].w >> 15u) & 15u),
               1u << ((pc.p[6].w >> 19u) & 15u));
}
uvec4 texel(ivec2 q, uint level) {
  ivec2 size = max(logicalTextureSize() >> int(level), ivec2(1));
  q.x = coord(q.x, size.x, pc.p[4].x, pc.p[4].z >> level, pc.p[5].x >> level);
  q.y = coord(q.y, size.y, pc.p[4].y, pc.p[4].w >> level, pc.p[5].y >> level);
  uvec4 t = fetchLevel(q, level);
  uint format = pc.p[6].w & 63u;
  bool eight = format == 0x13u || format == 0x1bu;
  bool indexed = eight || format == 0x14u || format == 0x24u || format == 0x2cu;
  if (indexed) {
    uint cpsm = (pc.p[6].w >> 6u) & 15u, csa = (pc.p[6].w >> 10u) & 31u;
    uint at = cpsm == 0u ? (eight ? min((t.r & 240u) + (csa & 15u) * 16u, 240u) + (t.r & 15u)
                                     : (csa & 15u) * 16u + t.r) : csa * 16u + t.r;
    uint raw = (clut[at / 2u] >> ((at & 1u) * 16u)) & 0xffffu;
    if (cpsm == 0u) {
      uint hi = at + 256u;
      raw |= ((clut[hi / 2u] >> ((hi & 1u) * 16u)) & 0xffffu) << 16u;
      t = uvec4(raw & 255u, (raw >> 8u) & 255u, (raw >> 16u) & 255u, raw >> 24u);
    } else
      t = uvec4((raw & 31u) << 3u, ((raw >> 5u) & 31u) << 3u,
                ((raw >> 10u) & 31u) << 3u, (raw & 0x8000u) != 0u ? 128u : 0u);
    format = cpsm;
  }
  if (format >= 0x30u) format &= 15u;
  bool alphaZero = t.a == 0u;
  if (format == 2u || format == 10u)
    t.a = t.a == 0 ? pc.p[6].x : pc.p[6].y;
  if (format == 1u)
    t.a = pc.p[6].x;
  if ((format == 1u || format == 2u || format == 10u) && pc.p[6].z != 0 &&
      (format == 1u || alphaZero) && all(equal(t.rgb, uvec3(0))))
    t.a = 0;
  return t;
}
uvec4 sampleLevel(vec2 baseCoordinate, uint level, bool linear) {
  vec2 coordinate = baseCoordinate / float(1u << level);
  if (!linear) return texel(ivec2(floor(coordinate)), level);
  vec2 a = coordinate - vec2(0.5);
  ivec2 q = ivec2(floor(a));
  vec2 w = fract(a);
  return uvec4(mix(
      mix(vec4(texel(q, level)), vec4(texel(q + ivec2(1, 0), level)), w.x),
      mix(vec4(texel(q + ivec2(0, 1), level)), vec4(texel(q + ivec2(1, 1), level)), w.x), w.y));
}
uvec4 sampleTexture(vec2 coordinate, float logQ, uvec4 mip, bool controls) {
  bool linear = pc.p[5].z != 0u;
  if (!controls) return sampleLevel(coordinate, 0u, linear);
  int k = int(mip.y << 20u) >> 20;
  float lod = float(k) / 16.0;
  if ((mip.x & 1u) == 0u && (pc.p[5].w & 1u) != 0u)
    lod -= logQ * float(1u << ((mip.x >> 19u) & 3u));
  uint mode = (mip.x >> 6u) & 7u;
  if (lod > 0.0) linear = mode == 1u || mode >= 4u;
  if (mode < 2u || lod <= 0.0) return sampleLevel(coordinate, 0u, linear);
  uint maximum = min((mip.x >> 2u) & 7u, 6u);
  uint fixedLod = min(uint(clamp(lod, 0.0, float(maximum)) * 65536.0), maximum << 16u);
  if ((mode & 1u) == 0u)
    return sampleLevel(coordinate, min((fixedLod + 32768u) >> 16u, maximum), linear);
  // The selected software scanline reference reduces this to fifteen weight
  // bits before its signed color interpolation.
  uint level = fixedLod >> 16u, fraction = fixedLod & 65534u;
  uvec4 a = sampleLevel(coordinate, level, linear);
  uvec4 b = sampleLevel(coordinate, min(level + 1u, maximum), linear);
  return (a * (65536u - fraction) + b * fraction) >> 16u;
}
void wideProjection(uint base, ivec2 pixel, out vec2 projected, out float logQ) {
  uvec4 info = state[base];
  vec3 weights;
  if (info.x != 0u) {
    int first = int(info.z), last = int(info.w);
    float t = first == last ? 0.0 :
        float((info.y != 0u ? pixel.x : pixel.y) - first) / float(last - first);
    weights = vec3(1.0 - t, t, 0.0);
  } else {
    ivec2 a = ivec2(state[base + 1u].xy), b = ivec2(state[base + 3u].xy),
          c = ivec2(state[base + 5u].xy), p = pixel * 16;
    float area = edgeFloat(edgeCross(b - a, c - a));
    // Calculate all three complete determinants. Deriving A as 1-B-C loses
    // an extreme-Q vertex when cancellation rounds the other weights to one.
    weights = vec3(edgeFloat(edgeCross(b - p, c - p)),
                   edgeFloat(edgeCross(c - p, a - p)),
                   edgeFloat(edgeCross(a - p, b - p))) / area;
    weights = max(weights, vec3(0));
  }
  int scale = -126;
  for (uint i = 0u; i < 3u; ++i)
    if (weights[i] > 0.0) scale = max(scale, int(state[base + 1u + 2u * i].z));
  precise vec2 numerator = vec2(0);
  precise float denominator = 0.0;
  for (uint i = 0u; i < 3u; ++i) {
    if (weights[i] == 0.0) continue;
    uvec4 vertex = state[base + 1u + 2u * i];
    int exponent = int(vertex.z) - scale;
    // Contributions beyond the B32 range are negligible even for the smallest
    // nonzero fixed-grid barycentric weight. Avoid an undefined ldexp result.
    float q = exponent < -126 ? 0.0 : ldexp(uintBitsToFloat(vertex.w), exponent);
    float w = weights[i] * q;
    numerator += w * uintBitsToFloat(state[base + 2u + 2u * i].xy);
    denominator += w;
  }
  projected = numerator / denominator;
  projected += fma(-projected, vec2(denominator), numerator) / denominator;
  logQ = log2(denominator / (weights.x + weights.y + weights.z)) + float(scale);
}
bool gs_source(ivec2 pixel, vec4 rgba, vec2 texcoord, vec3 textureSTQ,
               float depthDelta, float fogValue, out uvec4 s, out uint sourceZ,
               out bool pass, out bool aa, out uvec4 extra) {
  extra = uvec4(0);
  vec4 sourceColor = rgba;
  vec2 sourceUV = texcoord;
  vec3 sourceSTQ = textureSTQ;
  float sourceFog = fogValue, sourceDelta = depthDelta;
  uint coverage = 128u;
  bool line = false;
  aa = false;
  bool mipControls = false;
  uvec4 mip = uvec4(0);
  if (pipelineEffects) {
    extra = state[pc.p[0].w >> 8u];
    if (textureMips && (extra.w & 512u) != 0u) {
      mipControls = true;
      mip = state[(pc.p[0].w >> 8u) + ((extra.w >> 10u) & 31u)];
    }
    uint scan = (pc.p[0].w >> 5u) & 3u;
    if (scan >= 2u && (uint(pixel.y) & 1u) == (scan & 1u)) return false;
    if ((pc.p[0].w & 128u) != 0u) {
      uint base = pc.p[0].w >> 8u;
      line = (extra.w & 1u) != 0u;
      aa = (extra.w & 2u) != 0u;
      if (line) {
        float fraction;
        if (!lineSample(base, extra.w, pixel, fraction, coverage)) return false;
        vec4 a = uintBitsToFloat(state[base + 1u]), b = uintBitsToFloat(state[base + 4u]);
        uvec4 ac = state[base + 2u], bc = state[base + 5u];
        vec4 aq = uintBitsToFloat(state[base + 3u]), bq = uintBitsToFloat(state[base + 6u]);
        sourceUV = mix(a.zw, b.zw, fraction);
        sourceSTQ = mix(vec3(uintBitsToFloat(ac.zw), aq.x), vec3(uintBitsToFloat(bc.zw), bq.x), fraction);
        sourceFog = mix(aq.y, bq.y, fraction);
        sourceColor = mix(unpackColor(ac.x), unpackColor(bc.x), fraction);
        sourceDelta = mix(float(ac.y - pc.p[7].x), float(bc.y - pc.p[7].x), fraction);
      }
    }
  }
  s = uvec4(clamp(sourceColor, vec4(0), vec4(255)));
  if (pc.p[0].z != 0) {
    vec2 coordinate = sourceUV;
    float logQ = 0.0;
    if ((pc.p[5].w & 1u) != 0u) {
      // Refine the implementation's reciprocal-based division at exact texel
      // boundaries. The residual also works on devices without float64.
      precise vec2 projected;
      if (pipelineEffects && (extra.w & 32768u) != 0u)
        wideProjection((pc.p[0].w >> 8u) + (extra.w >> 16u), pixel, projected, logQ);
      else {
        projected = sourceSTQ.xy / sourceSTQ.z;
        projected += fma(-projected, vec2(sourceSTQ.z), sourceSTQ.xy) / sourceSTQ.z;
        if (mipControls)
          logQ = log2(sourceSTQ.z) + float(int(pc.p[6].w) >> 23);
      }
      coordinate = projected * vec2(logicalTextureSize());
    }
    uvec4 t = sampleTexture(coordinate, logQ, mip, mipControls);
    uint f = pc.p[1].x;
    if (f == 0)
      s = min((s * t) >> 7, uvec4(255));
    else if (f == 1) {
      s.rgb = t.rgb;
      if (pc.p[1].y != 0)
        s.a = t.a;
    } else {
      s.rgb = min(((s.rgb * t.rgb) >> 7) + uvec3(s.a), uvec3(255));
      s.a = pc.p[1].y != 0 ? (f == 2 ? min(t.a + s.a, 255u) : t.a) : s.a;
    }
    if (pc.p[1].y == 0)
      s.a = uint(clamp(sourceColor.a, 0.0, 255.0));
  }
  if (aa && ((pc.p[0].w & 1u) == 0u || s.a == 128u)) s.a = coverage;
  if (pipelineEffects && (pc.p[0].w & 8u) != 0u) {
    ivec3 fog = ivec3(extra.z & 255u, (extra.z >> 8u) & 255u, (extra.z >> 16u) & 255u);
    int coefficient = int(clamp(sourceFog * 128.0, 0.0, 32640.0));
    s.rgb = uvec3(fog + (((ivec3(s.rgb) - fog) * coefficient) >> 15));
  }
  uint test = pc.p[2].x;
  uint ref = pc.p[2].y;
  pass = true;
  if ((test & 1) != 0) {
    uint fn = (test >> 1) & 7;
    pass = fn == 1 || (fn == 2 && s.a < ref) || (fn == 3 && s.a <= ref) ||
           (fn == 4 && s.a == ref) || (fn == 5 && s.a >= ref) ||
           (fn == 6 && s.a > ref) || (fn == 7 && s.a != ref);
  }
  uint afail = (test >> 12) & 3;
  if (!pass && afail == 0)
    return false;
  uint relativeZ = sourceDelta >= float(pc.p[7].y)
                       ? pc.p[7].y : uint(max(sourceDelta, 0.0));
  sourceZ = min(pc.p[7].x + relativeZ, pc.p[7].z);
  if (line) {
    // Endpoint prestep can extrapolate beyond either submitted Z. Retain the
    // unsigned integer base, including constant full-B32 depths.
    if (sourceDelta < 0.0) {
      float amount = ceil(-sourceDelta);
      if (amount >= 4294967296.0) sourceZ = 0u;
      else sourceZ = pc.p[7].x - min(uint(amount), pc.p[7].x);
    } else {
      if (sourceDelta >= 4294967296.0) sourceZ = 0xffffffffu;
      else sourceZ = pc.p[7].x + min(uint(sourceDelta), 0xffffffffu - pc.p[7].x);
    }
    sourceZ = min(sourceZ, pc.p[7].z);
  }
  return true;
}
