#include "dsp/fft_backend.hpp"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace tonemap::dsp::detail {

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr float kMinLinearAmpLocal = 1e-8f;
constexpr float kMinPowerLocal = kMinLinearAmpLocal * kMinLinearAmpLocal;  // 1e-16f (-160 dBFS)

/// Aligned float buffer for immutable precomputed twiddle tables.
struct AlignedFloatVec {
    float* data = nullptr;
    size_t count = 0;

    AlignedFloatVec() = default;
    explicit AlignedFloatVec(size_t n) : count(n) {
        if (n > 0u) {
            data = static_cast<float*>(fft_aligned_alloc(n * sizeof(float)));
        }
    }
    AlignedFloatVec(const AlignedFloatVec&) = delete;
    AlignedFloatVec& operator=(const AlignedFloatVec&) = delete;
    AlignedFloatVec(AlignedFloatVec&& other) noexcept : data(other.data), count(other.count) {
        other.data = nullptr;
        other.count = 0;
    }
    AlignedFloatVec& operator=(AlignedFloatVec&& other) noexcept {
        if (this != &other) {
            fft_aligned_free(data);
            data = other.data;
            count = other.count;
            other.data = nullptr;
            other.count = 0;
        }
        return *this;
    }
    ~AlignedFloatVec() { fft_aligned_free(data); }
};

/// Complex multiply: (ar + i*ai) * (wr + i*wi) using AVX2+FMA.
inline void cmul_avx2(__m256 ar, __m256 ai, __m256 wr, __m256 wi, __m256& out_r, __m256& out_i) noexcept {
    out_r = _mm256_fmsub_ps(ar, wr, _mm256_mul_ps(ai, wi));
    out_i = _mm256_fmadd_ps(ar, wi, _mm256_mul_ps(ai, wr));
}

/// Transpose 4 rows (y0..y3, each 8 floats) into 4 contiguous 8-float output vectors.
inline void transpose_4x8_store(__m256 y0, __m256 y1, __m256 y2, __m256 y3, float* dst) noexcept {
    const __m256 t0 = _mm256_unpacklo_ps(y0, y1);
    const __m256 t1 = _mm256_unpackhi_ps(y0, y1);
    const __m256 t2 = _mm256_unpacklo_ps(y2, y3);
    const __m256 t3 = _mm256_unpackhi_ps(y2, y3);

    const __m256 u0 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 u1 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
    const __m256 u2 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 u3 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));

    _mm256_store_ps(dst + 0, _mm256_permute2f128_ps(u0, u1, 0x20));
    _mm256_store_ps(dst + 8, _mm256_permute2f128_ps(u2, u3, 0x20));
    _mm256_store_ps(dst + 16, _mm256_permute2f128_ps(u0, u1, 0x31));
    _mm256_store_ps(dst + 24, _mm256_permute2f128_ps(u2, u3, 0x31));
}

/// In-register 8x8 AVX2 transpose, storing 8 contiguous 8-float columns to dst_base + j * dst_stride.
inline void transpose_8x8_store(
    __m256 r0, __m256 r1, __m256 r2, __m256 r3,
    __m256 r4, __m256 r5, __m256 r6, __m256 r7,
    float* dst_base, uint32_t dst_stride) noexcept {
    const __m256 t0 = _mm256_unpacklo_ps(r0, r1);
    const __m256 t1 = _mm256_unpackhi_ps(r0, r1);
    const __m256 t2 = _mm256_unpacklo_ps(r2, r3);
    const __m256 t3 = _mm256_unpackhi_ps(r2, r3);
    const __m256 t4 = _mm256_unpacklo_ps(r4, r5);
    const __m256 t5 = _mm256_unpackhi_ps(r4, r5);
    const __m256 t6 = _mm256_unpacklo_ps(r6, r7);
    const __m256 t7 = _mm256_unpackhi_ps(r6, r7);

    const __m256 s0 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 s1 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
    const __m256 s2 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 s3 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
    const __m256 s4 = _mm256_shuffle_ps(t4, t6, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 s5 = _mm256_shuffle_ps(t4, t6, _MM_SHUFFLE(3, 2, 3, 2));
    const __m256 s6 = _mm256_shuffle_ps(t5, t7, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 s7 = _mm256_shuffle_ps(t5, t7, _MM_SHUFFLE(3, 2, 3, 2));

    _mm256_store_ps(dst_base + 0u * dst_stride, _mm256_permute2f128_ps(s0, s4, 0x20));
    _mm256_store_ps(dst_base + 1u * dst_stride, _mm256_permute2f128_ps(s1, s5, 0x20));
    _mm256_store_ps(dst_base + 2u * dst_stride, _mm256_permute2f128_ps(s2, s6, 0x20));
    _mm256_store_ps(dst_base + 3u * dst_stride, _mm256_permute2f128_ps(s3, s7, 0x20));
    _mm256_store_ps(dst_base + 4u * dst_stride, _mm256_permute2f128_ps(s0, s4, 0x31));
    _mm256_store_ps(dst_base + 5u * dst_stride, _mm256_permute2f128_ps(s1, s5, 0x31));
    _mm256_store_ps(dst_base + 6u * dst_stride, _mm256_permute2f128_ps(s2, s6, 0x31));
    _mm256_store_ps(dst_base + 7u * dst_stride, _mm256_permute2f128_ps(s3, s7, 0x31));
}

/// Store 8 split-complex pairs (re, im) as interleaved float[16] at dst.
inline void store_interleaved_8(__m256 re, __m256 im, float* dst) noexcept {
    const __m256 lo = _mm256_unpacklo_ps(re, im);
    const __m256 hi = _mm256_unpackhi_ps(re, im);
    _mm256_storeu_ps(dst + 0, _mm256_permute2f128_ps(lo, hi, 0x20));
    _mm256_storeu_ps(dst + 8, _mm256_permute2f128_ps(lo, hi, 0x31));
}

/// Precomputed Radix-4 twiddles storing ONLY W1 (wr1, wi1); W2 = W1^2 and W3 = W2*W1 are
/// derived in YMM registers via FMA to cut twiddle cache bandwidth by 3x.
struct Radix4StageTwiddles {
    uint32_t s = 0;
    AlignedFloatVec wr1;
    AlignedFloatVec wi1;
};

/// Reusable L1-resident Complex Stockham Radix-4/2 AVX2+FMA kernel for any power-of-2 size M >= 32.
/// Operates on split-complex arrays (src_re/src_im) and ping-pongs with (tmp_re/tmp_im),
/// returning pointers to the final result pair (out_re, out_im).
class StockhamComplexKernel {
public:
    void init(uint32_t m) {
        m_ = m;
        r4_stages_.clear();
        has_final_r2_ = false;

        // Stage 1 (s = 4, 4s = 16) W1 twiddles duplicated across low/high 128-bit lanes
        // (W2 = W1^2 and W3 = W2*W1 are derived in YMM registers via FMA in every stage)
        for (uint32_t j = 0; j < 4u; ++j) {
            const double base = -kTwoPi * static_cast<double>(j) / 16.0;
            for (uint32_t dup = 0; dup < 2u; ++dup) {
                const uint32_t idx = dup * 4u + j;
                s4_wr1_[idx] = static_cast<float>(std::cos(base));
                s4_wi1_[idx] = static_cast<float>(std::sin(base));
            }
        }

        // Radix-4 stages s = 16, 64, ... while 4*s <= M (W1 only!)
        uint32_t s = 16u;
        while (4u * s <= m_) {
            Radix4StageTwiddles st;
            st.s = s;
            st.wr1 = AlignedFloatVec(s);
            st.wi1 = AlignedFloatVec(s);
            const double scale = -kTwoPi / static_cast<double>(4u * s);
            for (uint32_t j = 0; j < s; ++j) {
                const double a = scale * static_cast<double>(j);
                st.wr1.data[j] = static_cast<float>(std::cos(a));
                st.wi1.data[j] = static_cast<float>(std::sin(a));
            }
            r4_stages_.push_back(std::move(st));
            s <<= 2u;
        }

        // Optional final Radix-2 stage when s == M / 2 (odd log2(M))
        if (s < m_) {
            has_final_r2_ = true;
            const uint32_t half_m = m_ >> 1u;
            r2_wr_ = AlignedFloatVec(half_m);
            r2_wi_ = AlignedFloatVec(half_m);
            const double scale = -kPi / static_cast<double>(half_m);
            for (uint32_t j = 0; j < half_m; ++j) {
                const double a = scale * static_cast<double>(j);
                r2_wr_.data[j] = static_cast<float>(std::cos(a));
                r2_wi_.data[j] = static_cast<float>(std::sin(a));
            }
        }
    }

    [[nodiscard]] bool has_odd_stage_count() const noexcept {
        const size_t total = 2u + r4_stages_.size() + (has_final_r2_ ? 1u : 0u);
        return (total & 1u) != 0u;
    }

    void execute(
        const float* __restrict init_re,
        const float* __restrict init_im,
        float* __restrict a_re,
        float* __restrict a_im,
        float* __restrict b_re,
        float* __restrict b_im,
        float*& out_re,
        float*& out_im) const noexcept {
        const uint32_t M = m_;
        float* __restrict src_re = a_re;
        float* __restrict src_im = a_im;
        float* __restrict dst_re = b_re;
        float* __restrict dst_im = b_im;

        // Stage 0 (s = 1, q_cnt = M / 4 >= 8, ZERO twiddles; reads init_re/im -> writes dst_re/im)
        {
            const uint32_t q_cnt = M >> 2u;
            const uint32_t q2 = q_cnt << 1u;
            const uint32_t q3 = q2 + q_cnt;
            for (uint32_t q = 0; q < q_cnt; q += 8u) {
                const __m256 r0 = _mm256_load_ps(init_re + q);
                const __m256 r1 = _mm256_load_ps(init_re + q + q_cnt);
                const __m256 r2 = _mm256_load_ps(init_re + q + q2);
                const __m256 r3 = _mm256_load_ps(init_re + q + q3);

                const __m256 i0 = _mm256_load_ps(init_im + q);
                const __m256 i1 = _mm256_load_ps(init_im + q + q_cnt);
                const __m256 i2 = _mm256_load_ps(init_im + q + q2);
                const __m256 i3 = _mm256_load_ps(init_im + q + q3);

                const __m256 s0r = _mm256_add_ps(r0, r2);
                const __m256 d0r = _mm256_sub_ps(r0, r2);
                const __m256 s1r = _mm256_add_ps(r1, r3);
                const __m256 d1r = _mm256_sub_ps(r1, r3);

                const __m256 s0i = _mm256_add_ps(i0, i2);
                const __m256 d0i = _mm256_sub_ps(i0, i2);
                const __m256 s1i = _mm256_add_ps(i1, i3);
                const __m256 d1i = _mm256_sub_ps(i1, i3);

                transpose_4x8_store(
                    _mm256_add_ps(s0r, s1r),
                    _mm256_add_ps(d0r, d1i),
                    _mm256_sub_ps(s0r, s1r),
                    _mm256_sub_ps(d0r, d1i),
                    dst_re + 4u * q);
                transpose_4x8_store(
                    _mm256_add_ps(s0i, s1i),
                    _mm256_sub_ps(d0i, d1r),
                    _mm256_sub_ps(s0i, s1i),
                    _mm256_add_ps(d0i, d1r),
                    dst_im + 4u * q);
            }
            std::swap(src_re, dst_re);
            std::swap(src_im, dst_im);
        }

        // Stage 1 (s = 4, q_cnt = M / 16 >= 2, pairs q & q+1 in 1 YMM)
        {
            const uint32_t q_cnt = M >> 4u;
            const uint32_t stride = q_cnt << 2u;  // M / 4
            const uint32_t stride2 = stride << 1u;
            const uint32_t stride3 = stride2 + stride;

            const __m256 w1r = _mm256_loadu_ps(s4_wr1_);
            const __m256 w1i = _mm256_loadu_ps(s4_wi1_);
            const __m256 w2r = _mm256_fmsub_ps(w1r, w1r, _mm256_mul_ps(w1i, w1i));
            const __m256 w2i = _mm256_mul_ps(_mm256_add_ps(w1r, w1r), w1i);
            __m256 w3r, w3i;
            cmul_avx2(w2r, w2i, w1r, w1i, w3r, w3i);

            for (uint32_t q = 0; q < q_cnt; q += 2u) {
                const uint32_t base = q << 2u;
                const __m256 a0r = _mm256_load_ps(src_re + base);
                const __m256 a0i = _mm256_load_ps(src_im + base);
                const __m256 a1r = _mm256_load_ps(src_re + base + stride);
                const __m256 a1i = _mm256_load_ps(src_im + base + stride);
                const __m256 a2r = _mm256_load_ps(src_re + base + stride2);
                const __m256 a2i = _mm256_load_ps(src_im + base + stride2);
                const __m256 a3r = _mm256_load_ps(src_re + base + stride3);
                const __m256 a3i = _mm256_load_ps(src_im + base + stride3);

                __m256 t1r, t1i, t2r, t2i, t3r, t3i;
                cmul_avx2(a1r, a1i, w1r, w1i, t1r, t1i);
                cmul_avx2(a2r, a2i, w2r, w2i, t2r, t2i);
                cmul_avx2(a3r, a3i, w3r, w3i, t3r, t3i);

                const __m256 s0r = _mm256_add_ps(a0r, t2r);
                const __m256 d0r = _mm256_sub_ps(a0r, t2r);
                const __m256 s1r = _mm256_add_ps(t1r, t3r);
                const __m256 d1r = _mm256_sub_ps(t1r, t3r);

                const __m256 s0i = _mm256_add_ps(a0i, t2i);
                const __m256 d0i = _mm256_sub_ps(a0i, t2i);
                const __m256 s1i = _mm256_add_ps(t1i, t3i);
                const __m256 d1i = _mm256_sub_ps(t1i, t3i);

                const __m256 y0r = _mm256_add_ps(s0r, s1r);
                const __m256 y1r = _mm256_add_ps(d0r, d1i);
                const __m256 y2r = _mm256_sub_ps(s0r, s1r);
                const __m256 y3r = _mm256_sub_ps(d0r, d1i);

                const __m256 y0i = _mm256_add_ps(s0i, s1i);
                const __m256 y1i = _mm256_sub_ps(d0i, d1r);
                const __m256 y2i = _mm256_sub_ps(s0i, s1i);
                const __m256 y3i = _mm256_add_ps(d0i, d1r);

                const uint32_t out_off = q << 4u;
                _mm256_store_ps(dst_re + out_off + 0u, _mm256_permute2f128_ps(y0r, y1r, 0x20));
                _mm256_store_ps(dst_re + out_off + 8u, _mm256_permute2f128_ps(y2r, y3r, 0x20));
                _mm256_store_ps(dst_re + out_off + 16u, _mm256_permute2f128_ps(y0r, y1r, 0x31));
                _mm256_store_ps(dst_re + out_off + 24u, _mm256_permute2f128_ps(y2r, y3r, 0x31));

                _mm256_store_ps(dst_im + out_off + 0u, _mm256_permute2f128_ps(y0i, y1i, 0x20));
                _mm256_store_ps(dst_im + out_off + 8u, _mm256_permute2f128_ps(y2i, y3i, 0x20));
                _mm256_store_ps(dst_im + out_off + 16u, _mm256_permute2f128_ps(y0i, y1i, 0x31));
                _mm256_store_ps(dst_im + out_off + 24u, _mm256_permute2f128_ps(y2i, y3i, 0x31));
            }
            std::swap(src_re, dst_re);
            std::swap(src_im, dst_im);
        }

        // Radix-4 stages s = 16, 64, ... with on-the-fly W2 = W1^2, W3 = W2*W1
        for (const auto& st : r4_stages_) {
            const uint32_t s = st.s;
            const uint32_t q_cnt = M / (4u * s);
            const uint32_t qs = q_cnt * s;  // M / 4
            const uint32_t qs2 = qs << 1u;
            const uint32_t qs3 = qs2 + qs;
            const uint32_t s2 = s << 1u;
            const uint32_t s3 = s2 + s;
            const uint32_t s4 = s << 2u;

            const float* __restrict wr1_p = st.wr1.data;
            const float* __restrict wi1_p = st.wi1.data;

            for (uint32_t q = 0; q < q_cnt; ++q) {
                const uint32_t in_q = q * s;
                const uint32_t out_q = q * s4;
                const float* __restrict sr0 = src_re + in_q;
                const float* __restrict si0 = src_im + in_q;
                const float* __restrict sr1 = sr0 + qs;
                const float* __restrict si1 = si0 + qs;
                const float* __restrict sr2 = sr0 + qs2;
                const float* __restrict si2 = si0 + qs2;
                const float* __restrict sr3 = sr0 + qs3;
                const float* __restrict si3 = si0 + qs3;

                float* __restrict dr0 = dst_re + out_q;
                float* __restrict di0 = dst_im + out_q;
                float* __restrict dr1 = dr0 + s;
                float* __restrict di1 = di0 + s;
                float* __restrict dr2 = dr0 + s2;
                float* __restrict di2 = di0 + s2;
                float* __restrict dr3 = dr0 + s3;
                float* __restrict di3 = di0 + s3;

                for (uint32_t j = 0; j < s; j += 8u) {
                    // Tight live ranges: consume W1 -> derive W2 -> consume W2 -> derive W3 -> consume W3
                    // before loading a0 so peak YMM register pressure stays <= 11 (zero stack spills!).
                    const __m256 w1r = _mm256_load_ps(wr1_p + j);
                    const __m256 w1i = _mm256_load_ps(wi1_p + j);
                    __m256 t1r, t1i, t2r, t2i, t3r, t3i;
                    cmul_avx2(_mm256_load_ps(sr1 + j), _mm256_load_ps(si1 + j), w1r, w1i, t1r, t1i);

                    const __m256 w2r = _mm256_fmsub_ps(w1r, w1r, _mm256_mul_ps(w1i, w1i));
                    const __m256 w2i = _mm256_mul_ps(_mm256_add_ps(w1r, w1r), w1i);
                    cmul_avx2(_mm256_load_ps(sr2 + j), _mm256_load_ps(si2 + j), w2r, w2i, t2r, t2i);

                    __m256 w3r, w3i;
                    cmul_avx2(w2r, w2i, w1r, w1i, w3r, w3i);
                    cmul_avx2(_mm256_load_ps(sr3 + j), _mm256_load_ps(si3 + j), w3r, w3i, t3r, t3i);

                    const __m256 a0r = _mm256_load_ps(sr0 + j);
                    const __m256 a0i = _mm256_load_ps(si0 + j);

                    const __m256 s0r = _mm256_add_ps(a0r, t2r);
                    const __m256 d0r = _mm256_sub_ps(a0r, t2r);
                    const __m256 s1r = _mm256_add_ps(t1r, t3r);
                    const __m256 d1r = _mm256_sub_ps(t1r, t3r);

                    const __m256 s0i = _mm256_add_ps(a0i, t2i);
                    const __m256 d0i = _mm256_sub_ps(a0i, t2i);
                    const __m256 s1i = _mm256_add_ps(t1i, t3i);
                    const __m256 d1i = _mm256_sub_ps(t1i, t3i);

                    _mm256_store_ps(dr0 + j, _mm256_add_ps(s0r, s1r));
                    _mm256_store_ps(di0 + j, _mm256_add_ps(s0i, s1i));
                    _mm256_store_ps(dr1 + j, _mm256_add_ps(d0r, d1i));
                    _mm256_store_ps(di1 + j, _mm256_sub_ps(d0i, d1r));
                    _mm256_store_ps(dr2 + j, _mm256_sub_ps(s0r, s1r));
                    _mm256_store_ps(di2 + j, _mm256_sub_ps(s0i, s1i));
                    _mm256_store_ps(dr3 + j, _mm256_sub_ps(d0r, d1i));
                    _mm256_store_ps(di3 + j, _mm256_add_ps(d0i, d1r));
                }
            }
            std::swap(src_re, dst_re);
            std::swap(src_im, dst_im);
        }

        // Optional final Radix-2 stage (s = M / 2 >= 16)
        if (has_final_r2_) {
            const uint32_t s = M >> 1u;
            const float* wr_p = r2_wr_.data;
            const float* wi_p = r2_wi_.data;
            for (uint32_t j = 0; j < s; j += 8u) {
                const __m256 a0r = _mm256_load_ps(src_re + j);
                const __m256 a0i = _mm256_load_ps(src_im + j);
                __m256 t1r, t1i;
                cmul_avx2(
                    _mm256_load_ps(src_re + s + j),
                    _mm256_load_ps(src_im + s + j),
                    _mm256_load_ps(wr_p + j),
                    _mm256_load_ps(wi_p + j),
                    t1r,
                    t1i);
                _mm256_store_ps(dst_re + j, _mm256_add_ps(a0r, t1r));
                _mm256_store_ps(dst_im + j, _mm256_add_ps(a0i, t1i));
                _mm256_store_ps(dst_re + s + j, _mm256_sub_ps(a0r, t1r));
                _mm256_store_ps(dst_im + s + j, _mm256_sub_ps(a0i, t1i));
            }
            std::swap(src_re, dst_re);
            std::swap(src_im, dst_im);
        }

        out_re = src_re;
        out_im = src_im;
    }

private:
    uint32_t m_ = 0;
    float s4_wr1_[8]{};
    float s4_wi1_[8]{};
    std::vector<Radix4StageTwiddles> r4_stages_;
    bool has_final_r2_ = false;
    AlignedFloatVec r2_wr_;
    AlignedFloatVec r2_wi_;
};

/// L1-resident Vertical 8-Column-Parallel Complex Stockham FFT (power-of-2 R >= 16).
/// Every element r in [0..R-1] is an aligned 8-float YMM vector covering 8 independent columns
/// c..c+7 simultaneously — ZERO shuffles, ZERO transposes, scalar broadcast twiddles!
class Vertical8StockhamKernel {
public:
    void init(uint32_t r) {
        r_ = r;
        r4_stages_.clear();
        has_final_r2_ = false;

        uint32_t s = 1u;
        while (4u * s <= r_) {
            StageTw st;
            st.s = s;
            st.wr1.resize(s);
            st.wi1.resize(s);
            const double scale = -kTwoPi / static_cast<double>(4u * s);
            for (uint32_t j = 0; j < s; ++j) {
                const double a = scale * static_cast<double>(j);
                st.wr1[j] = static_cast<float>(std::cos(a));
                st.wi1[j] = static_cast<float>(std::sin(a));
            }
            r4_stages_.push_back(std::move(st));
            s <<= 2u;
        }
        if (s < r_) {
            has_final_r2_ = true;
            const uint32_t half_r = r_ >> 1u;
            r2_wr_.resize(half_r);
            r2_wi_.resize(half_r);
            const double scale = -kPi / static_cast<double>(half_r);
            for (uint32_t j = 0; j < half_r; ++j) {
                const double a = scale * static_cast<double>(j);
                r2_wr_[j] = static_cast<float>(std::cos(a));
                r2_wi_[j] = static_cast<float>(std::sin(a));
            }
        }
    }

    /// Executes 8 R-point FFTs in parallel on 64-byte aligned buffers of R * 8 floats each.
    void execute(
        float* a_re,
        float* a_im,
        float* b_re,
        float* b_im,
        float*& out_re,
        float*& out_im) const noexcept {
        const uint32_t R = r_;
        float* src_re = a_re;
        float* src_im = a_im;
        float* dst_re = b_re;
        float* dst_im = b_im;

        for (const auto& st : r4_stages_) {
            const uint32_t s = st.s;
            const uint32_t q_cnt = R / (4u * s);
            const uint32_t qs = q_cnt * s;  // R / 4
            const uint32_t qs2 = qs << 1u;
            const uint32_t qs3 = qs2 + qs;
            const uint32_t s2 = s << 1u;
            const uint32_t s3 = s2 + s;
            const uint32_t s4 = s << 2u;

            if (s == 1u) {
                // Stage 0: W = 1 (zero twiddle multiplications!)
                for (uint32_t q = 0; q < q_cnt; ++q) {
                    const __m256 r0 = _mm256_load_ps(src_re + (q) * 8u);
                    const __m256 i0 = _mm256_load_ps(src_im + (q) * 8u);
                    const __m256 r1 = _mm256_load_ps(src_re + (q + qs) * 8u);
                    const __m256 i1 = _mm256_load_ps(src_im + (q + qs) * 8u);
                    const __m256 r2 = _mm256_load_ps(src_re + (q + qs2) * 8u);
                    const __m256 i2 = _mm256_load_ps(src_im + (q + qs2) * 8u);
                    const __m256 r3 = _mm256_load_ps(src_re + (q + qs3) * 8u);
                    const __m256 i3 = _mm256_load_ps(src_im + (q + qs3) * 8u);

                    const __m256 s0r = _mm256_add_ps(r0, r2);
                    const __m256 d0r = _mm256_sub_ps(r0, r2);
                    const __m256 s1r = _mm256_add_ps(r1, r3);
                    const __m256 d1r = _mm256_sub_ps(r1, r3);

                    const __m256 s0i = _mm256_add_ps(i0, i2);
                    const __m256 d0i = _mm256_sub_ps(i0, i2);
                    const __m256 s1i = _mm256_add_ps(i1, i3);
                    const __m256 d1i = _mm256_sub_ps(i1, i3);

                    const uint32_t out_q = q * 4u;
                    _mm256_store_ps(dst_re + (out_q + 0u) * 8u, _mm256_add_ps(s0r, s1r));
                    _mm256_store_ps(dst_im + (out_q + 0u) * 8u, _mm256_add_ps(s0i, s1i));
                    _mm256_store_ps(dst_re + (out_q + 1u) * 8u, _mm256_add_ps(d0r, d1i));
                    _mm256_store_ps(dst_im + (out_q + 1u) * 8u, _mm256_sub_ps(d0i, d1r));
                    _mm256_store_ps(dst_re + (out_q + 2u) * 8u, _mm256_sub_ps(s0r, s1r));
                    _mm256_store_ps(dst_im + (out_q + 2u) * 8u, _mm256_sub_ps(s0i, s1i));
                    _mm256_store_ps(dst_re + (out_q + 3u) * 8u, _mm256_sub_ps(d0r, d1i));
                    _mm256_store_ps(dst_im + (out_q + 3u) * 8u, _mm256_add_ps(d0i, d1r));
                }
            } else {
                for (uint32_t j = 0; j < s; ++j) {
                    const __m256 w1r = _mm256_set1_ps(st.wr1[j]);
                    const __m256 w1i = _mm256_set1_ps(st.wi1[j]);
                    const __m256 w2r = _mm256_fmsub_ps(w1r, w1r, _mm256_mul_ps(w1i, w1i));
                    const __m256 w2i = _mm256_mul_ps(_mm256_add_ps(w1r, w1r), w1i);
                    __m256 w3r, w3i;
                    cmul_avx2(w2r, w2i, w1r, w1i, w3r, w3i);

                    for (uint32_t q = 0; q < q_cnt; ++q) {
                        const uint32_t in_idx = q * s + j;
                        const uint32_t out_idx = q * s4 + j;

                        const __m256 a0r = _mm256_load_ps(src_re + in_idx * 8u);
                        const __m256 a0i = _mm256_load_ps(src_im + in_idx * 8u);
                        __m256 t1r, t1i, t2r, t2i, t3r, t3i;
                        cmul_avx2(
                            _mm256_load_ps(src_re + (in_idx + qs) * 8u),
                            _mm256_load_ps(src_im + (in_idx + qs) * 8u),
                            w1r, w1i, t1r, t1i);
                        cmul_avx2(
                            _mm256_load_ps(src_re + (in_idx + qs2) * 8u),
                            _mm256_load_ps(src_im + (in_idx + qs2) * 8u),
                            w2r, w2i, t2r, t2i);
                        cmul_avx2(
                            _mm256_load_ps(src_re + (in_idx + qs3) * 8u),
                            _mm256_load_ps(src_im + (in_idx + qs3) * 8u),
                            w3r, w3i, t3r, t3i);

                        const __m256 s0r = _mm256_add_ps(a0r, t2r);
                        const __m256 d0r = _mm256_sub_ps(a0r, t2r);
                        const __m256 s1r = _mm256_add_ps(t1r, t3r);
                        const __m256 d1r = _mm256_sub_ps(t1r, t3r);

                        const __m256 s0i = _mm256_add_ps(a0i, t2i);
                        const __m256 d0i = _mm256_sub_ps(a0i, t2i);
                        const __m256 s1i = _mm256_add_ps(t1i, t3i);
                        const __m256 d1i = _mm256_sub_ps(t1i, t3i);

                        _mm256_store_ps(dst_re + (out_idx) * 8u, _mm256_add_ps(s0r, s1r));
                        _mm256_store_ps(dst_im + (out_idx) * 8u, _mm256_add_ps(s0i, s1i));
                        _mm256_store_ps(dst_re + (out_idx + s) * 8u, _mm256_add_ps(d0r, d1i));
                        _mm256_store_ps(dst_im + (out_idx + s) * 8u, _mm256_sub_ps(d0i, d1r));
                        _mm256_store_ps(dst_re + (out_idx + s2) * 8u, _mm256_sub_ps(s0r, s1r));
                        _mm256_store_ps(dst_im + (out_idx + s2) * 8u, _mm256_sub_ps(s0i, s1i));
                        _mm256_store_ps(dst_re + (out_idx + s3) * 8u, _mm256_sub_ps(d0r, d1i));
                        _mm256_store_ps(dst_im + (out_idx + s3) * 8u, _mm256_add_ps(d0i, d1r));
                    }
                }
            }
            std::swap(src_re, dst_re);
            std::swap(src_im, dst_im);
        }

        if (has_final_r2_) {
            const uint32_t s = R >> 1u;
            for (uint32_t j = 0; j < s; ++j) {
                const __m256 wr = _mm256_set1_ps(r2_wr_[j]);
                const __m256 wi = _mm256_set1_ps(r2_wi_[j]);
                const __m256 a0r = _mm256_load_ps(src_re + j * 8u);
                const __m256 a0i = _mm256_load_ps(src_im + j * 8u);
                __m256 t1r, t1i;
                cmul_avx2(
                    _mm256_load_ps(src_re + (s + j) * 8u),
                    _mm256_load_ps(src_im + (s + j) * 8u),
                    wr, wi, t1r, t1i);
                _mm256_store_ps(dst_re + j * 8u, _mm256_add_ps(a0r, t1r));
                _mm256_store_ps(dst_im + j * 8u, _mm256_add_ps(a0i, t1i));
                _mm256_store_ps(dst_re + (s + j) * 8u, _mm256_sub_ps(a0r, t1r));
                _mm256_store_ps(dst_im + (s + j) * 8u, _mm256_sub_ps(a0i, t1i));
            }
            std::swap(src_re, dst_re);
            std::swap(src_im, dst_im);
        }

        out_re = src_re;
        out_im = src_im;
    }

private:
    struct StageTw {
        uint32_t s = 0;
        std::vector<float> wr1;
        std::vector<float> wi1;
    };
    uint32_t r_ = 0;
    std::vector<StageTw> r4_stages_;
    bool has_final_r2_ = false;
    std::vector<float> r2_wr_;
    std::vector<float> r2_wi_;
};

/// Native C++20 AVX2+FMA Real-to-Complex FFT Plan (power-of-2 N >= 64).
/// Two cache-tier paths:
///   - Small/Mid (N <= 4096, M <= 2048): Flat L1-resident Split-Complex Stockham Radix-4/2
///     with 64B cache-line skewed buffers & on-the-fly W2/W3 FMA twiddles.
///   - Large (N >= 8192, M >= 4096): Bailey 4-Step Cache-Blocked FFT (M = R * C, R,C <= 512):
///     * Pass 1: Fused de-interleave + vertical 8-column-parallel R-point L1 FFT
///               + L1-resident anchored twiddle multiply -> skewed mid matrix (ZERO transpose!)
///     * Pass 2: 8-row-batched horizontal C-point L1 FFT + 8x8 register transpose -> contiguous Z
///     * Pass 3: AVX2 Hermitian R2C unpack Z -> bufs.out
///     Cuts L2/L3 memory traffic from ~10 sweeps down to 3 sweeps and eliminates 4K aliasing.
class Avx2R2cPlan final : public FftR2cPlan {
public:
    explicit Avx2R2cPlan(uint32_t fft_size) : n_(fft_size), m_(fft_size >> 1u) {
        if (m_ <= 2048u) {
            use_four_step_ = false;
            flat_kernel_.init(m_);
        } else {
            use_four_step_ = true;
            uint32_t log2_m = 0;
            for (uint32_t v = m_; v > 1u; v >>= 1u) ++log2_m;
            const uint32_t log2_r = log2_m / 2u;
            r_ = 1u << log2_r;
            c_ = m_ / r_;
            c_stride_ = c_ + 16u;  // +64B cache-line skew prevents 4K aliasing between rows

            col_kernel_.init(r_);
            row_kernel_.init(c_);

            // Compact L1-resident 4-step twiddle generator:
            //   base[c] = exp(-i * 2*pi * c / M)
            //   anchor[b][c] = exp(-i * 2*pi * (b * anchor_step) * c / M), re-anchored every 16/32 rows
            //   Total memory <= 32 KB even at N = 262144 (keeps twiddles 100% L1-resident!).
            anchor_step_ = (r_ <= 128u) ? 16u : 32u;
            const uint32_t num_anchors = r_ / anchor_step_;
            fs_base_re_ = AlignedFloatVec(c_);
            fs_base_im_ = AlignedFloatVec(c_);
            fs_anc_re_ = AlignedFloatVec(static_cast<size_t>(num_anchors) * c_);
            fs_anc_im_ = AlignedFloatVec(static_cast<size_t>(num_anchors) * c_);

            const double inv_m = -kTwoPi / static_cast<double>(m_);
            for (uint32_t c = 0; c < c_; ++c) {
                const double a = inv_m * static_cast<double>(c);
                fs_base_re_.data[c] = static_cast<float>(std::cos(a));
                fs_base_im_.data[c] = static_cast<float>(std::sin(a));
            }
            for (uint32_t b = 0; b < num_anchors; ++b) {
                const uint32_t r0 = b * anchor_step_;
                const double row_scale = inv_m * static_cast<double>(r0);
                float* ar = fs_anc_re_.data + static_cast<size_t>(b) * c_;
                float* ai = fs_anc_im_.data + static_cast<size_t>(b) * c_;
                for (uint32_t c = 0; c < c_; ++c) {
                    const double a = row_scale * static_cast<double>(c);
                    ar[c] = static_cast<float>(std::cos(a));
                    ai[c] = static_cast<float>(std::sin(a));
                }
            }
        }

        // Precompute R2C unpack twiddles for k in [0 .. M/2]: cos(2*pi*k/N), sin(2*pi*k/N)
        const uint32_t half_m = m_ >> 1u;
        unpack_cos_ = AlignedFloatVec(static_cast<size_t>(half_m) + 8u);
        unpack_sin_ = AlignedFloatVec(static_cast<size_t>(half_m) + 8u);
        const double inv_n = kTwoPi / static_cast<double>(n_);
        for (uint32_t k = 0; k <= half_m; ++k) {
            const double a = inv_n * static_cast<double>(k);
            unpack_cos_.data[k] = static_cast<float>(std::cos(a));
            unpack_sin_.data[k] = static_cast<float>(std::sin(a));
        }
    }

    [[nodiscard]] uint32_t size() const noexcept override { return n_; }
    [[nodiscard]] const char* backend_name() const noexcept override { return "AVX2+FMA"; }

    void execute(ThreadFftBuffers& bufs) const noexcept override {
        float* z_re = nullptr;
        float* z_im = nullptr;
        if (!use_four_step_) {
            execute_flat(bufs, z_re, z_im);
        } else {
            execute_four_step(bufs, z_re, z_im);
        }
        unpack_r2c(z_re, z_im, bufs.out);
    }

private:
    void execute_flat(ThreadFftBuffers& bufs, float*& out_re, float*& out_im) const noexcept {
        const uint32_t M = m_;
        // 64-byte (+16 floats) cache-line skew between arrays prevents 4K aliasing / L1 set conflict
        const uint32_t skew_stride = M + 16u;
        float* a_re = bufs.work + 0u * skew_stride;
        float* a_im = bufs.work + 1u * skew_stride;
        float* b_re = bufs.work + 2u * skew_stride;
        float* b_im = bufs.work + 3u * skew_stride;

        const float* in = bufs.in;
        for (uint32_t m = 0; m < M; m += 8u) {
            const __m256 v0 = _mm256_load_ps(in + 2u * m);
            const __m256 v1 = _mm256_load_ps(in + 2u * m + 8u);
            const __m256 ev = _mm256_shuffle_ps(v0, v1, _MM_SHUFFLE(2, 0, 2, 0));
            const __m256 od = _mm256_shuffle_ps(v0, v1, _MM_SHUFFLE(3, 1, 3, 1));
            const __m256 re = _mm256_castsi256_ps(_mm256_permute4x64_epi64(_mm256_castps_si256(ev), 0xD8));
            const __m256 im = _mm256_castsi256_ps(_mm256_permute4x64_epi64(_mm256_castps_si256(od), 0xD8));
            _mm256_store_ps(a_re + m, re);
            _mm256_store_ps(a_im + m, im);
        }

        flat_kernel_.execute(a_re, a_im, a_re, a_im, b_re, b_im, out_re, out_im);
    }

    void execute_four_step(ThreadFftBuffers& bufs, float*& out_re, float*& out_im) const noexcept {
        const uint32_t M = m_;
        const uint32_t R = r_;
        const uint32_t C = c_;
        const uint32_t C_str = c_stride_;

        // Partition bufs.work (all pointers guaranteed 32-byte aligned since R, C, C_str, M are multiples of 8)
        const size_t mid_plane = static_cast<size_t>(R) * static_cast<size_t>(C_str) + 16u;
        float* mid_re = bufs.work;
        float* mid_im = mid_re + mid_plane;
        float* z_re = mid_im + mid_plane;
        float* z_im = z_re + (static_cast<size_t>(M) + 16u);
        float* scratch = z_im + (static_cast<size_t>(M) + 16u);

        // --------------------------------------------------------------------
        // Pass 1: Fused de-interleave + 8-column-parallel R-point L1 FFT
        //         + anchored 4-step twiddle multiply -> skewed mid_re/mid_im
        // --------------------------------------------------------------------
        const uint32_t col_stride = R * 8u;
        float* col_a_re = scratch;
        float* col_a_im = col_a_re + col_stride;
        float* col_b_re = col_a_im + col_stride;
        float* col_b_im = col_b_re + col_stride;

        const float* in = bufs.in;
        const uint32_t anc_step = anchor_step_;
        const uint32_t num_anc = R / anc_step;

        for (uint32_t c = 0; c < C; c += 8u) {
            // Gather & de-interleave 8 columns across all R rows into L1 buffer
            for (uint32_t r = 0; r < R; ++r) {
                const float* row_in = in + (static_cast<size_t>(r) * C + c) * 2u;
                const __m256 v0 = _mm256_load_ps(row_in);
                const __m256 v1 = _mm256_load_ps(row_in + 8u);
                const __m256 ev = _mm256_shuffle_ps(v0, v1, _MM_SHUFFLE(2, 0, 2, 0));
                const __m256 od = _mm256_shuffle_ps(v0, v1, _MM_SHUFFLE(3, 1, 3, 1));
                const __m256 re = _mm256_castsi256_ps(_mm256_permute4x64_epi64(_mm256_castps_si256(ev), 0xD8));
                const __m256 im = _mm256_castsi256_ps(_mm256_permute4x64_epi64(_mm256_castps_si256(od), 0xD8));
                _mm256_store_ps(col_a_re + r * 8u, re);
                _mm256_store_ps(col_a_im + r * 8u, im);
            }

            float* u_re = nullptr;
            float* u_im = nullptr;
            col_kernel_.execute(col_a_re, col_a_im, col_b_re, col_b_im, u_re, u_im);

            // Multiply U[r', c..c+7] by W_M^{r' * (c..c+7)} using L1-resident anchored recurrence
            const __m256 base_r = _mm256_load_ps(fs_base_re_.data + c);
            const __m256 base_i = _mm256_load_ps(fs_base_im_.data + c);

            for (uint32_t b = 0; b < num_anc; ++b) {
                const uint32_t r0 = b * anc_step;
                __m256 tw_r = _mm256_load_ps(fs_anc_re_.data + static_cast<size_t>(b) * C + c);
                __m256 tw_i = _mm256_load_ps(fs_anc_im_.data + static_cast<size_t>(b) * C + c);

                for (uint32_t dr = 0; dr < anc_step; ++dr) {
                    const uint32_t rp = r0 + dr;
                    const __m256 ur = _mm256_load_ps(u_re + rp * 8u);
                    const __m256 ui = _mm256_load_ps(u_im + rp * 8u);
                    __m256 vr, vi;
                    if (rp == 0u) {
                        vr = ur;
                        vi = ui;
                    } else {
                        cmul_avx2(ur, ui, tw_r, tw_i, vr, vi);
                    }
                    const size_t dst_off = static_cast<size_t>(rp) * C_str + c;
                    _mm256_store_ps(mid_re + dst_off, vr);
                    _mm256_store_ps(mid_im + dst_off, vi);

                    if (dr + 1u < anc_step) {
                        __m256 nxt_r, nxt_i;
                        cmul_avx2(tw_r, tw_i, base_r, base_i, nxt_r, nxt_i);
                        tw_r = nxt_r;
                        tw_i = nxt_i;
                    }
                }
            }
        }

        // --------------------------------------------------------------------
        // Pass 2: 8-row-batched horizontal C-point L1 FFT + 8x8 register transpose
        //         into contiguous Z_re[c' * R + r'], Z_im[c' * R + r']
        // --------------------------------------------------------------------
        const uint32_t row_skew = C + 16u;
        float* row_tmp_re = scratch;
        float* row_tmp_im = row_tmp_re + row_skew;
        float* row_out_re_base = row_tmp_im + row_skew;  // 8 rows of row_skew
        float* row_out_im_base = row_out_re_base + 8u * row_skew;

        const bool row_odd = row_kernel_.has_odd_stage_count();
        for (uint32_t r_base = 0; r_base < R; r_base += 8u) {
            float* out_ptrs_re[8];
            float* out_ptrs_im[8];
            for (uint32_t rr = 0; rr < 8u; ++rr) {
                const size_t src_off = static_cast<size_t>(r_base + rr) * C_str;
                const float* r_re = mid_re + src_off;
                const float* r_im = mid_im + src_off;
                float* dst_r_re = row_out_re_base + rr * row_skew;
                float* dst_r_im = row_out_im_base + rr * row_skew;

                // Choose ping-pong order so the final stage ALWAYS lands directly in dst_r_re/im (zero copy!)
                float* res_re = nullptr;
                float* res_im = nullptr;
                if (row_odd) {
                    row_kernel_.execute(r_re, r_im, row_tmp_re, row_tmp_im, dst_r_re, dst_r_im, res_re, res_im);
                } else {
                    row_kernel_.execute(r_re, r_im, dst_r_re, dst_r_im, row_tmp_re, row_tmp_im, res_re, res_im);
                }
                out_ptrs_re[rr] = res_re;
                out_ptrs_im[rr] = res_im;
            }

            // 8x8 AVX2 transpose from 8 L1 rows -> contiguous columns Z[c' * R + r_base..+7]
            for (uint32_t cp = 0; cp < C; cp += 8u) {
                transpose_8x8_store(
                    _mm256_load_ps(out_ptrs_re[0] + cp),
                    _mm256_load_ps(out_ptrs_re[1] + cp),
                    _mm256_load_ps(out_ptrs_re[2] + cp),
                    _mm256_load_ps(out_ptrs_re[3] + cp),
                    _mm256_load_ps(out_ptrs_re[4] + cp),
                    _mm256_load_ps(out_ptrs_re[5] + cp),
                    _mm256_load_ps(out_ptrs_re[6] + cp),
                    _mm256_load_ps(out_ptrs_re[7] + cp),
                    z_re + static_cast<size_t>(cp) * R + r_base,
                    R);
                transpose_8x8_store(
                    _mm256_load_ps(out_ptrs_im[0] + cp),
                    _mm256_load_ps(out_ptrs_im[1] + cp),
                    _mm256_load_ps(out_ptrs_im[2] + cp),
                    _mm256_load_ps(out_ptrs_im[3] + cp),
                    _mm256_load_ps(out_ptrs_im[4] + cp),
                    _mm256_load_ps(out_ptrs_im[5] + cp),
                    _mm256_load_ps(out_ptrs_im[6] + cp),
                    _mm256_load_ps(out_ptrs_im[7] + cp),
                    z_im + static_cast<size_t>(cp) * R + r_base,
                    R);
            }
        }

        out_re = z_re;
        out_im = z_im;
    }

    void unpack_r2c(const float* src_re, const float* src_im, std::array<float, 2>* out) const noexcept {
        const uint32_t M = m_;
        const uint32_t half_m = M >> 1u;

        out[0][0] = src_re[0] + src_im[0];
        out[0][1] = 0.0f;
        out[M][0] = src_re[0] - src_im[0];
        out[M][1] = 0.0f;
        out[half_m][0] = src_re[half_m];
        out[half_m][1] = -src_im[half_m];

        const __m256 half = _mm256_set1_ps(0.5f);
        const __m256i rev = _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0);
        const float* cos_p = unpack_cos_.data;
        const float* sin_p = unpack_sin_.data;

        uint32_t k = 1u;
        for (; k + 8u <= half_m; k += 8u) {
            const uint32_t mk_base = M - k - 7u;
            const __m256 z1r = _mm256_loadu_ps(src_re + k);
            const __m256 z1i = _mm256_loadu_ps(src_im + k);
            const __m256 z2r = _mm256_permutevar8x32_ps(_mm256_loadu_ps(src_re + mk_base), rev);
            const __m256 z2i = _mm256_permutevar8x32_ps(_mm256_loadu_ps(src_im + mk_base), rev);

            const __m256 er = _mm256_mul_ps(half, _mm256_add_ps(z1r, z2r));
            const __m256 ei = _mm256_mul_ps(half, _mm256_sub_ps(z1i, z2i));
            const __m256 or_ = _mm256_mul_ps(half, _mm256_add_ps(z1i, z2i));
            const __m256 oi = _mm256_mul_ps(half, _mm256_sub_ps(z2r, z1r));

            const __m256 c = _mm256_loadu_ps(cos_p + k);
            const __m256 s = _mm256_loadu_ps(sin_p + k);
            const __m256 tr = _mm256_fmadd_ps(c, or_, _mm256_mul_ps(s, oi));
            const __m256 ti = _mm256_fmsub_ps(c, oi, _mm256_mul_ps(s, or_));

            store_interleaved_8(_mm256_add_ps(er, tr), _mm256_add_ps(ei, ti), &out[k][0]);
            store_interleaved_8(
                _mm256_permutevar8x32_ps(_mm256_sub_ps(er, tr), rev),
                _mm256_permutevar8x32_ps(_mm256_sub_ps(ti, ei), rev),
                &out[mk_base][0]);
        }

        for (; k < half_m; ++k) {
            const uint32_t mk = M - k;
            const float z1r = src_re[k];
            const float z1i = src_im[k];
            const float z2r = src_re[mk];
            const float z2i = src_im[mk];

            const float er = 0.5f * (z1r + z2r);
            const float ei = 0.5f * (z1i - z2i);
            const float or_ = 0.5f * (z1i + z2i);
            const float oi = 0.5f * (z2r - z1r);

            const float c = cos_p[k];
            const float s = sin_p[k];
            const float tr = c * or_ + s * oi;
            const float ti = c * oi - s * or_;

            out[k][0] = er + tr;
            out[k][1] = ei + ti;
            out[mk][0] = er - tr;
            out[mk][1] = ti - ei;
        }
    }

    uint32_t n_ = 0;
    uint32_t m_ = 0;
    bool use_four_step_ = false;
    StockhamComplexKernel flat_kernel_;

    // Bailey 4-Step fields (active for N >= 8192)
    uint32_t r_ = 0;
    uint32_t c_ = 0;
    uint32_t c_stride_ = 0;
    uint32_t anchor_step_ = 16u;
    Vertical8StockhamKernel col_kernel_;
    StockhamComplexKernel row_kernel_;
    AlignedFloatVec fs_base_re_;
    AlignedFloatVec fs_base_im_;
    AlignedFloatVec fs_anc_re_;
    AlignedFloatVec fs_anc_im_;

    AlignedFloatVec unpack_cos_;
    AlignedFloatVec unpack_sin_;
};

/// Fast, IEEE-754 float32-accurate 8-wide AVX2+FMA log2(x) for positive x (error < 1e-6).
inline __m256 fast_log2_avx2(__m256 x) noexcept {
    const __m256i xi = _mm256_castps_si256(x);
    const __m256i xi_adj = _mm256_add_epi32(xi, _mm256_set1_epi32(0x004afb0d));
    const __m256i e_int = _mm256_sub_epi32(_mm256_srli_epi32(xi_adj, 23), _mm256_set1_epi32(127));
    const __m256 e = _mm256_cvtepi32_ps(e_int);

    const __m256i m_bits = _mm256_add_epi32(
        _mm256_and_si256(xi_adj, _mm256_set1_epi32(0x007fffff)),
        _mm256_set1_epi32(0x3f3504f3));
    const __m256 m = _mm256_castsi256_ps(m_bits);

    const __m256 one = _mm256_set1_ps(1.0f);
    const __m256 f = _mm256_div_ps(_mm256_sub_ps(m, one), _mm256_add_ps(m, one));
    const __m256 s = _mm256_mul_ps(f, f);

    __m256 poly = _mm256_fmadd_ps(s, _mm256_set1_ps(1.0f / 9.0f), _mm256_set1_ps(1.0f / 7.0f));
    poly = _mm256_fmadd_ps(s, poly, _mm256_set1_ps(1.0f / 5.0f));
    poly = _mm256_fmadd_ps(s, poly, _mm256_set1_ps(1.0f / 3.0f));
    poly = _mm256_fmadd_ps(s, poly, one);

    const __m256 f_scaled = _mm256_mul_ps(f, _mm256_set1_ps(2.8853900817779268f));
    return _mm256_fmadd_ps(f_scaled, poly, e);
}

}  // namespace

std::unique_ptr<FftR2cPlan> create_avx2_r2c_plan(uint32_t fft_size) {
    return std::make_unique<Avx2R2cPlan>(fft_size);
}

void fft_complex_to_db_avx2(
    const std::array<float, 2>* spectrum,
    uint32_t bins,
    double coherent_gain,
    float* out_db) noexcept {
    if (bins == 0u) return;

    const float inv_gc = static_cast<float>(1.0 / std::max(coherent_gain, 1e-12));
    const float inv_gc_two = 2.0f * inv_gc;
    const float inv_gc_two_sq = inv_gc_two * inv_gc_two;

    // DC (k = 0)
    {
        const float re = spectrum[0][0];
        const float im = spectrum[0][1];
        out_db[0] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc, kMinLinearAmpLocal));
    }

    const __m256 v_scale2 = _mm256_set1_ps(inv_gc_two_sq);
    const __m256 v_min_pow = _mm256_set1_ps(kMinPowerLocal);
    const __m256 v_ten_log10_2 = _mm256_set1_ps(3.010299956639812f);

    uint32_t k = 1u;
    const uint32_t interior_end = (bins > 1u) ? (bins - 1u) : 1u;
    for (; k + 8u <= interior_end; k += 8u) {
        const __m256 v0 = _mm256_loadu_ps(&spectrum[k][0]);
        const __m256 v1 = _mm256_loadu_ps(&spectrum[k + 4u][0]);
        const __m256 sq0 = _mm256_mul_ps(v0, v0);
        const __m256 sq1 = _mm256_mul_ps(v1, v1);
        const __m256 h = _mm256_hadd_ps(sq0, sq1);
        const __m256 mag2 = _mm256_castsi256_ps(_mm256_permute4x64_epi64(_mm256_castps_si256(h), 0xD8));

        const __m256 p = _mm256_max_ps(_mm256_mul_ps(mag2, v_scale2), v_min_pow);
        const __m256 db = _mm256_mul_ps(fast_log2_avx2(p), v_ten_log10_2);
        _mm256_storeu_ps(out_db + k, db);
    }

    for (; k < interior_end; ++k) {
        const float re = spectrum[k][0];
        const float im = spectrum[k][1];
        out_db[k] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc_two, kMinLinearAmpLocal));
    }

    // Nyquist (k = bins - 1)
    if (bins > 1u) {
        const uint32_t last = bins - 1u;
        const float re = spectrum[last][0];
        const float im = spectrum[last][1];
        out_db[last] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc, kMinLinearAmpLocal));
    }
}

void fft_power_to_db_inplace_avx2(
    float* power_inout,
    uint32_t bins,
    double coherent_gain) noexcept {
    if (bins == 0u) return;

    const float inv_gc = static_cast<float>(1.0 / std::max(coherent_gain, 1e-12));
    const float inv_gc_sq = inv_gc * inv_gc;
    const float inv_gc_two_sq = 4.0f * inv_gc_sq;

    // DC (k = 0)
    power_inout[0] = 10.0f * std::log10(std::max(power_inout[0] * inv_gc_sq, kMinPowerLocal));

    // Interior bins k in [1, bins - 2]: 8-wide AVX2+FMA log2
    const __m256 v_scale2 = _mm256_set1_ps(inv_gc_two_sq);
    const __m256 v_min_pow = _mm256_set1_ps(kMinPowerLocal);
    const __m256 v_ten_log10_2 = _mm256_set1_ps(3.010299956639812f);

    uint32_t k = 1u;
    const uint32_t interior_end = (bins > 1u) ? (bins - 1u) : 1u;
    for (; k + 8u <= interior_end; k += 8u) {
        const __m256 mag2 = _mm256_loadu_ps(power_inout + k);
        const __m256 p = _mm256_max_ps(_mm256_mul_ps(mag2, v_scale2), v_min_pow);
        const __m256 db = _mm256_mul_ps(fast_log2_avx2(p), v_ten_log10_2);
        _mm256_storeu_ps(power_inout + k, db);
    }

    for (; k < interior_end; ++k) {
        power_inout[k] = 10.0f * std::log10(std::max(power_inout[k] * inv_gc_two_sq, kMinPowerLocal));
    }

    // Nyquist (k = bins - 1)
    if (bins > 1u) {
        const uint32_t last = bins - 1u;
        power_inout[last] = 10.0f * std::log10(std::max(power_inout[last] * inv_gc_sq, kMinPowerLocal));
    }
}

float true_peak_eval_7x24_avx2(const float* __restrict src24, const float* __restrict phases_7x24) noexcept {
    // Load the 24-sample chronological window ONCE into 3 YMM registers (3 x 8 = 24 floats)
    const __m256 s0 = _mm256_loadu_ps(src24 + 0);
    const __m256 s1 = _mm256_loadu_ps(src24 + 8);
    const __m256 s2 = _mm256_loadu_ps(src24 + 16);

    auto dot24 = [&](const float* c) noexcept -> __m256 {
        __m256 acc = _mm256_mul_ps(s0, _mm256_loadu_ps(c + 0));
        acc = _mm256_fmadd_ps(s1, _mm256_loadu_ps(c + 8), acc);
        return _mm256_fmadd_ps(s2, _mm256_loadu_ps(c + 16), acc);
    };

    // Reduce 4 YMM dot-products simultaneously into 1 __m128 (4 phase sums)
    auto reduce4 = [](__m256 a, __m256 b, __m256 c, __m256 d) noexcept -> __m128 {
        const __m256 ab = _mm256_hadd_ps(a, b);
        const __m256 cd = _mm256_hadd_ps(c, d);
        const __m256 abcd = _mm256_hadd_ps(ab, cd);
        return _mm_add_ps(_mm256_castps256_ps128(abcd), _mm256_extractf128_ps(abcd, 1));
    };

    const __m256 p0 = dot24(phases_7x24 + 0 * 24);
    const __m256 p1 = dot24(phases_7x24 + 1 * 24);
    const __m256 p2 = dot24(phases_7x24 + 2 * 24);
    const __m256 p3 = dot24(phases_7x24 + 3 * 24);
    const __m128 sums03 = reduce4(p0, p1, p2, p3);

    const __m256 p4 = dot24(phases_7x24 + 4 * 24);
    const __m256 p5 = dot24(phases_7x24 + 5 * 24);
    const __m256 p6 = dot24(phases_7x24 + 6 * 24);
    const __m128 sums46 = reduce4(p4, p5, p6, _mm256_setzero_ps());

    const __m128 abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    __m128 vmax = _mm_max_ps(_mm_and_ps(sums03, abs_mask), _mm_and_ps(sums46, abs_mask));
    vmax = _mm_max_ps(vmax, _mm_movehl_ps(vmax, vmax));
    vmax = _mm_max_ss(vmax, _mm_shuffle_ps(vmax, vmax, 1));
    return _mm_cvtss_f32(vmax);
}

void accumulate_stereo_env_avx2(
    const std::array<float, 2>* __restrict spec_l,
    const std::array<float, 2>* __restrict spec_r,
    uint32_t bins,
    float inv_gc_sq,
    float inv_gc_two_sq,
    float* __restrict peak_m,
    double* __restrict avg_m,
    float* __restrict peak_s,
    double* __restrict avg_s,
    float* __restrict peak_l,
    double* __restrict avg_l,
    float* __restrict peak_r,
    double* __restrict avg_r) noexcept {
    if (bins == 0u) return;
    const bool do_m = (peak_m != nullptr && avg_m != nullptr);

    auto do_scalar_bin = [&](uint32_t k, float sc_sq) noexcept {
        const float l_re = spec_l[k][0];
        const float l_im = spec_l[k][1];
        const float r_re = spec_r[k][0];
        const float r_im = spec_r[k][1];
        if (do_m) {
            const float m_re = 0.5f * (l_re + r_re);
            const float m_im = 0.5f * (l_im + r_im);
            const float m_db = 10.0f * std::log10(std::max((m_re * m_re + m_im * m_im) * sc_sq, kMinPowerLocal));
            if (m_db > peak_m[k]) peak_m[k] = m_db;
            avg_m[k] += static_cast<double>(m_db);
        }
        const float s_re = 0.5f * (l_re - r_re);
        const float s_im = 0.5f * (l_im - r_im);
        const float s_db = 10.0f * std::log10(std::max((s_re * s_re + s_im * s_im) * sc_sq, kMinPowerLocal));
        const float l_db = 10.0f * std::log10(std::max((l_re * l_re + l_im * l_im) * sc_sq, kMinPowerLocal));
        const float r_db = 10.0f * std::log10(std::max((r_re * r_re + r_im * r_im) * sc_sq, kMinPowerLocal));
        if (s_db > peak_s[k]) peak_s[k] = s_db;
        avg_s[k] += static_cast<double>(s_db);
        if (l_db > peak_l[k]) peak_l[k] = l_db;
        avg_l[k] += static_cast<double>(l_db);
        if (r_db > peak_r[k]) peak_r[k] = r_db;
        avg_r[k] += static_cast<double>(r_db);
    };

    // DC (k = 0)
    do_scalar_bin(0u, inv_gc_sq);

    const __m256 v_half = _mm256_set1_ps(0.5f);
    const __m256 v_scale2 = _mm256_set1_ps(inv_gc_two_sq);
    const __m256 v_min_pow = _mm256_set1_ps(kMinPowerLocal);
    const __m256 v_ten_log10_2 = _mm256_set1_ps(3.010299956639812f);

    auto update_curve_8 = [&](__m256 mag2, float* pk, double* av, uint32_t k) noexcept {
        const __m256 p = _mm256_max_ps(_mm256_mul_ps(mag2, v_scale2), v_min_pow);
        const __m256 db = _mm256_mul_ps(fast_log2_avx2(p), v_ten_log10_2);
        _mm256_storeu_ps(pk + k, _mm256_max_ps(_mm256_loadu_ps(pk + k), db));
        const __m256d lo = _mm256_cvtps_pd(_mm256_castps256_ps128(db));
        const __m256d hi = _mm256_cvtps_pd(_mm256_extractf128_ps(db, 1));
        _mm256_storeu_pd(av + k, _mm256_add_pd(_mm256_loadu_pd(av + k), lo));
        _mm256_storeu_pd(av + k + 4u, _mm256_add_pd(_mm256_loadu_pd(av + k + 4u), hi));
    };

    uint32_t k = 1u;
    const uint32_t interior_end = (bins > 1u) ? (bins - 1u) : 1u;
    for (; k + 8u <= interior_end; k += 8u) {
        // De-interleave 8 complex bins from spec_l and spec_r
        const __m256 lv0 = _mm256_loadu_ps(&spec_l[k][0]);
        const __m256 lv1 = _mm256_loadu_ps(&spec_l[k + 4u][0]);
        const __m256 lr = _mm256_castsi256_ps(
            _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(lv0, lv1, _MM_SHUFFLE(2, 0, 2, 0))), 0xD8));
        const __m256 li = _mm256_castsi256_ps(
            _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(lv0, lv1, _MM_SHUFFLE(3, 1, 3, 1))), 0xD8));

        const __m256 rv0 = _mm256_loadu_ps(&spec_r[k][0]);
        const __m256 rv1 = _mm256_loadu_ps(&spec_r[k + 4u][0]);
        const __m256 rr = _mm256_castsi256_ps(
            _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(rv0, rv1, _MM_SHUFFLE(2, 0, 2, 0))), 0xD8));
        const __m256 ri = _mm256_castsi256_ps(
            _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(rv0, rv1, _MM_SHUFFLE(3, 1, 3, 1))), 0xD8));

        if (do_m) {
            const __m256 mr = _mm256_mul_ps(v_half, _mm256_add_ps(lr, rr));
            const __m256 mi = _mm256_mul_ps(v_half, _mm256_add_ps(li, ri));
            update_curve_8(_mm256_fmadd_ps(mr, mr, _mm256_mul_ps(mi, mi)), peak_m, avg_m, k);
        }

        const __m256 sr = _mm256_mul_ps(v_half, _mm256_sub_ps(lr, rr));
        const __m256 si = _mm256_mul_ps(v_half, _mm256_sub_ps(li, ri));
        update_curve_8(_mm256_fmadd_ps(sr, sr, _mm256_mul_ps(si, si)), peak_s, avg_s, k);
        update_curve_8(_mm256_fmadd_ps(lr, lr, _mm256_mul_ps(li, li)), peak_l, avg_l, k);
        update_curve_8(_mm256_fmadd_ps(rr, rr, _mm256_mul_ps(ri, ri)), peak_r, avg_r, k);
    }

    for (; k < interior_end; ++k) {
        do_scalar_bin(k, inv_gc_two_sq);
    }

    if (bins > 1u) {
        do_scalar_bin(bins - 1u, inv_gc_sq);
    }
}

}  // namespace tonemap::dsp::detail
