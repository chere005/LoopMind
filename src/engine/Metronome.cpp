#include "Metronome.h"

#include <algorithm>
#include <cmath>

namespace lm
{
static void makeClick (std::vector<float>& buf, double sampleRate, double freq, float gain)
{
    const auto len = (size_t) std::max (1.0, sampleRate * 0.03);
    buf.assign (len, 0.0f);

    const double twoPi = 6.283185307179586;
    for (size_t i = 0; i < len; ++i)
    {
        const auto t = (double) i / sampleRate;
        const auto env = std::exp (-t * 160.0);
        buf[i] = gain * (float) (env * std::sin (twoPi * freq * t));
    }
}

void Metronome::prepare (double sampleRate)
{
    makeClick (normalBuf, sampleRate, 1000.0, 0.7f);
    makeClick (accentBuf, sampleRate, 1600.0, 1.0f);
    reset();
}
} // namespace lm
