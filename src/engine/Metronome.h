#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace lm
{
constexpr int kMetronomeRouteCount = 4;
constexpr int kMetronomeBeatCount = 32;
enum class MetronomeBeat : uint8_t { Accent, Normal, Silent };
enum class MetronomeSubdivision : uint8_t { None, Eighths, Triplets, Sixteenths };
enum class MetronomeSound : uint8_t { Classic, Wood, HiHat };
enum class MetronomeTiming : uint8_t { Always, Recording, RecordingAndOverdub };

struct MetronomeRoute
{
    int channel = 0;
    int channels = 2;
    float levelDb = 0.0f;
    bool enabled = false;
};

inline auto defaultMetronomeRoutes (int firstChannel = 0)
{
    std::array<MetronomeRoute, kMetronomeRouteCount> routes {};
    routes[0] = { firstChannel, 2, 0.0f, true };
    return routes;
}

inline auto defaultMetronomeBeats()
{
    std::array<MetronomeBeat, kMetronomeBeatCount> beats;
    beats.fill (MetronomeBeat::Normal);
    beats[0] = MetronomeBeat::Accent;
    return beats;
}

float metronomeGainFromDb (float db) noexcept;
float metronomeDbFromGain (float gain) noexcept;
int metronomeSubdivisionsPerBeat (MetronomeSubdivision division, int beatUnit) noexcept;

/** Precomputed click sounds. prepare() allocates while audio is stopped. */
class Metronome
{
public:
    void prepare (double sampleRate);
    void trigger (MetronomeSound sound, bool accent, bool subdivision) noexcept;
    float next (float accentGain, float subdivisionGain) noexcept;
    void reset() noexcept { playing = nullptr; }

private:
    struct Click
    {
        std::vector<float> normal, accent;
    };
    std::array<Click, 3> sounds;
    const std::vector<float>* playing = nullptr;
    size_t pos = 0;
    bool accentClick = false, subdivisionClick = false;
};
} // namespace lm
