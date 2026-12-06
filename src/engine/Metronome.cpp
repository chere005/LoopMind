#include "Metronome.h"

#include <algorithm>
#include <cmath>

namespace lm
{
namespace
{
void makeClick (std::vector<float>& buf, double sampleRate, MetronomeSound sound, bool accent)
{
    const auto duration = sound == MetronomeSound::Wood ? 0.017 : 0.03;
    const auto len = (size_t) std::max (1.0, sampleRate * duration);
    buf.assign (len, 0.0f);

    constexpr double twoPi = 6.283185307179586;
    uint32_t noise = 0x1a23c6f9u;
    double previous = 0.0;
    for (size_t i = 1; i < len; ++i)
    {
        const auto t = (double) i / sampleRate;
        double sample = 0.0;
        switch (sound)
        {
            case MetronomeSound::Classic:
                sample = std::exp (-t * 160.0) * std::sin (twoPi * (accent ? 1600.0 : 1000.0) * t);
                break;
            case MetronomeSound::Wood:
            {
                const auto hz = accent ? 1350.0 : 900.0;
                sample = std::exp (-t * 320.0)
                    * (0.8 * std::sin (twoPi * hz * t) + 0.2 * std::sin (twoPi * hz * 2.63 * t));
                break;
            }
            case MetronomeSound::HiHat:
            {
                noise = noise * 1664525u + 1013904223u;
                const auto white = (double) (noise >> 8u) / 8388608.0 - 1.0;
                sample = std::exp (-t * (accent ? 175.0 : 265.0)) * (white - previous) * 0.5;
                previous = white;
                break;
            }
        }
        // Taper the last few samples to zero even at a low sample rate.
        const auto tail = std::min (1.0, (double) (len - 1 - i) / std::max (1.0, sampleRate * 0.002));
        buf[i] = (float) (sample * tail * (accent ? 1.0 : 0.7));
    }
}
} // namespace

void Metronome::prepare (double sampleRate)
{
    for (size_t i = 0; i < sounds.size(); ++i)
    {
        makeClick (sounds[i].normal, sampleRate, (MetronomeSound) i, false);
        makeClick (sounds[i].accent, sampleRate, (MetronomeSound) i, true);
    }
    reset();
}

void Metronome::trigger (MetronomeSound sound, bool accent, bool subdivision) noexcept
{
    const auto& click = sounds[(size_t) sound];
    playing = accent ? &click.accent : &click.normal;
    pos = 0;
    accentClick = accent;
    subdivisionClick = subdivision;
}

float Metronome::next (float accentGain, float subdivisionGain) noexcept
{
    if (playing == nullptr || pos >= playing->size())
        return 0.0f;
    return (*playing)[pos++] * (accentClick ? accentGain : 1.0f) * (subdivisionClick ? subdivisionGain : 1.0f);
}

float metronomeGainFromDb (float db) noexcept
{
    return std::pow (10.0f, std::clamp (db, -60.0f, 6.0f) / 20.0f);
}

float metronomeDbFromGain (float gain) noexcept
{
    return std::clamp (20.0f * std::log10 (std::max (gain, 0.001f)), -60.0f, 6.0f);
}

int metronomeSubdivisionsPerBeat (MetronomeSubdivision division, int beatUnit) noexcept
{
    switch (division)
    {
        case MetronomeSubdivision::None:       return 1;
        case MetronomeSubdivision::Eighths:    return std::max (1, 8 / beatUnit);
        case MetronomeSubdivision::Triplets:   return 3;
        case MetronomeSubdivision::Sixteenths: return std::max (1, 16 / beatUnit);
    }
    return 1;
}
} // namespace lm
