#include "Transport.h"

#include <cmath>

namespace lm
{
double TempoGrid::beatLength() const noexcept
{
    return sampleRate * 60.0 / bpm * 4.0 / (double) denominator;
}

double TempoGrid::barLength() const noexcept
{
    return beatLength() * (double) numerator;
}

int64_t TempoGrid::ceilToGrid (int64_t pos, double unit) const noexcept
{
    if (unit <= 0.0)
        return pos;

    auto k = std::ceil ((double) (pos - origin) / unit - 1.0e-9);
    auto b = origin + (int64_t) std::llround (k * unit);

    while (b < pos)
    {
        k += 1.0;
        b = origin + (int64_t) std::llround (k * unit);
    }

    return b;
}

int64_t TempoGrid::beatPosition (int64_t beatIndex) const noexcept
{
    return origin + (int64_t) std::llround ((double) beatIndex * beatLength());
}

int64_t TempoGrid::beatIndexAtOrAfter (int64_t pos, int64_t& beatPos) const noexcept
{
    const auto unit = beatLength();
    auto k = (int64_t) std::ceil ((double) (pos - origin) / unit - 1.0e-9);
    beatPos = beatPosition (k);

    while (beatPos < pos)
        beatPos = beatPosition (++k);

    return k;
}

double TempoGrid::bpmForLength (double sampleRate, int64_t lengthSamples, int bars,
                                int numerator, int denominator) noexcept
{
    if (lengthSamples <= 0 || bars <= 0)
        return 120.0;

    // bar = numerator * sr * 60 / bpm * 4 / den  ==> bpm = numerator * sr * 240 * bars / (den * len)
    return (double) numerator * sampleRate * 240.0 * (double) bars
             / ((double) denominator * (double) lengthSamples);
}

int TempoGrid::autoBarsForLength (double sampleRate, int64_t lengthSamples,
                                  int numerator, int denominator) noexcept
{
    int bars = 1;

    while (bars < 16 && bpmForLength (sampleRate, lengthSamples, bars, numerator, denominator) < 70.0)
        bars *= 2;

    return bars;
}
} // namespace lm
