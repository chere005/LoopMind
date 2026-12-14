#pragma once

#include "AllocGuard.h"
#include "engine/Engine.h"
#include "instruments/Instrument.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace lmtest
{
using namespace lm;

/** An instrument that plays a test signal instead of notes: `signal (n)` for the n-th sample
    it renders, on both channels, with no trim and no ceiling. A track with it in its slot is an
    instrument track: it records the signal before its effects and has a chain, a replay rack
    and Live FX / Replay FX of its own (an audio track has none: docs/INPUT-FX.md).
    Like a real instrument it counts a note-on only when one is sent to it (strike(), as the
    KeyboardHub does): until then its signal is the ringing of what was played before, which
    the engine records on past a loop's end (the instrument tail, Engine::armTail). */
struct SignalInstrument final : Instrument
{
    explicit SignalInstrument (std::function<float (int64_t)> s)
        : Instrument (InstrumentPresets::defaultIndex()), signal (std::move (s)) {}
    explicit SignalInstrument (float level) : SignalInstrument ([level] (int64_t) { return level; }) {}

    void prepare (double, int) override {}
    void process (float* const* channels, int numChannels, int numSamples) noexcept override
    {
        for (int i = 0; i < numSamples; ++i)
        {
            const auto value = signal (rendered++);
            for (int c = 0; c < numChannels; ++c)
                channels[c][i] = value;
        }
    }
    int activeVoices() const noexcept override { return 0; }
    void panic() noexcept override {}
    /** A new note reaches the instrument (audio thread, or between callbacks in a test). */
    void strike() noexcept { countNoteOn(); }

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
    call runs inside an allocation guard.

    The engine fades every loop at its edges, as in the app (Engine::kLoopDeclickSeconds): a
    take fades in and what arrives just past its loop end is folded, fading out, into its
    start; an overdub fades in and out; playback starts and stops on a crossfade. The gains
    are fixed, so fixtures compute them (fadeIn, fadeOut, takeSample, instrumentTake) and
    still compare every sample. */
struct Rig
{
    explicit Rig (double sampleRate = 48000.0, double maxClipSeconds = 20.0, int poolBuffers = 0, int tracks = 4,
                  bool limiter = false, bool freeze = true, float headroomDb = 0.0f, float liveLiftDb = 0.0f)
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
    // ---- the loop fades, as the engine computes them (Engine::renderTrack)
    /** Samples of one fade (5 ms). */
    int64_t declick() const { return std::max<int64_t> (1, std::lround (Engine::kLoopDeclickSeconds * sr)); }
    /** Gain of the k-th sample (from 0) of a take or an overdub: it fades in, then stays at 1. */
    float fadeIn (int64_t k) const
    {
        const auto n = declick();
        return k < 0 ? 0.0f : k < n ? (float) (k + 1) / (float) (n + 1) : 1.0f;
    }
    /** Gain of the k-th sample (from 0) of a fade-out over `fade` samples: the input past a
        take's loop end as it is folded into the start, or the end of an overdub. 0 after it. */
    static float fadeOut (int64_t k, int64_t fade)
    {
        return k < 0 ? 1.0f : k < fade ? (float) (fade - k) / (float) (fade + 1) : 0.0f;
    }
    /** Gain of the k-th sample (from 0) a loop plays after it starts or changes under the
        playhead: the engine's running ramp, one step a sample. */
    float playFadeIn (int64_t k) const
    {
        const auto step = 1.0f / (float) declick();
        auto gain = 0.0f;
        for (int64_t i = 0; i <= k && gain < 1.0f; ++i)
            gain = std::min (1.0f, gain + step);
        return gain;
    }
    /** Gain of the k-th sample (from 0) of a loop that stopped or was replaced: it fades out
        from where it would have gone on. */
    float playFadeOut (int64_t k) const
    {
        const auto n = declick();
        return k < n ? (float) (n - 1 - k) / (float) n : 0.0f;   // the complement of playFadeIn
    }
    /** How many samples past its loop end a take of `length` folds into its start, and an
        overdub on it fades out over. */
    int64_t fadeLength (int64_t length) const { return std::min (declick(), length / 2); }
    /** Sample w of an audio take of `length` samples closed on its loop end, where in (i) is
        the input recorded for clip index i (also for i >= length: what arrived after the
        close) and the take started at index `start`: the fade-in from there, and at the loop
        start what is folded in from just past the end. */
    template <typename Input>
    float takeSample (int64_t w, int64_t length, Input&& in, int64_t start = 0) const
    {
        auto v = w < start ? 0.0f : in (w) * fadeIn (w - start);
        if (const auto fold = fadeLength (length); w < fold)
            v += in (length + w) * fadeOut (w, fold);
        return v;
    }
    /** The whole clip of an instrument take of `length` samples (closed on its loop end, no
        note struck after it) of a signal that never falls silent, in (i) as in takeSample:
        the fade-in, then the tail recorded on into the start for Engine::kTailMaxSeconds (at
        most the loop less a sample), which ends on its release (kTailReleaseSeconds). */
    template <typename Input>
    std::vector<float> instrumentTake (int64_t length, Input&& in) const
    {
        std::vector<float> clip ((size_t) length);
        for (int64_t w = 0; w < length; ++w)
            clip[(size_t) w] = in (w) * fadeIn (w);
        const auto tail = std::min (length - 1, (int64_t) std::llround (Engine::kTailMaxSeconds * sr));
        for (int64_t w = 0; w < tail; ++w)
            clip[(size_t) w] += in (length + w);
        const auto release = std::min (tail, (int64_t) std::lround (Engine::kTailReleaseSeconds * sr));
        for (int64_t j = 0; j < release; ++j)
        {
            const auto w = tail - 1 - j;   // newest first
            const auto x = (float) j / (float) release;
            const auto keep = x * x * (3.0f - 2.0f * x);
            clip[(size_t) w] -= in (length + w) * (1.0f - keep);
        }
        return clip;
    }
    /** Two samples that are the same value: equal, or apart only by the rounding of the last
        bits (a compiler may fuse a multiply and an add where the engine or the fixture does
        not). Never wide enough to hide a wrong gain: one step of a 5 ms fade is 4e-3. */
    static bool same (float got, float want)
    {
        return got == want || std::abs (got - want) <= 1.0e-6f * std::max (std::abs (got), std::abs (want));
    }
    static bool same (const std::vector<float>& got, const std::vector<float>& want)
    {
        if (got.size() != want.size())
            return false;
        for (size_t i = 0; i < got.size(); ++i)
            if (! same (got[i], want[i]))
                return false;
        return true;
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
