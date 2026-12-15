#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>

namespace lm::audio
{
/** The audio device changed to another sample rate while the session holds clips: the rate they
    are still at, until they are converted (ProjectIO::convertClips). The conversion runs as soon
    as the transport's stop has applied, also for a fallback device, so it needs audio callbacks.
    A device that opens but stays silent leaves it pending. Until it has run:
    - Engine::clipRate() is the rate of the session: what is saved, exported, imported or pasted
      uses it, so every clip, old or new, is at that one rate;
    - the engine keeps the transport stopped (Engine::process): nothing is recorded at the
      device's rate beside them.
    Written on the message thread; the audio thread only reads pending(). */
class ClipRateChange
{
public:
    /** The device runs at another rate than `oldRate`; `blocks`: callbacks processed so far. */
    void changed (double oldRate, uint32_t blocks) noexcept
    {
        if (! pending())
            from.store (oldRate);   // (a second change before the conversion: the clips are still at the first rate)
        changedAt = blocks;
    }

    bool pending() const noexcept { return from.load() > 0.0; }
    /** The rate the clips are at (0: the device's). */
    double rate() const noexcept { return from.load(); }

    /** The clips are converted; or a new project, or another one opened: at the device's rate. */
    void clear() noexcept { from.store (0.0); }

    /** The rate to convert every clip from: two callbacks after the change (the stop has applied)
        and with nothing `busy` (the transport, or a clip not yet in its slot). clear() once it is
        done. Nothing, and no longer pending, when the device is back at the clips' rate. */
    std::optional<double> due (double deviceRate, uint32_t blocks, bool busy) noexcept
    {
        if (! pending() || blocks - changedAt < 2 || busy)
            return {};
        const auto old = rate();
        if (std::abs (old - deviceRate) >= 0.5)
            return old;
        clear();
        return {};
    }

private:
    std::atomic<double> from { 0.0 };
    uint32_t changedAt = 0;
};
} // namespace lm::audio
