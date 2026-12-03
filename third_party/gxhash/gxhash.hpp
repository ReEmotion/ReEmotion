// C++17 port of ogxd/gxhash 4.0.0, commit
// 5e00a497289d1c2f0ae07e5f956654c77f1cfc09. See LICENSE-gxhash (MIT).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "This port supports little-endian targets only"
#endif

// Match upstream's page-aware speculative loads by default. Set to 1 for
// object-bounds-safe loads (recommended with sanitizers / tagged memory).
#ifndef GXHASH_STRICT_BOUNDS
#define GXHASH_STRICT_BOUNDS 0
#endif
#define GX_INLINE inline __attribute__((always_inline))
#define GX_NOINLINE __attribute__((noinline))
#if defined(__aarch64__) && defined(__ARM_FEATURE_AES)
#include <arm_neon.h>
#define GX_ARM 1
#elif defined(__x86_64__) && defined(__AES__) && defined(__SSE2__)
#include <immintrin.h>
#define GX_ARM 0
#else
#error "gxhash needs ARM64 AES+NEON or x86-64 AES+SSE2; compile for your native CPU"
#endif

namespace gxhash {
struct hash128 { std::uint64_t low64, high64; };
namespace detail {
#if GX_ARM
using state = uint8x16_t;
GX_INLINE state zero() { return vdupq_n_u8(0); }
GX_INLINE state load(const void* p) { return vld1q_u8(static_cast<const std::uint8_t*>(p)); }
GX_INLINE state seed_vec(std::int64_t s) { return vreinterpretq_u8_s64(vdupq_n_s64(s)); }
GX_INLINE state length(std::size_t n) {
    state out;
    asm("fmov %d0, %1" : "=w"(out) : "r"(std::uint64_t(n)));
    return out;
}
GX_INLINE state xorr(state a, state b) { return veorq_u8(a, b); }
GX_INLINE state aes(state a, state key) { return xorr(vaesmcq_u8(vaeseq_u8(a, zero())), key); }
GX_INLINE state aes_last(state a) { return vaeseq_u8(a, zero()); }
GX_INLINE state start(state key, state b) { return vaesmcq_u8(vaeseq_u8(key, b)); }
GX_INLINE state absorb(state a, state b) {
    asm("aese %0.16b, %1.16b\n\taesmc %0.16b, %0.16b" : "+w"(a) : "w"(b));
    return a;
}
GX_INLINE state end(state a) { return a; }
GX_INLINE state encrypt_pending(state a, state pending, state key) { return xorr(absorb(a, pending), key); }
#else
using state = __m128i;
GX_INLINE state zero() { return _mm_setzero_si128(); }
GX_INLINE state load(const void* p) { return _mm_loadu_si128(static_cast<const __m128i*>(p)); }
GX_INLINE state seed_vec(std::int64_t s) { return _mm_set1_epi64x(s); }
GX_INLINE state length(std::size_t n) { return _mm_cvtsi64_si128(std::int64_t(n)); }
GX_INLINE state xorr(state a, state b) { return _mm_xor_si128(a, b); }
GX_INLINE state aes(state a, state key) { return _mm_aesenc_si128(a, key); }
GX_INLINE state aes_last(state a) { return _mm_aesenclast_si128(a, zero()); }
GX_INLINE state start(state key, state b) { return xorr(key, b); }
GX_INLINE state absorb(state a, state b) { return aes(a, b); }
GX_INLINE state end(state a) { return aes(a, zero()); }
GX_INLINE state encrypt_pending(state a, state pending, state key) { return aes(xorr(a, pending), key); }
#endif
GX_INLINE state key() {
    alignas(16) static constexpr std::uint32_t k[4] = {0xF2784542,0xB09D3E21,0x89C222E5,0xFC3BC28E};
    return load(k);
}
struct pending_state { state hash, pending; };
GX_INLINE pending_state end_xor(state a, state b) {
#if GX_ARM
    return {a, b};
#else
    return {aes(a, b), zero()};
#endif
}
GX_INLINE state finish(state a, state pending = zero()) {
    return aes_last(aes(encrypt_pending(a, pending, key()), zero()));
}
GX_INLINE state merge(state a, state b) { return aes(aes(a, zero()), b); }
GX_INLINE state absorb_two(state a, state b) { return absorb(absorb(a, zero()), b); }

// len is 1..15. The fast path reproduces upstream's deliberate overread.
GX_INLINE state partial(const std::uint8_t* p, std::size_t len) {
#if GXHASH_STRICT_BOUNDS
    alignas(16) std::uint8_t tmp[16];
    std::memset(tmp, int(len), 16);
    std::memcpy(tmp, p, len);
    return load(tmp);
#else
    const auto address = reinterpret_cast<std::uintptr_t>(p);
    if (__builtin_expect((address & 4095) < 4096 - 16, 1)) {
        state bytes;
#if GX_ARM
        asm("ld1 {%0.16b}, [%1]" : "=w"(bytes) : "r"(p) : "memory");
        alignas(16) static constexpr std::uint8_t masks[32] = {
            255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
            0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
        return vbslq_u8(load(masks + 16 - len), bytes, vdupq_n_u8(std::uint8_t(len)));
#else
        asm("movdqu (%1), %0" : "=x"(bytes) : "r"(p) : "memory");
        const state indices = _mm_setr_epi8(0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15);
        const state lens = _mm_set1_epi8(char(len));
        return xorr(_mm_and_si128(xorr(bytes, lens), _mm_cmpgt_epi8(lens, indices)), lens);
#endif
    }
    // Page boundary: load the vector ending at the end of input, then shift.
    state bytes;
    const auto* q = reinterpret_cast<const void*>(address + len - 16);
#if GX_ARM
    asm("ld1 {%0.16b}, [%1]" : "=w"(bytes) : "r"(q) : "memory");
    alignas(16) static constexpr std::uint8_t ids[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    const uint8x16x2_t table = {bytes, vdupq_n_u8(std::uint8_t(len))};
    return vqtbl2q_u8(table, vaddq_u8(load(ids), vdupq_n_u8(std::uint8_t(16-len))));
#else
    asm("movdqu (%1), %0" : "=x"(bytes) : "r"(q) : "memory");
    alignas(16) std::uint8_t tmp[32];
    _mm_storeu_si128(reinterpret_cast<state*>(tmp), bytes);
    std::memset(tmp+16, int(len), 16);
    return load(tmp+16-len);
#endif
#endif
}

template<std::size_t L>
GX_INLINE state compress_lanes(const std::uint8_t* p, std::size_t len, state seed) {
    const auto* last = p + len - L*16;
    state lanes[L];
    for (std::size_t i=0;i<L;++i) lanes[i] = start(seed, load(p+i*16));
    p += L*16;
    while (p < last) {
        for (std::size_t i=0;i<L;++i) lanes[i] = absorb(lanes[i], load(p+i*16));
        p += L*16;
    }
    for (std::size_t i=0;i<L;++i) lanes[i] = end(absorb(lanes[i], load(last+i*16)));
    for (std::size_t n=L/2;n;n/=2)
        for (std::size_t i=0;i<n;++i)
            lanes[i] = n==L/2 ? aes(lanes[i], lanes[i+n]) : merge(lanes[i], lanes[i+n]);
    return lanes[0];
}

// Native x86 builds automatically use VAES+AVX2 for the 16-lane path.
GX_NOINLINE inline state compress16(const std::uint8_t* p, std::size_t len, state seed) {
#if !GX_ARM && defined(__VAES__) && defined(__AVX2__)
    const auto* last = p + len - 256;
    const __m256i s = _mm256_broadcastsi128_si256(seed);
    const __m256i z = _mm256_setzero_si256();
    __m256i lanes[8];
    for (int i=0;i<8;++i) lanes[i] = _mm256_xor_si256(s, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p+i*32)));
    p += 256;
    while (p<last) {
        for (int i=0;i<8;++i) lanes[i] = _mm256_aesenc_epi128(lanes[i], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p+i*32)));
        p += 256;
    }
    for (int i=0;i<8;++i) lanes[i] = _mm256_aesenc_epi128(_mm256_aesenc_epi128(lanes[i], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(last+i*32))), z);
    for (int i=0;i<4;++i) lanes[i] = _mm256_aesenc_epi128(lanes[i],lanes[i+4]);
    for (int i=0;i<2;++i) lanes[i] = _mm256_aesenc_epi128(_mm256_aesenc_epi128(lanes[i],z),lanes[i+2]);
    const auto a = _mm256_aesenc_epi128(_mm256_aesenc_epi128(lanes[0],z),lanes[1]);
    return finish(xorr(merge(_mm256_castsi256_si128(a),_mm256_extracti128_si256(a,1)),length(len)));
#else
    return finish(xorr(compress_lanes<16>(p,len,seed),length(len)));
#endif
}
GX_NOINLINE inline state compress_large(const std::uint8_t* p, std::size_t len, state seed) {
    if (len > 2048) return compress16(p,len,seed);
    const state h = len<=512 ? compress_lanes<4>(p,len,seed) : compress_lanes<8>(p,len,seed);
    return finish(xorr(h,length(len)));
}
GX_INLINE state hash(const void* data, std::size_t len, std::int64_t seed) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    state s = seed_vec(seed);
    if (len<16) return finish(end(start(s,len ? partial(p,len) : zero())));
    s = end(start(s,key()));
    if (len>128) return compress_large(p,len,s);
    pending_state h;
    if (len==16) h = end_xor(start(s,load(p)),length(len));
    else {
        const auto* e = p+len;
        state a = absorb_two(start(s,load(p)),load(e-16));
        if (len>32) {
            a = absorb_two(a,load(p+16));
            if (len>48) {
                a = absorb_two(a,load(e-32));
                if (len>64) {
                    state b = absorb_two(start(s,load(p+32)),load(e-48));
                    if (len>96) {
                        b = absorb_two(b,load(p+48));
                        b = absorb_two(b,load(e-64));
                    }
                    h = end_xor(b,length(len));
                    h.hash = merge(end(a),h.hash);
                    return finish(h.hash,h.pending);
                }
            }
        }
        h = end_xor(a,length(len));
    }
    return finish(h.hash,h.pending);
}
} // namespace detail
GX_INLINE hash128 gxhash128(const void* data, std::size_t len, std::int64_t seed=0) {
    const auto v = detail::hash(data,len,seed);
    hash128 out;
    std::memcpy(&out,&v,16);
    return out;
}
GX_INLINE std::uint64_t gxhash64(const void* data, std::size_t len, std::int64_t seed=0) {
    return gxhash128(data,len,seed).low64;
}
GX_INLINE std::uint32_t gxhash32(const void* data, std::size_t len, std::int64_t seed=0) {
    return std::uint32_t(gxhash64(data,len,seed));
}
} // namespace gxhash
#undef GX_INLINE
#undef GX_NOINLINE
#undef GX_ARM
