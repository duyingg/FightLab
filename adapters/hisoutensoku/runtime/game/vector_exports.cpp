#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "stock_vector_math.hpp"

#pragma comment(linker, "/EXPORT:D3DXVec2Normalize=_NormalizeTrainingVector@8")
#pragma comment(linker, "/EXPORT:D3DXVec2Hermite=_InterpolateTrainingVector@24")

using stock_vector_math::Vector;

extern "C" Vector *WINAPI NormalizeTrainingVector(Vector *out, const Vector *input) noexcept {
    *out = stock_vector_math::normalize(*input);
    return out;
}

extern "C" Vector *WINAPI InterpolateTrainingVector(Vector *out, const Vector *first, const Vector *first_tangent,
    const Vector *second, const Vector *second_tangent, float time) noexcept {
    *out = stock_vector_math::hermite(*first, *first_tangent, *second, *second_tangent, time);
    return out;
}
