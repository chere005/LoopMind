#pragma once

#include "AllocGuard.h"
#include "engine/Engine.h"
#include "instruments/Instrument.h"

#include <functional>
#include <memory>
#include <vector>

namespace lmtest
{
using namespace lm;

/** An instrument that plays a test signal instead of notes: `signal (n)` for the n-th sample
    it renders, on both channels, with no trim and no ceiling. A track with it in its slot is an
    instrument track: it records the signal before its effects and has a chain, a replay rack
    and Live FX / Replay FX of its own (an audio track has none: docs/INPUT-FX.md). */
struct SignalInstrument final : Instrument
{
    explicit SignalInstrument (std::function<float (int64_t)> s)
        : Instrument (InstrumentPresets::defaultIndex()), signal (std::move (s)) {}
    explicit SignalInstrument (float level) : SignalInstrument ([level] (int64_t) { return level; }) {}

    void prepare (double, int) override {}
    void process (float* const* channels, int numChannels, int numSamples) noexcept override
    {
        // a signal that never ends is not a note ringing out: struck anew all the time, it is
        // never recorded on past a loop's end (the instrument tail, Engine::armTail)
        countNoteOn();
        for (int i = 0; i < numSamples; ++i)
        {
            const auto value = signal (rendered++);
            for (int c = 0; c < numChannels; ++c)
                channels[c][i] = value;
        }
    }
    int activeVoices() const noexcept override { return 0; }
    void panic() noexcept override {}

    std::function<float (int64_t)> signal;
    int64_t rendered = 0;

protected:
    void noteOn (int, float) noexcept override {}
    void noteOff (int) noexcept override {}
    void sustainChanged (bool) noexcept override {}
    void renderBlock (float*, float*, int) noexcept override {}
};

/** Drives an Engine with simulated audio callbacks. The default input is a sample-index
    ramp: the input sample that arrives at engine clock c has value (c + 1), identical on
    every channel, so recorded content identifies its arrival time exactly. Every process()
    call runs inside an allocation guard. */
struct Rig
{
    explicit Rig (double sampleRate = 48000.0, double maxClipSeconds = 20.0, int poolBuffers = 0, int tracks = 4,
                  bool limiter = false, bool freeze = true, float headroomDb = 0.0f, float liveLiftDb = 0.0f,
                  bool exactCaptures = true)
        : sr (sampleRate)
    {
        EngineConfig cfg;
        cfg.maxClipSeconds = maxClipSeconds;
        cfg.recordPoolBuffers = poolBuffers;
        cfg.asyncPoolRefill = false;   // deterministic: service() refills the pool
        cfg.asyncFreeze = false;       // deterministic: service() renders loop freezes
        cfg.freezeReplay = freeze;
        cfg.outputLimiter = limiter;   // sample counters pass through the outputs unchanged
        cfg.outputHeadroomDb = headroomDb;   // 0: levels exact (the app trims by EngineConfig's default)
        cfg.liveMonitorLiftDb = liveLiftDb;  // 0: the live monitor exact (the app lifts it slightly)
        // Fixtures compare every captured sample with the counter that was fed in, so an audio take's
        // edge fades are off here. The app has them on: AudioLoopClicks and PianoLoopClicks run with
        // them (exactCaptures false) and assert that nothing ever jumps.
        cfg.captureDeclick = ! exactCaptures;
        engine = std::make_unique<Engine> (cfg);
        engine->prepare (sr, 4096, numIn, numOut);
        // The fixtures written for 1.1.0 reach overdub with a press on a playing loop: they run
        // in press mode OVERDUB (that cycle, unchanged). The app starts in MUTE (the engine's
        // default); the press-to-mute tests (EngineTests "PressToMute") switch back to it.
        engine->setPressMode (PressMode::Overdub);
        for (int t = 0; t < kMaxTracks; ++t)
            engine->trackParams (t).inputChannel.store (0);
        // Use an explicit grid so multi-track fixtures are independent of the app's starting layout.
        post (Command::Type::SetGridSize, tracks, kDefaultSceneCount);
        // the first callback after a (re)start drops queued MIDI as stale: start the "device" now
        engine->process (nullptr, 0, nullptr, 0, 0, nullptr);
        engine->service();
        in.assign ((size_t) numIn, std::vector<float> (8192, 0.0f));
        out.assign ((size_t) numOut, std::vector<float> (8192, 0.0f));
        source = [] (int64_t clock, int) { return (float) (clock + 1); };
    }

    // ---- driving
    void block (int n, const juce::MidiBuffer* midi = nullptr)
    {
        for (int c = 0; c < numIn; ++c)
            for (int i = 0; i < n; ++i)
                in[(size_t) c][(size_t) i] = source (clock + i, c);

        const float* ins[8] {};
        float* outs[8] {};
        for (int c = 0; c < numIn; ++c)  ins[c] = in[(size_t) c].data();
        for (int c = 0; c < numOut; ++c) outs[c] = out[(size_t) c].data();

        const auto before = allocguard::count();
        {
            allocguard::Scope guard;
            engine->process (ins, numIn, outs, numOut, n, midi);
        }
        callbackAllocations += allocguard::count() - before;

        if (autoService)
            engine->service(); // message-thread housekeeping between callbacks (outside the guard)

        const auto& ts = engine->transport();
        if (ts.running.load() && ! wasRunning)
            transportStartClock = clock + n - ts.position.load();
        wasRunning = ts.running.load();
        clock += n;
        lastBlock = n;

        if (onBlock)
            onBlock (n);
    }

    /** Run `samples` samples with block sizes cycling through `sizes`. */
    void run (int64_t samples)
    {
        while (samples > 0)
        {
            const auto n = (int) std::min<int64_t> (samples, nextSize());
            block (n);
            samples -= n;
        }
    }

    /** Run until the transport position is exactly `target` (transport must be running). */
    void runTo (int64_t target)
    {
        while (pos() < target)
            block ((int) std::min<int64_t> (target - pos(), nextSize()));
    }

    int nextSize()
    {
        const auto n = sizes[(size_t) sizeIndex % sizes.size()];
        ++sizeIndex;
        return n;
    }

    // ---- commands (applied at the next block start)
    void post (Command::Type type, int track = 0, int scene = 0, int64_t i64 = 0, double value = 0.0, int channels = 1)
    {
        Command c;
        c.type = type;
        c.track = track;
        c.scene = scene;
        c.i64 = i64;
        c.value = value;
        c.channels = channels;
        engine->post (c);
    }

    void cycle (int t, int s)  { post (Command::Type::Cycle, t, s); }

    /** Post + apply immediately with a 1-sample block (keeps the rest of the timing exact). */
    void cycleNow (int t, int s) { cycle (t, s); block (1); }

    // ---- inspection
    int64_t pos() const              { return engine->transport().position.load(); }
    const SlotStatus& slot (int t, int s) const { return engine->slotStatus (t, s); }
    ClipState state (int t, int s) const        { return slot (t, s).getState(); }
    int64_t length (int t, int s) const         { return slot (t, s).length.load(); }
    int64_t anchor (int t, int s) const         { return slot (t, s).anchor.load(); }
    float sample (int t, int s, int64_t idx, int ch = 0) const
    {
        auto* a = slot (t, s).audio.load();
        return a->channel (ch)[idx];
    }
    std::vector<float> copyClip (int t, int s, int ch = 0) const
    {
        auto* a = slot (t, s).audio.load();
        const auto len = length (t, s);
        return std::vector<float> (a->channel (ch), a->channel (ch) + len);
    }
    /** Clock at which transport position p happened. */
    int64_t clockAt (int64_t p) const  { return transportStartClock + p; }
    /** Value the default ramp source delivered at transport position p. */
    float rampAt (int64_t p) const     { return (float) (clockAt (p) + 1); }

    double sr;
    int numIn = 2, numOut = 2;
    std::unique_ptr<Engine> engine;
    std::vector<std::vector<float>> in, out;
    std::function<float (int64_t clock, int channel)> source;
    std::function<void (int n)> onBlock;
    std::vector<int> sizes { 64 };
    size_t sizeIndex = 0;
    int64_t clock = 0;
    int64_t transportStartClock = 0;
    bool wasRunning = false;
    bool autoService = true;
    int lastBlock = 0;
    long long callbackAllocations = 0;
};
} // namespace lmtest
