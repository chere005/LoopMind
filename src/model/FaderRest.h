#pragma once

#include "../engine/Engine.h"

#include <cmath>
#include <utility>

namespace lm
{
/** The faders and pans a pedal or a keyboard's knob moves without telling anyone: the loop tracks'
    volume and pan, their instruments' performance pan in every scene, the Multitrack lanes', and the vocal chain of a
    track with VOX on (a keyboard's knobs turn its Vocoder). */
inline uint64_t faderFingerprint (const Engine& engine) noexcept
{
    uint64_t h = 0;
    const auto mix = [&h] (float v) { h = (h ^ (uint64_t) std::llround (v * 100000.0f)) * 1099511628211ull; };
    for (int t = 0; t < engine.getNumSongTracks(); ++t)
    {
        const auto& params = engine.songTrackParams (t);
        mix (params.volume.load());
        mix (params.pan.load());
        mix (params.solo.load() ? 1.0f : 0.0f);
        mix (params.mute.load() ? 1.0f : 0.0f);
    }
    const auto& ts = engine.transport();
    for (int t = 0; t < ts.numTracks.load(); ++t)
    {
        mix (engine.trackParams (t).volume.load());
        mix (engine.trackParams (t).pan.load());
        for (int s = 0; s < ts.numScenes.load(); ++s)
            mix (engine.playPan (t, s));
        if (engine.recordsVocals (t))
            for (const auto& slot : engine.getVocalChain (t)->currentConfig())
            {
                mix (slot.bypassed ? 0.0f : 1.0f);
                mix (slot.mix);
                for (const auto value : slot.values)
                    mix (value);
            }
    }
    return h;
}

/** One sweep of such a fader is one undo step, taken once it rests, not one per tick. */
class FaderRest
{
public:
    static constexpr double kMilliseconds = 400.0;
    bool resting (uint64_t fingerprint, double now) noexcept
    {
        if (std::exchange (seen, fingerprint) != fingerprint)
            moved = now;
        return now - moved >= kMilliseconds;
    }

private:
    uint64_t seen = 0;
    double moved = 0.0;
};
} // namespace lm
