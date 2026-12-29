// Frozen replay (EngineFreeze.cpp): a replayed loop plays a wet render of itself made off the
// audio thread instead of running its replay rack live.

#include "TestRig.h"
#include "ToneRig.h"
#include "engine/LoopRegion.h"
#include "model/FxPresets.h"

#include <cmath>

namespace
{
using namespace lmtest;

const FxStackConfig& leadStack()
{
    for (const auto& preset : FxPresets::factory())
        if (preset.name == "Lead")   // amp, cab, delay, room and reverb: tails that wrap the seam
            return preset.stack;
    return FxPresets::factory().front().stack;
}

/** A rig playing a 1.25 s DI loop on track 0 through `stack`, monitoring off, input silent.
    Track 0 is an instrument track (a silent one): only those replay their loops through a rack
    (an audio track's loop carries its sound and never freezes, docs/INPUT-FX.md). */
struct LoopRig
{
    explicit LoopRig (bool freeze) : r (48000.0, 20.0, 0, 4, false, freeze)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.run (64);
        r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
        auto chain = std::make_unique<MixerFxStack> (leadStack());
        stack = chain.get();
        r.engine->setTrackChain (0, std::move (chain));
        loop = tonerig::diGuitar (48000.0, -8.0f);
        loop.resize (60000);
        const float* p[1] = { loop.data() };
        r.engine->installsDryClips = true;   // the replay rack, as before project format 4
        r.engine->installClip (0, 0, p, 1, (int64_t) loop.size());
        r.run (64);
        r.post (Command::Type::Launch, 0, 0);
        r.run (64);
    }

    /** Run `seconds` and return the left output. */
    std::vector<float> capture (double seconds)
    {
        std::vector<float> out;
        r.onBlock = [this, &out] (int n) { out.insert (out.end(), r.out[0].begin(), r.out[0].begin() + n); };
        r.run ((int64_t) (seconds * r.sr));
        r.onBlock = nullptr;
        return out;
    }

    /** Run until the loop plays frozen (or `seconds` pass). */
    bool runUntilFrozen (double seconds)
    {
        for (int64_t done = 0; done < (int64_t) (seconds * r.sr); done += 64)
        {
            r.block (64);
            if (r.engine->isReplayFrozen (0))
                return true;
        }
        return false;
    }

    Rig r;
    MixerFxStack* stack = nullptr;
    std::vector<float> loop;
};

double rmsDb (const std::vector<float>& x)
{
    double sum = 0.0;
    for (auto v : x)
        sum += (double) v * v;
    return 10.0 * std::log10 (std::max (1.0e-30, sum / (double) std::max<size_t> (1, x.size())));
}

/** A replay plugin set that does nothing: the track must never freeze. */
struct NullInserts final : FxInserts
{
    void prepare (double, int) override {}
    void processPoint (int, float* const*, int, int) noexcept override {}
    int latencySamples() const noexcept override { return 0; }
};

class FreezeTest : public juce::UnitTest
{
public:
    FreezeTest() : juce::UnitTest ("Freeze", "Engine") {}

    void runTest() override
    {
        beginTest ("a replayed loop freezes, and the frozen output matches the live rack once the seam is steady");
        {
            LoopRig live (false), frozen (true);
            expect (frozen.runUntilFrozen (3.0), "the loop never froze");
            live.r.run (frozen.r.clock - live.r.clock);
            expectEquals (live.r.clock, frozen.r.clock);
            expect (! live.r.engine->isReplayFrozen (0));
            expectEquals ((int) frozen.r.engine->freezeRenderCount(), 1);

            // 12 s in: the live rack's tails have wrapped the seam as often as the render's pre-roll
            live.r.run ((int64_t) (12.0 * 48000.0));
            frozen.r.run ((int64_t) (12.0 * 48000.0));
            const auto a = live.capture (2.5);
            const auto b = frozen.capture (2.5);
            std::vector<float> diff (a.size());
            float peakDiff = 0.0f;
            for (size_t i = 0; i < a.size(); ++i)
            {
                diff[i] = b[i] - a[i];
                peakDiff = std::max (peakDiff, std::abs (diff[i]));
            }
            const auto signal = rmsDb (a), error = rmsDb (diff);
            logMessage ("live " + juce::String (signal, 1) + " dBFS, frozen - live " + juce::String (error, 1)
                        + " dBFS, peak difference " + juce::String (peakDiff, 5));
            expectGreaterThan (signal, -40.0, "the loop is not playing");
            expectLessThan (error - signal, -50.0, "the frozen render does not match the live rack");
            expect (frozen.r.engine->isReplayFrozen (0));
            expectEquals (frozen.r.callbackAllocations, 0LL);
            expectEquals (live.r.callbackAllocations, 0LL);

            // one loop's render (stereo floats), nothing else held
            const auto expected = 2 * frozen.loop.size() * sizeof (float);
            expectEquals ((juce::int64) frozen.r.engine->frozenBytes(), (juce::int64) expected);
        }

        beginTest ("turning a knob plays the live rack at once; it re-freezes after the knob rests");
        {
            LoopRig f (true);
            expect (f.runUntilFrozen (3.0));
            const auto renders = f.r.engine->freezeRenderCount();
            for (int step = 0; step < 10; ++step)   // a 0.5 s knob turn
            {
                expect (f.stack->setEffectParameter (FxType::Reverb, 0, 0.3f + 0.04f * (float) step));
                f.r.run (2400);
                expect (! f.r.engine->isReplayFrozen (0), "frozen while the knob moves");
            }
            expectEquals ((int) f.r.engine->freezeRenderCount(), (int) renders, "rendered while the knob moved");
            expect (f.runUntilFrozen (2.0), "did not re-freeze");
            expectEquals ((int) f.r.engine->freezeRenderCount(), (int) renders + 1);
            expectEquals (f.r.callbackAllocations, 0LL);
        }

        beginTest ("overdub, undo and a loop-region edit each re-freeze; clear releases the render");
        {
            LoopRig f (true);
            expect (f.runUntilFrozen (3.0));
            auto renders = f.r.engine->freezeRenderCount();

            // overdub one pass of a new line
            f.r.source = [] (int64_t clock, int) { return 0.1f * (float) std::sin ((double) clock * 0.05); };
            f.r.cycle (0, 0);
            f.r.run (64);
            expect (f.r.state (0, 0) == ClipState::Overdubbing);
            f.r.run (60000);
            expect (! f.r.engine->isReplayFrozen (0), "frozen while overdubbing");
            f.r.cycle (0, 0);
            f.r.source = [] (int64_t, int) { return 0.0f; };
            f.r.run (64);
            expect (f.r.state (0, 0) == ClipState::Playing);
            expect (f.runUntilFrozen (3.0), "no re-freeze after the overdub");
            expectGreaterThan ((int) f.r.engine->freezeRenderCount(), (int) renders);
            renders = f.r.engine->freezeRenderCount();

            f.r.post (Command::Type::Undo, 0, 0);
            f.r.run (2048);
            expect (! f.r.engine->isReplayFrozen (0), "still frozen after undo");
            expect (f.runUntilFrozen (3.0), "no re-freeze after the undo");
            expectGreaterThan ((int) f.r.engine->freezeRenderCount(), (int) renders);
            renders = f.r.engine->freezeRenderCount();

            LoopRegionSession session;
            juce::String error;
            expect (session.begin (*f.r.engine, 0, 0, error), error);
            LoopRegionEdit e;
            e.slip = 1234;
            expect (session.apply (*f.r.engine, e, error), error);
            f.r.run (2048);
            expect (! f.r.engine->isReplayFrozen (0), "still frozen after a region edit");
            expect (f.runUntilFrozen (3.0), "no re-freeze after the region edit");
            expectGreaterThan ((int) f.r.engine->freezeRenderCount(), (int) renders);
            expectLessThan ((juce::int64) f.r.engine->frozenBytes(), (juce::int64) (3 * 2 * f.loop.size() * sizeof (float)) + 1);

            f.r.post (Command::Type::Clear, 0, 0);
            f.r.run (4096);
            expectEquals ((juce::int64) f.r.engine->frozenBytes(), (juce::int64) 0, "render not released on clear");
            expect (! f.r.engine->isReplayFrozen (0));
            expectEquals (f.r.callbackAllocations, 0LL);
        }

        beginTest ("stopping the loop releases its render; a dry track and a track with replay plugins never freeze");
        {
            LoopRig f (true);
            expect (f.runUntilFrozen (3.0));
            f.r.post (Command::Type::StopTrack, 0, 0);
            f.r.run (4096);
            expectEquals ((juce::int64) f.r.engine->frozenBytes(), (juce::int64) 0);

            LoopRig dry (true);
            dry.r.engine->setTrackChain (0, std::make_unique<MixerFxStack> (trackChain()));   // every slot off
            expect (! dry.runUntilFrozen (2.0));

            LoopRig plugins (true);
            plugins.r.engine->setTrackInserts (0, std::make_unique<NullInserts>(), std::make_unique<NullInserts>());
            expect (! plugins.runUntilFrozen (2.0), "froze a track with replay plugin inserts");
            expectEquals ((int) plugins.r.engine->freezeRenderCount(), 0);
        }
    }
};

FreezeTest freezeTest;
} // namespace
