// Track slots: which of the 16 switches hold a track, what adding, removing and reordering do
// (docs/DESIGN.md "Track slots").

#include "TestRig.h"
#include "model/BoardController.h"
#include "model/InstrumentTracks.h"
#include "model/LoopStack.h"
#include "model/MidiTakes.h"
#include "model/Project.h"
#include "model/ProjectState.h"
#include "model/SceneState.h"
#include "model/SongModel.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lmtest;

struct Desk
{
    explicit Desk (bool defaults = true) : rig (48000.0, 20.0, 0, 1), controller (*rig.engine, project, juce::File())
    {
        rig.source = [this] (int64_t, int) { return input; };
        rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        rig.block (64);
        controller.onStatus = [this] (const juce::String& m) { messages.add (m); };
        if (defaults)
            ProjectIO::installDefaultTracks (e(), project);
        controller.projectChanged();
        settle();
    }
    Engine& e() { return *rig.engine; }
    TrackSlots slots() { return e().trackSlots(); }
    void settle (int rounds = 4)
    {
        for (int i = 0; i < rounds; ++i)
        {
            rig.block (64);
            e().service();
            controller.update();
        }
    }
    void put (int track, int scene, float value = 0.1f, int64_t length = 4800)
    {
        std::vector<float> data ((size_t) length, value);
        const float* ptrs[] { data.data() };
        e().installClip (track, scene, ptrs, 1, length, 0.0, 1);
        settle();
    }
    float at (int track, int scene)
    {
        ClipSnapshot snap;
        return e().readClip (track, scene, snap) && snap.length > 100 ? snap.audio->channel (0)[100] : 0.0f;
    }
    void board (int track)
    {
        const juce::uint8 down[] { 0xb0, (juce::uint8) (28 + track), 127 }, up[] { 0xb0, (juce::uint8) (28 + track), 0 };
        juce::MidiBuffer a, b;
        a.addEvent (down, 3, 0);
        b.addEvent (up, 3, 0);
        rig.block (64, &a);
        rig.run (128);
        rig.block (64, &b);
        settle();
    }
    void key (int track)
    {
        for (const bool down : { true, false })
        {
            Command c;
            c.type = Command::Type::TrackButton;
            c.track = track;
            c.flag = down;
            e().post (c);
            rig.run (256);
        }
        settle();
    }
    void action (Action a)
    {
        e().postAction (a);
        settle();
    }
    bool isAudio (int track, int scene) { return e().getSceneInstrument (track, scene) == nullptr; }

    float input = 0.0f;
    Rig rig;
    ProjectInfo project;
    BoardController controller;
    juce::StringArray messages;
};

juce::File folderFor (const char* name)
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile (juce::String (name) + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
    f.createDirectory();
    return f;
}

class TrackSlotTest : public juce::UnitTest
{
public:
    TrackSlotTest() : juce::UnitTest ("TrackSlots", "LoopMind") {}

    void runTest() override
    {
        beginTest ("slots: used, next, nearest, free, with and without");
        {
            const auto s = TrackSlots { 1, 0 }.with (4);
            expect (s.count == 5 && s.number() == 2 && s.used (0) && ! s.used (1) && s.used (4) && ! s.used (5));
            expect (s.next (0) == 4 && s.previous (4) == 0 && s.next (4) == -1 && s.nearest (3) == 0 && s.nearest (15) == 4);
            expect (s.free() == 1 && s.free (4) == 5);
            expect (s.without (4) == TrackSlots { 1, 0 });
            const auto places = s.with (5).moved (5, 0);
            expect (places[5] == 0 && places[0] == 4 && places[4] == 5 && places[2] == 2);
            const auto down = s.with (5).moved (0, 5);
            expect (down[0] == 5 && down[4] == 0 && down[5] == 4 && s.moved (0, 2)[0] == 0);
            const auto high = TrackSlots { 5, 0 }.without (0).without (1);
            expect (high.nearest (0) == 2 && high.number() == 3);
            TrackSlots all { 16, 0 };
            expect (all.full() && all.free (4) == -1 && all.without (2).free (4) == 2);
        }

        beginTest ("a new project: track 1 audio, track 5 an instrument, in every scene");
        {
            Desk d;
            expect (d.slots() == TrackSlots { 1, 0 }.with (4));
            for (int s = 0; s < kDefaultSceneCount; ++s)
            {
                expect (d.isAudio (0, s));
                expectEquals (d.e().sceneValues (4, s).preset, InstrumentPresets::defaultIndex());
            }
            expectEquals (d.e().transport().selectedTrack.load(), 0);
            expect (d.e().trackParams (4).monitor.load());
        }

        beginTest ("adding: audio takes the lowest free slot, an instrument the lowest from 5 up");
        {
            Desk d;
            d.action (Action::AddTrack);
            expect (d.slots().used (1) && d.isAudio (1, 0) && d.e().transport().selectedTrack.load() == 1);
            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (d.e(), d.project, InstrumentPresets::indexOf ("ladder-lead"), created, error), error);
            d.settle();
            expectEquals (created, 5);
            for (int s = 0; s < kDefaultSceneCount; ++s)
                expect (! d.isAudio (5, s));
            d.e().setTrackSlots (TrackSlots { 16, 0 }.without (2), kDefaultSceneCount);
            d.settle();
            expect (InstrumentTracks::addInstrumentTrack (d.e(), d.project, 0, created, error), error);
            d.settle();
            expectEquals (created, 2);   // 5 to 16 are taken
            expect (! InstrumentTracks::addInstrumentTrack (d.e(), d.project, 0, created, error));
            const auto selected = d.e().transport().selectedTrack.load();
            d.action (Action::AddTrack);
            expect (d.slots().full() && d.e().transport().selectedTrack.load() == selected);
        }

        beginTest ("a board switch or a keyboard's button on an unused slot adds that track and starts its take");
        {
            Desk d;
            d.input = 0.2f;
            d.board (2);
            expect (d.slots().used (2) && ! d.slots().used (1) && ! d.slots().used (3));
            expect (d.isAudio (2, 0));
            expect (d.rig.state (2, 0) == ClipState::Recording);
            expect (d.e().trackParams (2).monitor.load() && d.e().recordsBoardInput (2));

            Desk k;
            k.key (6);
            expect (k.slots().used (6) && ! k.slots().used (5));
            expect (! k.isAudio (6, 0));
            expectEquals (k.e().sceneValues (6, 0).preset, InstrumentPresets::defaultIndex());   // what the keys play
            expect (k.rig.state (6, 0) == ClipState::Recording);
            expectEquals (k.rig.callbackAllocations, 0LL);
            expect (k.e().trackParams (0).monitor.load(), "an instrument needs no input: track 1 is still heard");
            expect (k.e().trackParams (6).monitor.load());
        }

        beginTest ("an unused slot is silent: it holds no MON, whatever opens the gap");
        for (const int how : { 0, 1, 2 })
        {
            Desk d (false);   // one track, its MON off (it is heard through the hardware)
            d.input = 0.3f;
            d.e().setTrackMonitor (0, false);
            d.e().trackParams (2).monitor.store (true);   // (as a mixer reset leaves a slot not in use yet)
            d.settle();
            int created = -1;
            juce::String error;
            if (how == 0)
                expect (InstrumentTracks::addInstrumentTrack (d.e(), d.project, 0, created, error), error);
            else if (how == 1)
                d.key (4);
            else
                d.e().trackParams (2).monitor.store (true);
            d.settle();
            if (how == 2)
            {
                // even a switch left on there is not heard
                expect (InstrumentTracks::addInstrumentTrack (d.e(), d.project, 0, created, error), error);
                d.settle();
                d.e().trackParams (2).monitor.store (true);
                d.settle();
            }
            else
                for (int t = 0; t < 4; ++t)
                    expect (! d.e().trackParams (t).monitor.load(), "track " + juce::String (t + 1));
            expect (d.slots() == TrackSlots { 1, 0 }.with (4));
            d.rig.run (24000);
            float peak = 0.0f;
            for (int i = 0; i < d.rig.lastBlock; ++i)
                peak = std::max (peak, std::abs (d.rig.out[0][(size_t) i]));
            expect (peak < 1.0e-4f, "way " + juce::String (how) + ": " + juce::String (peak));
        }

        beginTest ("a new project's first track is heard, wherever the last one's first track was");
        {
            Desk d;
            d.action (Action::AddTrack);
            d.controller.removeTrack (0);
            d.settle();
            expect (d.slots().nearest (0) == 1);
            // as MainComponent::newProject: all of it posted before the engine applies any of it
            d.rig.post (Command::Type::ResetAll);
            ProjectIO::resetMixer (d.e());
            d.project = ProjectInfo();
            ProjectIO::installTrackChains (d.e(), d.project);
            ProjectIO::installDefaultTracks (d.e(), d.project);
            d.controller.projectChanged();
            expect (d.controller.loadStartupSound (true, 0));
            d.settle();
            expect (d.slots() == TrackSlots { 1, 0 }.with (4));
            expect (d.e().trackParams (0).monitor.load() && ! d.e().trackParams (1).monitor.load());
        }

        beginTest ("the selection steps over unused slots; an unused slot is never chosen or launched");
        {
            Desk d;
            d.action (Action::NextTrack);
            expectEquals (d.e().transport().selectedTrack.load(), 4);
            d.action (Action::NextTrack);
            expectEquals (d.e().transport().selectedTrack.load(), 4);
            d.action (Action::PrevTrack);
            expectEquals (d.e().transport().selectedTrack.load(), 0);
            d.rig.post (Command::Type::Select, 3, 0);
            d.settle();
            expectEquals (d.e().transport().selectedTrack.load(), 0);
            d.rig.post (Command::Type::Cycle, 3, 0);
            d.settle();
            expect (d.rig.state (3, 0) == ClipState::Empty);
            expectEquals (d.e().countBoardTracks (d.slots().count), 1);
        }

        beginTest ("removing a track frees its slot and leaves the others in theirs");
        {
            Desk d;
            d.action (Action::AddTrack);
            d.put (4, 0);
            d.controller.removeTrack (0);
            d.settle();
            expect (! d.slots().used (0) && d.slots().used (1) && d.slots().used (4));
            expect (d.e().trackParams (1).monitor.load() && ! d.e().trackParams (0).monitor.load());
            expect (d.rig.state (4, 0) != ClipState::Empty);
            d.action (Action::AddTrack);
            expect (d.slots().used (0) && d.isAudio (0, 0));

            // the one that has the guitar's MON, below the instrument's slot: another audio track gets it
            expect (d.e().trackParams (0).monitor.load() && ! d.e().trackParams (1).monitor.load());
            d.controller.removeTrack (0);
            d.settle();
            expect (! d.slots().used (0) && d.slots().used (4));
            expect (d.e().trackParams (1).monitor.load() && ! d.e().trackParams (0).monitor.load());
            d.action (Action::AddTrack);

            // one with loops, through the undo history
            d.put (1, 2, 0.4f);
            d.rig.post (Command::Type::StopAll);
            d.settle (40);
            ProjectHistory history;
            juce::String error;
            expect (history.push (d.e(), d.project, error), error);
            expect (history.deleteLoopTrack (1, d.e(), d.project, error), error);
            d.settle();
            expect (! d.slots().used (1) && d.slots().used (4) && d.rig.state (4, 0) != ClipState::Empty);
            expect (history.step (false, d.e(), d.project, error), error);
            d.settle();
            expect (d.slots().used (1));
            expectWithinAbsoluteError (d.at (1, 2), 0.4f, 1.0e-4f);
        }

        beginTest ("saved and opened: unused slots stay unused and hold nothing");
        {
            const auto folder = folderFor ("LoopMindSlots-");
            juce::String error;
            {
                Desk d;
                d.put (4, 1, 0.3f);
                expect (ProjectIO::save (d.e(), d.project, folder, error), error);
            }
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            auto root = juce::JSON::parse (file);
            expectEquals ((int) root.getProperty ("numTracks", 0), 5);
            expect ((bool) root.getProperty ("tracks", {})[2].getProperty ("unused", false));
            expect (! root.getProperty ("tracks", {})[2].hasProperty ("volume"));
            Desk o (false);
            expect (ProjectIO::load (o.e(), o.project, folder, error), error);
            o.settle();
            expect (o.slots() == TrackSlots { 1, 0 }.with (4));
            expect (! o.isAudio (4, 0) && o.isAudio (0, 0));
            expectWithinAbsoluteError (o.at (4, 1), 0.3f, 1.0e-4f);
            for (int t = 1; t < 4; ++t)
                expect (! o.e().trackParams (t).monitor.load());

            // a project from before has every track it says
            for (auto& track : *root.getProperty ("tracks", {}).getArray())
                track.getDynamicObject()->removeProperty ("unused");
            expect (file.replaceWithText (juce::JSON::toString (root)));
            expect (ProjectIO::load (o.e(), o.project, folder, error), error);
            o.settle();
            expect (o.slots() == TrackSlots { 5, 0 });
            folder.deleteRecursively();
        }

        beginTest ("reorder: everything a track owns moves over the same slots, and undo brings it back");
        {
            Desk d;
            d.action (Action::AddTrack);                 // tracks 1, 2 and 5
            d.put (0, 0, 0.11f);
            d.put (1, 0, 0.22f);
            d.put (4, 1, 0.55f);
            d.project.clipNames[4][1] = "Hook";
            d.project.trackNames[4] = "Lead";
            d.project.trackNames[0] = "Track 1";
            // per scene: track 5 is audio in scene 3, muted in scene 4, with its own macro in scene 1
            d.e().setSceneInstrument (4, 2, nullptr);
            d.e().setSceneMute (4, 3, true);
            d.settle();
            auto& p = d.e().trackParams (4);
            p.volume.store (0.7f);
            p.pan.store (-0.4f);
            p.sendBus.store (1);
            p.sendLevel.store (0.3f);
            p.inputTrim.store (1.5f);
            p.inputChannel.store (3);
            d.project.trackMidiInputs[4] = "Keys A";
            SongModel song (d.e(), d.project);
            const auto item = song.addClip (4, 1, 0, 0);
            expect (item != 0);
            // a loop stack on track 2 whose members came from tracks 1 and 5
            juce::String error;
            d.put (0, 6);
            d.put (4, 6);
            expect (LoopStacks::dropScene (d.e(), d.project, 6, 1, 7, error), error);
            d.settle();
            LoopStacks::service (d.e(), d.project);
            // the MIDI of an instrument take on track 5
            MidiClip notes;
            notes.length = 4800;
            notes.instrument = "ladder-lead";
            MidiNote note;
            note.length = 2400;
            notes.add (note);
            {
                std::vector<float> data (4800, 0.5f);
                const float* ptrs[] { data.data() };
                const auto tag = MidiTakes::newTag();
                d.e().installClip (4, 5, ptrs, 1, 4800, 0.0, 1, nullptr, false, 0, nullptr, tag);
                MidiTakes::restoreLoop (d.project, 4, 5, std::make_shared<const MidiClip> (notes), tag);
                for (int i = 0; i < 4; ++i)
                {
                    d.settle();
                    MidiTakes::service (d.e(), d.project);
                }
                expect (MidiTakes::loopClip (d.e(), d.project, 4, 5) != nullptr);
            }
            d.rig.post (Command::Type::Select, 4, 1);
            d.rig.post (Command::Type::StopAll);
            d.settle (60);
            expect (! d.e().transport().running.load());

            // what an open kept unread names its tracks too
            d.project.unloadedClips.add (juce::JSON::parse (R"({"track": 1, "scene": 3, "file": "x.wav", "stack": {"members": [{"sourceTrack": 4}, {"sourceTrack": 0}]}})"));
            d.project.unloadedSongTakes.add (juce::JSON::parse (R"({"take": {}, "items": [{"track": 0, "sourceTrack": 4}, {"track": 0}]})"));

            ProjectHistory history;
            expect (history.push (d.e(), d.project, error), error);
            expect (history.moveLoopTrack (4, 0, d.e(), d.project, error), error);
            d.settle();
            expect (d.slots() == TrackSlots { 2, 0 }.with (4));   // the same slots: 1, 2 and 5
            expectWithinAbsoluteError (d.at (0, 1), 0.55f, 1.0e-4f);
            expectWithinAbsoluteError (d.at (1, 0), 0.11f, 1.0e-4f);
            expectWithinAbsoluteError (d.at (4, 0), 0.22f, 1.0e-4f);
            expectEquals (d.project.clipNames[0][1], juce::String ("Hook"));
            expectEquals (d.project.trackNames[0], juce::String ("Lead"));
            expectEquals (d.project.trackNames[1], juce::String ("Track 2"));   // a default name says its slot
            expect (! d.isAudio (0, 0) && d.isAudio (0, 2) && d.isAudio (1, 0) && d.isAudio (4, 0));
            expect (d.e().sceneMuted (0, 3) && ! d.e().sceneMuted (4, 3));
            const auto& moved = d.e().trackParams (0);
            expectWithinAbsoluteError (moved.volume.load(), 0.7f, 1.0e-4f);
            expectWithinAbsoluteError (moved.pan.load(), -0.4f, 1.0e-4f);
            expectEquals (moved.sendBus.load(), 1);
            expectWithinAbsoluteError (moved.sendLevel.load(), 0.3f, 1.0e-4f);
            expectWithinAbsoluteError (moved.inputTrim.load(), 1.5f, 1.0e-4f);
            expectEquals (moved.inputChannel.load(), 3);
            expectEquals (d.project.trackMidiInputs[0], juce::String ("Keys A"));
            expectEquals (d.e().transport().selectedTrack.load(), 0);
            for (int i = 0; i < 4; ++i)
            {
                d.settle();
                LoopStacks::service (d.e(), d.project);
                MidiTakes::service (d.e(), d.project);
            }
            const auto* stack = LoopStacks::find (d.project, 4, 7);
            expect (stack != nullptr && stack->members.size() == 2);
            if (stack != nullptr && stack->members.size() == 2)
            {
                expectEquals (stack->members[0].sourceTrack, 1);
                expectEquals (stack->members[1].sourceTrack, 0);
            }
            expect (d.project.unloadedClips.size() == 1 && d.project.unloadedSongTakes.size() == 1);
            if (d.project.unloadedClips.size() == 1 && d.project.unloadedSongTakes.size() == 1)
            {
                const auto kept = d.project.unloadedClips[0];
                expectEquals ((int) kept["track"], 4);
                expectEquals ((int) kept["stack"]["members"][0]["sourceTrack"], 0);
                expectEquals ((int) kept["stack"]["members"][1]["sourceTrack"], 1);
                const auto items = d.project.unloadedSongTakes[0]["items"];
                expectEquals ((int) items[0]["sourceTrack"], 0);
                expect (! items[1].hasProperty ("sourceTrack"));
            }
            const auto midi = MidiTakes::loopClip (d.e(), d.project, 0, 5);
            expect (midi != nullptr && midi->notes.size() == 1);
            expect (MidiTakes::loopClip (d.e(), d.project, 4, 5) == nullptr);
            // the Multitrack item keeps its name and colour, and still knows its track
            const auto& after = d.project.songItems.front();
            expectEquals (after.sourceName, juce::String ("Hook"));
            expectEquals (after.sourceColour, 4);
            expectEquals (after.sourceInstrument, 1);
            expectEquals (after.sourceTrack, 0);

            expect (history.step (false, d.e(), d.project, error), error);
            d.settle();
            expectWithinAbsoluteError (d.at (4, 1), 0.55f, 1.0e-4f);
            expectWithinAbsoluteError (d.at (0, 0), 0.11f, 1.0e-4f);
            expectEquals (d.project.trackNames[4], juce::String ("Lead"));
            expect (! d.isAudio (4, 0) && d.isAudio (4, 2) && d.e().sceneMuted (4, 3));

            // down again: the ones between come up
            d.project.loadPending = false;   // (the app's tick, once the engine has applied the undo)
            expect (history.moveLoopTrack (0, 4, d.e(), d.project, error), error);
            d.settle();
            expectWithinAbsoluteError (d.at (4, 0), 0.11f, 1.0e-4f);
            expectWithinAbsoluteError (d.at (0, 0), 0.22f, 1.0e-4f);
            expectWithinAbsoluteError (d.at (1, 1), 0.55f, 1.0e-4f);

            // refused while it plays
            d.rig.post (Command::Type::LaunchScene, 0, 0);
            d.settle();
            expect (! history.moveLoopTrack (0, 1, d.e(), d.project, error));
            expectEquals (error, juce::String ("Stop playback to reorder tracks."));
        }

        beginTest ("a reorder leaves the Multitrack's arms, selection and MON alone, and its undo steps follow the tracks");
        {
            Desk d;
            d.put (0, 0, 0.1f);
            d.put (4, 0, 0.2f);
            SongModel song (d.e(), d.project);
            const auto a = song.addClip (4, 0, 0, 0), b = song.addClip (0, 0, 1, 0), c = song.addClip (0, 0, 2, 0);
            expect (a != 0 && b != 0 && c != 0);
            d.project.unloadedSongTakes.add (juce::JSON::parse (R"({"take": {}, "items": [{"track": 0, "sourceTrack": 4}, {"track": 0}]})"));
            expect (song.remove (a) && song.remove (b) && song.undo());   // a step each way that holds items
            expect (song.toggleArm (2));
            song.selectTrack (2);
            d.rig.post (Command::Type::StopAll);
            d.settle (60);
            const auto lanes = [&]
            {
                juce::String s (song.selectedTrack());
                for (int t = 0; t < 3; ++t)
                    s << (song.isArmed (t) ? " R" : " -") << (d.e().songTrackParams (t).monitor.load() ? "M" : "-");
                return s;
            };
            const auto before = lanes();
            expect (before.startsWith ("2 ") && before.contains ("R"), before);
            ProjectHistory history;
            juce::String error;
            expect (history.push (d.e(), d.project, error), error);
            const auto places = d.slots().moved (4, 0);
            expect (history.moveLoopTrack (4, 0, d.e(), d.project, error), error);
            song.looperTracksMoved (places);
            d.settle();
            expectEquals (lanes(), before);
            const auto source = [&] (int id) { const auto* i = song.find (id); return i != nullptr ? i->sourceTrack : -2; };
            const auto kept = [&] { return (int) d.project.unloadedSongTakes[0]["items"][0]["sourceTrack"]; };
            expect (source (b) == 4 && source (c) == 4 && kept() == 0);
            expect (song.undo());
            expect (source (a) == 0 && source (b) == 4 && source (c) == 4 && kept() == 0);
            expect (song.redo() && song.redo());
            expect (source (a) == -2 && source (b) == -2 && source (c) == 4 && kept() == 0);
            expectEquals (lanes(), before);
        }

        beginTest ("the Multitrack item's name, colour and kind are saved; a scene as lanes has no empty lanes");
        {
            Desk d;
            d.put (0, 0, 0.1f);
            d.put (4, 0, 0.2f);
            d.project.trackNames[0] = "Guitar";
            d.project.trackNames[4] = "Piano";
            SongModel song (d.e(), d.project);
            const auto ids = song.addScene (0, 0);
            expectEquals ((int) ids.size(), 2);
            expectEquals (song.numTracks(), 2);
            expectEquals (song.trackName (0), juce::String ("Guitar"));
            expectEquals (song.trackName (1), juce::String ("Piano"));
            song.addScene (0, 96000);
            expectEquals (song.numTracks(), 2);   // the same lanes again
            const auto before = d.project.songItems;
            const auto folder = folderFor ("LoopMindSlotSong-");
            juce::String error;
            // what the looper's tracks are called later changes no item
            const auto first = before.front(), keys = before[1];
            const auto dot = juce::String::fromUTF8 (" \xc2\xb7 ");
            const auto guitar = "Guitar" + dot + "Scene 1";
            const auto piano = juce::String (InstrumentPresets::get (InstrumentPresets::defaultIndex()).name) + dot + "Scene 1";
            expectEquals (SongNames::item (d.project, first), guitar);
            expectEquals (SongNames::item (d.project, keys), piano);
            expectEquals (song.sourceTitle (0, 0), guitar, "what a drag shows");
            expectEquals (song.sourceTitle (4, 0), piano);
            d.project.trackNames[0] = "Vox";
            d.project.clipNames[0][0] = "Verse vox";
            d.project.sceneNames[0] = "Intro";
            expectEquals (song.sourceTitle (0, 0), juce::String ("Verse vox"), "a loop's own name alone");
            const auto named = song.addClip (0, 0, 0, 480000);
            expectEquals (SongNames::item (d.project, *song.find (named)), juce::String ("Verse vox"));
            expect (song.remove (named));
            expectEquals (SongNames::item (d.project, first), guitar);
            expectEquals (SongNames::item (d.project, keys), piano);
            d.controller.removeTrack (0);
            d.settle();
            d.project.clipNames[0] = {};
            d.action (Action::AddTrack);
            expect (d.slots().used (0));
            expectEquals (SongNames::item (d.project, first), guitar);
            auto old = first;   // (an item from before that was kept looks its track up)
            old.sourceName.clear();
            expectEquals (SongNames::item (d.project, old), SongNames::track (d.project, 0) + dot + "Intro");
            expect (ProjectIO::save (d.e(), d.project, folder, error), error);
            Desk o (false);
            expect (ProjectIO::load (o.e(), o.project, folder, error), error);
            o.settle();
            expectEquals (o.project.songItems.size(), before.size());
            for (size_t i = 0; i < std::min (before.size(), o.project.songItems.size()); ++i)
            {
                expectEquals (o.project.songItems[i].sourceName, before[i].sourceName);
                expectEquals (SongNames::item (o.project, o.project.songItems[i]), SongNames::item (d.project, before[i]));
                expectEquals (o.project.songItems[i].sourceColour, before[i].sourceColour);
                expectEquals (o.project.songItems[i].sourceInstrument, before[i].sourceInstrument);
            }
            folder.deleteRecursively();
        }
    }
};

TrackSlotTest trackSlotTest;
} // namespace
