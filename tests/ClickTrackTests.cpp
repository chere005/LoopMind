// The click track: the metronome as a track (docs/DESIGN.md "Metronome").

#include "TestRig.h"
#include "model/Project.h"
#include "model/ProjectExport.h"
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
    /** Where clicks start over the next `samples`, counted from now (a click rings for less than 0.1 s). */
    std::vector<int> onsets (int samples)
    {
        std::vector<int> found;
        int at = 0, quiet = 4800;
        rig.onBlock = [&] (int n)
        {
            for (int i = 0; i < n; ++i, ++at)
            {
                const bool loud = std::abs (rig.out[0][(size_t) i]) > 1.0e-4f;
                if (loud && quiet >= 4800)
                    found.push_back (at);
                quiet = loud ? 0 : quiet + 1;
            }
        };
        rig.run (samples);
        rig.onBlock = nullptr;
        return found;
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

        const auto expectClicks = [this] (const std::vector<int>& found, std::vector<int> wanted, const char* what)
        {
            juce::String shown;
            for (const auto f : found) shown << f << " ";
            expectEquals ((int) found.size(), (int) wanted.size(), juce::String (what) + ": " + shown);
            for (size_t i = 0; i < std::min (found.size(), wanted.size()); ++i)
                expect (std::abs (found[i] - wanted[i]) <= 8, juce::String (what) + ": " + shown);
        };

        beginTest ("in the Multitrack it lands on the song's beats, after a locate and over a loop's end");
        {
            Clicks c;
            c.e().addClickTrack();
            c.e().setAppMode (AppMode::Song);
            c.e().song().setStopAtEnd (false);
            c.rig.run (9600);
            expectClicks (c.onsets (48000), {}, "stopped");
            c.e().song().play();
            expectClicks (c.onsets (90000), { 0, 24000, 48000, 72000 }, "from the top");
            c.e().song().locate (130000);
            expectClicks (c.onsets (48000), { 14000, 38000 }, "after a locate");
            c.e().song().setLoop (60000, 110000, true);
            c.e().song().locate (60000);
            expectClicks (c.onsets (100000), { 12000, 36000, 62000, 86000 }, "over the loop's end");
            c.e().song().setLoop (0, 0, false);
            expect (! c.e().transport().running.load(), "the looper stays stopped");
            c.e().song().locate (0);
            c.e().setSongClickOn (false);
            expectClicks (c.onsets (48000), {}, "muted for the song");
            expect (! c.e().clickTrack().mutes[0].load(), "the scene's mute is its own");
            c.e().removeClickTrack();
            c.e().setClickMuted (false);
            expectClicks (c.onsets (48000), {}, "no click track: the song has no click");
            expectEquals (c.rig.callbackAllocations, 0LL);
        }

        beginTest ("with the song and the looper running there is one click, of what Play controls");
        {
            Clicks c;
            c.e().addClickTrack();
            c.e().song().setStopAtEnd (false);
            c.rig.post (Command::Type::TransportPlay);
            c.rig.run (64 * 125);   // the looper is 8000 ahead
            c.e().setAppMode (AppMode::Song);
            c.e().song().play();
            c.rig.run (9600);
            expect (c.e().transport().running.load());
            const auto song = (int) (c.e().song().position() % 24000);
            const auto looper = (int) (c.e().transport().position.load() % 24000);
            expect (std::abs (song - looper) > 1000);
            expectClicks (c.onsets (48000), { 24000 - song, 48000 - song }, "the song's");
            c.e().setSongClickOn (false);
            expectClicks (c.onsets (48000), {}, "the song's is off: the looper's does not take over");
            c.e().setAppMode (AppMode::Loop);
            const auto now = (int) (c.e().transport().position.load() % 24000);
            expectClicks (c.onsets (48000), { 24000 - now, 48000 - now }, "the looper's");
        }

        beginTest ("the click button in the Multitrack: on and off for the song, and it never starts the looper");
        {
            Clicks c;
            c.e().setAppMode (AppMode::Song);
            const auto press = [&] { c.e().postAction (Action::ToggleMetronome); c.rig.run (512); };
            press();   // no click track yet: it adds one, and the loops' click stays off
            expect (c.e().clickTrack().exists.load() && c.e().songClickOn());
            expect (! c.e().transport().metronomeOn.load());
            press();
            expect (! c.e().songClickOn() && c.e().clickTrack().exists.load());
            press();
            expect (c.e().songClickOn());
            expect (! c.e().transport().running.load());
            c.e().setAppMode (AppMode::Loop);
            press();
            expect (c.e().transport().running.load() && c.e().transport().metronomeOn.load());
        }

        beginTest ("the Multitrack's switch: off is silent and leaves the loops' click, on is heard whatever the mute was");
        {
            Clicks c;
            c.e().setAppMode (AppMode::Song);
            expect (! c.e().songClickEnabled());
            c.e().setSongClickEnabled (false);   // nothing to switch off: no click track comes of it
            expect (! c.e().clickTrack().exists.load() && ! c.e().songClickEnabled());
            c.e().addClickTrack();
            c.rig.run (512);
            expect (c.e().songClickEnabled() && c.e().transport().metronomeOn.load());
            c.e().setSongClickEnabled (false);
            c.rig.run (512);
            expect (! c.e().songClickEnabled() && ! c.e().songClickOn());
            expect (c.e().clickTrack().exists.load() && c.e().transport().metronomeOn.load());
            c.e().postAction (Action::ToggleMetronome);   // the button at the top brings it back
            c.rig.run (512);
            expect (c.e().songClickEnabled() && c.e().songClickOn());
            c.e().setSongClickOn (false);
            expect (c.e().songClickEnabled(), "muted is not off");
            c.e().setSongClickEnabled (false);
            c.e().setSongClickEnabled (true);
            expect (c.e().songClickOn());
            c.e().setSongClickEnabled (false);
            c.e().removeClickTrack();
            c.e().addClickTrack();
            expect (c.e().songClickEnabled() && c.e().songClickOn());
        }

        beginTest ("the click is in no export of the timeline");
        {
            Clicks c;
            auto take = std::make_shared<SongTake>();
            take->channels.assign (1, std::vector<float> (48000, 0.1f));
            c.project.songTracks.push_back (ProjectIO::makeSongTrack (0, "One"));
            SongItem item;
            item.id = c.project.songNextId++;
            item.take = take;
            item.length = take->length();
            c.project.songItems.push_back (item);
            ProjectIO::installSongTracks (c.e(), c.project);
            const auto folder = juce::File::createTempFile ("click-export");
            expect (folder.createDirectory().wasOk());
            juce::MemoryBlock files[2];
            for (int with = 0; with < 2; ++with)
            {
                if (with == 1)
                {
                    c.e().addClickTrack();
                    c.rig.run (512);
                }
                ProjectHistory history;
                juce::String error;
                expect (history.push (c.e(), c.project, error), error);
                auto job = std::make_unique<ProjectExport>();
                expect (job->prepare (*history.current(), true, 0, false, folder), job->error);
                job->run();
                expect (job->result.loadFileAsData (files[with]) && files[with].getSize() > 48000);
            }
            expect (files[0] == files[1]);
            expect (folder.deleteRecursively());
        }

        beginTest ("a loop started alone in the active scene joins the click when it is on there, and starts from its top when it is muted there");
        {
            // Anchors by hand: `top` is the sample of the press, `grid` the click's last loop boundary before it.
            const auto press = [&] (Clicks& c, int scene, bool take, bool joins, const char* what)
            {
                for (int t = 0; t < 2; ++t)
                    c.rig.post (Command::Type::StopTrack, t, scene);
                c.rig.run (512);
                for (int64_t i = 0; i < 7040; i += 64)
                    c.rig.block (64);
                expect (c.e().transport().running.load(), what);
                const auto origin = c.e().transport().origin.load();
                const auto top = c.e().transport().position.load();
                expect ((top - origin) % 24000 != 0, what);
                const auto grid = origin + (top - origin) / 24000 * 24000;
                c.rig.post (take ? Command::Type::Cycle : Command::Type::Launch, take ? 1 : 0, scene);
                c.rig.block (64);
                expectEquals (c.e().slotStatus (take ? 1 : 0, scene).anchor.load(), joins ? grid : top, what);
                expectEquals (c.e().transport().origin.load(), joins ? origin : top, what);
            };
            for (const bool take : { false, true })
            {
                {
                    Clicks c;   // muted in scene 2 by its own button, on in scene 1
                    c.loop (0, 0);
                    c.loop (0, 1);
                    c.e().addClickTrack();
                    c.e().clickTrack().mutes[1].store (true);
                    c.launch (0);
                    c.launch (1);
                    press (c, 1, take, false, "muted here: from its top");
                }
                {
                    Clicks c;   // switched off with M in scene 1, still on in scene 2
                    c.loop (0, 0);
                    c.loop (0, 1);
                    c.e().addClickTrack();
                    c.launch (0);
                    c.e().setClickMuted (true);
                    c.rig.block (64);
                    c.launch (1);
                    expect (c.e().transport().metronomeOn.load());
                    press (c, 1, take, true, "heard here: on its grid");
                }
            }
        }

        beginTest ("removing it hands its state over at once, and a new project's metronome is what the button showed");
        for (const bool muted : { false, true })
        {
            Clicks c;
            c.loop (0, 0);
            c.loop (0, 1);
            c.e().addClickTrack();
            c.launch (0);
            c.e().setClickMuted (muted);
            c.launch (1);
            c.e().setClickMuted (! muted);   // the last press was the opposite, in the other scene
            c.launch (0);
            expect (c.e().transport().metronomeOn.load() != muted);
            if (muted)
                ProjectIO::resetMixer (c.e());
            else
                c.e().removeClickTrack();
            const auto peak = c.peaks().first;   // from the very next sample
            expect (muted ? peak < 1.0e-5f : peak > 0.05f, juce::String (peak));
            expect (c.e().transport().metronomeOn.load() != muted);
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
            c.e().setSongClickOn (false);
            SceneStates::copyScene (c.e(), c.project, 2, 3);
            expect (c.e().clickTrack().mutes[3].load());
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindClick-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            juce::String error;
            expect (ProjectIO::save (c.e(), c.project, folder, error), error);
            expect (! juce::JSON::parse (file).getProperty ("clickTrack", {}).hasProperty ("songOff"));   // muted, not off
            c.e().setSongClickEnabled (false);
            expect (ProjectIO::save (c.e(), c.project, folder, error), error);
            const auto saved = juce::JSON::parse (file);
            expect ((bool) saved.getProperty ("metronome", false));   // what an older LoopMind plays

            Clicks open;
            expect (ProjectIO::load (open.e(), open.project, folder, error), error);
            open.rig.run (512);
            const auto& click = open.e().clickTrack();
            expect (click.exists.load() && click.solo.load() && click.songMute.load() && click.songOff.load());
            expectWithinAbsoluteError (click.pan.load(), 0.25f, 0.001f);
            for (int s = 0; s < 8; ++s)
                expect (click.mutes[(size_t) s].load() == (s == 2 || s == 3));

            saved.getProperty ("clickTrack", {}).getDynamicObject()->removeProperty ("songOff");
            file.replaceWithText (juce::JSON::toString (saved));   // a muted click from before the switch: on, muted
            expect (ProjectIO::load (open.e(), open.project, folder, error), error);
            open.rig.run (512);
            expect (open.e().songClickEnabled() && ! open.e().songClickOn());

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
