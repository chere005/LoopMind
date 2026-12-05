#pragma once

#include <vector>

namespace lm
{
/** Precomputed click sounds. prepare() allocates (message thread); render calls never do. */
class Metronome
{
public:
    void prepare (double sampleRate);

    /** Start a click; accent = downbeat. */
    void trigger (bool accent) noexcept   { pos = 0; accentClick = accent; }

    /** Next click sample (0 when idle). Advances the click playhead. */
    float next() noexcept
    {
        const auto& src = accentClick ? accentBuf : normalBuf;
        if (pos >= (int) src.size())
            return 0.0f;
        return src[(size_t) pos++];
    }

    void reset() noexcept   { pos = 1 << 30; }

private:
    std::vector<float> normalBuf, accentBuf;
    int pos = 1 << 30;
    bool accentClick = false;
};
} // namespace lm
