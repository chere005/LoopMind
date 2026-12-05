#pragma once

#include <cstdint>

namespace lm
{
enum class FxType : uint8_t;

/** Real-time insert for a track, group bus, or physical output pair.

    Tracks record the dry input. Monitoring and loop playback have independent
    effects processing and join at the track output.

    prepare() is called on the message thread before the chain is swapped in (and again
    whenever the device restarts). process() runs on the audio thread and must obey the
    engine's real-time rules (no allocation, locks, logging or I/O). */
struct InputProcessor
{
    virtual ~InputProcessor() = default;
    virtual void prepare (double sampleRate, int maxBlock) = 0;
    virtual void process (float* const* channels, int numChannels, int numSamples) noexcept = 0;
    virtual int latencySamples() const noexcept = 0;
    virtual bool toggleEffect (FxType) noexcept { return false; }
};
} // namespace lm
