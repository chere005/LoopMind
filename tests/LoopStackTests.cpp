// Loop stacks (a scene folded into one loop cell) and Copy loop / Paste loop: docs/DESIGN.md "Loop stacks".

#include "TestRig.h"
#include "engine/VolumeLaw.h"
#include "model/LoopStack.h"
#include "model/ProjectState.h"
#include "model/SceneMerge.h"
#include "ui/ScrollReveal.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace
{
using namespace lmtest;

template <typename F>
void putMono (Rig& r, int track, int scene, int64_t length, F f)
{
    std::vector<float> data ((size_t) length);
    for (int64_t i = 0; i < length; ++i)
        data[(size_t) i] = f (i);
    const float* ptrs[] { data.data() };
    r.engine->installClip (track, scene, ptrs, 1, length);
    r.block (16);
    r.engine->service();
}

/** A quiet rig: no live input, no limiter, the click off, launches at once. */
struct StackRig
{
    explicit StackRig (double rate = 48000.0) : r (rate, 20.0, 0, 4, false, 0.0f, 0.0f)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        ProjectIO::installTrackChains (*r.engine, info);
        r.block (16);
    }

    Engine& e() { return *r.engine; }

    /** Run, then keep the model in step (the UI tick). */
    void settle (int64_t samples = 960)
    {
        r.run (samples);
        LoopStacks::service (e(), info, &flattened, &keptMoves);
    }

    /** The audio device restarts at another rate and the app's timer converts the session. */
    bool device (double rate, juce::String& error)
    {
        const auto from = e().getSampleRate();
        e().audioStopped();
        e().prepare (rate, 4096, r.numIn, r.numOut);
        ProjectIO::deviceRateChanged (e(), from);
        bool converted = false;
        for (int i = 0; i < 8; ++i)
        {
            r.block (512);
            converted = ProjectIO::convertClips (e(), info, error).has_value() || converted;
            LoopStacks::service (e(), info, &flattened, &keptMoves);
        }
        return converted && error.isEmpty();
    }

    void launch (int scene)
    {
        r.post (Command::Type::StopAll);
        r.run (4800);
        r.post (Command::Type::LaunchScene, 0, scene);
        r.run (4800);
    }

    /** Both output channels' averages over `samples` (the transport keeps running). */
    std::pair<float, float> measure (int64_t samples = 960)
    {
        double l = 0.0, rr = 0.0;
        for (int64_t done = 0; done < samples; done += 64)
        {
            r.block (64);
            for (int i = 0; i < 64; ++i)
            {
                l += r.out[0][(size_t) i];
                rr += r.out[1][(size_t) i];
            }
        }
        return { (float) (l / (double) samples), (float) (rr / (double) samples) };
    }

    std::pair<float, float> heard (int scene)
    {
        launch (scene);
        r.run (43200);
        return measure();
    }

    std::vector<float> clip (int t, int s, int ch) const { return r.copyClip (t, s, ch); }
    LoopStack* stack (int t, int s) { return LoopStacks::find (info, t, s); }

    Rig r;
    ProjectInfo info;
    std::vector<std::pair<int, int>> flattened, keptMoves;
};

juce::File tempProject (const juce::String& name)
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile ("LoopMindLoopStack-" + name + "-" + juce::String (juce::Random::getSystemRandom().nextInt()));
    f.deleteRecursively();
    return f;
}
}

//==============================================================================
class LoopStackDropTest : public juce::UnitTest
{
public:
    LoopStackDropTest() : juce::UnitTest ("LoopStackDrop", "LoopMind") {}

    void runTest() override
    {
        beginTest ("a stack's mix is SceneMerge's mix of the same scene, sample for sample (levels, pan, Playback FX, mutes)");
        {
            const auto build = [] (StackRig& s)
            {
                auto& e = s.e();
                auto gain = defaultFxSlot (FxType::Gain);
                gain.values[0] = 6.0f;
                s.info.setPlaybackFx (e, 1, { gain });   // +6 dB on what it plays
                s.r.block (64);
                putMono (s.r, 0, 0, 4800, [] (int64_t i) { return 0.2f * std::sin ((float) i * 0.01f); });
                putMono (s.r, 1, 0, 2400, [] (int64_t i) { return 0.1f + 0.0001f * (float) (i % 300); });
                putMono (s.r, 2, 0, 3000, [] (int64_t) { return 0.3f; });
                e.trackParams (0).volume.store (0.5f);
                e.trackParams (1).volume.store (2.0f);
                e.trackParams (1).pan.store (0.5f);
                e.trackParams (2).mute.store (true);
            };
            StackRig a, b;
            build (a);
            build (b);
            juce::String error;
            int landed = -1;
            expect (SceneMerge::merge (a.e(), a.info, 0, true, error, &landed), error);
            a.r.run (480);
            expect (LoopStacks::dropScene (b.e(), b.info, 0, 0, landed, error), error);
            b.settle();
            const auto* st = b.stack (0, landed);
            expect (st != nullptr && st->tag != 0, "the stack is bound to its clip");
            expectEquals ((int) st->members.size(), 3);
            expect (st->members[2].muted, "the muted track comes in muted");
            expectEquals (b.r.length (0, landed), a.r.length (0, landed));
            for (int ch = 0; ch < 2; ++ch)
            {
                const auto x = a.clip (0, landed, ch), y = b.clip (0, landed, ch);
                expect (x == y, "channel " + juce::String (ch) + " identical");
            }
            expectEquals (b.info.clipNames[0][(size_t) landed], juce::String ("Scene 1"));
        }

        beginTest ("collapse in place: the scene becomes one stack cell that sounds as the scene did");
        {
            StackRig s;
            auto& e = s.e();
            putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            putMono (s.r, 2, 0, 4800, [] (int64_t) { return 0.05f; });
            e.trackParams (0).volume.store (0.5f);
            e.trackParams (1).volume.store (2.0f);
            e.trackParams (1).pan.store (0.5f);
            e.trackParams (2).mute.store (true);
            s.info.trackNames[1] = "Bass";
            const auto before = s.heard (0);
            juce::String error;
            expect (LoopStacks::dropScene (e, s.info, 0, 1, 0, error), error);   // onto track 2's cell in its own column
            s.settle (4800);
            expect (s.r.state (1, 0) == ClipState::Playing, "it plays on");
            for (int t : { 0, 2 })
                expect (s.r.state (t, 0) == ClipState::Empty, "the other loops are cleared");
            const auto* st = s.stack (1, 0);
            expect (st != nullptr && st->members.size() == 3);
            expectEquals (st->members[1].name, juce::String ("Bass"));
            expectEquals (st->members[0].name, juce::String ("Track 1"));
            expectWithinAbsoluteError (st->members[1].volume, 2.0f, 1.0e-6f);
            s.r.run (24000);
            const auto after = s.measure();
            expectWithinAbsoluteError (after.first, before.first, 1.0e-3f);
            expectWithinAbsoluteError (after.second, before.second, 1.0e-3f);
            expectEquals (s.r.callbackAllocations, 0LL);
        }

        beginTest ("copy: an empty cell of another scene takes the stack, the source scene is left as it is");
        {
            StackRig s;
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 2000, [] (int64_t) { return 0.1f; });
            const auto a0 = s.clip (0, 0, 0), b0 = s.clip (1, 0, 0);
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 3, 2, error), error);
            s.settle();
            expect (s.clip (0, 0, 0) == a0 && s.clip (1, 0, 0) == b0, "the scene's loops are untouched");
            expect (s.stack (3, 2) != nullptr && s.stack (3, 2)->members.size() == 2);
            expect (s.r.state (3, 2) == ClipState::Stopped);
            expectWithinAbsoluteError (s.clip (3, 2, 0)[100], 0.3f, 1.0e-5f);
        }

        beginTest ("the drop track's own Playback FX are in the stack where the other scene does not have them, and never twice");
        {
            const auto gainOf = [] (float db)
            {
                auto slot = defaultFxSlot (FxType::Gain);
                slot.values[0] = db;
                return FxStackConfig { slot };
            };
            const auto g = std::pow (10.0f, 0.3f);   // +6 dB
            const auto drop = [&] (const FxStackConfig& there, int scene, float stored, float heardThere, const juce::String& what)
            {
                StackRig s;
                s.info.setPlaybackFx (s.e(), 0, gainOf (6.0f));   // track 1 in scene 1
                if (scene != 0)
                {
                    s.e().setScenePlaybackFx (0, scene, there);
                    s.info.sceneTracks[0][(size_t) scene].playbackFx = there;
                }
                s.r.block (64);
                putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.1f; });
                putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.05f; });
                expectWithinAbsoluteError (s.heard (0).first, 0.1f * g + 0.05f, 2.0e-3f, what + ": the scene");
                juce::String error;
                expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, scene, error), error);
                s.settle();
                expectWithinAbsoluteError (s.clip (0, scene, 0)[2000], stored, 2.0e-3f, what + ": stored");
                expectWithinAbsoluteError (s.heard (scene).first, heardThere, 3.0e-3f, what + ": heard");
            };
            const auto wet = 0.1f * g + 0.05f;
            drop ({}, 1, wet, wet, "a scene without them");
            drop (gainOf (6.0f), 1, 0.15f, 0.15f * g, "a scene with the same");
            drop (gainOf (-6.0f), 1, wet, wet / g, "a scene with others");
            drop ({}, 0, 0.15f, 0.15f * g, "in place");
        }

        beginTest ("unequal lengths: the stack is as long as the longest member, the others repeat on their own period");
        {
            StackRig s;
            putMono (s.r, 0, 0, 4000, [] (int64_t i) { return (float) i / 4000.0f; });
            putMono (s.r, 1, 0, 1500, [] (int64_t i) { return 0.5f + (float) i / 3000.0f; });
            putMono (s.r, 2, 0, 2000, [] (int64_t) { return 0.125f; });
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 0, error), error);
            s.settle();
            expectEquals (s.r.length (0, 0), (int64_t) 4000);
            const auto left = s.clip (0, 0, 0);
            double worst = 0.0;
            for (int64_t n = 0; n < 4000; ++n)
                worst = std::max (worst, (double) std::abs (left[(size_t) n] - ((float) n / 4000.0f + 0.5f + (float) (n % 1500) / 3000.0f + 0.125f)));
            expectLessThan (worst, 1.0e-4);
            const auto* st = s.stack (0, 0);
            expectEquals (st->members[1].length, (int64_t) 1500);
        }

        beginTest ("a scene with one loop is a stack of one; an empty or recording scene is refused");
        {
            StackRig s;
            juce::String error;
            expect (! LoopStacks::dropScene (s.e(), s.info, 0, 0, 1, error), "empty scene");
            putMono (s.r, 2, 0, 1000, [] (int64_t) { return 0.25f; });
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 1, error), error);
            s.settle();
            expect (s.stack (0, 1) != nullptr && s.stack (0, 1)->members.size() == 1);
            expectWithinAbsoluteError (s.clip (0, 1, 0)[10], 0.25f, 1.0e-6f);
            s.r.cycle (3, 0);   // a take starts in the scene
            s.r.run (480);
            expect (! LoopStacks::dropScene (s.e(), s.info, 0, 0, 2, error) && error.containsIgnoreCase ("recording"));
        }

        beginTest ("a target fader at -6 dB: the stack is stored against it and heard at the scene's level");
        {
            StackRig s;
            auto& e = s.e();
            putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            e.trackParams (3).volume.store (0.5f);
            const auto before = s.heard (0);
            juce::String error;
            expect (LoopStacks::dropScene (e, s.info, 0, 3, 1, error), error);
            s.settle();
            expectWithinAbsoluteError (s.clip (3, 1, 0)[50], 0.6f, 1.0e-5f);
            expectWithinAbsoluteError (s.heard (1).first, before.first, 1.0e-3f);
        }
    }
};

static LoopStackDropTest loopStackDropTest;

//==============================================================================
class LoopStackMembersTest : public juce::UnitTest
{
public:
    LoopStackMembersTest() : juce::UnitTest ("LoopStackMembers", "LoopMind") {}

    void runTest() override
    {
        beginTest ("a member's level and mute change only that member, in place and in time, with no jump");
        {
            StackRig s;
            putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 0, error), error);
            s.settle (4800);
            s.launch (0);
            s.r.run (24000);
            const auto anchor = s.r.anchor (0, 0);
            expectWithinAbsoluteError (s.measure().first, 0.3f, 1.0e-4f);

            expect (LoopStacks::setMember (s.info, 0, 0, 1, 2.0f, 0.0f, false));
            expect (s.stack (0, 0)->needsRemix());
            expect (LoopStacks::remixNow (s.e(), s.info, 0, 0));
            // watch every sample through the swap: the 10 ms crossfade, never a step
            float worstStep = 0.0f, last = s.r.out[0][63];
            for (int b = 0; b < 40; ++b)
            {
                s.r.block (64);
                for (int i = 0; i < 64; ++i)
                {
                    worstStep = std::max (worstStep, std::abs (s.r.out[0][(size_t) i] - last));
                    last = s.r.out[0][(size_t) i];
                }
            }
            expectLessThan (worstStep, 0.1f / 400.0f, "a 0.1 change spread over 480 samples");
            LoopStacks::service (s.e(), s.info, &s.flattened);
            expect (s.r.state (0, 0) == ClipState::Playing, "it never stopped");
            expectEquals (s.r.anchor (0, 0), anchor, "same phase");
            expectEquals (s.stack (0, 0)->mixedRevision, s.stack (0, 0)->revision);
            expectWithinAbsoluteError (s.measure().first, 0.4f, 1.0e-4f);

            expect (LoopStacks::setMember (s.info, 0, 0, 0, 1.0f, 0.0f, true));
            expect (LoopStacks::remixNow (s.e(), s.info, 0, 0));
            s.settle();
            expectWithinAbsoluteError (s.measure().first, 0.2f, 1.0e-4f);
            expectWithinAbsoluteError (s.stack (0, 0)->members[1].volume, 2.0f, 1.0e-6f);
            expect (LoopStacks::setMember (s.info, 0, 0, 0, 1.0f, 0.0f, false));
            expect (LoopStacks::remixNow (s.e(), s.info, 0, 0));
            s.settle();
            expectWithinAbsoluteError (s.measure().first, 0.4f, 1.0e-4f);
            expect (s.flattened.empty());
            expectEquals (s.r.callbackAllocations, 0LL);
        }

        beginTest ("a remix refused by the engine (the clip changed) is not lost: it renders again");
        {
            StackRig s;
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 2000, [] (int64_t) { return 0.1f; });
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 1, error), error);
            s.settle();
            auto* st = s.stack (0, 1);
            expect (LoopStacks::setMember (s.info, 0, 1, 0, 0.0f, 0.0f, false));
            expect (LoopStacks::remixNow (s.e(), s.info, 0, 1));
            // a second swap built from the same clip: the engine takes the first, refuses this one
            std::vector<float> l (2000, 0.9f), r (2000, 0.9f);
            const float* ptrs[] { l.data(), r.data() };
            expect (s.e().fadeSwapClip (0, 1, ptrs, 2, 2000, 77u));
            s.settle();
            expect (s.stack (0, 1) == st);
            expectWithinAbsoluteError (s.clip (0, 1, 0)[5], 0.1f, 1.0e-6f);
        }

        beginTest ("an edit of the audio (double length, overdub) turns the stack into a plain loop");
        {
            StackRig s;
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 2000, [] (int64_t) { return 0.1f; });
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 1, error), error);
            s.settle();
            expect (s.e().doubleClipLength (0, 1));
            s.settle();
            expect (s.stack (0, 1) == nullptr);
            expect (s.flattened.size() == 1 && s.flattened[0] == std::make_pair (0, 1));
            expectEquals (s.r.length (0, 1), (int64_t) 4000);
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 2, 2, error), error);
            s.settle();
            s.r.source = [] (int64_t, int) { return 0.01f; };
            s.launch (2);
            s.r.post (Command::Type::Overdub, 2, 2);
            s.settle (4800);
            expect (s.stack (2, 2) == nullptr, "overdubbed: a plain loop");
        }

        beginTest ("a copy (Alt-drag, move, duplicate scene) takes its own copy of the stack");
        {
            StackRig s;
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 2000, [] (int64_t) { return 0.1f; });
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 1, error), error);
            s.settle();
            expect (s.e().copyClip (0, 1, 2, 2));
            expect (s.e().moveClip (0, 1, 3, 3));
            s.settle();
            expect (s.stack (0, 1) == nullptr && s.stack (2, 2) != nullptr && s.stack (3, 3) != nullptr);
            expect (s.stack (2, 2) != s.stack (3, 3));
            int copied = 0;
            const auto dup = ProjectIO::duplicateScene (s.e(), s.info, 3, copied);
            s.settle();
            expect (dup > 3 && s.stack (3, dup) != nullptr);

            expect (LoopStacks::setMember (s.info, 2, 2, 0, 0.0f, 0.0f, true));
            expect (LoopStacks::remixNow (s.e(), s.info, 2, 2));
            s.settle();
            expectWithinAbsoluteError (s.clip (2, 2, 0)[3], 0.1f, 1.0e-6f);
            expectWithinAbsoluteError (s.clip (3, 3, 0)[3], 0.3f, 1.0e-6f, "the other copy keeps its own levels");
            expect (! s.stack (3, 3)->members[0].muted);
        }

        beginTest ("an opened stack's drawer is scrolled on screen, with its cell when both fit (--compact grid)");
        {
            // the --compact window's grid shows 284 px of a six-track grid (rows 104 px under a 50 px
            // scene row); track 2's two-loop drawer (76 px) opens under its row at 258
            constexpr int view = 284, row = 50 + 104, drawerTop = row + 104, drawerEnd = drawerTop + 76;
            const auto two = drawerRevealRange (row, drawerTop, drawerEnd, view);
            expect (two.start == row && two.end == drawerEnd, "both fit: the cell and the drawer");
            const auto y = scrollToShow (0, view, two.start, two.end);
            expect (y > 0 && drawerTop >= y && drawerEnd <= y + view && row >= y);
            expectEquals (scrollToShow (y, view, two.start, two.end), y, "already on screen: no scroll");
            // track 1's six-loop drawer (212 px) under its 104 px cell does not fit with it: the drawer alone
            const auto six = drawerRevealRange (50, 152, 364, view);
            expect (six.start == 152 && six.end == 364);
            const auto y6 = scrollToShow (0, view, six.start, six.end);
            expect (152 >= y6 && 364 <= y6 + view);
            // a drawer taller than the view shows its top; one above the view scrolls up to it
            expectEquals (scrollToShow (0, view, 400, 800), 400);
            expectEquals (scrollToShow (500, view, 300, 380), 300);
            // and the app does it whenever a stack opens; the --compact render checks it (ctest)
            const auto grid = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("src/ui/GridComponent.cpp").loadFileAsString();
            expect (grid.contains ("    if (expand)\n        revealStack (track, scene);"));
            const auto cmake = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("CMakeLists.txt").loadFileAsString();
            expect (cmake.contains ("foreach(panel IN ITEMS loop-stack-two loop-stack)") && cmake.contains ("--panel ${panel} --compact"));
        }
    }
};

static LoopStackMembersTest loopStackMembersTest;

//==============================================================================
class LoopStackFileTest : public juce::UnitTest
{
public:
    LoopStackFileTest() : juce::UnitTest ("LoopStackFile", "LoopMind") {}

    void runTest() override
    {
        beginTest ("saved and opened again: members' audio, levels, pans, mutes and names, and it still edits");
        {
            StackRig s;
            putMono (s.r, 0, 0, 3000, [] (int64_t i) { return 0.2f * std::sin ((float) i * 0.02f); });
            putMono (s.r, 1, 0, 1000, [] (int64_t i) { return 0.001f * (float) (i % 97); });
            s.e().trackParams (1).pan.store (-0.25f);
            s.e().trackParams (1).volume.store (0.7f);
            s.e().trackParams (2).mute.store (true);
            putMono (s.r, 2, 0, 3000, [] (int64_t) { return 0.05f; });
            s.info.trackNames[0] = "Guitar";
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 0, error), error);
            s.settle();
            expect (LoopStacks::setMember (s.info, 0, 0, 0, 1.5f, 0.1f, false));
            expect (LoopStacks::remixNow (s.e(), s.info, 0, 0));
            s.settle();
            const auto mixL = s.clip (0, 0, 0), mixR = s.clip (0, 0, 1);
            const auto folder = tempProject ("roundtrip");
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            const auto json = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            expect (json.getProperty ("clips", {})[0].hasProperty ("stack"));

            StackRig o;
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            // The audio thread has installed the stack, but the UI has not yet bound its tag.
            o.r.run (960);
            auto initial = ProjectState::capture (o.e(), o.info, nullptr, error);
            expect (initial && ! initial->loops.empty() && initial->loops.front().stack
                    && initial->loops.front().stack->members.size() == 3, "History flattened a pending loop stack");
            if (initial) expect (initial->apply (o.e(), o.info, error), error);
            o.settle();
            const auto* a = s.stack (0, 0);
            const auto* b = o.stack (0, 0);
            expect (b != nullptr && b->tag != 0);
            if (! b) return;
            expectEquals ((int) b->members.size(), 3);
            for (size_t i = 0; i < 3; ++i)
            {
                expectEquals (b->members[i].name, a->members[i].name);
                expectEquals (b->members[i].sourceTrack, a->members[i].sourceTrack);
                expectWithinAbsoluteError (b->members[i].volume, a->members[i].volume, 1.0e-6f);
                expectWithinAbsoluteError (b->members[i].pan, a->members[i].pan, 1.0e-6f);
                expect (b->members[i].muted == a->members[i].muted);
                expectEquals (b->members[i].length, a->members[i].length);
                expect ((*b->members[i].audio)[0] == (*a->members[i].audio)[0] && (*b->members[i].audio)[1] == (*a->members[i].audio)[1]);
            }
            expectEquals (b->members[0].name, juce::String ("Guitar"));
            expect (b->members[2].muted);
            expect (o.clip (0, 0, 0) == mixL && o.clip (0, 0, 1) == mixR);
            std::vector<float> l, r;
            LoopStacks::renderMix (*b, l, r);
            expect (l == mixL && r == mixR, "the members make the saved mix");
            expect (LoopStacks::setMember (o.info, 0, 0, 2, 1.0f, 0.0f, false));
            expect (LoopStacks::remixNow (o.e(), o.info, 0, 0));
            o.settle();
            expectWithinAbsoluteError (o.clip (0, 0, 0)[10] - mixL[10], 0.05f, 1.0e-5f);

            // saved again: the member files are replaced, the previous ones removed
            const auto before = folder.findChildFiles (juce::File::findFiles, false, "*.wav").size();
            expect (ProjectIO::save (o.e(), o.info, folder, error), error);
            expectEquals (folder.findChildFiles (juce::File::findFiles, false, "*.wav").size(), before);
            folder.deleteRecursively();
        }

        beginTest ("a layer file that cannot be read for once: the stack plays as one loop and its layers survive saves, a copy and Save As");
        {
            StackRig s;
            putMono (s.r, 0, 0, 3000, [] (int64_t i) { return 0.2f * std::sin ((float) i * 0.02f); });
            putMono (s.r, 1, 0, 3000, [] (int64_t i) { return 0.001f * (float) (i % 97); });
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 0, error), error);
            s.settle();
            expect (s.stack (0, 0) != nullptr);
            const auto folder = tempProject ("unread"), other = tempProject ("unreadcopy");
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            const auto member = folder.getChildFile (juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString())
                                                         ["clips"][0]["stack"]["members"][1]["file"].toString());
            juce::MemoryBlock content;
            expect (member.loadFileAsData (content) && content.getSize() > 0 && member.replaceWithText (""));
            {
                StackRig o;
                expect (! ProjectIO::load (o.e(), o.info, folder, error));
                expect (error.contains ("its layers stay in the project"), error);
                o.settle();
                expect (o.stack (0, 0) == nullptr && o.clip (0, 0, 0) == s.clip (0, 0, 0), "one loop, with its sound");
                // through the undo history, and on a second cell
                error.clear();
                auto state = ProjectState::capture (o.e(), o.info, nullptr, error);
                expect (state != nullptr && state->apply (o.e(), o.info, error), error);
                o.settle();
                expect (LoopStacks::dropLoop (o.e(), o.info, 0, 0, 2, 1, true, error), error);
                o.settle();
                LoopStacks::Clipboard copied;
                expect (LoopStacks::copyLoop (o.e(), o.info, 0, 0, copied, error) && LoopStacks::pasteLoop (o.e(), o.info, copied, 3, 0, error), error);
                o.settle();
                expect (ProjectIO::save (o.e(), o.info, folder, error), error);
                expect (ProjectIO::save (o.e(), o.info, folder, error), error);
                expect (member.existsAsFile());
                expect (member.replaceWithData (content.getData(), content.getSize()));
                expect (ProjectIO::save (o.e(), o.info, other, error), error);

                // in a project without those files a paste is the loop alone
                StackRig elsewhere;
                expect (LoopStacks::pasteLoop (elsewhere.e(), elsewhere.info, copied, 1, 0, error), error);
                elsewhere.settle();
                expect (LoopStacks::findAny (elsewhere.info, 1, 0) == nullptr && elsewhere.clip (1, 0, 0) == s.clip (0, 0, 0));
            }
            for (const auto& where : { folder, other })
            {
                StackRig p;
                error.clear();
                expect (ProjectIO::load (p.e(), p.info, where, error), error);
                p.settle();
                for (const auto& [t, sc] : { std::make_pair (0, 0), std::make_pair (2, 1), std::make_pair (3, 0) })
                {
                    const auto* a = s.stack (0, 0);
                    const auto* b = p.stack (t, sc);
                    expect (b != nullptr && b->members.size() == 2, where.getFileName() + ", track " + juce::String (t + 1));
                    if (b != nullptr && b->members.size() == 2)
                        for (size_t i = 0; i < 2; ++i)
                            expect ((*b->members[i].audio)[0] == (*a->members[i].audio)[0]);
                }
            }
            folder.deleteRecursively();
            other.deleteRecursively();
        }

        const auto wave = [] (int64_t i, int64_t period, float level)
        { return level * (float) std::sin (juce::MathConstants<double>::twoPi * 10.0 * (double) i / (double) period); };

        beginTest ("another device rate: a stack stays one, sounds the same, still edits, and is saved and opened as a stack");
        {
            StackRig s;
            putMono (s.r, 0, 0, 4800, [&] (int64_t i) { return wave (i, 4800, 0.2f); });
            putMono (s.r, 1, 0, 2400, [&] (int64_t i) { return wave (i, 2400, 0.1f); });
            putMono (s.r, 2, 0, 4800, [] (int64_t) { return 0.05f; });
            s.e().trackParams (1).pan.store (-0.25f);
            s.e().trackParams (1).volume.store (0.7f);
            s.e().trackParams (2).mute.store (true);
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 3, 0, error), error);
            s.settle();
            // the same mix as a plain loop, and a copy the model has not seen yet
            const auto mixL = s.clip (3, 0, 0), mixR = s.clip (3, 0, 1);
            const float* mix[] { mixL.data(), mixR.data() };
            expect (s.e().installClip (0, 1, mix, 2, 4800));
            expect (LoopStacks::dropLoop (s.e(), s.info, 3, 0, 2, 1, true, error), error);
            s.r.run (960);
            expect (LoopStacks::findAny (s.info, 2, 1) == nullptr);

            expect (s.device (44100.0, error), error);
            expect (s.flattened.empty());
            const auto plainL = s.clip (0, 1, 0), plainR = s.clip (0, 1, 1);
            expectEquals ((int) plainL.size(), 4410);
            const auto check = [&] (StackRig& o, int t, int sc)
            {
                const auto where = "track " + juce::String (t + 1) + ", scene " + juce::String (sc + 1);
                expect (o.clip (t, sc, 0) == plainL && o.clip (t, sc, 1) == plainR, where + ": it plays as a plain loop would");
                const auto* st = o.stack (t, sc);
                expect (st != nullptr && st->tag != 0 && st->members.size() == 3, where + ": a stack");
                if (st == nullptr || st->members.size() != 3)
                    return;
                expect (! st->needsRemix(), where);
                expectEquals ((juce::int64) st->length, (juce::int64) 4410);
                expectEquals ((juce::int64) st->members[0].length, (juce::int64) 4410);
                expectEquals ((juce::int64) st->members[1].length, (juce::int64) 2205);
                expect (st->members[2].muted && st->members[1].pan == -0.25f && std::abs (st->members[1].volume - 0.7f) < 1.0e-6f);
                std::vector<float> l, r;
                LoopStacks::renderMix (*st, l, r);
                float off = l.size() == plainL.size() ? 0.0f : 100.0f;
                for (size_t i = 0; i < std::min (l.size(), plainL.size()); ++i)
                    off = std::max ({ off, std::abs (l[i] - plainL[i]), std::abs (r[i] - plainR[i]) });
                expectLessThan (off, 1.0e-3f, where + ": its layers make its mix");
            };
            check (s, 3, 0);
            check (s, 2, 1);

            const auto folder = tempProject ("rate");
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            StackRig o (44100.0);
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            o.settle();
            check (o, 3, 0);
            check (o, 2, 1);
            folder.deleteRecursively();

            // a level moved just before the next change of rate is mixed after it
            expect (LoopStacks::setMember (s.info, 3, 0, 2, 1.0f, 0.0f, false));
            expect (s.device (48000.0, error), error);
            expect (s.stack (3, 0) != nullptr && s.stack (3, 0)->needsRemix());
            expect (LoopStacks::remixNow (s.e(), s.info, 3, 0));
            s.settle();
            const auto now = s.clip (3, 0, 0);
            expectEquals ((int) now.size(), 4800);
            if (now.size() == 4800)
                expectWithinAbsoluteError (now[1000] - mixL[1000], 0.05f, 1.0e-3f);
        }

        beginTest ("another device rate while a stack's layer file cannot be read: its layers are still there after a save");
        {
            StackRig s;
            putMono (s.r, 0, 0, 4800, [&] (int64_t i) { return wave (i, 4800, 0.2f); });
            putMono (s.r, 1, 0, 2400, [&] (int64_t i) { return wave (i, 2400, 0.1f); });
            juce::String error;
            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 0, error), error);
            s.settle();
            const auto folder = tempProject ("unreadrate");
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            const auto member = folder.getChildFile (juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString())
                                                         ["clips"][0]["stack"]["members"][1]["file"].toString());
            juce::MemoryBlock content;
            expect (member.loadFileAsData (content) && content.getSize() > 0 && member.replaceWithText (""));
            {
                StackRig o;
                expect (! ProjectIO::load (o.e(), o.info, folder, error));
                o.settle();
                error.clear();
                expect (o.device (44100.0, error), error);
                const auto* st = LoopStacks::findAny (o.info, 0, 0);
                expect (st != nullptr && ! st->unread.isVoid() && st->tag != 0 && st->length == 4410 && o.flattened.empty());
                expect (ProjectIO::save (o.e(), o.info, folder, error), error);
                expect (ProjectIO::save (o.e(), o.info, folder, error), error);
            }
            expect (member.existsAsFile() && member.replaceWithData (content.getData(), content.getSize()));
            for (const auto rate : { 44100.0, 48000.0 })
            {
                StackRig p (rate);
                error.clear();
                expect (ProjectIO::load (p.e(), p.info, folder, error), error);
                p.settle();
                const auto* a = s.stack (0, 0);
                const auto* b = p.stack (0, 0);
                expect (b != nullptr && b->members.size() == 2, "all layers at " + juce::String (rate));
                if (b == nullptr || b->members.size() != 2)
                    continue;
                expectEquals ((juce::int64) b->length, (juce::int64) std::llround (rate / 10.0));
                expectEquals ((juce::int64) b->members[1].length, (juce::int64) std::llround (rate / 20.0));
                if (rate == 48000.0)
                    for (size_t i = 0; i < 2; ++i)
                        expect ((*b->members[i].audio)[0] == (*a->members[i].audio)[0], "as they were recorded");
            }
            folder.deleteRecursively();
        }

        beginTest ("a project without stacks loads unchanged; one an older LoopMind reads (no \"stack\") plays the mix");
        {
            StackRig s;
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 2000, [] (int64_t) { return 0.1f; });
            putMono (s.r, 0, 1, 2000, [] (int64_t) { return 0.4f; });
            const auto folder = tempProject ("old");
            juce::String error;
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            StackRig o;
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            o.settle();
            for (int t = 0; t < kMaxTracks; ++t)
                for (int sc = 0; sc < kMaxScenes; ++sc)
                    expect (o.stack (t, sc) == nullptr);
            expect (o.clip (1, 0, 0) == s.clip (1, 0, 0) && o.clip (0, 1, 0) == s.clip (0, 1, 0));

            expect (LoopStacks::dropScene (s.e(), s.info, 0, 0, 2, error), error);
            s.settle();
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            auto json = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            for (auto& c : *json.getProperty ("clips", {}).getArray())
                if (auto* obj = c.getDynamicObject())
                    obj->removeProperty ("stack");
            folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (juce::JSON::toString (json));
            StackRig p;
            expect (ProjectIO::load (p.e(), p.info, folder, error), error);
            p.settle();
            expect (p.stack (0, 2) == nullptr);
            expect (p.clip (0, 2, 0) == s.clip (0, 2, 0));
            folder.deleteRecursively();
        }
    }
};

static LoopStackFileTest loopStackFileTest;

//==============================================================================
class CopyLoopTest : public juce::UnitTest
{
public:
    CopyLoopTest() : juce::UnitTest ("CopyLoop", "LoopMind") {}

    void runTest() override
    {
        beginTest ("Copy loop / Paste loop: independent audio with the loop's own properties, through the destination track");
        {
            StackRig s;
            auto& e = s.e();
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 6.0f;
            // instrument tracks (silent here): their FX are for what is played, never for a loop
            e.setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
            e.setTrackInstrument (3, std::make_unique<SignalInstrument> (0.0f));
            s.info.trackFx[3] = { gain };
            ProjectIO::installTrackChains (e, s.info);
            s.r.block (64);
            std::vector<float> data (3000, 0.1f);
            const float* ptrs[] { data.data() };
            e.installClip (0, 0, ptrs, 1, 3000, 2999.5, 2);
            s.r.block (16);
            s.info.clipNames[0][0] = "Riff";
            LoopStacks::Clipboard board;
            juce::String error;
            expect (LoopStacks::copyLoop (e, s.info, 0, 0, board, error), error);
            // the source changes after the copy: the clipboard keeps what was copied
            putMono (s.r, 0, 0, 3000, [] (int64_t) { return 0.5f; });
            expect (LoopStacks::pasteLoop (e, s.info, board, 3, 2, error), error);
            s.settle();
            expectEquals (s.r.length (3, 2), (int64_t) 3000);
            expectEquals (s.r.slot (3, 2).layerCount.load(), 2);
            expectWithinAbsoluteError (s.r.slot (3, 2).exactLength.load(), 2999.5, 1.0e-9);
            expectEquals (s.info.clipNames[3][2], juce::String ("Riff"));
            expectWithinAbsoluteError (s.clip (3, 2, 0)[7], 0.1f, 1.0e-7f);
            expectWithinAbsoluteError (s.clip (0, 0, 0)[7], 0.5f, 1.0e-7f);
            // an edit of one never changes the other
            expect (e.doubleClipLength (3, 2));
            s.settle();
            expectEquals (s.r.length (0, 0), (int64_t) 3000);
            expectWithinAbsoluteError (s.heard (2).first, 0.1f * 0.5f, 1.0e-4f);
        }

        beginTest ("an instrument loop pasted on, or dragged (copied or moved) to, an audio track and back is the same audio");
        {
            StackRig s;
            auto& e = s.e();
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 6.0f;
            e.setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
            e.setTrackInstrument (1, std::make_unique<SignalInstrument> (0.0f));
            s.info.trackFx[0] = s.info.trackFx[1] = { gain };   // the instrument tracks' FX: +6 dB
            ProjectIO::installTrackChains (e, s.info);
            s.r.block (64);
            const std::vector<float> data (3000, 0.1f);
            const float* ptrs[] { data.data() };
            e.installClip (0, 0, ptrs, 1, 3000, 3000.0, 1);
            e.installClip (0, 1, ptrs, 1, 3000, 3000.0, 1);
            s.info.clipNames[0][1] = "Keys";
            s.r.block (16);
            juce::String error;

            LoopStacks::Clipboard board;
            expect (LoopStacks::copyLoop (e, s.info, 0, 0, board, error), error);
            expect (LoopStacks::pasteLoop (e, s.info, board, 3, 1, error), error);   // track 4: audio
            s.settle();
            expect (s.clip (3, 1, 0) == data, "pasted");

            // Alt-drag: a copy on an audio track
            expect (LoopStacks::dropLoop (e, s.info, 0, 0, 3, 2, true, error), error);
            s.settle();
            expect (s.clip (3, 2, 0) == data, "copied");
            expect (s.clip (0, 0, 0) == data, "the source is as it was");

            // a plain drag moves it, then the source is cleared
            expect (LoopStacks::dropLoop (e, s.info, 0, 1, 2, 3, false, error), error);
            s.settle();
            expect (s.clip (2, 3, 0) == data, "moved");
            expect (e.slotStatus (0, 1).getState() == ClipState::Empty, "the source is gone once the copy is in");
            expectEquals (s.info.clipNames[2][3], juce::String ("Keys"));
            expect (s.info.clipNames[0][1].isEmpty());

            // back to the instrument track, and to another one: the same again
            expect (LoopStacks::dropLoop (e, s.info, 2, 3, 0, 3, false, error), error);
            expect (LoopStacks::dropLoop (e, s.info, 0, 0, 1, 0, true, error), error);
            s.settle();
            expect (s.clip (0, 3, 0) == data && s.clip (1, 0, 0) == data);
            expectWithinAbsoluteError (s.heard (3).first, 0.1f, 1.0e-4f, "heard as recorded, not through the track's FX");
        }

        beginTest ("a move never clears its source when the copy was refused or the source changed meanwhile");
        {
            StackRig s;
            auto& e = s.e();
            putMono (s.r, 0, 0, 3000, [] (int64_t) { return 0.1f; });
            s.launch (0);
            expect (s.r.state (0, 0) == ClipState::Playing);

            // the target records a take: the engine refuses the copy, so the source must stay
            s.r.cycle (2, 0);
            s.r.run (256);
            expect (s.r.state (2, 0) == ClipState::Recording, "track 3 records a take");
            e.moveClip (0, 0, 2, 0);
            s.settle();
            expect (s.r.state (0, 0) == ClipState::Playing, "the loop is still there: the take refused its copy");
            const auto kept = s.clip (0, 0, 0);
            expect (kept.size() == 3000 && std::abs (kept[1500] - 0.1f) < 1.0e-7f, "as it was");
            juce::String error;
            expect (! LoopStacks::dropLoop (e, s.info, 0, 0, 2, 0, false, error), "a drag onto a take is refused");
            s.settle();
            expect (s.r.state (0, 0) == ClipState::Playing, "and loses nothing");

            // an overdub starts on the source before the move reaches the engine: it is not cleared
            s.r.post (Command::Type::Overdub, 0, 0);
            e.moveClip (0, 0, 1, 1);
            s.settle (256);
            expect (s.r.state (0, 0) == ClipState::Overdubbing, "the overdub goes on, nothing is cleared");
            s.r.post (Command::Type::Overdub, 0, 0);
            s.settle (9600);
            expect (s.r.state (0, 0) == ClipState::Playing);

            // unchanged, it moves
            s.r.cycle (2, 0);   // the take closes
            s.settle (9600);
            expect (s.r.state (2, 0) == ClipState::Playing || s.r.state (2, 0) == ClipState::Stopped);
            expect (LoopStacks::dropLoop (e, s.info, 0, 0, 3, 3, false, error), error);
            s.settle();
            expect (s.r.state (0, 0) == ClipState::Empty, "moved");
            expect (s.r.state (3, 3) != ClipState::Empty);
        }

        beginTest ("a moved loop's name leaves its cell only once the engine has cleared it; a move kept as a copy keeps it");
        {
            StackRig s;
            auto& e = s.e();
            putMono (s.r, 0, 0, 3000, [] (int64_t) { return 0.1f; });
            s.launch (0);
            s.info.clipNames[0][0] = "Riff";
            juce::String error;

            // an overdub reaches the engine before the move's clear: the source stays, and so does its name
            s.r.post (Command::Type::Overdub, 0, 0);
            juce::String note;
            expect (LoopStacks::dropLoop (e, s.info, 0, 0, 1, 1, false, error, &note), error);
            expect (note.isEmpty(), "nothing to say yet: the engine decides");
            s.settle (256);
            expect (s.r.state (0, 0) == ClipState::Overdubbing, "the source was kept");
            expect (s.r.state (1, 1) != ClipState::Empty, "the copy is in");
            expectEquals (s.info.clipNames[0][0], juce::String ("Riff"), "the kept source keeps its name");
            expectEquals (s.info.clipNames[1][1], juce::String ("Riff"));
            expect (s.keptMoves.empty(), "not settled yet");
            s.settle (1920);
            expectEquals (s.info.clipNames[0][0], juce::String ("Riff"), "and still has it once the move is settled");
            expect (s.keptMoves.size() == 1 && s.keptMoves[0] == std::make_pair (0, 0), "the user is told it was a copy");
            expect (s.info.pendingMoves.empty());
            s.keptMoves.clear();
            s.r.post (Command::Type::Overdub, 0, 0);
            s.settle (9600);
            expect (s.r.state (0, 0) == ClipState::Playing);

            // a move the engine carries out: named until it is cleared, then the name has moved
            expect (LoopStacks::dropLoop (e, s.info, 0, 0, 2, 2, false, error, &note), error);
            expect (note.isEmpty());
            expectEquals (s.info.clipNames[0][0], juce::String ("Riff"), "still there until the engine clears it");
            s.settle();
            expect (s.r.state (0, 0) == ClipState::Empty, "moved");
            expect (s.info.clipNames[0][0].isEmpty(), "its name went with it");
            expectEquals (s.info.clipNames[2][2], juce::String ("Riff"));
            s.settle (1920);
            expect (s.keptMoves.empty() && s.info.pendingMoves.empty(), "a real move is not reported as a copy");
        }

        beginTest ("a loop stack moved from an instrument track to an audio track keeps its members");
        {
            StackRig s;
            auto& e = s.e();
            e.setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
            ProjectIO::installTrackChains (e, s.info);
            s.r.block (64);
            auto st = std::make_shared<LoopStack>();
            st->length = 3000;
            st->exactLength = 3000.0;
            st->sourceScene = 0;
            for (const float level : { 0.06f, 0.04f })
            {
                LoopStackMember m;
                m.name = "Member";
                m.sourceTrack = 1;
                m.length = 3000;
                m.exactLength = 3000.0;
                m.audio = std::make_shared<std::vector<std::vector<float>>> (1, std::vector<float> (3000, level));
                st->members.push_back (std::move (m));
            }
            std::vector<float> left, right;
            LoopStacks::renderMix (*st, left, right);
            const auto tag = LoopStacks::newTag();
            const float* ptrs[] { left.data(), right.data() };
            expect (e.installClip (0, 0, ptrs, 2, 3000, 3000.0, 1, tag));
            st->tag = tag;
            s.info.loopStacks[0][0] = st;
            s.info.clipNames[0][0] = "Stack";
            s.settle();
            expect (s.stack (0, 0) == st.get(), "a live stack");
            const auto mix = s.clip (0, 0, 0);

            juce::String error, note;
            expect (LoopStacks::dropLoop (e, s.info, 0, 0, 2, 1, false, error, &note), error);
            expect (note.isEmpty(), note);
            for (int i = 0; i < 4; ++i)
                s.settle();
            expect (s.r.state (0, 0) == ClipState::Empty && s.stack (0, 0) == nullptr, "moved");
            expect (s.stack (2, 1) != nullptr && s.stack (2, 1)->members.size() == 2, "with its members");
            expect (s.clip (2, 1, 0) == mix, "the same audio");
            expectEquals (s.info.clipNames[2][1], juce::String ("Stack"));
        }

        beginTest ("a loop stack moved before its mix was bound to it is not lost");
        {
            StackRig s;
            auto& e = s.e();
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 2000, [] (int64_t) { return 0.1f; });
            juce::String error;
            expect (LoopStacks::dropScene (e, s.info, 0, 0, 1, error), error);
            s.r.block (64);   // the mix is in the slot, the model has not seen it yet (no UI tick)
            expect (s.stack (0, 1) != nullptr && s.stack (0, 1)->tag == 0);
            juce::String note;
            expect (LoopStacks::dropLoop (e, s.info, 0, 1, 3, 3, false, error, &note), error);
            for (int i = 0; i < 4; ++i)
                s.settle();
            const auto* kept = s.stack (0, 1) != nullptr ? s.stack (0, 1) : s.stack (3, 3);
            expect (kept != nullptr && kept->members.size() == 2, "the stack and its members are still there");
            expect (s.r.state (0, 1) != ClipState::Empty && note.contains ("not moved"), "kept as a copy, and said so");

            // bound, the same move carries the stack across
            expect (LoopStacks::dropLoop (e, s.info, 0, 1, 2, 3, false, error, &note), error);
            s.settle();
            s.settle();
            expect (s.r.state (0, 1) == ClipState::Empty && s.stack (0, 1) == nullptr, "moved");
            expect (s.stack (2, 3) != nullptr && s.stack (2, 3)->members.size() == 2, "with its members");
        }

        beginTest ("a drag the engine cannot take says it was not moved or copied (not 'pasted')");
        {
            StackRig s;
            auto& e = s.e();
            e.setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
            ProjectIO::installTrackChains (e, s.info);
            s.r.block (64);
            std::vector<float> data (3000, 0.1f);
            const float* ptrs[] { data.data() };
            e.installClip (0, 0, ptrs, 1, 3000, 3000.0, 1);
            s.settle();
            s.info.clipNames[0][0] = "Keys";
            Command none;
            while (e.post (none)) {}   // the engine's queue is full
            juce::String error;
            expect (! LoopStacks::dropLoop (e, s.info, 0, 0, 2, 0, false, error));
            expect (error.contains ("not moved") && ! error.contains ("paste"), error);
            expect (! LoopStacks::dropLoop (e, s.info, 0, 0, 2, 0, true, error));
            expect (error.contains ("not copied") && ! error.contains ("paste"), error);
            s.settle();
            expect (s.r.state (0, 0) != ClipState::Empty && s.r.state (2, 0) == ClipState::Empty, "nothing changed");
            expectEquals (s.info.clipNames[0][0], juce::String ("Keys"));
        }

        beginTest ("a stack copies as a stack with its own members' settings; paste replaces, a recording slot refuses");
        {
            StackRig s;
            auto& e = s.e();
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 2000, [] (int64_t) { return 0.1f; });
            juce::String error;
            expect (LoopStacks::dropScene (e, s.info, 0, 0, 1, error), error);
            s.settle();
            LoopStacks::Clipboard board;
            expect (LoopStacks::copyLoop (e, s.info, 0, 1, board, error), error);
            expect (board.stack != nullptr);
            expect (LoopStacks::pasteLoop (e, s.info, board, 1, 0, error), error);   // onto an occupied cell
            s.settle();
            expect (s.stack (1, 0) != nullptr && s.stack (1, 0) != s.stack (0, 1));
            expectWithinAbsoluteError (s.clip (1, 0, 0)[3], 0.3f, 1.0e-6f);
            expect (LoopStacks::setMember (s.info, 1, 0, 1, 0.0f, 0.0f, false));
            expect (LoopStacks::remixNow (e, s.info, 1, 0));
            s.settle();
            expectWithinAbsoluteError (s.clip (1, 0, 0)[3], 0.2f, 1.0e-6f);
            expectWithinAbsoluteError (s.clip (0, 1, 0)[3], 0.3f, 1.0e-6f);

            s.r.source = [] (int64_t, int) { return 0.01f; };
            s.r.cycle (2, 3);
            s.r.run (480);
            expect (! LoopStacks::pasteLoop (e, s.info, board, 2, 3, error) && error.containsIgnoreCase ("recording"));
            expect (! LoopStacks::copyLoop (e, s.info, 3, 3, board, error), "an empty cell copies nothing");
            expect (board.stack != nullptr, "and leaves the clipboard alone");
        }
    }
};

static CopyLoopTest copyLoopTest;
