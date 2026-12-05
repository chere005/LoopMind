#pragma once

#include <cmath>
#include <cstdint>

namespace lm
{
/** Record latency compensation.

    An input sample that arrives when the transport is at position p was played by the
    musician while hearing output position p - L, where
        L = deviceInputLatency + deviceOutputLatency + userCalibration.
    Recording and overdubbing therefore write input arriving at p into the clip at
    (p - L - clipAnchor), and keep capturing for L samples after the logical end. */
struct LatencyCompensation
{
    int inputSamples = 0;
    int outputSamples = 0;
    double calibrationMs = 0.0;

    int64_t totalSamples (double sampleRate) const noexcept
    {
        const auto calib = (int64_t) std::llround (calibrationMs * sampleRate / 1000.0);
        const auto total = (int64_t) inputSamples + (int64_t) outputSamples + calib;
        return total < 0 ? 0 : total;
    }
};
} // namespace lm
