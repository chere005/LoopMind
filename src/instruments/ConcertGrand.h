#pragma once

#include <memory>

namespace lm
{
/** Sample voices for the Concert Grand. The piano's room, tone and sympathetic
    resonance run after these voices, just as they do for the modelled pianos. */
struct ConcertGrand
{
    virtual ~ConcertGrand() = default;
    static std::unique_ptr<ConcertGrand> create();   // message thread, null if bank is missing
    virtual void start (int note, float velocity, float hammer, float release, double rate) noexcept = 0;
    virtual void noteOff (int note, bool pedal) noexcept = 0;
    virtual void sustain (bool down) noexcept = 0;
    virtual void mix (float* left, float* right, int frames, float bend, float resonance) noexcept = 0;
    virtual int count() const noexcept = 0;
    virtual void reset() noexcept = 0;
    /** Every voice fades out over a few milliseconds (all sound off without a click). */
    virtual void fadeAll() noexcept = 0;

    /** Offline renderers can run faster than the sample loader. Never call on the audio thread. */
    static bool waitForTails();
};
} // namespace lm
