// The pedalboard's live input track (Engine::liveInputTrack, BoardController::liveTrack): an
// instrument track is never the board's target while an audio-input track exists, a new audio
// track starts monitored with the live input track's sound, and every "+ Track" route is the
// same one.

#include "TestRig.h"
#include "instruments/Instrument.h"
#include "midi/BoardKeys.h"
#include "midi/BoardStomps.h"
#include "model/BoardController.h"
#include "model/FxPresets.h"
#include "model/InstrumentTracks.h"
#include "model/Project.h"

#include <juce_core/juce_core.h>

#include <array>
#include <cmath>

namespace
{
using namespace lmtest;

void ccAt (Rig& rig, int cc, int value)
{
    juce::MidiBuffer messages;
    messages.addEvent (juce::MidiMessage::controllerEvent (1, cc, value), 0);
    rig.block (1, &messages);
}

void press (Rig& rig, int cc)
{
    ccAt (rig, cc, 127);
    ccAt (rig, cc, 0);
}

/** A board action as a mapped switch (or the Loops pane's + Track button) sends it, carried out. */
void act (Rig& rig, BoardController& controller, Action action)
{
    rig.engine->postAction (action);
    rig.block (64);
    controller.update();
    rig.block (64);
}

void select (Rig& rig, BoardController& controller, int track)
{
    rig.post (Command::Type::Select, track, 0);
    rig.block (64);
    controller.update();
    rig.block (64);
}

juce::String monitors (const Rig& rig, int count)
{
    juce::String s;
    for (int t = 0; t < count; ++t)
        s << (rig.engine->trackParams (t).monitor.load() ? "1" : "0");
    return s;
}

float outputPeak (Rig& rig, int samples)
{
    float peak = 0.0f;
    for (int done = 0; done < samples; done += 256)
    {
        rig.block (256);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 256; ++i)
                peak = std::max (peak, std::abs (rig.out[(size_t) c][(size_t) i]));
    }
    return peak;
}

const FxStackConfig& factoryStack (const char* name)
{
    const auto& factory = FxPresets::factory();
    const auto found = std::find_if (factory.begin(), factory.end(), [name] (const FxPreset& p) { return p.name == name; });
    jassert (found != factory.end());
    return found->stack;
}

/** A one-track project as the app opens it: track 1 monitors the input with the startup sound. */
struct Stage
{
    explicit Stage (int tracks = 1) : rig (48000.0, 20.0, 0, tracks), controller (*rig.engine, project, juce::File())
    {
        // a guitar-level input instead of the rig's sample counter, so the monitor can be heard
        rig.source = [] (int64_t clock, int) { return 0.25f * (float) std::sin (0.05 * (double) clock); };
        rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        rig.block (64);
        controller.onStatus = [this] (const juce::String& m) { messages.add (m); };
        controller.projectChanged();
        controller.loadStartupSound();
        rig.block (64);   // the engine judges the project (BoardController waits for it after projectChanged)
        rig.block (64);
        controller.update();
    }

    /** The grid's "-Track" on the last track (nothing recorded in it), as MainComponent wires it. */
    void removeLastTrack()
    {
        const auto last = numTracks() - 1;
        rig.post (Command::Type::SetGridSize, last, rig.engine->transport().numScenes.load());
        controller.lastTrackRemoved (last);
        rig.block (64);
        controller.update();
        rig.block (64);
    }

    int live() const       { return controller.liveTrack(); }
    int selected() const   { return rig.engine->transport().selectedTrack.load(); }
    int numTracks() const  { return rig.engine->transport().numTracks.load(); }
    FxStackConfig fx (int track) const { return ProjectIO::liveTrackFx (*rig.engine, project, track, 0); }
    void makeInstrument (int track)
    {
        InstrumentTracks::chooseSlot (*rig.engine, project, track, InstrumentPresets::indexOf ("grand"));
        rig.block (64);
        controller.update();
        rig.block (64);
    }

    Rig rig;
    ProjectInfo project;
    BoardController controller;
    juce::StringArray messages;
};

class LiveInputTrackTest : public juce::UnitTest
{
public:
    LiveInputTrackTest() : juce::UnitTest ("LiveInputTrack", "MIDI") {}

    void runTest() override
    {
        beginTest ("+ Track after an instrument track: the new audio track is monitored, live and has the guitar sound");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on track 1, the guitar
            expect (s.project.trackFx[0] == factoryStack ("Crunch"));
            s.makeInstrument (0);                               // track 1 = Concert Grand, played from the keyboard
            expect (engine.getTrackInstrument (0) != nullptr);
            expectEquals (s.live(), 0, "no audio track: the board works on the instrument track's own FX");
            const auto pianoFx = s.fx (0);
            expect (! (pianoFx == factoryStack ("Crunch")), "the instrument has its own FX");
            expect (! engine.trackParams (1).monitor.load(), "the unused track's MON is off (it shared track 1's input)");

            outputPeak (s.rig, 48000 * 4);   // the guitar's tails ring out
            expectWithinAbsoluteError (outputPeak (s.rig, 4096), 0.0f, 1.0e-4f, "nothing monitors the input yet");

            act (s.rig, s.controller, Action::AddTrack);        // + Track
            expectEquals (s.numTracks(), 2);
            expectEquals (s.selected(), 1);
            expectEquals (s.live(), 1, "the new audio track is the pedalboard's target");
            expect (engine.getTrackInstrument (1) == nullptr);
            expect (engine.trackParams (1).monitor.load(), "it starts monitored");
            expect (engine.trackParams (0).monitor.load(), "the keys stay heard");
            expectEquals (engine.trackParams (1).inputChannel.load(), 0, "on the audio input");
            expect (s.project.trackFx[1] == factoryStack ("Crunch"), "the guitar sound, not the instrument's FX");
            expectEquals (s.controller.soundName (1, 0), juce::String ("Crunch"));
            expect (engine.getTrackChain (1) != nullptr);
            expect (s.fx (0) == pianoFx, "the instrument keeps its FX");
            expect (outputPeak (s.rig, 4096) > 0.001f, "the input is heard through the new track at once");
            expect (s.rig.state (1, 0) == ClipState::Empty, "nothing records");

            beginTest ("with the instrument track selected, presets and effects land on the live audio track");
            select (s.rig, s.controller, 0);
            expectEquals (s.selected(), 0);
            expectEquals (s.live(), 1, "LIVE stays the audio input track");
            expectEquals (engine.transport().liveTrack.load(), 1);

            act (s.rig, s.controller, Action::RecallPreset3);   // a bank preset (user mapping)
            const auto third = FxPresets::factory()[2];
            expect (s.project.trackFx[1] == third.stack, third.name);
            expect (s.fx (0) == pianoFx);
            expectEquals (s.controller.soundName (1, 0), third.name);

            act (s.rig, s.controller, Action::PagePreset1);     // hold STOMP: preset 1 of the page
            expect (s.project.trackFx[1] == FxPresets::factory()[0].stack);
            expect (s.fx (0) == pianoFx);

            act (s.rig, s.controller, Action::NextPreset);      // hold BANK UP
            expect (s.project.trackFx[1] == FxPresets::factory()[1].stack);
            expect (s.fx (0) == pianoFx);

            s.controller.recallPresetAt (0, s.controller.liveTrack(), s.controller.liveScene());   // the screen's preset chip
            expect (s.project.trackFx[1] == FxPresets::factory()[0].stack);
            expect (s.fx (0) == pianoFx);

            // an effect switch flips the audio track's slot on the audio thread, never the piano's delay
            const auto delayBefore = s.controller.liveEffectState (FxType::Delay);
            expect (delayBefore >= 0);
            act (s.rig, s.controller, Action::ToggleDelay);
            expectEquals (s.controller.liveEffectState (FxType::Delay), 1 - delayBefore);
            expect (s.fx (0) == pianoFx, "the instrument track's delay did not move");
            expect (s.messages[s.messages.size() - 1].contains (s.controller.trackLabel (1)), s.messages[s.messages.size() - 1]);

            // the screen's pedals: a stomp and a knob
            const auto driveBefore = s.controller.stompState (TrackSlot::Drive1);
            s.controller.toggleStomp (TrackSlot::Drive1);
            s.rig.block (64);
            expectEquals (s.controller.stompState (TrackSlot::Drive1), 1 - driveBefore);
            s.controller.setStompParameter (TrackSlot::Delay, DelayParam::Time, 321.0f);
            s.rig.block (64);
            expectWithinAbsoluteError (s.fx (1)[(size_t) TrackSlot::Delay].values[(size_t) DelayParam::Time], 321.0f, 0.5f);
            expect (s.fx (0) == pianoFx);

            // the pedal's wah engages on the audio track
            ccAt (s.rig, 34, 100);   // rock into WAH
            s.controller.update();
            s.rig.block (64);
            expectEquals (s.controller.liveEffectState (FxType::Wah), 1);
            expect (s.fx (0) == pianoFx);
            ccAt (s.rig, 35, 127);   // back to VOL at full
            s.controller.update();

            beginTest ("a third + Track carries the live audio track's chain and preset over");
            const auto guitar = s.fx (1);
            const auto guitarName = s.controller.soundName (1, 0);
            expect (! fxStackIsDry (guitar));
            act (s.rig, s.controller, Action::AddTrack);        // the instrument track is still the selected one
            expectEquals (s.numTracks(), 3);
            expectEquals (s.selected(), 2);
            expectEquals (s.live(), 2);
            expect (s.project.trackFx[2] == guitar, "nothing cleared: the same chain and settings");
            expectEquals (s.controller.soundName (2, 0), guitarName);
            expectEquals (s.controller.presetPosition (2, 0), s.controller.presetPosition (1, 0));
            expectEquals (monitors (s.rig, 3), juce::String ("101"), "the input moves to the new track; the keys stay on");
            expect (s.fx (0) == pianoFx);
            expect (s.fx (1) == guitar, "the previous track keeps its sound");
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("the first audio track beside an instrument track with no guitar sound gets the default sound");
        {
            Rig rig (48000.0, 20.0, 0, 1);
            ProjectInfo project;
            BoardController controller (*rig.engine, project, juce::File());
            rig.block (64);
            int created = -1;
            juce::String error;
            // track 1 was never a guitar track: it is dry, then it plays the grand
            InstrumentTracks::chooseSlot (*rig.engine, project, 0, InstrumentPresets::indexOf ("grand"));
            rig.block (64);
            controller.update();
            act (rig, controller, Action::AddTrack);
            expectEquals (controller.liveTrack(), 1);
            expect (project.trackFx[1] == factoryStack ("Clean"), "not empty, and not the instrument's EQ / delay / reverb");
            expectEquals (controller.soundName (1, 0), juce::String ("Clean"));
            expect (rig.engine->trackParams (1).monitor.load());

            // a new instrument track never takes the guitar's FX
            expect (InstrumentTracks::addInstrumentTrack (*rig.engine, project, InstrumentPresets::indexOf ("grand"), created, error), error);
            rig.block (64);
            controller.update();
            rig.block (64);
            controller.update();
            expectEquals (created, 2);
            expectEquals (rig.engine->transport().selectedTrack.load(), 2);
            expectEquals (controller.liveTrack(), 1, "the board stays on the audio track");
            expect (project.trackFx[2] == InstrumentTracks::defaultFx (InstrumentPresets::get (InstrumentPresets::indexOf ("grand")).engine));
            expect (rig.engine->trackParams (1).monitor.load() && rig.engine->trackParams (2).monitor.load());
        }

        beginTest ("the FBV's empty track switch adds a monitored audio track with the live input track's sound");
        {
            // B on [piano]: track 2 appears recording, with the sound track 1 had as a guitar track
            Stage s;
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);
            s.makeInstrument (0);
            const auto pianoFx = s.fx (0);
            press (s.rig, 29);   // B
            expectEquals (s.numTracks(), 2);
            expect (s.rig.state (1, 0) == ClipState::Recording);
            s.controller.update();
            s.rig.block (64);
            expectEquals (s.live(), 1);
            expect (engine.trackParams (1).monitor.load(), "it monitors although no track held its input");
            expect (s.project.trackFx[1] == factoryStack ("Crunch"));
            expect (s.fx (0) == pianoFx);
            expect (s.messages.joinIntoString ("\n").contains ("added and live"));

            // C on [piano, guitar] with the piano selected: track 3 takes the guitar's sound and its input
            select (s.rig, s.controller, 0);
            expectEquals (s.live(), 1);
            const auto guitar = s.fx (1);
            press (s.rig, 30);   // C
            expectEquals (s.numTracks(), 3);
            s.controller.update();
            s.rig.block (64);
            expectEquals (s.live(), 2);
            expect (s.project.trackFx[2] == guitar);
            expectEquals (monitors (s.rig, 3), juce::String ("101"));
            expect (s.fx (0) == pianoFx);
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("the live track's user plugins come along to the new track");
        {
            std::array<juce::var, kMaxTracks> rack;
            const auto saved = FxPresets::pluginHooks();
            FxPresets::pluginHooks().capture = [&rack] (int track) { return rack[(size_t) track]; };
            FxPresets::pluginHooks().apply = [&rack] (int track, const juce::var& plugins) { rack[(size_t) track] = plugins; };
            {
                Stage s;
                juce::Array<juce::var> amp;
                amp.add (juce::var ("plugin amp"));
                rack[0] = amp;
                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (s.live(), 1);
                expect (rack[1] == rack[0] && rack[1].size() == 1, "the plugin slots are copied");
                expect (s.project.trackFx[1] == s.project.trackFx[0]);
                s.makeInstrument (0);                           // the first track becomes a keys track
                select (s.rig, s.controller, 0);
                rack[1] = juce::var();
                act (s.rig, s.controller, Action::AddTrack);    // from track 2, the live input track
                expectEquals (s.live(), 2);
                expect (rack[2].isVoid(), "nothing to copy: the new track's slots stay as they are");
            }
            FxPresets::pluginHooks() = saved;
        }

        beginTest ("the rule: selected audio track, else the monitored audio track that was live last, else the instrument track");
        {
            Stage s (4);
            auto& engine = *s.rig.engine;
            const auto live = [&] { s.rig.block (64); return engine.transport().liveTrack.load(); };
            engine.setTrackInput (1, 1, false);   // a second input: tracks 1 and 2 both monitor
            s.makeInstrument (3);
            expectEquals (monitors (s.rig, 4), juce::String ("1101"));
            expectEquals (live(), 0);

            select (s.rig, s.controller, 1);
            expectEquals (live(), 1, "the selected audio track");
            select (s.rig, s.controller, 3);
            expectEquals (live(), 1, "an instrument track selected: the audio track that was live last");
            select (s.rig, s.controller, 0);
            select (s.rig, s.controller, 3);
            expectEquals (live(), 0);

            engine.setTrackMonitor (0, false);
            expectEquals (live(), 1, "it no longer monitors: the lowest audio track that does");
            engine.setTrackMonitor (1, false);
            expectEquals (live(), 0, "no audio track monitors: the one that was live last");
            select (s.rig, s.controller, 2);
            expectEquals (live(), 2, "a selected audio track is live whatever its MON");

            // every track an instrument track: the selected one
            Stage keys (2);
            keys.makeInstrument (0);
            keys.makeInstrument (1);
            select (keys.rig, keys.controller, 1);
            expectEquals (keys.live(), 1);
            select (keys.rig, keys.controller, 0);
            expectEquals (keys.live(), 0);
            expectEquals (s.rig.callbackAllocations + keys.rig.callbackAllocations, 0LL);
        }

        beginTest ("FUNCTION 1 as the on-screen board sends it: selected, MON on, the live track's chain, preset and plugins");
        {
            // (the Loops pane's button and the board's switches pressed in the app itself:
            // the WindowsAddTrackRoutes ctest, MainComponent's add-track-routes check)
            std::array<juce::var, kMaxTracks> rack;
            const auto saved = FxPresets::pluginHooks();
            FxPresets::pluginHooks().capture = [&rack] (int track) { return rack[(size_t) track]; };
            FxPresets::pluginHooks().apply = [&rack] (int track, const juce::var& plugins) { rack[(size_t) track] = plugins; };
            {
                Stage s;
                auto& engine = *s.rig.engine;
                act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on track 1
                juce::Array<juce::var> amp;
                amp.add (juce::var ("plugin amp"));
                rack[0] = amp;
                BoardKeys::Switches switches;
                const auto send = [&] (BoardSlot slot, bool down)
                {
                    uint8_t data[3] {};
                    if (const auto size = switches.message (slot, BoardKeys::bindingFor (engine.mapping(), slot), down, data); size > 0)
                        engine.pushMidi (data, size);
                    for (int i = 0; i < 2; ++i)
                    {
                        s.rig.block (64);
                        s.controller.update();
                    }
                };
                send (BoardSlot::Function1, true);
                send (BoardSlot::Function1, false);
                s.rig.block (64);
                expectEquals (s.numTracks(), 2);
                expectEquals (s.selected(), 1, "the new track is selected");
                expectEquals (s.live(), 1, "and live");
                expect (engine.trackParams (1).monitor.load(), "MON on");
                expect (s.project.trackFx[1] == factoryStack ("Crunch"), "the chain carried over");
                expectEquals (s.controller.soundName (1, 0), juce::String ("Crunch"), "the preset carried over");
                expectEquals (s.controller.presetPosition (1, 0), s.controller.presetPosition (0, 0));
                expect (rack[1] == rack[0] && rack[1].size() == 1, "the user plugins carried over");
                expect (s.rig.state (1, 0) == ClipState::Empty, "nothing records");
                expectEquals (s.rig.callbackAllocations, 0LL);
            }
            FxPresets::pluginHooks() = saved;
        }

        beginTest ("from an instrument track, the sound is what was live in this scene: the scene's own chain, else the track's");
        {
            for (const int scene : { 0, 1 })
            {
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on track 1
                // scene 1 has its own chain on track 1 (Lead); scene 2 plays the track's (Crunch)
                s.project.sceneTrackFx[0][0] = s.project.trackFx[0];
                FxPresets::applyToTrack (*s.rig.engine, s.project, 0, 0, factoryStack ("Lead"));
                expect (s.project.sceneTrackFx[0][0] == factoryStack ("Lead"));
                s.rig.post (Command::Type::Select, 0, scene);
                s.rig.block (64);
                s.controller.update();
                expectEquals (s.controller.liveScene(), scene);
                const auto expected = ProjectIO::liveTrackFx (*s.rig.engine, s.project, 0, scene);
                expect (expected == factoryStack (scene == 0 ? "Lead" : "Crunch"));
                s.makeInstrument (0);                               // the stash keeps both
                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (s.live(), 1);
                expect (s.project.trackFx[1] == expected,
                        "scene " + juce::String (scene + 1) + ": " + (scene == 0 ? "the scene's own chain" : "the track's chain"));
                expect (s.messages[s.messages.size() - 1].contains ("starts with"), s.messages[s.messages.size() - 1]);
            }
        }

        beginTest ("the selected track is packed beside the live track in the one word");
        {
            const auto word = TransportStatus::packLiveInput (3, 5, 0x0081u);
            expectEquals (TransportStatus::liveTrackOf (word), 3);
            expectEquals (TransportStatus::selectedTrackOf (word), 5);
            expect (TransportStatus::playsInstrument (word, 0) && TransportStatus::playsInstrument (word, 7));
            expect (! TransportStatus::playsInstrument (word, 3) && ! TransportStatus::playsInstrument (word, 5));
            expectEquals (TransportStatus::selectedTrackOf (TransportStatus::packLiveInput (0, 15, 0xffffu)), 15);
            expectEquals (TransportStatus::liveTrackOf (TransportStatus::packLiveInput (0, 15, 0xffffu)), 0);

            Stage s (3);
            select (s.rig, s.controller, 2);
            expectEquals (TransportStatus::selectedTrackOf (s.rig.engine->transport().liveInput.load()), 2);
            select (s.rig, s.controller, 1);
            expectEquals (TransportStatus::selectedTrackOf (s.rig.engine->transport().liveInput.load()), 1);
        }

        beginTest ("the live track falling back to an unselected dry audio track gets no sound written onto it");
        {
            // track 1 guitar (Crunch), track 2 dry audio on another input, track 3 keys
            Stage s (3);
            auto& engine = *s.rig.engine;
            engine.setTrackInput (1, 1, false);
            act (s.rig, s.controller, Action::RecallPreset2);
            s.makeInstrument (2);
            select (s.rig, s.controller, 0);
            expectEquals (s.live(), 0);
            engine.setTrackMonitor (0, false);                  // the guitar no longer monitors: track 2 is the audio input in use
            select (s.rig, s.controller, 2);                    // the keys track
            expectEquals (s.live(), 1, "the board fell back to the dry audio track");
            expect (fxStackIsDry (s.project.trackFx[1]), "nothing of track 1's sound was written onto it");
            expect (s.project.trackFx[0] == factoryStack ("Crunch"));
            s.controller.update();
            s.rig.block (64);
            s.controller.update();
            expect (fxStackIsDry (s.project.trackFx[1]));
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("giving the selected sounded track an instrument leaves the dry audio track alone");
        {
            Stage s (2);
            s.rig.engine->setTrackInput (1, 1, false);
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on the selected track 1
            s.makeInstrument (0);
            expectEquals (s.live(), 1, "the board moved to the other audio track");
            expect (fxStackIsDry (s.project.trackFx[1]), "the guitar's sound was not written onto it");
            s.controller.update();
            expect (fxStackIsDry (s.project.trackFx[1]));
        }

        beginTest ("removing the last track: the guitar track is heard again and the next + Track is a normal new track");
        {
            std::array<juce::var, kMaxTracks> rack;
            const auto saved = FxPresets::pluginHooks();
            FxPresets::pluginHooks().capture = [&rack] (int track) { return rack[(size_t) track]; };
            FxPresets::pluginHooks().apply = [&rack] (int track, const juce::var& plugins) { rack[(size_t) track] = plugins; };
            {
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);
                juce::Array<juce::var> amp;
                amp.add (juce::var ("plugin amp"));
                rack[0] = amp;
                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (monitors (s.rig, 2), juce::String ("01"), "the new track took the input");
                act (s.rig, s.controller, Action::RecallPreset3);   // the new track has its own preset (Lead-like), which must not return
                rack[1] = amp;
                s.rig.engine->trackParams (1).solo.store (true);
                s.rig.engine->trackParams (1).mute.store (true);
                s.project.trackNames[1] = "Lead";
                s.removeLastTrack();
                expect (! s.rig.engine->trackParams (1).solo.load() && ! s.rig.engine->trackParams (1).mute.load(),
                        "its solo and mute are gone (a solo would silence every other track once it is back)");
                expect (s.project.trackNames[1].isEmpty());
                expectEquals (s.numTracks(), 1);
                expectEquals (s.selected(), 0);
                expect (s.rig.engine->trackParams (0).monitor.load(), "the remaining selected guitar track is heard");
                expect (! s.rig.engine->trackParams (1).monitor.load());
                expect (fxStackIsDry (s.project.trackFx[1]) && ! s.project.sceneTrackFx[1][0].has_value());
                expect (rack[1].isVoid(), "its plugins are gone");
                expect (s.controller.soundName (1, 0) != FxPresets::factory()[2].name, "its remembered preset is gone");
                expect (outputPeak (s.rig, 4096) > 0.001f, "the input is heard");

                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (s.numTracks(), 2);
                expectEquals (s.live(), 1);
                expect (s.rig.engine->getTrackInstrument (1) == nullptr);
                expectEquals (monitors (s.rig, 2), juce::String ("01"));
                expect (s.project.trackFx[1] == factoryStack ("Crunch") && s.project.trackFx[1] == s.project.trackFx[0],
                        "the live sound, not what the removed track had");
                expectEquals (s.controller.soundName (1, 0), juce::String ("Crunch"));
                expect (rack[1] == rack[0] && rack[1].size() == 1);
                expectEquals (s.rig.callbackAllocations, 0LL);
            }
            FxPresets::pluginHooks() = saved;
        }

        beginTest ("removing a keys track, then + Track: the new track is an audio track");
        {
            Stage s;
            act (s.rig, s.controller, Action::AddTrack);
            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (*s.rig.engine, s.project, InstrumentPresets::indexOf ("grand"), created, error), error);
            s.rig.block (64);
            s.controller.update();
            s.rig.block (64);
            expectEquals (created, 2);
            expect (s.rig.engine->getTrackInstrument (2) != nullptr);
            s.removeLastTrack();
            expectEquals (s.numTracks(), 2);
            expect (s.rig.engine->getTrackInstrument (2) == nullptr, "the instrument went with the track");
            expect (fxStackIsDry (s.project.trackFx[2]));
            expect (! s.project.audioFxBeforeInstrument[2].has_value());
            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.numTracks(), 3);
            expect (s.rig.engine->getTrackInstrument (2) == nullptr, "the new track is an audio track");
            expect (s.rig.engine->trackParams (2).monitor.load());
            expectEquals (s.live(), 2);
        }

        beginTest ("a new project's first blocks do not carry a sound over from the old project's live track");
        {
            Stage s (2);
            s.rig.engine->setTrackInput (1, 1, false);          // two audio tracks, track 2 dry
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on track 1 (live)
            s.controller.projectChanged();
            s.controller.update();                              // no engine block since: nothing is judged yet
            s.rig.post (Command::Type::Select, 1, 0);
            s.rig.block (64);
            s.controller.update();
            s.rig.block (64);
            s.controller.update();
            expectEquals (s.live(), 1);
            expect (fxStackIsDry (s.project.trackFx[1]), "the old live track is not this project's");
            select (s.rig, s.controller, 0);                    // once the engine ran, a chosen track inherits again
            select (s.rig, s.controller, 1);
            expect (s.project.trackFx[1] == factoryStack ("Crunch"));
        }

        beginTest ("the engine and the board judge instrument tracks from one block: the live track and the judgment in one word");
        {
            Stage s (2);
            auto& engine = *s.rig.engine;
            const auto word = [&engine] { return engine.transport().liveInput.load(); };
            const auto agrees = [&] (const juce::String& when)
            {
                // the word's live track is the one published beside it, and its judgment is the
                // slots' instruments as that block saw them
                const auto w = word();
                expectEquals (TransportStatus::liveTrackOf (w), engine.transport().liveTrack.load(), when);
                for (int t = 0; t < kMaxTracks; ++t)
                    expect (TransportStatus::playsInstrument (w, t) == (engine.getTrackInstrument (t) != nullptr),
                            when + ": track " + juce::String (t + 1));
            };
            engine.setTrackInput (1, 1, false);                     // tracks 1 and 2 both monitor
            act (s.rig, s.controller, Action::RecallPreset2);
            select (s.rig, s.controller, 1);                        // track 2 is the live audio track
            expectEquals (s.live(), 1);
            agrees ("track 2 selected");
            const auto guitar = s.fx (1);

            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (engine, s.project, InstrumentPresets::indexOf ("grand"), created, error), error);
            expectEquals (created, 2);
            const auto keysFx = s.project.trackFx[2];
            // the slot holds the instrument and the Select is queued; no block has judged either:
            // the board goes on the last block's word, which does not know track 3 yet
            expect (! TransportStatus::playsInstrument (word(), 2));
            s.controller.update();
            expectEquals (s.live(), 1);

            // one block takes the Select and the instrument together: track 3 is an instrument
            // track in the very block that selected it, so the guitar stays the live audio track
            s.rig.block (64);
            expectEquals (s.selected(), 2);
            expect (TransportStatus::playsInstrument (word(), 2));
            expectEquals (s.live(), 1, "not the lowest monitoring track (1): the audio track that was live last");
            agrees ("the keys track added");
            s.controller.update();
            s.rig.block (64);
            s.controller.update();
            expect (s.project.trackFx[2] == keysFx, "the keys keep their own FX");
            expect (s.fx (1) == guitar);

            // back to an audio input: the next block judges it an audio track, and it is live
            InstrumentTracks::chooseSlot (engine, s.project, 2, -1);
            s.rig.block (64);
            expect (! TransportStatus::playsInstrument (word(), 2));
            expectEquals (s.live(), 2);
            agrees ("the keys track back to audio");
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("the audio FX a track had before its instrument are what it played live, not the stored copy");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on track 1
            // the board on the audio thread: TAP sets the delay time, a switch turns the delay on.
            // Neither writes the project's copy of the chain
            auto* chain = dynamic_cast<MixerFxStack*> (engine.getTrackChain (0));
            expect (chain != nullptr);
            if (chain == nullptr)
                return;
            expect (chain->setEffectParameter (FxType::Delay, DelayParam::Time, 432.0f));
            expect (chain->setEffectBypassed (FxType::Delay, false));
            const auto played = s.fx (0);
            expect (s.project.trackFx[0] == factoryStack ("Crunch"), "the stored copy does not have the tweak");
            expect (! (played == factoryStack ("Crunch")));

            s.makeInstrument (0);
            expect (s.project.audioFxBeforeInstrument[0].has_value());
            if (! s.project.audioFxBeforeInstrument[0].has_value())
                return;
            expect (s.project.audioFxBeforeInstrument[0]->track == played, "the stash is the live chain");

            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.live(), 1);
            expect (s.project.trackFx[1] == played, "+ Track carries the sound as it was played");
            expect (s.fx (1) == played);

            InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentTracks::kNoInstrument);
            expect (s.project.trackFx[0] == played && s.fx (0) == played, "back to an audio input: the same");
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("the audio FX before the instrument are saved with the project: + Track after a reopen gets the guitar sound");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindAudioFxStash", "");
            expect (folder.createDirectory().wasOk());
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            juce::String error;
            {
                Stage s (2);
                auto& engine = *s.rig.engine;
                engine.setTrackInput (1, 1, false);                 // track 2: an audio track on another input
                act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on track 1; scene 2 has its own chain (Lead)
                s.project.sceneTrackFx[0][1] = s.project.trackFx[0];
                FxPresets::applyToTrack (engine, s.project, 0, 1, factoryStack ("Lead"));
                s.makeInstrument (0);
                expect (ProjectIO::save (engine, s.project, folder, error), error);
            }
            auto saved = juce::JSON::parse (file.loadFileAsString());
            expectEquals ((int) saved.getProperty ("version", 0), 1, "the format version is unchanged: an optional property");
            const auto savedTracks = saved.getProperty ("tracks", {});
            expectEquals (savedTracks.size(), 2);
            expect (savedTracks[0].getProperty ("audioFxBeforeInstrument", {}).getProperty ("fx", {}).isArray());
            expectEquals (savedTracks[0].getProperty ("audioFxBeforeInstrument", {}).getProperty ("sceneFx", {}).size(), 1);
            expect (! savedTracks[1].hasProperty ("audioFxBeforeInstrument"), "an audio track saves none");

            const auto reopen = [&] (Stage& s)
            {
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                s.controller.projectChanged();
                for (int i = 0; i < 3; ++i)
                {
                    s.rig.block (64);
                    s.controller.update();
                }
                expectEquals (s.numTracks(), 2);
                s.removeLastTrack();   // the dry audio track 2 goes: the keys track is the only track in use
            };
            {
                Stage s;
                reopen (s);
                auto& engine = *s.rig.engine;
                expect (engine.getTrackInstrument (0) != nullptr);
                const auto& stash = s.project.audioFxBeforeInstrument[0];
                expect (stash.has_value());
                if (stash.has_value())
                {
                    expect (stash->track == factoryStack ("Crunch"));
                    expect (stash->scenes[1].has_value() && *stash->scenes[1] == factoryStack ("Lead"));
                    expect (! stash->scenes[0].has_value());
                }
                expect (! s.project.audioFxBeforeInstrument[1].has_value());
                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (s.live(), 1);
                expect (s.project.trackFx[1] == factoryStack ("Crunch"), "the guitar sound from before the save");
                expectEquals (s.controller.soundName (1, 0), juce::String ("Crunch"));
                // "Back to an audio input" after the reopen: the track's chain and the scene's own
                InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentTracks::kNoInstrument);
                expect (s.project.trackFx[0] == factoryStack ("Crunch"));
                expect (s.project.sceneTrackFx[0][1].has_value() && *s.project.sceneTrackFx[0][1] == factoryStack ("Lead"));
            }

            // a project saved before 4.0.1 has no such property: it opens, and + Track gets the default sound
            // (a var copy shares the object: `saved` itself is edited from here on)
            const auto stashVar = savedTracks[0].getProperty ("audioFxBeforeInstrument", {});
            saved.getProperty ("tracks", {}).getArray()->getReference (0).getDynamicObject()->removeProperty ("audioFxBeforeInstrument");
            expect (file.replaceWithText (juce::JSON::toString (saved)));
            {
                Stage s;
                reopen (s);
                expect (s.rig.engine->getTrackInstrument (0) != nullptr);
                expect (! s.project.audioFxBeforeInstrument[0].has_value());
                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (s.live(), 1);
                expect (s.project.trackFx[1] == factoryStack ("Clean"));
            }

            // a file edited by hand: the property on an audio track, or of the wrong shape, is ignored
            auto* editedTracks = saved.getProperty ("tracks", {}).getArray();
            editedTracks->getReference (1).getDynamicObject()->setProperty ("audioFxBeforeInstrument", stashVar);
            editedTracks->getReference (0).getDynamicObject()->setProperty ("audioFxBeforeInstrument", "Crunch");
            expect (file.replaceWithText (juce::JSON::toString (saved)));
            {
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                expect (! s.project.audioFxBeforeInstrument[0].has_value() && ! s.project.audioFxBeforeInstrument[1].has_value());
            }
            folder.deleteRecursively();
        }

        beginTest ("-Track before the engine's next block: nothing is carried back onto the removed track");
        {
            std::array<juce::var, kMaxTracks> rack;
            const auto savedHooks = FxPresets::pluginHooks();
            FxPresets::pluginHooks().capture = [&rack] (int track) { return rack[(size_t) track]; };
            FxPresets::pluginHooks().apply = [&rack] (int track, const juce::var& plugins) { rack[(size_t) track] = plugins; };
            {
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);
                juce::Array<juce::var> amp;
                amp.add (juce::var ("plugin amp"));
                rack[0] = amp;
                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (s.live(), 1);
                expectEquals (s.selected(), 1);                     // the last track is selected and live
                // the grid's -Track, then the app's timer before the audio callback: the engine
                // still publishes the removed track as the live one
                s.rig.post (Command::Type::SetGridSize, 1, s.rig.engine->transport().numScenes.load());
                s.controller.lastTrackRemoved (1);
                s.controller.update();
                expect (fxStackIsDry (s.project.trackFx[1]), "the removed track stays empty");
                expect (rack[1].isVoid(), "and gets no plugins");
                for (int i = 0; i < 3; ++i)
                {
                    s.rig.block (64);
                    s.controller.update();
                }
                expectEquals (s.numTracks(), 1);
                expectEquals (s.live(), 0);
                expect (fxStackIsDry (s.project.trackFx[1]) && rack[1].isVoid());

                act (s.rig, s.controller, Action::AddTrack);        // the next + Track is a normal new track
                expectEquals (s.live(), 1);
                expect (s.project.trackFx[1] == factoryStack ("Crunch"));
                expect (rack[1] == rack[0] && rack[1].size() == 1);

                // -Track and + Track before the engine ran at all: the new track still gets the sound
                s.rig.post (Command::Type::SetGridSize, 1, s.rig.engine->transport().numScenes.load());
                s.controller.lastTrackRemoved (1);
                s.controller.update();
                s.rig.engine->postAction (Action::AddTrack);
                s.controller.update();
                expect (fxStackIsDry (s.project.trackFx[1]));
                for (int i = 0; i < 4; ++i)
                {
                    s.rig.block (64);
                    s.controller.update();
                }
                expectEquals (s.numTracks(), 2);
                expectEquals (s.live(), 1);
                expect (s.project.trackFx[1] == factoryStack ("Crunch"), "carried once the engine has added the track");
                expect (s.rig.engine->trackParams (1).monitor.load());
                expectEquals (s.rig.callbackAllocations, 0LL);
            }
            FxPresets::pluginHooks() = savedHooks;
        }

        beginTest ("-Track switches a MON on only for the input the removed track held");
        {
            {
                // track 1: a microphone, MON off on purpose; track 2: the guitar on another input
                Stage s (2);
                auto& engine = *s.rig.engine;
                engine.setTrackInput (1, 1, false);
                select (s.rig, s.controller, 1);
                engine.setTrackMonitor (0, false);
                expectEquals (monitors (s.rig, 2), juce::String ("01"));
                s.removeLastTrack();
                expectEquals (s.selected(), 0);
                expectEquals (monitors (s.rig, 2), juce::String ("00"), "the microphone's MON stays off");
            }
            {
                // a keys track goes: the guitar's MON stays as the player left it
                Stage s;
                auto& engine = *s.rig.engine;
                engine.setTrackMonitor (0, false);
                int created = -1;
                juce::String error;
                expect (InstrumentTracks::addInstrumentTrack (engine, s.project, InstrumentPresets::indexOf ("grand"), created, error), error);
                s.rig.block (64);
                s.controller.update();
                s.rig.block (64);
                expectEquals (s.selected(), 1);
                expect (engine.trackParams (1).monitor.load());
                s.removeLastTrack();
                expectEquals (s.selected(), 0);
                expect (! engine.trackParams (0).monitor.load(), "the guitar's MON stays off");
                expect (! engine.trackParams (1).monitor.load());
            }
        }

        beginTest ("-Track: the removed track's record input goes back to the one new tracks start on");
        {
            // track 2 was moved to another input; the player's input (the remembered one) is the first
            Stage s (2);
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);
            engine.setTrackInput (1, 1, true);
            select (s.rig, s.controller, 1);
            select (s.rig, s.controller, 0);
            s.rig.post (Command::Type::SetGridSize, 1, engine.transport().numScenes.load());
            s.controller.lastTrackRemoved (1, TrackInput { 0, false });   // as the app calls it (MainComponent::newTrackInput)
            s.rig.block (64);
            s.controller.update();
            s.rig.block (64);
            expectEquals (monitors (s.rig, 2), juce::String ("10"));

            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.live(), 1);
            expectEquals (engine.trackParams (1).inputChannel.load(), 0, "the new track records the player's input");
            expect (! engine.trackParams (1).stereoInput.load());
            expectEquals (monitors (s.rig, 2), juce::String ("01"), "and takes it over from the track that held it");
            expect (s.project.trackFx[1] == factoryStack ("Crunch"));
        }

        beginTest ("-Track with a keys track left selected: the guitar track below takes its input's MON back");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (engine, s.project, InstrumentPresets::indexOf ("grand"), created, error), error);
            s.rig.block (64);
            s.controller.update();
            s.rig.block (64);
            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.numTracks(), 3);
            expectEquals (monitors (s.rig, 3), juce::String ("011"), "the new track took the guitar's input; keys monitor beside it");
            s.removeLastTrack();
            expectEquals (s.selected(), 1);
            expectEquals (monitors (s.rig, 3), juce::String ("110"), "the input is heard again on the guitar track");
            expectEquals (s.live(), 0);
            expect (outputPeak (s.rig, 4096) > 0.001f, "the input is heard");
        }

        beginTest ("a monitored track given an instrument hands its input's MON on; back to audio takes it back");
        {
            Stage s (2);
            auto& engine = *s.rig.engine;
            expectEquals (monitors (s.rig, 2), juce::String ("10"));
            s.makeInstrument (0);
            expectEquals (monitors (s.rig, 2), juce::String ("11"), "track 2 records the same input: it is heard there");
            expectEquals (s.live(), 1);
            expect (outputPeak (s.rig, 4096) > 0.001f, "the input is heard");
            expect (InstrumentTracks::chooseSlot (engine, s.project, 0, -1));
            s.rig.block (64);
            s.controller.update();
            expectEquals (monitors (s.rig, 2), juce::String ("10"), "the guitar track monitors its input again");

            // set back from its strip while the other track stays selected: the selected track keeps the input
            s.makeInstrument (0);
            select (s.rig, s.controller, 1);
            expectEquals (monitors (s.rig, 2), juce::String ("11"));
            expect (InstrumentTracks::chooseSlot (engine, s.project, 0, -1));
            s.rig.block (64);
            s.controller.update();
            s.rig.block (64);
            expectEquals (monitors (s.rig, 2), juce::String ("01"), "the selected track the board edits stays heard");
            expectEquals (s.live(), 1);
        }

        beginTest ("back to an audio input: a MON the player had off stays off");
        {
            Stage s (2);
            auto& engine = *s.rig.engine;
            engine.setTrackInput (1, 1, false);   // track 2: a microphone on another input
            select (s.rig, s.controller, 1);
            engine.setTrackMonitor (1, false);
            expectEquals (monitors (s.rig, 2), juce::String ("10"));
            s.makeInstrument (1);
            expectEquals (monitors (s.rig, 2), juce::String ("11"), "keys are heard");
            expect (InstrumentTracks::chooseSlot (engine, s.project, 1, -1));
            expectEquals (monitors (s.rig, 2), juce::String ("10"), "the microphone's MON is off again");

            // not known (a stash from before MON was kept): on only when no other track monitors the input
            s.makeInstrument (1);
            s.project.audioFxBeforeInstrument[1]->monitor.reset();
            expect (InstrumentTracks::chooseSlot (engine, s.project, 1, -1));
            expectEquals (monitors (s.rig, 2), juce::String ("11"), "nobody monitors input 2");
        }

        beginTest ("a MON the rule turned off is not kept as the player's: the track selected going back is heard");
        {
            Stage s (2);
            auto& engine = *s.rig.engine;
            select (s.rig, s.controller, 1);
            expectEquals (monitors (s.rig, 2), juce::String ("01"), "track 2 took the shared input");
            InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentPresets::indexOf ("grand"));
            expect (! s.project.audioFxBeforeInstrument[0]->monitor.has_value(), "off by the rule, not the player");
            select (s.rig, s.controller, 0);
            expect (InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentTracks::kNoInstrument));
            s.rig.block (64);
            s.controller.update();
            expectEquals (monitors (s.rig, 2), juce::String ("10"), "the selected live track is heard");
            expectEquals (s.live(), 0);
        }

        beginTest ("the MON before the instrument is saved with the stash");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindAudioFxMonitor", "");
            expect (folder.createDirectory().wasOk());
            juce::String error;
            {
                Stage s (2);
                s.rig.engine->setTrackInput (1, 1, false);
                select (s.rig, s.controller, 1);
                s.rig.engine->setTrackMonitor (1, false);
                s.makeInstrument (1);
                expect (ProjectIO::save (*s.rig.engine, s.project, folder, error), error);
            }
            const auto saved = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            const auto stash = saved.getProperty ("tracks", {})[1].getProperty ("audioFxBeforeInstrument", {});
            expect (stash.getProperty ("monitor", {}).isBool() && ! (bool) stash.getProperty ("monitor", {}));
            {
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                const auto& loaded = s.project.audioFxBeforeInstrument[1];
                expect (loaded.has_value() && loaded->monitor.has_value() && ! *loaded->monitor);
            }
            folder.deleteRecursively();
        }

        beginTest ("an instrument track with no audio FX from before goes back to an audio input with a new track's sound");
        {
            const auto grand = InstrumentPresets::indexOf ("grand");
            const auto keysFx = InstrumentTracks::defaultFx (InstrumentPresets::get (grand).engine);
            const auto back = [] (Stage& s, int track)
            {
                InstrumentTracks::chooseSlot (*s.rig.engine, s.project, track, InstrumentTracks::kNoInstrument);
                s.rig.block (64);
                s.controller.update();
                s.rig.block (64);
                s.controller.update();
            };
            {
                // created as an instrument track beside the guitar: the guitar's sound, as + Track gives
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on track 1, the live audio track
                int created = -1;
                juce::String error;
                expect (InstrumentTracks::addInstrumentTrack (*s.rig.engine, s.project, grand, created, error), error);
                s.rig.block (64);
                s.controller.update();
                s.rig.block (64);
                expectEquals (created, 1);
                expectEquals (s.live(), 0);
                // the instrument has a chain of its own in scene 1 as well
                s.project.sceneTrackFx[1][0] = keysFx;
                s.project.applyFxStack (*s.rig.engine, MixerStripKind::Track, 1, 0);
                back (s, 1);
                expect (s.rig.engine->getTrackInstrument (1) == nullptr);
                expectEquals (s.live(), 1);
                expect (! s.project.sceneTrackFx[1][0].has_value(), "the instrument's scene chain is gone");
                expect (s.project.trackFx[1] == factoryStack ("Crunch"), "the live audio track's sound, not the instrument's EQ");
                expect (s.fx (1) == factoryStack ("Crunch"));
                expectEquals (s.controller.soundName (1, 0), juce::String ("Crunch"));
                expect (s.project.trackFx[0] == factoryStack ("Crunch"), "the guitar track keeps its sound");
                expectEquals (monitors (s.rig, 2), juce::String ("01"), "the selected live track is the one heard");
            }
            {
                // the only track, an instrument track of a project saved before 4.0.1 (no stash): the default sound
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);
                s.makeInstrument (0);
                s.project.audioFxBeforeInstrument[0].reset();
                s.project.sceneTrackFx[0][1] = keysFx;
                s.project.applyFxStack (*s.rig.engine, MixerStripKind::Track, 0, 1);
                back (s, 0);
                expect (s.project.trackFx[0] == factoryStack ("Clean"), "the default sound, not the instrument's EQ");
                expect (s.fx (0) == factoryStack ("Clean"));
                expect (! s.project.sceneTrackFx[0][1].has_value());
                expectEquals (s.controller.soundName (0, 0), juce::String ("Clean"));
                expect (s.messages[s.messages.size() - 1].contains ("starts with"), s.messages[s.messages.size() - 1]);
            }
            {
                // the board sat on another instrument track that was a guitar track: its audio FX from before
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);
                s.makeInstrument (0);
                int created = -1;
                juce::String error;
                expect (InstrumentTracks::addInstrumentTrack (*s.rig.engine, s.project, grand, created, error), error);
                s.rig.block (64);
                s.controller.update();
                s.rig.block (64);
                select (s.rig, s.controller, 0);
                expectEquals (s.live(), 0);
                back (s, 1);
                expect (s.project.trackFx[1] == factoryStack ("Crunch"));
                expect (s.project.audioFxBeforeInstrument[0].has_value(), "a copy: track 1 still goes back to it");
            }
            {
                // FX the user has on an audio track are never replaced: a track that was an audio track gets its own back
                Stage s;
                act (s.rig, s.controller, Action::AddTrack);
                act (s.rig, s.controller, Action::RecallPreset3);   // track 2 has its own preset
                const auto own = s.project.trackFx[1];
                select (s.rig, s.controller, 0);
                act (s.rig, s.controller, Action::RecallPreset2);
                s.makeInstrument (1);
                back (s, 1);
                expect (s.project.trackFx[1] == own);
            }
        }

        beginTest ("the user plugins from before the instrument: copied to + Track, restored by Back to an audio input, saved with the project");
        {
            std::array<juce::var, kMaxTracks> rack;
            const auto savedHooks = FxPresets::pluginHooks();
            FxPresets::pluginHooks().capture = [&rack] (int track) { return rack[(size_t) track]; };
            FxPresets::pluginHooks().apply = [&rack] (int track, const juce::var& plugins) { rack[(size_t) track] = plugins; };
            const auto isAmp = [] (const juce::var& plugins) { return plugins.isArray() && plugins.size() == 1 && plugins[0].toString() == "plugin amp"; };
            juce::Array<juce::var> amp, chorus;
            amp.add (juce::var ("plugin amp"));
            chorus.add (juce::var ("keys chorus"));
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindPluginStash", "");
            expect (folder.createDirectory().wasOk());
            juce::String error;
            {
                Stage s;
                auto& engine = *s.rig.engine;
                act (s.rig, s.controller, Action::RecallPreset2);   // Crunch and a plugin amp on track 1
                rack[0] = amp;
                s.makeInstrument (0);
                expect (isAmp (rack[0]), "the plugins stay on the track");
                rack[0] = chorus;                                   // the keys get a plugin of their own
                expect (ProjectIO::save (engine, s.project, folder, error), error);

                act (s.rig, s.controller, Action::AddTrack);
                expectEquals (s.live(), 1);
                expect (s.project.trackFx[1] == factoryStack ("Crunch"));
                expect (isAmp (rack[1]), "the new track gets the plugins the guitar track had");
                expect (rack[0] == juce::var (chorus), "a copy: the instrument track's are untouched");

                InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentTracks::kNoInstrument);
                expect (isAmp (rack[0]), "back to an audio input: its plugins are back");
                expect (s.project.trackFx[0] == factoryStack ("Crunch"));
            }
            const auto saved = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            expect (isAmp (saved.getProperty ("tracks", {})[0].getProperty ("audioFxBeforeInstrument", {}).getProperty ("plugins", {})),
                    "saved with the stash");
            for (const bool goBack : { false, true })
            {
                rack = {};
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                s.controller.projectChanged();
                for (int i = 0; i < 3; ++i)
                {
                    s.rig.block (64);
                    s.controller.update();
                }
                expect (s.rig.engine->getTrackInstrument (0) != nullptr);
                if (goBack)
                {
                    InstrumentTracks::chooseSlot (*s.rig.engine, s.project, 0, InstrumentTracks::kNoInstrument);
                    expect (isAmp (rack[0]), "after a reopen: back to an audio input restores the plugins");
                }
                else
                {
                    act (s.rig, s.controller, Action::AddTrack);
                    expectEquals (s.live(), 1);
                    expect (isAmp (rack[1]), "after a reopen: + Track gets the plugins");
                    expect (s.project.trackFx[1] == factoryStack ("Crunch"));
                }
            }
            {
                // a track that had no plugins as an audio track: nothing is stashed, and plugins
                // added while it plays an instrument stay when it goes back
                rack = {};
                Stage s;
                s.makeInstrument (0);
                rack[0] = chorus;
                act (s.rig, s.controller, Action::AddTrack);
                expect (rack[1].isVoid());
                InstrumentTracks::chooseSlot (*s.rig.engine, s.project, 0, InstrumentTracks::kNoInstrument);
                expect (rack[0] == juce::var (chorus));
            }
            folder.deleteRecursively();
            FxPresets::pluginHooks() = savedHooks;
        }
    }
};

LiveInputTrackTest liveInputTrackTest;
} // namespace
