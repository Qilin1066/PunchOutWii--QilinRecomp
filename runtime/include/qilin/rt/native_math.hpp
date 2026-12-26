// The SDK's matrix routines, natively: four lanes at a time where the lifted original works on
// paired singles, and one test for the whole routine where the original's helpers test every result.
// The lifter selects these by the original function's instruction fingerprint.
//
// Each leaves the guest's memory and registers bit for bit as the original does, every FPR half it
// writes included. The lanes are the same operations on the same operands (IEEE single precision,
// one rounding each), and the console differs from the host only where a result isn't ordinary
// (fp::ordinary: a NaN, an infinity, or at or below the smallest normal single). `Ordinary` finds
// those over the whole routine; then nothing has been written yet, the routine says no, and the
// lifted original does it all. The same for what the native forms don't take on: a GQR0 that isn't
// floats, an address in the slow range, matrices that overlap where the order of the original's
// loads and stores would show, and a CPU without the fused multiply-add.
#pragma once

#include <cstring>
#include <initializer_list>

#include "qilin/rt/cpu.hpp"

#if QILIN_PS_IMPL == 1 && (defined(QILIN_PS_FUSED) || defined(QILIN_PS_FUSED_AT_RUN_TIME))
#define QILIN_NATIVE_MATH 1
#elif QILIN_PS_IMPL == 2 && !defined(QILIN_PS_NEON_SHIM)
#define QILIN_NATIVE_MATH 1
#endif

namespace qilin::rt {

#if defined(QILIN_NATIVE_MATH)
namespace native {

QILIN_INLINE bool fused_here() {
#if QILIN_PS_IMPL == 1 && defined(QILIN_PS_FUSED_AT_RUN_TIME)
    return fp::g_fma;
#else
    return true;
#endif
}
// One float of the guest's, outside the slow range.
QILIN_INLINE float float_at(Mem m, uint32_t a) { return fp::ffrom(read32_stack(m, a)); }
QILIN_INLINE void put_word(Mem m, uint32_t a, float f) { write32_stack(m, a, fp::fbits(f)); }

#if QILIN_PS_IMPL == 1
using F4 = __m128;
QILIN_INLINE F4 add(F4 a, F4 b) { return _mm_add_ps(a, b); }
QILIN_INLINE F4 mul(F4 a, F4 b) { return _mm_mul_ps(a, b); }
QILIN_INLINE F4 fma(F4 a, F4 b, F4 c) { return ps::fma_fast(a, b, c); }  // a * b + c
QILIN_INLINE F4 set4(float a) { return _mm_set1_ps(a); }
QILIN_INLINE __m128i swap4(__m128i x) {
#if defined(__SSSE3__) || defined(__AVX__) || (defined(_MSC_VER) && !defined(__clang__))  // (a CPU with FMA has it)
    return _mm_shuffle_epi8(x, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12));
#else
    x = _mm_or_si128(_mm_slli_epi16(x, 8), _mm_srli_epi16(x, 8));
    return _mm_shufflehi_epi16(_mm_shufflelo_epi16(x, 0xB1), 0xB1);
#endif
}
QILIN_INLINE F4 row(Mem m, uint32_t a) { return _mm_castsi128_ps(swap4(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m.base + a)))); }
QILIN_INLINE void put_row(Mem m, uint32_t a, F4 v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(m.base + a), swap4(_mm_castps_si128(v))); }
template <int N>
QILIN_INLINE F4 lane(F4 v) { return _mm_shuffle_ps(v, v, N * 0x55); }
QILIN_INLINE F4 low_high(F4 a, F4 b) { return _mm_castpd_ps(_mm_move_sd(_mm_castps_pd(b), _mm_castps_pd(a))); }
QILIN_INLINE F4 high_high(F4 a, F4 b) { return _mm_movehl_ps(b, a); }  // lanes 2 and 3 of a, then of b
QILIN_INLINE F4 low_low(F4 a, F4 b) { return _mm_movelh_ps(a, b); }
QILIN_INLINE F4 evens(F4 a, F4 b) { return _mm_shuffle_ps(a, b, 0x88); }     // a0 a2 b0 b2
QILIN_INLINE F4 odds(F4 a, F4 b) { return _mm_shuffle_ps(a, b, 0xDD); }      // a1 a3 b1 b3
QILIN_INLINE F4 make4(float a, float b, float c, float d) { return _mm_setr_ps(a, b, c, d); }
QILIN_INLINE float first(F4 v) { return _mm_cvtss_f32(v); }
QILIN_INLINE F4 pair(Mem m, uint32_t a) { return _mm_castsi128_ps(swap4(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(m.base + a)))); }
QILIN_INLINE F4 vec(Mem m, uint32_t a, float fourth) { return _mm_movelh_ps(pair(m, a), _mm_unpacklo_ps(_mm_set_ss(float_at(m, a + 8)), _mm_set_ss(fourth))); }
QILIN_INLINE void put_pair(Mem m, uint32_t a, F4 v) { _mm_storel_epi64(reinterpret_cast<__m128i*>(m.base + a), swap4(_mm_castps_si128(v))); }

// Whether every result noted is one the console gives too (fp::ordinary). Twice the bits drops the
// sign; less one makes a zero the largest number there is. An infinity or a NaN goes on into
// whatever it is added or multiplied to, so only the last results of a chain need `last`.
struct Ordinary {
#if defined(QILIN_PS_SSE41)
    __m128i low = _mm_set1_epi32(-1), high = _mm_setzero_si128();
    QILIN_INLINE void mid(F4 r) {
        const __m128i b = _mm_castps_si128(r);
        low = _mm_min_epu32(low, _mm_add_epi32(_mm_add_epi32(b, b), _mm_set1_epi32(-1)));
    }
    QILIN_INLINE void last(F4 r) {
        const __m128i b = _mm_castps_si128(r), u = _mm_add_epi32(b, b);
        low = _mm_min_epu32(low, _mm_add_epi32(u, _mm_set1_epi32(-1)));
        high = _mm_max_epu32(high, u);
    }
    QILIN_INLINE bool all() const {
        const __m128i few = _mm_cmpeq_epi32(_mm_max_epu32(low, _mm_set1_epi32(0x01000001)), low);           // low >= 0x01000001
        const __m128i many = _mm_cmpeq_epi32(_mm_min_epu32(high, _mm_set1_epi32(static_cast<int>(0xFEFFFFFFu))), high);
        return _mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(few, many))) == 15;
    }
    QILIN_INLINE bool first_three() const {  // (lane 3 is no result of the original's)
        const __m128i few = _mm_cmpeq_epi32(_mm_max_epu32(low, _mm_set1_epi32(0x01000001)), low);
        const __m128i many = _mm_cmpeq_epi32(_mm_min_epu32(high, _mm_set1_epi32(static_cast<int>(0xFEFFFFFFu))), high);
        return (_mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(few, many))) & 7) == 7;
    }
#else
    __m128i bad = _mm_setzero_si128();
    QILIN_INLINE void mid(F4 r) { last(r); }
    QILIN_INLINE void last(F4 r) {
        const __m128i b = _mm_castps_si128(r), u = _mm_add_epi32(b, b);
        const __m128i odd = _mm_cmpgt_epi32(_mm_add_epi32(u, _mm_set1_epi32(0x7EFFFFFE)), _mm_set1_epi32(0x7DFFFFFC));
        bad = _mm_or_si128(bad, _mm_andnot_si128(_mm_cmpeq_epi32(u, _mm_setzero_si128()), odd));
    }
    QILIN_INLINE bool all() const { return _mm_movemask_ps(_mm_castsi128_ps(bad)) == 0; }
    QILIN_INLINE bool first_three() const { return (_mm_movemask_ps(_mm_castsi128_ps(bad)) & 7) == 0; }
#endif
};
// FPRs n and n + 1 from a row (ps0, ps1, ps0, ps1), as the Cpu keeps them. No NaN: the host's
// conversion would quiet a signalling one.
QILIN_INLINE void put_two(Cpu& c, unsigned n, F4 v) {
    const F4 s = _mm_shuffle_ps(v, v, 0xD8);
    _mm_storeu_pd(&c.ps0[n], _mm_cvtps_pd(s));
    _mm_storeu_pd(&c.ps1[n], _mm_cvtps_pd(_mm_movehl_ps(s, s)));
}
#else
using F4 = float32x4_t;
QILIN_INLINE F4 add(F4 a, F4 b) { return vaddq_f32(a, b); }
QILIN_INLINE F4 mul(F4 a, F4 b) { return vmulq_f32(a, b); }
QILIN_INLINE F4 fma(F4 a, F4 b, F4 c) { return vfmaq_f32(c, a, b); }  // a * b + c
QILIN_INLINE F4 set4(float a) { return vdupq_n_f32(a); }
QILIN_INLINE F4 row(Mem m, uint32_t a) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(m.base + a))); }
QILIN_INLINE void put_row(Mem m, uint32_t a, F4 v) { vst1q_u8(m.base + a, vrev32q_u8(vreinterpretq_u8_f32(v))); }
template <int N>
QILIN_INLINE F4 lane(F4 v) { return vdupq_laneq_f32(v, N); }
QILIN_INLINE F4 low_high(F4 a, F4 b) { return vcombine_f32(vget_low_f32(a), vget_high_f32(b)); }
QILIN_INLINE F4 high_high(F4 a, F4 b) { return vcombine_f32(vget_high_f32(a), vget_high_f32(b)); }
QILIN_INLINE F4 low_low(F4 a, F4 b) { return vcombine_f32(vget_low_f32(a), vget_low_f32(b)); }
QILIN_INLINE F4 evens(F4 a, F4 b) { return vuzp1q_f32(a, b); }
QILIN_INLINE F4 odds(F4 a, F4 b) { return vuzp2q_f32(a, b); }
QILIN_INLINE F4 make4(float a, float b, float c, float d) { return vcombine_f32(ps::make(a, b), ps::make(c, d)); }
QILIN_INLINE float first(F4 v) { return vgetq_lane_f32(v, 0); }
QILIN_INLINE F4 pair(Mem m, uint32_t a) { return vcombine_f32(vreinterpret_f32_u8(vrev32_u8(vld1_u8(m.base + a))), vdup_n_f32(0.0f)); }
QILIN_INLINE F4 vec(Mem m, uint32_t a, float fourth) {
    // (The third by its own lane load, turned with the others.)
    float third;
    std::memcpy(&third, m.base + a + 8, 4);
    const F4 v = vcombine_f32(vreinterpret_f32_u8(vld1_u8(m.base + a)), vset_lane_f32(third, vdup_n_f32(0.0f), 0));
    return vsetq_lane_f32(fourth, vreinterpretq_f32_u8(vrev32q_u8(vreinterpretq_u8_f32(v))), 3);
}
QILIN_INLINE void put_pair(Mem m, uint32_t a, F4 v) { vst1_u8(m.base + a, vrev32_u8(vreinterpret_u8_f32(vget_low_f32(v)))); }
struct Ordinary {
    uint32x4_t low = vdupq_n_u32(0xFFFFFFFFu), high = vdupq_n_u32(0);
    QILIN_INLINE void mid(F4 r) { low = vminq_u32(low, vsubq_u32(vshlq_n_u32(vreinterpretq_u32_f32(r), 1), vdupq_n_u32(1))); }
    QILIN_INLINE void last(F4 r) {
        const uint32x4_t u = vshlq_n_u32(vreinterpretq_u32_f32(r), 1);
        low = vminq_u32(low, vsubq_u32(u, vdupq_n_u32(1)));
        high = vmaxq_u32(high, u);
    }
    // (`high` is even, twice a float's bits: below 0xFF000000 is its complement being 0x01000001 or more, so
    // one smallest lane answers for both.)
    QILIN_INLINE bool all() const { return vminvq_u32(vminq_u32(low, vmvnq_u32(high))) >= 0x01000001u; }
    QILIN_INLINE bool first_three() const {
        return vminvq_u32(vsetq_lane_u32(0xFFFFFFFFu, vminq_u32(low, vmvnq_u32(high)), 3)) >= 0x01000001u;
    }
};
QILIN_INLINE void put_two(Cpu& c, unsigned n, F4 v) {
    vst1q_f64(&c.ps0[n], vcvt_f64_f32(vget_low_f32(vuzp1q_f32(v, v))));
    vst1q_f64(&c.ps1[n], vcvt_f64_f32(vget_low_f32(vuzp2q_f32(v, v))));
}
#endif
// One FPR of two different halves, or of the same.
QILIN_INLINE void put_one(Cpu& c, unsigned n, float ps0, float ps1) {
    c.ps0[n] = static_cast<double>(ps0);
    c.ps1[n] = static_cast<double>(ps1);
}
QILIN_INLINE void put_one(Cpu& c, unsigned n, F4 v) {  // (lanes 0 and 1)
#if QILIN_PS_IMPL == 1
    const __m128d d = _mm_cvtps_pd(v);
    _mm_storel_pd(&c.ps0[n], d);
    _mm_storeh_pd(&c.ps1[n], d);
#else
    const float64x2_t d = vcvt_f64_f32(vget_low_f32(v));
    vst1q_lane_f64(&c.ps0[n], d, 0);
    vst1q_lane_f64(&c.ps1[n], d, 1);
#endif
}
// An FPR a caller left, as the float the routine takes it for; false where that isn't exactly what it holds.
QILIN_INLINE bool argument(double d, float& f) {
    f = static_cast<float>(d);
    return static_cast<double>(f) == d;  // (false for a NaN)
}
// Whether a write of `size` bytes at `to` leaves alone what the original still has to read at `from`
// when it copies upwards piece by piece.
QILIN_INLINE bool apart(uint32_t to, uint32_t from, uint32_t size) { return to - from - 1u >= size - 1u; }
QILIN_INLINE bool gqr0_floats(const Cpu& c) { return (c.gqr[0] & 0x00070007u) == 0; }

struct Rows {
    F4 r[3];
};
QILIN_INLINE Rows rows(Mem m, uint32_t a) { return {{row(m, a), row(m, a + 16), row(m, a + 32)}}; }
// One row of a * b for 3x4 matrices: `unit` is (_, _, 0, 1), which takes the translation in.
QILIN_INLINE F4 product_row(F4 a, const Rows& b, F4 unit, Ordinary& ok) {
    const F4 p = mul(b.r[0], lane<0>(a));
    const F4 q = fma(b.r[1], lane<1>(a), p);
    const F4 s = fma(b.r[2], lane<2>(a), q);
    const F4 t = low_high(s, fma(unit, lane<3>(a), s));
    ok.mid(p), ok.mid(q), ok.mid(s), ok.last(t);
    return t;
}
// What PSMTXConcat's body leaves in f0 to f13, and in the second halves of the three registers it
// saves only the first of.
QILIN_INLINE void leave_concat(Cpu& c, const Rows& a, const Rows& b, const Rows& r, float unit1) {
    put_two(c, 0, high_high(r.r[2], a.r[0]));
    put_two(c, 2, low_high(r.r[2], a.r[1]));
    put_two(c, 4, a.r[2]);
    put_two(c, 6, b.r[0]), put_two(c, 8, b.r[1]), put_two(c, 10, b.r[2]);
    put_two(c, 12, r.r[0]);
    const F4 rest = odds(r.r[1], r.r[1]);
#if QILIN_PS_IMPL == 1
    _mm_storeu_pd(&c.ps1[14], _mm_cvtps_pd(rest));
#else
    vst1q_f64(&c.ps1[14], vcvt_f64_f32(vget_low_f32(rest)));
#endif
    c.ps1[31] = static_cast<double>(unit1);
}
// The frame PSMTXConcat's prologue writes: r1, and the three registers it saves.
QILIN_INLINE void concat_frame(Cpu& c, Mem m) {
    const uint32_t sp = c.r[1];
    put32(m, sp - 64, sp);
    write64_stack(m, sp - 56, fp::bits(c.ps0[14]));
    write64_stack(m, sp - 48, fp::bits(c.ps0[15]));
    write64_stack(m, sp - 24, fp::bits(c.ps0[31]));
}

// The game's skinning loops. Each vertex has a record of 24 bytes (four weights, four matrix numbers,
// how many of them count) and is moved by its matrices (64 bytes each: the four columns), weighted
// and added up; its normal likewise, by the same matrices. One of the two loops first adds an offset
// to the position.
struct Skin {
    uint32_t matrices, record, position, offset, normal, out_position, out_normal;
    QILIN_INLINE void next() { record += 24, position += 12, offset += 12, normal += 12, out_position += 12, out_normal += 12; }
};
// One vertex, false (and nothing written) where a result isn't ordinary.
template <bool with_offset>
QILIN_INLINE bool skin_vertex(Mem m, const Skin& s, uint32_t count, F4 zero) {
    Ordinary ok;
    F4 p = vec(m, s.position, 0.0f), n = vec(m, s.normal, 0.0f);
    if constexpr (with_offset) p = add(p, vec(m, s.offset, 0.0f)), ok.mid(p);
    const F4 px = lane<0>(p), py = lane<1>(p), pz = lane<2>(p), nx = lane<0>(n), ny = lane<1>(n), nz = lane<2>(n);
    F4 sum_p = zero, sum_n = zero;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = s.matrices + (uint32_t{m.base[s.record + 16 + i]} << 6);
        const F4 weight = set4(float_at(m, s.record + 4 * i));
        const F4 x = row(m, at), y = row(m, at + 16), z = row(m, at + 32), moved = row(m, at + 48);
        const F4 p0 = mul(x, px), p1 = fma(y, py, p0), p2 = fma(z, pz, p1), p3 = add(moved, p2);
        const F4 n0 = mul(x, nx), n1 = fma(y, ny, n0), n2 = fma(z, nz, n1);
        sum_p = fma(p3, weight, sum_p), sum_n = fma(n2, weight, sum_n);
        ok.mid(p0), ok.mid(p1), ok.mid(p2), ok.mid(p3), ok.mid(n0), ok.mid(n1), ok.mid(n2), ok.mid(sum_p), ok.mid(sum_n);
    }
    ok.last(sum_p), ok.last(sum_n);
    if (!ok.first_three()) [[unlikely]] return false;
    put_pair(m, s.out_position, sum_p), put_word(m, s.out_position + 8, first(high_high(sum_p, sum_p)));
    put_pair(m, s.out_normal, sum_n), put_word(m, s.out_normal + 8, first(high_high(sum_n, sum_n)));
    return true;
}
// One vertex an instruction at a time, as the lifted original, whatever its numbers; f[] is what f0 to f12 hold.
template <bool with_offset>
QILIN_OUTLINE void skin_vertex_exact(Mem m, const Skin& s, uint32_t count, uint32_t zero, ps::V (&f)[13]) {
    for (const uint32_t out : {s.out_position, s.out_normal})
        for (uint32_t k = 0; k < 12; k += 4) write32(m, out + k, zero);
    const auto load = [&](uint32_t at, unsigned x) { psq_load_v(m, at, 0, 0, false, f[x]), psq_load_v(m, at + 8, 0, 0, true, f[x + 1]); };
    const auto turned = [&] {
        for (const unsigned half : {0u, 1u}) {
            ps::V r = ps::mul(f[2 + half], ps::dup_lo(f[0]));
            r = ps::madd(f[4 + half], ps::dup_hi(f[0]), r, false);
            f[10 + half] = ps::madd(f[6 + half], ps::dup_lo(f[1]), r, false);
        }
    };
    const auto weighted = [&](uint32_t out) {
        load(out, 0);
        for (const unsigned half : {0u, 1u}) f[10 + half] = ps::madd(f[10 + half], ps::dup_lo(f[12]), f[half], false);
        psq_store_v(m, out, 0, 0, false, f[10]), psq_store_v(m, out + 8, 0, 0, true, f[11]);
    };
    for (uint32_t i = 0; i < count; ++i) {
        f[12] = ps::splat(fp::ffrom(read32(m, s.record + 4 * i)));
        const uint32_t at = s.matrices + (read8(m, s.record + 16 + i) << 6);
        load(s.position, 0);
        if constexpr (with_offset) load(s.offset, 10), f[0] = ps::add(f[0], f[10]), f[1] = ps::add(f[1], f[11]);
        for (unsigned k = 0; k < 8; ++k) psq_load_v(m, at + 8 * k, 0, 0, false, f[2 + k]);
        turned();
        f[10] = ps::add(f[8], f[10]), f[11] = ps::add(f[9], f[11]);
        weighted(s.out_position);
        load(s.normal, 0);
        turned();
        weighted(s.out_normal);
    }
}
// The whole loop over `vertices`. The last vertex with a matrix is done an instruction at a time,
// which leaves f0 to f12 as the original does. Returns that vertex's last matrix, or 0 (none had one).
template <bool with_offset>
QILIN_OUTLINE uint32_t skin(Cpu& c, Skin s, uint32_t vertices, uint32_t zero) {
    const Mem m{c.mem, c};
    const F4 zeros = set4(fp::ffrom(zero));
    const auto count_of = [&](uint32_t v) { return uint32_t{m.base[s.record + 24 * v + 20]}; };
    uint32_t end = vertices, last = 0;
    while (end && !count_of(end - 1)) --end;
    ps::V f[13];
    for (uint32_t v = 0; v < vertices; ++v, s.next()) {
        const uint32_t count = count_of(0);
        if (v + 1 != end && count <= 4 && skin_vertex<with_offset>(m, s, count, zeros)) [[likely]] continue;
        skin_vertex_exact<with_offset>(m, s, count, zero, f);
        if (v + 1 != end) continue;
        last = s.matrices + (read8(m, s.record + 15 + count) << 6);
        for (unsigned k = 0; k < 13; ++k) c.ps0[k] = fp::to_d(ps::lo(f[k])), c.ps1[k] = fp::to_d(ps::hi(f[k]));
    }
    return last;
}
// Whether the loop can run here: every array plain memory, the results apart from what is read, and one from the other.
QILIN_INLINE bool skin_here(const Cpu& c, const Skin& s, bool with_offset, uint32_t frame) {
    const int32_t vertices = static_cast<int32_t>(c.r[3]);
    if (vertices <= 0 || vertices > 0x10000 || !gqr0_floats(c) || !fused_here()) return false;
    const uint32_t each = 12 * static_cast<uint32_t>(vertices);
    struct Range {
        uint32_t at, size;
    };
    const Range read[] = {{s.matrices, 0x4000}, {s.record, 2 * each}, {s.position, each}, {s.normal, each}, {with_offset ? s.offset : s.normal, each}, {frame, 16}};
    const Range written[] = {{s.out_position, each}, {s.out_normal, each}};
    const auto meet = [](const Range& a, const Range& b) { return a.at - b.at < b.size || b.at - a.at < a.size; };
    if (meet(written[0], written[1])) return false;
    for (const Range& r : read)
        if (is_slow(r.at) || is_slow_n(r.at, r.size) || meet(r, written[0]) || meet(r, written[1])) return false;
    return !is_slow(written[0].at) && !is_slow_n(written[0].at, each) && !is_slow(written[1].at) && !is_slow_n(written[1].at, each);
}

}  // namespace native

// Punch-Out!!'s skinning loop: r3 vertices, r4 matrices, r5 records, r6 positions, r7 their results,
// r9 normals, r10 their results.
QILIN_INLINE bool try_native_skin(Cpu& c) {
    using namespace native;
    const uint32_t sp = c.r[1], vertices = c.r[3], zero_at = c.r[2] - 24936u;
    const Skin s{c.r[4], c.r[5], c.r[6], 0, c.r[9], c.r[7], c.r[10]};
    if (is_slow(zero_at) || !skin_here(c, s, false, sp - 16)) return false;
    const Mem m{c.mem, c};
    write32_stack(m, sp - 16, sp), write32_stack(m, sp - 4, c.r[31]);
    const uint32_t zero = read32(m, zero_at), matrix = skin<false>(c, s, vertices, zero);
    c.ps0[13] = c.ps1[13] = fp::to_d(fp::ffrom(zero));
    const uint32_t record = c.r[5] + 24 * (vertices - 1), count = m.base[record + 20];
    if (matrix) c.r[8] = matrix;
    c.r[0] = count ? matrix - c.r[4] : 0u;
    c.r[11] = record + 4 * count, c.r[12] = vertices;
    c.r[5] += 24 * vertices;
    for (const unsigned r : {6u, 7u, 9u, 10u}) c.r[r] += 12 * vertices;
    c.ctr = 0;
    c.cr = (c.cr & 0x0FFFFFFFu) | (2u | c.xer_so) << 28;
    return true;
}
// The one that adds an offset (r8) to each position.
QILIN_INLINE bool try_native_skin_offset(Cpu& c) {
    using namespace native;
    const uint32_t sp = c.r[1], vertices = c.r[3], zero_at = c.r[2] - 24936u;
    const Skin s{c.r[4], c.r[5], c.r[6], c.r[8], c.r[9], c.r[7], c.r[10]};
    if (is_slow(zero_at) || !skin_here(c, s, true, sp - 16)) return false;
    const Mem m{c.mem, c};
    write32_stack(m, sp - 16, sp), write32_stack(m, sp - 4, c.r[31]), write32_stack(m, sp - 8, c.r[30]);
    const uint32_t zero = read32(m, zero_at), matrix = skin<true>(c, s, vertices, zero);
    c.ps0[13] = c.ps1[13] = fp::to_d(fp::ffrom(zero));
    const uint32_t record = c.r[5] + 24 * (vertices - 1), count = m.base[record + 20];
    if (matrix) c.r[11] = matrix;
    c.r[0] = count ? matrix - c.r[4] : 0u;
    c.r[12] = record + 4 * count;
    c.r[5] += 24 * vertices;
    for (const unsigned r : {6u, 7u, 8u, 9u, 10u}) c.r[r] += 12 * vertices;
    c.ctr = 0;
    c.cr = (c.cr & 0x0FFFFFFFu) | (2u | c.xer_so) << 28;
    return true;
}

// PSMTXCopy(src, dst)
QILIN_INLINE bool try_native_mtx_copy(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 48) || !apart(dst, src, 48)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, src);
    Ordinary ok;
    ok.last(a.r[0]), ok.last(a.r[1]), ok.last(a.r[2]);
    if (!ok.all()) [[unlikely]] return false;
    std::memmove(m.base + dst, m.base + src, 48);
    put_two(c, 0, a.r[0]), put_two(c, 2, a.r[1]), put_two(c, 4, a.r[2]);
    return true;
}

// PSMTXConcat(a, b, ab); `unit_at` is where this build has the routine's (0, 1).
template <uint32_t unit_at>
QILIN_INLINE bool try_native_mtx_concat(Cpu& c) {
    using namespace native;
    const uint32_t pa = c.r[3], pb = c.r[4], pr = c.r[5];
    if (!gqr0_floats(c) || is_slow_n(pa, 48) || is_slow_n(pb, 48) || is_slow_n(pr, 48) || !fused_here()) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, pa), b = rows(m, pb);
    const F4 unit = row(m, unit_at - 8);
    Ordinary ok;
    const Rows r{{product_row(a.r[0], b, unit, ok), product_row(a.r[1], b, unit, ok), product_row(a.r[2], b, unit, ok)}};
    if (!ok.all()) [[unlikely]] return false;
    concat_frame(c, m);
    put_row(m, pr, r.r[0]), put_row(m, pr + 16, r.r[1]), put_row(m, pr + 32, r.r[2]);
    leave_concat(c, a, b, r, float_at(m, unit_at + 4));
    c.r[6] = unit_at;
    return true;
}

// PSMTXScaleApply(src, dst, x, y, z): a scale in front of a matrix.
QILIN_INLINE bool try_native_mtx_scale_apply(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    float x, y, z;
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 48) || !apart(dst, src, 48)) return false;
    if (!argument(c.ps0[1], x) || !argument(c.ps0[2], y) || !argument(c.ps0[3], z)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, src);
    const Rows r{{mul(a.r[0], set4(x)), mul(a.r[1], set4(y)), mul(a.r[2], set4(z))}};
    Ordinary ok;
    ok.last(r.r[0]), ok.last(r.r[1]), ok.last(r.r[2]), ok.last(make4(x, y, z, 0.0f));
    if (!ok.all()) [[unlikely]] return false;
    put_row(m, dst, r.r[0]), put_row(m, dst + 16, r.r[1]), put_row(m, dst + 32, r.r[2]);
    put_one(c, 1, x, x), put_one(c, 3, z, z);
    put_two(c, 4, r.r[0]), put_two(c, 6, r.r[1]);
    put_one(c, 8, r.r[2]), put_one(c, 2, high_high(r.r[2], r.r[2]));
    return true;
}

// PSMTXTransApply(src, dst, x, y, z): a translation in front of a matrix.
QILIN_INLINE bool try_native_mtx_trans_apply(Cpu& c) {
    using namespace native;
    const uint32_t src = c.r[3], dst = c.r[4];
    float x, y, z;
    if (!gqr0_floats(c) || is_slow_n(src, 48) || is_slow_n(dst, 48) || !apart(dst, src, 48)) return false;
    if (!argument(c.ps0[1], x) || !argument(c.ps0[2], y) || !argument(c.ps0[3], z)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, src);
    const F4 by = make4(x, y, z, 0.0f);
    const F4 moved = add(make4(float_at(m, src + 12), float_at(m, src + 28), float_at(m, src + 44), 0.0f), by);
    Ordinary ok;
    ok.last(a.r[0]), ok.last(a.r[1]), ok.last(a.r[2]), ok.last(moved), ok.last(by);
    if (!ok.all()) [[unlikely]] return false;
    std::memmove(m.base + dst, m.base + src, 48);
    const float mx = first(moved), my = first(lane<1>(moved)), mz = first(lane<2>(moved));
    put_word(m, dst + 12, mx), put_word(m, dst + 28, my), put_word(m, dst + 44, mz);
    put_one(c, 1, x, x), put_one(c, 2, y, y), put_one(c, 3, z, z);
    put_two(c, 4, a.r[0]), put_two(c, 6, a.r[1]);
    put_one(c, 9, a.r[2]), put_one(c, 8, high_high(a.r[2], a.r[2]));
    c.ps1[5] = static_cast<double>(mx), c.ps1[7] = static_cast<double>(my), c.ps1[8] = static_cast<double>(mz);
    return true;
}

// PSMTXMultVec(m, src, dst)
QILIN_INLINE bool try_native_mtx_mult_vec(Cpu& c) {
    using namespace native;
    const uint32_t pm = c.r[3], src = c.r[4], dst = c.r[5];
    if (!gqr0_floats(c) || is_slow_n(pm, 48) || is_slow_n(src, 12) || is_slow_n(dst, 12) || !fused_here()) return false;
    if (dst - pm - 29u < 19u) return false;  // (the first result is stored before the last row is read)
    // f6 and f12 keep a half the caller left, through a rounding to single that changes no single.
    float kept6, kept12;
    if (!argument(c.ps1[6], kept6) || !argument(c.ps1[12], kept12)) return false;
    const Mem m{c.mem, c};
    const Rows a = rows(m, pm);
    const F4 v = vec(m, src, 1.0f), xy = low_low(v, v), z1 = high_high(v, v);
    Ordinary ok;
    const F4 p0 = mul(low_low(a.r[0], a.r[1]), xy), q0 = fma(high_high(a.r[0], a.r[1]), z1, p0);
    const F4 p1 = mul(a.r[2], xy), q1 = fma(high_high(a.r[2], a.r[2]), z1, p1);
    const F4 even = evens(q0, q1), odd = odds(q0, q1), r = add(even, odd);  // (lanes 2 and 3: the third row's)
    ok.mid(p0), ok.last(q0), ok.last(low_low(p1, q1)), ok.last(r), ok.last(make4(kept6, kept12, 0.0f, 0.0f));
    if (!ok.all()) [[unlikely]] return false;
    put_pair(m, dst, r);
    const float last = first(high_high(r, r)), middle = first(lane<1>(r));
    put_word(m, dst + 8, last);
    put_two(c, 0, v), put_two(c, 2, a.r[2]), put_two(c, 4, low_low(p1, q1));
    c.ps0[6] = static_cast<double>(last), c.ps0[12] = static_cast<double>(middle);
    put_two(c, 8, a.r[1]), put_two(c, 10, high_high(p0, q0));
    return true;
}

#else  // (no vectors, or no fused multiply-add: the lifted code asks all the same, and hears no)
QILIN_INLINE bool try_native_mtx_copy(Cpu&) { return false; }
template <uint32_t unit_at>
QILIN_INLINE bool try_native_mtx_concat(Cpu&) { return false; }
QILIN_INLINE bool try_native_mtx_scale_apply(Cpu&) { return false; }
QILIN_INLINE bool try_native_mtx_trans_apply(Cpu&) { return false; }
QILIN_INLINE bool try_native_mtx_mult_vec(Cpu&) { return false; }
QILIN_INLINE bool try_native_skin(Cpu&) { return false; }
QILIN_INLINE bool try_native_skin_offset(Cpu&) { return false; }
#endif

}  // namespace qilin::rt
