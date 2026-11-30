#pragma once

#include "CompressorPower.h"
#include "core/PadGain.h"

#include <algorithm>
#include <cmath>

namespace bsl {

inline constexpr float padDriveGainSpan = 14.848933219909668f;
inline constexpr float padDriveGainSkew = 0.4316939115524292f;

inline float padDriveGainFromDb(float decibels) noexcept
{
    // Keep the float exponent and the reference polynomial's final rounding.
    const float exponent = std::clamp(decibels, 0.0f, 24.0f) * 0.05f;
    return detail::parameterPower(10.0f, exponent);
}

inline float padDriveGainToNormalized(float gain) noexcept
{
    const float ratio = std::clamp((gain - 1.0f) / padDriveGainSpan, 0.0f, 1.0f);
    return detail::parameterPower(ratio, padDriveGainSkew);
}

inline float padDriveGainFromNormalized(float normalized) noexcept
{
    normalized = std::clamp(normalized, 0.0f, 1.0f);
    return normalized > 0.0f
        ? 1.0f + padDriveGainSpan * padGainExp(padGainLog(normalized) / padDriveGainSkew)
        : 1.0f;
}

inline float padDriveAmount(float decibels) noexcept
{
    // Preset restoration passes through the normalized setter before the DSP
    // getter. Retain both conversions: their float rounding is not an identity.
    const auto normalized = padDriveGainToNormalized(padDriveGainFromDb(decibels));
    return padDriveGainToNormalized(padDriveGainFromNormalized(normalized));
}

} // namespace bsl
