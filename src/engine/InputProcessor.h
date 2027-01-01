#pragma once

#include <array>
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

/** The chord last played on a keyboard for a track's Vocoder. It stays once the keys are let go, until
    the next one; `serial` moves with every change. */
constexpr int kMaxPlayedNotes = 6;
struct PlayedChord
{
    std::array<uint8_t, kMaxPlayedNotes> notes {};
    int count = 0;
    uint32_t serial = 0;
};

/** Real-time insert for a track, group bus, or physical output pair.

    The looper's input chain is one (audio tracks record its output); an instrument track has one
    of its own, which what it monitors, records and rings out with goes through (docs/INPUT-FX.md).

    prepare() is called on the message thread before the chain is swapped in (and again
    whenever the device restarts). process() runs on the audio thread and must obey the
    engine's real-time rules (no allocation, locks, logging or I/O). */
struct InputProcessor
{
    virtual ~InputProcessor() = default;
    virtual void prepare (double sampleRate, int maxBlock) = 0;
    virtual void process (float* const* channels, int numChannels, int numSamples) noexcept = 0;
    /** Message thread, never while process() can run: from silence again, with the settings it has, so
        that the same input gives the same output (an offline render through a plugin instance that
        rendered before). `offline`: it need not keep up with real time. */
    virtual void restart (double sampleRate, int maxBlock, bool /*offline*/) { prepare (sampleRate, maxBlock); }
    /** What it produced was not audio (a plugin that blew up): silenced or passed through since. */
    virtual bool failed() const noexcept { return false; }
    virtual int latencySamples() const noexcept = 0;
    /** The delay the signal has through it right now (audio thread): latencySamples() unless
        part of that latency is switched out of the path (MixerFxStack: an Amp that is off).
        A take recorded through the chain is placed by this (Engine::recordLatencyFor). */
    virtual int signalLatencySamples() const noexcept { return latencySamples(); }
    virtual bool toggleEffect (FxType) noexcept { return false; }
    /** Tempo-synced effects (Tremolo) follow this BPM. Audio thread, every block. */
    virtual void setHostTempo (double) noexcept {}
    /** The guitar's per-sample level before the volume pedal (max |sample| over the input
        channels) for the next process call only, numSamples long: it keys the amp's input gate,
        so a pedal swell or a half-down pedal does not close it. Unset, the input is the key. */
    virtual void setGateKey (const float*) noexcept {}
    /** The notes a Vocoder plays (its Keys choice). Audio thread, before process(). */
    virtual void setPlayedChord (const PlayedChord&) noexcept {}
    /** Audio thread: how far an instrument track's live FX have rung out since something was last
        heard through them (Engine::drainTrackFx). Kept here because scenes share the processors. */
    struct Drain
    {
        int64_t left = 0;     // samples they still run on for, at most
        int64_t quiet = 0;    // samples of silence so far
        int64_t ranAt = -1;   // the engine clock they last ran at
    } drain;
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
