#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <xmmintrin.h>
#include "../game/stock_vector_math.hpp"

using stock_vector_math::Vector;
using Normalize = Vector *(WINAPI *)(Vector *, const Vector *);
using Hermite = Vector *(WINAPI *)(Vector *, const Vector *, const Vector *, const Vector *, const Vector *, float);

template<class P, bool divide>
Vector normalize(Vector a) {
    const P x = a.x, y = a.y;
    const P length = std::sqrt(x * x + y * y);
    if (length == P(0)) return {};
    if constexpr (divide) return {float(x / length), float(y / length)};
    const P scale = P(1) / length;
    return {float(scale * x), float(scale * y)};
}

Vector normalize_with_scale(Vector a, float scale) { return {a.x * scale, a.y * scale}; }

template<class P, int order>
Vector hermite(Vector a, Vector ta, Vector b, Vector tb, float t) {
    const P s = t, s2 = s * s, s3 = s2 * s;
    const P h0 = P(2) * s3 - P(3) * s2 + P(1), h1 = s3 - P(2) * s2 + s;
    const P h2 = -P(2) * s3 + P(3) * s2, h3 = s3 - s2;
    const auto blend = [&](P x0, P x1, P x2, P x3) -> float {
        if constexpr (order == 0) return float(x0 * h0 + x1 * h1 + x2 * h2 + x3 * h3);
        if constexpr (order == 1) return float(x0 * h0 + x2 * h2 + x1 * h1 + x3 * h3);
        if constexpr (order == 2) return float((x0 * h0 + x2 * h2) + (x1 * h1 + x3 * h3));
        return float((x0 * h0 + x1 * h1) + (x2 * h2 + x3 * h3));
    };
    return {blend(a.x, ta.x, b.x, tb.x), blend(a.y, ta.y, b.y, tb.y)};
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 3) return 1;
    const auto library = LoadLibraryW(argv[1]);
    if (!library) return 2;
    const auto reference_normalize = reinterpret_cast<Normalize>(GetProcAddress(library, "D3DXVec2Normalize"));
    const auto reference_hermite = reinterpret_cast<Hermite>(GetProcAddress(library, "D3DXVec2Hermite"));
    if (!reference_normalize || !reference_hermite) return 3;
    const auto candidate = LoadLibraryW(argv[2]);
    if (!candidate) return 4;
    const auto actual_normalize = reinterpret_cast<Normalize>(GetProcAddress(candidate, "D3DXVec2Normalize"));
    const auto actual_hermite = reinterpret_cast<Hermite>(GetProcAddress(candidate, "D3DXVec2Hermite"));
    if (!actual_normalize || !actual_hermite) return 5;
    const auto from_bits = [](uint32_t bits) { float x; std::memcpy(&x, &bits, sizeof(x)); return x; };
    for (float y : {0.0f, 0x1p-64f, 0x1p-60f, 1e-8f, 1e-5f}) {
        uint32_t zero = 0, nonzero = 0x3f800000;
        while (nonzero - zero > 1) {
            const uint32_t at = zero + (nonzero - zero) / 2;
            const Vector input{from_bits(at), y};
            Vector out{};
            reference_normalize(&out, &input);
            (out.x == 0 && out.y == 0 ? zero : nonzero) = at;
        }
        const auto a = from_bits(zero), b = from_bits(nonzero);
        std::printf("normalize_threshold_axes y=%a x_zero=%a x_nonzero=%a dot_zero=%a dot_nonzero=%a\n",
            y, a, b, a * a + y * y, b * b + y * y);
    }
    std::mt19937 rng(0x32109f);
    std::uniform_real_distribution<float> coord(-1600.0f, 1600.0f), time(0.0f, 1.0f);
    const auto vector = [&] { return Vector{coord(rng), coord(rng)}; };
    unsigned norm_diff[14]{}, hermite_diff[8]{}, local_norm_diff{}, local_hermite_diff{};
    unsigned poly_diff[5][6][3][2][4]{};
    unsigned h0_diff[5]{}, h1_diff[6]{}, h2_diff[3]{}, h3_diff[2]{};
    const auto same = [](Vector a, Vector b) { return std::memcmp(&a, &b, sizeof(Vector)) == 0; };
    constexpr unsigned samples = 40000;
    for (unsigned i = 0; i < samples; ++i) {
        const Vector a = vector(), ta = vector(), b = vector(), tb = vector();
        const float t = time(rng);
        Vector expected{};
        Vector actual{};
        reference_normalize(&expected, &a);
        local_norm_diff += actual_normalize(&actual, &a) != &actual || !same(expected, actual);
        const float dot = a.x * a.x + a.y * a.y;
        const double dot64 = double(a.x) * a.x + double(a.y) * a.y;
        const float estimate = _mm_cvtss_f32(_mm_rsqrt_ss(_mm_set_ss(dot)));
        const float length = std::sqrt(dot);
        const float length64 = float(std::sqrt(dot64));
        const Vector norms[]{normalize<float, false>(a), normalize<float, true>(a),
            normalize<double, false>(a), normalize<double, true>(a),
            normalize_with_scale(a, estimate),
            normalize_with_scale(a, (0.5f * estimate) * (3.0f - dot * (estimate * estimate))),
            normalize_with_scale(a, (0.5f * estimate) * (3.0f - (dot * estimate) * estimate)),
            normalize_with_scale(a, estimate * (1.5f - (0.5f * dot) * (estimate * estimate))),
            normalize_with_scale(a, estimate * (1.5f - ((0.5f * dot) * estimate) * estimate)),
            normalize_with_scale(a, float(1.0 / std::sqrt(double(dot)))),
            normalize_with_scale(a, 1.0f / length64),
            normalize_with_scale(a, float(1.0 / double(length))),
            normalize_with_scale(a, float(1.0 / std::sqrt(dot64))),
            {a.x / length64, a.y / length64}};
        for (unsigned j = 0; j < sizeof(norms) / sizeof(*norms); ++j) norm_diff[j] += !same(expected, norms[j]);
        reference_hermite(&expected, &a, &ta, &b, &tb, t);
        local_hermite_diff += actual_hermite(&actual, &a, &ta, &b, &tb, t) != &actual || !same(expected, actual);
        const Vector hermites[]{hermite<float, 0>(a, ta, b, tb, t), hermite<float, 1>(a, ta, b, tb, t),
            hermite<float, 2>(a, ta, b, tb, t), hermite<float, 3>(a, ta, b, tb, t),
            hermite<double, 0>(a, ta, b, tb, t), hermite<double, 1>(a, ta, b, tb, t),
            hermite<double, 2>(a, ta, b, tb, t), hermite<double, 3>(a, ta, b, tb, t)};
        for (unsigned j = 0; j < sizeof(hermites) / sizeof(*hermites); ++j) hermite_diff[j] += !same(expected, hermites[j]);
        const float t2 = t * t, t3 = t2 * t;
        const float h0s[]{2 * t3 - 3 * t2 + 1, (2 * t3 + 1) - 3 * t2,
            1 - (3 * t2 - 2 * t3), (2 * t - 3) * t2 + 1, 2 * t3 + (1 - 3 * t2)};
        const float h1s[]{t3 - 2 * t2 + t, (t3 + t) - 2 * t2, t - (2 * t2 - t3),
            t * (1 - t) * (1 - t), t * (t2 - 2 * t + 1), t3 + (t - 2 * t2)};
        const float h2s[]{3 * t2 - 2 * t3, (3 - 2 * t) * t2, t2 * (1 + 2 * (1 - t))};
        const float h3s[]{t3 - t2, t2 * (t - 1)};
        const Vector basis_x{1,0}, basis_y{0,1}, zero{};
        Vector front{}, back{};
        reference_hermite(&front, &basis_x, &basis_y, &zero, &zero, t);
        reference_hermite(&back, &zero, &zero, &basis_x, &basis_y, t);
        for (unsigned k = 0; k != 5; ++k) h0_diff[k] += front.x != h0s[k];
        for (unsigned k = 0; k != 6; ++k) h1_diff[k] += front.y != h1s[k];
        for (unsigned k = 0; k != 3; ++k) h2_diff[k] += back.x != h2s[k];
        for (unsigned k = 0; k != 2; ++k) h3_diff[k] += back.y != h3s[k];
        for (unsigned h0 = 0; h0 != 5; ++h0)
            for (unsigned h1 = 0; h1 != 6; ++h1)
                for (unsigned h2 = 0; h2 != 3; ++h2)
                    for (unsigned h3 = 0; h3 != 2; ++h3) {
                        const auto interpolate = [&](float x, float tx, float y, float ty, unsigned order) {
                            const float av = x * h0s[h0], at = tx * h1s[h1], bv = y * h2s[h2], bt = ty * h3s[h3];
                            switch (order) {
                            case 0: return (av + bv) + (at + bt);
                            case 1: return (av + at) + (bv + bt);
                            case 2: return ((av + bv) + at) + bt;
                            default: return ((av + at) + bv) + bt;
                            }
                        };
                        for (unsigned order = 0; order != 4; ++order)
                            poly_diff[h0][h1][h2][h3][order] += !same(expected,
                                {interpolate(a.x, ta.x, b.x, tb.x, order), interpolate(a.y, ta.y, b.y, tb.y, order)});
                    }
    }
    std::printf("samples=%u\nnormalize_mismatches", samples);
    for (auto count : norm_diff) std::printf(" %u", count);
    std::printf("\nhermite_mismatches");
    for (auto count : hermite_diff) std::printf(" %u", count);
    std::puts("");
    for (auto count : h0_diff) std::printf(" %u", count);
    std::puts(" h0_basis_differences");
    for (auto count : h1_diff) std::printf(" %u", count);
    std::puts(" h1_basis_differences");
    for (auto count : h2_diff) std::printf(" %u", count);
    std::puts(" h2_basis_differences");
    for (auto count : h3_diff) std::printf(" %u", count);
    std::puts(" h3_basis_differences");
    unsigned best = samples;
    for (unsigned h0 = 0; h0 != 5; ++h0)
        for (unsigned h1 = 0; h1 != 6; ++h1)
            for (unsigned h2 = 0; h2 != 3; ++h2)
                for (unsigned h3 = 0; h3 != 2; ++h3)
                    for (unsigned order = 0; order != 4; ++order)
                        if (poly_diff[h0][h1][h2][h3][order] < best) {
                            best = poly_diff[h0][h1][h2][h3][order];
                            std::printf("hermite_best=%u h0=%u h1=%u h2=%u h3=%u sum=%u\n", best,h0,h1,h2,h3,order);
                        }
    const Vector axes[]{{0,0}, {-0.0f,0}, {0,-0.0f}, {1,0}, {0,1}, {-1,-0.0f}, {1e-20f,0},
        {1e-30f,2e-30f}, {1e20f,2e20f}, {0x1.fffffep-24f,0}, {0x1p-23f,0}, {0x1.000002p-23f,0}};
    unsigned edge_diff{};
    for (Vector axis : axes) {
        Vector expected = axis;
        reference_normalize(&expected, &expected);
        Vector actual = axis;
        actual_normalize(&actual, &actual);
        if (!same(expected, actual)) {
            std::printf("normalize_edge_mismatch in=%a,%a expected=%a,%a actual=%a,%a\n",
                axis.x, axis.y, expected.x, expected.y, actual.x, actual.y);
            ++edge_diff;
        }
    }
    std::printf("local_normalize_mismatches=%u local_hermite_mismatches=%u edge_mismatches=%u\n",
        local_norm_diff, local_hermite_diff, edge_diff);
    return local_norm_diff || local_hermite_diff || edge_diff;
}
