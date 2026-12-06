#pragma once

#include <cstdint>

namespace lm
{
enum class FxType : uint8_t;

/** User plugin insert points (src/plugins, docs/FX_DESIGN.md "Plugin inserts"): after the
    Compressor (pre-amp), after the Cab (post-cab) and after the Reverb (end of the chain). */
constexpr int kInsertPointCount = 3;

/** Runs the plugins that sit at one insert point. Audio thread, real-time rules. */
struct FxInsertTap
{
    virtual ~FxInsertTap() = default;
    virtual void processPoint (int point, float* const* channels, int numChannels, int numSamples) noexcept = 0;
};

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
    /** Tempo-synced effects (Tremolo) follow this BPM. Audio thread, every block. */
    virtual void setHostTempo (double) noexcept {}
    /** The guitar's per-sample level before the volume pedal (max |sample| over the input
        channels) for the next process call only, numSamples long: it keys the amp's input gate,
        so a pedal swell or a half-down pedal does not close it. Unset, the input is the key. */
    virtual void setGateKey (const float*) noexcept {}
    /** process() with user plugins at their insert points. A stack without fixed points (a
        bus, an output, a test chain) runs every point after itself, in point order. */
    virtual void processWithInserts (float* const* channels, int numChannels, int numSamples,
                                     FxInsertTap* inserts) noexcept
    {
        process (channels, numChannels, numSamples);
        if (inserts != nullptr)
            for (int point = 0; point < kInsertPointCount; ++point)
                inserts->processPoint (point, channels, numChannels, numSamples);
    }
};
} // namespace lm
