#pragma once
#include <cmath>

namespace bsl {
inline float normalizedPadPan(float bipolar, float imported) noexcept
{
    return std::isfinite(imported) && imported >= 0.0f && imported <= 1.0f
        && imported * 2.0f - 1.0f == bipolar
        ? imported : (bipolar + 1.0f) * 0.5f;
}
}
