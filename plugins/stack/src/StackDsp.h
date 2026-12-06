#pragma once

#include "engine/SoftLimit.h"

#include <algorithm>
#include <cmath>

namespace lm
{
struct StackDspState
{
    float gain = 1.0f;
    bool primed = false;
};

struct StackDspResult
{
    float peak = 0.0f;           // max |output sample| in the block
    float reductionDb = 0.0f;    // deepest limiter reduction in the block (>= 0)
};

inline float stackDbToGain (float db) noexcept
{
    return std::pow (10.0f, db * 0.05f);
}

/** Gain with a linear ramp across the block (no zipper), then the soft limiter when `limit`
    is set. Knee = ceiling. In place, no latency, no allocation. */
inline StackDspResult stackProcess (float* const* channels, int numChannels, int numSamples,
                                    float targetGain, bool limit, float ceilingDb,
                                    StackDspState& state) noexcept
{
    StackDspResult result;
    if (numSamples <= 0)
        return result;

    if (! std::isfinite (targetGain))
        targetGain = 1.0f;
    if (! state.primed)
    {
        state.gain = targetGain;
        state.primed = true;
    }
    const auto start = state.gain;
    const auto step = (targetGain - start) / (float) numSamples;
    const auto knee = std::clamp (stackDbToGain (ceilingDb), 0.05f, 0.999f);
    float worstRatio = 1.0f;   // output / input magnitude, smallest seen

    for (int c = 0; c < numChannels; ++c)
    {
        auto* data = channels[c];
        auto g = start;
        for (int i = 0; i < numSamples; ++i)
        {
            g += step;
            const auto in = data[i] * g;
            auto out = in;
            if (limit)
            {
                out = softLimit (in, knee);
                const auto magnitude = std::abs (in);
                if (magnitude > knee)
                    worstRatio = std::min (worstRatio, std::abs (out) / magnitude);
            }
            data[i] = out;
            const auto a = std::abs (out);
            if (a > result.peak)
                result.peak = a;
        }
    }
    state.gain = targetGain;
    result.reductionDb = worstRatio < 1.0f ? -20.0f * std::log10 (worstRatio) : 0.0f;
    return result;
}
} // namespace lm
