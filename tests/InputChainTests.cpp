// The looper's input chain and the tracks around it (docs/INPUT-FX.md): the board's presets,
// switches, pedal and plugins always act on the one input chain, whatever track is selected;
// adding, removing or converting a track never changes a sound; loops are recorded through the
// chain and keep what they recorded; MON follows the input, never the sound.

#include "TestRig.h"
#include "instruments/Instrument.h"
#include "midi/BoardKeys.h"
#include "midi/BoardStomps.h"
#include "model/BoardController.h"
#include "model/FxPresets.h"
#include "model/InstrumentTracks.h"
#include "model/SceneState.h"
#include "model/LoopStack.h"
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

/** `track` is on the board input and records the input chain. */
bool onBoardInput (const Rig& rig, int track)
{
    const auto& p = rig.engine->trackParams (track);
    return TrackInput { p.inputChannel.load(), p.stereoInput.load() } == rig.engine->boardInput()
           && rig.engine->recordsBoardInput (track);
}

/** A project file in a new temporary folder. */
juce::File projectFolder (const char* name, const char* json)
{
    const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile (name, "");
    folder.createDirectory();
    folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (json);
    return folder;
}

/** A one-track project as the app opens it: track 1 monitors the board input, and the input
    chain plays the startup sound. */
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
        rig.block (64);
        rig.block (64);
        controller.update();
    }

    /** The grid's "-Track" on the last track (nothing recorded in it), as MainComponent wires it. */
    void removeLastTrack()
    {
        const auto last = numTracks() - 1;
        rig.engine->setTrackSlots (rig.engine->trackSlots().without (last), rig.engine->transport().numScenes.load());
        controller.trackRemoved (last);
        rig.block (64);
        controller.update();
        rig.block (64);
    }

    int selected() const   { return rig.engine->transport().selectedTrack.load(); }
    int numTracks() const  { return rig.engine->transport().numTracks.load(); }
    /** The input chain as it plays now. */
    FxStackConfig input() const { return ProjectIO::liveInputFx (*rig.engine, project); }
    /** An instrument track's own chain as it plays now. */
    FxStackConfig fx (int track) const { return ProjectIO::liveTrackFx (*rig.engine, project, track); }
    void makeInstrument (int track)
    {
        InstrumentTracks::chooseSlot (*rig.engine, project, track, InstrumentPresets::indexOf ("grand"));
        rig.block (64);
        controller.update();
        rig.block (64);
    }
    void settle (int rounds = 3)
    {
        for (int i = 0; i < rounds; ++i)
        {
            rig.block (64);
            controller.update();
        }
    }
    /** Every track's own stack is what it was: `keys` for the instrument tracks, off for the rest. */
    bool audioTracksHaveNoFx() const
    {
        for (int t = 0; t < kMaxTracks; ++t)
            if (rig.engine->getTrackInstrument (t) == nullptr
                 && (! fxStackIsDry (project.trackFx[(size_t) t]) || rig.engine->getTrackChain (t) != nullptr))
                return false;
        return true;
    }

    Rig rig;
    ProjectInfo project;
    BoardController controller;
    juce::StringArray messages;
};

/** The input chain's plugins as the plugin rack would hold them (FxPresets::pluginHooks), and
    each track's (ProjectIO::pluginHooks): what a preset recall, + Track or -Track does to them. */
struct FakeRacks
{
    FakeRacks() : savedPreset (FxPresets::pluginHooks()), savedProject (ProjectIO::pluginHooks())
    {
        FxPresets::pluginHooks().capture = [this] { return input; };
        FxPresets::pluginHooks().apply = [this] (const juce::var& plugins) { input = plugins; ++inputWrites; };
        FxPresets::pluginHooks().count = [this] { return input.isArray() ? input.size() : 0; };
        ProjectIO::pluginHooks().save = [this] (MixerStripKind kind, int index)
        {
            return kind == MixerStripKind::Input ? input : kind == MixerStripKind::Track ? tracks[(size_t) index] : juce::var();
        };
        ProjectIO::pluginHooks().load = [this] (MixerStripKind kind, int index, const juce::var& plugins)
        {
            if (kind == MixerStripKind::Input)
            {
                input = plugins;
                ++inputWrites;
            }
            else if (kind == MixerStripKind::Track)
                tracks[(size_t) index] = plugins;
        };
        ProjectIO::pluginHooks().copyTrack = [this] (int source, int target) { tracks[(size_t) target] = tracks[(size_t) source]; };
        ProjectIO::pluginHooks().offline = nullptr;
    }
    ~FakeRacks()
    {
        FxPresets::pluginHooks() = savedPreset;
        ProjectIO::pluginHooks() = savedProject;
    }
    static juce::var one (const char* name)
    {
        juce::Array<juce::var> list;
        list.add (juce::var (name));
        return list;
    }
    static bool is (const juce::var& plugins, const char* name)
    {
        return plugins.isArray() && plugins.size() == 1 && plugins[0].toString() == name;
    }

    juce::var input;
    std::array<juce::var, kMaxTracks> tracks;
    int inputWrites = 0;
    FxPresets::PluginHooks savedPreset;
    ProjectIO::PluginHooks savedProject;
};

class InputChainTest : public juce::UnitTest
{
public:
    InputChainTest() : juce::UnitTest ("InputChain", "MIDI") {}

    void runTest() override
    {
        beginTest ("+ Track after an instrument track: the new audio track is monitored and records the input chain; no sound changes");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on the input chain
            expect (s.project.inputFx == factoryStack ("Crunch"));
            s.makeInstrument (0);                               // track 1 = Concert Grand, played from the keyboard
            expect (engine.getTrackInstrument (0) != nullptr);
            expect (s.input() == factoryStack ("Crunch"), "the input chain is not the track's: it stays");
            const auto pianoFx = s.fx (0);
            expect (! (pianoFx == factoryStack ("Crunch")), "the instrument has its own FX");
            expect (! engine.trackParams (1).monitor.load(), "the unused track's MON is off (it shared track 1's input)");

            outputPeak (s.rig, 48000 * 4);   // the guitar's tails ring out
            expectWithinAbsoluteError (outputPeak (s.rig, 4096), 0.0f, 1.0e-4f, "nothing monitors the input yet");

            act (s.rig, s.controller, Action::AddTrack);        // + Track
            expectEquals (s.numTracks(), 2);
            expectEquals (s.selected(), 1);
            expect (engine.getTrackInstrument (1) == nullptr);
            expect (engine.recordsBoardInput (1), "the new audio track records the input chain");
            expect (engine.trackParams (1).monitor.load(), "it starts monitored");
            expect (engine.trackParams (0).monitor.load(), "the keys stay heard");
            expectEquals (engine.trackParams (1).inputChannel.load(), 0, "on the audio input");
            expect (s.input() == factoryStack ("Crunch"), "the sound is the input chain's, as before");
            expectEquals (s.controller.soundName(), juce::String ("Crunch"));
            expect (s.audioTracksHaveNoFx(), "an audio track has no chain of its own");
            expect (s.fx (0) == pianoFx, "the instrument keeps its FX");
            expect (outputPeak (s.rig, 4096) > 0.001f, "the input is heard through the new track at once");
            expect (s.rig.state (1, 0) == ClipState::Empty, "nothing records");

            beginTest ("with the instrument track selected, presets and effects still land on the input chain");
            select (s.rig, s.controller, 0);
            expectEquals (s.selected(), 0);

            act (s.rig, s.controller, Action::RecallPreset3);   // a bank preset (user mapping)
            const auto third = FxPresets::factory()[2];
            expect (s.project.inputFx == third.stack, third.name);
            expect (s.fx (0) == pianoFx);
            expectEquals (s.controller.soundName(), third.name);

            act (s.rig, s.controller, Action::PagePreset1);     // hold STOMP: preset 1 of the page
            expect (s.project.inputFx == FxPresets::factory()[0].stack);
            expect (s.fx (0) == pianoFx);

            act (s.rig, s.controller, Action::NextPreset);      // hold BANK UP
            expect (s.project.inputFx == FxPresets::factory()[1].stack);
            expect (s.fx (0) == pianoFx);

            s.controller.recallPresetAt (0);                    // the screen's preset chip
            expect (s.project.inputFx == FxPresets::factory()[0].stack);
            expect (s.fx (0) == pianoFx);

            // an effect switch flips the input chain's slot on the audio thread, never the piano's delay
            const auto delayBefore = s.controller.liveEffectState (FxType::Delay);
            expect (delayBefore >= 0);
            act (s.rig, s.controller, Action::ToggleDelay);
            expectEquals (s.controller.liveEffectState (FxType::Delay), 1 - delayBefore);
            expect (s.fx (0) == pianoFx, "the instrument track's delay did not move");

            // the screen's pedals: a stomp and a knob
            const auto driveBefore = s.controller.stompState (TrackSlot::Drive1);
            s.controller.toggleStomp (TrackSlot::Drive1);
            s.rig.block (64);
            expectEquals (s.controller.stompState (TrackSlot::Drive1), 1 - driveBefore);
            s.controller.setStompParameter (TrackSlot::Delay, DelayParam::Time, 321.0f);
            s.rig.block (64);
            expectWithinAbsoluteError (s.input()[(size_t) TrackSlot::Delay].values[(size_t) DelayParam::Time], 321.0f, 0.5f);
            expect (s.fx (0) == pianoFx);

            // the pedal's wah engages on the input chain
            ccAt (s.rig, 34, 100);   // rock into WAH
            s.controller.update();
            s.rig.block (64);
            expectEquals (s.controller.liveEffectState (FxType::Wah), 1);
            expect (s.fx (0) == pianoFx);
            ccAt (s.rig, 35, 127);   // back to VOL at full
            s.controller.update();

            beginTest ("a third + Track: the input chain, its preset and the other tracks are exactly as they were");
            const auto guitar = s.input();
            const auto guitarName = s.controller.soundName();
            const auto position = s.controller.presetPosition();
            expect (! fxStackIsDry (guitar));
            act (s.rig, s.controller, Action::AddTrack);        // the instrument track is still the selected one
            expectEquals (s.numTracks(), 3);
            expectEquals (s.selected(), 2);
            expect (engine.recordsBoardInput (2));
            expect (s.input() == guitar, "nothing cleared, nothing copied: the same chain and settings");
            expectEquals (s.controller.soundName(), guitarName);
            expectEquals (s.controller.presetPosition(), position);
            expectEquals (monitors (s.rig, 3), juce::String ("101"), "the input moves to the new track; the keys stay on");
            expect (s.fx (0) == pianoFx);
            expect (s.audioTracksHaveNoFx());
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("the first audio track beside an instrument track records the input chain as it is; a new instrument track takes its own FX");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            const auto startup = s.input();
            expect (startup == factoryStack ("Clean"), "the startup sound");
            int created = -1;
            juce::String error;
            InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentPresets::indexOf ("grand"));
            s.settle();
            expect (s.input() == startup, "the instrument took its own FX, not the input chain's place");
            act (s.rig, s.controller, Action::AddTrack);
            expect (engine.recordsBoardInput (1));
            expect (s.input() == startup);
            expectEquals (s.controller.soundName(), juce::String ("Clean"));
            expect (engine.trackParams (1).monitor.load());
            expect (s.audioTracksHaveNoFx());

            // a new instrument track never takes or changes the guitar's FX
            expect (InstrumentTracks::addInstrumentTrack (engine, s.project, InstrumentPresets::indexOf ("grand"), created, error, s.numTracks()), error);
            s.settle();
            expectEquals (created, 2);
            expectEquals (s.selected(), 2);
            expect (! engine.recordsBoardInput (2), "an instrument track records its instrument");
            expect (s.project.trackFx[2] == InstrumentTracks::defaultFx (InstrumentPresets::get (InstrumentPresets::indexOf ("grand")).engine));
            expect (s.input() == startup);
            expect (engine.trackParams (1).monitor.load() && engine.trackParams (2).monitor.load());
        }

        beginTest ("the FBV's empty track switch adds a monitored audio track; the sound stays the input chain's");
        {
            // B on [piano]: track 2 appears recording, through the input chain
            Stage s;
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);
            s.makeInstrument (0);
            const auto pianoFx = s.fx (0);
            const auto sound = s.input();
            press (s.rig, 29);   // B
            expectEquals (s.numTracks(), 2);
            expect (s.rig.state (1, 0) == ClipState::Recording);
            s.controller.update();
            s.rig.block (64);
            expect (engine.recordsBoardInput (1));
            expect (engine.trackParams (1).monitor.load(), "it monitors although no track held its input");
            expect (s.input() == sound && sound == factoryStack ("Crunch"));
            expect (s.fx (0) == pianoFx);
            expect (s.messages.joinIntoString ("\n").contains ("Track 2 added"), s.messages.joinIntoString ("|"));

            // C on [piano, guitar] with the piano selected: track 3 takes the input's MON, no sound moves
            select (s.rig, s.controller, 0);
            press (s.rig, 30);   // C
            expectEquals (s.numTracks(), 3);
            s.controller.update();
            s.rig.block (64);
            expect (engine.recordsBoardInput (2));
            expect (s.input() == sound);
            expectEquals (monitors (s.rig, 3), juce::String ("101"));
            expect (s.fx (0) == pianoFx);
            expect (s.audioTracksHaveNoFx());
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("a keyboard's track button past the last track: an instrument track with the keys' instrument, macros and FX; its take is the instrument's from the press");
        {
            // Tine EP on track 1 (macro 1 turned, its delay on); the Oxygen's B2 adds track 2
            Stage s;
            auto& engine = *s.rig.engine;
            const auto tine = InstrumentPresets::indexOf ("ep-tine");
            InstrumentTracks::chooseSlot (engine, s.project, 0, tine);
            s.settle();
            engine.getTrackInstrument (0)->setMacro (0, 0.77f);
            s.project.trackFx[0][(size_t) TrackSlot::Delay].bypassed = false;
            s.project.applyFxStack (engine, MixerStripKind::Track, 0);
            s.settle();
            const auto keysFx = s.fx (0);
            const auto sound = s.input();
            const uint32_t oxygen = 77;
            engine.keyboardHub().attachDevice (oxygen, KeyboardLayouts::kOxygen49);
            s.rig.block (64);
            const auto send = [&] (uint8_t status, uint8_t d1, uint8_t d2)
            {
                const uint8_t m[] { status, d1, d2 };
                engine.pushKeyboardMidi (oxygen, m, 3);
            };
            const auto tapB2 = [&] { send (0xb0, 15, 14); s.rig.run (4608); send (0xb0, 15, 14); s.rig.run (4608); };

            tapB2();
            expectEquals (s.numTracks(), 2);
            expectEquals (s.selected(), 1);
            expect (s.rig.state (1, 0) == ClipState::Recording, "it records from the press, as before");
            s.settle();   // the message thread takes the request
            auto* copy = engine.getTrackInstrument (1);
            expect (copy != nullptr, "an instrument track");
            expect (copy != engine.getTrackInstrument (0), "with an instrument of its own");
            if (copy != nullptr)
            {
                expectEquals (copy->getPresetIndex(), tine);
                expectWithinAbsoluteError (copy->getMacro (0), 0.77f, 1.0e-6f);
            }
            expect (s.fx (1) == keysFx, "the keys' FX");
            expect (! engine.recordsBoardInput (1), "it records the instrument, not the input chain");
            expect (engine.trackParams (1).monitor.load());
            expect (s.input() == sound, "the guitar's sound is untouched");
            expectEquals (engine.keyboardHub().getFocusTrack(), 1, "the keys play the new track");
            expect (s.messages.joinIntoString ("\n").contains ("Track 2 added"), s.messages.joinIntoString ("|"));

            // a note on the keys, then B2 closes the take
            s.rig.run (4800);
            send (0x90, 60, 110);
            s.rig.run (24000);
            send (0x80, 60, 0);
            s.rig.run (96000);   // (its release dies away before the close: no tail rings into the loop start)
            tapB2();
            s.rig.run (48000);
            expect (s.rig.state (1, 0) == ClipState::Playing);
            ClipSnapshot clip;
            expect (engine.readClip (1, 0, clip) && clip.audio != nullptr);
            if (clip.audio != nullptr)
            {
                expect (! clip.audio->printedFx, "an instrument take: its FX replay on it");
                expectEquals (clip.channels, 2);
            }
            // the guitar (the rig's input) never reached it: silence up to the note, then the piano
            const auto take = s.rig.copyClip (1, 0);
            float before = 0.0f, after = 0.0f;
            for (size_t i = 0; i < take.size(); ++i)
                (i < 4800 ? before : after) = std::max (i < 4800 ? before : after, std::abs (take[i]));
            expect (before < 1.0e-3f, "no guitar in the take: " + juce::String (before));
            expect (after > 0.01f, juce::String (after));
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("the keys' track is bound to the keyboard that adds a track: the binding moves, only the new track sounds");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentPresets::indexOf ("ep-tine"));
            const juce::String name ("Oxygen 49");
            const auto oxygen = midiDeviceId (name);
            s.project.trackMidiInputs[0] = name;   // as the Keys view's MIDI input menu does
            engine.setTrackMidiInput (0, oxygen);
            engine.keyboardHub().attachDevice (oxygen, KeyboardLayouts::kOxygen49);
            s.settle();
            const auto send = [&] (uint8_t status, uint8_t d1, uint8_t d2)
            {
                const uint8_t m[] { status, d1, d2 };
                engine.pushKeyboardMidi (oxygen, m, 3);
                s.rig.run (4608);
            };
            send (0x90, 48, 100);   // a note held across the press ends on the track it began on
            expect (engine.getTrackInstrument (0)->noteOnCount() == 1);
            send (0xb0, 15, 14);    // B2: track 2
            send (0xb0, 15, 14);
            s.settle();
            expect (engine.getTrackInstrument (1) != nullptr);
            if (engine.getTrackInstrument (1) != nullptr)
            {
                send (0x80, 48, 0);
                const auto before = (int) engine.getTrackInstrument (0)->noteOnCount();
                send (0x90, 60, 110);
                expectEquals ((int) engine.getTrackInstrument (1)->noteOnCount(), 1, "the new track plays");
                expectEquals ((int) engine.getTrackInstrument (0)->noteOnCount(), before, "the old one does not");
                send (0x80, 60, 0);
                s.rig.run (48000 * 4);
                expectEquals (engine.getTrackInstrument (0)->activeVoices(), 0, "nothing hangs");
            }
            expect (engine.getTrackMidiInput (1) == oxygen && s.project.trackMidiInputs[1] == name);
            expect (engine.getTrackMidiInput (0) == 0 && s.project.trackMidiInputs[0].isEmpty(), "the project file has it once");
        }

        beginTest ("keyboard NextTrackOrNew past a recorded last track: the new track plays the keys' instrument; with no keys instrument, the default sound");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            // the computer keyboard's 2 (as MainComponent sends it), pressed and let go
            const auto key2 = [&]
            {
                Command c;
                c.type = Command::Type::TrackButton;
                c.track = 1;
                c.flag = true;
                engine.post (c);
                s.rig.run (4800);
                c.flag = false;
                engine.post (c);
                s.rig.run (4800);
                s.settle();
            };
            // no instrument anywhere: the keyboard's new track plays the default sound
            key2();
            expectEquals (s.numTracks(), 2);
            expect (s.rig.state (1, 0) == ClipState::Recording);
            expect (engine.getTrackInstrument (1) != nullptr
                    && engine.getTrackInstrument (1)->getPresetIndex() == InstrumentPresets::defaultIndex(), "no keys instrument: the default sound");
            key2();   // closes the take: track 2 holds a loop
            expect (s.rig.state (1, 0) != ClipState::Empty);

            {
                // the KeyStep's next track with no keys instrument anywhere: the default sound too
                Stage k;
                auto& e = *k.rig.engine;
                std::vector<float> loop (4800, 0.1f);
                const float* data[] { loop.data() };
                expect (e.installClip (0, 0, data, 1, 4800, 0.0, 1));
                k.settle();
                e.keyboardHub().attachDevice (77, KeyboardLayouts::kKeyStep);
                k.rig.block (64);
                for (const uint8_t value : { 127, 0 })
                {
                    const uint8_t tap[] { 0xb0, 102, value };
                    e.pushKeyboardMidi (77, tap, 3);
                    k.rig.run (64);
                }
                k.settle();
                expect (e.trackSlots() == TrackSlots { 1, 0 }.with (kFirstInstrumentSlot));
                expectEquals (k.selected(), kFirstInstrumentSlot);
                for (int scene = 0; scene < 4; ++scene)
                    expect (e.getSceneInstrument (4, scene) != nullptr && e.sceneValues (4, scene).preset == InstrumentPresets::defaultIndex());
                expect (e.trackParams (0).monitor.load(), "the guitar is still heard");
                expect (k.rig.state (4, 0) == ClipState::Empty);
            }

            // track 2 becomes a keys track; NextTrackOrNew from the KeyStep's Hold tap adds a track with it
            InstrumentTracks::chooseSlot (engine, s.project, 1, InstrumentPresets::indexOf ("grand"));
            s.settle();
            const uint32_t keyStep = 78;
            engine.keyboardHub().attachDevice (keyStep, KeyboardLayouts::kKeyStep);
            s.rig.block (64);
            expectEquals (engine.keyboardHub().getFocusTrack(), 1);
            const uint8_t press[] { 0xb0, 102, 127 }, release[] { 0xb0, 102, 0 };
            engine.pushKeyboardMidi (keyStep, press, 3);
            s.rig.run (64);
            engine.pushKeyboardMidi (keyStep, release, 3);
            s.rig.run (64);
            s.settle();
            // (in the first instrument slot, track 5)
            expect (engine.trackSlots() == TrackSlots { 2, 0 }.with (kFirstInstrumentSlot));
            expectEquals (s.selected(), 4);
            expect (engine.getTrackInstrument (4) != nullptr
                    && engine.getTrackInstrument (4)->getPresetIndex() == InstrumentPresets::indexOf ("grand"),
                    "NextTrackOrNew from the keys: the keys' instrument");
            expect (s.rig.state (4, 0) == ClipState::Empty, "nothing records");

            // the board's + Track stays a plain audio track, in the lowest free slot
            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.selected(), 2);
            expect (engine.getTrackInstrument (2) == nullptr && engine.recordsBoardInput (2));
        }

        beginTest ("the input chain's user plugins stay where they are: no track route copies, moves or reloads them");
        {
            FakeRacks racks;
            Stage s;
            racks.input = FakeRacks::one ("plugin amp");
            racks.inputWrites = 0;
            act (s.rig, s.controller, Action::AddTrack);
            expect (FakeRacks::is (racks.input, "plugin amp") && racks.inputWrites == 0);
            expect (racks.tracks[1].isVoid(), "an audio track gets no plugins");
            s.makeInstrument (0);                           // the first track becomes a keys track
            select (s.rig, s.controller, 0);
            act (s.rig, s.controller, Action::AddTrack);
            press (s.rig, 31);                              // D: the next empty track switch
            s.settle();
            expectEquals (s.numTracks(), 4);
            s.removeLastTrack();
            expect (FakeRacks::is (racks.input, "plugin amp"));
            expectEquals (racks.inputWrites, 0, "never reloaded: a plugin amp would glitch and lose its state");
            for (int t = 1; t < 4; ++t)
                expect (racks.tracks[(size_t) t].isVoid());
        }

        beginTest ("the board drives the input chain whatever track is selected, monitored or armed");
        {
            // track 1: the guitar; track 2: an audio track on another input; track 3: empty; track 4: keys
            Stage s (4);
            auto& engine = *s.rig.engine;
            engine.setTrackInput (1, 1, false);
            s.makeInstrument (3);
            const auto pianoFx = s.fx (3);
            expect (engine.recordsBoardInput (0) && ! engine.recordsBoardInput (1) && engine.recordsBoardInput (2)
                    && ! engine.recordsBoardInput (3));
            const Action recalls[] { Action::RecallPreset2, Action::RecallPreset3 };
            int step = 0;
            for (const int track : { 1, 3, 2, 0, 3, 1 })
            {
                select (s.rig, s.controller, track);
                expectEquals (s.selected(), track);
                if (step == 3)
                    for (int t = 0; t < 4; ++t)
                        engine.setTrackMonitor (t, false);   // nothing monitors: the chain is still the board's
                const auto& preset = FxPresets::factory()[(size_t) (1 + step % 2)];
                act (s.rig, s.controller, recalls[step % 2]);
                const auto label = "track " + juce::String (track + 1) + " selected";
                expect (s.project.inputFx == preset.stack, label);
                expectEquals (s.controller.soundName(), preset.name, label);
                s.controller.stepPreset (1);
                s.rig.block (64);
                expect (s.project.inputFx == FxPresets::factory()[(size_t) (2 + step % 2)].stack, label);
                const auto delay = s.controller.liveEffectState (FxType::Delay);
                act (s.rig, s.controller, Action::ToggleDelay);
                expectEquals (s.controller.liveEffectState (FxType::Delay), 1 - delay, label);
                expect (s.fx (3) == pianoFx, label + ": the keys keep their FX");
                expect (s.audioTracksHaveNoFx(), label + ": no audio track got a chain");
                ++step;
            }
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("FUNCTION 1 as the on-screen board sends it: selected, MON on, nothing recording, no sound changed");
        {
            // (the Loops pane's button and the board's switches pressed in the app itself:
            // the WindowsAddTrackRoutes ctest, MainComponent's add-track-routes check)
            FakeRacks racks;
            Stage s;
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch on the input chain
            racks.input = FakeRacks::one ("plugin amp");
            racks.inputWrites = 0;
            const auto position = s.controller.presetPosition();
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
            expect (engine.recordsBoardInput (1), "and records the input chain");
            expect (engine.trackParams (1).monitor.load(), "MON on");
            expect (s.input() == factoryStack ("Crunch"), "the chain is untouched");
            expectEquals (s.controller.soundName(), juce::String ("Crunch"));
            expectEquals (s.controller.presetPosition(), position);
            expect (FakeRacks::is (racks.input, "plugin amp") && racks.inputWrites == 0, "its plugins too");
            expect (s.audioTracksHaveNoFx() && racks.tracks[1].isVoid());
            expect (s.rig.state (1, 0) == ClipState::Empty, "nothing records");
            expect (s.messages[s.messages.size() - 1].contains ("added (nothing recording)"), s.messages[s.messages.size() - 1]);
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("loops keep the sound they were recorded with: presets, switches, + Track and the empty switch never change them");
        {
            constexpr int64_t kLoop = 19200;
            Stage s (2);
            auto& engine = *s.rig.engine;
            engine.setTrackInput (1, 1, false);                 // track 2 records another input: dry
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch
            s.rig.run (4800);
            const auto start = s.rig.pos();
            s.rig.cycle (0, 0);
            s.rig.cycle (1, 0);
            s.rig.run (1);
            s.rig.runTo (start + kLoop);
            s.rig.cycle (0, 0);
            s.rig.cycle (1, 0);
            s.rig.run (64);
            expect (s.rig.state (0, 0) == ClipState::Playing && s.rig.state (1, 0) == ClipState::Playing);
            s.rig.run (s.rig.declick());   // what is played just past the loop end is folded into its start
            expect (! s.rig.slot (0, 0).capturing.load() && ! s.rig.slot (1, 0).capturing.load());
            const auto length = s.rig.length (0, 0);
            expectGreaterThan ((juce::int64) length, (juce::int64) 0);
            const auto wetL = s.rig.copyClip (0, 0, 0);
            const auto wetR = s.rig.copyClip (0, 0, 1);
            const auto dry = s.rig.copyClip (1, 0, 0);
            const auto peakOf = [] (const std::vector<float>& samples)
            {
                float peak = 0.0f;
                for (auto v : samples)
                    peak = std::max (peak, std::abs (v));
                return peak;
            };
            expectEquals (s.rig.slot (1, 0).channels.load(), 1);
            expectWithinAbsoluteError (peakOf (dry), 0.25f, 0.001f, "the other input is recorded as it came in");
            expectEquals (s.rig.slot (0, 0).channels.load(), 2, "the board input is recorded through the chain, in stereo");
            expectGreaterThan (std::abs (peakOf (wetL) - 0.25f), 0.01f, "with the preset's sound");

            // what the wet loop plays, one cycle, with nothing monitored
            engine.setTrackMonitor (0, false);
            engine.setTrackMonitor (1, false);
            engine.trackParams (1).mute.store (true);
            std::vector<float> heard;
            const auto cycle = [&]
            {
                s.rig.runTo (((s.rig.pos() + 4096) / length + 1) * length);
                heard.assign ((size_t) length, 0.0f);
                const auto from = s.rig.pos();
                s.rig.onBlock = [&] (int n)
                {
                    const auto at = s.rig.pos() - n - from;
                    for (int i = 0; i < n; ++i)
                        if (at + i >= 0 && at + i < length)
                            heard[(size_t) (at + i)] = s.rig.out[0][(size_t) i];
                };
                s.rig.runTo (from + length);
                s.rig.onBlock = nullptr;
                return heard;
            };
            const auto before = cycle();
            float loud = 0.0f;
            for (auto v : before)
                loud = std::max (loud, std::abs (v));
            expectGreaterThan (loud, 0.01f);

            act (s.rig, s.controller, Action::RecallPreset3);   // another preset
            act (s.rig, s.controller, Action::ToggleDelay);     // a switch
            s.controller.toggleStomp (TrackSlot::Drive1);       // a pedal on the screen
            s.controller.setStompParameter (TrackSlot::Delay, DelayParam::Time, 123.0f);
            act (s.rig, s.controller, Action::AddTrack);        // + Track
            press (s.rig, 31);                                  // the empty switch D: track 4, recording
            s.settle();
            expectEquals (s.numTracks(), 4);
            s.rig.post (Command::Type::Clear, 3, 0);
            engine.setTrackMonitor (2, false);
            engine.setTrackMonitor (3, false);
            s.settle();
            expect (! (s.input() == factoryStack ("Crunch")), "the chain plays another sound now");
            s.rig.run (48000);                                  // the new sound's tails are not the loops'

            expect (s.rig.copyClip (0, 0, 0) == wetL && s.rig.copyClip (0, 0, 1) == wetR, "the recorded audio is untouched");
            expect (s.rig.copyClip (1, 0, 0) == dry);
            const auto after = cycle();
            float moved = 0.0f;
            for (size_t i = 0; i < before.size(); ++i)
                moved = std::max (moved, std::abs (after[i] - before[i]));
            expectWithinAbsoluteError (moved, 0.0f, 1.0e-6f, "the loops sound exactly as before");
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("Playback overrides affect only the recorded loop, survive save, and clear without rewriting the take");
        {
            Stage s (2);
            auto& rig = s.rig;
            auto& e = *rig.engine;
            const auto board = s.input();
            e.setTrackMonitor (1, false);
            rig.cycle (0, 0);
            rig.run (24000);
            rig.cycle (0, 0);
            rig.run (4800);
            e.setTrackMonitor (0, false);
            rig.run (4800);
            const auto original = rig.copyClip (0, 0);
            const auto before = outputPeak (rig, 24000);
            expect (before > 0.001f);
            auto stack = trackChain();
            auto& drive = stack[TrackSlot::Drive1];
            drive.bypassed = false;
            drive.mix = 1.0f;
            s.project.setPlaybackFx (e, 0, stack);
            rig.run (4800);
            const auto wet = outputPeak (rig, 24000);
            expectGreaterThan (std::abs (wet - before), 0.001f, "Printed audio did not pass through the override");
            std::vector<float> wetL, wetR;
            expect (e.renderReplayPrint (0, 0, {}, wetL, wetR));
            select (rig, s.controller, 1);
            expect (s.input() == board && s.project.playbackFx[1].empty());
            expectWithinAbsoluteError (outputPeak (rig, 24000), wet, 0.001f, "Selecting another track changed the loop");
            expect (rig.copyClip (0, 0) == original);
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindPlayback", "");
            juce::String error;
            expect (folder.createDirectory().wasOk());
            expect (ProjectIO::save (e, s.project, folder, error), error);
            {
                Stage loaded;
                expect (ProjectIO::load (*loaded.rig.engine, loaded.project, folder, error), error);
                loaded.settle();
                expect (loaded.project.playbackFx[0] == stack && loaded.project.playbackFx[1].empty(), "Playback settings did not round trip");
                expect (loaded.input() == board);
            }
            folder.deleteRecursively();
            s.project.setPlaybackFx (e, 0, {});
            rig.run (4800);
            expectWithinAbsoluteError (outputPeak (rig, 24000), before, 0.001f, "Reset missed the original level");
            std::vector<float> expectedL, expectedR;
            expect (e.renderReplayPrint (0, 0, stack, expectedL, expectedR));
            expect (! wetL.empty() && wetL == expectedL && wetR == expectedR, "A transferred loop missed its playback effects");
            expect (s.input() == board && rig.copyClip (0, 0) == original);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("A playback override cannot change live monitoring or what the next recording captures");
        {
            Stage s;
            auto& rig = s.rig;
            auto& e = *rig.engine;
            FxPresets::applyToInput (e, s.project, trackChain());
            rig.source = [] (int64_t, int) { return 0.15f; };
            rig.run (48000);
            const auto clear = outputPeak (rig, 1024);
            expectGreaterThan (clear, 0.01f);
            s.project.setPlaybackFx (e, 0, factoryStack ("Lead"));
            rig.run (4800);
            expectWithinAbsoluteError (outputPeak (rig, 1024), clear, 0.0001f, "Live input changed");
            rig.cycle (0, 0);
            rig.run (24000);
            rig.cycle (0, 0);
            rig.run (4800);
            expectWithinAbsoluteError (rig.sample (0, 0, 8000), 0.15f, 0.0001f, "The playback stack was recorded");
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("Instrument playback can replace the live rack and a stopped loop leaves no delay in the next scene");
        {
            Stage s;
            auto& rig = s.rig;
            auto& e = *rig.engine;
            s.makeInstrument (0);
            SceneStates::spread (e, s.project, 0);   // the same track in both scenes
            e.setTrackMonitor (0, false);
            const auto instrument = s.fx (0);
            const auto input = s.input();
            std::vector<float> signal (24000, 0.1f);
            const float* data[] { signal.data() };
            expect (e.installClip (0, 0, data, 1, (int64_t) signal.size()));
            std::fill (signal.begin(), signal.end(), 0.0f);
            expect (e.installClip (0, 1, data, 1, (int64_t) signal.size()));
            s.settle();
            rig.post (Command::Type::Launch, 0, 0);
            rig.run (4800);
            const auto dry = outputPeak (rig, 1024);
            auto fx = trackChain();
            auto& delay = fx[TrackSlot::Delay];
            delay.bypassed = false;
            delay.mix = 0.8f;
            delay.values[DelayParam::Time] = 100;
            delay.values[DelayParam::Feedback] = 0.65f;
            s.project.setPlaybackFx (e, 0, fx);
            SceneStates::spread (e, s.project, 0);
            rig.run (48000);
            expectGreaterThan (std::abs (outputPeak (rig, 1024) - dry), 0.01f);
            expect (s.fx (0) == instrument && s.input() == input);
            rig.post (Command::Type::StopAll);
            rig.run (2400);
            rig.post (Command::Type::Launch, 0, 1);
            rig.run (480);
            expect (rig.state (0, 1) == ClipState::Playing);
            expectWithinAbsoluteError (outputPeak (rig, 12000), 0.0f, 1.0e-5f, "The previous scene's delay leaked");
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("giving the selected guitar track an instrument leaves the input chain and the other audio tracks alone");
        {
            Stage s (2);
            s.rig.engine->setTrackInput (1, 1, false);
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch
            s.makeInstrument (0);
            expect (s.input() == factoryStack ("Crunch"), "the chain stays on the input");
            expect (! (s.project.trackFx[0] == factoryStack ("Crunch")), "the keys have their own FX, not the guitar's");
            expect (s.audioTracksHaveNoFx(), "nothing was written onto the other audio track");
            s.controller.update();
            expect (s.audioTracksHaveNoFx() && s.input() == factoryStack ("Crunch"));
            expectEquals (s.controller.soundName(), juce::String ("Crunch"));
        }

        beginTest ("removing the last track: the input is heard on the track that stays, the input chain keeps its sound and plugins");
        {
            FakeRacks racks;
            Stage s;
            act (s.rig, s.controller, Action::RecallPreset2);
            racks.input = FakeRacks::one ("plugin amp");
            racks.inputWrites = 0;
            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (monitors (s.rig, 2), juce::String ("01"), "the new track took the input");
            act (s.rig, s.controller, Action::RecallPreset3);   // recalled while track 2 was selected: it is the input chain's
            const auto third = FxPresets::factory()[2];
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
            expect (s.input() == third.stack, "the sound was never the removed track's: it stays");
            expectEquals (s.controller.soundName(), third.name);
            expect (FakeRacks::is (racks.input, "plugin amp") && racks.inputWrites == 0, "and so do the chain's plugins");
            expect (s.audioTracksHaveNoFx());
            expect (outputPeak (s.rig, 4096) > 0.001f, "the input is heard");

            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.numTracks(), 2);
            expect (s.rig.engine->getTrackInstrument (1) == nullptr);
            expect (s.rig.engine->recordsBoardInput (1));
            expectEquals (monitors (s.rig, 2), juce::String ("01"));
            expect (s.input() == third.stack);
            expect (racks.inputWrites == 0 && racks.tracks[1].isVoid());
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("removing a keys track, then + Track: the new track is an audio track with no FX; the keys' FX and plugins went with them");
        {
            FakeRacks racks;
            Stage s;
            act (s.rig, s.controller, Action::AddTrack);
            const auto sound = s.input();
            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (*s.rig.engine, s.project, InstrumentPresets::indexOf ("grand"), created, error, s.numTracks()), error);
            s.settle (2);
            expectEquals (created, 2);
            expect (s.rig.engine->getTrackInstrument (2) != nullptr);
            expect (! fxStackIsDry (s.project.trackFx[2]));
            racks.tracks[2] = FakeRacks::one ("keys chorus");
            s.removeLastTrack();
            expectEquals (s.numTracks(), 2);
            expect (s.rig.engine->getTrackInstrument (2) == nullptr, "the instrument went with the track");
            expect (fxStackIsDry (s.project.trackFx[2]) && s.rig.engine->getTrackChain (2) == nullptr);
            expect (racks.tracks[2].isVoid(), "its plugins too");
            expect (! s.project.audioMonitorBeforeInstrument[2].has_value());
            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.numTracks(), 3);
            expect (s.rig.engine->getTrackInstrument (2) == nullptr, "the new track is an audio track");
            expect (s.rig.engine->trackParams (2).monitor.load());
            expect (s.rig.engine->recordsBoardInput (2));
            expect (s.input() == sound && s.audioTracksHaveNoFx());
        }

        beginTest ("a new project: the chain starts from the startup sound, never from what the last project played");
        {
            Stage s (2);
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch
            expectEquals (s.controller.soundName(), juce::String ("Crunch"));
            // File > New, as the app does it: the mixer reset, a fresh project, the startup sound
            ProjectIO::resetMixer (*s.rig.engine);
            s.project = ProjectInfo();
            ProjectIO::installTrackChains (*s.rig.engine, s.project);   // the whole chain, all off
            s.controller.projectChanged();
            expect (fxStackIsDry (s.input()));
            expectEquals (s.controller.soundName(), juce::String ("Dry"));
            expect (s.controller.loadStartupSound (true));
            s.settle();
            expect (s.input() == factoryStack ("Clean"));
            expectEquals (s.controller.soundName(), juce::String ("Clean"));
            expect (! s.controller.loadStartupSound(), "a chain that plays something is never replaced");
            select (s.rig, s.controller, 1);
            select (s.rig, s.controller, 0);
            expect (s.input() == factoryStack ("Clean") && s.audioTracksHaveNoFx(), "selecting tracks carries nothing");
        }

        beginTest ("a track becomes an audio track in the block that takes its instrument away: it records the input chain, with no FX left");
        {
            FakeRacks racks;
            Stage s (2);
            auto& engine = *s.rig.engine;
            engine.setTrackInput (1, 1, false);                     // tracks 1 and 2 both monitor
            act (s.rig, s.controller, Action::RecallPreset2);
            select (s.rig, s.controller, 1);
            const auto guitar = s.input();

            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (engine, s.project, InstrumentPresets::indexOf ("grand"), created, error, s.numTracks()), error);
            expectEquals (created, 2);
            const auto keysFx = s.project.trackFx[2];
            expect (! fxStackIsDry (keysFx));
            racks.tracks[2] = FakeRacks::one ("keys chorus");
            s.controller.update();   // before any block saw the new track
            s.rig.block (64);
            expectEquals (s.selected(), 2);
            expect (! engine.recordsBoardInput (2));
            s.settle (2);
            expect (s.project.trackFx[2] == keysFx, "the keys keep their own FX");
            expect (s.input() == guitar);

            // back to an audio input: the instrument's FX and plugins go with it; nothing is put in their place
            InstrumentTracks::chooseSlot (engine, s.project, 2, InstrumentTracks::kNoInstrument);
            s.rig.block (64);
            expect (engine.getTrackInstrument (2) == nullptr);
            expect (engine.recordsBoardInput (2));
            expect (fxStackIsDry (s.project.trackFx[2]) && engine.getTrackChain (2) == nullptr, "an audio track has no FX");
            expect (racks.tracks[2].isVoid(), "nor plugins");
            expect (s.input() == guitar && racks.inputWrites == 0, "the input chain is untouched");
            expectEquals (s.controller.soundName(), juce::String ("Crunch"));
            s.settle();
            expect (s.audioTracksHaveNoFx() && s.input() == guitar);
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("a switch or TAP on the audio thread is the input chain's own: converting or adding a track does not lose it");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);   // Crunch
            // the board on the audio thread: TAP sets the delay time, a switch turns the delay on.
            // Neither writes the project's copy of the chain
            auto* chain = dynamic_cast<MixerFxStack*> (engine.getInputChain());
            expect (chain != nullptr);
            if (chain == nullptr)
                return;
            expect (chain->setEffectParameter (FxType::Delay, DelayParam::Time, 432.0f));
            expect (chain->setEffectBypassed (FxType::Delay, false));
            const auto played = s.input();
            expect (! (played == factoryStack ("Crunch")));

            s.makeInstrument (0);
            expect (s.input() == played, "the chain plays on as it was");
            act (s.rig, s.controller, Action::AddTrack);
            expect (s.input() == played);
            InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentTracks::kNoInstrument);
            s.settle();
            expect (s.input() == played);
            expect (engine.getInputChain() == chain, "the same chain object: never rebuilt, so no tail is cut");
            expectEquals (s.rig.callbackAllocations, 0LL);
        }

        beginTest ("-Track before the engine's next block: nothing lands on the removed track, the input chain is untouched");
        {
            FakeRacks racks;
            Stage s;
            act (s.rig, s.controller, Action::RecallPreset2);
            racks.input = FakeRacks::one ("plugin amp");
            racks.inputWrites = 0;
            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.selected(), 1);
            // the grid's -Track, then the app's timer before the audio callback
            s.rig.post (Command::Type::SetGridSize, 1, s.rig.engine->transport().numScenes.load());
            s.controller.trackRemoved (1);
            s.controller.update();
            expect (s.audioTracksHaveNoFx() && racks.tracks[1].isVoid());
            s.settle();
            expectEquals (s.numTracks(), 1);
            expectEquals (monitors (s.rig, 2), juce::String ("10"));

            act (s.rig, s.controller, Action::AddTrack);        // the next + Track is a normal new track
            expectEquals (monitors (s.rig, 2), juce::String ("01"));

            // -Track and + Track before the engine ran at all
            s.rig.post (Command::Type::SetGridSize, 1, s.rig.engine->transport().numScenes.load());
            s.controller.trackRemoved (1);
            s.controller.update();
            s.rig.engine->postAction (Action::AddTrack);
            s.controller.update();
            s.settle (4);
            expectEquals (s.numTracks(), 2);
            expectEquals (s.selected(), 1);
            expect (s.rig.engine->trackParams (1).monitor.load());
            expect (s.rig.engine->recordsBoardInput (1));
            expect (s.input() == factoryStack ("Crunch"));
            expect (FakeRacks::is (racks.input, "plugin amp") && racks.inputWrites == 0);
            expect (s.audioTracksHaveNoFx() && racks.tracks[1].isVoid());
            expectEquals (s.rig.callbackAllocations, 0LL);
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
                expect (InstrumentTracks::addInstrumentTrack (engine, s.project, InstrumentPresets::indexOf ("grand"), created, error, s.numTracks()), error);
                s.settle (2);
                expectEquals (s.selected(), 1);
                expect (engine.trackParams (1).monitor.load());
                s.removeLastTrack();
                expectEquals (s.selected(), 0);
                expect (! engine.trackParams (0).monitor.load(), "the guitar's MON stays off");
                expect (! engine.trackParams (1).monitor.load());
            }
        }

        beginTest ("the Input FX input picker moves the chain and its tracks to another input: no MON changes");
        {
            {
                // three guitar tracks, the player hears the input on track 2
                Stage s (3);
                auto& engine = *s.rig.engine;
                engine.setTrackMonitor (1, true);
                expectEquals (monitors (s.rig, 3), juce::String ("010"));
                engine.moveBoardInput ({ 1, false });
                expect (engine.boardInput() == TrackInput { 1, false });
                for (int t = 0; t < 3; ++t)
                    expect (engine.recordsBoardInput (t), "track " + juce::String (t + 1) + " came along");
                expectEquals (monitors (s.rig, 3), juce::String ("010"), "MON stays on the track that had it");
            }
            {
                // monitoring off on purpose (heard through an amplifier): it stays off
                Stage s (2);
                auto& engine = *s.rig.engine;
                engine.setTrackMonitor (0, false);
                engine.setTrackMonitor (1, false);
                engine.moveBoardInput ({ 1, false });
                expect (engine.recordsBoardInput (0) && engine.recordsBoardInput (1));
                expectEquals (monitors (s.rig, 2), juce::String ("00"), "nothing starts to sound");
            }
            {
                // a microphone track is heard on the input the chain moves to: that input is still heard once
                Stage s (2);
                auto& engine = *s.rig.engine;
                engine.setTrackInput (1, 1, false);
                engine.setTrackMonitor (0, true);
                engine.setTrackMonitor (1, true);
                expectEquals (monitors (s.rig, 2), juce::String ("11"));
                engine.moveBoardInput ({ 1, false });
                expect (engine.recordsBoardInput (0) && engine.recordsBoardInput (1));
                expectEquals (monitors (s.rig, 2), juce::String ("01"), "one MON on an input");
            }
        }

        beginTest ("-Track: the removed track's record input goes back to the board input, where new tracks start");
        {
            // track 2 was moved to another input; the board input is the first
            Stage s (2);
            auto& engine = *s.rig.engine;
            act (s.rig, s.controller, Action::RecallPreset2);
            engine.setTrackInput (1, 1, true);
            select (s.rig, s.controller, 1);
            select (s.rig, s.controller, 0);
            s.rig.post (Command::Type::SetGridSize, 1, engine.transport().numScenes.load());
            s.controller.trackRemoved (1);
            s.rig.block (64);
            s.controller.update();
            s.rig.block (64);
            expectEquals (monitors (s.rig, 2), juce::String ("10"));

            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (engine.trackParams (1).inputChannel.load(), 0, "the new track records the player's input");
            expect (! engine.trackParams (1).stereoInput.load());
            expect (engine.recordsBoardInput (1), "the board input: through the input chain");
            expectEquals (monitors (s.rig, 2), juce::String ("01"), "and takes it over from the track that held it");
            expect (s.input() == factoryStack ("Crunch"));
        }

        beginTest ("-Track with a keys track left selected: the guitar track below takes its input's MON back");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (engine, s.project, InstrumentPresets::indexOf ("grand"), created, error, s.numTracks()), error);
            s.settle (2);
            act (s.rig, s.controller, Action::AddTrack);
            expectEquals (s.numTracks(), 3);
            expectEquals (monitors (s.rig, 3), juce::String ("011"), "the new track took the guitar's input; keys monitor beside it");
            s.removeLastTrack();
            expectEquals (s.selected(), 1);
            expectEquals (monitors (s.rig, 3), juce::String ("110"), "the input is heard again on the guitar track");
            expect (outputPeak (s.rig, 4096) > 0.001f, "the input is heard");
        }

        beginTest ("a monitored track given an instrument hands its input's MON on; back to audio takes it back");
        {
            Stage s (2);
            auto& engine = *s.rig.engine;
            expectEquals (monitors (s.rig, 2), juce::String ("10"));
            s.makeInstrument (0);
            expectEquals (monitors (s.rig, 2), juce::String ("11"), "track 2 records the same input: it is heard there");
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
            expectEquals (monitors (s.rig, 2), juce::String ("01"), "the selected track stays the one heard");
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
            expect (s.project.audioMonitorBeforeInstrument[1].has_value() && ! *s.project.audioMonitorBeforeInstrument[1]);
            expect (InstrumentTracks::chooseSlot (engine, s.project, 1, -1));
            expectEquals (monitors (s.rig, 2), juce::String ("10"), "the microphone's MON is off again");
            expect (! s.project.audioMonitorBeforeInstrument[1].has_value(), "used once");

            // not known (a project from before MON was kept): the selected track takes its input back
            s.makeInstrument (1);
            s.project.audioMonitorBeforeInstrument[1].reset();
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
            expect (! s.project.audioMonitorBeforeInstrument[0].has_value(), "off by the rule, not the player");
            select (s.rig, s.controller, 0);
            expect (InstrumentTracks::chooseSlot (engine, s.project, 0, InstrumentTracks::kNoInstrument));
            s.rig.block (64);
            s.controller.update();
            expectEquals (monitors (s.rig, 2), juce::String ("10"), "the selected track is heard");
        }

        beginTest ("the MON before the instrument is saved with the project, and read from a 4.0 project");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindAudioMonitor", "");
            expect (folder.createDirectory().wasOk());
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            juce::String error;
            {
                Stage s (2);
                s.rig.engine->setTrackInput (1, 1, false);
                select (s.rig, s.controller, 1);
                s.rig.engine->setTrackMonitor (1, false);
                s.makeInstrument (1);
                expect (ProjectIO::save (*s.rig.engine, s.project, folder, error), error);
            }
            auto saved = juce::JSON::parse (file.loadFileAsString());
            const auto savedTracks = saved.getProperty ("tracks", {});
            expect (savedTracks[1].getProperty ("audioMonitor", {}).isBool() && ! (bool) savedTracks[1].getProperty ("audioMonitor", {}));
            expect (! savedTracks[0].hasProperty ("audioMonitor"), "an audio track saves none");
            expect (! savedTracks[1].hasProperty ("audioFxBeforeInstrument"), "4.0's stash of the guitar's FX is gone");
            {
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                const auto& loaded = s.project.audioMonitorBeforeInstrument[1];
                expect (loaded.has_value() && ! *loaded);
                expect (! s.project.audioMonitorBeforeInstrument[0].has_value());
            }
            // 4.0.1 kept it inside the track's "audioFxBeforeInstrument"
            {
                auto* track = saved.getProperty ("tracks", {}).getArray()->getReference (1).getDynamicObject();
                track->removeProperty ("audioMonitor");
                auto stash = std::make_unique<juce::DynamicObject>();
                stash->setProperty ("monitor", false);
                track->setProperty ("audioFxBeforeInstrument", juce::var (stash.release()));
                expect (file.replaceWithText (juce::JSON::toString (saved)));
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                const auto& loaded = s.project.audioMonitorBeforeInstrument[1];
                expect (loaded.has_value() && ! *loaded);
            }
            folder.deleteRecursively();
        }

        beginTest ("back to an audio input: no FX of its own, whatever the track was before; other tracks and the input chain are untouched");
        {
            const auto grand = InstrumentPresets::indexOf ("grand");
            const auto back = [] (Stage& s, int track)
            {
                InstrumentTracks::chooseSlot (*s.rig.engine, s.project, track, InstrumentTracks::kNoInstrument);
                s.settle (2);
            };
            {
                // created as an instrument track beside the guitar
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);   // Crunch
                int created = -1;
                juce::String error;
                expect (InstrumentTracks::addInstrumentTrack (*s.rig.engine, s.project, grand, created, error, s.numTracks()), error);
                s.settle (2);
                expectEquals (created, 1);
                back (s, 1);
                expect (s.rig.engine->getTrackInstrument (1) == nullptr);
                expect (s.audioTracksHaveNoFx(), "not the instrument's EQ, delay and reverb");
                expect (s.rig.engine->recordsBoardInput (1));
                expect (s.input() == factoryStack ("Crunch"));
                expectEquals (s.controller.soundName(), juce::String ("Crunch"));
                expectEquals (monitors (s.rig, 2), juce::String ("01"), "the selected track is the one heard");
                const TrackParams defaults;
                const auto& params = s.rig.engine->trackParams (1);
                expect (params.liveFx.load() == defaults.liveFx.load() && params.replayFx.load() == defaults.replayFx.load()
                        && params.captureFxChanges.load() == defaults.captureFxChanges.load()
                        && params.replayFxChanges.load() == defaults.replayFxChanges.load(), "the instrument's FX switches are reset");
            }
            {
                // the only track, converted in place and back
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);
                s.makeInstrument (0);
                back (s, 0);
                expect (s.audioTracksHaveNoFx());
                expect (s.input() == factoryStack ("Crunch"), "the guitar's sound was on the input all along");
                expect (s.rig.engine->trackParams (0).monitor.load());
                expect (outputPeak (s.rig, 4096) > 0.001f, "and is heard again");
            }
            {
                // a second instrument track beside a first: the first keeps its instrument and FX
                Stage s;
                s.makeInstrument (0);
                const auto first = s.fx (0);
                int created = -1;
                juce::String error;
                expect (InstrumentTracks::addInstrumentTrack (*s.rig.engine, s.project, grand, created, error, s.numTracks()), error);
                s.settle (2);
                back (s, 1);
                expect (s.rig.engine->getTrackInstrument (0) != nullptr && s.fx (0) == first);
                expect (s.audioTracksHaveNoFx());
            }
        }

        beginTest ("an instrument track's plugins are its own: saved with it, never the input chain's, and gone when it goes back to audio");
        {
            FakeRacks racks;
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindInstrumentPlugins", "");
            expect (folder.createDirectory().wasOk());
            juce::String error;
            {
                Stage s;
                act (s.rig, s.controller, Action::RecallPreset2);   // Crunch and a plugin amp on the input chain
                racks.input = FakeRacks::one ("plugin amp");
                s.makeInstrument (0);
                racks.tracks[0] = FakeRacks::one ("keys chorus");   // the keys get a plugin of their own
                act (s.rig, s.controller, Action::AddTrack);
                expect (racks.tracks[1].isVoid(), "the audio track beside them gets none");
                expect (ProjectIO::save (*s.rig.engine, s.project, folder, error), error);
            }
            const auto saved = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            expect (FakeRacks::is (saved.getProperty ("inputFx", {}).getProperty ("plugins", {}), "plugin amp"));
            expect (FakeRacks::is (saved.getProperty ("tracks", {})[0].getProperty ("plugins", {}), "keys chorus"));
            expect (! saved.getProperty ("tracks", {})[1].hasProperty ("plugins") && ! saved.getProperty ("tracks", {})[1].hasProperty ("fx"));
            racks.input = juce::var();
            racks.tracks = {};
            {
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                s.controller.projectChanged();
                s.settle();
                expect (s.project.inputFxLoaded);
                expect (FakeRacks::is (racks.input, "plugin amp") && FakeRacks::is (racks.tracks[0], "keys chorus"));
                expect (s.input() == factoryStack ("Crunch"));
                racks.inputWrites = 0;
                InstrumentTracks::chooseSlot (*s.rig.engine, s.project, 0, InstrumentTracks::kNoInstrument);
                s.settle();
                expect (racks.tracks[0].isVoid(), "the keys' plugin went with the instrument");
                expect (FakeRacks::is (racks.input, "plugin amp") && racks.inputWrites == 0);
                expect (s.audioTracksHaveNoFx());
            }
            folder.deleteRecursively();
        }

        beginTest ("+ Track, an empty switch and a new keys track land on the board input, whatever input the unused tracks were left on");
        {
            const TrackInput in1 { 0, false }, in2 { 1, false };
            const auto onBoard = [] (Stage& s, int track)
            {
                const auto& p = s.rig.engine->trackParams (track);
                return TrackInput { p.inputChannel.load(), p.stereoInput.load() } == s.rig.engine->boardInput()
                       && s.rig.engine->recordsBoardInput (track);
            };
            {
                // the input last picked in a track selector was In 1 (every unused track waits on it);
                // the player moved the board, and its track, to In 2 in the Input FX panel
                Stage s;
                ProjectIO::setNewTrackInput (*s.rig.engine, 1, in1);
                s.rig.engine->moveBoardInput (in2);
                expect (s.rig.engine->boardInput() == in2 && onBoard (s, 0));
                act (s.rig, s.controller, Action::AddTrack);   // + Track, FUNCTION 1
                expectEquals (s.numTracks(), 2);
                expect (onBoard (s, 1), "+ Track records the input chain on In 2, not In 1 dry");
                press (s.rig, 30);                              // C: an empty switch, recording at once
                expectEquals (s.numTracks(), 3);
                expect (s.rig.state (2, 0) == ClipState::Recording);
                expect (onBoard (s, 2), "the empty switch's take is the input chain's");
                // a keys track added beside them, then back to an audio input: the board input too
                int created = -1;
                juce::String error;
                expect (InstrumentTracks::addInstrumentTrack (*s.rig.engine, s.project, InstrumentPresets::indexOf ("grand"), created, error, s.numTracks()), error);
                s.settle();
                InstrumentTracks::chooseSlot (*s.rig.engine, s.project, created, InstrumentTracks::kNoInstrument);
                s.settle();
                expect (onBoard (s, created), "back to an audio input records the input chain");
                // -Track, then + Track again
                s.removeLastTrack();
                act (s.rig, s.controller, Action::AddTrack);
                expect (onBoard (s, created));
            }
            {
                // a guitar track given an instrument while the board moves to In 2: back to audio, it is on In 2
                Stage s (2);
                s.makeInstrument (1);
                s.rig.engine->moveBoardInput (in2);
                InstrumentTracks::chooseSlot (*s.rig.engine, s.project, 1, InstrumentTracks::kNoInstrument);
                s.settle();
                expect (onBoard (s, 0) && onBoard (s, 1), "the keys track came along with the board");
            }
            {
                // a 5.0 project whose board is on In 2, opened while the remembered input is In 1
                const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                        .getNonexistentChildFile ("LoopMindBoardInputOpen", "");
                expect (folder.createDirectory().wasOk());
                expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (R"({
                    "format": "LoopMind2", "version": 2, "sampleRate": 48000.0, "numTracks": 1, "numScenes": 4,
                    "tracks": [ { "name": "Gtr", "inputChannel": 1 } ],
                    "inputFx": { "input": { "channel": 1, "stereo": false } }, "clips": [] })"));
                Stage s;
                juce::String error;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error, in1), error);
                s.controller.projectChanged();
                s.settle();
                expect (s.rig.engine->boardInput() == in2 && onBoard (s, 0));
                act (s.rig, s.controller, Action::AddTrack);
                expect (onBoard (s, 1), "a track added to the opened project records its board input");
                press (s.rig, 30);
                expect (onBoard (s, 2));
                folder.deleteRecursively();
            }
        }

        beginTest ("the loops an emptied instrument slot left play as recorded under the next instrument, in the session and after save and reopen");
        {
            const auto grand = InstrumentPresets::indexOf ("grand");
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindEmptiedSlot", "");
            expect (folder.createDirectory().wasOk());
            const auto printed = [] (Stage& s, int scene)
            {
                ClipSnapshot snap;
                return s.rig.engine->readClip (0, scene, snap) && snap.audio->printedFx
                       && ! s.rig.engine->replaysTrackFx (0, 0, *snap.audio);
            };
            juce::String error;
            {
                Stage s (2);
                s.makeInstrument (0);
                s.makeInstrument (1);   // a second keys track, to copy a loop onto
                std::vector<float> keys (4800, 0.25f);
                const float* data[] { keys.data() };
                for (int scene = 0; scene < 2; ++scene)
                    expect (s.rig.engine->installClip (0, scene, data, 1, (int64_t) keys.size()));
                s.settle();
                s.rig.post (Command::Type::Launch, 0, 0);
                s.settle (4);
                expect (s.rig.state (0, 0) == ClipState::Playing);
                {
                    ClipSnapshot snap;
                    expect (s.rig.engine->readClip (0, 0, snap) && s.rig.engine->replaysTrackFx (0, 0, *snap.audio),
                            "an instrument's loop plays through its replay rack");
                }
                // None while the loop plays: the track is an audio track, its loops play as recorded
                InstrumentTracks::chooseSlot (*s.rig.engine, s.project, 0, InstrumentTracks::kNoInstrument);
                s.settle (16);   // past the rack's fade-out
                expect (s.rig.state (0, 0) == ClipState::Playing);
                {
                    ClipSnapshot snap;
                    expect (s.rig.engine->readClip (0, 0, snap) && snap.audio->printedFx
                            && s.rig.engine->readClip (0, 1, snap) && snap.audio->printedFx,
                            "final once the rack has faded out, before any instrument is picked again");
                }
                // copied to the other keys track now: it keeps the sound it has, never that track's FX
                LoopStacks::Clipboard clip;
                expect (LoopStacks::copyLoop (*s.rig.engine, s.project, 0, 0, clip, error), error);
                expect (LoopStacks::pasteLoop (*s.rig.engine, s.project, clip, 1, 1, error), error);
                s.settle();
                {
                    ClipSnapshot snap;
                    expect (s.rig.engine->readClip (1, 1, snap) && snap.audio->printedFx && ! s.rig.engine->replaysTrackFx (1, 1, *snap.audio),
                            "the copy on a keys track plays as recorded");
                }
                expect (ProjectIO::save (*s.rig.engine, s.project, folder, error), error);
                // another instrument picked in the session
                s.makeInstrument (0);
                s.settle();
                expect (s.rig.engine->getTrackInstrument (0) != nullptr);
                expect (printed (s, 0) && printed (s, 1), "in the session: as recorded, not through the new instrument's FX");
            }
            {
                // the same project saved with the slot empty, reopened, then the instrument picked
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error), error);
                s.controller.projectChanged();
                s.settle();
                s.makeInstrument (0);
                s.settle();
                expect (printed (s, 0) && printed (s, 1), "reopened: as recorded, the same");
            }
            folder.deleteRecursively();
        }

        beginTest ("an empty switch on a track used before records the input chain from its first sample, not the input it had");
        {
            Stage s (2);
            auto& engine = *s.rig.engine;
            s.rig.source = [] (int64_t, int channel) { return channel == 1 ? 0.5f : 0.0f; };   // the guitar silent, In 2 loud
            engine.setTrackInput (1, 1, false);   // track 2 on In 2 (a microphone)
            s.settle (8);
            s.removeLastTrack();                  // -Track: its input goes back to the board's
            s.settle (40);                        // long past every fade: track 2 is no longer rendered
            press (s.rig, 29);                    // B: track 2 again, recording at once
            expectEquals (s.numTracks(), 2);
            expect (s.rig.state (1, 0) == ClipState::Recording);
            s.rig.run (4800);
            press (s.rig, 29);                    // close the take
            s.rig.run (4800);
            expect (s.rig.state (1, 0) == ClipState::Playing);
            const auto clip = s.rig.copyClip (1, 0);
            expect (! clip.empty());
            float peak = 0.0f;
            for (size_t i = 0; i < std::min<size_t> (clip.size(), 960); ++i)
                peak = std::max (peak, std::abs (clip[i]));
            // (the startup sound has a faint noise floor, under 0.001; In 2 fading out reached 0.12)
            expectWithinAbsoluteError (peak, 0.0f, 2.0e-3f, "nothing of In 2 fades out into the take");
        }

        beginTest ("a track moved off the board input takes the keys tracks on it along when the board follows it");
        {
            Stage s (2);
            auto& engine = *s.rig.engine;
            s.makeInstrument (1);                        // keys, on the board input (In 1)
            engine.chooseTrackInput (0, 1, false);       // the only guitar track to In 2: the board follows it
            expect (engine.boardInput() == TrackInput { 1, false } && onBoardInput (s.rig, 0));
            InstrumentTracks::chooseSlot (engine, s.project, 1, InstrumentTracks::kNoInstrument);
            s.settle();
            expect (onBoardInput (s.rig, 1), "back to an audio input: In 2, the input chain");
        }

        beginTest ("a microphone track beside the board keeps its input through save and reopen");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("LoopMindMicTrack", "");
            expect (folder.createDirectory().wasOk());
            juce::String error;
            {
                Stage s (2);
                s.rig.engine->setTrackInput (1, 1, false);
                expect (ProjectIO::save (*s.rig.engine, s.project, folder, error), error);
            }
            {
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error, { 1, false }), error);   // remembered: In 2
                s.settle();
                expect (s.rig.engine->boardInput() == TrackInput { 0, false } && onBoardInput (s.rig, 0));
                expectEquals (s.rig.engine->trackParams (1).inputChannel.load(), 1);
                expect (! s.rig.engine->recordsBoardInput (1), "the microphone stays dry");
                act (s.rig, s.controller, Action::AddTrack);
                expect (onBoardInput (s.rig, 2));
            }
            folder.deleteRecursively();
        }

        beginTest ("a board input the device does not have stays the project's: nothing moves, the player is told, + Track lands on it");
        {
            const TrackInput in34 { 2, true }, in2 { 1, false }, in1 { 0, false };
            const auto reduced = [] (TrackInput input) { return input.channel + (input.stereo ? 1 : 0) < 2; };   // In 1, In 2 only
            const auto full = [] (TrackInput input) { return input.channel + (input.stereo ? 1 : 0) < 8; };
            const auto savedInput = [] (const juce::File& folder, int track)
            {
                const auto root = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
                const auto v = track < 0 ? root.getProperty ("inputFx", {}).getProperty ("input", {}) : root.getProperty ("tracks", {})[track];
                return track < 0 ? TrackInput { (int) v.getProperty ("channel", -1), (bool) v.getProperty ("stereo", false) }
                                 : TrackInput { (int) v.getProperty ("inputChannel", -1), (bool) v.getProperty ("stereoInput", false) };
            };
            const auto folder = projectFolder ("LoopMindMissingBoard", R"({
                "format": "LoopMind2", "version": 2, "sampleRate": 48000.0, "numTracks": 3, "numScenes": 4,
                "tracks": [ { "inputChannel": 2, "stereoInput": true, "monitor": true },
                            { "inputChannel": 2, "stereoInput": true, "monitor": false },
                            { "inputChannel": 1, "stereoInput": false, "monitor": true } ],
                "inputFx": { "input": { "channel": 2, "stereo": true } }, "clips": [] })");
            juce::String error;
            {
                // opened while the interface is missing (the built-in device took over)
                Stage s;
                auto& engine = *s.rig.engine;
                expect (ProjectIO::load (engine, s.project, folder, error, in1, reduced), error);
                s.settle();
                expect (engine.boardInput() == in34, "the board input stays In 3/4");
                expect (onBoardInput (s.rig, 0) && onBoardInput (s.rig, 1), "the guitar tracks stay on it");
                expect (engine.trackParams (2).inputChannel.load() == 1 && ! engine.recordsBoardInput (2), "the microphone stays on In 2, dry");
                expectEquals (monitors (s.rig, 3), juce::String ("101"), "every MON as saved");
                expect (s.project.inputNote.contains ("In 3/4") && s.project.inputNote.contains ("Input FX menu"), s.project.inputNote);
                act (s.rig, s.controller, Action::AddTrack);   // + Track meanwhile: on the board input too
                expect (onBoardInput (s.rig, 3) && engine.trackParams (3).inputChannel.load() == 2);
                expect (ProjectIO::save (engine, s.project, folder, error), error);
                expect (savedInput (folder, -1) == in34, "the file keeps In 3/4");
                for (const int t : { 0, 1, 3 })
                    expect (savedInput (folder, t) == in34, "track " + juce::String (t + 1) + " is saved on In 3/4");
                expect (savedInput (folder, 2) == in2);
                // a device change that still lacks it says so again; one that has it moves nothing
                expect (ProjectIO::applyDeviceTrackInput (engine, in1, false, reduced).contains ("In 3/4"));
                expect (ProjectIO::applyDeviceTrackInput (engine, in1, false, full).isEmpty());
                expect (engine.boardInput() == in34);
                for (const int t : { 0, 1, 3 })
                    expect (onBoardInput (s.rig, t), "track " + juce::String (t + 1) + " records the Input FX as it did");
                expect (engine.trackParams (2).inputChannel.load() == 1 && ! engine.recordsBoardInput (2));
            }
            {
                // reopened on the full device: as saved, nothing to say
                Stage s;
                expect (ProjectIO::load (*s.rig.engine, s.project, folder, error, in1, full), error);
                s.settle();
                expect (s.rig.engine->boardInput() == in34 && s.project.inputNote.isEmpty() && onBoardInput (s.rig, 0));
            }
            folder.deleteRecursively();
        }

        beginTest ("the app-open project on a device without its board input: no fresh track follows another input, the player is told");
        {
            const TrackInput in34 { 2, true }, in1 { 0, false };
            const auto reduced = [] (TrackInput input) { return input.channel + (input.stereo ? 1 : 0) < 2; };
            for (const bool withLoop : { true, false })
            {
                Stage s (4);
                auto& engine = *s.rig.engine;
                ProjectIO::setNewTrackInput (engine, 0, in34);   // the app-open project on the interface's In 3/4
                if (withLoop)
                {
                    std::vector<float> take (4800, 0.25f);
                    const float* data[] { take.data() };
                    expect (engine.installClip (0, 0, data, 1, (int64_t) take.size()));
                }
                s.settle();
                // the interface is unplugged: the remembered input is skipped, In 1 (the built-in mic) is offered
                const auto note = ProjectIO::applyDeviceTrackInput (engine, in1, true, reduced);
                expect (note.contains ("In 3/4"), note);
                expect (engine.boardInput() == in34, "the board stays on In 3/4");
                for (int t = 0; t < 4; ++t)
                    expect (onBoardInput (s.rig, t), "track " + juce::String (t + 1) + " stays on In 3/4, not on the built-in mic"
                                                     + (withLoop ? " (track 1 has a loop)" : " (no clips)"));
                expect (engine.trackParams (kMaxTracks - 1).inputChannel.load() == 2);
            }
            {
                // the same app-open project when the device has the board input: the fresh tracks follow
                Stage s (2);
                auto& engine = *s.rig.engine;
                ProjectIO::setNewTrackInput (engine, 0, in1);
                expect (ProjectIO::applyDeviceTrackInput (engine, in34, true, [] (TrackInput) { return true; }).isEmpty());
                expect (engine.boardInput() == in34 && onBoardInput (s.rig, 0) && onBoardInput (s.rig, 1));
            }
        }

        beginTest ("a device change puts an opened project's unused tracks on its board input, not the remembered input");
        {
            Stage s;
            auto& engine = *s.rig.engine;
            engine.moveBoardInput ({ 1, false });
            expect (ProjectIO::applyDeviceTrackInput (engine, { 2, false }, false, [] (TrackInput) { return true; }).isEmpty());
            expect (engine.boardInput() == TrackInput { 1, false } && onBoardInput (s.rig, 0));
            for (const int t : { 1, kMaxTracks - 1 })
                expectEquals (engine.trackParams (t).inputChannel.load(), 1);
        }

        beginTest ("a MarkPrinted still waiting is dropped when its track is removed or added again");
        {
            for (const bool readd : { false, true })
            {
                Stage s (2);
                auto& engine = *s.rig.engine;
                s.makeInstrument (1);
                std::vector<float> keys (4800, 0.25f);
                const float* data[] { keys.data() };
                expect (engine.installClip (1, 0, data, 1, (int64_t) keys.size()));
                s.settle();
                s.rig.post (Command::Type::Launch, 1, 0);
                s.settle (4);
                // None and -Track (and + Track again) before the engine's next block: the rack is still up
                InstrumentTracks::chooseSlot (engine, s.project, 1, InstrumentTracks::kNoInstrument);
                s.rig.post (Command::Type::SetGridSize, 1, engine.transport().numScenes.load());
                s.controller.trackRemoved (1);
                if (readd)
                    expect (engine.postAction (Action::AddTrack));
                s.rig.block (16);
                expect (! engine.printPendingForTest (1), readd ? "re-added: nothing waits for its old loops" : "removed: nothing waits");
            }
        }
    }
};

InputChainTest inputChainTest;
} // namespace
