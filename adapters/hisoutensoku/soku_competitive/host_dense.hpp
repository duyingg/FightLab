#pragma once
#include "../soku_gru_release/policy.hpp"
#include <immintrin.h>

#pragma float_control(precise, on, push)
#pragma fp_contract(off)
namespace competitive {
// Each AVX lane computes one output in the same column order as the game DLL.
// Packing once at load lets parallel sessions read the same contiguous weights.
struct DenseLayer : gru::Layer {
    static constexpr unsigned tile = 64;
    bool packed{};

    void prepare(float *data) {
        static const bool avx = IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE) != 0;
        if (!avx || rows < tile) return;
        std::vector<float> scratch(size_t(cols) * tile);
        for (unsigned row = 0; row + tile <= rows; row += tile) {
            float *block = data + size_t(row) * cols;
            for (unsigned lane = 0; lane < tile; ++lane)
                for (unsigned col = 0; col < cols; ++col)
                    scratch[size_t(col) * tile + lane] = block[size_t(lane) * cols + col];
            std::copy(scratch.begin(), scratch.end(), block);
        }
        packed = true;
    }

    // Keep AVX inside the dynamically dispatched function. The host itself
    // still builds for baseline x64 and can use the original scalar layers.
    __declspec(noinline) void apply_packed(const float *input, float *output, unsigned used) const {
        unsigned row = 0;
        for (; row + tile <= rows; row += tile) {
            __m256 s0 = _mm256_setzero_ps(), s1 = s0, s2 = s0, s3 = s0;
            __m256 s4 = s0, s5 = s0, s6 = s0, s7 = s0;
            const float *w = weights + size_t(row) * cols;
            const auto accumulate = [&](unsigned col) {
                const __m256 x = _mm256_broadcast_ss(input + col);
                s0 = _mm256_add_ps(s0, _mm256_mul_ps(x, _mm256_loadu_ps(w)));
                s1 = _mm256_add_ps(s1, _mm256_mul_ps(x, _mm256_loadu_ps(w + 8)));
                s2 = _mm256_add_ps(s2, _mm256_mul_ps(x, _mm256_loadu_ps(w + 16)));
                s3 = _mm256_add_ps(s3, _mm256_mul_ps(x, _mm256_loadu_ps(w + 24)));
                s4 = _mm256_add_ps(s4, _mm256_mul_ps(x, _mm256_loadu_ps(w + 32)));
                s5 = _mm256_add_ps(s5, _mm256_mul_ps(x, _mm256_loadu_ps(w + 40)));
                s6 = _mm256_add_ps(s6, _mm256_mul_ps(x, _mm256_loadu_ps(w + 48)));
                s7 = _mm256_add_ps(s7, _mm256_mul_ps(x, _mm256_loadu_ps(w + 56)));
                w += tile;
            };
            // Keep future weights in flight while the eight independent sums run.
            constexpr unsigned lookahead = 6;
            unsigned col = 0;
            for (; col + lookahead < used; ++col) {
                _mm_prefetch(reinterpret_cast<const char *>(w + lookahead * tile), _MM_HINT_T0);
                accumulate(col);
            }
            for (; col < used; ++col) accumulate(col);
            const float *b = bias + row;
            float *out = output + row;
            _mm256_storeu_ps(out, _mm256_add_ps(s0, _mm256_loadu_ps(b)));
            _mm256_storeu_ps(out + 8, _mm256_add_ps(s1, _mm256_loadu_ps(b + 8)));
            _mm256_storeu_ps(out + 16, _mm256_add_ps(s2, _mm256_loadu_ps(b + 16)));
            _mm256_storeu_ps(out + 24, _mm256_add_ps(s3, _mm256_loadu_ps(b + 24)));
            _mm256_storeu_ps(out + 32, _mm256_add_ps(s4, _mm256_loadu_ps(b + 32)));
            _mm256_storeu_ps(out + 40, _mm256_add_ps(s5, _mm256_loadu_ps(b + 40)));
            _mm256_storeu_ps(out + 48, _mm256_add_ps(s6, _mm256_loadu_ps(b + 48)));
            _mm256_storeu_ps(out + 56, _mm256_add_ps(s7, _mm256_loadu_ps(b + 56)));
        }
        if (row != rows) {
            const gru::Layer tail{rows - row, cols, weights + size_t(row) * cols, bias + row};
            tail.apply_prefix(input, output + row,used);
        }
    }

    void apply_prefix(const float *input, float *output,unsigned used) const {
        if (packed) apply_packed(input, output,used);
        else gru::Layer::apply_prefix(input, output,used);
    }
    void apply(const float *input,float *output) const { apply_prefix(input,output,cols); }
};
}
#pragma float_control(pop)
