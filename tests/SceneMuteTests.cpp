// Per-scene mutes: every scene remembers which tracks it mutes (docs/DESIGN.md "Model").

#include "TestRig.h"
#include "model/LoopStack.h"
#include "model/Project.h"
#include "model/SceneMerge.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace
{
using namespace lmtest;

/** A quiet rig at exact levels: no live input, no limiter, the click off. */
struct MuteRig
{
    MuteRig() : r (48000.0, 20.0, 0, 4, false, true, 0.0f, 0.0f)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        ProjectIO::installTrackChains (*r.engine, info);
        r.block (16);
    }

    Engine& e() { return *r.engine; }
    bool muted (int t) { return e().trackParams (t).mute.load(); }

    void put (int track, int scene, float value, int64_t length = 4800)
    {
        std::vector<float> data ((size_t) length, value);
        const float* ptrs[] { data.data() };
        e().installClip (track, scene, ptrs, 1, length);
        r.block (16);
        e().service();
    }

    void settle (int64_t samples = 960)
    {
        r.run (samples);
        LoopStacks::service (e(), info, &flattened, &kept);
    }

    void launch (int scene)
    {
        r.post (Command::Type::StopAll);
        r.run (4800);
        r.post (Command::Type::LaunchScene, 0, scene);
        r.run (4800);
    }

    /** Average of output 1 over `samples`, after the loops have settled. */
    float heard (int64_t samples = 960)
    {
        r.run (9600);
        double sum = 0.0;
        for (int64_t done = 0; done < samples; done += 64)
        {
            r.block (64);
            for (int i = 0; i < 64; ++i)
                sum += r.out[0][(size_t) i];
        }
        return (float) (sum / (double) samples);
    }

    Rig r;
    ProjectInfo info;
    std::vector<std::pair<int, int>> flattened, kept;
};

juce::File tempProject (const juce::String& name)
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile ("LoopMindSceneMute-" + name + "-" + juce::String (juce::Random::getSystemRandom().nextInt()));
    f.deleteRecursively();
    return f;
}
} // namespace

//==============================================================================
class SceneMuteEngineTest : public juce::UnitTest
{
public:
    SceneMuteEngineTest() : juce::UnitTest ("SceneMuteEngine", "LoopMind") {}

    void runTest() override
    {
        beginTest ("a mute in scene A leaves scene B alone; switching scenes brings each scene's mutes back");
        {
            MuteRig m;
            m.put (0, 0, 0.2f);
            m.put (1, 0, 0.1f);
            m.put (0, 1, 0.4f);
            m.put (1, 1, 0.05f);
            m.launch (0);
            expectWithinAbsoluteError (m.heard(), 0.3f, 1.0e-4f);
            m.e().trackParams (0).mute.store (true);   // the mixer's M / the track header, in scene 1
            expectWithinAbsoluteError (m.heard(), 0.1f, 1.0e-4f);
            expect (m.e().sceneMuted (0, 0));
            expect (! m.e().sceneMuted (0, 1));

            m.launch (1);
            expect (! m.muted (0), "scene 2 never muted track 1");
            expectWithinAbsoluteError (m.heard(), 0.45f, 1.0e-4f);
            m.e().trackParams (1).mute.store (true);   // scene 2 mutes track 2 only
            expectWithinAbsoluteError (m.heard(), 0.4f, 1.0e-4f);

            m.launch (0);
            expect (m.muted (0) && ! m.muted (1), "scene 1: track 1 muted, track 2 not");
            expectWithinAbsoluteError (m.heard(), 0.1f, 1.0e-4f);
            m.launch (1);
            expect (! m.muted (0) && m.muted (1));
            expectWithinAbsoluteError (m.heard(), 0.4f, 1.0e-4f);
            expect (m.e().sceneMuteMask (0) == 1u && m.e().sceneMuteMask (1) == 2u);
            expectEquals (m.r.callbackAllocations, 0LL);
        }

        beginTest ("a queued scene's mutes land on its launch sample (the bar), with the 10 ms fade");
        {
            constexpr double sr = 48000.0;
            MuteRig m;
            m.r.sizes = { 128, 50 };
            m.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            m.r.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            const int64_t bar = 96000;
            m.put (0, 0, 1.0f, bar);
            m.put (0, 1, 2.0f, bar);
            m.e().setSceneMute (0, 1, true);   // scene 2 mutes track 1 (scene 1 is active: nothing heard changes)
            m.r.post (Command::Type::LaunchScene, 0, 0);
            m.r.run (2000);
            expect (! m.muted (0));
            m.r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            m.r.run (64);
            const auto& ts = m.e().transport();
            const auto pressAt = m.r.pos();
            m.r.post (Command::Type::LaunchScene, 0, 1);
            // every sample until well past the bar, and the mute each block ended with
            std::vector<std::pair<int64_t, float>> h;
            std::vector<std::pair<int64_t, bool>> mutedAfter;
            while (m.r.pos() < pressAt + bar + 4000)
            {
                const auto start = m.r.pos();
                m.r.block (m.r.nextSize());
                for (int i = 0; i < m.r.lastBlock; ++i)
                    h.push_back ({ start + i, m.r.out[0][(size_t) i] });
                mutedAfter.push_back ({ m.r.pos(), m.muted (0) });
            }
            expect (m.r.state (0, 1) == ClipState::Playing);
            const auto next = m.r.anchor (0, 1);   // scene 2's launch sample (the bar)
            expect (next > pressAt + 1000, "queued for the bar");
            expect (m.muted (0));
            expectEquals (ts.activeScene.load(), 1);
            int mutedEarly = 0;
            for (const auto& [end, muted] : mutedAfter)
                if (end <= next && muted) ++mutedEarly;
            expectEquals (mutedEarly, 0);
            const auto fade = (int64_t) std::llround (Engine::kMuteFadeSeconds * sr);
            int early = 0, late = 0;
            for (const auto& [p, v] : h)
            {
                if (p < next && std::abs (v - 1.0f) > 1.0e-5f) ++early;   // muted before its bar
                if (p >= next + fade + 2 && v != 0.0f) ++late;             // still heard after the fade
            }
            expectEquals (early, 0);
            expectEquals (late, 0);
            float mid = 0.0f;
            for (const auto& [p, v] : h)
                if (p == next + fade / 2) mid = v;
            expect (mid > 0.0f && mid < 1.5f, "the fade is under way halfway");
            expectEquals (m.r.callbackAllocations, 0LL);
        }

        beginTest ("a beat / bar-timed press mutes in the scene that asked for it");
        {
            MuteRig m;
            m.r.sizes = { 128, 50 };
            m.e().setPressMode (PressMode::Mute);
            m.e().setMuteTiming (MuteTiming::NextBar);
            m.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            m.r.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            const int64_t bar = 96000;
            m.put (0, 0, 1.0f, bar);
            m.put (0, 1, 2.0f, bar);
            m.r.post (Command::Type::LaunchScene, 0, 0);
            m.r.run (2000);
            m.r.cycle (0, 0);   // press: mute at the next bar
            m.r.run (64);
            expectEquals ((int) m.e().transport().mutePending[0].load(), 1);
            expect (! m.muted (0));
            m.r.run (bar);
            expect (m.muted (0) && m.e().sceneMuted (0, 0));
            expect (! m.e().sceneMuted (0, 1), "scene 2 did not ask");

            // a press on scene 2's stopped clip launches it at the bar and unmutes the track there
            // (scene 2 mutes it too): scene 1 keeps its mute
            m.e().setSceneMute (0, 1, true);
            m.r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            m.r.run (64);
            m.r.cycle (0, 1);
            m.r.run (64);
            expect (m.muted (0), "scene 1 still plays until the bar");
            m.r.run (bar + 1000);
            expectEquals (m.e().transport().activeScene.load(), 1);
            expect (! m.muted (0) && ! m.e().sceneMuted (0, 1));
            expect (m.e().sceneMuted (0, 0), "scene 1 kept its mute");
            expectEquals (m.r.callbackAllocations, 0LL);
        }
    }
};

static SceneMuteEngineTest sceneMuteEngineTest;

//==============================================================================
class SceneMuteModelTest : public juce::UnitTest
{
public:
    SceneMuteModelTest() : juce::UnitTest ("SceneMuteModel", "LoopMind") {}

    void runTest() override
    {
        beginTest ("save and open: every scene's mutes come back");
        {
            MuteRig s;
            s.put (0, 0, 0.2f);
            s.put (1, 0, 0.1f);
            s.put (0, 1, 0.4f);
            s.put (1, 1, 0.05f);
            s.launch (0);
            s.e().trackParams (1).mute.store (true);   // scene 1: track 2
            s.e().setSceneMute (0, 1, true);           // scene 2: track 1
            s.settle();
            const auto folder = tempProject ("roundtrip");
            juce::String error;
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            const auto json = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            expect (json.getProperty ("tracks", {})[0].getProperty ("sceneMutes", {}).isArray());

            MuteRig o;
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            o.settle();
            for (int t = 0; t < 4; ++t)
                for (int sc = 0; sc < kDefaultSceneCount; ++sc)
                    expect (o.e().sceneMuted (t, sc) == s.e().sceneMuted (t, sc),
                            "track " + juce::String (t) + " scene " + juce::String (sc));
            expect (o.muted (1) && ! o.muted (0));
            o.launch (1);
            expect (o.muted (0) && ! o.muted (1));
            expectWithinAbsoluteError (o.heard(), 0.05f, 1.0e-4f);
            folder.deleteRecursively();
        }

        beginTest ("a project from before per-scene mutes: every scene mutes what its track's mute did");
        {
            MuteRig s;
            s.put (0, 0, 0.2f);
            s.put (1, 1, 0.1f);
            s.e().trackParams (1).mute.store (true);
            s.settle();
            const auto folder = tempProject ("old");
            juce::String error;
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            auto json = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            for (auto& track : *json.getProperty ("tracks", {}).getArray())
                if (auto* obj = track.getDynamicObject())
                    obj->removeProperty ("sceneMutes");
            folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (juce::JSON::toString (json));

            MuteRig o;
            o.e().setSceneMute (0, 3, true);   // left over from what was open before: gone
            o.settle();
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            o.settle();
            for (int sc = 0; sc < kMaxScenes; ++sc)
            {
                expect (o.e().sceneMuted (1, sc), "scene " + juce::String (sc));
                expect (! o.e().sceneMuted (0, sc), "scene " + juce::String (sc));
            }
            o.launch (1);
            expect (o.muted (1));
            expectWithinAbsoluteError (o.heard(), 0.0f, 1.0e-6f);
            folder.deleteRecursively();
        }

        beginTest ("duplicate scene: the copy mutes what the original mutes");
        {
            MuteRig s;
            s.put (0, 1, 0.2f);
            s.put (1, 1, 0.1f);
            s.e().setSceneMute (0, 1, true);
            s.settle();
            int copied = 0;
            const auto dup = ProjectIO::duplicateScene (s.e(), s.info, 1, copied);
            s.settle();
            expectEquals (dup, 2);
            expect (s.e().sceneMuted (0, dup) && ! s.e().sceneMuted (1, dup));
            expect (s.e().sceneMuted (0, 1) && ! s.e().sceneMuted (0, 0));
        }

        beginTest ("merge: in place unmutes the merged track in that scene only; a new scene copies the mutes");
        {
            MuteRig s;
            s.put (0, 1, 0.2f);
            s.put (1, 1, 0.1f);
            s.put (2, 1, 0.3f);
            s.put (0, 0, 0.2f);
            s.e().setSceneMutes (0, 0b001u);   // scene 1 (active): track 1
            s.e().setSceneMutes (1, 0b101u);   // scene 2: tracks 1 and 3
            s.settle();
            juce::String error;
            int landed = -1;
            expect (SceneMerge::merge (s.e(), s.info, 1, true, error, &landed), error);
            s.settle();
            expect (landed > 1);
            expectEquals ((int) s.e().sceneMuteMask (landed), 0b100, "track 1 holds the merged loop: heard; track 3 still muted");
            expectEquals ((int) s.e().sceneMuteMask (1), 0b101, "the original is untouched");

            expect (SceneMerge::merge (s.e(), s.info, 1, false, error, &landed), error);
            s.settle();
            expectEquals (landed, 1);
            expect (! s.e().sceneMuted (0, 1), "the merged loop is heard in its scene");
            expect (s.e().sceneMuted (0, 0) && s.muted (0), "the active scene keeps its mute");
        }

        beginTest ("a scene dropped as a stack onto itself unmutes its target in that scene only");
        {
            MuteRig s;
            s.put (0, 1, 0.2f);
            s.put (1, 1, 0.1f);
            s.e().setSceneMutes (0, 0b01u);
            s.e().setSceneMutes (1, 0b01u);
            s.settle();
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 1, 0, 1, error), error);
            s.settle();
            expect (! s.e().sceneMuted (0, 1));
            expect (s.e().sceneMuted (0, 0) && s.muted (0));
        }

        beginTest ("a removed scene that comes back, and a duplicated track, keep the mutes consistent");
        {
            MuteRig s;
            s.put (0, 1, 0.2f);
            s.e().setSceneMute (0, 7, true);
            s.e().setSceneMute (0, 1, true);
            s.settle();
            s.r.post (Command::Type::SetGridSize, 4, 7);   // the last scene removed...
            s.settle();
            s.r.post (Command::Type::SetGridSize, 4, 8);   // ...and a new one: the track's mute now (none)
            s.settle();
            expect (! s.e().sceneMuted (0, 7));
            expect (s.e().sceneMuted (0, 1));

            int created = -1;
            juce::String error;
            expect (ProjectIO::duplicateTrack (s.e(), s.info, 0, created, error), error);
            s.settle();
            expectEquals (created, 4);
            for (int sc = 0; sc < kDefaultSceneCount; ++sc)
                expect (s.e().sceneMuted (4, sc) == s.e().sceneMuted (0, sc), "scene " + juce::String (sc));
        }
    }
};

static SceneMuteModelTest sceneMuteModelTest;
