#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace lm
{
/** YIN's cumulative mean normalised difference. Run on the tuner worker. */
class PitchDetector
{
public:
    // Input is downsampled to about 16 kHz before analysis.
    float frequency (std::span<const float> samples, double sampleRate) noexcept
    {
        const auto minLag = std::max (2, (int) (sampleRate / 1200.0));
        const auto maxLag = std::min ((int) difference.size() - 2, (int) (sampleRate / 36.0));
        const auto window = (int) samples.size() - maxLag - 1;
        if (window <= maxLag || minLag >= maxLag)
            return 0.0f;

        double energy = 0.0;
        for (int i = 0; i < window; ++i)
            energy += (double) samples[(size_t) i] * samples[(size_t) i];
        if (energy / window < 1.0e-6)
            return 0.0f;

        double cumulative = 0.0;
        difference[0] = 1.0f;
        for (int lag = 1; lag <= maxLag + 1; ++lag)
        {
            double sum = 0.0;
            for (int i = 0; i < window; ++i)
            {
                const auto delta = samples[(size_t) i] - samples[(size_t) (i + lag)];
                sum += (double) delta * delta;
            }
            cumulative += sum;
            difference[(size_t) lag] = cumulative > 0.0 ? (float) (sum * lag / cumulative) : 1.0f;

            const auto candidate = lag - 1;
            if (candidate < minLag)
                continue;
            const auto left = difference[(size_t) (candidate - 1)];
            const auto mid = difference[(size_t) candidate];
            const auto right = difference[(size_t) lag];
            if (mid < 0.15f && mid <= left && mid < right)
            {
                const auto curvature = left + right - 2.0f * mid;
                const auto shift = curvature > 0.0f ? 0.5f * (left - right) / curvature : 0.0f;
                return (float) (sampleRate / (candidate + (double) shift));
            }
        }
        return 0.0f;
    }

private:
    std::array<float, 1024> difference {};
};
} // namespace lm
