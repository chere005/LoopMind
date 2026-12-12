#pragma once

#include <algorithm>
#include <cstdint>

namespace lm
{
/** Audio load is a fraction of the time available for one audio block. Hold brief
    peaks in real time so a fluctuating load or a delayed UI tick cannot cause flicker. */
class CpuLoad
{
public:
    enum class Level { Normal, High, Overload };

    Level update (double average, float peak, uint32_t overloads, double nowMs) noexcept
    {
        if (overloads < seen)   // audio device restarted
            highUntil = overloadUntil = 0.0;

        const auto load = std::max (average, (double) peak);
        if (load >= 1.0 || overloads > seen)
            overloadUntil = nowMs + 3000.0;
        if (load >= 0.8)
            highUntil = nowMs + 1500.0;
        seen = overloads;

        return nowMs < overloadUntil ? Level::Overload
             : nowMs < highUntil ? Level::High : Level::Normal;
    }

private:
    uint32_t seen = 0;
    double highUntil = 0.0, overloadUntil = 0.0;
};
} // namespace lm
