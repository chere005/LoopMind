// The click track: the metronome as a track (docs/DESIGN.md "Metronome").

#include "TestRig.h"
#include "model/Project.h"
#include "model/SceneState.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lmtest;

struct Clicks
{
    Clicks() : rig (48000.0, 20.0, 0, 2)
    {
        rig.source = [] (int64_t, int) { return 0.0f; };
        rig.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
        rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        rig.block (64);
    }
    Engine& e() { return *rig.engine; }
    void loop (int track, int scene, float value = 0.0f)
    {
        std::vector<float> data (24000, value);
        const float* ptrs[] { data.data() };
        e().installClip (track, scene, ptrs, 1, 24000, 0.0, 1);
        rig.block (64);
    }
    void launch (int scene)
    {
        rig.post (Command::Type::LaunchScene, 0, scene);
        rig.run (48000);
    }
    /** Peaks of the first output pair over a second. */
    std::pair<float, float> peaks (int64_t samples = 48000)
    {
        std::pair<float, float> p {};
        rig.onBlock = [&] (int n)
        {
            for (int i = 0; i < n; ++i)
            {
                p.first = std::max (p.first, std::abs (rig.out[0][(size_t) i]));
                p.second = std::max (p.second, std::abs (rig.out[1][(size_t) i]));
            }
        };
        rig.run (samples);
        rig.onBlock = nullptr;
        return p;
    }
    Rig rig;
    ProjectInfo project;
};

class ClickTrackTest : public juce::UnitTest
{
public:
    ClickTrackTest() : juce::UnitTest ("ClickTrack", "LoopMind") {}

    void runTest() override
    {
        beginTest ("adding it turns the click on in every scene and never starts the transport");
        {
            Clicks c;
            c.e().addClickTrack();
            c.rig.run (4800);
            expect (c.e().clickTrack().exists.load());
            expect (c.e().transport().metronomeOn.load());
            expect (! c.e().transport().running.load());
            for (const auto& mute : c.e().clickTrack().mutes)
                expect (! mute.load());
            expectEquals (c.e().transport().numTracks.load(), 2);
        }

        beginTest ("its mute is the scene's; a scene change moves neither the transport nor a loop's phase");
        {
            Clicks c, plain;
            for (auto* s : { &c, &plain })
            {
                s->loop (0, 0);
                s->loop (0, 1);
                s->rig.post (Command::Type::SetMetronome, 0, 0, 1);
            }
            c.e().addClickTrack();
            c.e().clickTrack().mutes[1].store (true);
            for (int scene : { 0, 1, 0 })
            {
                c.launch (scene);
                plain.launch (scene);
                expectEquals (c.e().transport().activeScene.load(), scene);
                expect (c.e().transport().metronomeOn.load() == (scene == 0));
                expect (c.e().transport().running.load());
                expectEquals (c.e().transport().position.load(), plain.e().transport().position.load());
                expectEquals (c.e().slotStatus (0, scene).anchor.load(), plain.e().slotStatus (0, scene).anchor.load());
                const auto peak = c.peaks().first;
                plain.peaks();
                expect (scene == 0 ? peak > 0.05f : peak < 1.0e-5f, "peak " + juce::String (peak));
            }
            expectEquals (c.rig.callbackAllocations, 0LL);

            // the transport's click button and the track show one state
            c.rig.engine->postAction (Action::ToggleMetronome);
            c.rig.block (64);
            expect (c.e().clickTrack().mutes[0].load());
            c.launch (1);
            c.rig.engine->postAction (Action::ToggleMetronome);
            c.rig.block (64);
            expect (! c.e().clickTrack().mutes[1].load());
            expect (c.e().clickTrack().mutes[0].load());
        }

        beginTest ("solo covers it as any track, and never a count-in");
        {
            Clicks c;
            c.loop (0, 0, 0.2f);
            c.e().addClickTrack();
            c.launch (0);
            c.e().trackParams (0).solo.store (true);
            c.rig.run (9600);
            expectWithinAbsoluteError (c.peaks().first, 0.2f, 0.005f);   // the loop alone
            c.e().trackParams (0).solo.store (false);
            c.e().clickTrack().solo.store (true);
            c.rig.run (9600);
            // the loop is a steady 0.2: without it the output averages to nothing
            double sum = 0.0;
            c.rig.onBlock = [&] (int n) { for (int i = 0; i < n; ++i) sum += c.rig.out[0][(size_t) i]; };
            c.rig.run (48000);
            c.rig.onBlock = nullptr;
            expectWithinAbsoluteError (sum / 48000.0, 0.0, 0.002);
            expect (c.peaks().first > 0.05f);

            Clicks counting;
            counting.e().addClickTrack();
            counting.e().setClickMuted (true);
            counting.e().trackParams (1).solo.store (true);
            counting.rig.post (Command::Type::SetMode, 0, 0, 1);
            counting.rig.post (Command::Type::SetCountIn, 0, 0, 1);
            counting.rig.block (64);
            expect (! counting.e().transport().metronomeOn.load());
            counting.rig.post (Command::Type::Cycle, 0, 0);
            expect (counting.peaks().first > 0.05f, "the count-in clicks");
        }

        beginTest ("pan moves it on a stereo output; its level is the metronome's");
        {
            Clicks c;
            c.e().addClickTrack();
            c.rig.post (Command::Type::TransportPlay);
            c.e().clickTrack().pan.store (-1.0f);
            c.rig.run (9600);
            const auto left = c.peaks();
            expect (left.first > 0.05f && left.second < 1.0e-4f);
            c.e().clickTrack().pan.store (0.0f);
            c.rig.post (Command::Type::SetMetronomeLevel, 0, 0, 0, 0.0);
            c.rig.run (9600);
            expect (c.peaks().first < 1.0e-4f);
        }

        beginTest ("removing it leaves the click as the scene had it");
        for (const bool muted : { false, true })
        {
            Clicks c;
            c.e().addClickTrack();
            c.e().setClickMuted (muted);
            c.rig.block (64);
            c.e().removeClickTrack();
            c.rig.block (64);
            expect (! c.e().clickTrack().exists.load());
            expect (c.e().transport().metronomeOn.load() != muted);
        }

        beginTest ("copied with a scene, saved and opened again; a project without one has none");
        {
            Clicks c;
            c.e().addClickTrack();
            c.rig.block (64);
            c.e().clickTrack().mutes[2].store (true);
            c.e().clickTrack().pan.store (0.25f);
            c.e().clickTrack().solo.store (true);
            SceneStates::copyScene (c.e(), c.project, 2, 3);
            expect (c.e().clickTrack().mutes[3].load());
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindClick-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            juce::String error;
            expect (ProjectIO::save (c.e(), c.project, folder, error), error);
            const auto saved = juce::JSON::parse (file);
            expect ((bool) saved.getProperty ("metronome", false));   // what an older LoopMind plays

            Clicks open;
            expect (ProjectIO::load (open.e(), open.project, folder, error), error);
            open.rig.run (512);
            const auto& click = open.e().clickTrack();
            expect (click.exists.load() && click.solo.load());
            expectWithinAbsoluteError (click.pan.load(), 0.25f, 0.001f);
            for (int s = 0; s < 8; ++s)
                expect (click.mutes[(size_t) s].load() == (s == 2 || s == 3));

            saved.getDynamicObject()->removeProperty ("clickTrack");
            file.replaceWithText (juce::JSON::toString (saved));
            expect (ProjectIO::load (open.e(), open.project, folder, error), error);
            open.rig.run (512);
            expect (! open.e().clickTrack().exists.load());
            expect (open.e().transport().metronomeOn.load());
            folder.deleteRecursively (false);
        }
    }
};

ClickTrackTest clickTrackTest;
} // namespace
