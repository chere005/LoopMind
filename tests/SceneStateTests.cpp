// Per-scene track state: what a track is (audio or instrument), its instrument, its FX and its
// switches are each scene's own, and the device that starts a take decides its kind
// (docs/DESIGN.md "Model").

#include "TestRig.h"
#include "instruments/KeyboardLayouts.h"
#include "model/BoardController.h"
#include "model/InstrumentTracks.h"
#include "model/LoopStack.h"
#include "model/Project.h"
#include "model/ProjectState.h"
#include "model/SceneMerge.h"
#include "model/SceneState.h"
#include "model/SongModel.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace
{
using namespace lmtest;

int preset (const char* id) { return InstrumentPresets::indexOf (id); }

struct Stage
{
    explicit Stage (int tracks = 3) : rig (48000.0, 20.0, 0, tracks), controller (*rig.engine, project, juce::File())
    {
        rig.source = [this] (int64_t, int) { return input; };
        rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        rig.block (64);
        controller.onStatus = [this] (const juce::String& m) { messages.add (m); };
        controller.projectChanged();
        settle();
    }

    Engine& e() { return *rig.engine; }
    void settle (int rounds = 4)
    {
        for (int i = 0; i < rounds; ++i)
        {
            rig.block (64);
            controller.update();
        }
    }
    /** Launches the scene (one with no loops never becomes the active one: a silent loop on the
        last track stands in). */
    void activate (int scene)
    {
        bool empty = true;
        for (int t = 0; t < kMaxTracks; ++t)
            empty = empty && rig.state (t, scene) == ClipState::Empty;
        if (empty)
            put (e().transport().numTracks.load() - 1, scene, 0.0f, 4800, true);
        rig.post (Command::Type::LaunchScene, 0, scene);
        rig.run (9600);   // past the playing scene's loop end
        settle();
    }
    void choose (int track, const char* id)
    {
        InstrumentTracks::chooseSlot (e(), project, track, preset (id));
        settle();
    }
    void put (int track, int scene, float value = 0.1f, int64_t length = 4800, bool printed = false)
    {
        std::vector<float> data ((size_t) length, value);
        const float* ptrs[] { data.data() };
        e().installClip (track, scene, ptrs, 1, length, 0.0, 1, nullptr, printed);
        settle();
    }
    /** FBV A-D (1-4) or the FCB1010's: a pedalboard's track switch. */
    void board (int track, int64_t held = 128)
    {
        const juce::uint8 down[] { 0xb0, (juce::uint8) (28 + track), 127 }, up[] { 0xb0, (juce::uint8) (28 + track), 0 };
        juce::MidiBuffer a, b;
        a.addEvent (down, 3, 0);
        b.addEvent (up, 3, 0);
        rig.block (64, &a);
        rig.run (held);
        rig.block (64, &b);
        settle();
    }
    /** The computer keyboard's 1-8. */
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
    int presetIn (int track, int scene)
    {
        const auto* i = e().getSceneInstrument (track, scene);
        return i == nullptr ? -1 : e().sceneValues (track, scene).preset;
    }
    bool isAudio (int track, int scene) { return e().getSceneInstrument (track, scene) == nullptr; }

    float input = 0.0f;
    Rig rig;
    ProjectInfo project;
    BoardController controller;
    juce::StringArray messages;
};

juce::File tempFolder()
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile ("LoopMindSceneState-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
    f.createDirectory();
    return f;
}

FxStackConfig withDelay()
{
    auto fx = trackChain();
    for (auto& slot : fx)
        if (slot.type == FxType::Delay)
            slot.bypassed = false;
    return fx;
}
} // namespace

//==============================================================================
class SceneStateTest : public juce::UnitTest
{
public:
    SceneStateTest() : juce::UnitTest ("SceneState", "LoopMind") {}

    void runTest() override
    {
        beginTest ("a track is an instrument in one scene and audio in another; its sound, FX and switches are each scene's own");
        {
            Stage s;
            s.choose (0, "grand");
            expect (! s.isAudio (0, 0) && s.isAudio (0, 1), "scene 1 only");
            s.e().trackParams (0).liveFx.store (false);
            s.e().getTrackInstrument (0)->setMacro (0, 0.9f);
            const auto grandFx = s.project.trackFx[0];

            s.activate (1);
            expect (s.e().getTrackInstrument (0) == nullptr && s.e().getTrackChain (0) == nullptr, "an audio track here");
            expect (s.project.trackFx[0] == trackChain());
            s.choose (0, "ladder-lead");
            s.project.trackFx[0] = withDelay();
            s.project.applyFxStack (s.e(), MixerStripKind::Track, 0);
            s.settle();
            expect (s.e().trackParams (0).liveFx.load());
            s.e().trackParams (0).replayFx.store (false);

            s.activate (0);
            expectEquals (s.e().getTrackInstrument (0)->getPresetIndex(), preset ("grand"));
            expectWithinAbsoluteError (s.e().getTrackInstrument (0)->getMacro (0), 0.9f, 1.0e-6f);
            expect (! s.e().trackParams (0).liveFx.load() && s.e().trackParams (0).replayFx.load());
            expect (ProjectIO::liveTrackFx (s.e(), s.project, 0) == grandFx, "the grand's FX are back");
            s.activate (1);
            expectEquals (s.e().getTrackInstrument (0)->getPresetIndex(), preset ("ladder-lead"));
            expect (ProjectIO::liveTrackFx (s.e(), s.project, 0) == withDelay());
            expect (s.e().trackParams (0).liveFx.load() && ! s.e().trackParams (0).replayFx.load());
            s.activate (2);
            expect (s.isAudio (0, 2) && s.e().getTrackInstrument (0) == nullptr);
            expectEquals (s.rig.callbackAllocations, 0LL, "a scene change allocates nothing");
        }

        beginTest ("scenes with the same sound share one instrument, each with macros of its own");
        {
            Stage s;
            s.choose (0, "grand");
            s.e().getTrackInstrument (0)->setMacro (1, 0.8f);
            s.activate (1);
            s.choose (0, "grand");
            expect (s.e().getSceneInstrument (0, 0) == s.e().getSceneInstrument (0, 1));
            s.e().getTrackInstrument (0)->setMacro (1, 0.1f);
            s.activate (0);
            expectWithinAbsoluteError (s.e().getTrackInstrument (0)->getMacro (1), 0.8f, 1.0e-6f);
            s.activate (1);
            expectWithinAbsoluteError (s.e().getTrackInstrument (0)->getMacro (1), 0.1f, 1.0e-6f);
        }

        beginTest ("the instruments change on the scene's launch sample, inside a block");
        {
            Stage s (1);
            auto& e = s.e();
            s.rig.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            s.rig.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            e.trackParams (0).monitor.store (true);
            const auto signal = [&] (int scene, float level)
            {
                e.setSceneInstrument (0, scene, std::make_shared<SignalInstrument> (level));
                auto v = e.sceneValues (0, scene);
                v.liveFx = v.replayFx = false;
                e.setSceneValues (0, scene, v);
            };
            signal (0, 0.25f);
            signal (1, 0.5f);
            e.setMonitorOfKind (0, true, true);
            s.put (0, 0, 0.0f, 96000);
            s.put (0, 1, 0.0f, 96000);
            s.activate (0);
            s.rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            s.rig.run (9600);
            s.rig.block (1);
            const auto before = s.rig.out[0][0];
            expect (before > 0.1f, juce::String (before));
            s.rig.post (Command::Type::LaunchScene, 0, 1);
            s.rig.sizes = { 100 };
            int64_t firstChange = -1;
            for (int b = 0; b < 1200 && firstChange < 0; ++b)
            {
                const auto start = s.rig.pos();
                s.rig.block (100);
                for (int i = 0; i < 100 && firstChange < 0; ++i)
                    if (std::abs (s.rig.out[0][(size_t) i] - before) > 1.0e-4f)
                        firstChange = start + i;
            }
            expectEquals (firstChange % 96000, (int64_t) 0, "the first sample of the bar");
            s.rig.run (9600);
            expectWithinAbsoluteError (s.rig.out[0][0], 2.0f * before, 1.0e-3f);
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("a pedalboard's press records the input: an audio track in that scene only");
        {
            Stage s;
            s.e().setTrackInstrument (0, nullptr);
            s.choose (0, "grand");
            SceneStates::spread (s.e(), s.project, 0);
            s.settle();
            expect (! s.isAudio (0, 0) && ! s.isAudio (0, 1));
            s.activate (1);
            s.input = 0.3f;
            s.board (0);
            expect (s.rig.state (0, 1) == ClipState::Recording);
            expect (s.isAudio (0, 1), "audio here");
            expectEquals (s.presetIn (0, 0), preset ("grand"), "and still the piano there");
            expect (s.project.trackFx[0] == trackChain(), "its FX left with it");
            s.rig.run (24000);
            s.board (0);
            s.rig.run (4800);
            const auto take = s.rig.copyClip (0, 1);
            expect (take.size() > 20000);
            if (take.size() > 2000)
                expect (std::abs (take[1000]) > 0.1f, "the input, from the press");
            ClipSnapshot snap;
            expect (s.e().readClip (0, 1, snap) && snap.audio->printedFx);
            expectEquals (s.rig.callbackAllocations, 0LL);
            // an overdub from the board keeps the loop's kind
            s.activate (0);
            s.put (0, 0);
            s.rig.post (Command::Type::Launch, 0, 0);
            s.settle();
            s.board (0);
            expect (! s.isAudio (0, 0), "an existing loop's track stays what it is");
        }

        beginTest ("a keyboard's press records an instrument: the keys', this track's elsewhere, or the default sound");
        {
            {
                Stage s;   // the keys play track 2
                s.choose (1, "ep-tine");
                s.rig.post (Command::Type::Select, 1, 0);
                s.settle();
                s.key (0);
                expect (s.rig.state (0, 0) == ClipState::Recording);
                expectEquals (s.presetIn (0, 0), preset ("ep-tine"));
                expect (s.isAudio (0, 1), "this scene only");
                expect (s.messages.joinIntoString ("|").contains ("an instrument track in this scene"), s.messages.joinIntoString ("|"));
                s.rig.run (9600);
                s.key (0);
                s.rig.run (4800);
                ClipSnapshot snap;
                expect (s.e().readClip (0, 0, snap) && ! snap.audio->printedFx, "the take is the instrument's");
                expectEquals (s.rig.callbackAllocations, 0LL);
            }
            {
                Stage s;   // nothing plays keys here, but this track does in scene 1
                s.choose (0, "ladder-lead");
                s.activate (1);
                s.key (0);
                expect (s.rig.state (0, 1) == ClipState::Recording);
                expectEquals (s.presetIn (0, 1), preset ("ladder-lead"));
            }
            {
                Stage s;   // no instrument anywhere
                s.key (0);
                expectEquals (s.presetIn (0, 0), InstrumentPresets::defaultIndex());
            }
            {
                Stage s;   // it has one here: that one stays
                s.choose (0, "grand");
                s.choose (1, "ep-tine");
                s.key (0);
                expectEquals (s.presetIn (0, 0), preset ("grand"));
            }
        }

        beginTest ("the record button, Space and a click on a cell record what the track is");
        {
            Stage s;
            s.choose (0, "grand");
            s.rig.post (Command::Type::Cycle, 0, 0);
            s.settle();
            expect (s.rig.state (0, 0) == ClipState::Recording && ! s.isAudio (0, 0));
            s.rig.post (Command::Type::Cycle, 1, 0);
            s.settle();
            expect (s.isAudio (1, 0));
        }

        beginTest ("dropping the take gives the track back what it was: kind, instrument, FX and switches");
        {
            Stage s;
            s.choose (0, "grand");
            s.project.trackFx[0] = withDelay();
            s.project.applyFxStack (s.e(), MixerStripKind::Track, 0);
            s.e().getTrackInstrument (0)->setMacro (2, 0.77f);
            s.e().trackParams (0).liveFx.store (false);
            s.settle();
            s.board (0);
            expect (s.isAudio (0, 0) && s.rig.state (0, 0) == ClipState::Recording);
            s.rig.post (Command::Type::Clear, 0, 0);
            s.settle (12);
            expectEquals (s.presetIn (0, 0), preset ("grand"));
            if (! s.isAudio (0, 0))
                expectWithinAbsoluteError (s.e().getTrackInstrument (0)->getMacro (2), 0.77f, 1.0e-6f);
            expect (ProjectIO::liveTrackFx (s.e(), s.project, 0) == withDelay());
            expect (! s.e().trackParams (0).liveFx.load());

            // an armed take cancelled before it began
            s.rig.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            s.rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            s.put (1, 0, 0.1f, 96000);
            s.rig.post (Command::Type::Launch, 1, 0);
            s.settle();
            s.board (0);
            expect (s.rig.state (0, 0) == ClipState::ArmedRecord && s.isAudio (0, 0));
            s.board (0);
            expect (s.rig.state (0, 0) == ClipState::Empty);
            expectEquals (s.presetIn (0, 0), preset ("grand"));

            // and a keyboard's: an audio track again
            Stage k;
            k.key (0);
            expect (! k.isAudio (0, 0));
            k.rig.post (Command::Type::Clear, 0, 0);
            k.settle (12);
            expect (k.isAudio (0, 0) && k.e().getTrackChain (0) == nullptr);
        }

        beginTest ("a new scene starts as the tracks are now; Duplicate scene copies the column, Duplicate track the row");
        {
            Stage s;
            s.choose (0, "grand");
            const auto ns = s.e().transport().numScenes.load();
            SceneStates::setGridSize (s.e(), s.project, 3, ns + 1);
            s.settle();
            expectEquals (s.presetIn (0, ns), preset ("grand"));
            expect (s.isAudio (1, ns));

            s.activate (1);
            s.choose (0, "ladder-lead");
            s.put (0, 1);
            int copied = 0;
            s.activate (0);
            const auto target = ProjectIO::duplicateScene (s.e(), s.project, 1, copied);
            s.settle();
            expectEquals (target, 2);
            expectEquals (copied, 2);   // (the silent one too)
            expectEquals (s.presetIn (0, 2), preset ("ladder-lead"));
            expectEquals (s.presetIn (0, 0), preset ("grand"));

            int created = -1;
            juce::String error;
            expect (ProjectIO::duplicateTrack (s.e(), s.project, 0, created, error), error);
            s.settle();
            expectEquals (created, 3);
            for (int scene = 0; scene < 8; ++scene)
                expectEquals (s.presetIn (3, scene), s.presetIn (0, scene), "scene " + juce::String (scene + 1));
            expect (s.e().getSceneInstrument (3, 0) != s.e().getSceneInstrument (0, 0), "instruments of its own");
        }

        beginTest ("a scene merged into a new scene keeps every track's state");
        {
            Stage s;
            s.activate (1);
            s.choose (1, "ep-tine");
            s.put (0, 1, 0.1f, 4800, true);
            s.put (1, 1, 0.2f, 4800, true);
            juce::String error;
            auto prepared = SceneMerge::prepare (s.e(), s.project, 1, {}, error);
            expect (prepared != nullptr, error);
            if (prepared != nullptr)
            {
                SceneMerge::render (*prepared);
                int made = -1;
                expect (SceneMerge::commit (s.e(), s.project, *prepared, true, made, error), error);
                s.settle();
                expect (made > 1);
                expectEquals (s.presetIn (1, made), preset ("ep-tine"));
                expect (s.isAudio (0, made));
            }
        }

        beginTest ("save and open keep every scene's state; the track's own keys hold the active scene's");
        {
            const auto folder = tempFolder();
            juce::String error;
            {
                Stage s;
                s.choose (0, "grand");
                s.project.trackFx[0] = withDelay();
                s.project.applyFxStack (s.e(), MixerStripKind::Track, 0);
                s.activate (1);
                s.choose (0, "ladder-lead");
                s.e().getTrackInstrument (0)->setMacro (0, 0.33f);
                s.activate (2);
                s.project.setPlaybackFx (s.e(), 0, withDelay());
                s.activate (1);
                expect (ProjectIO::save (s.e(), s.project, folder, error), error);
            }
            const auto root = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            const auto track = root.getProperty ("tracks", {})[0];
            expectEquals (track.getProperty ("instrument", {}).getProperty ("preset", {}).toString(), juce::String ("ladder-lead"),
                          "an older LoopMind plays the active scene's");
            expect (track.getProperty ("sceneStates", {}).isArray());
            expect (! root.getProperty ("tracks", {})[1].hasProperty ("sceneStates"), "a track that is the same everywhere says it once");
            Stage o;
            expect (ProjectIO::load (o.e(), o.project, folder, error), error);
            o.settle();
            expectEquals (o.presetIn (0, 0), preset ("grand"));
            expectEquals (o.presetIn (0, 1), preset ("ladder-lead"));
            expectWithinAbsoluteError (o.e().sceneValues (0, 1).macros[0], 0.33f, 1.0e-6f);
            expect (o.isAudio (0, 2) && o.isAudio (0, 3) && o.isAudio (1, 0));
            expect (SceneStates::trackFx (o.e(), o.project, 0, 0) == withDelay());
            expect (SceneStates::playbackFx (o.e(), o.project, 0, 2) == withDelay());
            expect (SceneStates::playbackFx (o.e(), o.project, 0, 0).empty());

            // a project from before: the saved state in every scene
            auto old = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            old.getProperty ("tracks", {})[0].getDynamicObject()->removeProperty ("sceneStates");
            expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (juce::JSON::toString (old)));
            Stage p;
            expect (ProjectIO::load (p.e(), p.project, folder, error), error);
            p.settle();
            for (int scene = 0; scene < kMaxScenes; ++scene)
                expectEquals (p.presetIn (0, scene), preset ("ladder-lead"));
            expect (ProjectIO::save (p.e(), p.project, folder, error), error);
            expect (! juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString())
                          .getProperty ("tracks", {})[0].hasProperty ("sceneStates"));
            folder.deleteRecursively();
        }

        beginTest ("a pad hit makes no second pads track when the pads play in another scene");
        {
            Stage s;
            s.choose (0, "grand");
            InstrumentTracks::chooseSlot (s.e(), s.project, 1, InstrumentPresets::defaultPadsIndex());
            s.settle();
            s.activate (1);
            s.choose (0, "grand");
            const uint32_t oxygen = 77;
            s.e().keyboardHub().attachDevice (oxygen, KeyboardLayouts::kOxygen49);
            s.settle();
            const uint8_t pad[] { 0x99, 36, 100 };
            s.e().pushKeyboardMidi (oxygen, pad, 3);
            s.rig.run (4800);
            s.settle();
            expect (! s.e().keyboardHub().isPadsTrackRequestPending());
        }

        beginTest ("loops copied to the Multitrack sound as in their own scene, and keep their name, colour and kind");
        {
            Stage s;
            s.project.trackNames[0] = "Guitar";
            s.put (0, 0, 0.1f, 4800, true);         // audio in scene 1
            s.activate (1);
            s.choose (0, "grand");                   // an instrument with FX in scene 2
            auto fx = trackChain();
            for (auto& slot : fx)
                if (slot.type == FxType::Drive)
                    slot.bypassed = false;
            s.project.trackFx[0] = fx;
            s.project.applyFxStack (s.e(), MixerStripKind::Track, 0);
            s.settle();
            s.put (0, 1, 0.1f, 4800, false);
            SongModel song (s.e(), s.project);
            const auto all = song.addSceneStack (1, 0, 0);   // while scene 2 plays (its silent loop comes too)
            const std::vector<int> wet { all.empty() ? 0 : all[0] };
            s.activate (0);
            const auto wetToo = song.addSceneStack (1, 1, 0);   // and while scene 1 does
            expectEquals (s.e().transport().activeScene.load(), 0);
            const auto dry = song.addSceneStack (0, 2, 0);
            expect (wetToo.size() == 2 && dry.size() == 1);
            if (wetToo.size() == 2 && dry.size() == 1)
            {
                const auto a = *song.find (wet[0]), b = *song.find (wetToo[0]), c = *song.find (dry[0]);
                float worst = 0.0f, changed = 0.0f;
                for (int64_t i = 0; i < 4800; ++i)
                {
                    worst = std::max (worst, std::abs (a.take->channels[0][(size_t) i] - b.take->channels[0][(size_t) i]));
                    changed = std::max (changed, std::abs (b.take->channels[0][(size_t) i] - 0.1f));
                }
                expect (worst < 1.0e-6f, "the same print whichever scene plays: " + juce::String (worst));
                expect (changed > 1.0e-3f, "through the instrument's FX");
                expectWithinAbsoluteError (c.take->channels[0][100], 0.1f, 1.0e-6f);
                expectEquals (c.sourceName, juce::String ("Guitar"));
                expectEquals (b.sourceName, juce::String (InstrumentPresets::get (preset ("grand")).name));
                expect (b.sourceInstrument == 1 && c.sourceInstrument == 0 && b.sourceColour == 0);
            }
        }

        beginTest ("undo of an edit brings every scene's state back");
        {
            Stage s;
            s.choose (0, "grand");
            ProjectHistory history;
            juce::String error;
            expect (history.push (s.e(), s.project, error), error);
            s.activate (1);
            s.choose (0, "ladder-lead");
            expect (history.push (s.e(), s.project, error), error);
            expect (history.step (false, s.e(), s.project, error), error);
            s.settle();
            expectEquals (s.presetIn (0, 0), preset ("grand"));
            expect (s.isAudio (0, 1));
        }
    }
};

static SceneStateTest sceneStateTest;
