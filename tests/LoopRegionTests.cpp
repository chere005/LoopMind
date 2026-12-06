// Loop-region editor: slip / trim / seam crossfade, undo, project round trip. Every engine
// callback runs under the allocation guard (TestRig.h).

#include "TestRig.h"
#include "engine/LoopRegion.h"
#include "model/Project.h"

#include <cmath>

using namespace lm;
using namespace lmtest;

namespace
{
std::vector<float> ramp (int64_t n, float scale = 1.0f)
{
    std::vector<float> v ((size_t) n);
    for (int64_t i = 0; i < n; ++i)
        v[(size_t) i] = (float) (i + 1) * scale;
    return v;
}

std::vector<float> sine (int64_t n, double period, float amplitude = 0.5f)
{
    std::vector<float> v ((size_t) n);
    for (int64_t i = 0; i < n; ++i)
        v[(size_t) i] = amplitude * (float) std::sin (juce::MathConstants<double>::twoPi * (double) i / period);
    return v;
}

void quiet (Rig& r)
{
    r.source = [] (int64_t, int) { return 0.0f; };
    for (int t = 0; t < kMaxTracks; ++t)
        r.engine->trackParams (t).monitor.store (false);
    r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
    r.run (64);
}

void install (Rig& r, int t, int s, const std::vector<float>& data)
{
    const float* p[1] = { data.data() };
    r.engine->installClip (t, s, p, 1, (int64_t) data.size());
    r.run (64);
}

float maxStep (const std::vector<float>& x, bool wrap)
{
    float m = 0.0f;
    for (size_t i = 1; i < x.size(); ++i)
        m = std::max (m, std::abs (x[i] - x[i - 1]));
    if (wrap && x.size() > 1)
        m = std::max (m, std::abs (x.front() - x.back()));
    return m;
}

float seamStep (const std::vector<float>& x)
{
    return std::abs (x.front() - x.back());
}
} // namespace

class LoopRegionTest final : public juce::UnitTest
{
public:
    LoopRegionTest() : juce::UnitTest ("LoopRegion", "LoopMind") {}

    void runTest() override
    {
        beginTest ("slip rotates the content by exactly N samples (both ways)");
        {
            const auto src = ramp (1000);
            for (const int64_t slip : { 0, 1, 37, 999, -1, -250, 2500 })
            {
                LoopRegionEdit e;
                e.slip = slip;
                std::vector<float> out (1000);
                LoopRegion::renderEdit (src.data(), 1000, e, out.data());
                int bad = 0;
                for (int64_t i = 0; i < 1000; ++i)
                    if (out[(size_t) i] != src[(size_t) LoopRegion::wrap (i - slip, 1000)])
                        ++bad;
                expectEquals (bad, 0);
            }
        }

        beginTest ("seam crossfade removes the discontinuity at the loop point");
        {
            // a sawtooth loop jumps from ~1 back to 0 at its seam; no audio exists past it
            std::vector<float> saw (4800);
            for (size_t i = 0; i < saw.size(); ++i)
                saw[i] = (float) i / (float) saw.size();
            LoopRegionEdit plain;
            std::vector<float> out (saw.size());
            LoopRegion::renderEdit (saw.data(), (int64_t) saw.size(), plain, out.data());
            expectGreaterThan (seamStep (out), 0.99f);

            LoopRegionEdit faded;
            faded.seamFade = 480;   // 10 ms
            LoopRegion::renderEdit (saw.data(), (int64_t) saw.size(), faded, out.data());
            expectLessThan (maxStep (out, true), 0.01f);
            expectEquals (out[2400], saw[2400]);   // only the seam region changes

            // a trimmed take crossfades with the real audio past its new end: no dip at all
            const auto wave = sine (10000, 300.7);
            LoopRegionEdit trimmed;
            trimmed.trimEnd = 1000;
            std::vector<float> cut (9000);
            LoopRegion::renderEdit (wave.data(), 10000, trimmed, cut.data());
            expectGreaterThan (seamStep (cut), 0.05f);
            trimmed.seamFade = 480;
            LoopRegion::renderEdit (wave.data(), 10000, trimmed, cut.data());
            const auto slope = 0.5f * juce::MathConstants<float>::twoPi / 300.7f;
            expectLessThan (maxStep (cut, true), slope * 1.6f);
            float minPeak = 1.0f;   // the level never dips around the seam
            for (int64_t i = 0; i < 480; i += 80)
                minPeak = std::min (minPeak, std::abs (cut[(size_t) i]) + std::abs (cut[(size_t) i + 75]));
            expectGreaterThan (minPeak, 0.1f);

            // trimmed at the start only: the pre-roll before the new start is used
            LoopRegionEdit front;
            front.trimStart = 1000;
            front.seamFade = 480;
            LoopRegion::renderEdit (wave.data(), 10000, front, cut.data());
            expectLessThan (maxStep (cut, true), slope * 1.6f);
        }

        beginTest ("zero crossings and FX changes follow the edit");
        {
            std::vector<float> steps (100);   // sign changes at 10, 20, 30, ...
            for (size_t i = 0; i < steps.size(); ++i)
                steps[i] = (i / 10) % 2 == 0 ? 1.0f : -1.0f;
            const auto* wave = steps.data();
            const auto z = LoopRegion::nearestZeroCrossing (wave, 100, 47, 10, 1);
            expectEquals ((juce::int64) z, (juce::int64) 50);
            expectEquals ((juce::int64) LoopRegion::nearestZeroCrossing (wave, 100, 47, 10, -1), (juce::int64) 40);
            expectEquals ((juce::int64) LoopRegion::nearestZeroCrossing (wave, 100, 47, 10, 0), (juce::int64) 50);

            FxAutomation src;
            FxState a, b;
            b.count = 1;
            src.points[0] = { 0, a };
            src.points[1] = { 400, b };
            src.count = 2;
            auto out = std::make_unique<FxAutomation>();
            LoopRegion::remapFxAutomation (src, { { 100, 1000 } }, 200, *out);
            // loop [100, 1000) slipped by 200: new 0 plays source 800 (state b); b starts at 500
            expectEquals (out->count, 3);
            expect (out->points[0].sample == 0 && out->points[0].state == b);
            expect (out->points[1].sample == 200 && out->points[1].state == a);
            expect (out->points[2].sample == 500 && out->points[2].state == b);
        }

        beginTest ("the engine swaps in a slipped loop; undo and redo restore it exactly");
        {
            Rig r;
            quiet (r);
            const auto src = ramp (48000);
            install (r, 0, 0, src);
            r.post (Command::Type::Launch, 0, 0);
            r.run (4096);
            expect (r.state (0, 0) == ClipState::Playing);

            LoopRegionSession session;
            juce::String error;
            expect (session.begin (*r.engine, 0, 0, error), error);
            LoopRegionEdit e;
            e.slip = 1234;
            expect (session.apply (*r.engine, e, error), error);
            r.run (2048);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 48000);
            auto now = r.copyClip (0, 0);
            int bad = 0;
            for (int64_t i = 0; i < 48000; ++i)
                if (now[(size_t) i] != src[(size_t) LoopRegion::wrap (i - 1234, 48000)])
                    ++bad;
            expectEquals (bad, 0);
            expect (r.slot (0, 0).canUndo.load());
            expectEquals (r.engine->transport().regionSession.load(), session.id());

            // live audition: a second apply replaces the first; still one undo step
            e.slip = -700;
            expect (session.apply (*r.engine, e, error), error);
            r.run (2048);
            expectEquals (r.sample (0, 0, 48000 - 700), src[0]);

            r.post (Command::Type::Undo, 0, 0);
            r.run (2048);
            expect (r.copyClip (0, 0) == src);
            expect (r.engine->transport().regionUndone.load());
            expect (r.slot (0, 0).canRedo.load());
            r.post (Command::Type::Redo, 0, 0);
            r.run (2048);
            expectEquals (r.sample (0, 0, 48000 - 700), src[0]);
            expectEquals ((int) r.engine->transport().regionRejects.load(), 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("trimming the scene's first loop sets the scene length and BPM; undo puts them back");
        {
            Rig r;
            quiet (r);
            const auto src = ramp (96000);
            install (r, 0, 0, src);
            r.post (Command::Type::SetSceneLoop, 0, 0, 96000, 120.0);
            r.run (64);
            const auto& ts = r.engine->transport();
            expectEquals (ts.sceneMasterTrack[0].load(), 0);

            LoopRegionSession session;
            juce::String error;
            expect (session.begin (*r.engine, 0, 0, error), error);
            expect (session.canTrim(), session.trimUnavailableReason());
            LoopRegionEdit e;
            e.trimStart = 300;
            e.trimEnd = 700;
            expect (session.apply (*r.engine, e, error), error);
            r.run (256);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 95000);
            expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) 95000);
            expectWithinAbsoluteError (ts.sceneBpm[0].load(), 120.0 * 96000.0 / 95000.0, 1.0e-9);
            expectEquals (r.sample (0, 0, 0), src[300]);
            expectEquals (r.sample (0, 0, 94999), src[95299]);

            // the board's undo (hold A) restores the region instead of clearing the loop
            r.post (Command::Type::Select, 0, 0);
            r.post (Command::Type::Action, 0, 0, (int) Action::UndoTrack1);
            r.run (256);
            expect (r.state (0, 0) == ClipState::Stopped);
            expect (r.copyClip (0, 0) == src);
            expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) 96000);
            expectWithinAbsoluteError (ts.sceneBpm[0].load(), 120.0, 1.0e-9);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("phase-locked loops keep k x L; trimming the first loop re-cuts them, cancel puts all back");
        {
            Rig r;
            quiet (r);
            const int64_t L = 48000;
            const auto master = ramp (L);
            const auto locked = ramp (2 * L, -1.0f);
            const auto single = ramp (L, 0.5f);
            install (r, 0, 0, master);
            install (r, 1, 0, locked);
            install (r, 2, 0, single);
            r.post (Command::Type::SetSceneLoop, 0, 0, L, 100.0);
            r.run (64);
            const auto& ts = r.engine->transport();

            // a phase-locked clip can slip but never change length
            {
                LoopRegionSession s1;
                juce::String error;
                expect (s1.begin (*r.engine, 1, 0, error), error);
                expect (! s1.canTrim());
                LoopRegionEdit e;
                e.trimStart = 500;
                e.trimEnd = 500;
                e.slip = 100;
                expect (s1.apply (*r.engine, e, error), error);
                r.run (256);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) (2 * L));
                expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) L);
                expectEquals (r.sample (1, 0, 100), locked[0]);
                r.post (Command::Type::Undo, 1, 0);
                r.run (256);
                expect (r.copyClip (1, 0) == locked);

                LoopRegionSession s2;   // a 1 x L clip that did not set the scene loop
                expect (s2.begin (*r.engine, 2, 0, error), error);
                expect (! s2.canTrim());
                expect (s2.trimUnavailableReason().contains ("first loop"));
            }

            LoopRegionSession session;
            juce::String error;
            expect (session.begin (*r.engine, 0, 0, error), error);
            expect (session.canTrim());
            expectEquals (session.otherClipCount(), 2);
            LoopRegionEdit e;
            e.trimStart = 1000;
            e.trimEnd = 2000;
            expect (session.constrain (e).trimStart == 0);   // not without the warning accepted
            session.setRecutOthers (true);
            expect (session.apply (*r.engine, e, error), error);
            r.run (256);
            const auto L2 = L - 3000;
            expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) L2);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) L2);
            expectEquals ((juce::int64) r.length (1, 0), (juce::int64) (2 * L2));
            expectEquals ((juce::int64) r.length (2, 0), (juce::int64) L2);
            // every loop of the phase-locked clip keeps the same part (away from the declicked joins)
            expectEquals (r.sample (1, 0, 5000), locked[(size_t) (1000 + 5000)]);
            expectEquals (r.sample (1, 0, L2 + 5000), locked[(size_t) (L + 1000 + 5000)]);
            expectEquals (r.sample (2, 0, 7000), single[(size_t) (1000 + 7000)]);

            // undo from another member of the edit restores the whole scene
            r.post (Command::Type::Undo, 1, 0);
            r.run (256);
            expect (r.copyClip (0, 0) == master);
            expect (r.copyClip (1, 0) == locked);
            expect (r.copyClip (2, 0) == single);
            expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) L);

            // cancel: a new session, then revert
            LoopRegionSession again;
            expect (again.begin (*r.engine, 0, 0, error), error);
            again.setRecutOthers (true);
            expect (again.apply (*r.engine, e, error), error);
            r.run (256);
            expectEquals ((juce::int64) r.length (1, 0), (juce::int64) (2 * L2));
            again.revert (*r.engine);
            r.run (256);
            expect (r.copyClip (0, 0) == master);
            expect (r.copyClip (1, 0) == locked);
            expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) L);
            expectEquals (ts.regionSession.load(), (uint64_t) 0);
            expect (! r.slot (0, 0).canUndo.load() && ! r.slot (0, 0).canRedo.load());
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("seam crossfade in the engine; an overdub after the edit is undone on its own");
        {
            Rig r;
            quiet (r);
            std::vector<float> saw (24000);
            for (size_t i = 0; i < saw.size(); ++i)
                saw[i] = 0.5f * (float) i / (float) saw.size();
            install (r, 0, 0, saw);
            r.post (Command::Type::Launch, 0, 0);
            r.run (1024);

            LoopRegionSession session;
            juce::String error;
            expect (session.begin (*r.engine, 0, 0, error), error);
            LoopRegionEdit e;
            e.seamFade = 240;
            expect (session.apply (*r.engine, e, error), error);
            r.run (1024);
            const auto edited = r.copyClip (0, 0);
            expectGreaterThan (seamStep (saw), 0.49f);
            expectLessThan (maxStep (edited, true), 0.01f);

            // overdub one layer, then undo: the layer goes, the region fix stays
            r.source = [] (int64_t, int) { return 0.25f; };
            r.cycle (0, 0);
            r.run (5000);
            expect (r.state (0, 0) == ClipState::Overdubbing);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.cycle (0, 0);
            r.run (5000);
            expect (r.state (0, 0) == ClipState::Playing);
            expect (r.copyClip (0, 0) != edited);
            r.post (Command::Type::Undo, 0, 0);
            r.run (5000);
            expect (r.copyClip (0, 0) == edited);
            expectEquals (r.engine->transport().regionSession.load(), (uint64_t) 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("the swap into the playing loop is click-free and allocation-free");
        {
            Rig r;
            quiet (r);
            r.sizes = { 64, 128, 37, 512 };
            const double period = 480.0;   // 100 Hz
            const auto wave = sine (48000, period);
            install (r, 0, 0, wave);
            r.post (Command::Type::Launch, 0, 0);
            r.run (8192);

            std::vector<float> heard;
            r.onBlock = [&r, &heard] (int n) { heard.insert (heard.end(), r.out[0].begin(), r.out[0].begin() + n); };
            LoopRegionSession session;
            juce::String error;
            expect (session.begin (*r.engine, 0, 0, error), error);
            for (int k = 1; k <= 6; ++k)
            {
                LoopRegionEdit e;
                e.slip = (int64_t) (period / 2.0) * k + 7 * k;   // half a period: an inverted wave
                expect (session.apply (*r.engine, e, error), error);
                r.run (2000);
            }
            r.post (Command::Type::Undo, 0, 0);
            r.run (4000);
            r.onBlock = nullptr;
            const auto slope = 0.5f * juce::MathConstants<float>::twoPi / (float) period;
            expectLessThan (maxStep (heard, false), slope + 1.2f / (float) (0.01 * r.sr));
            expect (r.copyClip (0, 0) == wave);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a saved project keeps the edit (the edited audio is the clip)");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindRegion_" + juce::Uuid().toString());
            const auto src = ramp (60000, 1.0e-5f);
            std::vector<float> expected;
            {
                Rig r;
                quiet (r);
                install (r, 1, 2, src);
                r.post (Command::Type::SetSceneLoop, 0, 2, 60000, 90.0);
                r.run (64);
                LoopRegionSession session;
                juce::String error;
                expect (session.begin (*r.engine, 1, 2, error), error);
                LoopRegionEdit e;
                e.trimEnd = 4000;
                e.slip = 333;
                e.seamFade = 96;
                expect (session.apply (*r.engine, e, error), error);
                r.run (256);
                expected = r.copyClip (1, 2);
                expectEquals ((juce::int64) expected.size(), (juce::int64) 56000);

                ProjectInfo info;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            }
            {
                Rig r (48000.0, 20.0, 0, kDefaultTrackCount);
                ProjectInfo loaded;
                juce::String error;
                expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
                r.run (64);
                expect (r.copyClip (1, 2) == expected);
                const auto& ts = r.engine->transport();
                expectEquals ((juce::int64) ts.sceneLength[2].load(), (juce::int64) 56000);
                expectWithinAbsoluteError (ts.sceneBpm[2].load(), 90.0 * 60000.0 / 56000.0, 1.0e-6);
                expectEquals (ts.sceneMasterTrack[2].load(), 1);

                LoopRegionSession session;   // and it is still the scene's trimmable first loop
                expect (session.begin (*r.engine, 1, 2, error), error);
                expect (session.canTrim(), session.trimUnavailableReason());
            }
            folder.deleteRecursively();
        }
    }
};

static LoopRegionTest loopRegionTest;
