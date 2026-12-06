#pragma once

#include <algorithm>
#include <cmath>

namespace lm
{
/** Track volume law. A track's volume is stored (engine and project files) as a linear
    gain, 1.0 = unity (0 dB), as it always was; only the controls changed.

    Fader position 0..1 (track header slider, mixer track fader):
      - 0.5 (the middle) is unity, 0 dB,
      - the upper half rises linearly in dB to +12 dB at the top (gain ~3.98),
      - the lower half is a square law, gain = (2 p)^2: -6 dB at 0.35, -12 dB at 0.25,
        and silence (-inf) at the bottom.
    A volume pedal or MIDI knob mapped to a track volume (heel 0 .. toe 1) never boosts:
    it covers the lower half, silence at the heel to unity at the toe (gain = v^2), the
    same taper the pedal always had. Real-time safe (no allocation, no locks). */
namespace VolumeLaw
{
    constexpr float kMaxTrackDb = 12.0f;
    constexpr float kMaxTrackGain = 3.98107171f;   // 10^(12/20)
    constexpr double kUnityPosition = 0.5;

    /** Clamp a stored track gain to the range a track accepts (NaN -> silence). */
    inline float clampTrackGain (float gain) noexcept
    {
        return std::isfinite (gain) ? std::clamp (gain, 0.0f, kMaxTrackGain) : 0.0f;
    }

    inline float faderToGain (double position) noexcept
    {
        const auto p = std::isfinite (position) ? std::clamp (position, 0.0, 1.0) : 0.0;
        if (p <= kUnityPosition)
        {
            const auto x = (float) (p / kUnityPosition);
            return x * x;
        }
        const auto db = (float) ((p - kUnityPosition) / (1.0 - kUnityPosition)) * kMaxTrackDb;
        return std::pow (10.0f, db / 20.0f);
    }

    inline double gainToFader (float gain) noexcept
    {
        const auto g = clampTrackGain (gain);
        if (g <= 1.0f)
            return kUnityPosition * std::sqrt ((double) g);
        const auto db = 20.0 * std::log10 ((double) g);
        return std::min (1.0, kUnityPosition + (1.0 - kUnityPosition) * db / (double) kMaxTrackDb);
    }

    /** Pedal / knob 0..1 -> track gain: silence at the heel, unity at the toe, never a boost. */
    inline float pedalToGain (float value) noexcept
    {
        const auto v = std::isfinite (value) ? std::clamp (value, 0.0f, 1.0f) : 0.0f;
        return v * v;
    }
}
} // namespace lm
