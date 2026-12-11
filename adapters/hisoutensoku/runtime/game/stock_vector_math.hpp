#pragma once

#include <limits>
#include <xmmintrin.h>

namespace stock_vector_math {
struct Vector {
    float x, y;
};

// Preserve the stock x86 single-precision evaluation order between operations.
#pragma float_control(precise, on, push)
#pragma fp_contract(off)

inline Vector normalize(Vector input) noexcept {
    const float length_squared = input.x * input.x + input.y * input.y;
    constexpr auto epsilon = std::numeric_limits<float>::epsilon();
    if (length_squared < epsilon * epsilon) return {};

    const auto estimate = _mm_cvtss_f32(_mm_rsqrt_ss(_mm_set_ss(length_squared)));
    const float scale = (0.5f * estimate) * (3.0f - (length_squared * estimate) * estimate);
    return {input.x * scale, input.y * scale};
}

inline Vector hermite(Vector first, Vector first_tangent, Vector second, Vector second_tangent, float time) noexcept {
    const float time_squared = time * time;
    const float time_cubed = time_squared * time;
    const float first_weight = 2.0f * time_cubed + (1.0f - 3.0f * time_squared);
    const float first_tangent_weight = time_cubed + (time - 2.0f * time_squared);
    const float second_weight = 3.0f * time_squared - 2.0f * time_cubed;
    const float second_tangent_weight = time_cubed - time_squared;
    return {
        (first.x * first_weight + second.x * second_weight) +
            (first_tangent.x * first_tangent_weight + second_tangent.x * second_tangent_weight),
        (first.y * first_weight + second.y * second_weight) +
            (first_tangent.y * first_tangent_weight + second_tangent.y * second_tangent_weight)
    };
}

#pragma float_control(pop)
}
