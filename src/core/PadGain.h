#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cmath>

namespace bsl {

inline constexpr float padGainMaximum = 1.9952623844146729f;
inline constexpr float padGainSkew = 0.3344777524471283f;

// Preserve the reference parameter's single-precision exponential rounding.
// Scale factors are generated mathematically rather than stored binary data.
inline float padGainExp(float x) noexcept
{
    if (!std::isfinite(x) || std::abs(x) >= 88.0f)
        return std::exp(x);
    const int n = static_cast<int>(std::nearbyint(static_cast<double>(x) * 92.33248261689366));
    const int j = ((n % 64) + 64) % 64;
    const int m = (n - j) / 64;
    const double r = std::fma(-static_cast<double>(n), 0.010830424696249145,
                              static_cast<double>(x));
    const double p = std::fma(r * r, std::fma(1.0 / 6.0, r, 0.5), r);
    const double scale = std::exp2(static_cast<double>(j) / 64.0);
    return static_cast<float>(std::ldexp(std::fma(p, scale, scale), m));
}

// The gain range uses a float polynomial with split log anchors. Generate
// the anchors from log(1 + i/128), rather than embedding reference table data.
inline float padGainLog(float x) noexcept
{
    if (!(x > 0.0f) || !std::isfinite(x))
        return std::log(x);
    const float delta = x - 1.0f;
    if (std::abs(delta) < 0.0625f)
    {
        float u = delta / (2.0f + delta);
        const float correction = delta * u;
        u += u;
        const float square = u * u;
        return delta + std::fma(std::fma(square, 0.0125f, 1.0f / 12.0f),
                                 u * square, -correction);
    }
    const auto bits = [](float value) {
        std::uint32_t result;
        std::memcpy(&result, &value, sizeof(result));
        return result;
    };
    struct Anchor { float inverse, head, tail; };
    static const auto anchors = [bits] {
        std::array<Anchor, 129> result{};
        for (int i = 0; i <= 128; ++i)
        {
            const double exact = std::log1p(static_cast<double>(i) / 128.0);
            const auto headBits = bits(static_cast<float>(exact)) & 0xfffff000u;
            float head;
            std::memcpy(&head, &headBits, sizeof(head));
            float tail = static_cast<float>(exact - head);
            if (static_cast<double>(tail) > exact - head)
                tail = std::nextafter(tail, 0.0f);
            result[static_cast<std::size_t>(i)] = {
                static_cast<float>(256.0 / (128 + i)), head, tail };
        }
        return result;
    }();
    int exponent;
    const float mantissa = std::frexp(x, &exponent);
    --exponent;
    const auto index = ((bits(mantissa) & 0x7fffffu) + 0x8000u) >> 16;
    const auto anchor = anchors[index];
    float r = (0.5f + static_cast<float>(index) / 256.0f - mantissa) * anchor.inverse;
    r = std::fma(std::fma(1.0f / 3.0f, r, 0.5f), r * r, r);
    const float low = std::fma(static_cast<float>(exponent),
                              static_cast<float>(std::log(2.0) - 0.693115234375), -r)
                      + anchor.tail;
    return std::fma(static_cast<float>(exponent), 0.693115234375f, anchor.head) + low;
}

inline float padGainFromNormalized(float normalized) noexcept
{
    normalized = std::clamp(normalized, 0.0f, 1.0f);
    return normalized == 0.0f ? 0.0f
        : padGainExp(padGainLog(normalized) / padGainSkew) * padGainMaximum;
}

inline float padGainToNormalized(float gain) noexcept
{
    return std::pow(std::clamp(gain / padGainMaximum, 0.0f, 1.0f), padGainSkew);
}

// Host synchronization must retain the already-decoded gain. The analytic
// inverse alone can choose a neighboring forward value after float rounding.
inline float padGainToHostNormalized(float gain) noexcept
{
    float best = padGainToNormalized(gain);
    float error = std::abs(padGainFromNormalized(best) - gain);
    float lower = best, upper = best;
    for (int step = 0; step < 8 && error != 0.0f; ++step)
    {
        lower = std::nextafter(lower, 0.0f);
        upper = std::nextafter(upper, 1.0f);
        for (const float candidate : { lower, upper })
        {
            const float candidateError = std::abs(padGainFromNormalized(candidate) - gain);
            if (candidateError < error)
            {
                best = candidate;
                error = candidateError;
            }
        }
    }
    return best;
}

} // namespace bsl
