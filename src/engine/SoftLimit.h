#pragma once

#include <cmath>

namespace lm
{
/** Soft limiter: transparent up to `knee` (linear gain, default -1 dBFS), then a tanh knee
    that approaches 1.0, continuous in level and slope. Per sample, no latency, no state.
    NaN becomes 0. */
inline float softLimit (float x, float knee = 0.891251f) noexcept
{
    const auto magnitude = std::abs (x);
    if (! (magnitude > knee))
        return std::isnan (x) ? 0.0f : x;
    const auto room = 1.0f - knee;
    const auto limited = knee + room * std::tanh ((magnitude - knee) / room);
    return x < 0.0f ? -limited : limited;
}
} // namespace lm
