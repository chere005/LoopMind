#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

namespace lm::audio
{
/** The audio device changed to another sample rate while the project holds clips: the rate they
    are still at, until they are converted. The conversion runs as soon as the transport's stop has
    applied, also for a fallback device: whatever is recorded, imported or opened later is at the
    new rate, so "the clips' rate" is one number only while none of that can have happened. */
class ClipRateChange
{
public:
    /** The device runs at another rate than `oldRate`; `blocks`: callbacks processed so far. */
    void changed (double oldRate, uint32_t blocks) noexcept
    {
        if (from <= 0.0)
            from = oldRate;   // (a second change before the conversion: the clips are still at the first rate)
        changedAt = blocks;
    }

    bool pending() const noexcept { return from > 0.0; }

    /** New project, or another one opened: its clips are at the device's rate. */
    void clear() noexcept { from = 0.0; }

    /** The rate to convert every clip from, once: two callbacks after the change (the stop has
        applied) and with the transport idle. Nothing when the device is back at the clips' rate. */
    std::optional<double> take (double deviceRate, uint32_t blocks, bool transportBusy) noexcept
    {
        if (! pending() || blocks - changedAt < 2 || transportBusy)
            return {};
        const auto rate = from;
        clear();
        if (std::abs (rate - deviceRate) < 0.5)
            return {};
        return rate;
    }

private:
    double from = 0.0;
    uint32_t changedAt = 0;
};
} // namespace lm::audio
